// Akao Sequencer — THE SNES <-> PLAYSTATION ENVELOPE CONVERSION TABLE MATRIX.
//
// ONE PLACE where the measured FF4 (AKAO SNES V1) GAIN-rate <-> PlayStation SPU ADSR fits live, so that no
// driver carries a second copy of a number this project measured once.
//
// THE USER'S REQUIREMENT (2026-10-19): "all sounds should have ADPCM converted to GAIN using our table as a
// reference (in fact all drivers should be using the conversion table matrix instead of hardcoding any
// values because we might be adjusting the table in the future and don't want to have to keep updating the
// hardcode)." This header is that matrix for the envelope half. The table is data, not a re-derivation:
// adjusting a fit here changes every driver at once, which is the point.
//
// THE N64 FAMILY (docs/173, the 2026-11-10 audit): the Nintendo 64 soundfonts carry no GAIN rates - their
// envelopes are (delay, level) point ladders at the engine's 240 Hz delay unit, and their conversion to the
// PSX ADSR is a TIME fit owned by core/src/codec/n64/n64_bank.cpp (choosePsxEnvelope) over the physical-
// seconds law in akseq/play/psx_envelope_law.h, measured per segment in the bank report. The measured
// mappings this audit added, stated here so the next driver reuses them instead of re-deriving:
//   * a script that decays TO SILENCE holds the model's 0x800 sustain floor (the PSX sustain nibble
//     cannot express silence); the decay TIME is still fitted via a level-1.0 candidate stand-in;
//   * a fade LONGER than the decay field's ~2 s ceiling whose sustain is <= 0.25 maps to a DECREASING
//     SUSTAIN ramp (chip/spu_adsr's Ramp, decrement 8..5 per 2^(shift-11) samples) fitted over a
//     128-rate ladder spanning 0.09 s .. 15,222 s;
//   * a slow fade to a HIGHER hold has no exact PSX home (the SPU cannot ramp-then-stop-at-a-level) and
//     is reported per build with its measured script-vs-chosen seconds instead of a bare saturated count.
//
// =============================================================================================
// WHAT THIS HEADER IS THE ONE SOURCE OF
// =============================================================================================
//
// 1. THE MEASURED GAIN-RATE -> PSX SUSTAIN-RATE FIT (32 entries, `kPsxSustainRateForGainRate`) and its
//    inverse `gainRateForPsxSustainRate`. docs/45 Section 5.1 / Section 6 item 2; the FF4 bank builder's
//    calibration (`ff4InstrumentAdsrFields`, core/src/play/akao_bank.cpp) writes the same numbers.
//
// 2. THE GAIN-RATE -> PSX DECAY FIELD FIT (32 entries, `kPsxDecayFieldForGainRate`) and its measured-time
//    inverse `gainRateForPsxDecayField`. The derivation, the measured PSX field times and the limit the
//    4-bit field exposes are recorded beside the table below; the public spelling of the forward direction
//    is `codec::snes::psxDecayFieldForGainRate` in akakao_snes_v1.h, which is a two-line facade over
//    `psxDecayFieldForFf4GainRate` here (the declaration there predates this matrix and is outside this
//    file's write scope, so the matrix keeps a distinct spelling and the codec keeps its API).
//
// 3. `gainRateForPsxAdsr`: an eight-field PS1 AKAO ADSR -> the FF4 GAIN rate it corresponds to, with the
//    attack and sustain-floor folds reported in flags rather than hidden.
//
// 4. THE docs/46 S-DSP <-> PS1 ADSR TABLES, INCLUDED AND NOT COPIED from `akao_snes_v3_convert.h`
//    (`kFf5AttackRateToFf7`, `kFf5AttackRateToFf7Exp`, `kFf5DecayRateToFf7`, `kFf5SustainRateToFf7`, plus
//    the mode constants there). They are the FF5/FF6 (V3/V4) direction, measured and matched BY TIME in
//    docs/46 Sections 5.1-5.6; this header re-exports them under driver-neutral names so a caller that
//    includes the matrix has BOTH directions without including the V3 converter. The tables stay declared
//    once, in the file docs/46 is implemented beside -- a copy here would be the exact defect this header
//    exists to remove.
//
// =============================================================================================
// THE DRIVERS THAT READ IT, AND WHY EACH ONE NEEDS THE SAME NUMBERS
// =============================================================================================
//
//   core/src/codec/snes/akao_snes_v1.cpp      FF4 import: 0xDD GainRelease -> 0xB0/0xB1/0xBB, i.e. the
//                                             GAIN rate is written as a PSX sustain-rate operand.
//   core/src/codec/snes/ff4_spc_encode.cpp    FF4 export: the baked 0xB1 operand -> the GAIN rate the
//                                             driver's $DD handler will install (the inverse direction).
//   core/src/play/target_bake_ff4.cpp         PS1 -> FF4 bake: a PS1 instrument's ADSR -> the GAIN rate an
//                                             FF4 instrument should carry (gauntlet: `gainRateForPsxAdsr`).
//   core/src/play/akao_bank.cpp               FF4 bank builder: `ff4InstrumentAdsrFields` writes the PSX
//                                             sustain-rate field FROM a GAIN rate. It is the fourth reader;
//                                             tests/conversion_table.cpp pins its stored field to the
//                                             matrix entry, so the two cannot drift even while the builder
//                                             itself is owned by another workstream.
//
// None of those files may define a fit of its own. A private array in one of them is the defect the user
// named: the copies were silently allowed to disagree, and the bake and the bank builder did.
//
// =============================================================================================
// NUMERIC CONTRACT OF THE CURRENT DIRECTION (what the refactor had to keep identical)
// =============================================================================================
//
// Forward (GAIN rate -> PSX field) is a table lookup: identical values, identical clamping (the table is
// 32 entries wide; a rate above 31 saturates, a rate above FF4's own 23 is a caller error the separate
// `kFf4MaxGainRate` names). The inverse (PSX field -> GAIN rate) is exact-then-nearest for the sustain
// operand (documented collision at 24/25), and a measured-time log-ratio fit for the decay field. Both
// inverses are the code that shipped before this header, moved -- not re-derived -- so the FF4 export's
// recovered $DD rate and the target bake's derived GAIN rate are unchanged.
#pragma once

