// SNES sound effects for FF4/FF5/FF6 (docs/124 W3; the evidence is docs/127).
//
// WHAT THIS PINS, and why each check would fail if the implementation were wrong:
//   * each game lists a stable set of effects at the addresses the research found (the table and bank
//     ROM offsets are asserted per game), with the count of rows and of VERIFIED rows pinned;
//   * every listed effect DECODES to an `akao::Sequence` with at least one track, and the effects
//     chosen for the note pins produce the note counts recorded in docs/127 -- detection is a decode
//     claim, so a row whose bytes were misread would fail here rather than merely look plausible;
//   * the MUSIC path is untouched: `listSongs` returns the same rows before and after effects are
//     listed (same count, same indexes, same addresses, same titles), and `decodeRomSong` still
//     decodes a song. The two lists share the driver's codec, so a regression would show here;
//   * out-of-range effect indexes are named refusals (`NoSequence`) rather than silent empty results,
//     and an image whose effect bank is absent answers EMPTY rather than inventing rows.
//
// Fixtures are the gitignored FF4SNES/ FF5SNES/ FF6SNES/ directories; without them the check SKIPS
// (exit 3), per docs/124's verification bar.

#include "akseq/codec/snes/akao_snes_import_driver.h"

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
// THE V4 PROBE, so the CT section can assert the VARIANT its detection depends on (docs/130), and the
// generated name table it cross-checks.
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ct_sfx_names_generated.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef AKSEQ_FF4SNES_DIR
#define AKSEQ_FF4SNES_DIR "FF4SNES"
#endif
#ifndef AKSEQ_FF5SNES_DIR
#define AKSEQ_FF5SNES_DIR "FF5SNES"
#endif
#ifndef AKSEQ_FF6SNES_DIR
#define AKSEQ_FF6SNES_DIR "FF6SNES"
#endif
#ifndef AKSEQ_CTSNES_DIR
#define AKSEQ_CTSNES_DIR "CTSNES"
#endif

// The resident-SFX bank builder is added to this header in the same round (docs/127 section 8). It is
// declared here WITHOUT its default argument so this check compiles against the header both before and
// after that edit; the definition is what the link needs, and it is the play-side file's.
namespace akseq::play {
[[nodiscard]] std::shared_ptr<const AkaoBank> buildSnesResidentSfxBankForImport(
    std::string_view driverId, std::span<const std::uint8_t> rom, std::string* detail);
}

