// DIAGNOSTIC — the NES pitch slides, counted over the REAL FF1/FF2/FF3 ROMs.
//
// WHY THIS EXISTS. "FF1/2/3 need pitch slide support" is a statement about three engines, and the only
// honest way to answer it is to walk every song in each of them and count what the sources actually
// contain and what this importer makes of it: the FF3 `$F8` hardware-sweep commands, the pitch-envelope
// selections, the `PitchSlide` events the hub lands and the `0xA4` events the codec emits. FF1's answer
// is a measured ZERO (its engine writes `#$7F` to `$4001`/`$4005` on every period write and has no
// pitch-modifying command at all), and a census is how that stays a measurement rather than a claim.
//
// The ROMs are copyrighted fixtures and are NEVER committed (dossier D9), so the paths are arguments
// with the tree's own FF123NES names as defaults, and a missing file SKIPS that game rather than
// failing: this is a measurement tool, not a gate.
//
//   build-nes\tests\nes_slide_diag.exe [ff1.nes] [ff2.nes] [ff3.nes]
//   ... --quiet          one line per song only when the song has a slide
//   ... --samples N      print N landing slides per game, with their operands
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "akseq/codec/nes/nes_hub.h"
#include "akseq/codec/nes/nes_rom.h"
#include "akseq/codec/nes/nes_song_names.h"
#include "akseq/codec/nes/nes_to_akao.h"

using akseq::codec::akao::Category;
using akseq::codec::nes::NesGame;
using akseq::codec::nes::NesRomSong;
using akseq::codec::nes::decodeNesRomSong;
using akseq::codec::nes::nesGameId;
using akseq::codec::nes::probeNesRom;

namespace {

std::vector<std::uint8_t> readFile(const std::string& path, bool* ok) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    *ok = false;
    return {};
  }
  std::vector<std::uint8_t> bytes;
  bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  *ok = !bytes.empty();
  return bytes;
}

struct GameCensus {
  std::string name;
  bool present = false;
  int songs = 0;
  int notes = 0;
  int sweepCommands = 0;
  int hubSlides = 0;
  int sweepSlides = 0;
  int emittedSlides = 0;
  int vibratoArms = 0;
  int songsWithSlides = 0;
  int periodClamps = 0;
  int rangeClamps = 0;
  std::map<int, int> semitoneHistogram;  // semitones -> count, so the gestures are visible
  std::vector<std::string> samples;
};

void censusGame(const std::string& path, const std::string& label, int sampleBudget) {
  GameCensus census;
  census.name = label;
  bool ok = false;
  const std::vector<std::uint8_t> rom = readFile(path, &ok);
  if (!ok) {
    std::printf("%-28s SKIP: %s is absent (fixtures are never committed)\n", label.c_str(), path.c_str());
    return;
  }
  const auto probe = probeNesRom(rom);
  if (probe.game == NesGame::Unknown) {
    std::printf("%-28s SKIP: %s is not a recognised FF1/2/3 image\n", label.c_str(), path.c_str());
    return;
  }
  census.present = true;
  std::printf("%-28s %s, %d songs (%s)\n", label.c_str(), nesGameId(probe.game), probe.songCount,
              probe.detail.c_str());
  for (int song = 0; song < probe.songCount; ++song) {
    const NesRomSong decoded = decodeNesRomSong(rom, song);
    if (!decoded.ok) {
      std::printf("    song %2d: FAILED to decode: %s\n", song, decoded.error.c_str());
      continue;
    }
    ++census.songs;
    census.notes += static_cast<int>(decoded.sequence.noteCount);
    census.sweepCommands += decoded.hubTally.sweptNotes;
    census.hubSlides += decoded.hubTally.pitchSlides;
    census.sweepSlides += decoded.hubTally.sweepSlides;
    census.periodClamps += decoded.hubTally.pitchSlidePeriodClamps;
    census.rangeClamps += decoded.hubTally.pitchSlideRangeClamps;
    census.vibratoArms += decoded.targetTally.vibratoArms;
    census.emittedSlides += decoded.targetTally.pitchSlides;

    std::vector<std::string> lines;
    for (std::size_t t = 0; t < decoded.sequence.tracks.size(); ++t) {
      for (const auto& e : decoded.sequence.tracks[t].events) {
        if (e.opcode != 0xA4) continue;
        const int semitones = static_cast<int>(static_cast<std::int8_t>(e.raw[1]));
        ++census.semitoneHistogram[semitones];
        if (static_cast<int>(census.samples.size()) < sampleBudget) {
          char buffer[192];
          std::snprintf(buffer, sizeof(buffer),
                        "song %2d track %zu tick %6d length %3d semitones %+3d%s", song, t, e.tick,
                        e.raw[0] == 0 ? 256 : e.raw[0], semitones,
                        e.mnemonic != nullptr ? "" : "");
          census.samples.push_back(buffer);
        }
        if (lines.size() < 4) {
          char buffer[160];
          std::snprintf(buffer, sizeof(buffer), "track %zu: 0xA4 tick %d len %d st %+d", t, e.tick,
                        e.raw[0] == 0 ? 256 : e.raw[0], semitones);
          lines.push_back(buffer);
        }
      }
    }
    const int songSlides = decoded.targetTally.pitchSlides;
    if (songSlides > 0) ++census.songsWithSlides;
    if (songSlides > 0 || decoded.hubTally.sweptNotes > 0) {
      const char* name = akseq::codec::nes::nesSongName(probe.game, song);
      std::printf("    song %2d %-28s notes %5zu  sweeps %3d  hub slides %4d  emitted 0xA4 %4d  vibrato 0xB4 %3d  |",
                  song, name != nullptr ? name : "", decoded.sequence.noteCount,
                  decoded.hubTally.sweptNotes, decoded.hubTally.pitchSlides, songSlides,
                  decoded.targetTally.vibratoArms);
      for (const std::string& line : lines) std::printf(" %s;", line.c_str());
      std::printf("\n");
    }
  }
  std::printf("  --- %s: %d songs, %zu notes, %d sweep commands, %d hub slides (%d from the sweep), "
              "%d emitted 0xA4, %d vibrato arms\n",
              label.c_str(), census.songs, static_cast<std::size_t>(census.notes), census.sweepCommands,
              census.hubSlides, census.sweepSlides, census.emittedSlides, census.vibratoArms);
  std::printf("  --- %s: songs with a slide: %d; period-rail clamps %d; range clamps %d\n",
              census.name.c_str(), census.songsWithSlides, census.periodClamps, census.rangeClamps);
  if (!census.semitoneHistogram.empty()) {
    std::printf("  --- %s: 0xA4 semitone values:", census.name.c_str());
    for (const auto& [semis, count] : census.semitoneHistogram) {
      std::printf(" %+d x%d;", semis, count);
    }
    std::printf("\n");
  }
  for (const std::string& sample : census.samples) {
    std::printf("  sample: %s\n", sample.c_str());
  }
}

