// Akao Sequencer -- THE OPCODE-WIDTH GATE: no converter may emit an FF7 opcode whose operand width
// disagrees with the decoder's own table.
//
// =============================================================================================
// WHY THIS TEST EXISTS. IT IS A POST-MORTEM WITH AN ASSERTION IN IT.
// =============================================================================================
//
// The FF6 converter emitted THIRTEEN wrong FF7 opcodes out of twenty-three. Two of them were wrong by
// OPERAND WIDTH (`0xA6`/`0xA7` were given one operand where the table says OctaveUp/OctaveDown take
// none; `0xC0` was given a 16-bit "cents" pair where the table says Transpose takes one signed
// semitone). A width error is the worst kind here, because it is not confined to its own command: the
// decoder consumes operands BY THE TABLE'S WIDTHS, so the byte after the last real operand is read as
// the NEXT OPCODE, and every event after it in that track is decoded as something else. The sequence
// still encoded, still passed the full suite, still satisfied the PSF oracle's `akaoDetected` check, and
// still played -- as the wrong music. What caught it was comparing emitted opcodes against the table by
// hand; this test is that comparison, permanent.
//
// =============================================================================================
// WHAT IT CHECKS, AND ON WHAT
// =============================================================================================
//
// For the FF6 ROM path (the conversion this project just built), through the production entry point:
//
//   1. every event's opcode is KNOWN to the table -- no byte that VGMTrans maps to EVENT_UNIMPLEMENTED,
//      which would stop a real driver's walk dead;
//   2. every event's `operandBytes` EQUALS the table's width for that opcode. This is the assertion the
//      thirteen defects would each have failed;
//   3. the table itself is SELF-CONSISTENT at the bytes the converters actually emit: `0xA6`/`0xA7` take
//      zero operands, `0xC0` takes one. Those three are named explicitly rather than left implicit,
//      because they are the exact bytes that were wrong and a future edit to the table should have to
//      face them.
//
// It walks ALL 77 songs rather than a sample: the defects were per-command, and a command that appears
// in one song appears in few, so a spot check would have missed most of them.
//
// IT NEEDS THE ROM, so it exits 3 and CTest reports SKIP when the fixture is absent -- the same
// convention `ff5_decode` uses.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
  using namespace akseq;
  using namespace akseq::codec::snes;

  const std::string romPath = std::string(AKSEQ_FF6_DIR) + "/Final Fantasy VI (Japan).sfc";
  std::vector<std::uint8_t> rom = readFile(romPath);
  if (rom.empty()) {
    std::printf("opcode_widths: SKIP - %s not present\n", romPath.c_str());
    return 3;
  }

  // ---- 1. THE TABLE ITSELF, at the bytes that were wrong -----------------------------------------
  //
  // Stated as facts about the table so a future edit to `kOpTable` has to face them. Each was a real
  // defect in the FF6 converter, and each is the reason the gate is worth having.
  {
    const akseq::codec::akao::OpcodeInfo octaveUp = akseq::codec::akao::opcodeInfo(0xA6);
    Check(octaveUp.known && octaveUp.operands == 0,
          "0xA6 is OctaveUp with ZERO operands (the converter gave it one: TWO commands from one)");
    const akseq::codec::akao::OpcodeInfo octaveDown = akseq::codec::akao::opcodeInfo(0xA7);
    Check(octaveDown.known && octaveDown.operands == 0,
          "0xA7 is OctaveDown with ZERO operands (the converter gave it one)");
    const akseq::codec::akao::OpcodeInfo transpose = akseq::codec::akao::opcodeInfo(0xC0);
    Check(transpose.known && transpose.operands == 1,
          "0xC0 is Transpose with ONE operand (the converter gave it a 16-bit pair)");
    const akseq::codec::akao::OpcodeInfo panFade = akseq::codec::akao::opcodeInfo(0xAB);
    Check(panFade.known && std::string(panFade.mnemonic) == "PanFade",
          "0xAB is PanFade, NOT Tuning (the converter emitted it for FF6's $DB tuning command)");
    const akseq::codec::akao::OpcodeInfo tuning = akseq::codec::akao::opcodeInfo(0xD8);
    Check(tuning.known && std::string(tuning.mnemonic) == "Tuning" && tuning.operands == 1,
          "0xD8 is Tuning with one operand, which is where a tuning command belongs");
    // A byte the walk must never be handed.
    Check(!akseq::codec::akao::opcodeInfo(0xE0).known,
          "0xE0 is EVENT_UNIMPLEMENTED and is reported as unknown rather than given a width");
  }

  // ---- 2. EVERY SONG'S EVERY EVENT ----------------------------------------------------------------
  std::size_t songs = 0;
  std::size_t events = 0;
  std::size_t unknownOpcodes = 0;
  std::size_t widthMismatches = 0;
  std::string firstUnknown;
  std::string firstMismatch;

  for (std::size_t i = 0; i < kFf6RomSongCount; ++i) {
    const auto seq = decodeFf6RomSongToFf7(rom, i);
    if (!seq.ok()) continue;
    ++songs;
    for (const akseq::codec::akao::Track& track : seq.value.tracks) {
      for (const akseq::codec::akao::Event& e : track.events) {
        ++events;
        // Notes/ties/rests have no table entry and carry no operand bytes; the table covers 0xA0..0xFF.
        const akseq::codec::akao::OpcodeInfo info = akseq::codec::akao::opcodeInfo(e.opcode);
        if (!info.known) {
          // A note opcode is below 0xA0 and legitimately unknown to the table. Anything at or above it
          // that the table does not know is a byte the driver would stop on.
          if (e.opcode >= 0xA0) {
            ++unknownOpcodes;
            if (firstUnknown.empty()) {
              firstUnknown = std::string(kFf6RomSongs[i].title) + ": opcode 0x" +
                             std::to_string(static_cast<int>(e.opcode)) + " (" + e.mnemonic + ")";
            }
          }
          continue;
        }
        if (e.operandBytes != info.operands) {
          ++widthMismatches;
          if (firstMismatch.empty()) {
            firstMismatch = std::string(kFf6RomSongs[i].title) + ": 0x" +
                            std::to_string(static_cast<int>(e.opcode)) + " '" + e.mnemonic +
                            "' carries " + std::to_string(static_cast<int>(e.operandBytes)) +
                            " operand byte(s), the table says " + std::to_string(info.operands);
          }
        }
      }
    }
  }

  Check(songs == kFf6RomSongCount, "every FF6 ROM song converted (" + std::to_string(songs) + " of " +
                                       std::to_string(kFf6RomSongCount) + ")");
  // A conversion that produced almost nothing would pass the two checks below trivially.
  Check(events > 100000, "the walk saw a plausible number of events (" + std::to_string(events) + ")");
  Check(unknownOpcodes == 0, "no emitted opcode is one the table does not know" +
                                 (firstUnknown.empty() ? std::string() : (" - first: " + firstUnknown)));
  Check(widthMismatches == 0,
        "every emitted opcode's operand width matches the table" +
            (firstMismatch.empty() ? std::string() : (" - first: " + firstMismatch)));

  std::printf("opcode_widths: %d check(s), %d failure(s); %zu song(s), %zu event(s), "
              "%zu unknown opcode(s), %zu width mismatch(es)\n",
              g_checks, g_failures, songs, events, unknownOpcodes, widthMismatches);
  return g_failures == 0 ? 0 : 1;
}