namespace {

using akseq::base::Code;
using akseq::codec::akao::Sequence;
using akseq::codec::snes::akaoSnesDriverById;
using akseq::codec::snes::Ff6RomProbe;
using akseq::codec::snes::Ff6Variant;
using akseq::codec::snes::probeFf6Rom;
using akseq::codec::snes::SnesImportDriver;
using akseq::codec::snes::SnesImportOptions;
using akseq::codec::snes::SnesImportSong;
using akseq::play::buildSnesResidentSfxBankForImport;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

std::vector<std::uint8_t> readFile(const std::string& path, bool& present) {
  std::ifstream file(path, std::ios::binary);
  present = static_cast<bool>(file);
  if (!present) return {};
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
}

const SnesImportSong* findRow(const std::vector<SnesImportSong>& rows, int index) {
  for (const SnesImportSong& row : rows) {
    if (row.index == index) return &row;
  }
  return nullptr;
}

// The music list is compared before/after effects are listed; a snapshot of the facts the list shows
// is the only comparison worth making, because a shifted index is exactly the regression this design
// could introduce.
struct MusicSnapshot {
  std::vector<int> indexes;
  std::vector<std::uint32_t> addresses;
  std::vector<std::string> titles;
};

MusicSnapshot snapshotMusic(const std::vector<SnesImportSong>& songs) {
  MusicSnapshot out;
  for (const SnesImportSong& song : songs) {
    out.indexes.push_back(song.index);
    out.addresses.push_back(song.address);
    out.titles.push_back(song.title);
  }
  return out;
}

bool sameMusic(const std::vector<SnesImportSong>& songs, const MusicSnapshot& before) {
  if (songs.size() != before.indexes.size()) return false;
  for (std::size_t i = 0; i < songs.size(); ++i) {
    if (songs[i].index != before.indexes[i]) return false;
    if (songs[i].address != before.addresses[i]) return false;
    if (songs[i].title != before.titles[i]) return false;
  }
  return true;
}

// The event-level note count, independent of the converter's own `noteCount` tally: a note event is
// one that carries a key (rests and ties carry -1).
std::size_t countNoteEvents(const Sequence& seq) {
  std::size_t notes = 0;
  for (const auto& track : seq.tracks) {
    for (const auto& event : track.events) {
      if (event.key >= 0) ++notes;
    }
  }
  return notes;
}

// The numbers this round measured (docs/127). A change here is a change of evidence, which is why the
// test carries them as literals rather than re-deriving them from the code under test.
struct GamePins {
  const char* driverId;
  std::size_t expectedMusicCount;
  int expectedMusicFirstIndex;
  std::size_t expectedEffectCount;
  std::size_t expectedVerifiedCount;
  int firstEffectIndex;
  std::uint32_t firstEffectAddress;
  std::uint32_t bankRomOffset;   // the resident bank's ROM offset (evidence trail; also used below)
  std::uint32_t tableRomOffset;  // the effect table's ROM offset, for the "bank absent" image
  // Two effects per game whose decode is pinned: index -> (tracks, the sequence's own noteCount).
  int pinnedEffect;
  std::size_t pinnedTracks;
  std::size_t pinnedNotes;
  int pinnedEffect2;
  std::size_t pinned2Tracks;
  std::size_t pinned2Notes;
  // The RESIDENT SFX bank (docs/127 section 8): how many BASE rows the game's resident samples make (a
  // base row is one whose `octaveCopyOf` is -1 -- the bank also appends pitch-range octave copies of each
  // row), how the hardware loop decision splits them (the BRR END-block LOOP bit, docs/131), and the first
  // row's BRR payload offset in the ROM (the sample the driver's program 0 plays).
  std::size_t expectedResidentRows;
  std::size_t expectedOneShotRows;
  std::size_t expectedLoopedRows;
  std::uint32_t expectedFirstResidentBrr;
};

// Decode EVERY listed effect: the detection claim is that each row is a real, walkable sequence, so a
// row that does not decode is a failure here and not a hidden one.
int decodeAllEffects(const SnesImportDriver& driver, std::span<const std::uint8_t> rom,
                     const std::vector<SnesImportSong>& effects, const char* label) {
  int failures = 0;
  std::size_t totalTracks = 0;
  std::size_t totalNotes = 0;
  std::size_t totalEvents = 0;
  std::size_t noteCarrying = 0;
  for (const SnesImportSong& row : effects) {
    const auto decoded = driver.decodeRomSoundEffect(rom, row.index, SnesImportOptions{});
    if (!decoded.ok()) {
      ++failures;
      if (failures <= 8) {
        std::printf("  FAIL: %s effect 0x%02X did not decode: %s\n", label, row.index,
                    decoded.error.detail.c_str());
      }
      continue;
    }
    if (decoded.value.tracks.empty()) {
      ++failures;
      if (failures <= 8) {
        std::printf("  FAIL: %s effect 0x%02X decoded to no tracks\n", label, row.index);
      }
      continue;
    }
    totalTracks += decoded.value.tracks.size();
    totalNotes += decoded.value.noteCount;
    totalEvents += countNoteEvents(decoded.value);
    if (decoded.value.noteCount > 0) ++noteCarrying;
  }
  g_checks += static_cast<int>(effects.size());
  if (failures > 0) g_failures += failures;
  std::printf("  %s: %zu effect(s), every one decoded: %zu tracks, %zu source note events "
              "(%zu notes after loop expansion), %zu note-carrying\n",
              label, effects.size(), totalTracks, totalEvents, totalNotes, noteCarrying);
  return failures;
}

void checkGame(const SnesImportDriver& driver, std::span<const std::uint8_t> rom,
               const std::vector<std::uint8_t>& romBytes, const GamePins& pins) {
  std::printf("\n[%s] %zu-byte cartridge\n", pins.driverId, rom.size());
  check(driver.listSoundEffects != nullptr, "the driver offers listSoundEffects");
  check(driver.decodeRomSoundEffect != nullptr, "the driver offers decodeRomSoundEffect");
  if (driver.listSoundEffects == nullptr || driver.decodeRomSoundEffect == nullptr) return;

  // --- the music list BEFORE ------------------------------------------------------------------
  const std::vector<SnesImportSong> musicBefore = driver.listSongs(rom);
  const MusicSnapshot before = snapshotMusic(musicBefore);
  checkEq(static_cast<long long>(musicBefore.size()),
          static_cast<long long>(pins.expectedMusicCount),
          "the music list still has its own row count");
  check(!musicBefore.empty() && musicBefore.front().index == pins.expectedMusicFirstIndex,
        "the music list's first index is unchanged");

  // --- the effect list ------------------------------------------------------------------------
  const std::vector<SnesImportSong> effects = driver.listSoundEffects(rom);
  checkEq(static_cast<long long>(effects.size()),
          static_cast<long long>(pins.expectedEffectCount), "effect row count");
  std::size_t verified = 0;
  for (const SnesImportSong& row : effects) {
    if (row.verified) ++verified;
    check(row.driverId == pins.driverId, "every effect row names its own driver");
    check(row.address < rom.size(), "every effect address is inside the ROM");
    check(row.length > 0, "every effect row has a non-zero byte length");
    check(!row.addressIsAram, "the SNES effect address is a ROM offset, not an ARAM one");
  }
  checkEq(static_cast<long long>(verified), static_cast<long long>(pins.expectedVerifiedCount),
          "verified effect row count");
  if (!effects.empty()) {
    checkEq(effects.front().index, pins.firstEffectIndex, "the first listed effect index");
    check(effects.back().index != pins.firstEffectIndex, "more than one effect is listed");
  }
  const SnesImportSong* first = findRow(effects, pins.firstEffectIndex);
  check(first != nullptr, "the first effect is listed");
  if (first != nullptr) {
    checkEq(static_cast<long long>(first->address),
            static_cast<long long>(pins.firstEffectAddress),
            "the first effect's ROM address");
  }

  // --- TWO PINNED DECODES PER GAME, with note totals ------------------------------------------
  for (int which = 0; which < 2; ++which) {
    const int index = which == 0 ? pins.pinnedEffect : pins.pinnedEffect2;
    const std::size_t expectedTracks = which == 0 ? pins.pinnedTracks : pins.pinned2Tracks;
    const std::size_t expectedNotes = which == 0 ? pins.pinnedNotes : pins.pinned2Notes;
    const auto decoded = driver.decodeRomSoundEffect(rom, index, SnesImportOptions{});
    check(decoded.ok(), "effect 0x" + std::to_string(index) + " decodes");
    if (!decoded.ok()) continue;
    const Sequence& seq = decoded.value;
    std::printf("  pin effect 0x%02X: tracks=%zu noteCount=%zu eventNotes=%zu events=",
                index, seq.tracks.size(), seq.noteCount, countNoteEvents(seq));
    for (const auto& track : seq.tracks) std::printf("%zu ", track.events.size());
    std::printf(" programs=");
    for (const auto& track : seq.tracks) {
      for (const auto& event : track.events) {
        if (event.opcode == 0xA1) std::printf("%d ", event.operand);
      }
    }
    std::printf("\n");
    checkEq(static_cast<long long>(seq.tracks.size()),
            static_cast<long long>(expectedTracks),
            "effect 0x" + std::to_string(index) + " track count");
    checkEq(static_cast<long long>(countNoteEvents(seq)),
            static_cast<long long>(expectedNotes),
            "effect 0x" + std::to_string(index) + " note-event count");
    check(expectedNotes == 0 || seq.noteCount > 0,
          "effect 0x" + std::to_string(index) + " carries notes");
    check(!seq.diagnostics.empty(), "the decode says where the effect came from");
  }

  // --- EVERY effect decodes -------------------------------------------------------------------
  decodeAllEffects(driver, rom, effects, pins.driverId);

  // --- THE PLAYBACK BANK: the resident samples an effect's programs select ---------------------
  //
  // The music builders cannot serve an effect (docs/127 section 7/8), so the shell asks for the
  // dedicated resident-SFX bank. These checks pin that a decoded effect WILL pass it: one row per
  // resident sample, programs 0..N mapped to those rows in order, and the row the driver's program 0
  // plays really is the cartridge bytes the research measured.
  {
    std::string detail;
    const auto bank = buildSnesResidentSfxBankForImport(pins.driverId, rom, &detail);
    check(bank != nullptr, "the resident SFX bank is built for this image");
    check(!detail.empty(), "the bank states its provenance");
    if (bank != nullptr) {
      check(detail.find("resident") != std::string::npos,
            "the bank's detail names the resident source");
      // THE BANK CARRIES TWO KINDS OF ARTICULATION. The BASE rows are one per resident sample
      // (`octaveCopyOf < 0`); each may be followed by the Player's pitch-range octave copies
      // (programs slot+6 / slot+12, `octaveCopyOf` naming the base row) which are decimated copies of
      // the same sample, not more resident rows. So the count that matters for detection is the BASE
      // row count, and `programMap[slot]` names the base row for that slot.
      std::size_t baseRows = 0;
      for (const auto& art : bank->articulations) {
        if (art.octaveCopyOf < 0) ++baseRows;
      }
      checkEq(static_cast<long long>(baseRows),
              static_cast<long long>(pins.expectedResidentRows),
              "resident SFX base articulation count");
      // THE LOOP DECISION IS THE HARDWARE'S (docs/131): the BRR END-block LOOP bit, with whole-sample
      // loops kept. The builder reports the split in its detail line, which is the measured fact a test
      // can pin without a second copy of the walk.
      check(detail.find("(" + std::to_string(pins.expectedOneShotRows) + " one-shot, " +
                        std::to_string(pins.expectedLoopedRows) + " looped") != std::string::npos,
            "the resident bank reports the measured one-shot/looped split");
      check(detail.find("END-block LOOP bit") != std::string::npos,
            "the resident bank says its loop decision is the END-block LOOP bit");
      check(!bank->articulations.empty(), "the resident bank has rows");
      check(!bank->samples.empty(), "the resident bank carries sample bytes");
      std::vector<std::size_t> baseIndexes;
      for (std::size_t program = 0;
           program < pins.expectedResidentRows && program < bank->programMap.size(); ++program) {
        const long long base = static_cast<long long>(bank->programMap[program]);
        check(base >= 0 && static_cast<std::size_t>(base) < bank->articulations.size(),
              "resident program " + std::to_string(program) + " maps to a row");
        if (base < 0 || static_cast<std::size_t>(base) >= bank->articulations.size()) continue;
        const auto& baseArt = bank->articulations[static_cast<std::size_t>(base)];
        check(baseArt.octaveCopyOf < 0,
              "resident program " + std::to_string(program) + " maps to a BASE row");
        checkEq(static_cast<long long>(baseArt.sourceDirSlot),
                static_cast<long long>(program),
                "resident program " + std::to_string(program) + " names its own DIR slot");
        baseIndexes.push_back(static_cast<std::size_t>(base));
      }
      // THE PITCH-RANGE COPIES EXIST and point back at their base row. They are found by scanning the
      // articulations, not through `programMap`: with 7-8 base rows the builder's `slot + 6*octave`
      // copy programs collide with some base programs, and the base mapping is what wins there (the
      // Player reaches the copies through `octaveCopyOf`). The builder caps copy programs at 17, so a
      // +2-octave copy of slot 6 (program 18) and of slot 7 (19) cannot be assigned a program and is
      // therefore absent -- the one stated exception.
      for (std::size_t program = 0; program < baseIndexes.size(); ++program) {
        const std::size_t base = baseIndexes[program];
        for (int octave = 1; octave <= 2; ++octave) {
          const std::size_t copyProgram = program + 6u * static_cast<std::size_t>(octave);
          if (copyProgram >= 18u) continue;  // the builder's documented program cap
          bool found = false;
          for (const auto& art : bank->articulations) {
            if (art.octaveCopyOf == static_cast<std::int16_t>(base) &&
                art.octaveShift == static_cast<std::uint8_t>(octave)) {
              found = true;
              break;
            }
          }
          check(found, "+" + std::to_string(octave) + "-octave copy of base row " +
                           std::to_string(base) + " exists and points at it");
        }
      }
      if (!bank->articulations.empty()) {
        checkEq(static_cast<long long>(bank->articulations.front().sourceBrrOffset),
                static_cast<long long>(pins.expectedFirstResidentBrr),
                "the first resident row's BRR offset is the pinned ROM address");
      }
    }
  }

  // --- the music list AFTER, and a song still decodes -----------------------------------------
  const std::vector<SnesImportSong> musicAfter = driver.listSongs(rom);
  check(sameMusic(musicAfter, before), "the music list is unchanged by listing the effects");
  bool decodedASong = false;
  for (std::size_t i = 0; i < musicAfter.size() && i < 8 && !decodedASong; ++i) {
    const auto song = driver.decodeRomSong(rom, musicAfter[i].index, SnesImportOptions{});
    if (song.ok() && !song.value.tracks.empty()) decodedASong = true;
  }
  check(decodedASong, "a music song still decodes after the effects path ran");

  // --- out-of-range indexes are NAMED refusals ------------------------------------------------
  const int beyond = static_cast<int>(effects.empty() ? 1 : effects.back().index + 1);
  for (const int bad : {-1, beyond, 100000}) {
    const auto refused = driver.decodeRomSoundEffect(rom, bad, SnesImportOptions{});
    check(!refused.ok(), "effect index " + std::to_string(bad) + " is refused");
    check(!refused.ok() && refused.error.code == Code::NoSequence,
          "the refusal for index " + std::to_string(bad) + " is NoSequence");
    check(!refused.ok() && !refused.error.detail.empty(),
          "the refusal for index " + std::to_string(bad) + " names the reason");
  }

  // --- an image with the bank zeroed answers EMPTY, not invented rows -------------------------
  {
    std::vector<std::uint8_t> stripped = romBytes;
    const std::uint32_t table = pins.tableRomOffset;
    if (table + 0x200 <= stripped.size()) {
      std::memset(stripped.data() + table, 0, 0x200);
    }
    const std::vector<SnesImportSong> none = driver.listSoundEffects(stripped);
    check(none.empty(), "an image whose effect table is absent lists no effects");
    const auto refused = driver.decodeRomSoundEffect(stripped, pins.firstEffectIndex,
                                                     SnesImportOptions{});
    check(!refused.ok(), "the same image has no effect to decode");
  }
}

// =============================================================================================
// CHRONO TRIGGER (SNES): the V4-CT sound-effect bank -- the evidence is docs/130
// =============================================================================================
//
// WHY THIS IS A SECTION OF ITS OWN RATHER THAN ONE MORE `GamePins`. CT is not a fourth driver: it is a
// VARIANT of the FF6 V4 driver (`probeFf6Rom` reports `Ff6Variant::ChronoTrigger`, docs/94), so the
// `ff6` registry entry answers it. What differs is everything this section pins: the effect bank's
// address and layout, the 183-row count (0x67/0x80 have a null FIRST stream word and a valid SECOND
// one), the names (research, from the Chrono Compendium pack), the $E9/$EA flattening, and the 53
// infinite loops the decode measures against the pack's 51 `[LOOPS]` markers.
//
// Every literal below is a measurement in docs/130 and in scratch/ctsfx/detect/probe_a..e; a change
// here is a change of evidence, not a test that needs loosening.

// Does a decoded effect sustain? A V4 `$E2 00` infinite loop becomes `Ff6TrackEnd::GotoLoop`, which the
// converter marks `Track::loops` and emits as `0xC8 LoopStart` .. `0xCA LoopAgain`.
bool decodedLoops(const Sequence& seq) {
  for (const auto& track : seq.tracks) {
    if (track.loops) return true;
  }
  return false;
}

bool diagnosticsContain(const Sequence& seq, std::string_view text) {
  for (const std::string& line : seq.diagnostics) {
    if (line.find(text) != std::string::npos) return true;
  }
  return false;
}

void checkChronoTrigger(const SnesImportDriver& driver, std::span<const std::uint8_t> rom,
                        const std::vector<std::uint8_t>& romBytes) {
  std::printf("\n[Chrono Trigger] %zu-byte cartridge (served by the %s driver, V4-CT variant)\n",
              rom.size(), driver.id);
  // --- the variant, which is what makes the CT detection reachable at all -----------------------
  const Ff6RomProbe probe = probeFf6Rom(rom);
  check(probe.isFf6Rom, "the V4 probe claims the CT cartridge");
  check(probe.variant == Ff6Variant::ChronoTrigger, "the V4 probe reports the CT (V4-CT) variant");
  checkEq(static_cast<long long>(probe.driverRomBase), 0x0724C5,
          "the CT driver base is the measured ROM address");
  check(driver.probeRom(rom), "the ff6 driver claims the CT image");
  check(driver.listSoundEffects != nullptr, "the driver offers listSoundEffects for CT");
  check(driver.decodeRomSoundEffect != nullptr, "the driver offers decodeRomSoundEffect for CT");
  if (driver.listSoundEffects == nullptr || driver.decodeRomSoundEffect == nullptr) return;

  // --- the generated names header's own counts (the research facts, not the decode's) ----------
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxOracleNameCount), 183,
          "the oracle names 183 listed effect ids");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxOracleLoopCount), 51,
          "the oracle marks 51 effects [LOOPS]");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxOracleNotInEventsCount), 9,
          "the oracle marks 9 effects NOT USED IN EVENTS");
  checkEq(static_cast<long long>(akseq::codec::snes::kCtSfxOracleRequiresSongCount), 2,
          "the oracle marks 2 effects REQUIRES SONG");

  // --- the music list BEFORE: CT's 95 headers, index space untouched ----------------------------
  const std::vector<SnesImportSong> musicBefore = driver.listSongs(rom);
  const MusicSnapshot before = snapshotMusic(musicBefore);
  checkEq(static_cast<long long>(musicBefore.size()), 95, "the CT music list still has 95 rows");
  check(!musicBefore.empty() && musicBefore.front().index == 0,
        "the CT music list's first index is unchanged");

  // --- the 183-row effect list ------------------------------------------------------------------
  const std::vector<SnesImportSong> effects = driver.listSoundEffects(rom);
  checkEq(static_cast<long long>(effects.size()), 183, "the CT effect row count is 183");
  std::size_t verified = 0;
  int previousId = -1;
  for (const SnesImportSong& row : effects) {
    if (row.verified) ++verified;
    check(row.driverId == "ff6", "every CT effect row names the driver that served it");
    check(row.address < rom.size(), "every CT effect address is inside the ROM");
    check(row.length > 0, "every CT effect row has a non-zero byte length");
    check(!row.addressIsAram, "the CT effect address is a ROM offset, not an ARAM one");
    check(row.index > previousId, "CT effect ids are strictly ascending");
    previousId = row.index;
    // THE TITLE IS THE NAME, NOT THE PACK'S EDITORIAL MARKERS: those are baked as facts in the
    // generated header and stated in docs/130, never printed to the user inside a title.
    check(!row.title.empty(), "every CT effect row has a title");
    check(row.title.find("[LOOPS]") == std::string::npos,
          "no CT effect title carries the pack's [LOOPS] marker");
    check(row.title.find("REQUIRES SONG") == std::string::npos,
          "no CT effect title carries the pack's REQUIRES SONG marker");
    check(row.title.find("NOT USED IN EVENTS") == std::string::npos,
          "no CT effect title carries the pack's NOT USED IN EVENTS marker");
  }
  checkEq(static_cast<long long>(verified), 183, "all 183 CT effect rows are verified");
  const SnesImportSong* first = findRow(effects, 0x00);
  check(first != nullptr, "CT effect 0x00 is listed");
  if (first != nullptr) {
    checkEq(static_cast<long long>(first->address), 0x07470Bu,
            "CT effect 0x00's first stream is at ROM 0x07470B");
    check(first->title == "Cursor selection", "CT effect 0x00 carries the pack's name");
  }
  // Every oracle-named id is listed, and every listed id has an oracle name.
  for (const auto& entry : akseq::codec::snes::kCtSfxOracleNames) {
    check(findRow(effects, entry.id) != nullptr,
          "the listed CT effects contain oracle id 0x" + std::to_string(entry.id));
  }
  check(effects.back().index == 0xFE, "the last listed CT effect id is 0xFE");

  // --- 0x67 and 0x80: the two SECOND-VOICE-ONLY rows -------------------------------------------
  //
  // Their table entry is (0, valid second word). The captures prove the cartridge plays that second
  // stream (67.spc: dp $8E=0x67 and dp $20=$37BB = 0x37B6 + 5; 80.spc: dp $8E=0x80 and
  // dp $20=$3A85 = 0x3A76 + 15), so they are effects, not omissions.
  struct SecondVoicePin {
    int id;
    std::uint32_t romAddress;
    std::size_t flattenedBytes;
    const char* title;
  };
  const SecondVoicePin secondVoicePins[] = {
      {0x67, 0x074BC1u, 7u, "Invalid password entry"},
      {0x80, 0x074E81u, 32u, "Rooster"},
  };
  for (const SecondVoicePin& pin : secondVoicePins) {
    const SnesImportSong* row = findRow(effects, pin.id);
    check(row != nullptr, "the second-voice-only CT effect 0x" + std::to_string(pin.id) + " is listed");
    if (row == nullptr) continue;
    checkEq(static_cast<long long>(row->address), static_cast<long long>(pin.romAddress),
            "the second-voice-only effect's source stream is at its measured ROM address");
    checkEq(static_cast<long long>(row->length), static_cast<long long>(pin.flattenedBytes),
            "the second-voice-only effect's flattened byte count");
    check(row->title == pin.title, "the second-voice-only effect carries the pack's name");
    const auto decoded = driver.decodeRomSoundEffect(rom, pin.id, SnesImportOptions{});
    check(decoded.ok(), "the second-voice-only effect 0x" + std::to_string(pin.id) + " decodes");
    if (!decoded.ok()) continue;
    check(diagnosticsContain(decoded.value, "first table word at ARAM $2F00 is null"),
          "the decode says the row's first table word is null (its provenance)");
  }

  // --- THE PINNED DECODES, from the real V4-CT decoder ------------------------------------------
  struct CtDecodePin {
    int id;
    std::size_t tracks;
    std::size_t noteEvents;
    bool loops;
  };
  // TODO-CALIBRATE: filled from the measured decode output below (docs/130 section 7).
  const CtDecodePin decodePins[] = {
      {0x00, 1, 1, false},
      {0x05, 2, 2, false},
      {0x41, 2, 2, true},
      {0x67, 1, 2, false},
  };
  for (const CtDecodePin& pin : decodePins) {
    const auto decoded = driver.decodeRomSoundEffect(rom, pin.id, SnesImportOptions{});
    check(decoded.ok(), "CT effect 0x" + std::to_string(pin.id) + " decodes");
    if (!decoded.ok()) continue;
    const Sequence& seq = decoded.value;
    std::printf("  pin CT effect 0x%02X: tracks=%zu noteCount=%zu eventNotes=%zu loops=%d events=",
                pin.id, seq.tracks.size(), seq.noteCount, countNoteEvents(seq),
                decodedLoops(seq) ? 1 : 0);
    for (const auto& track : seq.tracks) std::printf("%zu ", track.events.size());
    std::printf("\n");
    checkEq(static_cast<long long>(seq.tracks.size()), static_cast<long long>(pin.tracks),
            "CT effect 0x" + std::to_string(pin.id) + " track count");
    checkEq(static_cast<long long>(countNoteEvents(seq)),
            static_cast<long long>(pin.noteEvents),
            "CT effect 0x" + std::to_string(pin.id) + " source note-event count");
    check(decodedLoops(seq) == pin.loops,
          "CT effect 0x" + std::to_string(pin.id) + (pin.loops ? " loops" : " does not loop"));
    check(diagnosticsContain(seq, "resident Chrono Trigger (V4-CT) effect bank at ARAM $2F00"),
          "the decode names the CT effect bank it read");
    check(diagnosticsContain(seq, "jumps flattened"), "the decode states the jump flattening");
  }

  // --- THE DRIVER'S INITIAL SRCN = 2 (docs/130 section 5) ----------------------------------------
  //
  // A V4-CT sound effect's voice starts with the S-DSP's SRCN at sample slot 2 and only a `$DC` in the
  // stream changes it. Mesen measures SRCN 2 for the no-`$DC` rows (0x4B voice 0, 0xFE). Without the
  // decode's `initialProgram` the Sequence carried NO program for those tracks and the bank's default
  // slot 0 played, which is the user's "Cursor Selection (0x00) sounds an octave-plus low" -- 0x00 is
  // one of the 17 no-`$DC` effects. The program list is read from the decoded track's `0xA1` events, in
  // order, because that is exactly what the Player reads.
  const auto programEvents = [](const Sequence& seq) {
    std::vector<std::vector<int>> tracks;
    for (const auto& track : seq.tracks) {
      std::vector<int> programs;
      for (const auto& event : track.events) {
        if (event.opcode == 0xA1) programs.push_back(event.operand);
      }
      tracks.push_back(std::move(programs));
    }
    return tracks;
  };
  {
    const auto decoded = driver.decodeRomSoundEffect(rom, 0x4B, SnesImportOptions{});
    check(decoded.ok(), "CT effect 0x4B decodes");
    if (decoded.ok()) {
      const auto tracks = programEvents(decoded.value);
      std::printf("  CT 0x4B programs per track:");
      for (const auto& programs : tracks) {
        std::printf(" [");
        for (std::size_t i = 0; i < programs.size(); ++i) {
          std::printf("%s%d", i == 0 ? "" : ",", programs[i]);
        }
        std::printf("]");
      }
      std::printf("\n");
      check(tracks.size() == 2, "CT effect 0x4B decodes to its two voices");
      if (tracks.size() == 2) {
        // Voice 0's stream has NO `$DC`: the only program it ever has is the driver's initial SRCN 2.
        check(tracks[0].size() == 1 && tracks[0][0] == 2,
              "CT effect 0x4B voice 0 (no $DC) carries program 2");
        // Voice 1 starts on the same SRCN 2 and then its own `$DC 6` takes over.
        check(tracks[1].size() == 2 && tracks[1][0] == 2 && tracks[1][1] == 6,
              "CT effect 0x4B voice 1 starts on 2, then its explicit $DC 6");
      }
    }
    const auto silenceTail = driver.decodeRomSoundEffect(rom, 0xFE, SnesImportOptions{});
    check(silenceTail.ok(), "CT effect 0xFE decodes");
    if (silenceTail.ok()) {
      const auto tracks = programEvents(silenceTail.value);
      check(tracks.size() == 2, "CT effect 0xFE decodes to its two voices");
      if (tracks.size() == 2) {
        check(tracks[1].size() == 1 && tracks[1][0] == 2,
              "CT effect 0xFE voice 1 (no $DC) carries program 2");
        check(tracks[0].size() == 1 && tracks[0][0] == 2,
              "CT effect 0xFE voice 0 (no $DC) carries program 2");
      }
    }
    // The effect the user reported: 0x00 "Cursor selection", one voice and no `$DC`. Its program must be
    // 2, not 0 (which is the bank's default slot and the octave-plus-low symptom).
    const auto cursor = driver.decodeRomSoundEffect(rom, 0x00, SnesImportOptions{});
    check(cursor.ok(), "CT effect 0x00 decodes");
    if (cursor.ok()) {
      const auto tracks = programEvents(cursor.value);
      check(tracks.size() == 1 && tracks[0].size() == 1 && tracks[0][0] == 2,
            "CT effect 0x00 (Cursor selection, no $DC) carries program 2");
    }
    // AN EFFECT WITH ITS OWN `$DC` KEEPS IT. 0x41 "Wind" sends `$DC 4` on voice 0 and `$DC 3` on voice
    // 1; the initial 2 is still stated (the hardware does start the voice there), and the stream's own
    // program change is what sounds for the notes.
    const auto wind = driver.decodeRomSoundEffect(rom, 0x41, SnesImportOptions{});
    check(wind.ok(), "CT effect 0x41 decodes");
    if (wind.ok()) {
      const auto tracks = programEvents(wind.value);
      check(tracks.size() == 2, "CT effect 0x41 decodes to its two voices");
      if (tracks.size() == 2) {
        check(tracks[0].size() >= 2 && tracks[0].back() == 4,
              "CT effect 0x41 voice 0 keeps its explicit $DC 4");
        check(tracks[1].size() >= 2 && tracks[1].back() == 3,
              "CT effect 0x41 voice 1 keeps its explicit $DC 3");
        check(tracks[0].front() == 2 && tracks[1].front() == 2,
              "CT effect 0x41's voices still start on the driver's SRCN 2");
      }
    }
  }

  // --- MUSIC IS BYTE-IDENTICAL BY CONSTRUCTION ---------------------------------------------------
  //
  // `Ff6DecodeOptions::initialProgram` / `Ff6ConvertOptions::initialProgram` default to 0 and only the CT
  // SOUND-EFFECT decode sets 2, so a music song's sequence cannot gain the initial `0xA1` (the decoder's
  // `lastProgram` starts at -1). The observable side is pinned on CT song 24 ("Chrono Trigger"): its
  // decoded tracks/notes are the numbers the music path had before this change, and no track BEGINS with
  // an `0xA1` program 2 (which is the exact shape the effect-only initial program would add).
  {
    const auto song = driver.decodeRomSong(rom, 24, SnesImportOptions{});
    check(song.ok(), "CT music song 24 (Chrono Trigger) decodes");
    if (song.ok()) {
      std::printf("  CT song 24: tracks=%zu eventNotes=%zu eventCounts=", song.value.tracks.size(),
                  countNoteEvents(song.value));
      for (const auto& track : song.value.tracks) std::printf("%zu ", track.events.size());
      std::printf("\n");
      checkEq(static_cast<long long>(song.value.tracks.size()), 8,
              "CT song 24 still decodes to its eight tracks");
      bool startsOnProgramTwo = false;
      for (const auto& track : song.value.tracks) {
        if (!track.events.empty() && track.events.front().opcode == 0xA1 &&
            track.events.front().operand == 2) {
          startsOnProgramTwo = true;
        }
      }
      check(!startsOnProgramTwo,
            "no CT music track begins with a spurious initial 0xA1 program 2 (music keeps its own stream)");
    }
  }

  // --- EVERY effect decodes, and the loop cross-check --------------------------------------------
  std::size_t totalTracks = 0;
  std::size_t totalNotes = 0;
  std::size_t totalExpanded = 0;
  std::size_t looping = 0;
  std::size_t oracleLoopsDecoded = 0;
  std::size_t oracleLoopsTotal = 0;
  std::size_t nonResidentDiagnostics = 0;
  std::size_t secondVoiceOnly = 0;
  int decodeFailures = 0;
  std::vector<int> loopExtras;
  for (const SnesImportSong& row : effects) {
    const auto decoded = driver.decodeRomSoundEffect(rom, row.index, SnesImportOptions{});
    if (!decoded.ok() || decoded.value.tracks.empty()) {
      ++decodeFailures;
      if (decodeFailures <= 8) {
        std::printf("  FAIL: CT effect 0x%02X did not decode to tracks: %s\n", row.index,
                    decoded.ok() ? "no tracks" : decoded.error.detail.c_str());
      }
      continue;
    }
    totalTracks += decoded.value.tracks.size();
    totalNotes += countNoteEvents(decoded.value);
    totalExpanded += decoded.value.noteCount;
    const bool loops = decodedLoops(decoded.value);
    if (loops) ++looping;
    const bool oracleLoops = akseq::codec::snes::ctSfxOracleLoopsFor(row.index);
    if (oracleLoops) {
      ++oracleLoopsTotal;
      if (loops) ++oracleLoopsDecoded;
    } else if (loops) {
      loopExtras.push_back(row.index);
    }
    if (diagnosticsContain(decoded.value, "per-song sample slots the cartridge does not hold resident")) {
      ++nonResidentDiagnostics;
    }
    if (diagnosticsContain(decoded.value, "first table word at ARAM $2F00 is null")) {
      ++secondVoiceOnly;
    }
  }
  g_checks += static_cast<int>(effects.size());
  if (decodeFailures > 0) g_failures += decodeFailures;
  std::printf("  CT: %zu effect(s), every one decoded: %zu tracks, %zu source note events "
              "(%zu notes after loop expansion), %zu looping, %zu with a non-resident-program "
              "caveat\n",
              effects.size(), totalTracks, totalNotes, totalExpanded, looping,
              nonResidentDiagnostics);
  // THE COUNTS ARE THE RESEARCH'S (docs/130 sections 4 and 7).
  checkEq(static_cast<long long>(totalTracks), 353, "the 183 CT effects decode to 353 tracks");
  checkEq(static_cast<long long>(totalNotes), 887,
          "the 183 CT effects transcribe 887 source note events");
  checkEq(static_cast<long long>(looping), 53, "53 CT effects decode to a loop");
  checkEq(static_cast<long long>(oracleLoopsTotal), 51, "the pack marks 51 listed effects as looping");
  checkEq(static_cast<long long>(oracleLoopsDecoded), 51,
          "every one of the pack's 51 [LOOPS] effects decodes to a loop");
  checkEq(static_cast<long long>(loopExtras.size()), 2,
          "exactly two CT effects loop without a pack [LOOPS] marker");
  check(loopExtras.size() == 2 && loopExtras[0] == 0xE3 && loopExtras[1] == 0xF4,
        "the two unmarked loops are 0xE3 and 0xF4 (both NOT USED IN EVENTS)");
  checkEq(static_cast<long long>(nonResidentDiagnostics), 7,
          "7 CT effects name per-song sample slots the resident bank cannot carry; program 16 is served "
          "by the resident bank's synthesised PWM pulse row, so a program-16-only effect is NOT caveated");
  checkEq(static_cast<long long>(secondVoiceOnly), 2,
          "exactly two CT rows are second-voice-only (0x67, 0x80)");

  // The sample-bank limitation, pinned on effects that select it: 0xE2 (Lavos 2nd form) selects
  // programs 16 and 32 -- 16 is SERVED by the PWM row, so only 32 is a gap; 0xE0 (Top of Black Omen)
  // selects 5 and 16, both served, so it must carry NO caveat; 0x80 selects 3, resident.
  {
    const auto decoded = driver.decodeRomSoundEffect(rom, 0xE2, SnesImportOptions{});
    check(decoded.ok(), "CT effect 0xE2 decodes");
    if (decoded.ok()) {
      check(diagnosticsContain(decoded.value, "program(s) 32 select per-song sample slots"),
            "CT effect 0xE2 names only program 32 as the per-song gap (16 is served by the PWM row)");
    }
    const auto pwmServed = driver.decodeRomSoundEffect(rom, 0xE0, SnesImportOptions{});
    check(pwmServed.ok(), "CT effect 0xE0 decodes");
    if (pwmServed.ok()) {
      check(!diagnosticsContain(pwmServed.value, "per-song sample slots the cartridge"),
            "CT effect 0xE0's programs 5 and 16 are both resident/served, so it carries no caveat");
    }
    const auto residentOnly = driver.decodeRomSoundEffect(rom, 0x80, SnesImportOptions{});
    check(residentOnly.ok(), "CT effect 0x80 decodes");
    if (residentOnly.ok()) {
      check(!diagnosticsContain(residentOnly.value, "per-song sample slots the cartridge"),
            "CT effect 0x80's programs are resident, so it carries no sample caveat");
    }
  }

  // --- the music list AFTER, and a song still decodes --------------------------------------------
  const std::vector<SnesImportSong> musicAfter = driver.listSongs(rom);
  check(sameMusic(musicAfter, before), "the CT music list is unchanged by listing the effects");
  bool decodedASong = false;
  for (std::size_t i = 0; i < musicAfter.size() && i < 8 && !decodedASong; ++i) {
    const auto song = driver.decodeRomSong(rom, musicAfter[i].index, SnesImportOptions{});
    if (song.ok() && !song.value.tracks.empty()) decodedASong = true;
  }
  check(decodedASong, "a CT music song still decodes after the effects path ran");

  // --- out-of-range indexes are NAMED refusals ---------------------------------------------------
  for (const int bad : {-1, 256, 100000}) {
    const auto refused = driver.decodeRomSoundEffect(rom, bad, SnesImportOptions{});
    check(!refused.ok(), "CT effect index " + std::to_string(bad) + " is refused");
    check(!refused.ok() && refused.error.code == Code::NoSequence,
          "the refusal for CT index " + std::to_string(bad) + " is NoSequence");
    check(!refused.ok() && !refused.error.detail.empty(),
          "the refusal for CT index " + std::to_string(bad) + " names the reason");
  }

  // --- an image whose table is absent, or whose pointers leave the bank, answers EMPTY -----------
  //
  // The second case is the strictness the detection depends on: a non-zero word that is NOT inside
  // the resident stream area means the bytes at the measured ROM offset are not this table, so the
  // driver says "no effects" rather than walking an unrelated stretch of the cartridge.
  {
    constexpr std::size_t kCtSfxTableRom = 0x07430B;
    std::vector<std::uint8_t> stripped = romBytes;
    if (kCtSfxTableRom + 0x400 <= stripped.size()) {
      std::memset(stripped.data() + kCtSfxTableRom, 0, 0x400);
    }
    check(driver.listSoundEffects(stripped).empty(),
          "a CT image whose effect table is zeroed lists no effects");
    check(!driver.decodeRomSoundEffect(stripped, 0x00, SnesImportOptions{}).ok(),
          "the same CT image has no effect to decode");
    std::vector<std::uint8_t> moved = romBytes;
    if (kCtSfxTableRom + 4 <= moved.size()) {
      moved[kCtSfxTableRom] = 0x34;  // table[0x00].first = 0x1234: outside the stream area
      moved[kCtSfxTableRom + 1] = 0x12;
    }
    check(driver.listSoundEffects(moved).empty(),
          "a CT table word outside the resident stream area refuses the whole table");
  }
}

}  // namespace

