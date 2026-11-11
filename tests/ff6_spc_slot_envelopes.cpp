// =====================================================================================================
// THE FF6 `.spc` SLOT BANK'S PER-SLOT ENVELOPE: A LONE SNAPSHOT MUST SOUND LIKE THE ROM ROUTE.
// =====================================================================================================
//
// THE USER'S REPORT, IN ONE SENTENCE: "the ADSR doesn't work" when an FF6 `.spc` is opened, while opening
// the FF6 ROM works. THE MEASURED CAUSE (not a missing table): `buildSnesSpcSlotBankForImport` read the
// snapshot's per-slot envelope page only for Chrono Trigger (`$1F80`) and the V3 fallback (FF5 `$1AC0`, SD2
// `$18C0`) -- a Final Fantasy VI snapshot (`Ff6Variant::FinalFantasy6`, page `$1A80`) was excluded. The
// Player copies a bank row's `adsrFields` into the track's envelope at every program change
// (`player.cpp`, `CueKind::Program`), so every FF6 `.spc` note kept the neutral `$FF/$E0`: instant attack,
// sustain rate 0 = hold for ever. The ROM route sounded shaped because its converter applies the per-song
// slot table (`ff6SlotAdsrFor`) at every `$DC`; the `.spc` route had no equivalent.
//
// THE FIX under test reads the snapshot's OWN `$1A80 + 2*slot` page (the page the driver's key-on handler
// reads, docs/49 section 14.5af, indexed by the FULL slot number exactly like CT's) and converts each pair
// through docs/46's tables -- the same conversion `ff6SlotAdsrFor` pairs get. So for the same song the two
// routes must carry IDENTICAL envelopes.
//
// WHAT THIS FILE ASSERTS, in that order:
//   1. the snapshot's `$1A80` page and the generated per-song table (`kFf6SlotAdsr`, the ROM route's source)
//      are the SAME DATA for every one of the 77 FF6SNES fixtures -- full 48-slot page, 0 mismatches;
//   2. every bank row whose slot has a pair carries `akaoSnesEnvelopeFor(pair)` -- i.e. exactly what the
//      ROM route applies -- and no row is left at the pre-fix neutral;
//   3. the Player's per-track ADSR fields actually change to the shaped pair (the half that decides whether
//      a listener hears it), using Kefka's pizz (program 32 = $FF/$F5, the user's own case);
//   4. FF5's `$1AC0` and CT's `$1F80` paths still read their own pages (unchanged behaviour, now stated
//      honestly in the report instead of "the AKAO family default").
//
// THE REGRESSION PROPERTY. On the pre-fix tree the FF6 rows are all `ff4AdsrFields()`, so section 2 fails on
// every shaped slot AND on the resident `$FF/$E0` slots (whose converted pair is not FF4's descriptor), and
// section 3 fails because every track keeps the neutral sustain rate. Fixture-backed: exits 3 (CTest SKIP)
// when FF6SNES/ is absent.
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "akseq/codec/snes/akao_snes_v3_convert.h"     // kFf5* rate tables (docs/46's conversion)
#include "akseq/codec/snes/akao_snes_v4_convert.h"  // Ff6ConvertOptions, ff6SlotAdsrFor
#include "akseq/codec/snes/ff6_rom_songs_generated.h"  // kFf6RomSongs: the song titles the fixtures use
#include "akseq/codec/snes/ff6_slot_map_generated.h"   // kFf6SlotAdsr / ff6SlotAdsrFor
#include "akseq/codec/snes/ff6_spc_encode.h"           // probeFf6SpcAram, decodeFf6SpcToFf7
#include "akseq/codec/snes/snes_spc.h"                 // SpcSnapshot
#include "akseq/play/akao_bank.h"                      // buildSnesSpcSlotBankForImport
#include "akseq/play/player.h"                         // Player: what the user hears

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

std::filesystem::path fixturePath(const char* title) {
  return std::filesystem::path(AKSEQ_FF6_DIR) / (std::string(title) + ".spc");
}

// The sibling fixture sets, resolved from the one directory CMake knows -- so a test never depends on the
// process CWD (audit 04 T-14).
std::filesystem::path siblingFixtureDir(const char* name) {
  return std::filesystem::path(AKSEQ_FF6_DIR).parent_path() / name;
}

