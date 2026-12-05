// Unit test for the iNES reader (nes_rom.h): identification by table signature and a song decoded
// all the way to the AKAO sequence the player reads.
//
// THE IMAGES ARE SYNTHETIC AND THAT IS THE POINT: a real ROM is copyrighted fixture data (D9) and
// must never be committed, but the identification logic is about WHERE the driver's tables are. So
// this test builds iNES images whose PRG banks carry the real signatures at the registry's own
// offsets — a wrong registry offset or a wrong signature fails here, and a real ROM then needs only
// the byte-for-byte tables the validators already check.

#include "akseq/codec/nes/nes_rom.h"

#include "akseq/codec/nes/nes_drivers.h"
#include "akseq/codec/nes/nes_song_names.h"  // the names the picker labels rows with (docs/41)

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

using akseq::codec::nes::decodeNesRomSong;
using akseq::codec::nes::kNesDrivers;
using akseq::codec::nes::NesGame;
using akseq::codec::nes::nesGameId;
using akseq::codec::nes::parseINesHeader;
using akseq::codec::nes::probeNesRom;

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

// A synthetic iNES image big enough to hold the given bank file offsets.
std::vector<std::uint8_t> makeRom(std::size_t size) {
  std::vector<std::uint8_t> rom(size, 0x00);
  rom[0] = 'N';
  rom[1] = 'E';
  rom[2] = 'S';
  rom[3] = 0x1A;
  const std::size_t prgBanks = (size - 16) / 0x4000;
  rom[4] = static_cast<std::uint8_t>(prgBanks & 0xFF);
  rom[5] = 0x00;
  return rom;
}

void place(std::vector<std::uint8_t>& rom, std::size_t at, const std::uint8_t* bytes,
           std::size_t length) {
  for (std::size_t i = 0; i < length && at + i < rom.size(); ++i) rom[at + i] = bytes[i];
}

const std::uint8_t kFf1Pointer[16] = {0xC0, 0x80, 0xBD, 0x81, 0xBC, 0x82, 0x00, 0x00,
                                      0xC1, 0x82, 0x0B, 0x83, 0x57, 0x83, 0x00, 0x00};
const std::uint8_t kFf1Env[16] = {0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C,
                                  0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08};
const std::uint8_t kFf2Durations[16] = {0x60, 0x48, 0x30, 0x24, 0x20, 0x18, 0x12, 0x10,
                                        0x0C, 0x09, 0x08, 0x06, 0x04, 0x03, 0x02, 0x01};
const std::uint8_t kFf3Freqs[8] = {0xAB, 0x06, 0x4D, 0x06, 0xF3, 0x05, 0x9D, 0x05};

void headerTests() {
  std::printf(" header\n");
  const auto notNes = makeRom(0x4000);
  auto image = notNes;
  image[0] = 'X';
  check(!parseINesHeader(image).valid, "a wrong magic is rejected");
  const auto rom = makeRom(0x8000);
  const auto header = parseINesHeader(rom);
  check(header.valid, "a well-formed iNES header parses");
  checkEq(header.prgBanks16k, 1, "one 16 KB PRG bank is reported");
  checkEq(header.mapper, 0, "mapper 0");
}