int main() {
  bool haveFf4 = false;
  bool haveFf5 = false;
  bool haveFf6 = false;
  bool haveCt = false;
  const std::vector<std::uint8_t> ff4 =
      readFile(std::string(AKSEQ_FF4SNES_DIR) + "/Final Fantasy IV (Japan).sfc", haveFf4);
  const std::vector<std::uint8_t> ff5 =
      readFile(std::string(AKSEQ_FF5SNES_DIR) + "/Final Fantasy V (Japan).sfc", haveFf5);
  const std::vector<std::uint8_t> ff6 =
      readFile(std::string(AKSEQ_FF6SNES_DIR) + "/Final Fantasy VI (Japan).sfc", haveFf6);
  const std::vector<std::uint8_t> ct =
      readFile(std::string(AKSEQ_CTSNES_DIR) + "/Chrono Trigger (USA).sfc", haveCt);
  if (!haveFf4 || !haveFf5 || !haveFf6 || !haveCt) {
    std::printf("snes_sfx: SKIPPED - fixture ROM(s) not found:\n");
    if (!haveFf4) std::printf("  missing: %s/Final Fantasy IV (Japan).sfc\n", AKSEQ_FF4SNES_DIR);
    if (!haveFf5) std::printf("  missing: %s/Final Fantasy V (Japan).sfc\n", AKSEQ_FF5SNES_DIR);
    if (!haveFf6) std::printf("  missing: %s/Final Fantasy VI (Japan).sfc\n", AKSEQ_FF6SNES_DIR);
    if (!haveCt) std::printf("  missing: %s/Chrono Trigger (USA).sfc\n", AKSEQ_CTSNES_DIR);
    std::printf("snes_sfx: a skip is not a pass.\n");
    return 3;  // CTest maps 3 to SKIPPED via SKIP_RETURN_CODE
  }

  const SnesImportDriver* ff4Driver = akaoSnesDriverById("ff4");
  const SnesImportDriver* ff5Driver = akaoSnesDriverById("ff5");
  const SnesImportDriver* ff6Driver = akaoSnesDriverById("ff6");
  check(ff4Driver != nullptr, "the ff4 driver is registered");
  check(ff5Driver != nullptr, "the ff5 driver is registered");
  check(ff6Driver != nullptr, "the ff6 driver is registered");
  check(akaoSnesDriverById("nope") == nullptr, "an unknown driver id is null");
  if (ff4Driver == nullptr || ff5Driver == nullptr || ff6Driver == nullptr) {
    std::printf("snes_sfx: FAILED - registry is missing a driver\n");
    return 1;
  }

  // THE PINS ARE THE RESEARCH. FF4: bank ROM 0x022258 (ARAM $B300), table ROM 0x0239CC (ARAM
  // $FD00). FF5: block ROM 0x041F97 (ARAM $2C00), streams from ROM 0x042397 (ARAM $3000).
  // FF6: block ROM 0x05205E (ARAM $2C00), streams from ROM 0x05245E (ARAM $3000).
  // The resident-bank loop split is the BRR END-block LOOP bit (docs/131): FF4's 7 base rows are
  // 6 looped + 1 one-shot; FF5's and FF6's eight are all looped (two of the FF5/FF6 rows are
  // whole-sample loops, which the old "loop != start" policy had mis-called one-shot).
  checkGame(*ff4Driver, ff4, ff4,
            GamePins{"ff4", 70, 0, 126, 126, 1, 0x022258u, 0x022258u, 0x0239CCu, 1, 2, 17, 17, 2, 16,
                     7, 1, 6, 0x02187Cu});
  checkGame(*ff5Driver, ff5, ff5,
            GamePins{"ff5", 67, 0, 176, 176, 0, 0x042397u, 0x041F97u, 0x041F97u, 1, 2, 12, 8, 1, 1,
                     8, 0, 8, 0x041E41u});
  checkGame(*ff6Driver, ff6, ff6,
            GamePins{"ff6", 77, 0, 250, 250, 0, 0x05245Eu, 0x05205Eu, 0x05205Eu, 0, 2, 2, 5, 2, 3,
                     8, 0, 8, 0x051EC9u});

  // CHRONO TRIGGER (SNES): a VARIANT of the FF6 V4 driver, served by the same registry entry
  // (docs/130). Its own section pins the V4-CT effect bank, the 183 rows, the names and the loops.
  checkChronoTrigger(*ff6Driver, ct, ct);

  if (g_failures == 0) {
    std::printf("\nsnes_sfx: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("\nsnes_sfx: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