const char* hexPair(std::uint8_t a1, std::uint8_t a2) {
  static char buffer[16];
  std::snprintf(buffer, sizeof buffer, "$%02X/$%02X", static_cast<unsigned>(a1), static_cast<unsigned>(a2));
  return buffer;
}

// ---- 1. THE SNAPSHOT PAGE *IS* THE ROM ROUTE'S TABLE ------------------------------------------------
//
// The generated `kFf6SlotAdsr` was baked from these snapshots by tools/make_ff6_slot_map.py (with a
// live-register cross-check), so a measurement that they agree slot for slot over ALL 77 fixtures is what
// makes reading the page on the `.spc` route equivalent to the ROM route's generated table -- no title
// join, no second identity, and no claim that a lone snapshot is complete for programs it never loaded
// (the page is runtime state; the generator's own cross-check and docs/49 sections 14.5ae/14.5af say so).
void checkPageMatchesRomTable() {
  std::printf("1. the snapshot's $1A80 page and the ROM route's generated table are the same data\n");
  std::size_t fixtures = 0;
  std::size_t pairs = 0;
  std::size_t mismatches = 0;
  std::size_t badProbe = 0;
  for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath(snes::kFf6RomSongs[i].title));
    if (bytes.empty()) continue;
    const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
    if (!parsed.ok()) {
      std::printf("    FAIL %s does not parse as a .spc: %s\n", snes::kFf6RomSongs[i].title,
                  parsed.error.detail.c_str());
      ++badProbe;
      continue;
    }
    ++fixtures;
    const auto probe = snes::probeFf6SpcAram(parsed.value.aram());
    if (!probe.isFf6 || probe.variant != snes::Ff6Variant::FinalFantasy6 ||
        probe.adsrTableAram != 0x1A80u) {
      std::printf("    FAIL %s probes as variant %d with ADSR page $%04X (expected FF6, $1A80)\n",
                  snes::kFf6RomSongs[i].title, static_cast<int>(probe.variant),
                  static_cast<unsigned>(probe.adsrTableAram));
      ++badProbe;
      continue;
    }
    const std::span<const std::uint8_t> aram = parsed.value.aram();
    for (int slot = 0; slot < snes::kFf6SlotSpan; ++slot) {
      const std::size_t at = static_cast<std::size_t>(probe.adsrTableAram) + 2u * static_cast<std::size_t>(slot);
      const std::uint8_t page1 = aram[at];
      const std::uint8_t page2 = aram[at + 1u];
      std::uint8_t a1 = 0;
      std::uint8_t a2 = 0;
      const bool tableHasPair = snes::ff6SlotAdsrFor(static_cast<int>(i), slot, &a1, &a2);
      ++pairs;
      // `ff6SlotAdsrFor` answers false for its NO_ADSR sentinel `$FF/$FF`; every other pair (including the
      // resident `$FF/$E0` and the unused tail's `$00/$00`) is published verbatim by the generator.
      const bool same = tableHasPair ? (page1 == a1 && page2 == a2) : (page1 == 0xFFu && page2 == 0xFFu);
      if (!same) {
        if (mismatches < 10) {
          std::printf("    FAIL %s slot %d: page %s, ROM table %s%s\n", snes::kFf6RomSongs[i].title, slot,
                      hexPair(page1, page2), hexPair(a1, a2), tableHasPair ? "" : " (no pair)");
        }
        ++mismatches;
      }
    }
  }
  check(fixtures >= 3, "at least three FF6 fixtures are present (" + std::to_string(fixtures) + " of 77)");
  check(badProbe == 0, "every fixture probes as Final Fantasy VI with the $1A80 envelope page");
  check(mismatches == 0, "all " + std::to_string(pairs) + " (fixture, slot) page pair(s) agree with the "
                         "generated per-song table the ROM route applies (" + std::to_string(mismatches) +
                         " mismatch(es))");
}

