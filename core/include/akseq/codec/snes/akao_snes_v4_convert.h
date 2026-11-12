// Akao Sequencer - SNES AKAO Version 4 (Final Fantasy VI) -> FF7 (AKAO VERSION_1_0) converter.
//
// The V4 twin of `akao_snes_v3_convert.h`, taking the decoder's `Ff6Song` and producing a
// `akseq::codec::akao::Sequence` that `akao::encode()` accepts with zero unclaimed bytes.
//
// =============================================================================================
// WHAT THIS FILE IMPLEMENTS, AND FROM WHERE
// =============================================================================================
//
// Every rule below is docs/50 section 13's, which was written as a specification precisely so this round
// would have one rather than a guess. Each rule states what it loses, and those losses are COUNTED here
// (see `Ff6ConvertCensus::losses`) rather than mentioned in a comment and forgotten.
//
//   V-1  vibrato and tremolo convert BY RATE, not by code: `f = 0.144 x (rate + 1)` Hz from FF6's
//        physical law, re-quantised into FF7's grid. The quantisation error is reported, never clamped
//        silently.
//   V-2  depth is coupled to rate in FF6 - the same operand is the divisor in the rate law - so depth is
//        converted WITH rate and the coupling is recorded as unresolved where it is.
//   V-3  delay is in TICKS, and FF6's tick is 36.8664 Hz against FF5's 36.3636. Giving it up as a raw
//        code is a 1.4 % error that compounds; the conversion goes through SECONDS.
//   S-1  slur and legato map to key-on suppression, NOT to a longer note. FF6's driver is explicit (the
//        slur's primary effect is suppressing the KEY-OFF, the secondary the key-on), and VGMTrans' model
//        says the opposite.
//   S-2  `$E5`/`$E7` do nothing - both point at a `ret` - so the converter must NOT rely on them to clear
//        a slur. The next note byte does that, and the decoder captures the flag at the note.
//   E-1  echo is PER VOICE, not a global boolean. FF6's EON is a per-voice bitmap written by `$D4`/`$D5`,
//        and FF7's `0xC2`/`0xC3` are global. One global switch reproduces the FF4 defect docs/31 records,
//        so a song where only some tracks are echoed SAYS SO instead of being flattened.
//   A-1  no GAIN envelope, ever. `$A0` is a mode selector, not a gain. The envelope is the ADSR pair.
//   P-1  portamento is a per-note ramp, modelled as `n x semitones` over `n` notes - NOT a within-note
//        glide.
//
// =============================================================================================
// THE TWO PATHS THE MAPPING MODAL OFFERS, AND WHY THEY DIFFER
// =============================================================================================
//
// The user's own description of the two buttons, implemented literally:
//
//   CONVERT  "translates over the music from the FF6 music system into the current driver's (including
//            LFO)" - so the FF6 vibrato/tremolo settings are CARRIED ACROSS, converted through V-1/V-2.
//            `Ff6ConvertOptions::arrange` false.
//
//   ARRANGE  "keeps the default FF7 vibrato, and re-maps the entire song to FF7's samples (as if you
//            were listening to the song in FF7 itself, it would take on FF7's stylistic choices and it
//            would be arranged)" - so the FF6 LFO is DELIBERATELY DISCARDED and FF7's own default
//            vibrato is used, and the sample mapping goes to FF7's own samples rather than a mirrored
//            bank. `Ff6ConvertOptions::arrange` true.
//
// The difference is therefore not cosmetic and is not a flag inside the note walk: it changes what an LFO
// command MEANS. In Convert an `$C9` becomes FF7's vibrato with FF6's rate converted; in Arrange the same
// `$C9` becomes FF7's typical vibrato setting, and the number of substitutions is reported so the user
// can see what was given up.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/ct_rom_echo_generated.h"  // per-song CT echo state for the ROM route

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// --- the constants the conversion turns on ---------------------------------------------------

// THE SPC700 TIMER'S TARGET, and the one number about it that is a fact: `8000/(256-$27)` = 36.8664 Hz
// is the rate the TIMER interrupts at. It is NOT the music tick, and the difference between the two is
// exactly what FF5's converter spent a long comment measuring and then WITHDRAWING -- it divided by four
// on the strength of an onset detector that sampled the DSP about twice per frame against a sequencer
// running sixty, so the "measurement" was its own assumption, and the guard pinning it passed for the
// wrong side.
//
// SO THE TEMPO LAW HERE IS VGMTRANS' UNMODIFIED, at V4's target, and `kFf6Timer0Hz` is used for the two
// things that genuinely are in ticks:
//
//   * RULE V-3's DELAY CONVERSION, where a delay is a count of FF6 TICKS and the tick rate is what turns
//     it into seconds. The note lengths come from the LADDER (192 down to 3 ticks at PPQN 48), and one
//     192-tick note at FF5's measured ~36 ticks/s is ~5 s -- which is what the 1.4 % difference between
//     $27 and $24 is about.
//   * nothing else. The tempo does NOT use it, because VGMTrans' expression multiplies the target BYTE.
inline constexpr double kFf6Timer0Hz = 8000.0 / (256.0 - 0x27);

// THE DELAY CONVERSION'S RATE, AND IT IS `kFf6Timer0Hz` RATHER THAN A SEPARATE TICK CONSTANT.
//
// Rule V-3 converts a delay through SECONDS, and a delay is a count of FF6 ticks. FF6's tick is the
// driver's own 36.8664 Hz overflow -- the tick and the timer agree here because the note LENGTHS come from
// the ladder at PPQN 48, which is the same clock the delay counts. An earlier attempt in this round added
// a "tick = timer / 4" constant and pointed the delay at it; that four was FF5's WITHDRAWN guess (see
// above) and it made every delay four times too short besides.
inline constexpr double kFf6DelayTickHz = kFf6Timer0Hz;

// VGMTrans' tempo model, as used for FF5 with FF6's timer: the operand is a FRACTION OF A PERIOD
// (`operand / 256`), and the ticks-per-second scale is `125 x TIMER0_FREQUENCY`. Both readings agree that
// the operand is not a period in ticks; that distinction is what docs/44 records as the "unresolved
// absolute scale" and it is not re-litigated here.
inline constexpr double kFf6TicksPerQuarter = 48.0;

// CHRONO TRIGGER'S TEMPO LAW, and why its effective BPM lands where FF6's does at the same operand.
//
// CT's driver starts timer 0 with `$2A` (8000/214 = 37.3832 Hz; FF6's is `$27` = 36.8664 Hz) AND scales
// every `$F0` operand by +20/256 inside the driver (`newTempo += (newTempo * 0x14) >> 8`, VGMTrans'
// AKAOSNES_V4_CT branch). The two changes very nearly cancel, which is why the same tempo operand sounds
// at the same tempo on both cartridges, and the conversion must apply BOTH: using FF6's law on a CT
// operand would be 0.93x too fast, and applying only the timer would be 1.075x too slow.
//
// MEASURED against the oracle: `CTSNES/102 Chrono Trigger.spc`'s first `$F0` operand is 130, and
// VGMTrans' MIDI for that file says 130.21 BPM -- exactly this law.
[[nodiscard]] inline int ff6CtScaledTempoOperand(int operand) noexcept {
  return operand + ((operand * kCtTempoOperandScaleNumerator) >> 8);
}

