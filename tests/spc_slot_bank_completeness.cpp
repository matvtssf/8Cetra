// =====================================================================================================
// THE FF5/FF6 `.spc` SLOT BANK MUST CONTAIN EVERY PROGRAM SLOT THE SNAPSHOT'S DIRECTORY NAMES.
// =====================================================================================================
//
// THE USER'S REPORT, second half: "a number of SPC files I load like FF4, FF5 and FF6 where the samples don't
// load correctly" when loaded from an SPC folder, while opening the SNES ROM sounds fine.
//
// THE MEASURED CAUSE (2026-10-25, scratch/spc-parity/): `extractSnesBrrBankFromSpc` anchored on the SINGLE
// longest packed BRR chain in the DSP directory -- the run of samples packed flush behind the boot block. On a
// snapshot whose music samples sit behind a gap in ARAM the chain stopped at the eight resident SFX slots, so
// the slot bank held rows 0..7 only, and `AkaoBank::articulationForProgram` then answered
// `program % articulationCount()` for every music program: the WRONG SAMPLE with no error. The census:
// 10 of 68 FF5 fixtures and 22 of 84 FF6 fixtures built no music slot at all; another 39 and 31 built a
// truncated range. Measured audio (FF6 "The Phantom Forest": correlation 0.553, +385 cents; FF5 "Pirates
// Ahoy!": correlation 0.746), and the app's own `spc-bank:` line said "8 articulation(s) for SRCN slot(s) 0..7".
//
// THE FIX UNDER TEST is the scoped directory read (`SpcDirectoryScope::AllProgramSlots`, snes_brr_bank.h): for
// FF5 and FF6 -- the two families the census found losing their music bank -- every slot in 0..47 that the
// directory names with a valid BRR stream becomes a sample, while CT/RD keep the chain their cartridge-parity
// tests pin. This gate recomputes the snapshot's valid DIR slots INDEPENDENTLY (its own walk over ARAM, using
// only the documented directory rule) and asserts every one resolves through the built bank to a row whose
// `sourceDirSlot` is that slot -- the property "PROGRAM == SLOT" that the whole slot bank exists for.
//
// THE REGRESSION PROPERTY. On the pre-fix tree the two named fixtures fail with rows 0..7 only and programs
// 32..39 unanswered; the corpus census in section 2 fails on the 32 measured fixtures. Fixture-backed: exits 3
// (CTest SKIP) when the fixture directories are absent.
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v1.h"   // kSpcMinSize / the container offsets
#include "akseq/codec/snes/snes_brr_bank.h"  // SpcDirectoryScope, extractSnesBrrBankFromSpc
#include "akseq/codec/snes/snes_spc.h"       // SpcSnapshot
#include "akseq/play/akao_bank.h"            // buildSnesSpcSlotBankForImport, AkaoBank

// THE FIXTURE DIRECTORIES ARE ABSOLUTE, from CMake: a ctest run's working directory is the build tree, so a
// relative "FF5SNES/" would silently find nothing (and a check that finds nothing must fail loudly, not pass).
#ifndef AKSEQ_FF5_DIR
#define AKSEQ_FF5_DIR "FF5SNES"
#endif
#ifndef AKSEQ_FF6_DIR
#define AKSEQ_FF6_DIR "FF6SNES"
#endif
#ifndef AKSEQ_CT_DIR
#define AKSEQ_CT_DIR "CTSNES"
#endif

