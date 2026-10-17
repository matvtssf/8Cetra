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
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/player.h"

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

// ---- THE PLAYER-SIDE WIRING, which is what the user actually hears -------------------------------
//
// "even the pizz envelopes are still not working" was NOT a value problem: the converter emitted the right
// words (the exported PSF proved it) but `play::Player` dropped every ADSR event when no sample bank was
// loaded -- its cue handler began `if (!bank_ || bank_->empty()) break;`, and the synthetic-preview note-on
// composed `inst.adsr`, ignoring the track's fields. A ROM import with no FF7 image open is exactly that
// configuration, so the envelopes never reached a voice.
//
// This builds the smallest sequence that has an envelope and plays it with NO BANK, then asserts the track's
// fields are the ones the events set. It FAILS on the pre-fix build, where the fields stay zero.
void checkSequenceEnvelopeReachesTheVoice() {
  std::printf("the sequence's envelope reaches the voice with NO bank loaded\n");
  auto build = [](bool withAdsr) {
    akseq::codec::akao::Sequence seq;
    seq.ppqn = 48;
    seq.length = 480;
    seq.size = 400;
    akseq::codec::akao::Track track;
    track.offset = 0x20;
    std::uint32_t offset = 0x20;
    auto control = [&offset](std::uint8_t opcode, std::int32_t tick, int a) {
      akseq::codec::akao::Event e;
      e.offset = offset++;
      e.opcode = opcode;
      e.operandBytes = 1;
      e.category = akseq::codec::akao::Category::Control;
      e.mnemonic = "Control";
      e.tick = tick;
      e.raw[0] = static_cast<std::uint8_t>(a);
      return e;
    };
    track.events.push_back(control(0xA1, 0, 0));  // ProgramChange
    if (withAdsr) {
      // The pizz's converted cartridge envelope: AR 0, DR 8, SL 15, SR 47, release 6.
      track.events.push_back(control(0xAD, 0, 0));
      track.events.push_back(control(0xAE, 0, 8));
      track.events.push_back(control(0xAF, 0, 15));
      track.events.push_back(control(0xB1, 0, 47));
      track.events.push_back(control(0xB2, 0, 6));
    }
    akseq::codec::akao::Event n;
    n.offset = offset++;
    n.opcode = 0x0B;
    n.category = akseq::codec::akao::Category::Note;
    n.mnemonic = "Note";
    n.tick = 0;
    n.duration = 96;
    n.deltaTime = 96;
    n.key = 60;
    track.events.push_back(n);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));
    return seq;
  };
  akseq::play::PlayerOptions options;
  options.sampleRate = 44100;
  options.loop = false;
  // NO BANK ON PURPOSE.
  const akseq::codec::akao::Sequence withAdsr = build(true);
  akseq::play::Player player(withAdsr, options);
  std::vector<std::int16_t> pcm(4410 * 2, 0);
  player.render(pcm.data(), 4410);
  const auto* fields = player.adsrOfTrack(0);
  check(fields != nullptr, "the player exposes the track's envelope fields");
  if (fields != nullptr) {
    const bool ours = (*fields)[0] == 0 && (*fields)[1] == 8 && (*fields)[2] == 15 && (*fields)[3] == 47 &&
                      (*fields)[4] == 6;
    std::printf("    AR %d DR %d SL %d SR %d RR %d\n", (*fields)[0], (*fields)[1], (*fields)[2],
                (*fields)[3], (*fields)[4]);
    check(ours, "they are the five values the FF6 slot envelope emitted");
  }
  const akseq::codec::akao::Sequence without = build(false);
  akseq::play::Player controlPlayer(without, options);
  std::vector<std::int16_t> controlPcm(4410 * 2, 0);
  controlPlayer.render(controlPcm.data(), 4410);
  const auto* controlFields = controlPlayer.adsrOfTrack(0);
  check(controlFields != nullptr && !((*controlFields)[3] == 47),
        "and without the events they are NOT those values, so this check can detect the defect");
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
  // THE PLAYER-SIDE CHECK FIRST: it needs no ROM fixture, and it is the half that decides whether the
  // envelope is audible at all.
  checkSequenceEnvelopeReachesTheVoice();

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
  // AUDIT 04 T-14: use the fixture directory CMake defines, not the process CWD. The relative fallback made
  // this test depend on WORKING_DIRECTORY being the source tree; a read-only checkout or any other CWD skipped it.
  #ifdef AKSEQ_FF6_DIR
  const std::string romPath = env != nullptr ? env : AKSEQ_FF6_DIR "/Final Fantasy VI (Japan).sfc";
  #else
  const std::string romPath = env != nullptr ? env : "FF6SNES/Final Fantasy VI (Japan).sfc";
  #endif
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
        std::uint8_t attackMode = 0, sustainMode = 0, releaseMode = 0;
        bool sawAttackMode = false, sawSustainMode = false, sawReleaseMode = false;
        for (std::size_t j = i + 1; j < track.events.size() && track.events[j].tick == e.tick; ++j) {
          const auto& f = track.events[j];
          if (f.opcode == 0xAD) { ar = f.raw[0]; sawAr = true; }
          if (f.opcode == 0xAE) { dr = f.raw[0]; sawDr = true; }
          if (f.opcode == 0xAF) { sl = f.raw[0]; sawSl = true; }
          if (f.opcode == 0xB1) { sr = f.raw[0]; sawSr = true; }
          if (f.opcode == 0xB2) { rr = f.raw[0]; sawRr = true; }
          if (f.opcode == 0xB7) { attackMode = f.raw[0]; sawAttackMode = true; }
          if (f.opcode == 0xBB) { sustainMode = f.raw[0]; sawSustainMode = true; }
          if (f.opcode == 0xBF) { releaseMode = f.raw[0]; sawReleaseMode = true; }
        }
        if (!(sawAr && sawDr && sawSl && sawSr)) continue;
        foundAll = true;
        std::printf("    emitted: 0xAD AR %d, 0xAE DR %d, 0xAF SL %d, 0xB1 SR %d, 0xB2 RR %d, "
                    "modes A %d S %d R %d\n",
                    ar, dr, sl, sr, rr, attackMode, sustainMode, releaseMode);
        // THE MODES, without which the five rates above say nothing about the SHAPE: a rate is a speed, and
        // the register also carries whether a phase moves up or down and whether it is exponential. The
        // user's second report is what found them: "there's still no working ADSR that I can hear ... the
        // crash doesn't ring out, the pizz's are also playing flat" -- with the modes left at whatever the
        // loaded envelope had, the sustain phase held flat instead of decaying, which is precisely "flat".
        check(sawAttackMode && sawSustainMode && sawReleaseMode,
              "the slot envelope carries all three ADSR mode fields (0xB7/0xBB/0xBF)");
        check(attackMode == 0, "attack mode 0: the S-DSP's attack is a linear rise");
        check(sustainMode == 6,
              "sustain mode 6 = exponential | decreasing, which docs/46 section 2.6 measures the SNES "
              "sustain phase to be (SR 0 is the only hold)");
        check(releaseMode == 4, "release mode 4: exponential, as docs/46 section 2.7 measures the S-DSP's");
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

  // ---- GAU'S CELLO, the user's own case, and the one that found the `$E0`/`$DF` swap ---------------
  //
  // "On the playstation hardware, I see AR 00 DR 09 SL 01 SR 75 RR 06. On SNES I see: A F D 7 S 7 SR 08 ...
  // we have a decay and sustain when there shouldn't be one." `118 Gau` track 0 is the cello (program 32) and
  // it writes `$E0 8` at tick 0: the SNES keeps SL 7 (full) and takes SR 8 from that operand, so `$E0` is the
  // sustain RATE. Treating it as the LEVEL produced `0xAF 17`, which the PS1's 4-bit field truncates to
  // SL 1 -- a note that decays to a sixteenth of its level. This asserts the fixed values.
  {
    const auto seq = decodeFf6RomSongToFf7(rom, 5);
    check(seq.ok(), "118 Gau decodes");
    if (seq.ok() && !seq.value.tracks.empty()) {
      std::uint8_t sl = 0, sr = 0;
      bool sawSl = false, sawSr = false;
      for (const auto& e : seq.value.tracks[0].events) {
        if (e.opcode == 0xA1 && e.raw[0] == 32) {
          sl = 0;
          sr = 0;
          sawSl = false;
          sawSr = false;
          continue;
        }
        if (e.opcode == 0xAF) {
          sl = e.raw[0];
          sawSl = true;
        }
        if (e.opcode == 0xB1) {
          sr = e.raw[0];
          sawSr = true;
        }
      }
      std::printf("    Gau cello: last SL %d, last SR %d\n", sl, sr);
      check(sawSl && sl == 15, "Gau's cello keeps FULL sustain: SL 15, not the SL 1 a $E0-as-level reading gave");
      check(sawSr && sr == kFf5SustainRateToFf7[8],
            "and the $E0 8 operand becomes the SUSTAIN RATE, docs/46's value for SNES SR 8");
    }
  }

  if (g_failures == 0) std::printf("ff6_slot_adsr: PASS\n");
  else std::printf("ff6_slot_adsr: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