// --- FF6's LFO: THE LAWS AS MEASURED ON THE CARTRIDGE (2026-10-19) --------------------------------
//
// Everything below supersedes the docs/49-50 model this header carried before. That model read the two
// `$C9` operands (delay, raw[1], raw[2]) as (delay, depth, rate), collapsed them into
// `increment = ((rate+1)*256/depth) & ~3`, and converted that increment to Hz with 2359.45. A direct
// measurement (Mesen 2 MCP rig, frame-timed traces of one-note .spc fixtures on the unmodified FF6
// driver - 43 traces, fixtures `ff6_o2_<raw1>_o3_<raw2>[...]`; docs/82 section 3) shows the operands
// DECOUPLE, and names each one by the effect it has:
//
//   raw[1] (`$C9+2`) = the FREQUENCY KNOB. The driver's per-voice countdown cell `$F6C1` is RELOADED
//        FROM IT (measured reloads: 18 for raw1=18, 8 for raw1=8) and decremented at a fixed
//        ~205.3 events/s; each wrap flips the triangle's direction, so
//              f_LFO = kFf6LfoHalfClockHz / raw[1]        kFf6LfoHalfClockHz = 102.63 Hz
//        Measured f on the sweep: 25.67 Hz at raw1=4, 12.83 at 8, 8.62 at 12, 5.705 at 18, 4.28 at 24,
//        3.21 at 32, 2.15 at 48 - i.e. the constant is 102.6-102.7 Hz across four octaves. It is
//        INDEPENDENT OF raw[2] (5.705 Hz at raw2=8, 18, 23, 47 and 63 alike) and INDEPENDENT OF TEMPO
//        (5.7048 Hz at tempo operand 46, 5.7041 at 70, 5.6981 at 140 - 0.12 % spread).
//
//   raw[2] & $3F (`$C9+3`; the driver masks it, confirmed by raw2=127 and 63 giving the SAME amplitude)
//        = the AMPLITUDE KNOB. The `$F7C0` increment cell really is
//        max(4, ((raw[2]&$3F)+1)*256/raw[1]), but it sets the AMPLITUDE, not the frequency: the S-DSP
//        PITCH register is the note's own pitch plus a UNIPOLAR 0..p-p triangle. P-p register units at
//        C4 (pitch 1608): 0, 0, 1, 2, 6, 12, 17, 23, 34, 46 for raw2 = 0, 1, 2, 4, 8, 16, 23, 32, 47, 63.
//        The amplitude is PITCH-RELATIVE like FF7's: key 48/60/84 hold 12.9/13.9/14.5 cents at the same
//        operands while the register units scale with the note (6/13/54). So the conversion can work in
//        CENTS and is exact across the keyboard; the register-unit form is only the measurement's unit.
//
// SO:      f (Hz)        = kFf6LfoHalfClockHz / raw[1]
//          p-p (cents)   = kFf6LfoAmpCentsPerStep * (raw[2] & $3F)
// both independent of the other operand and of tempo. THE OLD "increment -> Hz" DECOMPOSITION IS GONE:
// the driver still computes that increment, but it is not the frequency of anything.
inline constexpr double kFf6LfoHalfClockHz = 102.63;  // f = this / raw[1]; event clock = 2x this
// Amplitude: p-p register units = kFf6LfoAmpUnitsPerStep * (raw[2] & $3F) at the reference pitch (C4,
// register 1608). The least-squares fit over the operand sweep 8..63 is 0.7276 units/step (max residual
// 0.33 units). The amplitude is PITCH-RELATIVE, so the conversion uses the RELATIVE excursion and the
// cents form below is pitch-independent; the register-unit figure is the measurement's own unit.
inline constexpr double kFf6LfoAmpUnitsPerStep = 0.7276;
// The pitch register the amplitude law's REGISTER-UNIT form was measured against (C4's flat pitch).
inline constexpr double kFf6LfoAmpReferencePitch = 1608.0;

// FF6's vibrato p-p in CENTS for an amplitude operand: the register excursion is pitch-relative, so the
// relative swing is units/P_ref and the cents form needs no note pitch. Used by the depth mapping; the
// gates compare its output with the measured fixture values.
[[nodiscard]] inline double ff6LfoAmplitudeCentsPp(int amplitudeOperand) noexcept {
  const double units = kFf6LfoAmpUnitsPerStep * static_cast<double>(amplitudeOperand & 0x3F);
  const double relative = units / kFf6LfoAmpReferencePitch;
  if (relative <= 0.0) return 0.0;
  return 1200.0 * std::log2((1.0 + relative / 2.0) / (1.0 - relative / 2.0));
}

// FF6's TIMER. `8000/(256-$27)` = 36.8664 Hz is the SPC700 timer interrupt and the driver really does
// start it (`$0F8D`); the DELAY counters and the music tick run on it. The LFO does NOT: its event clock
// is the fixed 205.3 Hz above, which is why the LFO rate is tempo-independent while delays are not.
inline constexpr double kFf6LfoTickHz = kFf6Timer0Hz;

// FF7's side of the same contract, from the player's own law: `kAkaoVibratoRate1Hz / code`, so a LARGER
// FF7 code is a SLOWER LFO - the opposite direction from FF6's. Both directions are stated because a
// conversion that gets one of them backwards is a vibrato that sounds deliberate and is wrong.
inline constexpr double kFf7LfoHzAtRate1 = 6.25;

// FF7's rate codes are 8-bit and code 0 is not a usable divisor, so the grid is 1..255.
inline constexpr int kFf7LfoMinRate = 1;
inline constexpr int kFf7LfoMaxRate = 255;

// THE SHAPE THE CONVERTER EMITS, AND WHY THERE ARE TWO AXES TO CHOOSE ON.
//
// AXIS 1 - THE WAVEFORM. FF6's driver produces a TRIANGLE (measured: a smooth staircase, min = the
// note's own pitch, max = pitch + p-p, symmetric rise/fall), so the native-shaped target is FF7 form 09
// (16-entry triangle) and that is preferred. FF7's RATE GRID is the obstacle: a form's loop length is
// part of its frequency law (one table entry per `rate` effects clocks, docs/82 1.1), so form 09's grid
// is 243.75/(16*code) Hz - codes 1..4 are 15.23, 7.62, 5.08, 3.81 Hz - and the corpus's dominant FF6
// frequency, 5.70 Hz, lands 10.9 % slow on code 3. The converter therefore falls to form 0B (the
// 20-entry sine, grid 12.19/code) when the triangle cannot hold the rate within
// kFf6LfoSmoothRateLimitCents, and to the square (2-entry loop, fine grid) for the fastest sites
// (raw1=4 is 25.7 Hz, above every smooth form's top). The residual is reported in
// `Ff6LfoConversion::errorCents`; the target's grid is the limit.
//
// AXIS 2 - THE ONSET RAMP, MEASURED 2026-10-19. When the `$C9` DELAY operand is NON-ZERO (337 of the
// corpus's 340 vibrato sites; 305 of them delay 48), the cartridge's vibrato does not start at full
// depth: its first four cycles run at 1/4, 2/4, 3/4 and then full p-p, and the ramp REPLAYS at every
// note's key-on (measured on both notes of a two-note fixture; `trace_frame_ff6_d24/d48/d96_r23_x18`).
// With delay 0 there is NO ramp - the first cycle is already full (measured: `ff6_d0_*`). That is
// EXACTLY what FF7's ramped forms encode: form 08 (triangle) has 48 ramp entries = three 16-entry
// cycles at 1/4, 2/4, 3/4 of full, then loops at full; form 0A is the same ramp on the 20-entry sine;
// form 00 is a ramped staircase that then loops as a square. So the converter emits the RAMPED VARIANT
// when the delay operand is non-zero and the plain variant when it is zero - same loop length, same
// rate code, only the onset differs.
inline constexpr int kFf6LfoShapeTriangle = 9;      // FF7 form 09: 16-entry triangle, no ramp
inline constexpr int kFf6LfoShapeTriangleRamp = 8;  // FF7 form 08: same triangle, 3-cycle 1/4..3/4 ramp
inline constexpr int kFf6LfoShapeSine = 0x0B;       // FF7 form 0B: 20-entry sine, no ramp
inline constexpr int kFf6LfoShapeSineRamp = 0x0A;   // FF7 form 0A: same sine, 3-cycle ramp
inline constexpr int kFf6LfoShapeSquare = 1;        // FF7 form 01: pure square, no ramp
inline constexpr int kFf6LfoShapeSquareRamp = 0;    // FF7 form 00: ramp then full square loop
inline constexpr double kFf6LfoSmoothRateLimitCents = 250.0;
inline constexpr int kFf6LfoShapeTriangleLoop = 16;  // forms 08/09: count - 3 control - loopStart = 16
inline constexpr int kFf6LfoShapeSineLoop = 20;      // forms 0A/0B: 20