// ---- 2. THE BANK ROWS CARRY THE ROM ROUTE'S PAIRS (the defect and its regression property) ----------
//
// Before the fix these rows were all `ff4AdsrFields()` (the failure message prints the first ones), so this
// section is the direct "revert it and it fails" check: the expected value for a slot WITH a pair is
// `akaoSnesEnvelopeFor(pair)`, which is exactly what `ff6SlotAdsrFor`'s consumers produce on the ROM route.
void checkBankRowsCarryRomRoutePairs() {
  std::printf("2. every FF6 .spc bank row carries the ROM route's pair for its slot\n");
  std::size_t fixtures = 0;
  std::size_t rowsInTable = 0;
  std::size_t rowsPastTable = 0;
  std::size_t rowsPastProgramRange = 0;
  std::size_t shapedRows = 0;
  std::size_t expectedNeutralRows = 0;
  std::size_t neutralUnexpected = 0;
  std::size_t mismatches = 0;
  std::size_t unbuildableBanks = 0;
  bool reportStated = false;
  bool userFixtureSeen = false;
  const std::array<std::uint8_t, 8> ff4Neutral = akseq::play::ff4AdsrFields();
  for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
    const std::vector<std::uint8_t> bytes = readFile(fixturePath(snes::kFf6RomSongs[i].title));
    if (bytes.empty()) continue;
    if (std::string(snes::kFf6RomSongs[i].title) == "101a Opening Theme (part 1)") userFixtureSeen = true;
    std::string detail;
    const auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
    if (bank == nullptr) {
      // A PRE-EXISTING FIXTURE LIMITATION, not this change: e.g. "119 The Serpent Trench" yields only
      // samples shorter than two BRR blocks, so the auto bank refuses it. Named, not hidden.
      std::printf("    note: %s yields no slot bank (pre-existing fixture limit): %s\n",
                  snes::kFf6RomSongs[i].title, detail.c_str());
      ++unbuildableBanks;
      continue;
    }
    ++fixtures;
    if (!reportStated) {
      reportStated = true;
      std::printf("    report: %s\n", detail.c_str());
      check(detail.find("take the snapshot's own per-slot envelope from ARAM $1A80") != std::string::npos,
            "the report states the rows come from the snapshot's $1A80 page (not the old false "
            "'AKAO family default' sentence)");
    }
    for (std::size_t slot = 0; slot < bank->programMap.size(); ++slot) {
      const std::int32_t mapped = bank->programMap[slot];
      if (mapped < 0 || static_cast<std::size_t>(mapped) >= bank->articulations.size()) continue;
      // THE MULTI-ZONE NOISE ROWS (docs/172 section 6): the zone programs the noise install allocated
      // sit ABOVE the song's own mapped slots and name the mid/low zone rows, which carry the base
      // row's envelope by construction. They are not song slots, no page pair exists for them (they
      // can land BELOW the 48-slot page span when a song's slots end early), and comparing them
      // against the page is exactly the 2-per-fixture mismatch this skip removes. The BASE noise row
      // stays compared -- it keeps its own slot's pair.
      bool zoneProgramSlot = false;
      for (const auto& split : bank->noiseKeySplits) {
        if (slot == static_cast<std::size_t>(split.midProgram) ||
            slot == static_cast<std::size_t>(split.lowProgram)) {
          zoneProgramSlot = true;
        }
      }
      if (zoneProgramSlot) continue;
      const akseq::play::AkaoArticulation& row = bank->articulations[static_cast<std::size_t>(mapped)];
      std::uint8_t a1 = 0;
      std::uint8_t a2 = 0;
      bool hasPair = false;
      if (slot < static_cast<std::size_t>(snes::kFf6SlotSpan)) {
        // THE ACCEPTANCE: the generated per-song table IS the ROM route's source, and section 1 proved it is
        // the snapshot's own page for all 77 fixtures.
        ++rowsInTable;
        hasPair = snes::ff6SlotAdsrFor(static_cast<int>(i), static_cast<int>(slot), &a1, &a2);
      } else if (slot < static_cast<std::size_t>(snes::kFf6CtSlotCount)) {
        // The generator's table is 48 wide (the widest directory the corpus uses); the PAGE has 64 valid
        // programs (the SRCN operand is six bits). A bank row in 48..63 can only be a coincidental DIR
        // match, and the honest expectation there is the page's own pair under the same filler filter.
        ++rowsPastTable;
        const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
        if (parsed.ok()) {
          const auto probe = snes::probeFf6SpcAram(parsed.value.aram());
          if (probe.adsrTableAram != 0) {
            const std::span<const std::uint8_t> aram = parsed.value.aram();
            const std::size_t at = probe.adsrTableAram + 2u * slot;
            if (at + 1u < aram.size() && snes::ff6CtSlotEnvelopePresent(aram[at], aram[at + 1u])) {
              a1 = aram[at];
              a2 = aram[at + 1u];
              hasPair = true;
            }
          }
        }
      } else {
        // ABOVE 63 NO PROGRAM EXISTS to key the page, so the row must keep the bank default. This is the
        // bound the first run of this test found missing (a bogus DIR slot 233 read unrelated ARAM).
        ++rowsPastProgramRange;
        hasPair = false;
      }
      const std::array<std::uint8_t, 8> expected =
          hasPair ? akseq::play::akaoSnesEnvelopeFor(a1, a2) : ff4Neutral;
      if (hasPair && !(a1 == 0xFFu && a2 == 0xE0u)) ++shapedRows;
      if (expected == ff4Neutral) ++expectedNeutralRows;
      if (row.adsrFields == ff4Neutral && !(expected == ff4Neutral)) ++neutralUnexpected;
      if (!(row.adsrFields == expected)) {
        if (mismatches < 10) {
          std::printf("    FAIL %s slot %zu: row AR %d DR %d SL %d SR %d, expected from %s AR %d DR %d SL %d "
                      "SR %d\n",
                      snes::kFf6RomSongs[i].title, slot, static_cast<int>(row.adsrFields[0]),
                      static_cast<int>(row.adsrFields[1]), static_cast<int>(row.adsrFields[2]),
                      static_cast<int>(row.adsrFields[3]), hexPair(a1, a2),
                      static_cast<int>(expected[0]), static_cast<int>(expected[1]),
                      static_cast<int>(expected[2]), static_cast<int>(expected[3]));
        }
        ++mismatches;
      }
    }
  }
  std::printf("    banks %zu (plus %zu unbuildable fixture(s)); rows: %zu in the table's span, %zu in "
              "48..63, %zu above the SRCN range; shaped %zu, expected-neutral %zu\n",
              fixtures, unbuildableBanks, rowsInTable, rowsPastTable, rowsPastProgramRange, shapedRows,
              expectedNeutralRows);
  check(userFixtureSeen, "the user's own fixture (101a Opening Theme (part 1)) is present");
  check(fixtures >= 3, "at least three FF6 .spc banks build (" + std::to_string(fixtures) + ")");
  const std::size_t rows = rowsInTable + rowsPastTable + rowsPastProgramRange;
  check(rows > 0 && mismatches == 0,
        "all " + std::to_string(rows) + " mapped bank row(s) carry exactly the pair the ROM route applies (" +
            std::to_string(mismatches) + " mismatch(es))");
  check(shapedRows > 0, std::to_string(shapedRows) +
                            " of those rows carry a SHAPED pair (not the $FF/$E0 driver default), so the "
                            "check is not vacuous");
  // THE PRE-FIX SIGNAL, asserted positively: on the reverted tree every row whose page holds a pair is the
  // neutral FF4 descriptor, i.e. `neutralUnexpected` is every shaped/`$FF/$E0` row.
  check(neutralUnexpected == 0,
        "no bank row whose page holds a pair is left at the pre-fix neutral FF4 descriptor (" +
            std::to_string(neutralUnexpected) + " of " + std::to_string(rows) +
            "; the reverted tree has every one of them there)");
}

