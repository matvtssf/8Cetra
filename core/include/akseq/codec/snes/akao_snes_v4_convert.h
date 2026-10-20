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

// FF6's LFO rate law. THE DOCUMENTED FORM WAS OVER-GENERALISED FROM A SINGLE ANCHOR; this is the
// correction, measured from the cartridge at 1.000 rows per emulated frame.
//
// WHAT THE DRIVER DOES, read to the end of the per-tick step (ARAM `$1302..$133B`) and of the rate law it
// calls (`$133C..$1365`):
//
//     handler `$12E3`:  operand 2 -> the rate law's DIVISOR (`mov dp,a $98`)
//                       operand 3 -> `and a,#$3f`, the RATE (0..63)
//                       -> increment at `$F7C0+x` (low) / `$F7C1+x` (high)
//     step    `$1302`:  YA = increment; --YA; YA = phase + YA; phase = YA    (phase is `$F7C0+x`)
//                       ... then the depth law, then the output at `$F8C0+x`
//     rate law `$133C`: `and a,#$3f` / `inc a` / YA = a<<8 / YA /= depth / (YA>>2)<<2 / min 4
//
// so `increment = max(4, ((rate + 1) x 256 / max(depth,1)) & ~3)` -- the COUPLED LAW this project already
// implements, and it is CORRECT.
//
// WHAT WAS WRONG IS THE SCALE FACTOR. docs/50 §2.1 pins `f = increment x 36.8664 / 512` on ONE anchor: at
// `depth 255, rate 0` the increment is 256 and the doc says 0.144 Hz, and `256 x 36.8664 / 512 = 0.144`.
// That anchor is consistent with the simple form and does NOT generalise. MEASURED on the cartridge
// (`scratch/ff6/lfo_cells.py`, `$F8C0+x` sampled once per emulated frame for 40 s): **increment 512 gives
// 0.485 Hz**, half period 62 frames at 60.0988 fps. The `/512` form predicts **36.87 Hz for that voice --
// 76x the measurement.**
//
// The measured point fixes the scale instead:
//
//     f = increment x kFf6LfoStepHz / kFf6LfoPhaseWord
//
// THE SCALE WAS RESOLVED 2026-10-19, AND THE OLD MEASUREMENTS WERE SLOW BY 0.81x.
//
// The two historical points (`118 Gau` 4.94 Hz at increment 341, `111 Shadow` 7.51 Hz at 512) agreed on the
// law's SHAPE but not its scale, and the "3.366x timer conflict" was recorded as open. A direct cartridge
// measurement on the Mesen 2 MCP rig (F: drive, headless) with a purpose-built one-note .spc now fixes both:
//
//   `ff6_singlenote_r23_x18.spc`, `$C9` delay 0 / depth 18 / rate 23 -> increment 340:
//       the DSP PITCH register is a TRIANGLE, period 0.163 s = **6.14 Hz**;
//   the base song's own phrase (48 ticks, decoded by `tools/lfo_oracle/ff6_spc_dump`) repeats every
//       1.310 s in the same rig, against 48 / 36.8664 = 1.302 s predicted by the driver's timer -- 0.6%,
//       so the emulator runs at real time and the 6.14 Hz is cartridge truth, not a rig artefact.
//
// 6.14 Hz at increment 340 is **0.018 Hz per increment**. The old 4.94/7.51 are exactly 0.807/0.814 of the
// same law, i.e. ONE constant scale error in that rig (0.81x slow), not a different law -- which is why the
// increment ratios matched (1.52 vs 1.50).
//
//     f = increment * 0.018 Hz
//       = increment * (36.8664 * 64) / 131072      (what this file's two constants encode)
//
// The timer conflict is therefore resolved in magnitude: 2359.45 / 36.8664 = 64.0. Whether the driver
// advances the 131072 phase word 64 times per timer tick, or advances a 2048-entry phase word once per
// tick, is a decomposition the measurement does not separate -- the PRODUCT is measured. The documented
// single anchor (depth 255, rate 0 -> 0.144 Hz) is SUPERSEDED: it belongs to the 0.81x-slow scale.
//
// `kFf6LfoPhaseWord` stays `2 x 65536` because the phase word the driver accumulates is 16 bits and its
// triangle negates the output at each half period; the step rate then carries the measured product.
inline constexpr double kFf6LfoStepHz = 2359.45;       // measured 2026-10-19: increment 340 -> 6.14 Hz,
                                                       // with the rig's real-time proven by a 48-tick phrase
inline constexpr double kFf6LfoPhaseWord = 131072.0;   // 2 x 65536: one cycle is two half-period wraps

// The simple form's slope AT THE DEPTH docs/50's single anchor used. Kept ONLY so the historical derivation
// and `ff6ConvertLfoRate` (the depth-255 special case the tests pin) stay reproducible -- it is NOT the
// general law, and it is named so a reader cannot mistake it for one.
inline constexpr double kFf6LfoHzPerRateStep = 0.018;  // 2026-10-19: supersedes 0.144 (0.81x-slow scale)
inline constexpr double kFf6LfoDocumentedAnchorHz = 0.144;  // SUPERSEDED anchor, kept for history
inline constexpr double kFf6LfoIncrementPerRateStep = 256.0;

