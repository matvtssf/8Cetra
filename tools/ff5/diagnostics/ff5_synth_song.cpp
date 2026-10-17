// tools/ff5/diagnostics/ff5_synth_song.cpp -- build a MINIMAL hand-written FF5 song for measurement.
//
// WHY THIS EXISTS. Every question this project still has about the FF5 driver -- the LFO delay unit, the
// pitch-slide ramp, the per-voice advance mask -- is a question about what the DRIVER does with a value, and
// the only honest way to answer it is to put ONE value in a song and watch the DSP. A real song cannot do
// that: it has eight tracks, hundreds of notes and several effects at once, so a measured change cannot be
// attributed. This tool builds a song that contains ONE NOTE, so a parameter can be varied alone and the
// effect isolated by subtraction.
//
// ---- THE IMAGE MUST BE A REAL SNAPSHOT, AND THAT WAS MEASURED THE HARD WAY ---------------------------
//
// The first version patched `buildFf5SpcFromRom`, which is the image the DECODER uses. It never sounded:
// sampled at frame 6760 the DSP had no KON, no pitch and no envelope on any voice. The reason is that the
// synthesised image is DATA, not a running machine: it is 0x10180 bytes, i.e. header + ARAM + the 128 DSP
// registers, with NO CPU-register block at all -- so the SPC700 starts with no program counter in the
// driver's main loop and simply does not run. `buildFf5SpcFromRom` writes PC 0 by design (docs/44: "PC 0
// means synthesised"). A real `.spc` is 0x10200+ and carries A/X/Y/PSW/SP/PC, which is what makes it play.
//
// So the primary mode is `--spc <real snapshot>`: load it, and overwrite the bytes AT the ARAM addresses the
// driver's own live track pointers already hold (ARAM $0C + 2*voice, 16-bit little-endian). Every pointer and
// every piece of init state stays valid, the CPU state that starts the driver stays valid, and the driver
// plays the hand-written stream instead of the song. The ROM mode is kept for diagnosis only and says so.
//
// WHAT IT GUARANTEES, so a measurement cannot be built on a stream the decoder disagrees with:
//   1. it prints the live track pointers, the ARAM them, and the gap to the next track,
//   2. it REFUSES a stream that would run into the next track's start (which would make one track's data
//      another's),
//   3. it decodes the patched image with `decodeFf5SpcSong` and prints every decoded event, so "this song says
//      what I think it says" is a proof rather than an assumption.
//
// USAGE (after `. tools/devshell.ps1`, from the repo root):
//   cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include tools\ff5\diagnostics\ff5_synth_song.cpp ^
//      /Fe:scratch\lead\ff5_synth_song.exe /link build-ui\core\akseq_core.lib ^
//      build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
//
//   ff5_synth_song --list                                   the 67 ROM songs, with pointer spreads
//   ff5_synth_song --spc "FF5SNES/107 The Battle.spc" --inspect
//   ff5_synth_song --spc <real.spc> --stream "EA 28 ..." --out probe.spc [--tracks 0]
//
//   --tracks all (the default) writes the stream at EVERY track's live start; --tracks 0,3 writes it at those
//   and points every other track at a `$F2 End`, which is how a single voice is isolated.
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace {

namespace snes = akseq::codec::snes;

constexpr std::size_t kSpcHeaderBytes = 0x100;  // where ARAM starts inside a .spc file
constexpr std::size_t kAramBytes = 0x10000;
constexpr std::uint16_t kEndOpcode = 0xF2;      // FF5 End
constexpr std::size_t kLivePointerAddress = 0x0C;  // ARAM $0C + 2*voice, 16-bit little-endian

std::vector<std::uint8_t> readFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool writeFile(const char* path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  out.flush();
  return out.good();
}

// A hex byte list: "EA 28 E4 05" or "EA28E405". Spaces, commas and newlines are ignored.
bool parseHexBytes(const std::string& text, std::vector<std::uint8_t>* out) {
  out->clear();
  int high = -1;
  for (const char ch : text) {
    if (ch == ' ' || ch == ',' || ch == '\t' || ch == '\r' || ch == '\n') continue;
    int value = -1;
    if (ch >= '0' && ch <= '9') value = ch - '0';
    else if (ch >= 'a' && ch <= 'f') value = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'F') value = ch - 'A' + 10;
    else if (ch == 'x' || ch == 'X') continue;  // tolerate a leading 0x per byte
    else return false;
    if (high < 0) {
      high = value;
    } else {
      out->push_back(static_cast<std::uint8_t>((high << 4) | value));
      high = -1;
    }
  }
  return high < 0;
}

struct Options {
  bool list = false;
  bool inspect = false;
  std::string spc;      // a REAL snapshot to patch (the playable mode)
  std::size_t romSong = 6;
  bool romMode = false;  // diagnose a ROM-synthesised image (data only; cannot play)
  std::string stream;
  std::string out;
  std::string tracks = "all";
};