#include "akseq/codec/snes/akao_snes_v3_convert.h"  // docs/46 tables: INCLUDED, never copied (see 4 above)
#include "akseq/play/akao_bank.h"                   // the measured laws the decay-field inverse fits against

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>

namespace akseq::codec::snes {

// =============================================================================================
// 1. THE FF4 GAIN RATE DOMAIN
// =============================================================================================
//
// FF4's `$DD GainRelease` operand indexes the driver's release table at ARAM $18C0, which is `0xA0 ..
// 0xB7`: rates 0..23 (docs/45 Section 5.2). The S-DSP hardware has 32 exponential-decrease rates (0..31),
// and the hardware calibration table in docs/45 Section 2 covers all 32 because the DSP does; the driver's
// own command can only reach 23. The table below is 32 wide so it can also describe a bank instrument or a
// measurement of the hardware, and bounded by the separate ceiling.
inline constexpr int kFf4GainRateCount = 32;
inline constexpr int kFf4MaxGainRate = 23;  // the driver's own reach (ARAM $18C0 = 0xA0 + rate)

// The PSX sustain-rate operand is 7 bits (0..127) and 127 is the "never ticks" HOLD (docs/46 Section 3.1:
// bits 28..22 of the upper word; the FF4 bank builder's hold write is `0xB1 127`). 0x7F is also the mask a
// caller/reader applies to the operand.
inline constexpr int kPsxSustainRateHold = 0x7F;
inline constexpr int kPsxSustainRateMask = 0x7F;

// The decay field / sustain level are 4-bit nibbles (0..15).
inline constexpr int kPsxDecayFieldCount = 16;
inline constexpr int kPsxFieldMask = 0x0F;

// The PSX envelope mode bytes the FF4 <-> PSX conversion writes (docs/46 Section 3.1):
//   sustain mode 0x01 = hold (the S-DSP's "sustain level 100%, rate 0" held for ever),
//   sustain mode 0x06 = exponential DECREASE (bit 0x04 exponential, bit 0x02 decreasing).
// The FF4 target uses 0x06 for every decaying GAIN rate and 0x01 for the hold, and the FF4 import writes
// exactly these from a `$DD` operand -- one definition, both directions.
inline constexpr std::uint8_t kPsxSustainModeHold = 0x01;
inline constexpr std::uint8_t kPsxSustainModeExponentialDecrease = 0x06;

// FF4's note-off is a quick cut: the S-DSP has no configurable ADSR release (KOFF is 8 ms flat, docs/46
// Section 5.5), so the PSX release operand the FF4 target uses is the fastest musical choice, 0x04 (4.7 ms,
// measured; docs/45 Section 5.2). Keeping the release OUT of the musical decay is what stops short staccato
// notes (e.g. "The Porno Magazine") ringing across the next note.
inline constexpr std::uint8_t kPsxQuickCutReleaseRate = 0x04;

// The FF4 import's GAIN -> PSX conversion writes the GAIN decay as the SUSTAIN segment, so the decay segment
// is bypassed (field 0x0F) and the sustain level is 100% (0x0F): the sustain-rate operand alone then shapes
// the held note (docs/45 Sections 5.1 and 6, `case 0xDD` of akakao_snes_v1.cpp).
inline constexpr std::uint8_t kPsxGainSustainBypassDecayField = 0x0F;
inline constexpr std::uint8_t kPsxSustainLevelFull = 0x0F;

// =============================================================================================
// 2. THE MEASURED GAIN-RATE -> PSX SUSTAIN-RATE FIT (32 entries)
// =============================================================================================
//
// SPU Sustain Rate (7-bit, 0..127) for the S-DSP GAIN rates (0..31) in Exponential Decreasing mode. Sony's
// SPU Sustain Rate is the direct architectural counterpart of the S-DSP's GAIN decay: both decrease
// exponentially while the note is held, so the musical decay of an FF4 instrument is carried by the PSX
// SUSTAIN segment and not by its 4-bit decay segment.
//
// MEASURED ANCHORS (the FF4 bank builder's calibration, docs/45 Section 3 and Section 6 item 2):
//   GAIN rate  3 (strings, harp)      -> SR 73  (32.22 s, against 32.5 s measured on hardware)
//   GAIN rate 10 (bpianostr)          -> SR 60  (4.39 s, against 5.66 s measured)
//   GAIN rate 13 (crash, flute, dbass)-> SR 56  (2.20 s, against 2.49 s measured)
//   GAIN rate 17 (guit, piano, cuica) -> SR 54  (0.93 s, against 0.95 s measured)
//   GAIN rate  0 (hold instruments)   -> SR 127 (never ticks: the S-DSP holds for ever)
//
// THIS TABLE IS NOT STRICTLY MONOTONE, AND THAT IS THE GRID RATHER THAN A BUG: the PSX sustain operand is a
// single 7-bit byte with 128 reachable values, and each GAIN rate was calibrated to the nearest one its
// measured time allows. Adjacent rates therefore land on the same operand or step by one in the "wrong"
// direction (e.g. 73 -> 75 between rates 3 and 4). Do NOT "fix" it by sorting: the numbers are times, and
// re-sorting them would move the decay of every FF4 instrument. What IS monotone is the 16-value DECAY-field
// fit below, where the domain is small enough that the argmin is order-preserving; tests/conversion_table.cpp
// asserts THAT and pins these anchors here.
//
// One operand value appears twice (rates 24 and 25 both -> 40), which the exact-then-nearest inverse below
// cannot distinguish; see its comment.
inline constexpr std::array<std::uint8_t, 32> kPsxSustainRateForGainRate = {
    127, 79, 76, 73, 75, 68, 69, 71, 64, 66, 60, 62, 63, 56, 58, 59,
    52,  54, 55, 48, 49, 51, 44, 46, 40, 40, 43, 36, 37, 39, 34, 29,
};

// The forward direction: a GAIN rate -> the PSX sustain-rate operand the fit measured for it. Rates above
// the table's 32 entries saturate at the last entry (the old callers clamped to `size() - 1`); the driver's
// own ceiling is `kFf4MaxGainRate` and is asserted by the callers that write a sequence operand.
[[nodiscard]] constexpr std::uint8_t psxSustainRateForGainRate(unsigned gainRate) noexcept {
  const std::size_t index =
      gainRate < kPsxSustainRateForGainRate.size()
          ? static_cast<std::size_t>(gainRate)
          : kPsxSustainRateForGainRate.size() - 1u;
  return kPsxSustainRateForGainRate[index];
}

// The inverse: a PSX sustain-rate operand -> the GAIN rate that produced it. EXACT FIRST, then nearest by
// operand distance, and the result is clamped to the driver's reach (`kFf4MaxGainRate`).
//
// WHY EXACT FIRST: the fit is a calibration, not a curve, so for every operand a GAIN rate 0..23 actually
// produced (all 24 of them are distinct) the reverse answer is the rate itself and must not be nudged by a
// nearest-neighbour tie. The nearest pass exists only for an operand no rate 0..31 produced -- a hand-edited
// sequence or a bank field -- and it is the OLD code's tie rule, kept deliberately: the FIRST (lowest) rate
// with the smallest absolute operand difference wins.
//
// THE 24/25 COLLISION, NAMED: `kPsxSustainRateForGainRate[24] == kPsxSustainRateForGainRate[25] == 40`.
// The forward fit cannot tell
// those two hardware rates apart, so the exact pass finds rate 24 and the driver's 23-rate ceiling turns it
// into 24 -> 23. That is the only place the inverse loses information inside its domain, and it is why an
// FF4 export of a hand-shaped envelope can come back at rate 23. tests/conversion_table.cpp pins both halves
// (forward 24 == forward 25 == 40, inverse(40) == 23) so the collision stays visible rather than becoming a
// surprise.
[[nodiscard]] constexpr unsigned gainRateForPsxSustainRate(int sustainRate) noexcept {
  const int wanted = sustainRate & kPsxSustainRateMask;
  for (int rate = 0; rate < kFf4GainRateCount; ++rate) {
    if (static_cast<int>(kPsxSustainRateForGainRate[static_cast<std::size_t>(rate)]) == wanted) {
      return static_cast<unsigned>(std::min(rate, kFf4MaxGainRate));
    }
  }
  int best = 0;
  int bestDifference = 0x7FFFFFFF;
  for (int rate = 0; rate < kFf4GainRateCount; ++rate) {
    const int difference =
        std::abs(static_cast<int>(kPsxSustainRateForGainRate[static_cast<std::size_t>(rate)]) - wanted);
    if (difference < bestDifference) {  // strict: a tie keeps the LOWEST rate, as the old fit did
      bestDifference = difference;
      best = rate;
    }
  }
  return static_cast<unsigned>(std::min(best, kFf4MaxGainRate));
}

// The PSX sustain MODE for a GAIN rate: hold for rate 0 (the S-DSP never leaves its level), exponential
// decrease for every other rate. The FF4 bank builder, the FF4 import and the PS1 -> FF4 bake all write this
// pair, so it is named once here (docs/46 Section 3.1 for the bit meanings; docs/45 Section 5.1 for "GAIN
// maps to the PSX Decay stage with Sustain Level 0" -- this project instead carries it in the SUSTAIN stage
// with a 5-bit operand, because that is the stage whose range actually reaches the measured times).
[[nodiscard]] constexpr std::uint8_t psxSustainModeForGainRate(unsigned gainRate) noexcept {
  return gainRate == 0 ? kPsxSustainModeHold : kPsxSustainModeExponentialDecrease;
}

// =============================================================================================
// 3. THE GAIN-RATE -> PSX DECAY FIELD FIT (32 entries) AND ITS MEASURED-TIME INVERSE
// =============================================================================================
//
// The PSX DECAY field (0..15, the low nibble of 0xB0) for a GAIN rate -- FITTED, NOT CALIBRATED.
//
// WHAT WAS WRONG, recorded because the fit is meaningless without it. This used to be a straight span:
// `15 - gainRate*15/23`, anchored on listening evidence ("rate 23 is a ~60 ms crash, rate 0 a ~4 s pad")
// because docs/27 section 5.1 had no measured law. Both ends of that anchor are refuted by the hardware: the
// measured GAIN law is 71.6 s at rate 3, 7.07 s at 13, 4.42 s at 15 and 2.44 s at 17 (docs/24 section 12),
// while the span gave rate 17 a PSX decay field of 4 - 5.0 ms, off by a factor of ~490 - and rate 23 field 0
// (0.2 ms against a measured 0.66 s).
//
// THE FIT. `play::ff4GainDecayToSilenceMs` is the measured S-DSP law (a 256-period time constant over the
// DSP's own period table), and `play::ff4DecayToSilenceMs` is the measured PSX decay of each field 0..15 with
// sustain level 0 - the same thing the emitted `0xB0 {field, 0}` asks for. For each GAIN rate the field
// chosen is the argmin of |PSX field time - GAIN law time|, computed once and written out here as a table.
//
// THE MEASURED FIELD TIMES (sustain level 0, scaled to -60 dB; scratch/nonmodal_decay_probe.cpp):
//   0 = 0.2 ms, 1 = 0.6, 2 = 1.2, 3 = 2.4, 4 = 5.0, 5 = 9.9, 6 = 19.8, 7 = 39.2,
//   8 = 76.9, 9 = 148, 10 = 275, 11 = 513, 12 = 1026, 13 = 2053, 14 = 4106, 15 = 8211 ms.
//
// THE LIMIT THIS EXPOSES, stated rather than hidden: the PSX decay field's slowest value is 8.2 s to
// -60 dB, so FF4's strings (71.6 s) cannot be expressed by it at all - every GAIN rate up to 13 gets field
// 15, the slowest there is. That is still 2x the old choice for the strings (field 14, 4.1 s) and up to
// ~2500x slower than it for the fast rates (rate 23: 0.2 ms -> 513 ms), but the remaining gap is a limit of
// the DECAY field, not of this fit: covering it needs the note's second envelope stage (the PSX Sustain
// segment with its decreasing direction, whose 5-bit rate reaches far slower), which is the MAPPING THIS
// PROJECT ACTUALLY USES (section 2 above) - the decay field is kept for the `0xB0` cue and for callers that
// emit it, not as the only route from a GAIN rate to a PSX envelope.
//
// THE TABLE IS PINNED BY MEASUREMENT, not by this comment: tests/akao_bank_collections.cpp re-runs the sweep,
// prints both columns and asserts this is its argmin (with the ABSOLUTE difference the fit used), and
// tests/conversion_table.cpp pins the three anchors the report quotes (rate 3 -> 15, 17 -> 13, 23 -> 11) and
// monotonicity, so a change to the SPU model or to the GAIN law fails loudly.
inline constexpr std::array<std::uint8_t, 32> kPsxDecayFieldForGainRate = {
    // 0..13: hold & slow pads (strings, pad harp) saturate at the slowest PSX decay field 15 (8.2 s, against
    //        the S-DSP's 71.6 s at rate 3 - the DECAY field cannot express it, see the limit above)
    15, 15, 15, 15, 15, 15, 15, 15,
    15, 15, 15, 15, 15, 15,
    // 14..16: medium-slow decays (crash cymbal, flute, clarinet, pizzicato)
    14, 14, 14,
    // 17..19: fast decays (snare drum, bass drum, pluck harp)
    13, 13, 13,
    // 20..22: percussive decays
    12, 12, 12,
    // 23..25: staccato percussive releases / hardware clamps
    11, 11, 11,
    // 26..31: hardware clamps (rates above the driver's own reach of 23 are never written by a sequence)
    10, 10, 10, 9, 8, 7,
};

// The forward direction, by the table above. The spelling carries `Ff4` because the codec's public name
// `psxDecayFieldForGainRate` is already declared in akakao_snes_v1.h (a declaration this matrix does not own);
// that public function is a facade over this one, so the TABLE still has exactly one definition.
[[nodiscard]] constexpr std::uint8_t psxDecayFieldForFf4GainRate(unsigned gainRate) noexcept {
  const std::size_t index = gainRate < kPsxDecayFieldForGainRate.size()
                                ? static_cast<std::size_t>(gainRate)
                                : kPsxDecayFieldForGainRate.size() - 1u;
  return kPsxDecayFieldForGainRate[index];
}

// The measured-time inverse: the GAIN rate whose measured time to -60 dB is nearest, PROPORTIONALLY, to the
// PSX decay field's measured time. Both sides are the project's measured laws (`play::ff4DecayToSilenceMs`,
// `play::ff4GainDecayToSilenceMs`), so this is the same fit the converter made, read backwards. The ratio is
// used rather than the difference because these times span five orders of magnitude; a difference would let
// an error in the minutes weigh more than an octave in the milliseconds.
//
// This function is `inline` rather than `constexpr` on purpose: it calls the two measured laws in the
// playback layer, which are computed by driving the SPU envelope model, not compile-time constants. The DATA
// the matrix owns (both 32-entry tables) stays constexpr.
//
// FORWARD THEN INVERSE IS NOT THE IDENTITY, and that asymmetry is a property of the two fields rather than of
// this code: the forward fit SATURATES (every GAIN rate 0..13 lands on decay field 15, because the PSX decay
// segment's slowest value is 8.2 s and FF4's strings are 71.6 s), while this inverse answers with the GAIN rate
// whose measured time is nearest to the FIELD's time -- which for field 15 is rate 12 (8.84 s in the analytic
// law), not rate 3. The round trip is one-way by construction; the long decays are carried by the PSX SUSTAIN
// segment through section 2's fit, and the decay field is the `0xB0` cue. tests/conversion_table.cpp pins the
// asymmetry at rate 3 so a future "fix" of one end has to notice the other.
[[nodiscard]] inline int gainRateForPsxDecayField(int decayField) noexcept {
  const double psxMs =
      akseq::play::ff4DecayToSilenceMs(0, static_cast<unsigned>(
                                              std::clamp(decayField, 0, kPsxDecayFieldCount - 1)));
  if (!(psxMs > 0.0)) return 0;  // an instant/silent segment maps to hold
  int best = 1;                  // rate 0 is a HOLD, so the closest reachable answer starts at rate 1
  double bestError = std::numeric_limits<double>::infinity();
  for (int rate = 1; rate <= kFf4MaxGainRate; ++rate) {
    const double error = std::fabs(std::log(akseq::play::ff4GainDecayToSilenceMs(
                                                 static_cast<unsigned>(rate)) /
                                             psxMs));
    if (error < bestError) {
      bestError = error;
      best = rate;
    }
  }
  return best;
}

// =============================================================================================
// 4. PS1 AKAO ADSR FIELDS -> FF4 GAIN RATE (the PS1 -> FF4 instrument bake)
// =============================================================================================
//
// `AkaoArticulation::adsrFields` is the eight-field AKAO PS1 envelope (akao_bank.h documents the layout):
//
//   [0] attack rate   0..127      [4] release rate   0..31
//   [1] decay rate    0..15       [5] attack mode    bit 0x04 = exponential
//   [2] sustain level 0..15       [6] sustain mode   bit 0x01 = hold, 0x06 = exp decrease
//   [3] sustain rate  0..127      [7] release mode   bit 0x04 = exponential
//
// FF4's driver has NO ADSR command (docs/45 Section 4): its instruments are an INSTANT attack, a hardware
// GAIN decay while held, a `$DC` software level program, and a fixed quick-cut release. So a PS1 instrument
// has to be reduced to the ONE number FF4's vocabulary can carry, and this function is that reduction:
//
//   * HOLD (sustain level 100% AND sustain rate 127 - "the envelope never leaves full scale") -> GAIN rate 0,
//     which is the S-DSP's own hold. Nothing is lost.
//   * A DECAYING SUSTAIN (sustain rate != 127) -> the inverse of the sustain-rate fit. The PSX sustain
//     segment is the stage that decays while the note is held, so its operand is the bank builder's image of
//     the GAIN rate and the reverse map is the honest answer.
//   * A SUSTAIN RATE OF 127 WITH A FLOOR BELOW 100% -> the PSX envelope decays to its sustain floor during the
//     DECAY segment and then holds. FF4's GAIN has no floor: it decays to silence. The DECAY stage's measured
//     time is therefore the closest thing to keep, and the floor is dropped -- reported, not hidden.
//
// WHAT IS FOLDED AND MUST BE REPORTED:
//   * THE ATTACK. FF4 has no attack-rate field; its note-on is the hardware's 3-sample attack. A PS1 attack
//     other than the linear rate-0 instant one is lost, and `droppedAttack` says whether there was anything to
//     lose (rate 0 + linear mode means the source was already FF4's shape). The fold itself is unconditional.
//   * THE SUSTAIN FLOOR. `sustainLevelFolded` is true when the PS1 sustain level is not 100%; the GAIN shape
//     the bake writes decays to silence, not to a floor.
//   * THE RELEASE. Not part of the inverse, deliberately: FF4's release is the fixed quick cut, and the
//     sequence's per-note `0xB2` release events are kept separately as `$DD GainRelease` by the FF4 target
//     bake. A reader should see this is a decision rather than an omission.
struct PsxAdsrGainRate {
  std::uint8_t gainRate = 0;         // FF4 GAIN rate, 0..kFf4MaxGainRate
  bool droppedAttack = false;        // the source attack was not FF4's instant linear one (folded away)
  bool sustainLevelFolded = false;   // the source sustain level is below 100% (GAIN decays to silence)
};

[[nodiscard]] inline PsxAdsrGainRate gainRateForPsxAdsr(
    const std::array<std::uint8_t, 8>& fields) noexcept {
  PsxAdsrGainRate derived;
  const int sustainLevel = fields[2] & kPsxFieldMask;
  const int sustainRate = fields[3] & kPsxSustainRateMask;
  // "Already FF4's shape" is the linear, rate-0 attack the S-DSP's ADSR1 = $FF gives in 3 samples. An
  // exponential mode at rate 0 is measurably instant too, but it is NOT the shape FF4's driver writes, so it
  // still counts as folded information rather than parity.
  derived.droppedAttack = fields[0] != 0x00 || (fields[5] & 0x04) != 0x00;
  derived.sustainLevelFolded = sustainLevel != kPsxSustainLevelFull;
  if (sustainLevel == kPsxSustainLevelFull && sustainRate == kPsxSustainRateHold) {
    derived.gainRate = 0;  // the envelope holds at full scale: the S-DSP GAIN hold
    return derived;
  }
  if (sustainRate != kPsxSustainRateHold) {
    derived.gainRate = static_cast<std::uint8_t>(gainRateForPsxSustainRate(sustainRate));
    return derived;
  }
  derived.gainRate = static_cast<std::uint8_t>(gainRateForPsxDecayField(fields[1] & kPsxFieldMask));
  return derived;
}

// =============================================================================================
// 5. THE docs/46 S-DSP <-> PS1 ADSR TABLES (re-exported, same objects)
// =============================================================================================
//
// These are the FF5/FF6 (V3/V4) direction from docs/46 Section 5: SNES S-DSP fields -> PS1 SPU ADSR
// operands, matched BY MEASURED TIME rather than by register value (the two chips' encodings differ in
// width and, for attack and decay, in direction). They are `inline constexpr` REFERENCES to the tables
// declared in `akao_snes_v3_convert.h`, so there is one definition in the program and a `static_assert` in the
// test can prove it (`&kSdspAttackToPsxLinear == &kFf5AttackRateToFf7`).
//
//   attack rate  AR 0..15  -> linear column      (kFf5AttackRateToFf7,  docs/46 Section 5.1)
//   attack rate  AR 0..15  -> exponential column (kFf5AttackRateToFf7Exp, same table, "Recommended Mode")
//   decay rate   DR 0..7   -> decay rate         (kFf5DecayRateToFf7,   Section 5.3)
//   sustain rate SR 0..31  -> sustain rate       (kFf5SustainRateToFf7, Section 5.4)
//
// The sustain-LEVEL law is a formula, not a table (`PS1_SL = SNES_SL * 2 + 1`, Section 5.2, exact); it lives
// with the FF5 converter, where it is used. The mode constants (`kFf5AttackModeLinear` etc.) are in the same
// header and are re-exported beside the tables' users rather than aliased here, so a duplicate spelling
// cannot drift from the originals.
inline constexpr const std::array<std::uint8_t, 16>& kSdspAttackToPsxLinear =
    kFf5AttackRateToFf7;
inline constexpr const std::array<std::uint8_t, 16>& kSdspAttackToPsxExponential =
    kFf5AttackRateToFf7Exp;
inline constexpr const std::array<std::uint8_t, 8>& kSdspDecayToPsx = kFf5DecayRateToFf7;
inline constexpr const std::array<std::uint8_t, 32>& kSdspSustainRateToPsx = kFf5SustainRateToFf7;

// The matrix's own dimensions, pinned at compile time so a table edited to the wrong width fails to build
// rather than silently reads out of bounds.
static_assert(kPsxSustainRateForGainRate.size() == static_cast<std::size_t>(kFf4GainRateCount));
static_assert(kPsxDecayFieldForGainRate.size() == static_cast<std::size_t>(kFf4GainRateCount));
static_assert(kPsxSustainRateForGainRate[3] == 73 && kPsxSustainRateForGainRate[10] == 60 &&
                  kPsxSustainRateForGainRate[13] == 56 && kPsxSustainRateForGainRate[17] == 54,
              "the four measured sustain-rate anchors moved: docs/45 Section 3, ff4InstrumentAdsrFields");
static_assert(kPsxDecayFieldForGainRate[3] == 15 && kPsxDecayFieldForGainRate[17] == 13 &&
                  kPsxDecayFieldForGainRate[23] == 11,
              "the three pinned decay-field anchors moved: move the fit's documentation with them");

}  // namespace akseq::codec::snes
