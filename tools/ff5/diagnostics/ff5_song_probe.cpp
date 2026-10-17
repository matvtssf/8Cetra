// ff5_song_probe.cpp -- one FF5 snapshot: the recovered TRUE track starts, then the converted
// model and the timeline the PLAYER actually plays, track by track.
//
// WHY IT EXISTS. "The song is the wrong length" and "the tracks do not line up" are claims about two
// different timelines: `Track::endTick` is the decoded model, and `buildExpandedTimeline` is what the
// Player renders. Printing both beside the live `dp $0C` cursors and the recovered starts is how the
// 2026-10-17 audit found that a mid-pass snapshot started every track late, and that counted loops
// were being expanded TWICE (docs/67 sections 1 and 4).
//
// BUILD (after `. tools/devshell.ps1`, from the repo root):
//   cl /nologo /std:c++20 /EHsc /MD /O2 /I core\include tools\ff5\diagnostics\ff5_song_probe.cpp ^
//      /Fe:tools\ff5\diagnostics\ff5_song_probe.exe /link build-ui\core\akseq_core.lib ^
//      build-ui\_deps\zlib-build\zlibstatic.lib build-ui\core\src\chip\akseq_chip.lib
//
// USAGE: ff5_song_probe <spc> [--rp]      (--rp decodes with the live cursors, for a side-by-side)
// ff5_sb_probe.cpp -- Silent Beyond: the converted model and the timeline the PLAYER plays.
//
// Compares the decoded model's own end tick against `buildExpandedTimeline`'s, per track, so a loop
// the converter unrolled AND ALSO wrapped in 0xC8/0xC9 is visible as a timeline longer than the
// model. Prints the loop opcodes with their operands, the tempo map, and the song's music length.
// ff5_sb_probe.cpp -- Silent Beyond: the converted model and the timeline the PLAYER plays.
//
// Compares the decoded model's own end tick against `buildExpandedTimeline`'s, per track, so a loop
// the converter unrolled AND ALSO wrapped in 0xC8/0xC9 is visible as a timeline longer than the
// model. Prints the loop opcodes with their operands, the tempo map, and the song's music length.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/play/timeline_expand.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace snes = akseq::codec::snes;
namespace akao = akseq::codec::akao;
namespace play = akseq::play;

static std::vector<std::uint8_t> readFile(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: ff5_sb_probe <spc>\n");
    return 2;
  }
  const auto spc = readFile(argv[1]);
  if (spc.empty()) {
    std::printf("cannot read %s\n", argv[1]);
    return 2;
  }
  snes::Ff5DecodeOptions dopt;
  if (argc > 2 && std::strcmp(argv[2], "--rp") == 0) dopt.recoverTrueTrackStarts = false;
  const auto song = snes::decodeFf5SpcSong(spc, dopt);
  if (!song.ok()) {
    std::printf("decode failed: %s\n", song.error.detail.c_str());
    return 1;
  }
  std::printf("decode: tracks=%zu notes=%zu tempoOperand=%d fromSequence=%d fromSongState=%d\n",
              song.value.tracks.size(), song.value.noteCount, song.value.tempoOperand,
              song.value.tempoFromSequence ? 1 : 0, song.value.tempoFromSongState ? 1 : 0);
  std::printf("live pointers: ");
  for (auto p : song.value.trackPointers) std::printf("%04X ", p);
  std::printf("\ntrue starts : ");
  for (auto p : song.value.trueTrackStarts) std::printf("%04X ", p);
  std::printf(" recovered=%d header=%04X dataStart=%04X songEnd=%04X\n",
              song.value.trueTrackStartsRecovered ? 1 : 0, song.value.songHeaderAddress,
              song.value.songDataStartAddress, song.value.songEndAddress);
  for (const auto& d : song.value.diagnostics) {
    if (d.rfind("track starts:", 0) == 0 || d.find("tempo") != std::string::npos ||
        d.find("absent") != std::string::npos)
      std::printf("  diag: %s\n", d.c_str());
  }

  const auto seq = snes::decodeFf5SpcToFf7(spc, snes::Ff5ConvertOptions{});
  if (!seq.ok()) {
    std::printf("convert failed: %s\n", seq.error.detail.c_str());
    return 1;
  }
  const auto expanded = play::buildExpandedTimeline(seq.value);
  std::printf("\nmodel ppqn=%d tracks=%zu\n", seq.value.ppqn, seq.value.tracks.size());
  std::int32_t modelLast = 0;
  for (std::size_t t = 0; t < seq.value.tracks.size(); ++t) {
    const auto& tr = seq.value.tracks[t];
    std::int32_t loops = 0, loopUntil = 0, loopAgain = 0;
    std::int32_t firstC8 = -1, lastC8 = -1;
    for (const auto& e : tr.events) {
      if (e.opcode == 0xC8) {
        ++loops;
        if (firstC8 < 0) firstC8 = e.tick;
        lastC8 = e.tick;
      } else if (e.opcode == 0xC9) ++loopUntil;
      else if (e.opcode == 0xCA) ++loopAgain;
    }
    modelLast = std::max(modelLast, tr.endTick);
    std::printf("  t%zu model_end=%-6d events=%-4zu expanded_end=%-6d truncated=%d  C8=%d C9=%d CA=%d "
                "firstC8=%d lastC8=%d loopsFlag=%d\n",
                t, tr.endTick, tr.events.size(), expanded.trackLastTick(t),
                expanded.tracks[t].truncated ? 1 : 0, loops, loopUntil, loopAgain, firstC8, lastC8,
                tr.loops ? 1 : 0);
  }
  std::printf("model lastTick=%d expanded lastTick=%d musicLastTick=%d\n", modelLast, expanded.lastTick,
              expanded.musicLastTick);
  std::printf("\ndecoded track ends / loop state:\n");
  for (std::size_t t = 0; t < song.value.tracks.size(); ++t) {
    const auto& tr = song.value.tracks[t];
    std::printf("  f5 t%zu start=%04X endTick=%-6d loopsForever=%d loopAddress=%04X loopTick=%d notes=%zu "
                "events=%zu unresolved=%d\n",
                t, tr.startAddress, tr.endTick, tr.loopsForever ? 1 : 0, tr.loopAddress, tr.loopTick,
                tr.notes.size(), tr.events.size(), tr.stoppedOnUnresolvedJump ? 1 : 0);
  }

  // tempo map
  std::printf("\ntempo events (model): ");
  for (const auto& tr : seq.value.tracks) {
    for (const auto& e : tr.events) {
      if (e.opcode == 0xE8 || e.opcode == 0xE9) {
        std::printf("[t%zu %02X %s tick=%d period=%u] ", &tr - seq.value.tracks.data(), e.opcode,
                    e.mnemonic, e.tick, static_cast<unsigned>(e.raw[0] | (e.raw[1] << 8)));
      }
    }
  }
  std::printf("\n");
  return 0;
}
