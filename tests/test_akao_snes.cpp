// Unit test for SNES AKAO V1 decoder and FF7 converter.

#include "akseq/codec/snes/akao_snes_v1.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    ++g_failures;
    std::printf("  FAIL: %s\n", msg);
  }
}

std::vector<std::uint8_t> loadFile(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

}  // namespace

int main() {
  std::printf("test_akao_snes: SNES AKAO V1 ROM and sequence decoder\n");

  // 1. Synthetic ROM tests
  {
    std::vector<std::uint8_t> dummy(1024, 0);
    auto info = akseq::codec::snes::probeSnesRom(dummy);
    check(!info.valid, "dummy buffer is not a valid ROM");
    check(akseq::codec::snes::listSnesSongs(dummy).empty(), "dummy buffer lists no songs");
  }

  // 2. Real ROM tests if present
  const std::filesystem::path romCandidates[] = {
      "I:/Emulators/SNES/ROMs/Final Fantasy IV (Japan).sfc",
      "I:/Emulators/SNES/ROMs/Final Fantasy II (USA).sfc",
  };

  std::vector<std::uint8_t> romBytes;
  for (const auto& path : romCandidates) {
    if (std::filesystem::exists(path)) {
      romBytes = loadFile(path);
      if (!romBytes.empty()) {
        std::printf("  Testing with ROM: %s (%zu bytes)\n", path.string().c_str(), romBytes.size());
        break;
      }
    }
  }

  if (romBytes.empty()) {
    std::printf("  (ROM files not found on drive, skipping real ROM checks)\n");
    std::printf("checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
    return g_failures == 0 ? 0 : 1;
  }

  auto info = akseq::codec::snes::probeSnesRom(romBytes);
  check(info.valid, "ROM identified as valid FF4/FF2 SNES");
  check(info.songCount == 70, "ROM song count is 70");
  check(info.sampleCount == 22, "ROM global instrument count is 22");

  auto songs = akseq::codec::snes::listSnesSongs(romBytes);
  check(songs.size() == 70, "listSnesSongs returned 70 song entries");

  // Verify Song 21 (The Prelude)
  bool foundPrelude = false;
  for (const auto& s : songs) {
    if (s.index == 21) {
      foundPrelude = true;
      check(s.title == "The Prelude", "Song 21 is The Prelude");
      check(s.length > 500, "Song 21 has sequence data");
      check(!s.sampleIds.empty(), "Song 21 references instrument samples");
      break;
    }
  }
  check(foundPrelude, "Song 21 found in catalog");

  // Decode Song 21 to FF7 Sequence
  akseq::codec::snes::SnesConvertOptions opts{};
  opts.convertSwellsToExpressionFade = true;
  opts.reverbType = 7;
  auto decoded = akseq::codec::snes::decodeSnesSongToFf7(romBytes, 21, opts);
  check(decoded.ok(), "Song 21 decoded successfully to FF7 Sequence");

  if (decoded.ok()) {
    const auto& seq = decoded.value;
    check(seq.ppqn == 48, "Sequence PPQN is 48");
    check(seq.reverbType == 7, "Sequence reverbType is 7");
    check(seq.tracks.size() >= 8, "Sequence has 8 tracks");

    std::size_t totalNotes = 0;
    bool sawA3 = false;
    for (const auto& trk : seq.tracks) {
      for (const auto& ev : trk.events) {
        if (ev.category == akseq::codec::akao::Category::Note) {
          ++totalNotes;
          if (ev.key == 58) sawA3 = true; // A#3
        }
      }
    }
    check(totalNotes > 50, "Song 21 has notes");
    check(sawA3, "Song 21 has A#3 note (Prelude opening arpeggio)");
  }

  // Also test Song 01 (Red Wings)
  auto decodedRedWings = akseq::codec::snes::decodeSnesSongToFf7(romBytes, 1, opts);
  check(decodedRedWings.ok(), "Song 01 (Red Wings) decoded successfully");

  std::printf("checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