// FF6's TIMER, and its relation to the LFO. `8000/(256-$27)` = 36.8664 Hz is the SPC700 timer interrupt and
// the driver really does start it (`$0F8D`, above); the DELAY counters run on it. The LFO's phase advances
// 64x per timer tick at the 131072 phase word (2359.45 / 36.8664 = 64.0), which is the measured PRODUCT;
// see `kFf6LfoStepHz`. The old "3.366x conflict" was a 0.81x-slow measurement rig, now closed.
inline constexpr double kFf6LfoTickHz = kFf6Timer0Hz;

// FF7's side of the same contract, from the player's own law: `kAkaoVibratoRate1Hz / code`, so a LARGER
// FF7 code is a SLOWER LFO - the opposite direction from FF6's. Both directions are stated because a
// conversion that gets one of them backwards is a vibrato that sounds deliberate and is wrong.
inline constexpr double kFf7LfoHzAtRate1 = 6.25;

// FF7's rate codes are 8-bit and code 0 is not a usable divisor, so the grid is 1..255.
inline constexpr int kFf7LfoMinRate = 1;
inline constexpr int kFf7LfoMaxRate = 255;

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

// --- LFO conversion (Rules V-1, V-2, V-3) ----------------------------------------------------

// An LFO setting converted for the target, WITH ITS ERROR. The error is the whole point of Rule V-1:
// "report the nearest achievable and the error rather than silently clamping".
struct Ff6LfoConversion {
  bool valid = false;
  double sourceHz = 0.0;   // FF6's own rate law applied to the source rate
  int targetRate = 0;      // FF7's rate code, direction inverted
  double targetHz = 0.0;   // what that code actually gives
  double errorHz = 0.0;    // targetHz - sourceHz; reported, never hidden
  double errorCents = 0.0; // the error as a ratio in cents, which is how a listener hears it
  // TRUE WHEN THE SOURCE RATE IS OUTSIDE WHAT THE TARGET CAN EXPRESS. FF6 reaches down to 0.144 Hz and
  // FF7's slowest code (255) is 0.0245 Hz, so the slow end FIT here - the opposite of the FF6 -> FF4 case
  // docs/50 section 13 records, where most of FF6's grid was unreachable.
  bool clamped = false;
};

[[nodiscard]] Ff6LfoConversion ff6ConvertLfoRate(int rate) noexcept;

// THE SAME CONVERSION WITH THE COUPLED LAW, which is what the driver actually computes. `ff6ConvertLfoRate`
// above is the depth=255 special case kept for the tests that pin the historical derivation; this overload
// is what the emitter uses, because every real site has a depth.
[[nodiscard]] Ff6LfoConversion ff6ConvertLfoRateWithDepth(int rate, int depth) noexcept;

// Rule V-3: a delay in FF6 ticks becomes a delay in the target's ticks through SECONDS.
[[nodiscard]] int ff6ConvertLfoDelay(int delayTicks, double targetTickHz) noexcept;

// --- FF6's `$DB` tuning: an ABSOLUTE 16-BIT ADDEND ON THE PITCH REGISTER ----------------------
//
// Derived from the driver, not from a ladder: the handler (ARAM $174E) writes the one operand byte as the
// LOW byte of `$F760+x`, and the pitch routine (ARAM $0554) adds `$F760`/`$F761` into the pitch register
// with a carry-aware 16-bit `adc`. So `$DB n` adds `n/65536` OF THE REGISTER, and the interval depends on
// the note: `cents = 1200*log2(1 + n/(65536*k))` with `k` the note's pitch-table entry over 4096.
//
// `ff6TuningCentsAtUnity` is that law at the table's UNITY entry (4096, B at octave 4), which is what the
// converter uses: **0.293 cents per unit, 0.0029 semitones per unit.** Measured over the corpus, the four
// distinct operands in use are 1, 2, 4 and 254 -- +0.03, +0.05, +0.11 and +6.70 cents -- so FF6's tuning
// is a FINE tune and no song asks for as much as a seventh of a semitone.
//
// One FF6 `$DB` operand as cents at the unity pitch-register entry.
[[nodiscard]] inline double ff6TuningCentsAtUnity(int operand) noexcept {
  return 1200.0 * std::log2(1.0 + static_cast<double>(operand) / 65536.0);
}

// FF7's `0xD8 Tuning` resolution: `player.cpp` divides the operand by 16 to get semitones, so one unit is
// 1/16 semitone = 6.25 cents. A converter must quantise through this, and the corpus's operands are small
// enough that three of the four round to zero -- which is why the converter counts that as a loss.
inline constexpr double kFf7TuningCentsPerUnit = 6.25;

// --- the tempo law ---------------------------------------------------------------------------

[[nodiscard]] double ff6BpmForTempoOperand(int operand) noexcept;
[[nodiscard]] std::uint16_t ff6PeriodForTempoOperand(int operand) noexcept;

// --- options ---------------------------------------------------------------------------------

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
};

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
};

[[nodiscard]] Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song);
[[nodiscard]] Ff6ConvertCensus ff6CensusForConversion(const Ff6Song& song, const Ff6ConvertOptions& options);

// --- entry points ----------------------------------------------------------------------------

[[nodiscard]] base::Result<akseq::codec::akao::Sequence> convertFf6SongToFf7(
    const Ff6Song& song, const Ff6ConvertOptions& options = {});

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
