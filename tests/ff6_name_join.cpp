// =====================================================================================================
// WP-B: THE FF6 TRACK LIST'S SAMPLE NAMES MUST BE THE LIBRARY ROWS THE SNAPSHOT'S DIRECTORY LOADS.
// =====================================================================================================
//
// THE USER'S REPORT: an FF6 `.spc`'s track list shows the wrong sample names -- not the game's own
// library names for the samples the snapshot actually has. Two independent faults were measured on
// the pre-fix tree (docs/175 WP-B, 2026-11-12):
//
//   1. THE TITLE JOIN. `snapshotSampleNames()` (core/src/play/snes_auto_bank.cpp) identified the song
//      by matching the `.spc` ID666 title against the FF5 table FIRST and then the FF6 table, first
//      match wins. So an FF6 snapshot whose title happens to suffix-match an FF5 title joined the
//      WRONG GAME'S library: `106 Fanfare` ("Fanfare") took the FF5 "Victory's Fanfare" slot map,
//      `316 The Prelude` took FF5's "The Prelude", `124 The Decisive Battle` / `303 The Fierce
//      Battle` took the FF5 songs of the same name -- 9 of the 166 FF6 fixtures.
//   2. THE UNION/MISSING TITLES. Sixteen FF6 fixtures have no title the old rule can join: the union
//      captures `314b`/`314c` ("Dancing Mad (part 2/3)"), `315b` ("Ending Theme (part 2)") and
//      `3.15 - Ending theme #2 fixed for TSSF` (ID666 "3.15 - Ending Theme #2"), `999 Strong Wind`
//      ("Strong Wind"), `999 Train` (EMPTY ID666), `216 uh` (ID666 `"??"`), plus the two composites
//      (`999 Dancing Mad (Full)`, `ff6-b01`) and the foreign V4 driver snapshot. A failed join means
//      NO names at all: the track list falls back to the FF7 catalogue, or to `Sample NN`.
//
// THE FIX THIS FILE PINS, in two halves:
//   * the song is identified by its DRIVER PROBE first (an FF6 snapshot never joins the FF5 table),
//     then by a STRICT title rule -- exact, else the exact remainder after the ROM catalogue token
//     (`^\d+[a-z]?\s+`), with the multi-snapshot unions named explicitly -- and an ambiguous title
//     gets NO join rather than another song's rows;
//   * every loaded sample is also named from its OWN content: the DIR page ($5D << 8) is walked to
//     each slot's END block and fingerprinted against `kFf6SampleContentIds` (generated from
//     `library/banks/ff6.sample_library.json`), which recovers the library row the slot really holds.
//     That is how an untitled capture such as `999 Train` gets the unioned `116` rows.
//
// WHAT IT ASSERTS, in order:
//   1. the cited fixtures' bank rows carry the names of the ROM ordinal the extraction assigned them
//      (`kFf6SlotMap[ordinal]` -> `ff6LibraryName`): 313 Last Dungeon, 106 Fanfare, 999 Train,
//      315b/3.15 (the unioned 315 row), 999 Strong Wind, 314b/314c, 316 The Prelude, 124, 303;
//   2. every fixture in FF6SNES/ -- corpus-wide -- names each articulation with the library row its own
//      DIR start's content identifies: "the list names match the library rows the directory loads";
//   3. (added with the fix) the title resolver itself: exact/remainder/union/ambiguous cases.
//
// THE REGRESSION PROPERTY. On the pre-fix tree section 1 fails for 106 Fanfare (FF5 names), 999 Train
// (no names: `Sample NN`), 315b/3.15 (no names), 314b/c, 999 Strong Wind, 316/124/303 (FF5 names),
// and section 2 fails for every one of those fixtures (and for `216 uh`). Fixture-backed: exits 3
// (CTest SKIP) when FF6SNES/ is absent, the repo's convention.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/snes/ff6_rom_songs_generated.h"  // kFf6RomSongs: the ordinals these names key on
#include "akseq/codec/snes/ff6_sample_content_ids_generated.h"  // the content key the DIR walk recovers
#include "akseq/codec/snes/ff6_slot_map_generated.h"   // kFf6SlotMap / ff6LibraryRowFor
#include "akseq/codec/snes/ff6_snapshot_song.h"        // ff6SnapshotSongIndex: the strict title resolver
#include "akseq/codec/snes/ff6_spc_encode.h"           // probeFf6SpcAram: is this snapshot native FF6?
#include "akseq/codec/snes/snes_sample_names_generated.h"  // ff6LibraryName
#include "akseq/codec/snes/snes_spc.h"                 // SpcSnapshot: the DIR page and DSP registers
#include "akseq/play/akao_bank.h"                      // buildSnesSpcSlotBankForImport

