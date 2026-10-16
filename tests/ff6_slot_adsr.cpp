// THE USER'S REPORT, PINNED: "some of the FF6 sample ADSRs are converting, and some are not. Example is
// Kefka's theme, the pizz sample should be using an SNES SR of 15 which should be transferring over to the
// PSX ADSR's equivalent".
//
// TWO ENVELOPE PATHS EXIST IN FF6 AND ONLY ONE OF THEM WAS CONVERTED:
//   * the SEQUENCE's `$DD`/`$DE`/`$DF`/`$E0` commands carry one field each in the operand, and 36 of the 77
//     songs issue them -- those were converted already (tests/ff6_opcode_widths.cpp counts them);
//   * the SAMPLE SLOT's own envelope -- the two bytes the driver writes to $F900/$F901 from
//     `$1A80 + 2*program` when a note starts -- was never read at all, so every other song, and every note
//     of a song that issues no ADSR command, kept the loaded bank's envelope instead of the cartridge's.
//
// WHAT THIS FILE ASSERTS, in the user's own terms:
//   1. the cartridge's envelope for Kefka's pizz (program 32) is $FF/$F5 -- AR 15, DR 7, SL 7, SR $15;
//   2. the converter emits that as FF7 `0xAD`/`0xAE`/`0xAF`/`0xB1` through docs/46's tables, at the program
//      change and AFTER it, so the player's program-change reset (which restores the articulation's own
//      fields) cannot swallow it;
//   3. the sustain rate is the CONVERTED value of SR $15, not the raw $15 and not a default;
//   4. the table is keyed per SONG, not per game: Awakening's program 33 is a different pair.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/ff6_slot_map_generated.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

using akseq::codec::snes::decodeFf6RomSongToFf7;
using akseq::codec::snes::ff6SlotAdsrFor;
using akseq::codec::snes::kFf5AttackRateToFf7;
using akseq::codec::snes::kFf5DecayRateToFf7;
using akseq::codec::snes::kFf5SustainRateToFf7;
using akseq::codec::snes::kFf6RomSongs;
using akseq::codec::snes::kFf6RomSongCount;

std::vector<std::uint8_t> readRom(const char* path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

}  // namespace

