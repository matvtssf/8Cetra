// EVERY CONVERTED EVENT'S OPERAND WIDTH, AGAINST THE TABLE THE DECODER WALKS BY.
//
// WHY THIS TEST EXISTS, and it is a specific failure rather than a principle. The FF5 -> FF7 converter emitted
// `0xA4 PitchSlide` with THREE operands and `0xBC PanLfo` with THREE, while the table in `akao_seq.cpp` -- the one
// the decoder and the player both read -- says TWO for each (docs/02 section 4 spells them out: `A4 PitchSlide
// (length, signed semitones)`, `BC PanLfo (rate, shape)`). The decoder consumes operands by that table, so the
// stray byte was read as the NEXT OPCODE and the track desynced from the first pitch slide or pan LFO onward,
// while the file still encoded and still played. MEASURED on 218 "The Silent Beyond": the pre-fix export was
// REFUSED by `psfinfo --voice-trace` with `error: UnknownOpcode: track 5: opcode 0xFF has no established
// meaning`, and the whole test suite was GREEN with both rows wrong.
//
// So the check that was missing is here: convert the corpus and require every emitted command's operand count to
// equal the table's. It is deliberately at the OUTPUT level, after the conversion, so it catches a wrong width in
// any opcode however it was produced -- the source-level audit that found these two is a separate scratch tool.
//
// Needs `FF5SNES/*.spc`; exits 3 (CTest SKIP) on a tree without them, like the other FF5 tests.

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> readFile(const std::filesystem::path& path, bool* ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *ok = false;
    return {};
  }
  *ok = true;
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  namespace akao = akseq::codec::akao;
  namespace snes = akseq::codec::snes;
  const std::string dir = AKSEQ_FF5_DIR;
  if (!std::filesystem::exists(dir)) {
    std::printf("SKIP: no FF5SNES fixtures at %s\n", dir.c_str());
    return 3;
  }
  std::vector<std::filesystem::path> files;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    // `ff5_bank` excludes the FF6-derived files that live in this folder for the same reason: they are not FF5
    // snapshots and would fail to convert for a reason that has nothing to do with an operand width.
    if (entry.path().extension() == ".spc" &&
        entry.path().filename().string().rfind("ff6", 0) != 0) {
      files.push_back(entry.path());
    }
  }
  if (files.size() < 60) {
    std::printf("SKIP: only %zu .spc fixtures\n", files.size());
    return 3;
  }
  std::sort(files.begin(), files.end());

  std::printf("ff5_opcode_widths: %zu snapshot(s), two option sets each\n", files.size());
  std::size_t songs = 0;
  std::size_t events = 0;
  std::size_t commands = 0;
  std::size_t widthFailures = 0;
  std::size_t unknownFailures = 0;
  std::size_t unparsed = 0;
  int reported = 0;

  for (int pass = 0; pass < 2; ++pass) {
    snes::Ff5ConvertOptions options{};
    // PASS 1 is the mapped path; PASS 2 is the REPLACE-SOUNDBANK path the user's FF5 import takes, which is the
    // one that emits the instrument ids as programs. Both go through the same command emissions, so both are
    // checked rather than assuming they agree.
    if (pass == 1) options.useSampleIdsAsPrograms = true;
    for (const auto& path : files) {
      bool ok = false;
      const std::vector<std::uint8_t> bytes = readFile(path, &ok);
      if (!ok) continue;
      auto seq = snes::decodeFf5SpcToFf7(bytes, options);
      if (!seq.ok()) {
        ++unparsed;
        std::printf("  FAIL %s does not convert: %s\n", path.filename().string().c_str(),
                    seq.error.detail.c_str());
        continue;
      }
      ++songs;
      for (std::size_t t = 0; t < seq->tracks.size(); ++t) {
        for (const auto& event : seq->tracks[t].events) {
          ++events;
          // A byte below 0xA0 is a note/tie/rest and never reaches the table: its operands are packed into the
          // opcode byte itself, so it is not a width question.
          if (event.opcode < 0xA0) continue;
          ++commands;
          const akao::OpcodeInfo info = akao::opcodeInfo(event.opcode);
          if (!info.known) {
            ++unknownFailures;
            if (reported++ < 12) {
              std::printf("  FAIL %s track %zu: opcode 0x%02X is not in the decoder's table\n",
                          path.filename().string().c_str(), t, static_cast<unsigned>(event.opcode));
            }
            continue;
          }
          if (info.operands != event.operandBytes) {
            ++widthFailures;
            if (reported++ < 12) {
              std::printf("  FAIL %s track %zu: 0x%02X %s emitted with %u operand(s), the table says %u\n",
                          path.filename().string().c_str(), t, static_cast<unsigned>(event.opcode),
                          info.mnemonic, static_cast<unsigned>(event.operandBytes),
                          static_cast<unsigned>(info.operands));
            }
          }
        }
      }
    }
  }

  std::printf("  %zu conversion(s), %zu event(s), %zu command(s) checked\n", songs, events, commands);
  std::printf("  width mismatches %zu, opcodes missing from the table %zu, songs that would not convert %zu\n",
              widthFailures, unknownFailures, unparsed);
  const std::size_t failures = widthFailures + unknownFailures + unparsed;
  std::printf("ff5_opcode_widths: %s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}