#ifndef AKSEQ_FF6_DIR
#define AKSEQ_FF6_DIR "FF6SNES"
#endif

namespace {

namespace snes = akseq::codec::snes;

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

// ---- THE INDEPENDENT SIDE: the snapshot's OWN directory, walked and content-keyed -------------------
//
// This is deliberately a SECOND implementation of the walk (the production code walks the same page
// in `snapshotSampleNames`): if the test called the production walker, a bug in the walker would
// agree with itself. The fingerprint is the generator's own FNV-1a 64, over the whole BRR stream.

std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes) {
  std::uint64_t value = 0xCBF29CE484222325ULL;
  for (const std::uint8_t byte : bytes) {
    value ^= byte;
    value *= 0x100000001B3ULL;
  }
  return value;
}

struct WalkedSlot {
  int slot = 0;
  std::uint32_t start = 0;
  std::uint32_t loop = 0;
  std::vector<std::uint8_t> brr;  // directory start through the END-flagged block
};

std::vector<WalkedSlot> walkDirectory(std::span<const std::uint8_t> spc) {
  std::vector<WalkedSlot> out;
  const auto parsed = snes::SpcSnapshot::fromBytes(spc);
  if (!parsed.ok()) return out;
  const auto aram = parsed.value.aram();
  const auto dsp = parsed.value.dsp();
  const std::uint32_t base = static_cast<std::uint32_t>(dsp[0x5Du]) << 8;
  if (base + 4u * 48u > aram.size()) return out;
  for (int slot = 0; slot < 48; ++slot) {
    const std::size_t at = static_cast<std::size_t>(base) + 4u * static_cast<std::size_t>(slot);
    WalkedSlot walked;
    walked.slot = slot;
    walked.start = static_cast<std::uint32_t>(aram[at] | (aram[at + 1] << 8));
    walked.loop = static_cast<std::uint32_t>(aram[at + 2] | (aram[at + 3] << 8));
    if (walked.start == 0 || walked.start == 0xFFFFu) continue;
    std::uint32_t pos = walked.start;
    if (pos + 9u > aram.size()) continue;
    bool ended = false;
    while (pos + 9u <= aram.size()) {
      walked.brr.insert(walked.brr.end(), aram.begin() + pos, aram.begin() + pos + 9);
      const bool end = (aram[pos] & 1u) != 0;
      pos += 9u;
      if (end) {
        ended = true;
        break;
      }
    }
    if (!ended) walked.brr.clear();
    out.push_back(std::move(walked));
  }
  return out;
}

// The library position a walked BRR stream is, or -1. A hit needs BOTH the length and the 64-bit
// fingerprint, the same two-key rule the production lookup uses.
int contentPosition(std::span<const std::uint8_t> brr) {
  if (brr.empty()) return -1;
  const std::uint64_t fingerprint = fnv1a64(brr);
  for (std::size_t position = 0; position < snes::kFf6SampleContentIdCount; ++position) {
    const snes::Ff6SampleContentId& id = snes::kFf6SampleContentIds[position];
    if (static_cast<std::size_t>(id.lengthBytes) == brr.size() && id.fnv1a64 == fingerprint) {
      return static_cast<int>(position);
    }
  }
  return -1;
}

// The name the ROM ordinal's slot map publishes for a program/slot, empty when it has none.
std::string ordinalSlotName(int ordinal, int slot) {
  const std::int16_t row = snes::ff6LibraryRowFor(ordinal, slot);
  if (row < 1) return {};
  return std::string(snes::ff6LibraryName(static_cast<int>(row) - 1));
}

// A bank's row for a program/slot, or `bank.articulations.size()` when it has none.
std::size_t rowForSlot(const akseq::play::AkaoBank& bank, int slot) {
  const std::size_t row = bank.articulationForProgram(slot);
  return row < bank.articulationNames.size() ? row : bank.articulationNames.size();
}