int main() {
  // MSVC warns on `std::getenv` under /W4, and this file is built with it. The warning is about the CRT's
  // own advice rather than about this use (the string is only READ and never stored), so it is silenced at
  // the one call rather than by disabling the warning for the whole file.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* env = std::getenv("AKSEQ_FF6_ROM");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
  const std::string romPath = env != nullptr ? env : "FF6SNES/Final Fantasy VI (Japan).sfc";
  const std::vector<std::uint8_t> rom = readRom(romPath.c_str());
  if (rom.empty()) {
    std::printf("SKIP: no ROM at %s (set AKSEQ_FF6_ROM)\n", romPath.c_str());
    return 3;
  }

  std::printf("ff6_slot_adsr: the cartridge's own per-slot envelope, Kefka's pizz\n");

  // ---- 1. the cartridge's envelope for Kefka's pizz -----------------------------------------------
  //
  // Kefka is ROM song 19 and its pizz is library row 33 loaded at PROGRAM 32 (the slot map says so at
  // [19][32]). The pair is read from the snapshot's ARAM by tools/make_ff6_slot_map.py, whose generator
  // also cross-checks every snapshot's live voices against this table -- 203 voices agree.
  std::uint8_t adsr1 = 0;
  std::uint8_t adsr2 = 0;
  const bool havePizz = ff6SlotAdsrFor(19, 32, &adsr1, &adsr2);
  check(havePizz, "Kefka's program 32 (the pizz) carries a cartridge envelope");
  if (havePizz) {
    std::printf("    SNES pair $%02X/$%02X -> AR %d DR %d SL %d SR $%02X (%d)\n", adsr1, adsr2,
                adsr1 & 0x0F, (adsr1 >> 4) & 0x07, (adsr2 >> 5) & 0x07, adsr2 & 0x1F, adsr2 & 0x1F);
    check((adsr2 & 0x1F) == 0x15, "the pizz's SNES sustain rate is $15, the number the user read off the "
                                  "cartridge (0x15 = 21)");
    check(((adsr2 >> 5) & 0x07) == 7, "and its sustain level is 7 (full sustain)");
  }

  // ---- 2. and the events the converter emits for it -----------------------------------------------
  const auto decoded = decodeFf6RomSongToFf7(rom, 19);
  check(decoded.ok(), "Kefka decodes");
  if (decoded.ok()) {
    // The program change for program 32 and the four ADSR events that must follow it, in order, on the
    // same track. Order matters: the player's program change RESETS the track's envelope to the loaded
    // articulation's fields (player.cpp, `adsrOfTrack_[track] = art.adsrFields`), so events emitted before
    // it would be thrown away -- measured, not assumed.
    bool foundProgram = false;
    bool foundAll = false;
    for (const auto& track : decoded.value.tracks) {
      for (std::size_t i = 0; i < track.events.size(); ++i) {
        const auto& e = track.events[i];
        if (e.opcode != 0xA1 || e.raw[0] != 32) continue;
        foundProgram = true;
        std::uint8_t ar = 0, dr = 0, sl = 0, sr = 0, rr = 0;
        bool sawAr = false, sawDr = false, sawSl = false, sawSr = false, sawRr = false;
        for (std::size_t j = i + 1; j < track.events.size() && track.events[j].tick == e.tick; ++j) {
          const auto& f = track.events[j];
          if (f.opcode == 0xAD) { ar = f.raw[0]; sawAr = true; }
          if (f.opcode == 0xAE) { dr = f.raw[0]; sawDr = true; }
          if (f.opcode == 0xAF) { sl = f.raw[0]; sawSl = true; }
          if (f.opcode == 0xB1) { sr = f.raw[0]; sawSr = true; }
          if (f.opcode == 0xB2) { rr = f.raw[0]; sawRr = true; }
        }
        if (!(sawAr && sawDr && sawSl && sawSr)) continue;
        foundAll = true;
        std::printf("    emitted: 0xAD AR %d, 0xAE DR %d, 0xAF SL %d, 0xB1 SR %d, 0xB2 RR %d\n", ar, dr,
                    sl, sr, rr);
        // THE RELEASE, which is the crash cymbal's report: "the crash ADSR ... is not playing still". The
        // S-DSP's release in ADSR mode is not programmable -- key-off runs the hardware's own 8.00 ms fall --
        // so FF6 has ONE release for every voice, and docs/46 section 5.5 measures its PS1 equivalent as rate
        // 6. FF6 never emitted it, so an imported crash kept the loaded bank's release instead.
        check(sawRr, "the slot envelope carries a release rate at all (FF6 never did before)");
        check(rr == akseq::codec::snes::kFf5ReleaseRateFf7,
              "and it is docs/46 section 5.5's value for the S-DSP's fixed key-off release (" +
                  std::to_string(akseq::codec::snes::kFf5ReleaseRateFf7) + ")");
        if (havePizz) {
          check(ar == kFf5AttackRateToFf7[adsr1 & 0x0F], "the attack rate is docs/46's conversion of AR 15");
          check(dr == kFf5DecayRateToFf7[(adsr1 >> 4) & 0x07], "the decay rate is the table's value for DR 7");
          check(sl == 15, "the sustain level is 15 (SL 7 * 2 + 1, docs/46 section 5.2)");
          check(sr == kFf5SustainRateToFf7[adsr2 & 0x1F],
                "THE SUSTAIN RATE the user asked about: SNES $15 converts to " +
                    std::to_string(kFf5SustainRateToFf7[adsr2 & 0x1F]) + ", and it is not the raw field");
          check(sr != (adsr2 & 0x1F),
                "and it really is a CONVERSION, not the SNES field copied through");
          check(ar != 15 && dr != 7,
                "nor are the SNES fields copied raw (AR 15 -> " + std::to_string(ar) + ", DR 7 -> " +
                    std::to_string(dr) + ")");
        }
      }
    }
    check(foundProgram, "the sequence still carries the program change for the pizz");
    check(foundAll, "and the cartridge's envelope follows it as 0xAD/0xAE/0xAF/0xB1");
  }

  // ---- 3. the table is per SONG -------------------------------------------------------------------
  std::uint8_t a1 = 0, a2 = 0;
  if (ff6SlotAdsrFor(1, 33, &a1, &a2)) {
    std::printf("    Awakening (song 1) program 33: $%02X/$%02X\n", a1, a2);
    check(!(a1 == adsr1 && a2 == adsr2),
          "a different song's slot carries a different envelope, so the table is keyed by song");
  }
  // Every song index is inside the generated table, and the count matches the ROM list.
  check(akseq::codec::snes::kFf6SlotMapRows == kFf6RomSongCount,
        "the per-song envelope table covers every song in the ROM list");

  if (g_failures == 0) std::printf("ff6_slot_adsr: PASS\n");
  else std::printf("ff6_slot_adsr: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
