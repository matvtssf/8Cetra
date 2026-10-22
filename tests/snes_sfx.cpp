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
  // The RESIDENT SFX bank (docs/127 section 8): how many rows the game's resident samples make, and the
  // first row's BRR payload offset in the ROM (the sample the driver's program 0 plays).
  std::size_t expectedResidentRows;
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
      checkEq(static_cast<long long>(bank->articulations.size()),
              static_cast<long long>(pins.expectedResidentRows),
              "resident SFX articulation count");
      check(!bank->articulations.empty(), "the resident bank has rows");
      check(!bank->samples.empty(), "the resident bank carries sample bytes");
      for (std::size_t program = 0;
           program < pins.expectedResidentRows && program < bank->programMap.size(); ++program) {
        checkEq(static_cast<long long>(bank->programMap[program]),
                static_cast<long long>(program),
                "resident program " + std::to_string(program) + " maps to its own row");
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

}  // namespace

int main() {
  bool haveFf4 = false;
  bool haveFf5 = false;
  bool haveFf6 = false;
  const std::vector<std::uint8_t> ff4 =
      readFile(std::string(AKSEQ_FF4SNES_DIR) + "/Final Fantasy IV (Japan).sfc", haveFf4);
  const std::vector<std::uint8_t> ff5 =
      readFile(std::string(AKSEQ_FF5SNES_DIR) + "/Final Fantasy V (Japan).sfc", haveFf5);
  const std::vector<std::uint8_t> ff6 =
      readFile(std::string(AKSEQ_FF6SNES_DIR) + "/Final Fantasy VI (Japan).sfc", haveFf6);
  if (!haveFf4 || !haveFf5 || !haveFf6) {
    std::printf("snes_sfx: SKIPPED - fixture ROM(s) not found:\n");
    if (!haveFf4) std::printf("  missing: %s/Final Fantasy IV (Japan).sfc\n", AKSEQ_FF4SNES_DIR);
    if (!haveFf5) std::printf("  missing: %s/Final Fantasy V (Japan).sfc\n", AKSEQ_FF5SNES_DIR);
    if (!haveFf6) std::printf("  missing: %s/Final Fantasy VI (Japan).sfc\n", AKSEQ_FF6SNES_DIR);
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
  checkGame(*ff4Driver, ff4, ff4,
            GamePins{"ff4", 70, 0, 126, 126, 1, 0x022258u, 0x022258u, 0x0239CCu, 1, 2, 17, 17, 2, 16,
                     6, 0x02187Cu});
  checkGame(*ff5Driver, ff5, ff5,
            GamePins{"ff5", 67, 0, 176, 176, 0, 0x042397u, 0x041F97u, 0x041F97u, 1, 2, 12, 8, 1, 1,
                     8, 0x041E41u});
  checkGame(*ff6Driver, ff6, ff6,
            GamePins{"ff6", 77, 0, 250, 250, 0, 0x05245Eu, 0x05205Eu, 0x05205Eu, 0, 2, 2, 5, 2, 3,
                     8, 0x051EC9u});

  if (g_failures == 0) {
    std::printf("\nsnes_sfx: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("\nsnes_sfx: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