// FF7's CORPUS-DOMINANT vibrato, which ARRANGE uses in full: `delay 96 rate 1 shape 6` x976 of the
// 1077 FF7 0xB4 events, `depth 10` x977 (docs/10 section 10.4's census; docs/82 section 6). The old
// depth 20 was not the corpus mode. Named rather than inlined because Arrange is defined by using it.
inline constexpr int kFf7DefaultVibratoRate = 1;
inline constexpr int kFf7DefaultVibratoShape = 6;
inline constexpr int kFf7DefaultVibratoDepth = 10;
inline constexpr int kFf7DefaultVibratoDelay = 96;

// FF6's fifteen-value ladder is FOURTEEN values and FF7 packs eleven, so exactly the same decomposition
// problem FF5 has applies here - and FF6's ladder is a different set from FF5's, so FF5's answer cannot be
// copied. docs/49 section 5: `C0 60 40 48 30 20 24 18 10 0C 08 06 04 03` =
// 192 96 64 72 48 32 36 24 16 12 8 6 4 3 ticks at PPQN 48.
[[nodiscard]] std::span<const std::uint8_t> ff6DocumentedConvertNoteLengths() noexcept;

// One FF6 note length expressed as one or two FF7 lengths. `parts` is 1 or 2; with 2 the second part is
// what the format uses to hold a note longer than one length (a Tie, or a second Rest).
struct Ff6LengthSplit {
  int parts = 0;
  std::array<int, 2> ticks{};
  std::array<int, 2> index{};
};

// Greedy largest-FF7-length-that-fits, then the remainder when FF7 has it. Exact for all fourteen of
// FF6's values, and a test asserts that in FF6's INDEX ORDER rather than over the value set - the
// orderings differ, so a set argument is not a substitute.
[[nodiscard]] Ff6LengthSplit ff6SplitNoteLength(int length) noexcept;

// --- ARBITRARY TICK COUNTS: BSGAME'S `$E8` AND FF7'S `0xA2 NextNoteLength` CUE -------------------
//
// FF6 and CT note lengths come from the 14-value ladder, and `ff6SplitNoteLength` above decomposes all
// fourteen exactly into one or two FF7 lengths. RADICAL DREAMERS' `$E8 OnetimeDuration` breaks that
// assumption: the BSGAME decoder applies the operand to the next note-like byte, so a BsGame note can
// carry ANY length 1..255 (measured: 363 sites over the 24 snapshots, e.g. 5 and 7 ticks).
//
// THE MODEL KEEPS THE SOURCE FACT. A `$E8`-overridden note-like becomes ONE model event whose
// `deltaTime` is the exact source tick count -- no split into parts, no rounding -- because the canonical
// `akao::Sequence` is what EVERY output driver inverts: the native `rd` writer re-emits `$E8 <ticks>` from
// that deltaTime byte-exactly, and rounding here would destroy information before any target could use it.
//
// FF7'S OWN WAY TO WRITE AN ARBITRARY SPAN is `0xA2 NextNoteLength`: its one operand is a RAW TICK COUNT
// (`akao_seq.cpp`: `oneTimeDeltaTime = e.operand`), consumed by the NEXT note-like byte. So when a length
// is not itself one of FF7's eleven duration values (192,96,48,24,12,6,3,32,16,8,4), the converter emits
// `0xA2 <ticks>` immediately before the note-like event and the note byte carries the nearest legal
// length index; every decoder then reads back the EXACT source span. FF7 can therefore express even 1, 2
// and 5 ticks -- the three counts no sum of its duration table can make -- so this conversion rounds
// NOTHING. The `0xA2` is a control event: a V4 writer drops it with its existing named tally and writes
// the `$E8` from the deltaTime instead, which is why the native round trip is exact too.

// True when `ticks` is exactly one of FF7's eleven duration lengths, so the note byte's own index writes
// the span and no `0xA2` cue is needed.
[[nodiscard]] bool ff6Ff7LengthIsDirect(int ticks) noexcept;

// The FF7 length index whose VALUE is nearest to `ticks` (ties prefer the longer length). Used for the
// note byte of an `0xA2`-cued event: the byte must name a legal length, and this is the closest one while
// the cue carries the exact span.
[[nodiscard]] int ff6NearestFf7LengthIndex(int ticks) noexcept;

// --- LFO conversion (Rules V-1, V-2, V-3) ----------------------------------------------------

// An LFO frequency converted for the target, WITH ITS ERROR. The error is the whole point of Rule V-1:
// "report the nearest achievable and the error rather than silently clamping". `shape` is the FF7 form
// the conversion chooses (see the shape block above), and `smooth` is false exactly when that choice had
// to fall back to the square for rate fidelity.
struct Ff6LfoConversion {
  bool valid = false;
  double sourceHz = 0.0;   // FF6's measured law: kFf6LfoHalfClockHz / raw[1]
  int targetRate = 0;      // FF7's rate code for the chosen shape, direction inverted
  double targetHz = 0.0;   // what that code actually gives on that shape's loop
  double errorHz = 0.0;    // targetHz - sourceHz; reported, never hidden
  double errorCents = 0.0; // the error as a ratio in cents, which is how a listener hears it
  int shape = kFf6LfoShapeTriangle;  // FF7 form emitted (8/9 triangle, 0A/0B sine, 0/1 square)
  bool smooth = true;      // false when no smooth form could hold the rate (square fallback)
  bool ramped = false;     // true when the delay operand asked for the cartridge's onset ramp
  bool clamped = false;
};

// The frequency conversion from FF6's raw[1] frequency knob. `ramped` is the MEASURED onset behaviour:
// pass true when the `$C9` delay operand is non-zero, which makes the cartridge fade the vibrato in over
// its first four cycles (docs/82 3.1) - the conversion then selects the ramped form (08 / 0A / 00), the
// same waveform and loop length as the plain form but with the 3-cycle quarter-step ramp.
[[nodiscard]] Ff6LfoConversion ff6ConvertLfoRate(int frequencyOperand, bool ramped) noexcept;

// The no-ramp form of the same call, for callers that only care about the frequency grid (tests, and
// callers that have no delay operand to inspect). Equivalent to passing `ramped = false`.
[[nodiscard]] inline Ff6LfoConversion ff6ConvertLfoRate(int frequencyOperand) noexcept {
  return ff6ConvertLfoRate(frequencyOperand, false);
}

// THE AMPLITUDE MAPPING, measured: FF6's raw[2] & $3F sets a pitch-relative p-p excursion of
// kFf6LfoAmpCentsPerStep cents per step. FF7's 0xB5 depth is inverted through the player's own integer
// law (`ff7LfoRenderedCentsPp`), so the two sides are compared in the same unit.
[[nodiscard]] int ff6LfoDepthForAmplitude(int amplitudeOperand) noexcept;
[[nodiscard]] int ff6LfoAmplitudeForDepth(int ff7Depth) noexcept;

// The FF7 player's rendered p-p cents for a 0xB5 depth at the reference pitch: the same integer law
// player.cpp's `applyModulation` applies (positive offsets doubled). Exposed so the gates can compare
// the conversion against the player instead of against a second copy of the formula.
[[nodiscard]] double ff7LfoRenderedCentsPp(int ff7Depth) noexcept;