// The free space after a track's start: the distance to the nearest OTHER track's start, capped by ARAM.
std::uint32_t gapAfter(const std::array<std::uint16_t, 8>& pointers, std::size_t track,
                       std::uint32_t ceiling) {
  const std::uint32_t start = pointers[track];
  std::uint32_t nearest = ceiling;
  for (std::size_t other = 0; other < pointers.size(); ++other) {
    if (other == track) continue;
    const std::uint32_t at = pointers[other];
    if (at > start && at < nearest) nearest = at;
  }
  return nearest - start;
}

void printDecoded(const std::vector<std::uint8_t>& image, std::size_t maxEventsPerTrack) {
  const auto song = snes::decodeFf5SpcSong(image);
  if (!song.ok()) {
    std::printf("DECODE FAILED: %s\n", song.error.detail.c_str());
    return;
  }
  std::printf("\n-- what the patched image decodes to (%zu track(s), %zu note(s)) --\n",
              song.value.tracks.size(), song.value.noteCount);
  for (std::size_t t = 0; t < song.value.tracks.size(); ++t) {
    const auto& track = song.value.tracks[t];
    std::printf("  track %zu: %zu event(s), %zu note(s), end tick %d%s%s\n", t, track.events.size(),
                track.notes.size(), track.endTick, track.loopsForever ? ", loops for ever" : "",
                track.stoppedOnUnresolvedJump ? ", TRUNCATED on an unresolved jump" : "");
    for (std::size_t i = 0; i < track.events.size() && i < maxEventsPerTrack; ++i) {
      const auto& e = track.events[i];
      std::printf("      tick %-6d %-18s $%02X raw %02X %02X %02X\n", e.tick, e.mnemonic,
                  static_cast<unsigned>(e.opcode), static_cast<unsigned>(e.raw[0]),
                  static_cast<unsigned>(e.raw[1]), static_cast<unsigned>(e.raw[2]));
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--list") {
      opt.list = true;
    } else if (arg == "--inspect") {
      opt.inspect = true;
    } else if (arg == "--spc" && i + 1 < argc) {
      opt.spc = argv[++i];
    } else if (arg == "--rom-song" && i + 1 < argc) {
      opt.romSong = static_cast<std::size_t>(std::atoi(argv[++i]));
      opt.romMode = true;
    } else if (arg == "--stream" && i + 1 < argc) {
      opt.stream = argv[++i];
    } else if (arg == "--out" && i + 1 < argc) {
      opt.out = argv[++i];
    } else if (arg == "--tracks" && i + 1 < argc) {
      opt.tracks = argv[++i];
    } else {
      std::printf("unknown argument '%s'\n", arg.c_str());
      return 2;
    }
  }

  if (opt.list) {
    std::printf("%-4s %-34s %-6s %s\n", "idx", "title", "aram", "smallest free gap after a track start");
    for (std::size_t i = 0; i < snes::kFf5RomSongs.size(); ++i) {
      const auto& song = snes::kFf5RomSongs[i];
      const std::array<std::uint16_t, 8> pointers = song.trackPointers;
      std::uint32_t smallest = 0xFFFF;
      for (std::size_t t = 0; t < pointers.size(); ++t) {
        smallest = std::min(smallest, gapAfter(pointers, t, kAramBytes));
      }
      std::printf("%-4zu %-34s $%04X  %u byte(s)\n", i, std::string(song.title).c_str(), song.aramBase,
                  smallest);
    }
    return 0;
  }

  // ---- THE IMAGE AND ITS TRACK POINTERS ----------------------------------------------------------------
  std::vector<std::uint8_t> image;
  std::array<std::uint16_t, 8> pointers{};
  std::uint32_t ceiling = kAramBytes;
  if (!opt.spc.empty()) {
    image = readFile(opt.spc.c_str());
    if (image.size() < kSpcHeaderBytes + kAramBytes) {
      std::printf("FATAL: %s is %zu bytes; a playable .spc needs at least %zu\n", opt.spc.c_str(),
                  image.size(), kSpcHeaderBytes + kAramBytes);
      return 3;
    }
    const std::uint8_t* aram = image.data() + kSpcHeaderBytes;
    for (std::size_t t = 0; t < pointers.size(); ++t) {
      pointers[t] = static_cast<std::uint16_t>(
          aram[kLivePointerAddress + 2 * t] | (aram[kLivePointerAddress + 2 * t + 1] << 8));
    }
    std::printf("real snapshot %s (%zu byte(s))%s\n", opt.spc.c_str(), image.size(),
                image.size() >= 0x10200 ? ", WITH the CPU-register block (it can play)"
                                        : ", WITHOUT a CPU-register block (it will not play)");
  } else if (opt.romMode) {
    const std::vector<std::uint8_t> rom = readFile("FF5SNES/Final Fantasy V (Japan).sfc");
    if (rom.empty()) {
      std::printf("FATAL: FF5SNES/Final Fantasy V (Japan).sfc is not readable (a gitignored fixture)\n");
      return 3;
    }
    if (opt.romSong >= snes::kFf5RomSongs.size()) {
      std::printf("FATAL: --rom-song %zu is outside 0..%zu\n", opt.romSong, snes::kFf5RomSongs.size() - 1);
      return 2;
    }
    const snes::Ff5RomSong& song = snes::kFf5RomSongs[opt.romSong];
    const auto built = snes::buildFf5SpcFromRom(rom, song);
    if (!built.ok()) {
      std::printf("FATAL: buildFf5SpcFromRom refused: %s\n", built.error.detail.c_str());
      return 3;
    }
    image = built.value;
    pointers = song.trackPointers;
    ceiling = song.aramBase + song.dataLength;
    std::printf("ROM-synthesised image for %zu \"%s\": %zu byte(s) -- NO CPU registers, so this is a DATA "
                "image the decoder walks and an emulator cannot run\n",
                opt.romSong, std::string(song.title).c_str(), image.size());
  } else {
    std::printf("nothing to do: pass --spc <real snapshot> (playable) or --rom-song <i> (diagnosis)\n");
    return 2;
  }
  std::uint8_t* aram = image.data() + kSpcHeaderBytes;

  std::printf("  the driver's eight live track pointers (ARAM $%02X + 2*voice, 16-bit little-endian):\n",
              static_cast<unsigned>(kLivePointerAddress));
  for (std::size_t t = 0; t < pointers.size(); ++t) {
    std::printf("    voice %zu: start $%04X  free space before the next track %u byte(s)\n", t, pointers[t],
                gapAfter(pointers, t, ceiling));
  }

  if (opt.inspect) {
    printDecoded(image, 14);
    return 0;
  }
  if (opt.stream.empty() || opt.out.empty()) {
    std::printf("nothing to do: pass --stream <hex> --out <file.spc> (or --inspect)\n");
    return 2;
  }

  std::vector<std::uint8_t> stream;
  if (!parseHexBytes(opt.stream, &stream) || stream.empty()) {
    std::printf("FATAL: --stream is not a hex byte list\n");
    return 2;
  }

  // ---- WHICH TRACKS GET THE STREAM ---------------------------------------------------------------------
  std::set<std::size_t> selected;
  if (opt.tracks == "all") {
    for (std::size_t t = 0; t < pointers.size(); ++t) selected.insert(t);
  } else {
    std::string text = opt.tracks;
    for (char& ch : text) {
      if (ch == ',') ch = ' ';
    }
    std::size_t pos = 0;
    while (pos < text.size()) {
      while (pos < text.size() && text[pos] == ' ') ++pos;
      if (pos >= text.size()) break;
      const int track = std::atoi(text.c_str() + pos);
      while (pos < text.size() && text[pos] != ' ') ++pos;
      if (track < 0 || track >= static_cast<int>(pointers.size())) {
        std::printf("FATAL: --tracks names %d, outside 0..7\n", track);
        return 2;
      }
      selected.insert(static_cast<std::size_t>(track));
    }
  }

  // A STREAM IS REFUSED IF IT WOULD EAT THE NEXT TRACK. Two tracks whose data overlap make a measurement of
  // "one track" meaningless, and the failure would look like a driver bug.
  for (const std::size_t t : selected) {
    const std::uint32_t gap = gapAfter(pointers, t, ceiling);
    if (stream.size() > gap) {
      std::printf("FATAL: the stream is %zu byte(s) and track %zu has only %u before the next track starts; "
                  "shorten it (a tie is one byte) or measure fewer tracks\n",
                  stream.size(), t, gap);
      return 2;
    }
  }

  std::printf("\n-- patching --\n");
  for (std::size_t t = 0; t < pointers.size(); ++t) {
    const std::uint32_t start = pointers[t];
    if (selected.count(t) != 0) {
      std::memcpy(aram + start, stream.data(), stream.size());
      std::printf("  voice %zu at $%04X: %zu byte(s) of stream\n", t, start, stream.size());
    } else {
      aram[start] = kEndOpcode;
      std::printf("  voice %zu at $%04X: $F2 End (silenced)\n", t, start);
    }
  }

  printDecoded(image, 10);

  if (!writeFile(opt.out.c_str(), image)) {
    std::printf("FATAL: cannot write %s\n", opt.out.c_str());
    return 3;
  }
  std::printf("\nwrote %s (%zu byte(s)); launch it with tools/mesen_launch.ps1 -Rom \"%s\"\n",
              opt.out.c_str(), image.size(), opt.out.c_str());
  return 0;
}
