// scratch/lead/ff5_dump.cpp -- the FF5 side and the FF5 -> FF7 conversion, dumped event by event.
//
// WHY IT EXISTS. "When notes play they automatically go to another pitch" is a claim about a stream, and
// the only way to falsify or confirm it without guessing is to print the stream: which source command
// produced which emitted opcode, at which tick, with which operands.
//
// USAGE: ff5_dump <mode> <songIndex> [track]
//   census <i>          the FF5 source command census and the converted opcode census, per track
//   src    <i> [t]      every decoded FF5 note/command/slide
//   ff7    <i> [t]      every converted FF7 event
//   around <i> <t> <tick> the converted events within a window around a tick
//
// BUILD (after `. tools/devshell.ps1`, from the repo root):
//   cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include scratch\lead\ff5_dump.cpp ^
//      /Fe:scratch\lead\ff5_dump.exe /link build-ui\core\akseq_core.lib ^
//      build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {

namespace snes = akseq::codec::snes;
namespace akao = akseq::codec::akao;

std::vector<std::uint8_t> readFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

const char* catName(akao::Category c) {
  switch (c) {
    case akao::Category::Note: return "Note";
    case akao::Category::Tie: return "Tie";
    case akao::Category::Rest: return "Rest";
    case akao::Category::Control: return "Control";
    case akao::Category::Tempo: return "Tempo";
    case akao::Category::Loop: return "Loop";
    default: return "?";
  }
}

struct Args {
  std::string mode;
  std::size_t song = 51;
  int track = -1;
  int tick = -1;
  int window = 96;
};