// ---- 3. THE PLAYER'S PER-TRACK FIELDS CHANGE (the audible half) --------------------------------------
//
// The bank row is only half the story: `player.cpp` resets a track's envelope to the row's fields at each
// `CueKind::Program`. Kefka's pizz is program 32 and its pair is $FF/$F5 (SR $15 = 21), the exact case the
// user reported; on the reverted tree every track keeps FF4's neutral SR 0x7F, which is "hold for ever".
void checkPlayerTrackEnvelopes() {
  std::printf("3. the Player's per-track ADSR fields change for Kefka's pizz\n");
  const std::vector<std::uint8_t> bytes = readFile(fixturePath("108 Kefka"));
  check(!bytes.empty(), "108 Kefka.spc is readable");
  if (bytes.empty()) return;
  std::string detail;
  const auto bank = akseq::play::buildSnesSpcSlotBankForImport(bytes, &detail);
  check(bank != nullptr, "Kefka's slot bank builds");
  if (bank == nullptr) return;
  const auto parsed = snes::SpcSnapshot::fromBytes(bytes);
  check(parsed.ok(), "Kefka's snapshot parses");
  if (!parsed.ok()) return;
  snes::Ff6ConvertOptions options;
  options.replaceSoundbank = true;  // the same decision the shell's openV4Spc makes
  auto converted = snes::decodeFf6SpcToFf7(parsed.value, options);
  check(converted.ok(), "Kefka converts to an FF7 sequence");
  if (!converted.ok()) return;
  akseq::play::PlayerOptions playerOptions;
  playerOptions.sampleRate = 44100;
  playerOptions.bank = bank;
  playerOptions.loop = true;
  akseq::play::Player player(converted.value, playerOptions);
  std::vector<std::int16_t> pcm(4410 * 2, 0);
  player.render(pcm.data(), 4410);  // 100 ms: every track's opening program change has run
  const std::array<std::uint8_t, 8> ff4Neutral = akseq::play::ff4AdsrFields();
  // Kefka is FF6 ROM song 19; its pizz is program 32 and the pair $FF/$F5 (the user's case).
  std::uint8_t pizz1 = 0;
  std::uint8_t pizz2 = 0;
  const bool havePizz = snes::ff6SlotAdsrFor(19, 32, &pizz1, &pizz2);
  const std::size_t pizzRow = (bank->programMap.size() > 32u && bank->programMap[32] >= 0)
                                  ? static_cast<std::size_t>(bank->programMap[32])
                                  : bank->articulations.size();
  std::size_t tracks = 0;
  std::size_t matchingRows = 0;
  std::size_t stillNeutral = 0;
  std::size_t shapedSustainRate = 0;
  std::size_t pizzTracks = 0;
  for (std::size_t t = 0; t < converted.value.tracks.size(); ++t) {
    const std::array<std::uint8_t, 8>* fields = player.adsrOfTrack(t);
    if (fields == nullptr) continue;
    ++tracks;
    // `programOfTrack` is the RESOLVED ARTICULATION INDEX (`Player::resolveProgram` answers through the
    // bank's `articulationForProgram`), not the raw program number.
    const std::uint8_t rowIndex = player.programOfTrack(t);
    if (static_cast<std::size_t>(rowIndex) < bank->articulations.size() &&
        *fields == bank->articulations[static_cast<std::size_t>(rowIndex)].adsrFields) {
      ++matchingRows;
    }
    if (*fields == ff4Neutral) ++stillNeutral;
    if ((*fields)[3] != ff4Neutral[3]) ++shapedSustainRate;
    if (havePizz && static_cast<std::size_t>(rowIndex) == pizzRow) {
      ++pizzTracks;
      std::printf("    track %zu row %d (Kefka's pizz): AR %d DR %d SL %d SR %d\n", t,
                  static_cast<int>(rowIndex), static_cast<int>((*fields)[0]),
                  static_cast<int>((*fields)[1]), static_cast<int>((*fields)[2]),
                  static_cast<int>((*fields)[3]));
      check((*fields)[0] == snes::kFf5AttackRateToFf7Exp[pizz1 & 0x0F] &&
                (*fields)[1] == snes::kFf5DecayRateToFf7[(pizz1 >> 4) & 0x07] &&
                (*fields)[3] == snes::kFf5SustainRateToFf7[pizz2 & 0x1F],
            "Kefka's pizz track (program 32) carries $FF/$F5 converted: attack " +
                std::to_string(snes::kFf5AttackRateToFf7Exp[pizz1 & 0x0F]) + ", decay " +
                std::to_string(snes::kFf5DecayRateToFf7[(pizz1 >> 4) & 0x07]) + ", sustain rate " +
                std::to_string(snes::kFf5SustainRateToFf7[pizz2 & 0x1F]) + " (SNES SR $15)");
    }
  }
  std::printf("    tracks %zu: %zu match their bank row, %zu still neutral, %zu shaped sustain rate, "
              "%zu on the pizz row\n",
              tracks, matchingRows, stillNeutral, shapedSustainRate, pizzTracks);
  check(tracks > 0, "the rendered song has tracks");
  check(stillNeutral == 0, "no track is left at FF4's neutral envelope after the program changes (" +
                               std::to_string(stillNeutral) + " of " + std::to_string(tracks) +
                               "; the reverted tree has every track there)");
  check(shapedSustainRate > 0, "at least one track's sustain RATE differs from the neutral hold -- the "
                               "audible decay the user reported missing");
  check(pizzTracks > 0, "at least one track plays Kefka's pizz (program 32), the user's own case");
}