void identificationTests() {
  std::printf(" identification\n");
  // FF1: bank $0D with the pointer fingerprint and the envelope patterns.
  auto ff1 = makeRom(0x40000);
  const std::uint32_t bank0d = kNesDrivers[0].engineBankRomOffset;
  place(ff1, bank0d + 0x0000, kFf1Pointer, sizeof(kFf1Pointer));
  place(ff1, bank0d + 0x33C9, kFf1Env, sizeof(kFf1Env));
  const auto probeFf1 = probeNesRom(ff1);
  check(probeFf1.game == NesGame::Ff1, "FF1 is identified by its own two signatures");
  checkEq(probeFf1.songCount, 24, "and it knows the ROM's 24-song table");
  check(std::string(nesGameId(probeFf1.game)) == "ff1", "with the stable id the driver list uses");

  // FF2: the same bank, its own duration table.
  auto ff2 = makeRom(0x40000);
  place(ff2, bank0d + 0x1CFD, kFf2Durations, sizeof(kFf2Durations));
  const auto probeFf2 = probeNesRom(ff2);
  check(probeFf2.game == NesGame::Ff2, "FF2 is identified from the same bank by its durations");
  checkEq(probeFf2.songCount, 31, "and it knows the ROM's 31-song table");

  // FF3: a different engine bank and a different signature.
  auto ff3 = makeRom(0x80000);
  place(ff3, kNesDrivers[2].engineBankRomOffset + 0x72D, kFf3Freqs, sizeof(kFf3Freqs));
  const auto probeFf3 = probeNesRom(ff3);
  check(probeFf3.game == NesGame::Ff3, "FF3 is identified by its frequency table in bank $36");
  checkEq(probeFf3.songCount, 65, "and it knows the ROM's 65-track set");

  // A cart that is none of them says so rather than guessing.
  const auto other = makeRom(0x40000);
  const auto probeOther = probeNesRom(other);
  check(probeOther.game == NesGame::Unknown, "an empty image is not claimed to be a Final Fantasy");
  check(!probeOther.detail.empty(), "and the probe explains itself");

  // A truncated image must not be read past its end.
  const auto tiny = makeRom(0x100);
  const auto probeTiny = probeNesRom(tiny);
  check(probeTiny.game == NesGame::Unknown, "a tiny image is not misidentified");
}