// Rule V-3: a delay in FF6 ticks becomes a delay in the target's ticks through SECONDS. The measurement
// confirms the delay operand counts MUSIC TICKS (24/48/96 -> 26/51/103 frames, 56.1 ticks/s at tempo 70),
// and the model's tick domain is the FF6 tick domain, so the converter passes FF6's tick rate and gets
// the identity - which is what the audit's 0 % delay error has always been.
[[nodiscard]] int ff6ConvertLfoDelay(int delayTicks, double targetTickHz) noexcept;

// --- FF6's `$DB` tuning: a REGISTER-PROPORTIONAL addend on the pitch register's tuning scale ---------
//
// Derived from the driver's own arithmetic and MEASURED against the cartridge's live voice state.
//
// THE HANDLER (ARAM `$174E`) is `mov $F760+x,a` / `ret`: one operand byte written to the voice's
// note-tuning cell. THE CONSUMER is the pitch routine (ARAM `$0554`), and it adds that byte to the
// PROGRAM TUNING WORD LOW BYTE BEFORE THE MULTIPLY (`clrc` / `adc a !$f760+x` in the parameter block),
// i.e.
//
//     T(n) = 256 + signed8(tuningWordLow + n)          cents = 1200 * log2( T(n) / T(0) )
//
// The addend's unit is therefore 1/256 OF THE TUNING SCALE (13.5..27 cents per unit, depending on the
// word's low byte), NOT the 1/65536 of the pitch register the earlier reading assumed (0.293 c/unit).
// That distinction is an audible defect, not a rounding difference: see the Spinach Rag measurement below.
//
// THE MEASUREMENT THAT SETTLED IT is the snapshot's own voice state in `FF6SNES/206 Spinach Rag.spc`.
// Its `$1A00` page gives program 32 the word `$60B0` (low byte `$B0`), tracks 4-7 issue `$DB 2`, and the
// captured state holds `$F760` low = 0 on voices 0-3 and 2 on voices 4-7 while `$F740` is `$B0/$60` on
// all eight. The pitch registers the driver computed are **0x0B04 and 0x0B24 for two voices playing the
// SAME note** (`$F761` = `$3B` on both) -- 1200*log2(2852/2820) = **+19.53 cents**. This law reproduces
// that to 0.03 cents (178/176); the superseded 1/65536 reading calls it +0.05 cents, rounds it to zero
// FF7 units and drops the command, which is exactly the user's "206 Spinach Rag missing detuned
// chorusing" (the two duplicated piano lines then play in unison).
//
// Pinned by `tests/ff6_tuning.cpp` section 3 across the corpus's 16 `$DB` sites in 8 songs and on BOTH
// import routes, with the snapshot's captured registers as the hardware witness.
//
// One FF6 `$DB` operand as cents, given the tuning word of the program in force (the `.spc` route's
// `$1A00` page, or the ROM route's slot-map + per-sample word). Callers that cannot supply the page use
// `ff6TuningCentsAtUnity` below, which is the SUPERSEDED model and is kept only so CT/BSGAME -- variants
// whose `$DB` page this build does not locate -- keep their historical behaviour.
[[nodiscard]] inline double ff6TuningCentsForWord(int operand, std::uint16_t tuningWord) noexcept {
  const auto scale = [](int raw) {
    return 256.0 + static_cast<double>(static_cast<std::int8_t>(static_cast<std::uint8_t>(raw & 0xFF)));
  };
  const double base = scale(static_cast<int>(tuningWord & 0xFFu));
  const double moved = scale(static_cast<int>(tuningWord & 0xFFu) + operand);
  if (base <= 0.0 || moved <= 0.0) return 0.0;
  return 1200.0 * std::log2(moved / base);
}

// THE SUPERSEDED MODEL, retained only as the fallback for a caller that cannot supply the tuning page
// (`Ff6ConvertOptions::haveFf6ProgramTuning == false`). It treats the operand as 1/65536 of the pitch
// register, which is 256x too small in scale; MEASURED against Spinach Rag's captured registers it is not
// the driver's law. Do not use it for FF6 when the page is known.
[[nodiscard]] inline double ff6TuningCentsAtUnity(int operand) noexcept {
  return 1200.0 * std::log2(1.0 + static_cast<double>(operand) / 65536.0);
}

// FF7's `0xD8 Tuning` resolution, READ FROM THE PLAYER THAT CONSUMES IT. `player.cpp` maps the signed
// byte as `raw / 128 * 12` semitones -- the documented FF7 range is ONE OCTAVE across a signed byte, which
// is what makes `0x80` = -1 octave -- so one raw unit is 12*100/128 = **9.375 cents**, NOT the 6.25
// (1/16 semitone) this constant carried in its first version. That 1.5x error was measured on the fixed
// Spinach Rag render: a converter value of 3 units came out of the player at 33.8 cents where the oracle
// has 19.5, because 3 x 9.375 = 28.125 and the extra came from the piano's own stretch. With the correct
// unit the same +19.56-cent law quantises to **2 units = 18.75 cents**, which is what the beat measurement
// in docs/175 WP-C reports.
inline constexpr double kFf7TuningCentsPerUnit = 9.375;

// --- the tempo law ---------------------------------------------------------------------------

// FF6's law (VGMTrans' expression at timer $27), kept for every FF6 caller and every existing test.
[[nodiscard]] double ff6BpmForTempoOperand(int operand) noexcept;
[[nodiscard]] std::uint16_t ff6PeriodForTempoOperand(int operand) noexcept;

// THE VARIANT'S LAW. FF6 is the functions above; Chrono Trigger applies its timer `$2A` and its in-driver
// +20/256 operand scale (see `ff6CtScaledTempoOperand` and the constants in `akao_snes_v4.h`).
//
// RADICAL DREAMERS' BSGAME MINOR USES FF6'S LAW UNCHANGED, AND THAT IS MEASURED RATHER THAN ASSUMED.
// VGMTrans starts V4's timer 0 from a per-minor constant (AkaoSnesSeq.cpp `parseHeader`: `$2A` for FM/CT,
// `$24` for RS2/LAL, the `else` branch `$27` for everything else, BSGAME included) and applies the +20/256
// operand scale only to the FM/CT branch (`EVENT_TEMPO`); BSGAME is therefore timer `$27` with NO scale,
// which is exactly the FF6 law above. CONFIRMED against VGMTrans' own MIDI export of
// `RDSNES/01 Summer Day.spc` (`scratch/radicaldreamers/vgm/Day of Summer.mid`, PPQN 48): its tick-0 tempo
// meta is 832000 us/quarter = 72.1154 BPM, and this law at the song's `$F0` operand 0x48 = 72 gives
// 60000000/(48*125*$27) * (72/256) = 72.1153846 BPM = exactly 832000 us. Its mid-song tempo metas land on
// integer operands 64/60/50/40 through the same expression. [M]
[[nodiscard]] double ff6BpmForTempoOperand(int operand, Ff6Variant variant) noexcept;
[[nodiscard]] std::uint16_t ff6PeriodForTempoOperand(int operand, Ff6Variant variant) noexcept;