namespace {

namespace snes = akseq::codec::snes;
namespace play = akseq::play;

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

// THE SNAPSHOT'S VALID PROGRAM SLOTS, recomputed here from the documented directory rule alone: one 4-byte
// (start, loop) entry per slot, the BRR stream from `start` ends on an END-flagged block, and the stream may
// not cross the echo ring's page ($6D). Slots above 47 cannot be an AKAO V3/V4 program (V3 uses 0..42, V4
// 0..47; the S-DSP SRCN operand is six bits), so they are not asserted.
std::vector<std::uint16_t> validProgramSlots(std::span<const std::uint8_t> spc,
                                             std::uint16_t lastProgramSlot) {
  std::vector<std::uint16_t> slots;
  if (spc.size() < snes::kSpcMinSize) return slots;
  const std::span<const std::uint8_t> aram = spc.subspan(0x100u, 0x10000u);
  const std::span<const std::uint8_t> dsp = spc.subspan(0x10100u, 0x80u);
  const std::uint32_t dirBase = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  if (dirBase + 0x400u > 0x10000u) return slots;
  const std::uint32_t echoBase = static_cast<std::uint32_t>(dsp[0x6Du]) << 8;
  for (std::uint32_t slot = 0; slot <= lastProgramSlot; ++slot) {
    const std::uint32_t start = readU16(aram, dirBase + slot * 4u);
    if (start == 0u || start == 0xFFFFu) continue;
    std::uint32_t cursor = start;
    std::uint32_t blocks = 0;
    std::uint8_t last = 0;
    bool ended = false;
    while (cursor + 9u <= 0x10000u) {
      last = aram[cursor];
      cursor += 9u;
      ++blocks;
      if ((last & 1u) != 0u) {
        ended = true;
        break;
      }
      if (blocks > 0x2000u) break;
    }
    if (!ended || blocks == 0u) continue;
    const std::uint32_t length = blocks * 9u;
    if (echoBase >= 0x0200u && start + length > echoBase && echoBase < 0x10000u) continue;
    slots.push_back(static_cast<std::uint16_t>(slot));
  }
  return slots;
}

// Every valid slot resolves to a distinct row that names it as its DIR slot. A missing slot here is the
// `program % articulationCount()` misroute in its measurable form.
std::size_t countUnresolvedSlots(const play::AkaoBank& bank, const std::vector<std::uint16_t>& slots,
                                 std::vector<std::uint16_t>* missing = nullptr) {
  std::size_t unresolved = 0;
  for (const std::uint16_t slot : slots) {
    const std::size_t row = bank.articulationForProgram(static_cast<std::int32_t>(slot));
    const bool names = row < bank.articulations.size() &&
                       bank.articulations[row].sourceDirSlot == static_cast<std::uint16_t>(slot);
    if (!names) {
      ++unresolved;
      if (missing != nullptr) missing->push_back(slot);
    }
  }
  return unresolved;
}

// ---- 1. THE TWO MEASURED CASES, NAMED SO A REGRESSION NAMES THE SONG -------------------------------
void checkNamedCases() {
  std::printf("1. the two measured cases get their music slots back\n");
  struct Case {
    std::filesystem::path path;
    const char* label;
    std::uint16_t lastProgramSlot;              // V3: 0..41, V4: 0..47
    std::vector<std::uint16_t> expectResolved;  // slots the sequence addresses that must resolve
  };
  const Case cases[] = {
      {std::filesystem::path(AKSEQ_FF5_DIR) / "110 Pirates Ahoy!.spc", "FF5 Pirates Ahoy!", 41u,
       {32, 33, 34, 35, 36, 37, 38, 39}},
      {std::filesystem::path(AKSEQ_FF6_DIR) / "115 The Phantom Forest.spc", "FF6 The Phantom Forest", 47u,
       {32, 33, 34, 35, 36, 37, 38}},
  };
  for (const Case& testCase : cases) {
    if (!std::filesystem::exists(testCase.path)) {
      std::printf("    SKIP %s\n", testCase.path.string().c_str());
      continue;
    }
    const std::vector<std::uint8_t> bytes = readFile(testCase.path);
    std::string detail;
    const auto bank = play::buildSnesSpcSlotBankForImport(bytes, &detail);
    check(bank != nullptr, std::string(testCase.label) + ": the slot bank builds");
    if (bank == nullptr) continue;
    std::vector<std::uint16_t> unresolved;
    const std::vector<std::uint16_t> all = validProgramSlots(bytes, testCase.lastProgramSlot);
    check(countUnresolvedSlots(*bank, all, &unresolved) == 0,
          std::string(testCase.label) + ": every one of the snapshot's " + std::to_string(all.size()) +
              " valid DIR slot(s) resolves to its own row (" + std::to_string(unresolved.size()) + " not)");
    std::size_t namedRows = 0;
    for (const std::uint16_t slot : testCase.expectResolved) {
      const std::size_t row = bank->articulationForProgram(slot);
      if (row < bank->articulations.size() && bank->articulations[row].sourceDirSlot == slot) ++namedRows;
    }
    check(namedRows == testCase.expectResolved.size(),
          std::string(testCase.label) + ": the song's music slots resolve (" + std::to_string(namedRows) +
              " of " + std::to_string(testCase.expectResolved.size()) +
              "; the pre-fix bank has rows 0..7 only and none of these)");
    check(bank->articulationCount() > 8,
          std::string(testCase.label) + ": the bank carries more than the resident SFX rows (" +
              std::to_string(bank->articulationCount()) + " articulations)");
  }
}

// ---- 2. THE CORPUS: EVERY FF5 AND FF6 SNAPSHOT, NOT ONLY THE TWO WORST ------------------------------
void checkCorpus() {
  std::printf("2. every FF5/FF6 fixture whose directory names a music slot resolves it\n");
  std::size_t fixtures = 0;
  std::size_t skipped = 0;
  std::size_t unresolvedFixtures = 0;
  std::size_t preFixWouldFail = 0;
  std::size_t musicSlots = 0;
  for (const auto& [folder, lastProgramSlot] :
       {std::pair<std::filesystem::path, std::uint16_t>{AKSEQ_FF5_DIR, std::uint16_t{41u}},
        std::pair<std::filesystem::path, std::uint16_t>{AKSEQ_FF6_DIR, std::uint16_t{47u}}}) {
    std::error_code iterateEc;
    for (const auto& entry :
         std::filesystem::directory_iterator(folder, iterateEc)) {
      if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
      const std::vector<std::uint8_t> bytes = readFile(entry.path());
      const std::vector<std::uint16_t> all = validProgramSlots(bytes, lastProgramSlot);
      std::size_t music = 0;
      for (const std::uint16_t slot : all) {
        if (slot >= 32u) ++music;
      }
      if (music == 0) continue;  // an SFX-only capture: nothing to resolve beyond the resident rows
      musicSlots += music;
      std::string detail;
      const auto bank = play::buildSnesSpcSlotBankForImport(bytes, &detail);
      if (bank == nullptr) {
        ++skipped;  // the pre-existing "every sample shorter than two BRR blocks" fixtures
        continue;
      }
      ++fixtures;
      std::vector<std::uint16_t> unresolved;
      const std::size_t wrong = countUnresolvedSlots(*bank, all, &unresolved);
      if (wrong != 0) {
        ++unresolvedFixtures;
        if (unresolvedFixtures <= 5) {
          std::printf("    FAIL %s: %zu valid DIR slot(s) do not resolve (bank %zu rows); first missing:",
                      entry.path().filename().string().c_str(), wrong, bank->articulationCount());
          for (std::size_t i = 0; i < unresolved.size() && i < 8; ++i) std::printf(" %u", unresolved[i]);
          std::printf("\n");
        }
      }
      // THE PRE-FIX SIGNAL: a bank with eight rows or fewer cannot carry a music slot at all (the resident
      // block is exactly 0..7), which is what 10/68 FF5 and 22/84 FF6 fixtures measured.
      if (bank->articulationCount() <= 8) ++preFixWouldFail;
    }
  }
  std::printf("    corpus: %zu fixture(s) with a music slot, %zu skipped (pre-existing unusable-sample "
              "fixtures), %zu music slot(s) asserted, %zu fixture(s) would have failed pre-fix\n",
              fixtures + skipped, skipped, musicSlots, preFixWouldFail);
  check(fixtures >= 100, "at least 100 FF5/FF6 fixtures with a music slot are present (" +
                             std::to_string(fixtures) + " built)");
  check(unresolvedFixtures == 0,
        "every valid DIR slot resolves in every one of those fixtures (" +
            std::to_string(unresolvedFixtures) + " fixture(s) with an unresolved slot)");
  check(preFixWouldFail == 0,
        "no fixture's bank is the 8-row resident-only bank the pre-fix extractor produced (" +
            std::to_string(preFixWouldFail) + " of " + std::to_string(fixtures) + ")");
}

// ---- 3. THE OTHER SCOPES ARE UNCHANGED (CT's chain is what its parity test pins) ---------------------
void checkOtherScopesUnchanged() {
  std::printf("3. the packed-chain scope still yields the chain CT's parity test compares\n");
  const std::vector<std::uint8_t> ct =
      readFile(std::filesystem::path(AKSEQ_CT_DIR) / "102 Chrono Trigger.spc");
  if (ct.empty()) {
    std::printf("    SKIP CTSNES/102 Chrono Trigger.spc is absent\n");
    return;
  }
  const std::vector<std::uint8_t> ff5 =
      readFile(std::filesystem::path(AKSEQ_FF5_DIR) / "101 Ahead on our Way.spc");
  check(!ff5.empty(), "the FF5 chain fixture is present");
  if (!ff5.empty()) {
    const snes::SnesBrrBank chain =
        snes::extractSnesBrrBankFromSpc(ff5, snes::SpcDirectoryScope::PackedChain);
    const snes::SnesBrrBank all =
        snes::extractSnesBrrBankFromSpc(ff5, snes::SpcDirectoryScope::AllProgramSlots);
    check(chain.samples.size() == 18u,
          "FF5 '101 Ahead on our Way' packed-chain size is still the measured 18 (" +
              std::to_string(chain.samples.size()) + ")");
    check(all.samples.size() >= chain.samples.size(),
          "the all-slots scope is a superset in count (" + std::to_string(all.samples.size()) + " vs " +
              std::to_string(chain.samples.size()) + ")");
  }
  const snes::SnesBrrBank ctChain = snes::extractSnesBrrBankFromSpc(ct, snes::SpcDirectoryScope::PackedChain);
  check(!ctChain.samples.empty(), "CT's packed chain is non-empty (" +
                                      std::to_string(ctChain.samples.size()) + " samples)");
}

}  // namespace

int main() {
  std::printf("spc_slot_bank_completeness: the FF5/FF6 .spc slot bank must carry every program slot\n");
  if (!std::filesystem::exists(std::filesystem::path(AKSEQ_FF5_DIR) / "101 Ahead on our Way.spc") &&
      !std::filesystem::exists(std::filesystem::path(AKSEQ_FF6_DIR) / "101a Opening Theme (part 1).spc")) {
    std::printf("SKIP: neither fixture directory is present, so no snapshot can be checked\n");
    return 3;
  }
  checkNamedCases();
  checkCorpus();
  checkOtherScopesUnchanged();
  if (g_failures == 0) {
    std::printf("spc_slot_bank_completeness: all checks passed\n");
    return 0;
  }
  std::printf("spc_slot_bank_completeness: %d failure(s)\n", g_failures);
  return 1;
}