void decodeTests() {
  std::printf(" decode\n");
  // A synthetic FF1 bank with one song. THE POINTER TABLE IS THE IDENTIFICATION FINGERPRINT — in a
  // real FF1 ROM it is the same bytes at bank offset 0 — so the streams live where that table points:
  // CPU $80C0, $81BD and $82BC.
  auto rom = makeRom(0x40000);
  const std::uint32_t bank0d = kNesDrivers[0].engineBankRomOffset;
  std::vector<std::uint8_t> prg(0x4000, 0x00);
  const std::vector<std::uint8_t> sq1 = {0xF9, 0xD8, 0x58, 0xFF};
  place(prg, 0x00, kFf1Pointer, sizeof(kFf1Pointer));
  place(prg, 0x33C9, kFf1Env, sizeof(kFf1Env));
  for (std::size_t i = 0; i < sq1.size(); ++i) prg[0x0C0 + i] = sq1[i];
  prg[0x1BD] = 0xFF;  // square 2: ends immediately
  prg[0x2BC] = 0xFF;  // triangle: ends immediately
  for (std::size_t i = 0; i < prg.size(); ++i) rom[bank0d + i] = prg[i];

  const auto song = decodeNesRomSong(rom, 0);
  if (!song.ok) std::printf("    decode error: %s\n", song.error.c_str());
  check(song.ok, "song 0 decodes out of the image");
  check(song.game == NesGame::Ff1, "and it is an FF1 song");
  check(song.sequence.driver == akseq::codec::akao::SourceDriver::Akao,
        "the decode ends in the AKAO form the player reads, not the NES source form");
  checkEq(static_cast<long long>(song.sequence.tracks.size()), 3, "three channels");
  check(song.sequence.noteCount >= 1, "at least one note survives the whole path");
  checkEq(song.hubTally.notes, 1, "the hub landing counted the one note");
  check(song.targetTally.notes >= 1, "and the codec emitted it");
  check(!song.detail.empty(), "the probe's evidence travels with the result");

  // A song number outside the table is refused with a reason, not clamped.
  const auto outOfRange = decodeNesRomSong(rom, 24);
  check(!outOfRange.ok, "song 24 is outside the 24-song table");
  check(outOfRange.error.find("outside") != std::string::npos, "and the error says so");

  // THE NAMES (docs/41). The decode and the name table must agree on the numbering, which is the
  // whole difficulty: the ROM carries no titles, so the assignment is research and has to be
  // checkable against the decode rather than asserted in a comment.
  checkEq(song.game == NesGame::Ff1 ? 1 : 0, 1, "the decoded song's game is what the names key on");
  check(std::string(nesSongName(song.game, 0)) == "Prelude",
        "FF1 song 0 is the Prelude (docs/36 §2.1's own first row)");
  check(std::string(nesSongName(NesGame::Ff1, 23)) == "Treasure jingle 2",
        "FF1's last song is the second treasure jingle");
  check(nesSongName(NesGame::Ff1, 24) == nullptr, "a song past the table resolves to null");
  check(std::string(nesSongName(NesGame::Ff2, 4)) == "Main Theme",
        "FF2's Main Theme is song 4 (docs/37 §1.1)");
  check(std::string(nesSongName(NesGame::Ff2, 30)) == "Sound Effect 5", "and its last is SFX 5");
  check(std::string(nesSongName(NesGame::Ff3, 30)) == "Eternal Wind",
        "FF3's song 30 is Eternal Wind (Quantam's track table, keyed by header address: docs/41 §3)");
  // This pin was WRONG until 2026-12-05: it said song 64 was the Crystal Room, because the table had
  // been copied from the NSF's .m3u by line number and that is a playlist. Song 64's header names one
  // channel (square 1 alone) - the piano piece; the Crystal Room is song 54. tests/nes_song_names
  // holds the whole table against the ROM.
  check(std::string(nesSongName(NesGame::Ff3, 64)) == "Let's Play the Piano! (Piano Practice 1)",
        "and its last is the one-channel piano piece, not the Crystal Room jingle");
  check(std::string(nesSongName(NesGame::Ff3, 54)) == "Crystal Room", "the Crystal Room jingle is song 54");
  check(std::string(nesSongName(NesGame::Ff3, 0)) == "Resting at the Inn", "FF3 song 1 is the inn");
  check(nesSongName(NesGame::Unknown, 0) == nullptr, "an unknown image has no names");
  check(nesSongName(NesGame::Ff3, -1) == nullptr, "a negative song resolves to null");

  // =============================================================================================
  // THE REAL FF1 IMAGE, AND THE USER'S OWN REPORT: "there's definitely something wrong with the
  // expression settings with channel 2 in FF1's Ship song".
  //
  // Ship is ROM row 4 (docs/36 §2.1), and its second channel is pattern $E2 at speed index 3 ($F8 03,
  // six table positions per frame). That pattern decays 8,8,8,8,7,7,... to 0 over 32 entries, i.e. in
  // about 5.3 frames — so within ONE 6-frame note the level must fall from 8 to 0 across the note's
  // ticks, not all at once.
  //
  // THIS IS THE MEASUREMENT THE DEFECT FAILED. The landing used to truncate each envelope step's time
  // to whole frames, which put the whole curve on the note's own tick; the codec then ordered the
  // curve before the note (correct, for the attack) so the note keyed on with the curve's LAST level —
  // zero. Measured before the fix: every expression of a note at tick 0, ending at 0. After: 67 at the
  // note's tick (level 8 of 15, scaled once), then falling on its own ticks.
  //
  // Skipped silently when the image is absent, because a ROM is fixture data (D9) and is not committed.
  std::ifstream realFf1("FF123NES/Final Fantasy (USA).nes", std::ios::binary);
  if (realFf1) {
    std::vector<std::uint8_t> realRom((std::istreambuf_iterator<char>(realFf1)),
                                      std::istreambuf_iterator<char>());
    const auto shipSong = decodeNesRomSong(realRom, 4);
    check(shipSong.ok, "FF1 Ship song decodes from the real image");
    if (shipSong.ok && shipSong.sequence.tracks.size() >= 2) {
      const auto& ch2 = shipSong.sequence.tracks[1];
      check(!ch2.events.empty(), "Ship channel 2 has events");

      // The first note and the expression events that belong to it: everything from the first
      // Expression to the next note is that note's own curve.
      std::size_t firstNote = ch2.events.size();
      for (std::size_t i = 0; i < ch2.events.size(); ++i) {
        if (ch2.events[i].category == akseq::codec::akao::Category::Note) {
          firstNote = i;
          break;
        }
      }
      check(firstNote < ch2.events.size(), "Ship channel 2 has a note");
      const std::int32_t firstNoteTick = firstNote < ch2.events.size() ? ch2.events[firstNote].tick : -1;

      // A DIAGNOSTIC, kept: the first dozen events of the channel with their opcode and tick, so a
      // reordered or missing curve is SEEN rather than inferred. Run with AKSEQ_NES_ENV_DEBUG=1.
      if (akseq::base::debugEnvSet("AKSEQ_NES_ENV_DEBUG")) {
        for (std::size_t i = 0; i < ch2.events.size() && i < 16; ++i) {
          std::printf("    ship-ch2 %2zu  op 0x%02X  %-14s tick %d  operand %d\n", i,
                      ch2.events[i].opcode,
                      ch2.events[i].mnemonic != nullptr ? ch2.events[i].mnemonic : "?",
                      ch2.events[i].tick, ch2.events[i].operand);
        }
      }

      // THE ATTACK: an instant set, on the note's own tick, at the pattern's first level. The Octave
      // event sits between it and the note (the codec writes the octave when it reaches the note), so
      // the attack is found by searching back for the nearest 0xA8 rather than by assuming the
      // immediately preceding event.
      std::size_t attackIndex = ch2.events.size();
      for (std::size_t i = firstNote; i > 0; --i) {
        const auto& candidate = ch2.events[i - 1];
        if (candidate.opcode == 0xA8 && candidate.tick == firstNoteTick) {
          attackIndex = i - 1;
          break;
        }
        if (candidate.category == akseq::codec::akao::Category::Note) break;
      }
      check(attackIndex < ch2.events.size(),
            "the first note is preceded by an instant 0xA8 attack on its own tick");
      if (attackIndex < ch2.events.size()) {
        const int attack = ch2.events[attackIndex].operand;
        std::printf("    FF1 Ship ch2 first note at tick %d, attack expression %d of 127\n",
                    firstNoteTick, attack);
        check(attack > 0, "the attack is NOT silent (the defect keyed the note on at 0)");
        // ROUNDED to the nearest unit since 5a9bcf02 (a truncated `level*127/15` sits up to 0.93 units
        // low; nes_to_akao.cpp's volume law). 8*127/15 = 67.7, so 68. This pin kept the truncated 67
        // and so was red wherever the FF1 image is present, from that commit to 2026-12-05.
        checkEq(attack, (8 * 127 + 7) / 15, "level 8 of 15 scales to 68 once (rounded), as the codec does");
      }

      // THE CURVE: the rest of the note's levels land on their OWN ticks, in order, and fall. The
      // note's own curve is the run of `0xA9` fades that follows it — the next note's `0xA8` attack is
      // a different note's, so the scan stops there rather than at the next Note event.
      int curveEvents = 0;
      int offTick = 0;
      int rises = 0;
      int lastLevel = ch2.events[attackIndex < ch2.events.size() ? attackIndex : firstNote].operand;
      std::int32_t lastTick = firstNoteTick;
      for (std::size_t i = firstNote + 1; i < ch2.events.size(); ++i) {
        const auto& event = ch2.events[i];
        if (event.opcode != 0xA9) break;
        ++curveEvents;
        if (event.tick <= firstNoteTick) ++offTick;
        if (event.tick < lastTick) ++rises;
        if (event.operand > lastLevel) ++rises;
        lastLevel = event.operand;
        lastTick = event.tick;
      }
      std::printf("    FF1 Ship ch2 first note's curve: %d events, %d on/behind the note's tick, "
                  "%d out of order or rising, final level %d\n", curveEvents, offTick, rises,
                  lastLevel);
      check(curveEvents > 0, "the note's own envelope curve survives to the stream");
      checkEq(offTick, 0, "no curve step is stamped on the note's own tick (the truncation defect)");
      checkEq(rises, 0, "the curve falls in order, tick by tick");
      checkEq(lastLevel, 0, "and it reaches silence inside the note, as pattern $E2 does");
    }
  }
}

}  // namespace

int main() {
  std::printf("nes_rom: the iNES reader\n");
  headerTests();
  identificationTests();
  decodeTests();
  std::printf("nes_rom: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