// =============================================================================================
// THE BSGAME (RADICAL DREAMERS) COMMAND MAP, AND EVERY COMMAND'S ONE DISPOSITION
// =============================================================================================
//
// BSGAME is a DIFFERENT V4 MINOR: the walk, the note ladder, the note/command split, the pitch table and
// the `$C4-$F3` command family are FF6's, but `$F4-$FF` carry a re-arranged event map. This section names
// what the CONVERTER does with each of the 60 commands (`$C4..$FF`), so a conversion can be checked for
// silent drops instead of trusted: every opcode has exactly one class, and a test forbids `Unmapped` for
// all 60.
//
// WHERE THE MAP COMES FROM. The authoritative reading is VGMTrans' `AkaoSnesSeq.cpp` BSGAME branch
// (`else if (minorVersion == AKAOSNES_V4_BSGAME)`, its `EventMap` assignments for `$F4..$FF`), whose
// `BSGAME_VCMD_LEN_TABLE` is byte-identical to the 60-byte table this build measured at ARAM **$1864**
// (driver base $0200 + $1664) in the 24 `RDSNES/` snapshots. [M] The table's widths are what the decoder
// walks with; the handler names are what the converter maps from. Where VGMTrans does not redefine a
// command, the FF6 V4 map applies unchanged [M]:
//
//   $C4-$F3  SHARED WITH FF6's V4 (VGMTrans redefines only $F4-$FF). The converter's existing FF6 cases
//            run unchanged, which is the requirement "keep identical behaviour where semantics are the
//            same": Volume, VolumeFade, Pan/PanFade, PitchSlide, Vibrato, Tremolo, the pan LFO, Noise,
//            PitchMod, EchoOn/Off, Octave/Transpose, Tuning, ProgramChange, the four explicit ADSR
//            commands, LoopStart/End, Slur/Legato, OnetimeDuration, the two SFX jumps, Tempo/TempoFade,
//            EchoVolume and the second PanFade all keep their measured FF6 mappings and their existing
//            loss tallies. Two of them are counted drops there and stay counted drops HERE (never
//            silent): `$E1` ADSR-default (FF6's table is runtime-built) and `$E9`/`$EA` SFX jumps.
//            `$E8` OnetimeDuration is applied by the DECODER FOR EVERY V4 VARIANT (2026-10-27; it used to be
//            BSGAME-only. RD's measurement: 363 sites; without it `02 Under the Moonlight`'s max tick is 69,912
//            against VGMTrans' 9,022, with it 9,024. CT's measurement: `118 Boss Battle 1`'s first notes are
//            tick 2 against the VGMTrans MIDI, and ignoring the override delayed six tracks by 190 ticks). The
//            decoder therefore overrides the next note-like's length and the command itself is a LOSSLESS
//            mapping -- no command-level drop for any variant. The CONVERTER keeps
//            that exact span in the model (`deltaTime` = the source ticks) and, for FF7, writes a length
//            that is not directly one of FF7's eleven duration values via the exact
//            `0xA2 NextNoteLength` cue -- so NOTHING is rounded (see the cue block below).
//
// THE COMMANDS BSGAME REDEFINES (or that mean something new), EACH MAPPED TO EXACTLY ONE CLASS.
// VGMTrans' BSGAME branch sets `$F4..$FF`; `$F5` LoopBreak, `$F6` Goto and `$FF` End keep FF6's meaning,
// so nine commands carry new meanings and are listed here (the other three are the shared cases above):
//
//   $F4 Volume(Alternate), 1 byte masked $7F  -> MAPPED to an FF7 cue.
//        VGMTrans: `EVENT_VOLUME_ALT` -> `addExpression(vol & 0x7f)`. That is the SAME second volume
//        cell Chrono Trigger's `$FD` is (the two games use one driver design; the operand is 7-bit and
//        multiplies the `$C4` volume in hardware), so the conversion reuses the CT path: `0xA8 Expression`
//        carrying the PRODUCT of the two cells (`emitCombinedVolume`). [M VGMTrans; C reuses a measured law]
//
//   $F7 EchoFeedback, 1 byte  -> APPROXIMATION, named.
//        VGMTrans: `EVENT_ECHO_FEEDBACK` (one byte, `Type::Reverb`). The FF7 target has NO echo feedback
//        command at all -- its reverb is one preset index plus a wet depth -- so no FF7 cue can carry it.
//        The converter keeps the value where it is truthful (the model's `SnesEchoState::feedback`, the
//        S-DSP EFB register the source asked for) and names the loss in the report. It is NOT mapped onto
//        `0xEA ReverbDepth`: depth is the amount of wet signal, not the feedback coefficient, and trading
//        one for the other would be a wrong sound rather than a loss. [M VGMTrans; C target has no EFB]
//
//   $F8 EchoFIR, 1 byte (a filter TABLE INDEX)  -> APPROXIMATION, named.
//        VGMTrans: `EVENT_ECHO_FIR`. The operand indexes the driver's FIR filter table; that table's
//        address/content is NOT located for BSGAME (FF6's own is also unfound -- Rule E-2, docs/50
//        section 14 item 4), so the eight coefficients cannot be recovered from the stream. The model's
//        `SnesEchoState::fir` therefore keeps the identity vector and the report says the index was seen
//        and could not be resolved. [M VGMTrans; C table unlocated]
//
//   $F9 CpuControlledSetValue, 1 byte  -> REPORT-ONLY.
//        VGMTrans `addUnknown`: it sets the value the GAME CPU compares in its conditional jump. It is
//        not music and the PSX sequence cannot carry it; counted once per site and named. [M]
//
//   $FA CpuControlledJumpV2, 1 selector + u16 destination (3 bytes)  -> REPORT-ONLY.
//        The decoder reports the site; whether it branches is a value the GAME CPU writes, so the track
//        continues linearly (VGMTrans does not follow it either). [M]
//
//   $FB/$FC PercussionOn/PercussionOff, no operand  -> APPROXIMATION (re-keyed through CT's kit path).
//        VGMTrans: `EVENT_PERC_ON`/`EVENT_PERC_OFF` change what a note byte MEANS (a kit index, not a
//        pitch; notes are emitted at `noteIndex + KEY_BIAS` with KEY_BIAS = 60). The converter's CT
//        percussion path is exactly that: while the mode is on, a note becomes program
//        64+drumIndex at key 60+drumIndex, and `$FC` restores the melodic program. THE KIT TABLE ITSELF
//        -- the driver's instrument definition -- IS NOT ESTABLISHED for BSGAME (the CT kit's twelve
//        entries were measured; RD's table address/format has not been found), so the kit mapping is an
//        approximation with a named diagnostic, not a claim: the imported bank supplies the rows and a
//        hole plays nothing. [M VGMTrans; U kit table]
//
//   $FD Unknown1 (1 byte), $FE Unknown0 (no operand)  -> REPORT-ONLY, with counts.
//        VGMTrans maps both to `EVENT_UNKNOWN*` in its BSGAME branch, i.e. it continues the walk and
//        records an unknown event rather than ending the track. No semantics are established, so nothing
//        is invented: each site is counted and the report names it. [M VGMTrans; U meaning]
//
// THE TERMINATORS. `$FF End` ends the track. `$EB` is a terminator that CARRIES ONE OPERAND BYTE in
// BSGAME's length table ($EB = 1 here, 0 in FF6's) -- the decoder consumes the byte and ends the walk; the
// converter emits nothing for it, exactly as it emits nothing for `$FF`. `$EC-$EF` remain duplicated
// FF6-style terminators (length 0). [M table]
//
// THE CENSUS. `Ff6ConvertCensus::bsGame*` below counts every command site by class for an RD song, and
// `ff6BsGameCommandLedgerFor` is the same walk over a decoded song without converting it. FF6 and CT
// songs never fill these fields, so their reports and tests are untouched.
enum class Ff6BsGameCommandClass : std::uint8_t {
  // The source command becomes an FF7 cue (directly, through the shared V4 case, or as note state).
  Mapped = 0,
  // An FF7 cue is emitted as a NAMED approximation, or the command is dropped WITH a named reason.
  Approximation = 1,
  // Non-musical CPU/unknown state: counted and named, no cue (and no lane: it has no musical effect).
  ReportOnly = 2,
  // A terminator. The track is closed by the emitter's own layout; no FF7 cue exists for an end.
  End = 3,
  // NOT CLASSIFIED. A test forbids this for every opcode in $C4..$FF of a BSGAME song.
  Unmapped = 4,
};