// ---- 1. THE CITED FIXTURES: the bank rows carry the extraction ordinal's library names -------------
//
// Why these fixtures: 313 is WP-B's stated acceptance fixture; 106/124/303/316 are the FF5-table-first
// wrong-game joins; 999 Train / 315b / 3.15 / 314b / 314c / 999 Strong Wind are the union/missing-title
// captures the content walk has to rescue; 999 Unused Fanfare is the decoy "Fanfare" used to be
// suffix-matched to, so it pins that the decoy still names ITS OWN rows after the stricter rule.
void checkCitedFixtureRows(const char* stem, int ordinal) {
  const std::vector<std::uint8_t> bytes = readFile(std::filesystem::path(AKSEQ_FF6_DIR) / (std::string(stem) + ".spc"));
  if (bytes.empty()) {
    check(false, std::string("fixture ") + stem + ".spc is present");
    return;
  }
  std::string detail;
  const std::shared_ptr<const akseq::play::AkaoBank> bank =
      akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
  if (bank == nullptr) {
    check(false, std::string(stem) + ": the slot bank builds (" + detail + ")");
    return;
  }
  std::size_t named = 0;
  std::size_t mismatches = 0;
  std::size_t absentRows = 0;
  std::string firstMismatch;
  for (const WalkedSlot& walked : walkDirectory(bytes)) {
    const std::string expected = ordinalSlotName(ordinal, walked.slot);
    if (expected.empty()) continue;
    const std::size_t row = rowForSlot(*bank, walked.slot);
    if (row >= bank->articulationNames.size()) {
      // A short sample can be dropped from the bank before it is named; that is a pre-existing
      // fixture limitation and not a name join, so it is counted rather than failed.
      ++absentRows;
      continue;
    }
    ++named;
    if (bank->articulationNames[row] != expected) {
      ++mismatches;
      if (firstMismatch.empty()) {
        firstMismatch = "slot " + std::to_string(walked.slot) + " shows '" + bank->articulationNames[row] +
                        "', expected '" + expected + "'";
      }
    }
  }
  check(named > 0, std::string(stem) + ": the bank names at least one song slot (" + std::to_string(named) + ")");
  check(mismatches == 0, std::string(stem) + ": every named slot carries the library name of ordinal " +
                             std::to_string(ordinal) + " [" + snes::kFf6RomSongs[ordinal].title + "] (" +
                             std::to_string(mismatches) + " mismatch(es)" +
                             (firstMismatch.empty() ? "" : ": " + firstMismatch) + ")");
  if (absentRows != 0) {
    std::printf("    note: %s has %zu mapped slot(s) with no bank row (short-sample drops)\n", stem, absentRows);
  }
}

// ---- 2. CORPUS-WIDE: every articulation's name is the row its own DIR start's content identifies ---
//
// This is the WP-B acceptance stated in the user's terms: the list's names ARE the library rows the
// directory loads. It uses no ordinal at all -- only the snapshot's DIR walk and the content key --
// so it also covers the captures whose title says nothing (`999 Train`) and the composites whose
// title names no single song (`999 Dancing Mad (Full)`).
void checkCorpusNamesMatchLoadedRows() {
  std::size_t fixtures = 0;
  std::size_t namedRows = 0;
  std::size_t mismatches = 0;
  std::size_t unnamedRows = 0;
  std::size_t nonFf6Fixtures = 0;
  std::string firstMismatch;
  for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path(AKSEQ_FF6_DIR))) {
    if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
    const std::vector<std::uint8_t> bytes = readFile(entry.path());
    if (bytes.empty()) continue;
    // THE NAMING CONTRACT IS FF6'S. A foreign V4 driver snapshot in this directory (excluded from the
    // library's own counts) must not be named with FF6's rows -- borrowing one game's vocabulary for
    // another is the failure the CT route's gate exists for -- so it is out of scope here, stated rather
    // than silently counted.
    const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
    if (!parsed.ok()) continue;
    const auto probe = snes::probeFf6SpcAram(parsed.value.aram());
    if (!probe.isFf6 || probe.variant != snes::Ff6Variant::FinalFantasy6) {
      ++nonFf6Fixtures;
      continue;
    }
    std::string detail;
    const std::shared_ptr<const akseq::play::AkaoBank> bank =
        akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
    if (bank == nullptr) continue;  // a named pre-existing fixture limitation, not a naming claim
    ++fixtures;
    std::map<std::uint32_t, std::string> nameByStart;
    for (const WalkedSlot& walked : walkDirectory(bytes)) {
      const int position = contentPosition(walked.brr);
      if (position < 0) continue;
      nameByStart.emplace(walked.start, std::string(snes::ff6LibraryName(position)));
    }
    for (std::size_t row = 0; row < bank->articulationNames.size(); ++row) {
      const std::uint32_t sourceOffset = bank->articulations[row].sourceBrrOffset;
      if (sourceOffset < 0x100u) continue;
      const auto named = nameByStart.find(sourceOffset - 0x100u);
      if (named == nameByStart.end() || named->second.empty()) {
        ++unnamedRows;
        continue;
      }
      ++namedRows;
      if (bank->articulationNames[row] != named->second) {
        ++mismatches;
        if (firstMismatch.empty()) {
          firstMismatch = entry.path().filename().string() + " row " + std::to_string(row) + " shows '" +
                          bank->articulationNames[row] + "', its loaded row is '" + named->second + "'";
        }
      }
    }
  }
  check(fixtures >= 100, "at least 100 FF6 fixtures build a slot bank (seen: " + std::to_string(fixtures) + ")");
  check(namedRows >= 2000, "the corpus names a substantial set of loaded rows (" + std::to_string(namedRows) + ")");
  check(mismatches == 0, "every loaded row's bank name is that row's library name (" +
                             std::to_string(mismatches) + " mismatch(es) over " +
                             std::to_string(namedRows) + " named row(s)" +
                             (firstMismatch.empty() ? "" : ": " + firstMismatch) + ")");
  if (unnamedRows != 0) {
    std::printf("    note: %zu bank row(s) had no content-keyed loaded row (foreign or dropped content)\n",
                unnamedRows);
  }
  if (nonFf6Fixtures != 0) {
    std::printf("    note: %zu fixture(s) skipped as not native Final Fantasy VI snapshots\n", nonFf6Fixtures);
  }
}

}  // namespace