void printFf3PitchEnvelopes(const std::vector<std::uint8_t>& rom) {
  const auto probe = probeNesRom(rom);
  if (probe.game != NesGame::Ff3) {
    std::printf("--- FF3 pitch envelopes: the third argument is not an FF3 image, skipped\n");
    return;
  }
  const std::size_t base = 16 + (probe.header.hasTrainer ? 512 : 0) + 0x36 * 0x2000;
  if (base + 0x2000 > rom.size()) {
    std::printf("--- FF3 pitch envelopes: bank $36 is past the end of the image, skipped\n");
    return;
  }
  const std::span<const std::uint8_t> window(rom.data() + base, 0x2000);
  const auto decoded = akseq::codec::nes::decodeFf3PitchEnvelopes(window);
  if (!decoded.ok()) {
    std::printf("--- FF3 pitch envelopes: decode failed: %s\n", decoded.error.detail.c_str());
    return;
  }
  std::printf("--- FF3's 16 pitch envelopes, as the decoder reads them (`wait:offset`, loop target in [])\n");
  for (std::size_t i = 0; i < decoded.value.size(); ++i) {
    const auto& env = decoded.value[i];
    std::printf("  env %2zu ($%04X):", i, env.pointer);
    if (!env.present || env.steps.empty()) {
      std::printf(" (empty)\n");
      continue;
    }
    for (std::size_t s = 0; s < env.steps.size(); ++s) {
      if (static_cast<int>(s) == env.loopStep) std::printf(" [");
      std::printf(" %d:%+d", env.steps[s].frames, env.steps[s].offset);
      if (static_cast<int>(s) == env.loopStep) std::printf("]");
    }
    std::printf("%s\n", env.loopStep < 0 ? " (end)" : " -> loop");
  }
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> paths;
  int samples = 6;
  bool envelopes = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--samples") == 0 && i + 1 < argc) {
      samples = std::atoi(argv[++i]);
      continue;
    }
    if (std::strcmp(argv[i], "--envelopes") == 0) {
      envelopes = true;
      continue;
    }
    paths.push_back(argv[i]);
  }
  while (paths.size() < 3) {
    if (paths.size() == 0) paths.push_back("FF123NES/Final Fantasy (USA).nes");
    else if (paths.size() == 1) paths.push_back("FF123NES/Final Fantasy II (USA) (Proto).nes");
    else paths.push_back("FF123NES/Final Fantasy III (Japan).nes");
  }

  std::printf("=== NES pitch slides, over the real ROMs ===\n");
  censusGame(paths[0], "FF1 (NES)", samples);
  censusGame(paths[1], "FF2 (NES)", samples);
  censusGame(paths[2], "FF3 (NES)", samples);
  if (envelopes) {
    bool ok = false;
    const std::vector<std::uint8_t> rom = readFile(paths[2], &ok);
    if (ok) printFf3PitchEnvelopes(rom);
  }
  std::printf(
      "\nFF1's absence is structural, not a gap in the importer: its engine writes `#$7F` to\n"
      "`$4001`/`$4005` on every period write (scratch/ff1dis/bank_0D.asm:1454-1455, :1499, :1515),\n"
      "force-disabling the 2A03 sweep unit, and its command set (`$D0-$FF`, docs/36 2.2) has no\n"
      "pitch-modifying code at all. FF2 has no sweep command either; FF2 and FF3 both have pitch\n"
      "envelopes, and FF3 alone reaches the sweep unit with `$F8`.\n");
  return 0;
}