struct Ff6BsGameCommandRule {
  std::uint8_t opcode = 0;
  Ff6BsGameCommandClass cls = Ff6BsGameCommandClass::Unmapped;
  // One line naming what the converter does (for a report or a test failure). Untranslated, like an
  // error code: it describes the format.
  const char* detail = "";
};

// The 60 rules (`$C4..$FF`), in opcode order, with `Unmapped` for any hole. A test pins that there is no
// hole and that the seven redefinitions carry the classes stated above.
[[nodiscard]] std::span<const Ff6BsGameCommandRule> ff6BsGameCommandRules() noexcept;

// One opcode's class under the BSGAME map; `Unmapped` for anything outside `$C4..$FF` or without a rule.
[[nodiscard]] Ff6BsGameCommandClass ff6BsGameCommandClassFor(std::uint8_t opcode) noexcept;

// The class's name, as the report prints it.
[[nodiscard]] const char* ff6BsGameCommandClassName(Ff6BsGameCommandClass cls) noexcept;

// WHAT A SONG'S COMMANDS ADD UP TO, by class. This is the loss ledger the report's summary line is built
// from: every command site lands in exactly one bucket, so `unmapped == 0` plus `total() == the decoder's
// command-site count` is the "no silent drop" proof. [C]
struct Ff6BsGameCommandLedger {
  std::size_t mapped = 0;
  std::size_t approximated = 0;
  std::size_t reportOnly = 0;
  std::size_t ends = 0;
  std::size_t unmapped = 0;
  // The opcodes behind the two lossy classes, so the report can name WHICH commands were approximated /
  // dropped rather than only how many. `ends` are not listed: a terminator is not a loss.
  std::map<int, std::size_t> approximationByOpcode;
  std::map<int, std::size_t> reportOnlyByOpcode;

  [[nodiscard]] std::size_t total() const noexcept {
    return mapped + approximated + reportOnly + ends + unmapped;
  }
};

// Walk a decoded song's `Ff6Track::events` once and count every command by class. The function does not
// care about the variant: it is meaningful for a BSGAME song, and the converter only calls it for one.
[[nodiscard]] Ff6BsGameCommandLedger ff6BsGameCommandLedgerFor(const Ff6Song& song);

// --- the noise generator: S-DSP `FLG.NCK` -> PSX SPUCNT noise clock ----------------------------
//
// THE OPERAND of FF6/CT's `$CF NoiseFreq` is the S-DSP's 5-bit noise clock (the handler stores `a & $1F`;
// VGMTrans masks the same way). The two chips clock their noise LFSRs by different laws: the S-DSP at
// `32000 / CounterRate[nck]` Hz (ares' `DSP::CounterRate`, which reproduces SnesLab's measured table: NCK 31
// = 32 kHz, 15 = 400 Hz, 1 = 15.6 Hz), the PSX at `44100 * 2^((clock >> 2) - 15)` Hz with only SIXTEEN real
// rates (`chip/spu_noise.h`). This is the nearest-clock mapping, which is the best the target's grid can do;
// the converter reports the residual in cents. `nck` is masked to 5 bits; 0 (the S-DSP's "the LFSR never
// steps" setting) takes the slowest target clock because the target has no off.
[[nodiscard]] int ff6NoiseClockForSnesNck(int nck) noexcept;

// --- options ---------------------------------------------------------------------------------

// CHRONO TRIGGER'S PERCUSSION PROGRAM RANGE. A CT track in percussion mode (`$FB`/`$FC`) plays drum indices,
// not pitches: the note byte's low part selects one of TWELVE entries in the driver's `[SRCN, key, pan]` table
// at ARAM $F120. The imported bank appends one articulation per drum and reaches it through this reserved
// program range, so the converter emits `0xA1 ProgramChange (base + drumIndex)` for such notes and the note
// key `60 + drumIndex` (VGMTrans' AKAOSNES_V4_CT model: `noteIndex + KEY_BIAS - transpose`). The range cannot
// collide with a melodic program: a CT `$DC` operand is an S-DSP SRCN slot and the S-DSP has 64 of them.
inline constexpr std::int32_t kFf6CtPercussionProgramBase = 64;

// --- CHRONO TRIGGER'S PER-PROGRAM ENVELOPE (the fix for CT's flat, hold-for-ever notes) ------------
//
// THE DEFECT. The CT driver's instrument loader (ARAM `$1AD2`; `$1ABA` in the `$18`-shifted rip) copies
// each slot's two-byte S-DSP envelope pair out of the table at ARAM **`$1F80 + 2*program`** into the
// voice's runtime cell when a note starts. No path in this tree read that table for CT, so every CT note
// kept the bank's neutral `$FF/$E0` -- instant attack and **sustain rate 0**, which the S-DSP's own rate
// table defines as HOLD FOR EVER (docs/46 section 2.2). That is the reported "missing ADSR": a piano whose
// cartridge envelope decays at sustain rate 14 (a 3.0 ms step) held flat instead, and a song's per-program
// envelope never reached the PSX side at all.
//
// THE TABLE IS REAL, AND IT IS PER SONG IN THE SLOTS A SONG USES. MEASURED over the 92 `CTSNES/*.spc`
// captures: slots 0..31 hold the resident set's defaults (`FF/E0`, `00/00`, `FF/FF`) in every snapshot,
// while the song programs (32+) carry real pairs that differ per song -- Memories of Green slot 33 =
// `FF/EE`, Corridors of Time 32 = `FF/EE` and 35 = `FF/F0`, Ruined World 33 = `FF/EA`, Fanfare 1 34 =
// `FF/EC`, Peaceful Days 33 = `FF/ED`, `102 Chrono Trigger` 32 = `FE/E0`. The pair means
// AR(4) | DR(3) in ADSR1's low bits and SL(3) | SR(5) in ADSR2 (docs/46 section 2.1), and the snapshot's
// per-voice shadow at ARAM `$F540` mirrors the live DSP ADSR1/ADSR2, which is how the table was proven to
// be what note-on loads.
struct Ff6CtSlotEnvelope {
  std::uint8_t adsr1 = 0;   // S-DSP ADSR1: bit 7 = ADSR mode, bits 6-4 = decay rate, bits 3-0 = attack
  std::uint8_t adsr2 = 0;   // S-DSP ADSR2: bits 7-5 = sustain level, bits 4-0 = sustain rate
  bool present = false;     // false = no envelope in the table; the bank row's own envelope stands
};

// A pair the driver's table actually carries, as opposed to the unused tail's filler. MEASURED: once a
// snapshot's song programs run out, the rest of the `$1F80` page holds a repeated `$C2/$1F` word (the
// value `$1FC2`, the sequence-init pointer), and the page also carries `$00/$00` (an unloaded slot) and
// `$FF/$FF` (untouched). A real cartridge instrument never uses `$C2/$1F`: as an envelope it would mean
// sustain level 0 with sustain rate 31, an instant drop to silence, which no sample in the library has.
[[nodiscard]] constexpr bool ff6CtSlotEnvelopePresent(std::uint8_t adsr1, std::uint8_t adsr2) noexcept {
  if (adsr1 == 0x00 && adsr2 == 0x00) return false;
  if (adsr1 == 0xFF && adsr2 == 0xFF) return false;
  if (adsr1 == 0xC2 && adsr2 == 0x1F) return false;
  return true;
}

// The S-DSP's SRCN operand is six bits, so no program above 63 exists to key this table.
inline constexpr std::size_t kFf6CtSlotCount = 64;

struct Ff6ConvertOptions {
  // FF6 sample number -> FF7 program, from the mapping modal. FF6 writes the operand STRAIGHT INTO SRCN,
  // so the key is a sample number and not a program in some other space (docs/49 section 10A).
  std::map<int, int> instrumentMapping;

  // Per-sample transposition in semitones, from the modal's TRANSPOSE column. The source sound is not
  // retuned; this moves where notes are named and placed.
  std::map<int, int> instrumentTransposeSemitones;