int main() {
  std::printf("ff6_name_join: an FF6 track list must name the library rows the snapshot's directory loads\n");
  const std::filesystem::path fixtureDir(AKSEQ_FF6_DIR);
  if (!std::filesystem::is_directory(fixtureDir)) {
    std::printf("SKIP: %s is absent, so the fixture-backed name join cannot be measured\n",
                fixtureDir.string().c_str());
    return 3;  // the repo's CTest SKIP convention
  }
  std::printf("1. the cited fixtures name their extraction ordinal's library rows\n");
  // `kFf6RomSongs` positions: measured by the extraction (scratch/ff6/rom_song_table.json
  // primary/aliases -> the library's `slotsBySong` keys), stated as literals so a reorder of the
  // generated table is a visible failure, not a silently different expectation.
  checkCitedFixtureRows("313 Last Dungeon", 71);
  checkCitedFixtureRows("106 Fanfare", 40);
  checkCitedFixtureRows("999 Unused Fanfare", 34);
  checkCitedFixtureRows("999 Train", 29);                    // the unioned 116 row (empty ID666 title)
  checkCitedFixtureRows("315b Ending Theme (part 2)", 76);   // the unioned 3.15 row
  checkCitedFixtureRows("3.15 - Ending theme #2 fixed for TSSF", 76);
  checkCitedFixtureRows("314b Dancing Mad (part 2)", 52);    // the unioned 314a row
  checkCitedFixtureRows("314c Dancing Mad (part 3)", 52);
  checkCitedFixtureRows("999 Strong Wind", 50);              // the unioned 999 Rumbling row
  checkCitedFixtureRows("316 The Prelude", 0);
  checkCitedFixtureRows("124 The Decisive Battle", 16);
  checkCitedFixtureRows("303 The Fierce Battle", 44);
  std::printf("2. corpus-wide: the list's names are the library rows the directory loads\n");
  checkCorpusNamesMatchLoadedRows();
  std::printf("3. the ID666 title resolver: exact / unique remainder / union aliases, ambiguity = no join\n");
  // The cited cases the pre-fix join got wrong, plus the decoys and the titles that must NOT join. The
  // ordinals are `kFf6RomSongs` positions; they are literals so a reorder of the generated table fails here
  // rather than silently changing the expectation.
  struct TitleCase {
    const char* title;
    int ordinal;  // -1 = no join
  };
  const TitleCase titleCases[] = {
      {"Last Dungeon", 71},
      {"Fanfare", 40},              // NOT the decoy "999 Unused Fanfare" (34)
      {"Unused Fanfare", 34},
      {"The Prelude", 0},           // an FF5 title too: the caller's probe gate keeps the games apart
      {"Train", 29},                // union alias (ff6-s05, the 999 Train capture)
      {"Strong Wind", 50},          // union alias (999 Rumbling)
      {"Dancing Mad (part 2)", 52}, // union alias (314a's ordinal)
      {"Dancing Mad (part 3)", 52},
      {"Ending Theme (part 2)", 76},  // union alias (the corrected 3.15 capture)
      {"3.15 - Ending Theme #2", 76},
      {"Opening Theme (part 2)", 18},  // exact-remainder: table title "101b Opening Theme (part 2)"
      {"Dancing Mad (Full)", -1},    // composite of 314a-314e: no single ROM song
      {"", -1},                      // 999 Train: named by content, never by an empty title
      {"??", -1},
  };
  for (const TitleCase& testCase : titleCases) {
    const int got = snes::ff6SnapshotSongIndex(testCase.title);
    check(got == testCase.ordinal,
          std::string("title '") + testCase.title + "' -> ordinal " + std::to_string(testCase.ordinal) +
              (got == testCase.ordinal ? "" : " (got " + std::to_string(got) + ")"));
  }
  if (g_failures == 0) {
    std::printf("ff6_name_join: all checks passed\n");
    return 0;
  }
  std::printf("ff6_name_join: %d failure(s)\n", g_failures);
  return 1;
}