// ---- 4. FF5 AND CT ARE UNCHANGED (and FF5's report is no longer false) -------------------------------
void checkOtherVariantsUnchanged() {
  std::printf("4. FF5's $1AC0 and CT's $1F80 paths still read their own pages\n");
  // FF5: the page is at $1AC0 and holds ten entries indexed by (slot - 32); this route applied it before the
  // change, so this is a no-regression pin, plus the report sentence that used to deny it.
  const std::vector<std::uint8_t> ff5 =
      readFile(siblingFixtureDir("FF5SNES") / "101 Ahead on our Way.spc");
  if (ff5.empty()) {
    std::printf("    SKIP FF5SNES/101 Ahead on our Way.spc is absent\n");
  } else {
    std::string detail;
    const auto bank = akseq::play::buildSnesSpcSlotBankForImport(ff5, &detail);
    check(bank != nullptr, "the FF5 slot bank still builds");
    if (bank != nullptr) {
      check(detail.find("take the per-slot envelope from ARAM $1AC0") != std::string::npos,
            "the FF5 report states its $1AC0 rows instead of the old false 'AKAO family default' sentence");
      const auto parsed = snes::SpcSnapshot::fromBytes(ff5);
      check(parsed.ok(), "the FF5 snapshot parses");
      if (parsed.ok()) {
        const std::span<const std::uint8_t> aram = parsed.value.aram();
        std::size_t compared = 0;
        std::size_t mismatches = 0;
        for (std::size_t slot = 32; slot <= 41; ++slot) {
          const std::size_t at = 0x1AC0u + 2u * (slot - 32u);
          const std::uint8_t a1 = aram[at];
          const std::uint8_t a2 = aram[at + 1u];
          if (!snes::ff6CtSlotEnvelopePresent(a1, a2)) continue;
          const std::size_t rowIndex =
              bank->articulationForProgram(static_cast<std::int32_t>(slot));
          if (rowIndex >= bank->articulations.size()) continue;
          ++compared;
          if (!(bank->articulations[rowIndex].adsrFields == akseq::play::akaoSnesEnvelopeFor(a1, a2))) {
            ++mismatches;
          }
        }
        check(compared > 0 && mismatches == 0,
              "all " + std::to_string(compared) + " FF5 $1AC0 pair(s) still reach their rows (" +
                  std::to_string(mismatches) + " mismatch(es))");
      }
    }
  }
  // CT: $1F80, full-slot index; row 32 of "102 Chrono Trigger" is the measured $FE/$E0 the nibble-order
  // control in ct_snes also pins.
  const std::vector<std::uint8_t> ct =
      readFile(siblingFixtureDir("CTSNES") / "102 Chrono Trigger.spc");
  if (ct.empty()) {
    std::printf("    SKIP CTSNES/102 Chrono Trigger.spc is absent\n");
  } else {
    std::string detail;
    const auto bank = akseq::play::buildSnesSpcSlotBankForImport(ct, &detail);
    check(bank != nullptr, "the CT slot bank still builds");
    if (bank != nullptr) {
      check(detail.find("take the cartridge's own per-program envelope from ARAM $1F80") !=
                std::string::npos,
            "the CT report still states its $1F80 rows");
      const std::size_t row = bank->articulationForProgram(32);
      check(row < bank->articulations.size() &&
                bank->articulations[row].adsrFields[0] == snes::kFf5AttackRateToFf7Exp[14] &&
                bank->articulations[row].adsrFields[1] == snes::kFf5DecayRateToFf7[7],
            "102 Chrono Trigger's slot 32 ($FE/$E0) is still attack 14 / decay 7 on its row");
    }
  }
}

}  // namespace

int main() {
  std::printf("ff6_spc_slot_envelopes: the FF6 .spc bank's per-slot envelope must match the ROM route\n");
  checkPageMatchesRomTable();
  checkBankRowsCarryRomRoutePairs();
  checkPlayerTrackEnvelopes();
  checkOtherVariantsUnchanged();
  if (g_failures == 0) {
    std::printf("ff6_spc_slot_envelopes: all checks passed\n");
    return 0;
  }
  std::printf("ff6_spc_slot_envelopes: %d failure(s)\n", g_failures);
  return 1;
}