bool parse(int argc, char** argv, Args* out) {
  if (argc < 3) return false;
  out->mode = argv[1];
  out->song = static_cast<std::size_t>(std::atoi(argv[2]));
  // THE POSITIONAL FIELDS STOP AT `--spc`. MEASURED, and it cost a wrong reading: `src 51 --spc file` gave
  // `atoi("--spc") == 0`, so the dump silently reported TRACK 0 ONLY -- and the conclusion drawn from it
  // ("this song has no `$F3`") was an artefact of the filter, not a fact about the song.
  const auto positional = [&](int index) {
    return index < argc && std::strcmp(argv[index], "--spc") != 0;
  };
  if (positional(3) && std::strcmp(argv[3], "-") != 0) out->track = std::atoi(argv[3]);
  if (positional(4)) out->tick = std::atoi(argv[4]);
  if (positional(5)) out->window = std::atoi(argv[5]);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  Args args;
  if (!parse(argc, argv, &args)) {
    std::printf("usage: ff5_dump <census|src|ff7|around> <songIndex> [track] [tick] [window]\n");
    return 2;
  }
  const std::vector<std::uint8_t> rom = readFile("FF5SNES/Final Fantasy V (Japan).sfc");
  // `--spc <file>` READS THE REAL SNAPSHOT instead of synthesising one from the ROM. The two paths differ on
  // some tracks (docs/48), so a claim about a song's own bytes has to say which one it was measured on.
  std::vector<std::uint8_t> spcBytes;
  std::string spcPath;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--spc") == 0) spcPath = argv[i + 1];
  }
  if (!spcPath.empty()) {
    spcBytes = readFile(spcPath.c_str());
    if (spcBytes.empty()) {
      std::printf("SKIP: cannot read %s\n", spcPath.c_str());
      return 3;
    }
  } else {
    if (rom.empty() || !snes::probeFf5Rom(rom).isFf5Rom) {
      std::printf("SKIP: no FF5 ROM fixture\n");
      return 3;
    }
    if (args.song >= snes::kFf5RomSongs.size()) return 2;
    const auto built = snes::buildFf5SpcFromRom(rom, snes::kFf5RomSongs[args.song]);
    if (!built.ok()) {
      std::printf("SKIP: no SPC for song %zu\n", args.song);
      return 3;
    }
    spcBytes = built.value;
  }
  snes::Ff5DecodeOptions dopt;
  // THE JUMP MODEL FOLLOWS THE SOURCE, and this used to be forced to the ROM path's relative reading for
  // BOTH. A synthesized ROM image carries unrelocated operands, so it needs `jumpBaseFromZeroPage`; a
  // real `.spc` snapshot does not, and the decoder's own provenance check (a zero SPC PC means the image
  // was synthesized) already selects correctly. Forcing it here made `--spc` dumps disagree with the
  // application on exactly the songs whose jumps the two readings resolve differently.
  if (spcPath.empty()) dopt.jumpBaseFromZeroPage = true;
  const auto song = snes::decodeFf5SpcSong(spcBytes, dopt);
  if (!song.ok()) {
    std::printf("FAIL: the FF5 decode refused the song\n");
    return 1;
  }
  const auto seq = snes::decodeFf5SpcToFf7(spcBytes, snes::Ff5ConvertOptions{});
  if (!seq.ok()) {
    std::printf("FAIL: the conversion refused the song\n");
    return 1;
  }
  const std::string title =
      spcPath.empty() ? std::string(snes::kFf5RomSongs[args.song].title) : spcPath;
  std::printf("song %zu \"%s\": %zu decoded track(s), %zu converted track(s), source notes=%zu\n",
              args.song, title.c_str(), song.value.tracks.size(), seq.value.tracks.size(),
              song.value.noteCount);

  if (args.mode == "census") {
    std::printf("\n-- FF5 source command census (whole song) --\n");
    for (const auto& [op, count] : song.value.commandCounts) {
      std::printf("  0x%02X x%zu\n", op, count);
    }
    std::printf("\n-- converted opcode census (whole song) --\n");
    std::map<int, std::size_t> census;
    for (const auto& tr : seq.value.tracks) {
      for (const auto& e : tr.events) ++census[e.opcode];
    }
    for (const auto& [op, count] : census) {
      const char* name = "?";
      for (const auto& tr : seq.value.tracks) {
        for (const auto& e : tr.events) {
          if (e.opcode == op) { name = e.mnemonic; break; }
        }
        if (std::strcmp(name, "?") != 0) break;
      }
      std::printf("  0x%02X %-22s x%zu\n", op, name, count);
    }
  }

  if (args.mode == "src") {
    for (std::size_t t = 0; t < song.value.tracks.size(); ++t) {
      if (args.track >= 0 && static_cast<int>(t) != args.track) continue;
      const auto& tr = song.value.tracks[t];
      std::printf("\n===== FF5 track %zu (start $%04X, end tick %d, loop %d) =====\n", t,
                  tr.startAddress, tr.endTick, tr.loopTick);
      for (const auto& sl : tr.pitchSlides) {
        std::printf("  $D6 slide @a=$%04X tick=%d length=%u interval=%+d\n", sl.address, sl.tick,
                    sl.lengthOperand, static_cast<int>(sl.semitoneOperand));
      }
      for (const auto& e : tr.events) {
        std::printf("  cmd @a=$%04X tick=%-6d op=0x%02X %-18s raw=%02X %02X %02X\n", e.address, e.tick,
                    e.opcode, e.mnemonic, e.raw[0], e.raw[1], e.raw[2]);
      }
      for (const auto& n : tr.notes) {
        std::printf("  note @a=$%04X tick=%-6d op=0x%02X cls=%-6s key=%-4d dur=%-5d sounding=%-5d prog=%d\n",
                    n.address, n.tick, n.opcode, snes::ff5NoteClassName(n.cls), n.key, n.duration,
                    n.sounding, n.program);
      }
    }
  }

  if (args.mode == "ff7" || args.mode == "around") {
    for (std::size_t t = 0; t < seq.value.tracks.size(); ++t) {
      if (args.track >= 0 && static_cast<int>(t) != args.track) continue;
      const auto& tr = seq.value.tracks[t];
      std::printf("\n===== FF7 track %zu (end tick %d, events %zu) =====\n", t, tr.endTick,
                  tr.events.size());
      for (const auto& e : tr.events) {
        if (args.mode == "around" && args.tick >= 0 &&
            (e.tick < args.tick - args.window || e.tick > args.tick + args.window)) {
          continue;
        }
        std::printf("  tick=%-6d op=0x%02X %-18s %-7s key=%-4d delta=%-5d dur=%-5d raw=%02X %02X %02X\n",
                    e.tick, e.opcode, e.mnemonic, catName(e.category), e.key, e.deltaTime, e.duration,
                    e.raw[0], e.raw[1], e.raw[2]);
      }
    }
  }
  return 0;
}