  // When true, the sequence addresses the FF6 sample bank with FF6's native sample numbers (slots),
  // bypassing instrumentMapping. This matches FF4's replaceSoundbank and FF5's useSampleIdsAsPrograms.
  bool replaceSoundbank = false;

  // THE SONG'S ORDINAL IN `kFf6RomSongs`, which is what keys the per-song tables
  // (`ff6_slot_map_generated.h`). -1 means "unknown", and then the per-song envelope is NOT emitted and the
  // program change carries no ADSR -- which is what happened for every song before this field existed.
  int songOrdinal = -1;

  // CHRONO TRIGGER'S PER-PROGRAM ENVELOPE TABLE, keyed by the `$DC` operand (an S-DSP SRCN slot). The
  // `.spc` route fills it from the loaded snapshot's own ARAM `$1F80` page inside
  // `decodeFf6AramSongToFf7`; the ROM route fills it from the plan generated per ROM song index. When no
  // entry is present the converter keeps the old behaviour (no slot envelope emitted), so a caller that
  // supplies nothing -- including every FF6 caller -- is unchanged.
  std::array<Ff6CtSlotEnvelope, kFf6CtSlotCount> ctSlotEnvelopes{};

  // CHRONO TRIGGER'S PER-PROGRAM PITCH TUNING WORDS, keyed by the `$DC` operand (an S-DSP SRCN slot).
  // The `.spc` route fills it from the loaded snapshot's own ARAM `$1F00` page inside
  // `decodeFf6AramSongToFf7`; it is what the driver's pitch-target routine (`$06BD`) reads as
  // `$F380+X`/`$F381+X`, i.e. the two bytes that scale a note's pitch-table entry. Without it the driver's
  // own slide targets cannot be computed, so `ff6AnnotateCtDriverPitchSlides` does nothing and the
  // converter keeps its historical semitone-ratio model for slides.
  std::array<std::uint16_t, kFf6CtSlotCount> ctProgramTuning{};
  bool haveCtProgramTuning = false;

  // FINAL FANTASY VI'S PER-PROGRAM PITCH TUNING WORDS, keyed by the `$DC` operand (an S-DSP SRCN slot).
  //
  // WHY THE CONVERTER NEEDS THIS PAGE. FF6's `$DB Tuning` is NOT a flat interval: the driver adds its
  // operand to the pitch register's TUNING WORD LOW BYTE before the multiply, so the cents it produces
  // depend on the program's own tuning word (see `ff6TuningCentsForWord`). Measured on FF6SNES/206
  // Spinach Rag: the piano's word is `$60B0`, and tracks 4-7's `$DB 2` is +19.53 cents of real detune
  // ($F760 low 0x00 vs 0x02, pitch registers 0x0B04 vs 0x0B24 in the snapshot); the superseded 1/65536
  // reading calls the same command +0.05 cents, rounds it to zero FF7 units and DROPS it -- which is the
  // user's "missing detuned chorusing".
  //
  // THE TWO ROUTES FILL IT FROM THEIR OWN SOURCES, and neither can be inferred from the other:
  //   * the `.spc` route reads the loaded snapshot's own ARAM `$1A00` page inside `decodeFf6AramSongToFf7`
  //     (the driver's instrument loader names that address, and the snapshot IS the runtime state);
  //   * the ROM route joins the song's per-song slot map (`kFf6SlotMap[songOrdinal][program]`) to the
  //     measured per-sample word (`ff6SampleTuningWord(row)`), inside `decodeFf6RomSongToFf7`.
  // `haveFf6ProgramTuning == false` keeps the historical unity-entry model, so a caller that supplies
  // nothing (CT, BSGAME, or a bare `convertFf6SongToFf7` call) is unchanged -- those variants do not have
  // this page located in this build, and changing their pitch behaviour without a measurement would be
  // the kind of silent approximation this tree's gates exist to refuse.
  std::array<std::uint16_t, kFf6CtSlotCount> ff6ProgramTuning{};
  bool haveFf6ProgramTuning = false;

  // CHRONO TRIGGER'S PER-SONG ECHO STATE for the ROM route. A CT cartridge song has no `.spc` register
  // block, so before this field the converter used corpus defaults for every song (EDL 5 = 80 ms); the
  // snapshots measure EDL 3..15 with only 24 of 92 at 5 -- the reported wrong echo delay. The ROM decode
  // fills this from `ct_rom_echo_generated.h` (the song's canonical capture's own DSP registers).
  // `haveCtRomEcho` false keeps the old corpus fallback, so an FF6 caller is unchanged.
  CtRomEchoState ctRomEcho{};
  bool haveCtRomEcho = false;

  // THE BSGAME (RADICAL DREAMERS) PER-PROGRAM ENVELOPE TABLE, from the snapshot's own ARAM $2380 page.
  //
  // The SAME object and the same filler rules as CT's table above (one S-DSP (ADSR1, ADSR2) pair per
  // program; `ff6CtSlotEnvelopePresent` rejects the unused tail), but at a DIFFERENT ADDRESS: RD's
  // instrument loader sits at ARAM `$1D33` and reads `$2300`/`$2380`, measured in 24 of 24 `RDSNES/`
  // snapshots by the BSGAME probe (rd-decode's `Ff6AramProbe::adsrTableAram` = $2380 for BsGame).
  //
  // IT IS A SEPARATE FIELD FROM `ctSlotEnvelopes` ON PURPOSE: the two tables are different pages with
  // different provenance, and reusing CT's field would either overwrite a CT song's own table or let a
  // BSGAME page be read as a CT one -- a silent change to CT semantics, which the conversion must not
  // have. Empty (`present == false` everywhere) means the bank's own envelope stands, which is the
  // documented fallback and is COUNTED in the report so the loss is named.
  std::array<Ff6CtSlotEnvelope, kFf6CtSlotCount> bsGameSlotEnvelopes{};
  bool haveBsGameSlotEnvelopes = false;

  // THE TWO PATHS. False = CONVERT (carry FF6's LFO across, converted). True = ARRANGE (discard the FF6
  // LFO and use FF7's default vibrato, and map onto FF7's own samples).
  bool arrange = false;

  // In ARRANGE, the FF7 program the whole song is mapped onto. -1 means "use `instrumentMapping` as it
  // stands", which is what a caller that has already chosen FF7 programs wants.
  int arrangeProgram = -1;

  // Convert volume fades to `0xA9 ExpressionFade`. When false they are dropped and counted.
  bool convertSwellsToExpressionFade = true;

  // PSX SPU reverb preset written into the sequence header.
  int reverbType = 7;

  // Whether the preset is derived from the song's echo delay via psxReverbFromEchoDelay
  bool deriveReverbFromEcho = true;
  double echoDelayMs = 80.0;
  int reverbDepth = 2016;  // default ~20% wet like FF5/FF4 if not specified

  // What the FF7 side does about echo, given Rule E-1: FF6's routing is per voice and FF7's is global.
  enum class EchoPolicy {
    // One global decision derived from the song's own per-track routing, with the disagreement counted.
    GlobalFromSong = 0,
    // Emit nothing and count the song as unrepresentable. For a caller that would rather have silence
    // than a wrong global send.
    Drop = 1,
  };
  EchoPolicy echo = EchoPolicy::GlobalFromSong;

  // THE HEADER'S 16-BIT ID AT 0x04. 0 is not a song index and an exported PSF with one does not play, so
  // the default keeps it non-zero and the import passes the source ordinal.
  int songId = 1;

  // Which CPU-controlled branch to take (0 = StopAndReport, 1 = Tier 1 loop, 2 = Tier 2 gate 1, 3 = Tier 3 gate 2).
  int cpuJumpBranch = 0;

  // THE SRCN A VOICE STARTS WITH, carried into the ARAM decode. 0 (the default) keeps every existing
  // caller byte-identical: the decoder's `lastProgram` stays -1 and no initial program change is
  // emitted. The CT SOUND-EFFECT decode passes 2 -- the driver's SFX start leaves a voice on sample slot
  // 2 before any `$DC` -- which `decodeFf6AramSongToFf7` forwards to `Ff6DecodeOptions::initialProgram`
  // and the converter emits as each track's first `0xA1 ProgramChange` (docs/130 section 5).
  int initialProgram = 0;
  // THE CT SOUND-EFFECT PLAYER'S OWN ENVELOPE LAW, measured from the oracle captures (docs/152):
  // the player's key-on pairs keep SL 7 (full) while the streams carry `$DF 02`, so `$DF` is not a
  // sustain-level write there and the converted SL 5/9 dragged every decay shape off. Set only by
  // `ctDecodeRomSoundEffect`; every song decode keeps `$DF` -> `0xAF`.
  bool ctEffectPlayer = false;
};

// FILL THE CT PER-PROGRAM ENVELOPE TABLE FROM A SNAPSHOT'S ARAM. `adsrTableAram` is the page the driver's
// instrument loader names (`Ff6AramProbe::adsrTableAram`: ARAM `$1F80` for CT), and the pairs sit at
// `table + 2*program`. Returns how many slots carry a real envelope (see `ff6CtSlotEnvelopePresent` for
// what is rejected as filler). A zero page is refused rather than read as if it were a table.
[[nodiscard]] std::size_t ff6FillCtSlotEnvelopesFromAram(std::span<const std::uint8_t> aram,
                                                        std::uint16_t adsrTableAram,
                                                        Ff6ConvertOptions& options) noexcept;

// THE SAME FILL FOR BSGAME'S `$2380` PAGE. Shares the CT helper's body so the filler rules cannot drift
// between the two tables; the count is returned and sets `options.haveBsGameSlotEnvelopes`. A zero page
// is refused rather than read as if it were a table.
[[nodiscard]] std::size_t ff6FillBsGameSlotEnvelopesFromAram(std::span<const std::uint8_t> aram,
                                                            std::uint16_t adsrTableAram,
                                                            Ff6ConvertOptions& options) noexcept;

// --- the conversion census -------------------------------------------------------------------

// What a conversion WOULD emit and what it would have to drop, gathered without producing a sequence, so
// completeness is a property of the CORPUS rather than of one song.
struct Ff6ConvertCensus {
  std::size_t tracks = 0;
  std::size_t notes = 0;
  std::size_t ties = 0;
  std::size_t rests = 0;

  // THE EXACTNESS CHECK, in ticks. A split note emits two FF7 events, so `noteEvents` exceeds the count.
  std::int64_t totalTicks = 0;
  std::int64_t emittedTicks = 0;
  std::size_t noteEvents = 0;

  // A held-note class with no preceding sounding note has nothing to extend and becomes a rest.
  std::size_t tieWithNoPrecedingNote = 0;
  std::size_t undecomposable = 0;

  std::map<int, std::size_t> commandCounts;
  std::map<int, std::size_t> programOperands;

  // Rule V-1's ledger: how many LFO settings were converted, and the worst rate error in cents.
  std::size_t vibratoConverted = 0;
  std::size_t tremoloConverted = 0;
  double worstLfoErrorCents = 0.0;
  // The measured shape policy's ledger (docs/82 3.1): which FF7 form each converted site emits. The
  // corpus should be overwhelmingly triangle with a few sine and square sites; a change that turns the
  // triangle off entirely moves every count into `lfoSquareSites`, which a gate checks.
  std::size_t lfoTriangleSites = 0;
  std::size_t lfoSineSites = 0;
  std::size_t lfoSquareSites = 0;

  // Rule S-1's ledger: notes emitted under a slur or legato, which is what the flag actually changes.
  std::size_t notesUnderSlur = 0;
  std::size_t notesUnderLegato = 0;

  // Rule E-1's ledger: how many tracks asked for echo and how many did not. A song where the two differ
  // CANNOT be represented by one global switch, and this is the number that says so.
  std::size_t tracksWithEcho = 0;
  std::size_t tracksWithoutEcho = 0;

  std::size_t reachedEnd = 0;
  std::size_t stoppedOnCpuJump = 0;
  std::size_t budgetExhausted = 0;

  // THE BSGAME (RADICAL DREAMERS) LOSS LEDGER. Filled only for a `Ff6Variant::BsGame` song; every field
  // stays 0 for FF6 and CT, so their reports and the tests that read them are byte-identical to before.
  // `unmapped` must be 0: it is the "a command has no disposition" failure the classification exists to
  // make impossible, and the corpus gate asserts it over all 24 RD snapshots.
  Ff6BsGameCommandLedger bsGame;
  // BSGAME'S `$E8`-OVERRIDDEN LENGTHS. The model keeps each one EXACTLY (one note-like event, deltaTime =
  // the source tick count), so nothing is rounded; a length that is not one of FF7's eleven duration values
  // additionally gets an `0xA2 NextNoteLength` cue so the FF7 target can write the exact span. These two
  // counters are the report's ledger for that mechanism. Zero for FF6/CT (their lengths come from the
  // ladder, which `ff6SplitNoteLength` expresses exactly).
  std::size_t bsGameOverriddenDurations = 0;
  std::size_t bsGameA2CueLengths = 0;  // overridden lengths not directly one of FF7's eleven values
};

[[nodiscard]] Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song);
[[nodiscard]] Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song, const Ff6ConvertOptions& options);

// --- entry points ----------------------------------------------------------------------------

[[nodiscard]] base::Result<akseq::codec::akao::Sequence> convertFf6SongToFf7(
    const Ff6Song& song, const Ff6ConvertOptions& options = {});

// CHRONO TRIGGER'S `$C8` SLIDE TARGETS, COMPUTED BY THE DRIVER'S OWN ARITHMETIC.
//
// The V4-CT pitch-target routine (ARAM `$06BD`, ported as `ff6PitchTargetRoutine` in `akao_snes_v4.h`) turns
// a virtual note number into a 16-bit pitch position through the driver's pitch table, its per-program
// tuning word and a shift that WRAPS in sixteen bits. A `0xA4` slide can only say "by N semitones", which
// cannot express a wrapped target (Lavos' `C8 0D 4E`, +78: the driver aims at 64,256 where the ratio model
// aims at ~457,600). This walks the converted sequence track by track — following its notes (the slide's
// origin is the note's pitch position), its program changes (which select the tuning word) and its
// `0xA4` slides (which accumulate on the driver's virtual-note cell) — and fills
// `Sequence::driverPitchSlides` so the Player can emit the driver's own trajectory.
//
// Does nothing (returns 0) unless `options.haveCtProgramTuning`; the caller (`decodeFf6AramSongToFf7`) fills
// that from the snapshot's ARAM. Returns the number of slides annotated.
[[nodiscard]] std::size_t ff6AnnotateCtDriverPitchSlides(akseq::codec::akao::Sequence& sequence,
                                                         const Ff6ConvertOptions& options);

// --- exposed for tests -----------------------------------------------------------------------

// FF7's note/tie/rest opcodes for a length index: `class * 11 + index`.
[[nodiscard]] constexpr std::uint8_t ff6Ff7TieOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(12 * 11 + lengthIndex);
}
[[nodiscard]] constexpr std::uint8_t ff6Ff7RestOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(13 * 11 + lengthIndex);
}
[[nodiscard]] constexpr std::uint8_t ff6Ff7NoteOpcode(int key, int lengthIndex) noexcept {
  return static_cast<std::uint8_t>((key % 12) * 11 + lengthIndex);
}

// FF7's key ceiling; a part pushed past it by a transpose is clamped and COUNTED.
inline constexpr int kFf6Ff7KeyMax = 191;

}  // namespace akseq::codec::snes
