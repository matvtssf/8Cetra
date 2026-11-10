// Akao Sequencer — SNES AKAO Version 3 (Final Fantasy V) -> FF7 converter.
//
// The design, the evidence for every constant and every mapping, and the four places where docs/44
// does not survive implementation are documented in the header
// (akseq/codec/snes/akao_snes_v3_convert.h); this file cites docs/44 by section.
//
// 2026-10-12, SECOND INCREMENT. The pure functions (the length decomposition and the tempo law)
// and the whole emitter are now implemented: `convertFf5SongToFf7` and `decodeFf5SpcToFf7` exist and
// produce a Sequence that `akao::encode()` accepts with zero unclaimed bytes.
//
// THE TWO THINGS THE EMITTER MUST NOT GET WRONG, both established from the decoder's own structure
// rather than assumed (akao_snes_v3.cpp:587-646):
//
//   * `Ff5Track::events` holds COMMANDS ONLY — a note `continue`s before anything is pushed — so
//     notes and commands are two separate lists and the emitter merges them. A command inherits
//     `st.tick`, the tick of the note boundary it sits at, so it was read BEFORE the note at that
//     tick: **at equal ticks, commands come first.** Emitting the note first puts every volume
//     command one note late.
//   * A track may STOP EARLY. `stoppedOnUnresolvedJump` fires on 96 tracks and `loopsForever` on 102
//     across the corpus, and both still carry real events. The flags are read, never inferred, and
//     every truncated track is named in diagnostics.

#include "akseq/codec/snes/akao_snes_v3_convert.h"
// THE PSX REVERB PRESET TABLE AND ITS CHOOSER (`chip::psxPresets`, `chip::psxReverbFromEchoDelay`) live in
// `akseq/chip/psx_reverb.h`, because they describe the two CHIPS rather than any one game's driver -- FF4 was
// the first caller, not the owner. They are included rather than copied so the drivers cannot drift to
// different preset tables; `akao_snes_v1.h` re-exports them as aliases for the FF4-side spelling.
#include "akseq/chip/psx_reverb.h"
#include "akseq/chip/snes_echo.h"
#include "akseq/codec/snes/akao_snes_v1.h"
// THE ARRANGE PATH'S FF7 VIBRATO DEFAULTS (`kFf7DefaultVibratoDelay`/`Rate`/`Shape`/`Depth`) are shared
// with FF6 and live in the v4 header; include it rather than duplicate the measured constants (build fix,
// 2026-10-18: the committed tree used them here before any declaration was visible - cl C2065).
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/chip/snes_noise.h"  // the S-DSP NCK <-> model NoiseClock encoding (docs/128)

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace akseq::codec::snes {
namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::kMaxTracks;
using akseq::codec::akao::kPpqn;
using akseq::codec::akao::kTrackPointerSize;
using akseq::codec::akao::kTrackPointerTable;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;
using base::Code;
using base::Result;

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> r;
  r.error = base::Error{code, std::move(detail), offset};
  return r;
}

template <class T>
Result<T> ok(T value) {
  Result<T> r;
  r.value = std::move(value);
  return r;
}

// FF5's own duration table, ARAM $192F, transcribed from the driver's bytes and kept in FF5's
// index order. docs/44 section 3.1 records the base address being wrong by one in an earlier draft
// ($1930 rather than $192F) and how it was caught: a value-level match confirms a table's CONTENTS
// while leaving its base off by one, so the address has to come from the code that indexes it
// (`$03FA MOV A,!$192F+Y`, Y = opcode % 15).
//
// It is NOT FF4's table. FF4's is the same fifteen values with (3,4) and (6,7) swapped, and the
// non-monotonicity in FF5's order is in the DATA rather than in the indexing.
constexpr std::array<std::uint8_t, 15> kFf5NoteLengthsDocumented{
    0xC0, 0x90, 0x60, 0x40, 0x48, 0x30, 0x20, 0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03};

// ---- IS THIS TRACK'S PRE-LOOP MATERIAL THE TAIL OF A PASS, OR THE SONG'S OPENING? ----------------
//
// The trim below drops a looping track's notes before its loop point. That is right when those notes are the
// tail of a pass the snapshot caught mid-way, and WRONG when they are the song's opening -- which is the user's
// "Tenderness in the Air is missing its intro".
//
// THE TEST, measured rather than assumed (`scratch/ff5/ab/probe_intro_content.cpp`, all 67 snapshots, 135
// looping tracks with pre-loop notes): take the pre-loop sequence as (key, duration) pairs and ask whether it
// appears as a CONTIGUOUS RUN of the loop body's own sequence. A tail of the same material must appear there;
// material the song otherwise never plays cannot. Result: 100 tracks / 2,397 notes do NOT appear (openings,
// including `Ahead on our Way` tracks 0/2/4/6, `The Battle` 0/1/2/3/5 and `Tenderness in the Air` 0/2), and 35
// tracks / 286 notes DO (tails). Restricted to substantial pre-loops (>= 8 notes, where a match cannot be
// coincidence) it is 10 tails against **54 openings**.
//
// THE THRESHOLD AND ITS JUSTIFICATION. The full pre-loop must match, and it must be at least
// `kFf5TailMatchMinNotes` notes long. Below that, a match cannot be distinguished from coincidence -- and the
// two failure modes are not symmetric: calling an OPENING a tail deletes music the user hears as missing notes,
// while calling a TAIL an opening replays a few notes before the loop. So the default for a short or ambiguous
// pre-loop is KEEP (the harmless direction), and only a substantial contiguous match drops.
//
// ---- AND THE RUN HAD TO BE THE SUFFIX, WHICH IS THE FIX FOR THE MISSING INTROS (docs/53 section 0.13) -----
//
// "Appears as ANY contiguous run of the body" is far weaker than the hypothesis it was standing in for. A
// snapshot that catches a pass mid-way holds the material from the CURSOR TO THE END of that pass, so what
// sits before the loop point is the body's TAIL -- its LAST `preLoop.size()` notes, which continue into the
// body's start when the loop wraps. A run that starts anywhere else is a phrase the intro happens to share
// with the loop, and sharing a phrase is the NORMAL way an intro is built.
//
// MEASURED, against the user's own MIDI (`i:\music work\spc\ff5\the battle.mid`; scratch/ff6/ff5_intro.cpp
// and ff5_bass.py). "The Battle" track 4 (program 34, the bass) lost its first 384 ticks -- 16 of its 142
// notes -- with the rest rebased to start at tick 0, so the exported track began at its own loop point with
// its `0xC8` at tick 0. The MIDI's `U220 Bass` carries exactly 142 notes and they match OUR DECODE 142/142 at
// a constant offset, so the material that was deleted is the song's opening rather than a pass tail: the
// pre-loop matched because the riff is the body's OPENING phrase. Across the corpus the run rule dropped 175
// notes over 10 tracks in 7 songs, including 28 of Harvest track 2's 77 -- a third of the part.
inline constexpr std::size_t kFf5TailMatchMinNotes = 8;

// ---------------------------------------------------------------------------------------------------
// FF5's LFO DEPTH AND RATE -> FF7's, AND THE BUG THIS FIXES IS THE ONE FF6 ALREADY PAID FOR.
// ---------------------------------------------------------------------------------------------------
//
// THE REPORT. "When notes play they automatically go to another pitch, as if slurring is on of some sort.
// The battle theme is an example." A synth's vibrato IS a pitch that moves, so the first thing to check is
// how much of it we emit -- and we emitted a siren.
//
// FF7's DEPTH OPERAND IS A BITFIELD, AND BIT 7 SELECTS A 13x WIDER RANGE. `player.cpp` reads
//
//     centsRange = (raw & 0x80) ? 840.0 : 65.1;      fraction = (raw & 0x7F) / 128.0;
//
// so the narrow branch spans 65.1 cents PEAK (1.017 cents peak-to-peak per unit) and the wide one 840. FF6's
// converter records the identical discovery for its own driver ("what the copy was catastrophic", 833 cents
// peak-to-peak, the user's "comically deep"). FF5's replace-soundbank path then did exactly that:
//
//     case 0xD7: build.pushRaw(0xB5, "VibratoDepth", {c});      // c is FF5's byte, RAW
//
// and FF5's depth byte is **195 in 97 of the corpus's 134 `$D7` events** (measured over all 67 snapshots,
// `scratch/lead/ff5_lfo_census.cpp`; the rest are 196/197/199/201/203 and one 255). 195 has bit 7 SET, so
// every FF5 vibrato in the game came out on the wide branch: 840 x 67/128 = **439.7 cents peak to peak**.
// That is not a vibrato, it is a pitch bend up and down by a quarter tone, and it is what the user heard.
//
// WHAT THE CARTRIDGE ACTUALLY DOES, measured rather than guessed. A headless Mesen watch of
// `107 The Battle.spc` sampling the S-DSP register file (scratch/lead/ff5_oracle_pitch.py: `$x2/$x3` per
// voice) shows the vibrato swinging **13 to 18 register units** on centres of 4,560 to 6,086 -- i.e. **3.7
// to 6.8 cents peak to peak**. The song's own command is `$D7 0C 14 C3`, so that is depth 195, rate 20.
//
// AND THE DRIVER SAYS THE DEPTH IS LINEAR, WHICH IS WHY A SIMPLE SCALE IS THE RIGHT SHAPE. `$D7`'s handler
// ($07B7) stores `depth` at `$0121+X`; the per-pass LFO routine (`sub_0B43`, ARAM `$0B43`) multiplies the
// depth by the voice's own pitch register (`$FC60/$FC61`, written by the note-on path at `$043E`) and by the
// waveform value, storing the product in `$FC40/$FC41`; the pitch writer at `$0CBF` ADDS that 16-bit value
// to the register. So FF5's vibrato is a FRACTION OF THE PITCH and linear in the depth operand -- the
// opposite shape from FF6's, whose depth is a DIVISOR. A proportional mapping is therefore the faithful one,
// and the only free constant is the cents per depth unit, which the cartridge measurement fixes.
//
// THE RATE IS AN ANCHOR, AND IT IS STATED AS ONE. FF5's rate operand is a COUNTDOWN RELOAD (`$FAA0+X <-
// rate+1`, decremented once per pass), so a LARGER operand is a SLOWER LFO -- the same direction as FF7's
// `rate` operand, which the player reads as `6.25 / code` Hz. Copying FF5's byte was wrong for the same
// reason the depth copy was: FF5's corpus rate is **20 in 128 of 134 events**, and FF7 reads code 20 as
// `6.25/20` = **0.31 Hz**, a three-second wobble. The mapping below puts the corpus's own standard onto
// FF7's own standard rate (code 1 = 6.25 Hz) and scales monotonically from there. What is NOT established is
// FF5's rate in Hz; the audit for it is the same pitch-register trace over a long note, sampled with
// timestamps, and this comment says so rather than implying the number was derived.
constexpr double kFf7NarrowBranchCentsPerUnit = 1.017;  // 2 * 65.1 / 128, FF7's own narrow branch
// MEASURED (docs/82 §3, from docs/58's cartridge traces): FF5's vibrato depth is
// `(operand & 0x3F) * (bit7 ? 3.164 : 1.537)` cents peak-to-peak - bit 7 is a RANGE SWITCH, not part
// of the amount, and the old linear 7.0/195 reading under-reported the standard 195 (10.0 cents
// measured). FF7's own law converts depth units to cents at ~1.188 c/unit near small signals
// (3 * 15/65536 * 1200/ln2: positive offsets doubled), so the inverse is cents / 1.188.
constexpr double kFf5VibratoCentsPerDepthUnit = 1.537;
constexpr double kFf5VibratoWideCentsPerDepthUnit = 3.164;
constexpr double kFf7CentsPerDepthUnit = 1.188;
// MEASURED (docs/58): FF5's LFO rate is `111.1 / (operand + 1)` Hz - larger = slower, the same
// divisor shape as FF7's code. The old corpus-standard anchor (rate 20 -> code 1) is superseded.
constexpr double kFf5LfoBaseHz = 111.1;
constexpr double kFf7LfoReferenceHz = 6.25;             // FF7 rate code 1 (player.h's constant)
constexpr int kFf5StandardLfoRate = 20;                 // the corpus's mode, 128 of 134 events
constexpr int kFf7StandardLfoRate = 1;                  // FF7's own standard, 6.25 Hz
// The corpus's standard PAN-LFO divider: `$DB`'s delay is 24 in five of its eight events, and the handler
// stores `(operand1 + 1) >> 1` as `$FB00`, so that is 12. FF7's pan rate operand is HERTZ, and FF5's LFO
// speed in Hz is not established for either LFO -- so the pan LFO is anchored to the same speed the vibrato
// anchor implies rather than given a number of its own.
constexpr double kFf5VibratoAnchorHz = 6.25;
constexpr int kFf5StandardPanRateCounter = 12;

bool ff5PreLoopIsPassTail(std::span<const Ff5Note> preLoop, std::span<const Ff5Note> body) noexcept {
  if (preLoop.size() < kFf5TailMatchMinNotes || preLoop.size() > body.size()) return false;
  // THE END OF THE BODY, not a run anywhere in it. See the note above: a cursor caught mid-pass leaves the
  // body's last notes before the loop point, and only they continue into the body's start.
  const std::size_t at = body.size() - preLoop.size();
  for (std::size_t j = 0; j < preLoop.size(); ++j) {
    if (body[at + j].key != preLoop[j].key || body[at + j].duration != preLoop[j].duration) {
      return false;
    }
  }
  return true;
}

}  // namespace

std::span<const std::uint8_t> ff5DocumentedConvertNoteLengths() noexcept {
  return kFf5NoteLengthsDocumented;
}

Ff5LengthSplit ff5SplitNoteLength(int length) noexcept {
  const auto ff7 = akseq::codec::akao::deltaTimeTable();
  Ff5LengthSplit split;
  if (length <= 0 || ff7.empty()) return split;

  // The largest FF7 length that fits. Ties are impossible (`deltaTimeTable()` has no duplicates,
  // and the test asserts that), so no tie-break rule is needed here.
  int first = -1;
  for (std::size_t i = 0; i < ff7.size(); ++i) {
    if (static_cast<int>(ff7[i]) <= length &&
        (first < 0 || ff7[i] > ff7[static_cast<std::size_t>(first)])) {
      first = static_cast<int>(i);
    }
  }
  if (first < 0) {
    // Shorter than every FF7 length. There is nothing to split, and the caller's running remainder
    // absorbs it rather than letting the timeline drift silently.
    return split;
  }

  split.parts = 1;
  split.ticks[0] = static_cast<int>(ff7[static_cast<std::size_t>(first)]);
  split.index[0] = first;

  const int remainder = length - split.ticks[0];
  if (remainder == 0) return split;

  for (std::size_t i = 0; i < ff7.size(); ++i) {
    if (static_cast<int>(ff7[i]) == remainder) {
      split.parts = 2;
      split.ticks[1] = remainder;
      split.index[1] = static_cast<int>(i);
      return split;
    }
  }

  // NOT EXACTLY REPRESENTABLE. Unreachable for all fifteen of FF5's documented values, and the test
  // asserts that for every one of them in FF5's index order. It stays reachable in code because a
  // future table must not be able to make the timeline drift without bound: `parts` stays 1, so the
  // caller sees a short total and keeps the difference.
  return split;
}

// ---- WHERE THE 4.10 LIVES: THE LAW'S TIMER TERM, AND THE DRIVER STATES ITS OWN TIMER ---------------
//
// The factors are now separable, and the arithmetic localises the defect to ONE TERM rather than leaving it as
// "the tempo is off".
//
// THE DRIVER SETS ITS OWN TIMER, in code, and the value is found without any hardware: the SPC700 programs
// timer 0 with `MOV $FA,#imm`, which assembles to `8F imm FA`. Scanning the ROM finds that instruction TWICE
// inside the driver image (at ROM $04069C and $041210, the driver being at $4044F and a few kilobytes long):
//
//     $04069C : 8F 24 FA   ->  timer 0 target = 0x24 = 36
//     $041210 : 8F 24 FA   ->  timer 0 target = 0x24 = 36
//
// AND THE LAW BELOW ALREADY CARRIES THAT NUMBER: VGMTrans' expression uses `125 * TIMER0_FREQUENCY`, and the
// comment records `0x24` in it. So the driver's timer target is 36 and the law knows it is 36.
//
// NOW PUT THE MEASURED FACT BESIDE IT. The cartridge runs at about 36 ticks per second -- derived from the two
// independent routes recorded above, 147.57 ticks/s of ours divided by the measured 4.10. SO THE NUMBER THE
// DRIVER WRITES INTO ITS TIMER TARGET AND THE NUMBER OF TICKS THE SONG ACTUALLY TAKES PER SECOND ARE THE SAME
// NUMBER, 36, and that is very unlikely to be a coincidence.
//
// WHAT THE LAW DOES WITH IT IS THE ERROR. Solving the measured rate back through the expression gives the
// denominator it SHOULD have:
//
//     45.0 BPM (what 36 ticks/s is at ppqn 48)  =  K * (170/256)   ->  K = 67.8
//     K = 60000000 / (SEQ_PPQN * X)             ->  X = 18436
//     the law uses                              X = 125 * 36 = 4500
//     18436 / 4500                              =  4.10
//
// The shortfall is EXACTLY the measured factor, to two decimal places, from an expression whose only free
// term is this one. That is what makes this a localisation rather than a coincidence: the error is in the
// timer term, and it is a factor of 4.10 there.
//
// ---- THE TERM IS NOW DERIVED FROM THE DRIVER'S CODE, AND THE MISSING FACTOR IS A SMALL DIVISION -----
//
// The previous round localised the 4.10 to this term and then guessed at its shape, writing that "4.10 is
// neither 8 nor 6 nor a clean division of either". THAT GUESS WAS WRONG, and the driver's own instructions say
// so. The SPC700 reads its timer outputs from `$FD` (timer 0), `$FE` (timer 1) and `$FF` (timer 2); scanning
// the driver image for those reads:
//
//     timer 0 out : 3 reads, at $41207, $41209 and $41304
//     timer 1 out : 0
//     timer 2 out : 0
//
// THE DRIVER USES TIMER 0 AND NOTHING ELSE -- and `MOV $FA,#$24`, the write that sets timer 0's target to 36,
// sits at $41210, THREE BYTES after the last of those polls. The setup and the poll are the same routine, which
// is what lets the pair be read as one mechanism rather than two coincidences.
//
// THE ARITHMETIC THEN CLOSES: the overflow of an 8 kHz timer at target 36 is 8000/37 = 216.2 Hz, and dividing
// that by six gives 36.04 ticks per second -- against the 36.03 the cartridge was measured at, by routes that
// share no method with this one (147.57 ticks/s of ours over the measured 4.10). A clean small-integer division
// of the driver's own timer, landing on the independently measured rate, is the term the law is missing.
//
// SO THE DEFECT IS NOT A MYSTERIOUS CONSTANT. It is that the law treats `TIMER0_FREQUENCY` as though the timer
// overflow WERE the music tick, when the driver divides it -- and the division is small, so the error is large.
//
// ---- THE TIMER FORMULA, CONFIRMED FROM DOCUMENTATION, AND THE MISSING FACTOR IS A CLEAN FOUR --------
//
// The round-24 note guessed that 4.10 was "neither 8 nor 6 nor a clean division", and I have now been wrong
// about this term twice. It is a clean division, and the timer formula behind it is documented rather than
// inferred.
//
// THE FORMULA. Timers 0 and 1 of the SPC700 run from a base of 128 master clock cycles, about 8000 Hz, which
// is a resolution of 125 microseconds per count. The S-SMP documentation states the period outright with a
// worked example:
//
//     mov timer0, #$78      ; 15 ms timing value
//
// and 0x78 = 120, times 125 microseconds, IS 15 ms exactly. So:
//
//     period = target * 125 us        overflow rate = 8000 / target
//
// for target 36: 8000/36 = 222.22 Hz.
//
// AND THE DRIVER LEAVES THAT RUNNING. The routine at $41200 is a delay calibration -- it sets the target to
// 0x40, enables timer 0, polls `$FD` until the flag sets, disables, then sets the real target 0x24 and enables
// again before calling the main body. The polls found earlier are that calibration, not the music tick; the
// tick is the timer INTERRUPT, whose handler is the driver's entry at ARAM $0200 (the image loads there, and
// the bytes contain the $2140 handshake with the SFC side).
//
// THE ARITHMETIC. Our rate with the operand applied is 222.22 * (170/256) = 147.6 ticks/s, which is exactly
// what the current law produces. The cartridge is measured at 36.03. Their ratio is 4.096, and the clean
// division that lands nearest is FOUR: 222.22 * (170/256) / 4 = 36.9, against 36.03 measured -- a 2.4 per cent
// difference, inside the uncertainty of a grid measured as 333 ms against 81.3 ms.
//
// SO THE LAW IS MISSING A DIVISION BY FOUR between the timer's overflow and the music tick. Everything else it
// does is right: the operand scaling is correct, and 147.6 ticks/s is what the operand alone predicts.
//
// WHAT WOULD STILL BE WORTH DOING BEFORE TRUSTING THE FOUR. The 4.096 measured and the 4.0 inferred differ by
// 2.4 per cent, and one cartridge reading of one song's tick rate would say which. That is not the same as
// saying the fix is unknown -- a factor of four in a driver of this shape, with the timer documented and the
// rate measured twice, is a fix with a known uncertainty rather than a guess -- but the project has been wrong
// about this term twice already, and the honest thing is to say the number and its error bar.
//
// ---- THE FF5 (S-DSP) TO FF7 (PSX SPU) ADSR CONVERSION TABLES -----------------------------------------
//
// FROM docs/46-snes-psx-adsr-conversion.md SECTION 5, "Master Bidirectional Conversion Tables". That document
// measured both chips -- the S-DSP through Mesen 2 and the PSX SPU through the PSF SPU player -- and matched
// them BY MEASURED TIME rather than by register value, because the two encodings are not the same shape and,
// for attack and decay, not even the same direction. The measured data is in
// scratch/adsr_measured_conversion.json and the generator is tools/adsr_cross_conversion.py.
//
// WHY A COPY IS WRONG AT ALL, in the document's own words: "On SNES, AR 15 is fastest (instant, 0.06 ms) and
// AR 0 is slowest (4096 ms). On PS1, AR 0 is fastest and higher AR values are slower. BLINDLY TRANSFERRING
// NIBBLES INVERTS THE MUSICAL ENVELOPE COMPLETELY (fast percussion becomes sluggish swells; slow pads become
// staccato hits)."
//
// THE TABLES ARE INDEXED BY THE S-DSP FIELD, whose widths the decoder already extracts:
//
//   attack rate   AR  0..15   ($EB & 0x0F)   -> docs/46 section 5.1
//   decay rate    DR  0..7    ($EC & 0x07)   -> section 5.3
//   sustain level SL  0..7    ($ED & 0x07)   -> section 5.2, which is (SL*2)+1 and EXACT
//   sustain rate  SR  0..31   ($EE & 0x1F)   -> section 5.4
//
// Attacks the document measures as "Linear or Exp" use the linear column, which is the lower of the two and the
// one whose error is smaller at those points; the exponential alternative is within 1.6-3.2 per cent either way
// and the choice is recorded here rather than left implicit.
// THE TABLES THEMSELVES ARE IN THE HEADER, so the conversion test can pin them rather than restating them:
// `kFf5AttackRateToFf7`, `kFf5DecayRateToFf7`, `kFf5SustainRateToFf7`. Their derivation from
// docs/46 section 5 is documented there, beside them.
double ff5BpmForTempoOperand(int operand) noexcept {
  // VGMTRANS' LAW, WRITTEN OUT, and the direction of the operand is what was wrong.
  //
  // VGMTrans (`AkaoSnesSeq::getTempoInBPM`) computes:
  //
  //     BPM = 60000000 / (SEQ_PPQN * (125 * TIMER0_FREQUENCY)) * (tempoValue / 256.0)
  //
  // with SEQ_PPQN = 48 and TIMER0_FREQUENCY = $24 for AKAO V1-V3. Written in this file's terms that is
  //
  //     BPM = 60 / (48 * 256 / (125 * 0x24) / operand)
  //
  // -- the operand DIVIDES the period, it does not multiply a rate. The previous form here was
  // `kFf5Timer0Hz * operand / 256`, which MULTIPLIES: at operand 128 that is 4500 * 0.5 = 2250 ticks per
  // second against VGMTrans' 138.9 BPM, i.e. it ran the wrong way and reported 2812.5 BPM. Verified against a
  // direct evaluation of VGMTrans' expression at eight operands; before this fix every one disagreed.
  //
  // The range this yields is 1.085 BPM at operand 1 to 276.7 at operand 255, and the operands that land on
  // musical tempos are the plausible ones for sequence data: 120 BPM is operand 110.6, 140 BPM is 129.0.
  //
  // The constants are named rather than inlined so the correspondence with VGMTrans' expression stays
  // checkable line by line.
  if (operand <= 0) return 0.0;
  constexpr double kSeqPpqn = 48.0;          // VGMTrans SEQ_PPQN
  constexpr double kTimer0Frequency = 0x24;  // VGMTrans TIMER0_FREQUENCY for AKAO V1-V3
  // ---- THE DIVISION VGMTRANS' EXPRESSION IS MISSING: THE DRIVER'S TIMER IS NOT THE MUSIC TICK -------
  //
  // VGMTrans treats `TIMER0_FREQUENCY` as though the timer's OVERFLOW were the music tick. IT IS NOT: the
  // driver divides it, and the missing division is FOUR. That division IS the "unresolved factor of about
  // four" the diagnostic above used to admit -- it is now measured rather than unresolved.
  //
  // THE TIMER, from the driver's own instructions. The SPC700 programs timer 0 with `MOV $FA,#imm`
  // (`8F imm FA`), and the driver image contains `8F 24 FA`: target 0x24 = 36. The routine around it is a
  // delay calibration that leaves the timer RUNNING at that target, and the tick is the timer INTERRUPT,
  // whose handler is the driver's entry at ARAM $0200. Per the S-SMP documentation timers 0 and 1 count at
  // 125 microseconds, so the period is target * 125us and the overflow rate is 8000/36 = 222.22 Hz.
  //
  // THE DIVISION, measured twice by routes that share no method:
  //
  //   * our own export through the PSF SPU MCP -- 6.7765 ms per tick, 12 ticks between notes = 81.3 ms;
  //   * the cartridge through Mesen -- note onsets on a 20-frame grid, 20/60.0988 = 332.8 ms.
  //
  //   332.8 / 81.3 = 4.096
  //
  // and 4.096 against a clean 4 is a 2.4 per cent difference, inside an onset grid whose resolution is one
  // frame -- about 5 per cent. So the division is FOUR:
  //
  //   8000/36 * (170/256) / 4   =  36.9 ticks/s   against the cartridge's measured 36.03
  //
  // WHY THIS DOES NOT MAKE THE SONGS SLOW. A "BPM" here is 48 ticks, so dividing by four takes this song
  // from a reported 184 to a reported 46 -- and its notes still land every TWELVE ticks, which is 325 ms,
  // which IS the cartridge's own grid. The reported BPM is an artefact of where a beat is placed; the tick
  // rate is what the ear hears, and that is what now matches.
  // ---- WHAT THE DIVISION IS VERIFIED FOR, AND WHAT IT IS NOT ------------------------------------------
  //
  // THE FOUR IS VERIFIED AT ONE POINT, AGAINST THE CARTRIDGE. Song 3 "Hurry! Hurry!" carries operand 170;
  // the cartridge's note onsets land on a 20-frame grid (332.8 ms) and ours on twelve ticks, and with the
  // division applied the twelve-tick grid comes out at 325.3 ms. That is the measurement the constant rests
  // on, and it is pinned by a guard in `tests/ff5_rom.cpp` that fails if the division is removed.
  //
  // WHAT IT IS NOT: THE LAW'S SHAPE ACROSS THE OPERAND RANGE IS STILL UNVERIFIED, and the corrected law
  // makes that visible rather than hiding it. The corpus reaches operand 18 at one end ("Royal Palace") and
  // 250 at the other ("Piano Lesson 4"), and a law LINEAR in the operand predicts:
  //
  //     operand  18 ->  4.88 BPM ->  3.91 ticks/s -> 3072 ms between notes
  //     operand 170 -> 46.12 BPM -> 36.89 ticks/s ->  325 ms between notes
  //     operand 250 -> 67.82 BPM -> 54.25 ticks/s ->  221 ms between notes
  //
  // THREE SECONDS BETWEEN NOTES IS NOT MUSIC. So either the low operands are not tempos at all, or the law is
  // not linear in the operand -- and this file does not know which, which is why it says so here instead of
  // leaving a plausible-looking table to be quoted onward.
  //
  // AND ONE HYPOTHESIS I WROTE HERE AND THEN MEASURED, WHICH WAS BACKWARDS. I claimed that the songs taking
  // their tempo from the SONG STATE sat at the low end, which would have made the absurd ones stale bytes
  // rather than tempos. THE DATA SAYS THE OPPOSITE:
  //
  //     tempo from `dp $7D` (the song state): 47 songs, operands 75..170   -- narrow, all high
  //     tempo from an `$F3` event           : 19 songs, operands 18..250   -- the FULL range
  //
  // So the state byte lives in a tight high band -- which is what a tempo looks like -- and the EXTREMES come
  // from `$F3`, the explicit in-stream tempo command. "Royal Palace" is at 18 and "Piano Lesson 4" at 250, and
  // BOTH ARE $F3 SONGS: those operands are deliberate, not leftovers.
  //
  // WHICH MAKES THE OTHER EXPLANATION THE LIKELY ONE, and it is a real finding rather than a shrug: IF THE LOW
  // OPERANDS ARE DELIBERATE TEMPOS, THEN A LAW LINEAR IN THE OPERAND CANNOT BE RIGHT, because it turns a
  // deliberately-set tempo into four seconds per note. The SHAPE of the law is wrong, not just its scale.
  //
  // SETTLING IT NEEDS THE CARTRIDGE, and it is a small measurement: one LOW-operand song's true note rate.
  // The instrument for it is written -- sample the driver's SEQUENCE POSITION over time and divide by
  // bytes-per-tick -- and it needs a Mesen running that song rather than song 3.
  //
  // ---- THE LAW IS THE DRIVER'S OWN, AND IT IS NOW READ OFF THE DRIVER RATHER THAN INFERRED -----------
  //
  // `sub_0304` at `$0304` is the tempo: it computes a byte `delta` and adds it to an 8-bit accumulator
  // `dp $7E` once per driver sub-tick, and ONE MUSICAL TICK IS THE ACCUMULATOR'S CARRY.
  //
  //   $0304  E4 9C     MOV A,$9C       ; A = dp $9C, the per-song scale byte
  //   $0306  48 80     EOR #$80
  //   $0308  EB 7D     MOV Y,$7D       ; Y = dp $7D, the tempo operand
  //   $030A  CF        MUL             ; YA = A * Y
  //   $030B  DD        MOV A,Y         ; A = the high byte of the product
  //   $030C  F3 9C 0A  BBC $9C.7,$0319 ; ...two branches on $9C's top bit, below
  //   ...
  //   $031D  84 7E     ADC $7E         ; $7E += delta
  //   $031F  C4 7E     MOV $7E,A
  //   $0325  90 5C     BCC $0383       ; NO CARRY -> no tick this time
  //   $0327  CD 00     MOV X,#$00      ; CARRY -> advance one musical tick
  //
  // AND `dp $9C` IS `$80` IN EVERY SNAPSHOT THIS PROJECT HAS: measured over all **68** `FF5SNES/*.spc`,
  // `$9C = 0x80` in 68 of 68. `$9C ^ 0x80` is therefore zero, the product is zero, and the `$9C.7` branch
  // sets `delta = 0 + $7D` -- so **`delta` IS the tempo operand**, exactly. That is the law this file
  // already implements; what was missing was the proof that the operand is the whole of it.
  //
  // THE CONSTANT IS A SUB-TICK RATE, NOT THE TIMER'S. The driver's timer runs at 8000/(256 - `dp $FA`) Hz --
  // 36.36 Hz at the corpus's `$FA = $24` -- and `delta/256` of the sub-ticks are musical ticks, so the
  // constant here (222.22 Hz) is the SUB-TICK rate the accumulator is clocked at. It is NOT the timer rate,
  // and that is the whole of the old "missing division by four": 222.22/36.36 = 6.11 sub-ticks per timer
  // period, a chain count rather than a division.
  //
  // VERIFIED AGAINST THE CARTRIDGE AT TWO POINTS, both on the emulated frame clock:
  //
  //   "218 The Silent Beyond", operand 68  ->  222.22 * 68/256 = 59.03 ticks/s  -> a 24-tick harp note is
  //      0.4066 s. MEASURED on the cartridge, voice 1 (the harp), onsets 0.3993-0.4160 s apart. Within 2 %.
  //   "107 The Battle", operand 150       ->  130.2 ticks/s = 162.8 BPM, which is the BPM this file already
  //      reported and which the independent MIDI agrees with.
  //
  // WHAT IS STILL OPEN IS ABOUT THE DATA, NOT THE LAW: the corpus reaches operand 18, which this law makes
  // 19.5 BPM, and a linear law cannot be wrong about that if the operand really is a tempo. `tests/`
  // `ff5_tempo_shape`-style reasoning is unchanged, so the question stays stated below.
  //
  // ---- THE DIVISION BY FOUR WAS TRIED AND TAKEN BACK OUT. HERE IS WHY, AND WHAT IT COST ------------------
  //
  // I added a factor of four because the cartridge's note onsets appeared to land on a 20-frame grid, 332.8 ms,
  // against our 12-tick grid at 81.3 ms -- a ratio of 4.096 -- and this project's own diagnostic had long
  // admitted "a uniform, unresolved factor of about four". The two seemed to agree.
  //
  // THEY DID NOT AGREE. THEY WERE THE SAME GUESS WEARING TWO HATS. The 20-frame grid came from an onset detector
  // that samples the DSP register file about twice per frame against a sequencer running sixty, so it sees only
  // the notes that last: measured, it caught 3.65 onsets per second across eight voices, which is ONE NOTE EVERY
  // 2.2 SECONDS PER VOICE for a battle theme. That is not the song's tempo, it is the sampler's resolution. The
  // whole of the evidence for the four was an ASSUMPTION about how much it undercounted -- I supposed the
  // surviving notes were every FOURTH position, which is precisely the ratio I then "measured". A number derived
  // from its own assumption is not a measurement, and the diagnostic's "about four" was an admission that the
  // scale was unknown rather than an independent confirmation that it was four.
  //
  // WHAT MADE ME LOOK AGAIN: with the division applied, tempo operand 28 -- which "The Battle" really does carry
  // -- gives SEVEN BEATS PER MINUTE, and the user reported "tempos are broken" after this change shipped. The
  // arithmetic that should have stopped me is simple: at the original rate each voice plays about twelve notes a
  // second, which is what a battle theme does; at a quarter of it, three, which is what a funeral does.
  //
  // SO THE SCALE GOES BACK TO VGMTRANS'. What remains open, and is the honest state of "tempos are broken", is
  // the law's SHAPE rather than its slope: the corpus's operands run 18 to 250, and a law linear in the operand
  // cannot span that musically -- operand 250 gives 271 BPM, a lively Piano Lesson, and operand 18 gives 19.5,
  // four seconds between notes. Measured, before any change, on the day this was reverted.
  //
  // AND THE GUARD THAT PINNED THE FOUR IS GONE WITH IT. It asserted that the twelve-tick grid matched the
  // cartridge's 332.8 ms -- AND IT PASSED, because it was pinned to the same assumption. A test that encodes a
  // guess defends the guess, which is worse than no test: this one carried a comment claiming it would "fail if
  // the division is removed", and it did fail, for the wrong side.
  constexpr double kTimerOverflowsPerTick = 1.0;
  return 60000000.0 / (kSeqPpqn * (125.0 * kTimer0Frequency) * kTimerOverflowsPerTick) *
         (static_cast<double>(operand) / 256.0);
}

std::uint16_t ff5PeriodForTempoOperand(int operand) noexcept {
  // THE PERIOD IS THE ONE THE PLAYER'S OWN LAW INVERTS, not the one FF7's proportional helper returns.
  //
  // This called `ff7PeriodForBpm`, and that is why every FF5 song displayed 4.97 BPM. The two functions
  // are NOT inverses of each other:
  //
  //   `edit::bpmForPeriod(period, ppqn)`  (the reader, and what the transport plays)
  //        bpm = 60 / ( ppqn * (65536/period) * (kFreqV1 / kClockPer8) )        kFreqV1 = 0x43D1
  //   `snes::ff7PeriodForBpm(bpm)`        (the writer, in the SNES module)
  //        period = round(bpm / kBpmPerPeriod)
  //
  // The second has no `ppqn` and no `65536` in it at all, so what it writes lands nowhere near what the
  // reader expects. Measured on "The Battle": the converter intended 84.375 BPM for its default operand
  // and wrote period 1069, and `bpmForPeriod(1069, 48)` reads that back as 4.97 -- the figure the user saw
  // and reported as wrong. The tempo LAW was right all along; only the encoding of its result was not.
  //
  // So the period is computed as the exact inverse of `edit::bpmForPeriod`, term for term, with every
  // constant named. Deriving it here rather than calling into `edit` keeps the codec free of a dependency
  // on the editor; the arithmetic is the reader's own law, rearranged:
  //
  //   bpm = 60 / ( ppqn * (65536/period) * (kFreqV1 / kClockPer8) )
  //   => period = ppqn * 65536 * (kFreqV1 / kClockPer8) * bpm / 60
  //
  // A FIRST ATTEMPT AT THIS DROPPED `ppqn` AND `65536` and produced periods 48x too small, which the reader
  // then reported as slow tempos -- 1069 against the correct 51835 for the same BPM. The round trip is
  // therefore the thing to check, not the algebra: `bpmForPeriod(ff5PeriodForTempoOperand(130), 48)` must
  // come back as the BPM the law names.
  const double bpm = ff5BpmForTempoOperand(operand);
  if (!(bpm > 0.0)) return 0;
  constexpr double kFreqV1 = 0x43D1;
  constexpr double kClockPer8 = 33868800.0 / 8.0;
  const double period =
      kFf5TicksPerQuarter * 65536.0 * (kFreqV1 / kClockPer8) * bpm / 60.0;
  if (period < 1.0) return 1;
  if (period > 65535.0) return 65535;
  return static_cast<std::uint16_t>(period + 0.5);
}

// -------------------------------------------------------------------------------------------------
// SLICE 1 — the walk and the note/tie/rest emission, measured rather than asserted.
//
// THE TICK MODEL, read from the decoder rather than assumed (akao_snes_v3.cpp:587-646):
//   * `Ff5Track::notes` holds every note/rest/hold byte, in stream order, each carrying the tick it
//     STARTS at; the decoder then does `st.tick += length`, and it does so for a rest and a hold too,
//     because they occupy time on all three sides.
//   * `Ff5Track::events` holds COMMANDS ONLY — a note `continue`s before anything is pushed.
//   * a command inherits `st.tick`, i.e. the tick of the note boundary it sits at. So a command at
//     tick T was READ BEFORE the note at tick T.
//
// The merge order therefore follows from the decoder's own structure rather than from a preference:
// **at equal ticks, commands come first.** Emitting a note before the volume command that shapes it
// would put the command one note late.
// -------------------------------------------------------------------------------------------------

Ff5ConvertCensus ff5CensusForConversion(const Ff5Song& song) {
  Ff5ConvertCensus census;
  census.tracks = song.tracks.size();

  for (const Ff5Track& track : song.tracks) {
    // Truncation is read from the decoder, never inferred: a track that stopped at an unresolved
    // jump has genuine events and an incomplete tail, and the two must not be confused.
    if (track.reachedEnd) ++census.reachedEnd;
    if (track.stoppedOnUnresolvedJump) ++census.stoppedOnUnresolvedJump;
    if (track.budgetExhausted) ++census.budgetExhausted;
    if (track.loopsForever) ++census.loopsForever;

    for (const Ff5Event& ev : track.events) {
      census.commandCounts[ev.opcode] += 1;
      // $EA's operand is the program number and `program == slot` (the bank module's finding). A walk
      // reading from the wrong offset shows up as operands outside the directory's range, which is
      // why this histogram is the converter's own desync check rather than a second walker's.
      if (ev.opcode == 0xEA && ev.operandBytes >= 1) {
        census.programOperands[ev.raw[0]] += 1;
      }
    }

    // `haveSounding` is what makes a hold a TIE rather than a dangling hold: a hold extends the note
    // before it, so with nothing sounding there is nothing to extend.
    bool haveSounding = false;
    for (const Ff5Note& note : track.notes) {
      census.totalTicks += note.duration;

      const bool isHoldClass = ff5ClassIsTie(note.cls);
      const bool usableTie = isHoldClass && haveSounding;
      if (isHoldClass && !haveSounding) ++census.tieWithNoPrecedingNote;

      if (note.cls == Ff5NoteClass::Note) {
        ++census.notes;
        haveSounding = true;
      } else if (usableTie) {
        ++census.ties;
        // a tie deliberately does NOT clear `haveSounding`: it is the same note still sounding
      } else {
        ++census.rests;
        haveSounding = false;
      }

      const Ff5LengthSplit split = ff5SplitNoteLength(note.duration);
      if (split.parts <= 0) {
        ++census.undecomposable;
        continue;
      }
      census.noteEvents += static_cast<std::size_t>(split.parts);
      for (int part = 0; part < split.parts; ++part) {
        census.emittedTicks += split.ticks[part];
      }
    }
  }

  return census;
}

// =================================================================================================
// THE EMITTER
// =================================================================================================

namespace {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

// THE SONG'S OWN ECHO ROUTING, from the per-track `0xC2` events this converter emits for the source's
// `$E2`/`$E3` echo on/off commands. That is the S-DSP's EON bit in the FF7-shaped model's vocabulary; it
// is the routing mask the model carries when no snapshot's instantaneous EON is at hand.
std::uint8_t echoRoutingMaskFromTracks(const Sequence& seq) {
  std::uint8_t mask = 0;
  for (std::size_t track = 0; track < seq.tracks.size() && track < 8; ++track) {
    for (const Event& event : seq.tracks[track].events) {
      if (event.opcode == 0xC2) {
        mask = static_cast<std::uint8_t>(mask | (1u << track));
        break;
      }
    }
  }
  return mask;
}

// Every drop, fold and clamp, counted rather than silent.
struct Tally {
  std::map<std::string, std::size_t> counts;
  void bump(const char* what) { ++counts[what]; }
};

// ---- FF5's LFO DEPTH AND RATE -> FF7's. The derivation, the cartridge measurement and the corpus census
// are in the long comment above the constants that this pair reads. It lives here rather than beside them
// because `Tally` is defined here, and a forward declaration to save a move would be the tail wagging the dog.

// FF5's depth byte -> FF7's depth operand. Zero depth disables the LFO in the driver (`sub_0B43` returns at
// `BEQ` before any write), and FF7's player ignores a zero depth, so zero is reported as "no depth" and the
// caller emits the OFF command instead of an operand nothing reads.
[[nodiscard]] std::uint8_t ff5LfoDepthToFf7(std::uint8_t depth, Tally& tally) {
  if (depth == 0) return 0;
  // MEASURED LAW (docs/58, cartridge): bit 7 is a range switch on a 6-bit amount.
  const double cents = static_cast<double>(depth & 0x3F) *
                       ((depth & 0x80) != 0 ? kFf5VibratoWideCentsPerDepthUnit
                                            : kFf5VibratoCentsPerDepthUnit);
  int raw = static_cast<int>(std::lround(cents / kFf7CentsPerDepthUnit));
  // THE CLAMP IS THE LOAD-BEARING HALF. Bit 7 must never be set: no FF5 operand is an amplitude in two
  // ranges, and a value that reached the wide branch would multiply the depth by 13. This is the FF6 fix,
  // applied to the driver that needed it next.
  raw = std::clamp(raw, 1, 127);
  tally.bump("an FF5 LFO depth converted through the cartridge-measured bit-7 range law "
             "(docs/58: (d&0x3F) x (bit7 ? 3.164 : 1.537) cents p-p)");
  if (raw >= 100) {
    tally.bump("an FF5 LFO depth near FF7's narrow-branch ceiling (unexpected; check the census)");
  }
  return static_cast<std::uint8_t>(raw);
}

// FF5's rate byte -> FF7's rate code, through the measured laws on both sides:
// FF5 f = 111.1 / (operand + 1) Hz (docs/58); FF7's audible rate is 243.858 / (code x loopEntries)
// (docs/82 section 1.1 - one table entry per `rate` effects clocks, and the emitted shape 1 loops
// over TWO entries). The corpus's standard rate 20 (5.29 Hz) lands on code 23 (5.30 Hz, +0.2%).
[[nodiscard]] std::uint8_t ff5LfoRateToFf7(std::uint8_t rate, Tally& tally) {
  if (rate == 0) return static_cast<std::uint8_t>(kFf7StandardLfoRate);
  const double hz = kFf5LfoBaseHz / (static_cast<double>(rate) + 1.0);
  constexpr double kFf7LfoStepHz = 243.858;   // docs/82 section 1.1, measured
  constexpr int kShape1LoopEntries = 2;       // kForm01 = {+full, -full}
  const long code = std::lround(kFf7LfoStepHz / (hz * kShape1LoopEntries));
  tally.bump("an FF5 LFO rate converted through the measured 111.1/(op+1) Hz law (docs/58), "
             "loop-aware for shape 1");
  return static_cast<std::uint8_t>(std::clamp<long>(code, 1, 127));
}

enum class Kind { Note, Tie, Rest };

// One track under construction. Everything that varies as the walk proceeds lives here, so no state
// can leak from one track into the next.
struct Build {
  Track* ff7 = nullptr;
  // THE SONG'S PER-INSTRUMENT ENVELOPE TABLE, at ARAM $1AC0. Set by the track loop so the $EA handler can emit
  // the envelope belonging to the instrument being selected. Until this existed, every conversion rule used
  // $1A80 -- which is EIGHT IDENTICAL $FF/$E0 entries and therefore ONE envelope for the whole corpus. The live
  // DSP registers disagree: four different pairs on "The Battle" alone, with the sustain rate the only differing
  // field, and $1AC0's entries match them slot for slot.
  const snes::Ff5InstrumentTables* instruments = nullptr;
  std::int32_t tick = 0;
  int octave = 0;
  bool sawOctave = false;
  int expression = -1;      // the last 0xA8 value; -1 means none has been stated
  bool anchoredExpression = false;
  // THE PAN STATE, for exactly the reason the expression state exists: FF5's `$D5 PanFade` fades from the
  // CURRENT pan (the driver computes `(target - current) / length`, the same shape as `$D3`), so the
  // converter must know what the current pan is. `-1` means none has been stated yet.
  int pan = -1;
  bool anchoredPan = false;
  // PRE-SEEDED FROM FF5 DEFAULT ENVELOPE, NOT LEFT UNSET. MEASURED on "The Battle": its ADSR family is
  // "$EA x98, $ED x3, $EE x2, $EF x2" -- THERE IS NO $EB AND NO $EC AT ALL. 0xB0 was emitted only when BOTH
  // $EC and $ED had been seen, so this song got NO decay and NO sustain command and played on whatever
  // envelope the synthesiser happened to hold. docs/44: the per-patch table at ARAM $1A80 holds ADSR1 = $FF
  // and ADSR2 = $E0 -- "instant attack, full sustain, no decay" -- in all 67 songs; in S-DSP fields that is
  // AR 15, DR 7, SL 7, SR 0, which the conversion tables turn into PS1 attack 0, decay 8, sustain level 15
  // and sustain rate 127. A song setting only SOME of the four fields now emits a COMPLETE 0xB0 built from
  // the field it set plus the default for the other, instead of emitting nothing at all.
  int decay = 8;     // S-DSP DR 7 through kFf5DecayRateToFf7 (docs/46 section 5.3)
  int sustain = 15;  // S-DSP SL 7 through (SL*2)+1, full volume (docs/46 section 5.2)
  bool haveSounding = false;
  // ---- THE "BEND A HELD VOICE" SLUR, WHICH IS FF5's OWN FIGURE FOR WHAT FF6 AND FF7 CALL A SLUR ------
  //
  // THE USER: *"The Silent Beyond uses pitch bends near the end that simulate the slurring. It'd be nice to
  // have a special case here where we treat it like FF6 and FF7 slurring."*
  //
  // WHAT THE FIGURE IS. The driver's `$D6` retunes the sounding voice (`$FB41 += operand2`, then the pitch
  // register is recomputed) and the sequence holds that voice with a TIE across it. So the notes are:
  // note, `$D6`, tie, `$D6`, tie, ... -- ONE voice, one attack, repeatedly retuned. The Silent Beyond's
  // strings do exactly this: 44 `$D6` events, all `$D6 00 xx`, each followed by a tie.
  //
  // WHAT FF6 AND FF7 DO, and docs/55 measured both: the voice is held, the key-off is skipped, and the next
  // note RETUNES the sounding voice instead of re-attacking it. FF7 writes that as `0xCC SlurOn` .. `0xCD
  // SlurOff` with the retuned keys as real NOTES inside the span, and the FF6 converter already turns FF6's
  // flag-run into exactly that span (`akao_snes_v4_convert.cpp`).
  //
  // SO A TIE THAT FOLLOWS A SLIDE IS A SLURRED NOTE, NOT A TIE: a tie has no pitch of its own and a slur
  // does. Emitting the bent key as a NOTE inside a `0xCC`..`0xCD` span gives the player the retune it needs
  // and the piano roll the figure the user asked for, while a tie would keep both silent about the pitch.
  int slurBentSemitones = 0;   // `$D6` intervals accumulated since the last note byte
  int slurSoundingKey = -1;    // the key the voice is sounding at, before those intervals
  bool slurOpen = false;
  // ---- A `$D6` IS HELD HERE UNTIL THE NEXT NOTE-LIKE EVENT SAYS WHAT IT MEANS --------------------
  //
  // A `$D6` has two possible conversions and they are mutually exclusive:
  //   * on its own (followed by another attack, a rest, or the track's end) it is FF7's `0xA4` pitch
  //     slide, exactly as it has always been emitted; and
  //   * when a HOLD follows it, the hold becomes a slurred NOTE whose key is the retuned pitch, and the
  //     interval is then expressed BY THAT KEY. Emitting the `0xA4` as well bends the sounding voice a
  //     SECOND time -- the note's key already moved it.
  //
  // Emitting both was the "half pitch bend, half slur" the user heard on Silent Beyond: the retune set
  // the pitch at the note's own tick, then the `0xA4`'s ramp step one tick later applied the interval
  // AGAIN. On the held string notes -- 96 ticks long at the end of the phrase -- that left the whole
  // sounding note two semitones sharp.
  //
  // So the slide is BUFFERED at its own tick. `flushPendingSlides` emits the buffered `0xA4`s in order
  // when the next event is not a slurred note; `emitFf5NoteLike` drops them when it is.
  struct PendingSlide {
    std::int32_t tick = 0;
    std::uint8_t length = 1;
    std::uint8_t semitones = 0;
  };
  std::vector<PendingSlide> pendingSlides;
  double currentBpm = 120.0;
  std::vector<std::uint8_t> loopCounts;

  void pushRawAt(std::int32_t at, std::uint8_t opcode, Category cat, const char* mnemonic,
                 std::initializer_list<std::uint8_t> raw) {
    const std::int32_t saved = tick;
    tick = at;
    pushRaw(opcode, cat, mnemonic, raw);
    tick = saved;
  }

  void pushRaw(std::uint8_t opcode, Category cat, const char* mnemonic,
               std::initializer_list<std::uint8_t> raw) {
    Event e;
    e.opcode = opcode;
    e.category = cat;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.operandBytes = static_cast<std::uint8_t>(raw.size());
    std::size_t i = 0;
    for (std::uint8_t value : raw) {
      if (i < e.raw.size()) e.raw[static_cast<std::size_t>(i++)] = value;
    }
    // The same convenience fields v1 fills, so a re-decode of the encoded bytes and the model agree
    // about `operand`/`signedOperand` as well as about the bytes.
    if (e.operandBytes == 1) {
      e.operand = e.raw[0];
      e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
    } else if (e.operandBytes == 2) {
      const std::uint16_t v = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      e.operand = v;
      e.signedOperand = static_cast<std::int16_t>(v);
    } else if (e.operandBytes == 3) {
      e.operand = e.raw[0];
      e.signedOperand = static_cast<std::int16_t>(e.raw[1] | (e.raw[2] << 8));
    }
    ff7->events.push_back(e);
  }

  // A note, tie or rest. FF7's tie carries no pitch of its own: it extends the note before it.
  //
  // `durationOverride` exists for a SLURRED note, and it is not cosmetic. The FF7 length cut of two
  // ticks is the normal release gap between separate notes; a note inside a `0xCC`..`0xCD` span must
  // SOUND ACROSS the next note's onset or the Player's slur test (`prevNoteEnd >= e.tick`) fails and
  // the note re-attacks instead of retuning. That was exactly the report "the slurs aren't triggering":
  // the FF5 held notes are 6 ticks apart with a 4-tick sounding length, so the overlap was -2 ticks and
  // every slur became an ordinary note. A slurred note therefore keeps its FULL written length.
  void pushNote(std::uint8_t opcode, Category cat, const char* mnemonic, int ticks, int key,
                int durationOverride = -1) {
    Event e;
    e.opcode = opcode;
    e.category = cat;
    e.mnemonic = mnemonic;
    e.tick = tick;
    e.deltaTime = ticks;
    e.duration = durationOverride >= 0 ? durationOverride : std::max(ticks - 2, 0);
    e.key = key;
    e.operandBytes = 0;
    ff7->events.push_back(e);
    tick += ticks;
  }
};

// The octave register is written out before the FIRST note of every track even when it is 0, because
// relying on the decoder's implicit initial octave leaves the stream ambiguous to any reader that
// asks "was this note emitted before its octave was known?" — psfinfo reports exactly that.
void ensureOctave(Build& build, int octave) {
  if (build.sawOctave && build.octave == octave) return;
  build.pushRaw(0xA5, Category::Control, "Octave",
                {static_cast<std::uint8_t>(octave & 0xFF)});
  build.octave = octave;
  build.sawOctave = true;
}

// docs/27 section 7: an expression fade with no stated starting point runs from whatever the player
// last held. This tree shipped that bug once, so the anchor is emitted explicitly.
void anchorExpression(Build& build, Tally& tally) {
  if (build.anchoredExpression) return;
  std::uint8_t value = 127;
  if (build.expression >= 0) {
    value = static_cast<std::uint8_t>(build.expression);
  } else {
    tally.bump("expression fade with no preceding $D2: anchored at full (127)");
  }
  build.pushRaw(0xA8, Category::Control, "Expression", {value});
  build.anchoredExpression = true;
}

// THE PAN ANCHOR, AND WHY IT IS NOT A RESET. `anchorExpression` above exists because an FF7 fade needs a
// known starting value; it emits the LAST STATED value once. The pan had the same need and got a
// different answer: `$D5` emitted `0xAA Pan(0)` before EVERY fade, i.e. an absolute reset to hard left.
// MEASURED on `222 The Prelude`, whose harp has 32 `$D5` events alternating direction: with the reset in
// front of each one, every fade ran LEFT to RIGHT and the harp never came back -- the user's "it goes left
// to right, and when it's supposed to go back right to left, it goes left to right again".
//
// The driver has no such reset: `$D5`'s handler stores the length and the delta `(target - current)` and
// the per-tick stepper adds it to `$FA41+X`, the current pan. So the anchor is the current pan, emitted
// ONCE (after which the Player's own 0xAB run keeps the pan state up to date), and a fade with no stated
// pan starts from the FF7 centre the driver's own default produces.
void anchorPan(Build& build, Tally& tally) {
  if (build.anchoredPan) return;
  std::uint8_t value = 64;
  if (build.pan >= 0) {
    value = static_cast<std::uint8_t>(build.pan);
  } else {
    tally.bump("pan fade with no preceding $D4: anchored at centre (64)");
  }
  build.pushRaw(0xAA, Category::Control, "Pan", {value});
  build.anchoredPan = true;
}

std::uint8_t panToFf7(std::uint8_t ff5Pan) noexcept {
  // FF5's pan is an 8-bit value scaled linearly onto FF7's 0..127, the same rule v1 applies to FF4's.
  return static_cast<std::uint8_t>((static_cast<unsigned>(ff5Pan) * 127u + 127u) / 255u);
}

// A `$D6` that did NOT end in a hold stays a pitch slide and is emitted at its own tick, in the order
// the source issued it. See `Build::pendingSlides`.
void flushPendingSlides(Build& build) {
  for (const auto& slide : build.pendingSlides) {
    build.pushRawAt(slide.tick, 0xA4, Category::Control, "PitchSlide",
                    {slide.length, slide.semitones});
  }
  build.pendingSlides.clear();
}

// Make the track's most recent NOTE sound until `until`, so a slur that starts there can RETUNE it.
//
// The FF7 length cut leaves every ordinary note two ticks short of the next onset, which is right for
// separate notes and wrong for a slur: the Player only retunes a voice it still considers sounding
// (`prevNoteEnd >= e.tick`), so with the cut in place the FIRST note of a slur run was still ending two
// ticks before the slur's own note and the run re-attacked. The cartridge is unambiguous here -- the
// preceding note byte is followed by a TIE, and the tie suppresses the release -- so this note is held
// to the retune's tick. It does not shift any later event: only `duration` changes, not `deltaTime`.
void holdPreviousNoteUntil(Build& build, std::int32_t until) {
  auto& events = build.ff7->events;
  for (auto it = events.rbegin(); it != events.rend(); ++it) {
    if (it->category != Category::Note) continue;
    if (it->tick + std::max(it->duration, 0) < until) {
      it->duration = static_cast<std::int32_t>(until) - it->tick;
    }
    return;
  }
}

// Emit one FF5 note/rest/hold as one or two FF7 events. `kind` decides what the PARTS mean:
// a split note is note + TIE, a split rest is rest + rest, a split hold is tie + tie.
void emitFf5NoteLike(Build& build, int ff5Ticks, Kind kind, int key, Tally& tally) {
  const Ff5LengthSplit split = ff5SplitNoteLength(ff5Ticks);
  const int parts = split.parts > 0 ? split.parts : 1;
  if (split.parts <= 0) {
    tally.bump("a duration the FF7 length table cannot express");
  }
  for (int part = 0; part < parts; ++part) {
    const int index = split.parts > 0 ? split.index[part] : 0;
    const int ticks = split.parts > 0 ? split.ticks[part] : std::max(1, ff5Ticks);

    // ---- WHAT THE BUFFERED `$D6`s MEAN, DECIDED HERE WHERE THE NEXT EVENT IS KNOWN ----------------
    //
    // A hold that follows a slide becomes a SLURRED NOTE (below), whose key carries the interval; the
    // `0xA4`s must then be dropped or the interval is applied twice. Every other kind keeps the slides as
    // FF7 pitch slides and they are emitted now, at their own ticks.
    //
    // ---- BUT ONLY WHEN THE SLIDE IS TOO SHORT TO HEAR, WHICH IS THE DRIVER'S OWN LENGTH ------------
    //
    // The slur conversion is the right reading of `$D6 00 xx` + tie: a one-tick glide is an instant
    // retune, which is exactly what FF6/FF7 call a slur. It is the WRONG reading of a LONG slide: track 3
    // of Silent Beyond carries `$D6 18 05` -- a 25-tick glide of +5 semitones -- and on the ending loop
    // the user hears that as a portamento. Converting it to an instant retune deletes the glide.
    //
    // The cartridge has no portamento opcode; the long `$D6` IS the portamento (docs/44 section 4.3:
    // every command is accounted for and none is a legato/portamento flag). FF7's `0xA4` expresses a
    // glide, so a slide longer than one tick stays an `0xA4` and the hold stays a TIE -- the voice glides
    // under the tie, which is precisely what the driver does. A one-tick slide becomes a slur retune.
    bool longSlidePending = false;
    for (const auto& slide : build.pendingSlides) {
      if (slide.length > 1) longSlidePending = true;
    }
    const bool becomesSlurredNote = part == 0 && kind != Kind::Note && kind != Kind::Rest &&
                                    build.slurBentSemitones != 0 && build.haveSounding &&
                                    build.slurSoundingKey >= 0 && !longSlidePending;
    if (part == 0 && !build.pendingSlides.empty()) {
      if (becomesSlurredNote) {
        tally.bump("a ONE-TICK $D6 before a slurred note is expressed by the note's key only; its 0xA4 is "
                   "DROPPED so the interval is not applied twice");
        build.pendingSlides.clear();
      } else {
        flushPendingSlides(build);
        if (longSlidePending && kind != Kind::Note && kind != Kind::Rest) {
          // THE BEND NOW LIVES IN THE PLAYER'S SLIDE STATE, so the sounding key moves with it: a later
          // short slide + tie must retune from the pitch this glide landed on, not from the old key.
          if (build.slurSoundingKey >= 0) {
            build.slurSoundingKey =
                std::clamp(build.slurSoundingKey + build.slurBentSemitones, 0, kFf5Ff7KeyMax);
          }
          build.slurBentSemitones = 0;
          tally.bump("a LONG $D6 (more than one tick) is kept as an FF7 0xA4 glide under the tie -- the "
                     "cartridge's portamento");
        }
      }
    }

    if (kind == Kind::Note && part == 0) {
      // A NEW ATTACK ENDS ANY SLUR. FF7's `0xCC` is a span and a re-attacked voice is no longer slurred, so
      // the span is closed BEFORE this note rather than left open across it.
      if (build.slurOpen) {
        build.pushRaw(0xCD, Category::Control, "SlurOff", {});
        build.slurOpen = false;
      }
      const int clamped = std::clamp(key, 0, kFf5Ff7KeyMax);
      if (clamped != key) {
        // COUNTED, NOT SILENT. The ceiling is 191 and it is derived in the header from the format's own
        // four-bit octave field and `op / 11` index; a key above it is one the target cannot spell.
        tally.bump("note key clamped to FF7's 191 ceiling (the source asked for a pitch the target cannot spell)");
      }
      ensureOctave(build, clamped / 12);
      build.pushNote(ff5Ff7NoteOpcode(clamped, index), Category::Note, "Note", ticks, clamped);
      build.haveSounding = true;
      build.slurSoundingKey = clamped;
      build.slurBentSemitones = 0;
    } else if (kind == Kind::Rest) {
      // A REST ENDS THE SLUR, for the same reason a new attack does: the voice is released.
      if (build.slurOpen) {
        build.pushRaw(0xCD, Category::Control, "SlurOff", {});
        build.slurOpen = false;
      }
      build.pushNote(ff5Ff7RestOpcode(index), Category::Rest, "Rest", ticks, -1);
      build.haveSounding = false;
      build.slurSoundingKey = -1;
      build.slurBentSemitones = 0;
    } else if (part == 0 && build.slurBentSemitones != 0 && build.haveSounding &&
               build.slurSoundingKey >= 0) {
      // THE SLURRED NOTE. The voice is already sounding, so this key is a RETUNE: open the span once, then
      // write the bent key as a real note. `slurSoundingKey` carries the accumulated bend forward, because a
      // phrase bends repeatedly without a new attack.
      if (!build.slurOpen) {
        // ---- THE SPAN OPENS ONE NOTE EARLIER THAN THE FIRST RETUNE --------------------------------
        //
        // FF7's own reading of a slur is that the FIRST note after `0xCC` is an ATTACK (there is nothing
        // to retune yet) and every later note inside the span retunes it. That only works if the span
        // covers the note being bent into: the Player decides a note is slurred with
        // `prevNoteEnd >= e.tick`, and a note decoded OUTSIDE a span has the two-tick release cut, so a
        // span that opened on the retune itself left the previous note ending two ticks before it and
        // the first retune re-attacked. MEASURED in the shipped app's own voice trace: the run
        // `note 69, SlurOn, 71, 72, 74, 76` came out with 71 attacking and only 72/74/76 slurred.
        //
        // So the `0xCC` is INSERTED BEFORE the note that is being bent (the run's attack), which is
        // where the figure actually begins. The decoder then gives that note its full length
        // (`akao_seq.cpp`: the release cut is skipped inside a slur), the Player keys it normally, and
        // every later note retunes it.
        auto& events = build.ff7->events;
        std::size_t noteAt = events.size();
        for (std::size_t i = events.size(); i-- > 0;) {
          if (events[i].category == Category::Note) {
            noteAt = i;
            break;
          }
        }
        if (noteAt < events.size()) {
          Event slurOn;
          slurOn.opcode = 0xCC;
          slurOn.category = Category::Control;
          slurOn.mnemonic = "SlurOn";
          slurOn.tick = events[noteAt].tick;
          slurOn.operandBytes = 0;
          events.insert(events.begin() + static_cast<std::ptrdiff_t>(noteAt), slurOn);
        } else {
          build.pushRaw(0xCC, Category::Control, "SlurOn", {});
        }
        build.slurOpen = true;
        tally.bump("$D6 + tie turned into an FF7 slur, opened before the note it bends (a note that "
                   "retunes the sounding voice)");
      }
      // THE VOICE MUST STILL BE SOUNDING WHEN THE RETUNE ARRIVES. The note being bent into is the one
      // before this one, and its FF7 length cut would have ended it two ticks early -- which made the
      // Player treat this note as a NEW ATTACK (that is the "slurs aren't triggering" report). Held to
      // this note's own tick, exactly as the source's tie holds it. See `holdPreviousNoteUntil`.
      holdPreviousNoteUntil(build, build.tick);
      const int bent = std::clamp(build.slurSoundingKey + build.slurBentSemitones, 0, kFf5Ff7KeyMax);
      ensureOctave(build, bent / 12);
      // FULL length, not `ticks - 2`: inside a slur the voice runs into the next note (the Player's own
      // slur test needs `prevNoteEnd >= next tick`), which is what docs/55 means by "the notes overlap".
      build.pushNote(ff5Ff7NoteOpcode(bent, index), Category::Note, "Note", ticks, bent, ticks);
      build.slurSoundingKey = bent;
      build.slurBentSemitones = 0;
    } else {
      // A tie (and the tail of a split note) extends the note before it and keeps it sounding.
      build.pushNote(ff5Ff7TieOpcode(index), Category::Tie, "Tie", ticks, -1);
    }
  }
}

// One FF5 command.
void emitFf5Command(Build& build, const Ff5Event& ev,
                    const Ff5ConvertOptions& options, Tally& tally,
                    AkaoV3Profile profile) {
  const std::uint8_t a = ev.raw[0];
  const std::uint8_t b = ev.raw[1];
  const std::uint8_t c = ev.raw[2];

  switch (ev.opcode) {
    case 0xD2:  // Volume — a TRUE IMMEDIATE that cancels any running fade.
      build.expression = static_cast<int>(a >> 1);
      build.pushRaw(0xA8, Category::Control, "Expression",
                    {static_cast<std::uint8_t>(a >> 1)});
      build.anchoredExpression = true;
      break;

    case 0xD3:  // VolumeFade — length 0 degenerates to $D2 in the driver (`$06B6 BEQ $06A2`).
      if (ev.operandBytes < 2) {
        tally.bump("$D3 with a missing operand");
        break;
      }
      if (a == 0) {
        build.expression = static_cast<int>(b >> 1);
        build.pushRaw(0xA8, Category::Control, "Expression",
                      {static_cast<std::uint8_t>(b >> 1)});
        build.anchoredExpression = true;
      } else {
        anchorExpression(build, tally);
        build.expression = static_cast<int>(b >> 1);
        build.pushRaw(0xA9, Category::Control, "ExpressionFade",
                      {a, static_cast<std::uint8_t>(b >> 1)});
      }
      break;

    case 0xD4:  // Pan
      build.pan = panToFf7(a);
      build.anchoredPan = true;
      build.pushRaw(0xAA, Category::Control, "Pan", {static_cast<std::uint8_t>(build.pan)});
      break;

    case 0xD5:  // PanFade — length 0 degenerates to $D4.
      if (ev.operandBytes < 2) {
        tally.bump("$D5 with a missing operand");
        break;
      }
      if (a == 0) {
        build.pan = panToFf7(b);
        build.anchoredPan = true;
        build.pushRaw(0xAA, Category::Control, "Pan", {static_cast<std::uint8_t>(build.pan)});
      } else {
        anchorPan(build, tally);
        build.pushRaw(0xAB, Category::Control, "PanFade", {a, panToFf7(b)});
        build.pan = panToFf7(b);
        tally.bump("$D5 fades from the CURRENT pan, as the driver computes (target - current) / length");
      }
      break;

    case 0xD6: {  // PitchSlide -- (length-1, signed semitones), and BOTH operands now come from the driver.
      //
      // THE LENGTH IS OPERAND 1 + 1, AND THE COMMENT THAT USED TO SIT HERE WAS WRONG ABOUT IT. It read
      // "FF5 has no length operand: the handler stores only the incremented delay and the target, and the
      // note tail at $04BF-$0526 spreads the glide across the note, so the length is the note's sounding
      // duration", tagged [C]. The handler DOES store a length, and it is the one that runs:
      //
      //   $0778  BC        INC A            ; A = operand 1 on entry (the dispatcher fetches it at $059C)
      //   $0779  D5 C1 FA  MOV $FAC1+X,A    ; the glide's tick counter = operand1 + 1
      //   $077C  3F 9C 05  CALL $059C       ; operand 2
      //   $077F  D5 20 01  MOV $0120+X,A    ; the interval, as a signed offset in SEMITONES
      //
      // and the per-tick stepper spends exactly that counter: `$0AB8` loads the per-tick step out of
      // `$FB80/$FB81`, `$0AC6` DECREMENTS `$FAC1+X` and clears the step when it reaches zero. So the glide
      // runs `operand1 + 1` ticks -- not the note's duration, which is what this emitted (a factor of 10 to
      // 100 too long on the songs that use it: Silent Beyond's own events are `$D6 00 xx`, one tick).
      //
      // THE INTERVAL IS ALREADY RIGHT AND IS THE NOTE NUMBER'S OWN OFFSET. The setup at `$04BF` does
      // `$FB41+X = $FB41+X + operand2` -- `$FB41` is the note number the pitch routine at `$0527` consumes
      // -- then recomputes the register and stores the per-tick step as `(new - old) / (operand1 + 1)`. So
      // operand 2 is a signed semitone count, which is exactly FF7's `0xA4` second operand.
      //
      // WHAT IS STILL NOT MODELLED, and is stated rather than papered over: the driver's ramp is LINEAR IN
      // THE PITCH REGISTER (a period), while FF7's `0xA4` interpolates in semitones. The two share their
      // endpoints and their duration and differ in the middle, and no FF7 opcode can express a
      // register-linear glide -- so one `0xA4` with the driver's own length and interval is the faithful
      // conversion the target can carry.
      const int length = std::clamp(static_cast<int>(a) + 1, 1, 255);
      // BUFFERED, NOT EMITTED. The next note-like event decides: a hold turns this slide into a slurred
      // note (whose key IS the interval, so a 0xA4 here would apply it twice), anything else keeps it a
      // pitch slide. See `Build::pendingSlides` and `flushPendingSlides`.
      build.pendingSlides.push_back(
          Build::PendingSlide{build.tick, static_cast<std::uint8_t>(length), b});
      // AND THE BEND IS ACCUMULATED, because the same `$D6` is what retunes a HELD voice: the next tie, if
      // there is one, is a slurred note at this offset from the sounding key. See `Build::slurBentSemitones`.
      // The signed operand is exactly the note number's offset (`$FB41 += operand2`), so adding it to the
      // sounding key is the key the driver will be playing when that tie arrives.
      build.slurBentSemitones += static_cast<std::int8_t>(b);
      tally.bump("$D6 length is the driver's own counter (operand1 + 1 ticks)");
      tally.bump("$D6 semitone operand emitted RAW; hardware measured -5.02 semitones for a register ramp");
      break;
    }

    case 0xD7: { // VibratoOn -- (delay, rate, depth). All three go through measured laws now
                 // (docs/82 §3, from docs/58's cartridge traces): the delay is RAW TICKS (the
                 // driver counts the musical tick; the old 60.0988 fps conversion measured 2.17x
                 // too long), the rate through 111.1/(op+1) Hz, the depth through the bit-7 range
                 // law. BOTH modes go through the same trio so they cannot drift.
      const std::uint8_t delayTicks = a;
      const std::uint8_t ff7Rate = ff5LfoRateToFf7(b, tally);
      const std::uint8_t ff7Depth = ff5LfoDepthToFf7(c, tally);
      // A DEPTH OF ZERO IS THE DRIVER'S OWN "OFF" (`sub_0B43` returns at `BEQ` before writing anything), so
      // it is emitted as the off command rather than as a zero operand the player ignores while a previous
      // vibrato stays armed.
      if (ff7Depth == 0) {
        build.pushRaw(0xB6, Category::Control, "VibratoOff", {});
        tally.bump("$D7 with depth 0 emitted as VibratoOff (the driver's own disable)");
        break;
      }
      // BOTH MODES carry the song's own vibrato through the measured laws (docs/58). The 2026-10-18
      // arrange experiment (FF7's fixed 96/1/6 + depth 10) was reverted the same day: FF7's rate-1
      // sine is 6.25 Hz where FF5's standard is 5.29 Hz, and a fixed 96-tick delay assumes FF7's
      // tick domain - the same two mistakes the FF6 audit measured (tests/ff6_lfo_audit.cpp). The
      // arrangement changes the TIMBRE, not the song's expression. Shape 1 (bipolar square) is the
      // cartridge's measured waveform (docs/58's register trace: -5.02/+5.01 cents about the note).
      build.pushRaw(0xB4, Category::Control, "Vibrato", {delayTicks, ff7Rate, 1u});
      build.pushRaw(0xB5, Category::Control, "VibratoDepth", {ff7Depth});
      tally.bump("vibrato converted through the measured delay/rate/depth laws (docs/58); shape 1 "
                 "(bipolar square) is the cartridge's measured waveform");
      break;
    }
    case 0xD8: build.pushRaw(0xB6, Category::Control, "VibratoOff", {}); break;

    case 0xD9:  // TremoloOn -- (delay, rate, depth), the same structure as the vibrato, the same conversion.
      build.pushRaw(0xB8, Category::Control, "Tremolo", {a, ff5LfoRateToFf7(b, tally), 0});
      build.pushRaw(0xB9, Category::Control, "TremoloDepth", {ff5LfoDepthToFf7(c, tally)});
      tally.bump("tremolo depth and rate converted through the same measured relation as the vibrato");
      break;
    case 0xDA: build.pushRaw(0xBA, Category::Control, "TremoloOff", {}); break;

    case 0xDB: {  // PanLfoOn — TWO operands, and FF5's FIRST operand is a rate as well as a delay.
      //
      // THE HANDLER, `$07E3`, IN FULL:
      //
      //   $07E3  CLRC
      //   $07E4  BC        INC A            ; A = operand 1 on entry
      //   $07E5  D5 C0 FA  MOV $FAC0+X,A    ; the LFO's tick counter = operand1 + 1
      //   $07EB  7C        ROR A            ; A = (operand1 + 1) >> 1, the carry from the INC folded in
      //   $07EF  D5 00 FB  MOV $FB00+X,A    ; ...and that IS the rate: $FB00 = (operand1 + 1) / 2
      //   $07F3  3F 9C 05  CALL $059C       ; operand 2 = the depth
      //   $07FF  C4 34     MOV $34,A        ; ...scaled and stored, then divided by the rate for the increment
      //
      // So FF5 has no separate rate byte, but it does have a rate: the delay operand sets both the counter
      // and `$FB00`. THE OLD CODE PUT OPERAND 1 IN FF7'S RATE SLOT RAW, and FF7's pan rate operand is read
      // as **HERTZ** -- `player.cpp`: `if (cue.a > 0) m.panRateHz = cue.a;` then
      // `panWave = std::sin(2*pi*panRateHz*panSince)`. The corpus's `$DB` delays are 24, 36, 42, 44, 46, 48,
      // 80 and 82 (eight events over three songs, `tools/ff5/diagnostics/ff5_lfo_census.cpp`), so every FF5
      // pan LFO in the game ran at **24 to 82 Hz** -- a buzz, not a pan, and perceptually a static image.
      //
      // THE RATE IS AN ANCHOR, LABELLED AS ONE, USING THE SAME ANCHOR AS THE VIBRATO. The driver's `$FB00`
      // is a step divider, exactly like the vibrato's `$FAA0`, and FF5's LFO rate in Hz is NOT established
      // for either. So the mapping is the one the vibrato already uses -- the corpus's standard setting lands
      // on the speed the vibrato's anchor implies, 6.25 Hz -- and it scales inversely, which is the direction
      // both counters run (a larger divider is a slower LFO). The corpus's standard pan divider is 12
      // (`(24 + 1) >> 1`, five of those eight events).
      //
      // THE DEPTH IS CLAMPED TO FF7'S FULL SWING AND THAT IS NOT COSMETIC: `panSwing = (panDepth / 128) *
      // panWave * scale`, so a depth above 127 over-swings, and TWO of the corpus's eight depths are 208 and
      // 240.
      const int counter = (static_cast<int>(a) + 1) >> 1;
      const double rateHz = kFf5VibratoAnchorHz * static_cast<double>(kFf5StandardPanRateCounter) /
                            static_cast<double>(std::max(1, counter));
      const std::uint8_t ff7Rate =
          static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(rateHz)), 1, 127));
      const std::uint8_t ff7Depth = static_cast<std::uint8_t>(std::min<int>(b, 127));
      build.pushRaw(0xBC, Category::Control, "PanLfo", {ff7Rate, 0});
      build.pushRaw(0xBD, Category::Control, "PanLfoDepth", {ff7Depth});
      tally.bump("$DB pan LFO: FF5's operand1 turned into FF7's rate in Hz (the corpus anchor), depth clamped "
                 "to full swing");
      break;
    }
    case 0xDC: build.pushRaw(0xBE, Category::Control, "PanLfoOff", {}); break;

    case 0xDD: {
      // THE S-DSP NOISE CLOCK (docs/128). FF5's handler at ARAM $08BE opens with `28 1F  AND A,#$1F` and
      // merges the result into FLG's low five bits preserving $E0, exactly like FF4's: the operand is a
      // 5-bit NCK. This case used to write `a & 0x3F` with no bit-7 flag, and the Player reads an
      // unflagged operand as a PSX SPUCNT clock - FF5's effects (68 of 176 carry noise) therefore played
      // at a quantised, wrong rate. The flag makes the model say "this is the APU's own clock", which is
      // the encoding CT and FF6 (V4) already used; the Player then runs the generator at the exact rate.
      const std::uint8_t nck = static_cast<std::uint8_t>(a & 0x1F);
      build.pushRaw(0xAC, Category::Control, "NoiseClock",
                    {chip::modelNoiseClockOperandForSnesNck(nck)});
      tally.bump("$DD noise clock carried as the S-DSP's own NCK (0xAC bit 7), so the generator runs at "
                 "the APU's exact rate (docs/128)");
      break;
    }
    case 0xDE: build.pushRaw(0xC4, Category::Control, "NoiseOn", {}); break;
    case 0xDF: build.pushRaw(0xC5, Category::Control, "NoiseOff", {}); break;
    case 0xE0: build.pushRaw(0xC6, Category::Control, "PitchModOn", {}); break;
    case 0xE1: build.pushRaw(0xC7, Category::Control, "PitchModOff", {}); break;

    case 0xE2:  // EchoOn
      build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
      break;
    case 0xE3:  // EchoOff
      build.pushRaw(0xC3, Category::Control, "ReverbOff", {});
      break;

    case 0xE4: ensureOctave(build, a); break;
    case 0xE5: ensureOctave(build, build.octave + 1); break;
    case 0xE6: ensureOctave(build, build.octave - 1); break;

    case 0xE7:  // TransposeAbs
    case 0xE8:  // TransposeRel
      // FOLDED BY THE DECODER, not by this file: `Ff5Note::key` is
      // `octave * 12 + noteIndex + transpose`, so a transpose is already in the note it affects.
      // Emitting 0xC0/0xC1 here as well would apply it twice. Counted so the fold is visible.
      tally.bump(ev.opcode == 0xE7 ? "$E7 transpose folded into the note keys by the decoder"
                                   : "$E8 transpose folded into the note keys by the decoder");
      break;

    case 0xE9: tally.bump("$E9 tuning dropped: FF7's 0xD8 is a different scale and no mapping is established"); break;

    case 0xEA: {  // ProgramChange. `program == slot` (the bank module's finding), and the caller's
                  // mapping decides what program number goes out.
      int program = a;
      if (options.useSampleIdsAsPrograms) {
        program = a;  // the FF5 sample id IS the program for the FF5 bank
      } else {
        const auto it = options.instrumentMapping.find(static_cast<int>(a));
        if (it != options.instrumentMapping.end()) program = it->second;
      }
      build.pushRaw(0xA1, Category::Control, "ProgramChange",
                    {static_cast<std::uint8_t>(program & 0x7F)});

      // ---- AND THE INSTRUMENT'S OWN ENVELOPE, FROM $1AC0 ------------------------------------------
      //
      // THIS IS WHERE "THE ADSR ON THE SAMPLES" BELONGS. Selecting an instrument is what changes the envelope on
      // the cartridge: reading the DSP's registers while "The Battle" plays shows four different pairs on
      // sounding voices -- $FF/$F1 on SRCN 35, $FF/$E1 on SRCN 32-34, $FF/$EC on SRCN 36, $FF/$E0 on SRCN 37 --
      // with the SUSTAIN RATE the only field that differs, and the ENVX trace agreeing: 35 decays fastest, 36
      // slowly, 37 holds flat because its rate is zero. The song issues NO $EB-$EF at all (measured: zero events),
      // so the instrument selection is the only event that can carry it -- and $EA is issued 98 times.
      //
      // THE SLOT INDEX IS `a - 32`: FF5's sample slots are 32 to 41 and $1AC0 holds ten entries in that order.
      // The bounds test checks that rather than assuming it.
      //
      // THE FIELDS ARE CONVERTED, NOT COPIED, exactly as the $EB-$EE handlers do it -- docs/46 section 1 warns
      // that transferring the nibbles verbatim INVERTS the envelope, because SNES AR 15 is fastest while PS1 AR 0
      // is. An all-zero entry is an UNUSED SLOT, not an envelope, so it emits nothing rather than overwriting a
      // good envelope with a zero attack.
      if (build.instruments != nullptr && a >= 32) {
        const std::size_t slot = static_cast<std::size_t>(a - 32);
        if (slot < build.instruments->slotAdsr.size()) {
          const auto& e = build.instruments->slotAdsr[slot];
          if (e[0] != 0 || e[1] != 0) {
            const std::uint8_t ar = static_cast<std::uint8_t>((e[0] >> 4) & 0x0F);
            const std::uint8_t dr = static_cast<std::uint8_t>(e[0] & 0x07);
            const std::uint8_t sl = static_cast<std::uint8_t>((e[1] >> 5) & 0x07);
            const std::uint8_t sr = static_cast<std::uint8_t>(e[1] & 0x1F);
            build.pushRaw(0xAD, Category::Control, "AdsrAttack", {kFf5AttackRateToFf7[ar]});
            build.pushRaw(0xB0, Category::Control, "AdsrDecaySustain",
                          {kFf5DecayRateToFf7[dr], static_cast<std::uint8_t>((sl * 2) + 1)});
            build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                          {sr == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease});
            build.pushRaw(0xB1, Category::Control, "AdsrSustainRate", {kFf5SustainRateToFf7[sr]});
            tally.bump("a $EA instrument selection emits ITS OWN envelope from $1AC0, converted");
          }
        }
      }
      break;
    }

    // ---- THE ADSR FIELDS ARE CONVERTED, NOT COPIED, AND COPYING THEM WAS THE "SLURRING" --------------
    //
    // THE DEFECT THIS FIXES, reported by the user as "The Battle is still trilling/slurring, the ADSR is all
    // messed up" and exactly what docs/46 section 1 warns about:
    //
    //   "INVERTED RATE ORDERING. On SNES, AR 15 is fastest (instant, 0.06 ms) and AR 0 is slowest (4096 ms). On
    //    PS1, AR 0 is fastest and higher AR values are slower. BLINDLY TRANSFERRING NIBBLES INVERTS THE
    //    MUSICAL ENVELOPE COMPLETELY (fast percussion becomes sluggish swells; slow pads become staccato hits)."
    //
    // The four `$EB`..`$EE` handlers used to pass their S-DSP fields straight into FF7's commands: a 4-bit
    // attack rate into a 7-bit field, a 3-bit decay rate into a 4-bit nibble, a 3-bit sustain LEVEL into a
    // 4-bit one, a 5-bit sustain rate into a 7-bit one. Every one of those is the wrong shape AND, for attack
    // and decay, the wrong DIRECTION -- so a percussive note got a slow swell and a sustained note got chopped,
    // which is heard as trilling and slurring.
    //
    // THE TABLES ARE docs/46 SECTION 5, "Master Bidirectional Conversion Tables", measured against Mesen 2 and
    // the PSF SPU tracer and stored in scratch/adsr_measured_conversion.json. They match the two chips by
    // MEASURED TIME rather than by register value:
    //
    //   attack   AR 0..15 -> PS1 AR 65,62,59,57,54,51,49,46,43,41,38,35,33,30,27,0   (docs/46 section 5.1)
    //   sustain  SL 0..7  -> PS1 SL (SL*2)+1                                          (section 5.2, EXACT)
    //   decay    DR 0..7  -> PS1 DR 13,12,12,11,10,10,9,8                             (section 5.3)
    //   sustain  SR 0..31 -> PS1 SR 127,74,72,71,70,68,67,66,64,63,62,60,59,58,56,55,
    //                               54,52,51,50,48,47,46,44,43,42,40,39,38,36,34,30    (section 5.4)
    //
    // SUSTAIN LEVEL IS THE ONE EXACT CASE and is worth stating: SNES has 8 steps of 1/8 and PS1 has 16 of 1/16,
    // so `(SL*2)+1` maps 12.5% to 12.5% and 100% to 100% with 0.00 dB error at every step. The old code's
    // `a & 0x07` put SNES SL 7 -- full volume -- at PS1 SL 7, which is 50%: EVERY SUSTAINED NOTE PLAYED AT HALF
    // THE LEVEL IT SHOULD.
    //
    // AND THE ORDER IS NOT SYMMETRIC, which is what made the copy look plausible: FF7's `$AD` and `$B1` take
    // 0..127 like PS1's, while `$B0` packs a 4-bit sustain level with a 4-bit decay rate. The converted values
    // all fit those widths by construction -- the tables above never exceed 127 or 15.
    case 0xEB: build.pushRaw(0xAD, Category::Control, "AdsrAttackRate",
                             {kFf5AttackRateToFf7[a & 0x0F]}); break;
    case 0xEC:  // AdsrDR — merged with $ED into FF7's two-operand 0xB0 (see below).
      build.decay = static_cast<int>(kFf5DecayRateToFf7[a & 0x07]);
      if (build.sustain >= 0) {
        build.pushRaw(0xB0, Category::Control, "AdsrDecaySustain",
                      {static_cast<std::uint8_t>(build.decay),
                       static_cast<std::uint8_t>(build.sustain)});
        tally.bump("$EC/$ED merged into one 0xB0 AdsrDecaySustain (FF7 packs them in one command)");
      }
      break;
    case 0xED:  // AdsrSL
      build.sustain = static_cast<int>((a & 0x07) * 2 + 1);
      if (build.decay >= 0) {
        build.pushRaw(0xB0, Category::Control, "AdsrDecaySustain",
                      {static_cast<std::uint8_t>(build.decay),
                       static_cast<std::uint8_t>(build.sustain)});
        tally.bump("$EC/$ED merged into one 0xB0 AdsrDecaySustain (FF7 packs them in one command)");
      }
      break;
    case 0xEE: {
      // AND THE MODE, which the rate alone cannot carry: SR 0 is the one HOLD on the S-DSP, SR 1..31 all
      // DECREASE. Rate-only left the mode at the bank row's default (measured against the CT effect
      // oracle, 2026-10-28: a hold ran as a ramp and a decay held for ever).
      const std::uint8_t sr = static_cast<std::uint8_t>(a & 0x1F);
      build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                    {sr == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease});
      build.pushRaw(0xB1, Category::Control, "AdsrSustainRate", {kFf5SustainRateToFf7[sr]});
      break;
    }
    // $EF IS "ADSR DEFAULT", AND FF7's $B3 IS NOT THE SAME DEFAULT. `$B3` resets to the SYNTHESISER's own
    // envelope, which is not the one FF5 means: docs/44 records FF5's per-patch table at ARAM $1A80 as
    // ADSR1 = $FF, ADSR2 = $E0 -- "instant attack, full sustain, no decay" -- in ALL 67 songs. So emit THAT
    // envelope explicitly, converted through the same tables as every other ADSR command: attack 0 (instant),
    // decay 8, sustain level 15 (full), sustain rate 127 (hold). Emitting $B3 handed the song whatever the
    // player defaults to, which is the class of bug this section exists to remove.
    case 0xEF:
      build.decay = 8;
      build.sustain = 15;
      build.pushRaw(0xAD, Category::Control, "AdsrAttackRate", {0});
      build.pushRaw(0xB0, Category::Control, "AdsrDecaySustain",
                    {static_cast<std::uint8_t>(build.decay), static_cast<std::uint8_t>(build.sustain)});
      build.pushRaw(0xB1, Category::Control, "AdsrSustainRate", {127});
      tally.bump("$EF ADSR default emitted as FF5's own default envelope, not FF7's $B3 reset");
      break;

    case 0xF0:  // LoopStart — count 0 means infinite in FF5; the count is spent on the LoopUntil.
      build.pushRaw(0xC8, Category::Loop, "LoopStart", {});
      build.loopCounts.push_back(a);
      break;

    case 0xF1: {  // LoopEnd
      std::uint8_t passes = 1;
      if (build.loopCounts.empty()) {
        // ---- A STRAY `$F1` MUST NOT BECOME A STRAY `0xC9`, WHICH CORRUPTS THE DECODER ----------------
        //
        // MEASURED (docs/44 section 11.3): the emitted sequences carry **1,089** `0xC9 LoopUntil`/`0xCA
        // LoopAgain closes with NO open `0xC8 LoopStart`, and the FF5 sources carry more `$F1` than `$F0` --
        // because a track's walk and its source stream are not the same list (a decoder that follows a
        // backward `$FA` reads the loop body twice, and `$F1` sites inside the shared body land in a track
        // that never saw the matching `$F0`). A `0xC9` with an empty loop stack is not inert: the reader's
        // loop state goes inconsistent, the PC is moved by a back-edge it should never have taken, and the
        // walk ends inside the sequence header. That is the defect this round found: `akao::decodeAt` on our
        // own encoded bytes REFUSES 31 of 67 songs.
        //
        // So a close with nothing open is DROPPED rather than guessed at. The driver's own behaviour for a
        // stray `$F1` is to fall through (there is no enclosing loop to spend the count on), and a dropped
        // close leaves the music exactly as the source plays it.
        tally.bump("$F1 with no matching $F0 dropped rather than emitted as a stray 0xC9");
        break;
      }
      passes = build.loopCounts.back();
      build.loopCounts.pop_back();
      if (passes == 0) {
        // AN INFINITE FF5 LOOP IS EMITTABLE, AND THE COMMENT HERE USED TO SAY IT WAS NOT.
        //
        // It read "FF7's LoopUntil operand is a pass COUNT in which 0 means 256, so 'for ever' cannot be
        // expressed; the loop closes after ONE pass" -- true of `0xC9`, and false of the driver, which has a
        // dedicated opcode for it: `0xCA LoopAgain` (no operands) returns to the enclosing `0xC8` for ever.
        // `core/src/codec/akao/akao_seq.cpp` is the authority and implements exactly that for 0xCA, and the
        // AKAO opcode table names it `LoopAgain` with zero operands.
        //
        // THE DEFECT THIS FIXES IS THE USER'S "looped sequences not looping": a song whose outer loop is
        // `$F0 00 ... $F1` was emitted with `0xC9 1`, so the converted sequence played its body ONCE and then
        // fell through to End. The shortfall was recorded in a tally, which is why it was visible rather than
        // silent -- but a tally is not a loop.
        build.pushRaw(0xCA, Category::Loop, "LoopAgain", {});
        tally.bump("infinite FF5 loop emitted as 0xCA LoopAgain (for ever)");
        break;
      }
      // ---- A COUNTED FF5 LOOP IS ALREADY UNROLLED IN THE MODEL, SO ITS BRACKET MUST NOT REPEAT IT -----
      //
      // The FF5 WALKER follows a counted `$F0`/`$F1` to completion and emits every pass: the model's
      // timeline is the cartridge's, pass by pass, which is what makes the song's LENGTH and every event
      // after the loop land on the right tick. The bracket is therefore an ANNOTATION around a region the
      // model already plays in full.
      //
      // Emitting the source count here made the PLAYER repeat the first pass `count` more times on top of
      // the unrolled passes -- the same music twice -- and it shifted everything after the loop. MEASURED on
      // `218 The Silent Beyond` before this change: the model's last tick was 21,696 (the VGMTrans reference
      // MIDI's own end is 21,694, i.e. the model was right), while the PLAYER's expanded timeline reached
      // 28,990 and reported 417.5 s against the reference's 310.6 s. The player's own rule (`0xC9 n` repeats
      // the body n times, then continues after it) is what an FF7 file means; the FF5 model supplies the
      // repeats itself, so the count written here must be ONE.
      //
      // The SOURCE count is not lost: the loop region is still marked (the editor draws it), and the tally
      // records how many to fold. What changes is that the player no longer multiplies an already-unrolled
      // timeline. `ff5_convert`'s loop checks and `akseq_track`'s `loops`/`loop_point` are unaffected: the
      // bracket is still a counted loop.
      build.pushRaw(0xC9, Category::Loop, "LoopUntil", {1});
      tally.bump("a counted FF5 $F0/$F1 is already unrolled in the model, so its 0xC9 count is written as 1 "
                 "(the player must not expand it a second time)");
      break;
    }

    case 0xF2:
    case 0xFC:
    case 0xFD:
    case 0xFE:
    case 0xFF:
      // SD2 SPLITS $FC..$FF (docs/133 §2.4): $FC LoopRestart and $FD IgnoreMasterVolumeByProgram
      // are NOT ends and emit nothing (the walk already followed the control flow; the master-volume
      // exemption has no FF7 equivalent). Only $F2/$FE/$FF end the track.
      if (profile == AkaoV3Profile::Sd2 && (ev.opcode == 0xFC || ev.opcode == 0xFD)) {
        tally.bump(ev.opcode == 0xFC
                       ? "$FC SD2 LoopRestart emits nothing: the walk modelled the loop"
                       : "$FD SD2 IgnoreMasterVolumeByProgram dropped: no FF7 equivalent");
        break;
      }
      // A slide still buffered when the track ENDS has no following note-like event to make it a slur, so
      // it is emitted as a slide BEFORE the End -- an 0xA4 after an End is unreachable bytes.
      flushPendingSlides(build);
      build.pushRaw(0xA0, Category::End, "End", {});
      break;

    case 0xF3: {  // Tempo — the operand is FF5's, mapped through the ONE proportional constant.
      //
      // THE HEAD TEMPO IS ALREADY IN THE FIRST TRACK'S PROLOGUE, and this is the reason: three songs
      // (31 "Music Box", 38 "Critter Tripper Fritter!" and 42 "Waltz Suomi") carry an `$F3` the
      // decoder can see, hold their first one at tick 0, and STILL converted with NO TEMPO EVENT AT
      // ALL. Measured before this guard: their merge walk stops before reaching the `$F3` (they are
      // three of the four songs whose walk truncates on an unresolved jump), so the prologue's
      // `!songHasTempoCommand` gate suppressed the head tempo AND the command that was supposed to
      // supply it never ran. A song with no 0xE8 at all is played by the transport at whatever tempo
      // it defaults to, which is not this song's.
      //
      // So the prologue ALWAYS writes the head tempo and a tick-0 `$F3` here is a duplicate of it.
      // A later one is a genuine mid-song change and is still emitted, with the same caveat the
      // decoder already records: this model carries one tempo per song and the ramp of an `$F4` fade
      // is not modelled.
      if (build.tick == 0) {
        tally.bump("$F3 at tick 0 is already the head tempo written by the prologue");
        break;
      }
      const std::uint16_t period = ff5PeriodForTempoOperand(a);
      build.currentBpm = ff5BpmForTempoOperand(a);
      build.pushRaw(0xE8, Category::Tempo, "Tempo",
                    {static_cast<std::uint8_t>(period & 0xFF),
                     static_cast<std::uint8_t>(period >> 8)});
      break;
    }
    case 0xF4: {  // TempoFade
      const std::uint16_t period = ff5PeriodForTempoOperand(b);
      build.currentBpm = ff5BpmForTempoOperand(b);
      build.pushRaw(0xE9, Category::Tempo, "TempoFade",
                    {a, static_cast<std::uint8_t>(period & 0xFF),
                     static_cast<std::uint8_t>(period >> 8)});
      break;
    }

    case 0xF5: {  // EchoVolume — FF5's EVOL 0..127 scaled ONTO the player's full-wet range, as FF4's
                  // $D4 does. The old `{a >> 1, 0}` peaked at 63 of 10240 = 0.6% wet: a reverb the user
                  // could not hear.
      // SD2: THE DRIVER NO-OPS THIS COMMAND (VGMTrans AkaoSnesSeq.cpp:354; docs/133 §2.4). The
      // operand is still consumed by the walk; emitting a reverb cue from a command that changes
      // nothing on the real hardware would invent an effect the game does not have.
      if (profile == AkaoV3Profile::Sd2) {
        tally.bump("$F5 echo volume is a NO-OP in the SD2 driver; no reverb cue emitted");
        break;
      }
      // THE DRIVER WRITES EVOL = OPERAND >> 1 (2026-11-09). MEASURED over the corpus: every snapshot's live
      // EVOL ($2C/$3C) is exactly half the song's `$F5` operand -- 107 The Battle 50 -> 25, 101 Ahead on our
      // Way 50 -> 25, 105 Lenna's Theme 80 -> 40, 119 The Fierce Battle 120 -> 60, 113 Sealed Away 40 -> 20.
      // Mapping the operand 1:1 doubled every FF5 echo: the user's "far too much reverb", measured on The
      // Battle's channel 1 as a gap floor 6.6 dB above the cartridge's (-11.9 vs -18.5 dB).
      const unsigned evol = static_cast<unsigned>(a) >> 1u;
      const unsigned depth = evol * chip::kPsxReverbDepthFullWet / 127u;
      build.pushRaw(0xEA, Category::Control, "ReverbDepth",
                    {static_cast<std::uint8_t>(depth & 0xFF),
                     static_cast<std::uint8_t>((depth >> 8) & 0xFF)});
      break;
    }
    case 0xF6:
      if (profile == AkaoV3Profile::Sd2) {
        tally.bump("$F6 echo volume fade is a NO-OP in the SD2 driver");
      } else {
        tally.bump("$F6 echo volume fade dropped: FF7 has no reverb fade");
      }
      break;
    case 0xF7:
      if (profile == AkaoV3Profile::Sd2) {
        tally.bump("$F7 echo feedback/FIR is a NO-OP in the SD2 driver");
      } else {
        tally.bump("$F7 echo feedback/FIR dropped: the FIR has no FF7 equivalent");
      }
      break;

    case 0xF8: build.pushRaw(0xA3, Category::Control, "Volume",
                             {static_cast<std::uint8_t>(a >> 1)}); break;

    case 0xF9: tally.bump("$F9 LoopBreak dropped: its destination is an FF5 ARAM address"); break;
    case 0xFA: tally.bump("$FA Goto emits nothing: the decoder already followed it"); break;
    case 0xFB: tally.bump("$FB CPU-controlled jump emits nothing: control flow, already followed"); break;

    default:
      tally.bump("an unmapped command opcode");
      break;
  }
  (void)c;
}

}  // namespace

// Lay the converted tracks out so every byte of the event region is claimed by exactly one event and
// `akao::encode()` can reproduce the sequence from the model alone. The cursor arithmetic is v1's,
// because it is the encoder's contract rather than a preference: `encode()` refuses a byte that no
// event claims and refuses two events that claim the same one.
base::Result<bool> layOutSequence(Sequence& seq) {
  const std::size_t trackCount = seq.tracks.size();
  if (trackCount == 0 || trackCount > static_cast<std::size_t>(kMaxTracks)) {
    return fail<bool>(base::Code::CorruptHeader,
                      "the converted song has " + std::to_string(trackCount) +
                          " track(s), which the FF7 model cannot hold");
  }
  std::uint32_t cursor = kTrackPointerTable +
                         static_cast<std::uint32_t>(trackCount) * kTrackPointerSize;
  for (Track& track : seq.tracks) {
    track.offset = cursor;
    for (Event& event : track.events) {
      event.offset = cursor;
      cursor += 1u + event.operandBytes;
    }
  }
  if (cursor > 0xFFFFu) {
    return fail<bool>(base::Code::EventLimit,
                      "the converted sequence needs " + std::to_string(cursor) +
                          " bytes, and the FF7 header's 16-bit size field cannot express more than 65535");
  }
  seq.length = cursor;
  seq.size = static_cast<std::uint16_t>(cursor - 0x10u);

  // Loop points are BYTE offsets, so they can only be filled once the layout above has run.
  // `loopPoint` is the BODY'S FIRST EVENT, not the 0xC8 itself: the decoder stores `loopBegin` AFTER
  // advancing past the opcode, and the Player and the views resolve it with `offset >= loopPoint`.
  // Pointing at the 0xC8 makes the Player's lookup fail and the transport shows a disabled "no loop".
  //
  // ---- THE SONG LOOP IS THE `0xC8` THE `0xCA` RETURNS TO, NOT THE LAST `0xC8` SEEN (2026-11-08) --------
  //
  // The scan below used to overwrite `loopPoint` at EVERY `0xC8`, so the last sub-loop annotation won. On
  // `107 The Battle` every track's pointer landed on its tick-3552 sub-loop, and the Player's
  // largest-loop-point law looped the song at [3552..4320] -- a 5.9 s outro for ever -- while the cartridge
  // wraps to the `$F0` at tick 480 and replays 29.5 s (measured against the spcplay oracle: the audio after
  // the wrap aligns at ~4.1 s, i.e. tick ~480, and nowhere near 27.3 s). The dense body of every melodic
  // channel played once and never returned: tracks 3/4 carry 7 notes in [3552..4320] against ~100 before it,
  // which is the user's "channels 3 and 4 are silent ... it's the short tone samples".
  //
  // A track's FOR-EVER loop is unambiguous in the emitted form: `0xC8` ... `0xCA LoopAgain`, the driver's
  // back-edge. When the track closes that way, the song loop is the `0xC8` that back-edge returns to -- the
  // innermost still-open one, exactly what `akao_seq.cpp`'s 0xCA case returns to -- and the sub-loop
  // annotations (already unrolled, count-1 brackets) must not overwrite it. Tracks without a `0xCA` keep the
  // previous reading, whose counted loop IS the loop there is.
  for (Track& track : seq.tracks) {
    track.reachedEnd = true;
    std::vector<std::size_t> openLoops;
    bool songLoopFound = false;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.opcode == 0xC8) {
        openLoops.push_back(i);
      } else if (event.opcode == 0xC9) {
        if (!openLoops.empty()) openLoops.pop_back();  // a counted bracket closes its own opener
      } else if (event.opcode == 0xCA) {
        if (!openLoops.empty()) {
          const std::size_t opener = openLoops.back();
          track.loops = true;
          track.loopPoint = opener + 1 < track.events.size()
                                ? track.events[opener + 1].offset
                                : track.events[opener].offset;
          track.loopEnd = event.offset;
          songLoopFound = true;
        }
        break;  // the first for-ever back-edge closes the track; nothing after it can matter
      }
    }
    if (songLoopFound) continue;
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const Event& event = track.events[i];
      if (event.opcode == 0xC8) {
        track.loops = true;
        track.loopPoint = i + 1 < track.events.size() ? track.events[i + 1].offset : event.offset;
      } else if (event.opcode == 0xC9) {
        track.loops = true;
        track.loopEnd = event.offset;
      }
    }
  }
  return ok(true);
}

base::Result<Sequence> convertFf5SongToFf7(const Ff5Song& song,
                                           const Ff5ConvertOptions& options) {
  if (song.tracks.empty()) {
    return fail<Sequence>(base::Code::NoSequence, "the decoded FF5 song has no tracks");
  }
  if (song.tracks.size() > static_cast<std::size_t>(kMaxTracks)) {
    return fail<Sequence>(base::Code::CorruptHeader,
                          "the decoded song has " + std::to_string(song.tracks.size()) +
                              " tracks; FF7's trackBits cannot hold more than " +
                              std::to_string(kMaxTracks));
  }

  Sequence seq;
  seq.offset = 0;
  seq.vma = 0;
  seq.ppqn = kPpqn;
  // IDENTIFICATION. AKAO's header carries a 16-bit id at 0x04, and an FF7 song's is its index in the
  // soundtrack (101 The Prelude reads 96). This wrote 0, and the exported PSF's driver then initialised
  // and never ran the sequence -- measured with psf_spu_trace: 245 register writes and 2 KEYON against a
  // known-good FF7 export's 2486 writes and 188 KEYON, with no voice ever going active. 0 is not a song
  // index, so it is not a plausible id; the converter now takes the id from the source song's own
  // identity instead of inventing a zero.
  seq.id = static_cast<std::uint16_t>(options.songId);
  seq.trackBits = (1u << song.tracks.size()) - 1u;
  // ---- THE REVERB PRESET, DERIVED RATHER THAN PASSED THROUGH (the fix FF4 already carries) ------------
  //
  // WHAT THIS REPLACED: `seq.reverbType = clamp(options.reverbType)`, a straight pass-through -- which the
  // shell fed 7, and `reverbPresetForType` rejects 7 (and 0), so an imported FF5 song played with NO reverb
  // at all while the cartridge has echo on. FF4's converter fixed exactly this by choosing the preset from
  // the song's own echo delay through the shared PSX preset table.
  //
  // WHY THE DELAY IS READ FROM THE SNAPSHOT AND NOT ASSUMED. FF5 IS snapshot-based (docs/44 section 1), so
  // the DSP block at `0x10100` is the same oracle the echo VOLUME already comes from below: `$7D` is EDL, the
  // echo delay-line length in 16 ms units, so the delay in ms is `EDL * 16`. The corpus measured 0x05 for
  // every template -- 80 ms -- but the field is READ rather than hardcoded, so a song that differs converts
  // correctly and the diagnostic prints the value it actually used.
  //
  // AND THE ECHO IS DELIBERATELY *NOT* FORWARDED. The user's instruction is explicit: "Try to avoid the echo
  // settings as they sound way too feedback-y. We will fix that later." So the PSX side receives a preset
  // TYPE and a DEPTH and nothing else -- NOT FF5's feedback (`$0D` EFB), FIR filter (`$0F` FIR0..7), echo
  // buffer address (`$6D` ESA) or write flags, all of which stay behind on the FF5 side. The named list for
  // "later" is: EFB (feedback), FIR0..7 (the filter tap set), ESA (the ring address) and the EON routing,
  // which is per-track and cannot be expressed by the PSX header anyway.
  if (options.deriveReverbFromEcho) {
    double echoDelayMs = 80.0;  // the corpus's own value, used only when the DSP block is absent
    if (options.echoDelayMs > 0.0) {
      echoDelayMs = options.echoDelayMs;  // an explicit override wins, e.g. from a caller that measured it
    }
    const PsxReverbChoice echo = psxReverbFromEchoDelay(0, echoDelayMs);
    seq.reverbType = static_cast<std::uint16_t>(echo.reverbType);
    char line[512];
    std::snprintf(line, sizeof(line),
                  "reverb header: type %u '%s' chosen from FF5's own echo state (docs/44 section 11.21); the "
                  "echo delay used is %.1f ms and the preset's extent is %.1f ms. FF5's EFB feedback, FIR0..7 "
                  "filter, ESA ring address and EON routing are NOT forwarded (the user's own instruction: the "
                  "echo settings are too feedback-y, to be revisited later)",
                  seq.reverbType, echo.presetName, echoDelayMs, echo.presetLongestPathMs);
    seq.diagnostics.push_back(line);
  } else {
    seq.reverbType = static_cast<std::uint16_t>(std::clamp(options.reverbType, 0, 65535));
  }
  seq.tracks.resize(song.tracks.size());

  Tally tally;

  for (std::size_t t = 0; t < song.tracks.size(); ++t) {
    const Ff5Track& source = song.tracks[t];
    Build build;
    build.instruments = &song.instruments;   // so $EA can emit the instrument's own envelope from $1AC0
    build.ff7 = &seq.tracks[t];
    build.octave = kFf5OctaveStartDefault;
    build.currentBpm = ff5BpmForTempoOperand(song.tempoOperand > 0 ? song.tempoOperand : kFf5TempoDefaultOperand);

    // ---- the meter and tempo prologue, on the first track only -------------------------------
    // FF5's driver has no time-signature command, and tools that identify a sequence as AKAO look
    // for 0xFD/0xFE near the tempo; without the pair a converted file renders but is not recognised.
    //
    // THE HEAD TEMPO IS UNCONDITIONAL, and that is a fix rather than a simplification. It used to be
    // gated on `!songHasTempoCommand` -- "if the song issues an `$F3`, let that supply the tempo" --
    // and that gate produced sequences with NO TEMPO AT ALL: three songs carry a tick-0 `$F3` the
    // decoder sees, and their merge walk stops on an unresolved jump before reaching it, so the gate
    // suppressed the prologue and the command that was to replace it never ran. Measured before this
    // change: songs 31 "Music Box", 38 "Critter Tripper Fritter!" and 42 "Waltz Suomi" emitted zero
    // 0xE8 events. A later `$F3` is still emitted by the walk; a tick-0 one is a duplicate of this.
    if (t == 0) {
      build.pushRaw(0xFD, Category::Meter, "TimeSignature", {48, 4});
      build.pushRaw(0xFE, Category::Meter, "Measure", {1, 0});

      // ---- THE DEFAULT ENVELOPE, UNCONDITIONALLY, FOR THE SAME REASON THE TEMPO IS UNCONDITIONAL --------
      //
      // MEASURED, and it is the defect this fixes: under the corrected jump resolution "The Battle" emits NO
      // ENVELOPE COMMANDS AT ALL, where it used to emit five decay/sustain and four sustain-rate. The reason is
      // exact -- ITS ENTIRE ADSR FAMILY LIVED IN THE PART OF THE WALK THAT WAS READING A WAVETABLE -- and it
      // exposes a deeper fault: THE ENVELOPE PATH DEPENDED ON WHICH BYTES THE WALK HAPPENED TO REACH.
      //
      // FF5's HARDWARE ALWAYS HAS AN ENVELOPE. The driver's per-patch table at ARAM $1A80 holds ADSR1 = $FF,
      // ADSR2 = $E0 -- "instant attack, full sustain, no decay", docs/44 -- IDENTICAL IN ALL 67 SONGS, and it
      // is what an instrument plays when the sequence does not name every field. So a converted song must open
      // with it whether or not its stream mentions ADSR at all; leaving it out hands the voice whatever the
      // synthesiser happens to hold, which is precisely the class of bug this whole file has been chasing.
      //
      // THROUGH THE CONVERSION TABLES it is attack 0 (S-DSP AR 15, instant), decay 8 (DR 7), sustain level 15
      // (SL 7, full volume) and sustain rate 127 (SR 0, hold). A later `$EB`..`$EF` in the walk still emits its
      // own converted command and overrides this, exactly as a later `$F3` overrides the head tempo.
      build.pushRaw(0xAD, Category::Control, "AdsrAttackRate", {0});
      build.pushRaw(0xB0, Category::Control, "AdsrDecaySustain", {8, 15});
      build.pushRaw(0xB1, Category::Control, "AdsrSustainRate", {127});
      build.decay = 8;
      build.sustain = 15;
      tally.bump("the FF5 default envelope emitted at tick 0, so the envelope never depends on the walk");
      {
        // THE SONG'S OWN TEMPO. The decoder resolves it from `$F3` when the stream carries one and
        // from the game's own song state (`dp $7D`) otherwise, so by the time it reaches here the
        // operand is per-song in 66 of 67 cases. The corpus default is now the LAST resort -- for a
        // song whose `dp $7D` holds the driver's reset value AND whose stream issues no `$F3` -- and
        // the tally says which of the three happened rather than hiding it.
        //
        // WHAT THIS FIXED, measured: the operand used to be `song.tempoOperand > 0 ? ... : default`,
        // and since only 19 of 67 ROM songs yield an `$F3`, 48 songs converted at ONE tempo --
        // 141.06 BPM, the default operand 130 -- whatever the cartridge did. That is the reported
        // "tempo is inconsistent", and the numbers are in the census this change was made from.
        const bool fromSequence = song.tempoFromSequence;
        const bool fromSongState = !fromSequence && song.tempoFromSongState;
        const bool recovered = song.tempoOperand > 0;
        const int operand = recovered ? song.tempoOperand : kFf5TempoDefaultOperand;
        const std::string recoveredOperandNote =
            "operand " + std::to_string(operand) + " = " +
            std::to_string(static_cast<long long>(ff5BpmForTempoOperand(operand))) + " BPM";
        const std::uint16_t period = ff5PeriodForTempoOperand(operand);
        build.pushRaw(0xE8, Category::Tempo, "Tempo",
                      {static_cast<std::uint8_t>(period & 0xFF),
                       static_cast<std::uint8_t>(period >> 8)});
        if (fromSequence) {
          // `Tally::bump` takes a literal, so the cases stay literals and the numbers go beside them
          // rather than being concatenated into a sentence -- which is also why this is not one string.
          tally.bump("tempo from the song's own $F3 operand");
          tally.bump(recoveredOperandNote.c_str());
        } else if (fromSongState) {
          tally.bump("tempo from the game's song state (dp $7D); this song issues no $F3");
          tally.bump(recoveredOperandNote.c_str());
        } else {
          tally.bump("no $F3 and no usable dp $7D: the corpus-default operand is a CHOICE RATHER "
                     "THAN A RECOVERY, and FF5's own tempo for this song is not in the snapshot");
          tally.bump(recoveredOperandNote.c_str());
        }
      }
    if (options.reverbDepth >= 0) {
      build.pushRaw(0xC2, Category::Control, "ReverbOn", {});
      if (t == 0) {
        build.pushRaw(0xEA, Category::Control, "ReverbDepth",
                      {static_cast<std::uint8_t>(options.reverbDepth & 0xFF),
                       static_cast<std::uint8_t>((options.reverbDepth >> 8) & 0xFF)});
      }
    }
    }

    // ---- the track's STARTING INSTRUMENT, on every track --------------------------------------
    //
    // THE DEFECT THIS FIXES: "when I click Replace all samples are sfx1". Most FF5 tracks never issue a
    // ProgramChange of their own -- MEASURED, "104 Hurry! Hurry!" carries `$EA` only in its two percussion
    // tracks (25 and 6 of them, because a drum track changes sample per hit), leaving SIX tracks with none.
    // A track with no ProgramChange keeps the FF7 driver's initial program, which is 0, and slot 0 is the
    // resident SOUND-EFFECT sample the library names `sfx1`. So six of eight tracks played an effect at the
    // bank's first instrument, and every row read `sfx1`.
    //
    // WHERE THE INSTRUMENT ACTUALLY IS. The driver keeps a per-track instrument in its own zero page, and
    // the decoder now reads it at `dp $5C + 2t + 1` (see `Ff5Track::srcnDp` for the layout and the 544-track
    // measurement that identifies the field). This writes it as the track's FIRST program, which is what the
    // hardware does -- the driver starts the track on the instrument already in its state.
    //
    // A TRACK THAT SETS ITS OWN INSTRUMENT AT TICK 0 KEEPS IT: no prologue is written, so the stream's own
    // `$EA` is not duplicated and the song's data wins wherever it speaks. That is the same shape as the head
    // tempo above, and for the same reason -- a prologue that overrode a command the song actually issues
    // would be inventing an instrument rather than recovering one.
    {
      bool setsOwnAtTickZero = false;
      int firstProgramChange = -1;
      for (const Ff5Event& ev : source.events) {
        if (ev.opcode != 0xEA || ev.operandBytes < 1) continue;
        setsOwnAtTickZero = (ev.tick == 0);
        firstProgramChange = static_cast<int>(ev.raw[0]);
        break;  // only the FIRST $\EA$ matters: it is what the track starts on
      }
      if (!setsOwnAtTickZero) {
        // ---- THE TRACK'S OWN FIRST $EA WINS OVER `srcnDp` (2026-11-11, measured) --------------------
        //
        // MEASURED on Musica Machina (spcplay `-s 4` vs our render): our channel 4 was 8.9 semitones sharp
        // and playing the wrong instrument for the first 384 ticks. The cause was this prologue: the track's
        // stream begins `$EA 3` at tick 384, but the converter wrote `srcnDp` -- 33 for that track -- at
        // tick 0, so a completely different sample played until the first real $EA. The driver's own
        // zero-page cell is stale for a track that sets its instrument later; the first $EA is the fact.
        const int rawProgram = firstProgramChange >= 0 ? firstProgramChange : static_cast<int>(source.srcnDp);
        int program = rawProgram;
        tally.bump(firstProgramChange >= 0
                       ? "a track whose first $EA is after tick 0 starts on THAT program (measured: srcnDp "
                         "is stale there)"
                       : "a track with no $EA at all starts from the driver's per-track instrument (dp $5C+2t+1)");
        if (!options.useSampleIdsAsPrograms) {
          const auto it = options.instrumentMapping.find(program);
          if (it != options.instrumentMapping.end()) program = it->second;
        }
        build.pushRaw(0xA1, Category::Control, "ProgramChange",
                      {static_cast<std::uint8_t>(program & 0xFF)});
        tally.bump("a track with no tick-0 $EA starts from the driver's per-track instrument (dp $5C+2t+1)");

        // ---- AND ITS ENVELOPE, THE SAME WAY THE $EA PATH DOES IT --------------------------------
        //
        // MEASURED GAP THIS CLOSES. Of the eight tracks of "The Battle", 4, 6 and 7 issue NO $EA AT ALL -- the
        // song's only selections are programs 32, 33, 38 and 39, on tracks 0 to 3 and 5 -- so the per-instrument
        // envelope added to the $EA handler never fires for them and they play on whatever the synthesiser holds.
        // This is the other place the instrument is chosen, so it is the other place its envelope belongs.
        //
        // The slot index is `rawProgram - 32` for the same reason as in the $EA path -- FF5's sample slots are 32
        // to 41 and $1AC0 holds ten entries in that order, and when `firstProgramChange` won over a stale
        // `srcnDp` (e.g. Musica Machina track 3: first $EA is 3, stale srcnDp is 33), the envelope must match the
        // chosen instrument (`rawProgram`), not the stale zero-page byte.
        if (build.instruments != nullptr && rawProgram >= 32) {
          const std::size_t slot = static_cast<std::size_t>(rawProgram - 32);
          if (slot < build.instruments->slotAdsr.size()) {
            const auto& e = build.instruments->slotAdsr[slot];
            if (e[0] != 0 || e[1] != 0) {
              const std::uint8_t ar = static_cast<std::uint8_t>((e[0] >> 4) & 0x0F);
              const std::uint8_t dr = static_cast<std::uint8_t>(e[0] & 0x07);
              const std::uint8_t sl = static_cast<std::uint8_t>((e[1] >> 5) & 0x07);
              const std::uint8_t sr = static_cast<std::uint8_t>(e[1] & 0x1F);
              build.pushRaw(0xAD, Category::Control, "AdsrAttack", {kFf5AttackRateToFf7[ar]});
              build.pushRaw(0xB0, Category::Control, "AdsrDecaySustain",
                            {kFf5DecayRateToFf7[dr], static_cast<std::uint8_t>((sl * 2) + 1)});
              build.pushRaw(0xBB, Category::Control, "AdsrSustainMode",
                            {sr == 0 ? kFf5SustainModeHold : kFf5SustainModeDecrease});
              build.pushRaw(0xB1, Category::Control, "AdsrSustainRate", {kFf5SustainRateToFf7[sr]});
              tally.bump("a track's tick-0 instrument also emits ITS OWN envelope from $1AC0, converted");
            }
          }
        }
      }
    }

    // ---- the merge walk ----------------------------------------------------------------------
    // `events` holds COMMANDS ONLY and `notes` holds note/rest/hold bytes; both are in stream order
    // with non-decreasing ticks. A command inherits the tick of the note boundary it sits at, so at
    // equal ticks it was read FIRST — which is why commands win the tie here.
    std::size_t ei = 0;
    std::size_t ni = 0;

    // ---- START A LOOPING TRACK AT ITS LOOP POINT, NOT AT THE SNAPSHOT'S ENTRY -----------------
    //
    // THE DEFECT THIS FIXES, measured against the cartridge. A `.spc` snapshot's `dp $0C` holds the driver's
    // CURRENT POSITIONS, so the decoder begins each track MID-PASS. Two rounds of hardware measurement pin this
    // down: watching all eight track pointers for 150 s, every one reaches DEEPER than where the decode starts --
    // slot 6 down to $1F48 when the decode starts at $20C6, slot 5 to $1EE0 against $1FFE, and so on for seven of
    // eight tracks, with every floor SETTLED so these are not bounds still falling. And the loop-back `$FA`
    // destination cannot reach down there either: it lands ABOVE the decode's own entry in all eight cases
    // ($1C4A against $1C27, $20CB against $20C6), because it is a point inside the fragment the walk covered.
    //
    // SO THE SNAPSHOT DOES NOT CONTAIN THE TRACK'S OPENING, and the bytes the decode DOES have, before the loop
    // point, are the TAIL OF A PASS THE GAME WAS ALREADY IN. Emitting them first plays that tail as if it were
    // the beginning -- which is exactly the report this work exists for: "the glockenspiel intro has the
    // percussion and bass playing when they should be waiting". The percussion is not entering early; its track
    // is being played from a point the cartridge never plays from.
    //
    // WHAT THIS DOES: drops everything before the loop point and lets the emitted track begin there. The loop
    // point is a real cycle boundary -- it is where the walk came BACK to -- so starting there is musically the
    // steady-state loop, which is what a looping song is. The opening the cartridge plays cannot be recovered
    // from a snapshot at all and would need the ROM's song table; this change does not pretend otherwise. What it
    // removes is the WRONG opening.
    //
    // THE CLOCK NEEDS NO FIXING, which is why this is a two-line change rather than a rebase: the merge walk
    // below advances `build.tick` by each note's DURATION, never by an absolute tick, so skipping the early
    // entries makes the first emitted event land at tick 0 on its own.
    // ---- A LOOPING TRACK IS *NOT* TRIMMED HERE, AND THE FIX WAS TRIED AND REVERTED ------------------
    //
    // The reasoning is sound and the measurements behind it stand: a `.spc` snapshot's `dp $0C` holds the
    // driver's CURRENT POSITIONS, so the decode begins each track mid-pass, and hardware measurement over 150 s
    // shows every track pointer reaching DEEPER than that entry -- slot 6 to $1F48 against a $20C6 entry, slot 5
    // to $1EE0 against $1FFE, seven of eight tracks, with every floor settled. So the bytes before the loop are
    // the TAIL of a pass, and playing them first is the wrong intro the user reports.
    //
    // BUT `loopTick` IS NOT THE LOOP POINT. The obvious fix -- drop every note with `tick < source.loopTick` --
    // was implemented and measured, and it dropped 119 OF 119 NOTES ON TRACK 0, 163 OF 163 ON TRACK 4, AND EVERY
    // NOTE ON EVERY TRACK: 0 notes in the whole emitted sequence. THE CAUSE IS THAT `loopTick` HOLDS THE TRACK'S
    // TOTAL LENGTH (4312 ticks for tracks 0-3, 4224 for 4-6), not the tick of the loop. The inconsistency was
    // visible in round 47 -- `loopAddress` sits 33 bytes in while `loopTick` is the whole track -- and I read it,
    // recorded it, and then trusted the field anyway.
    //
    // WHAT IS ACTUALLY KNOWN: `loopAddress`, the ADDRESS the walk returned to. The TICK of that address is NOT
    // stored anywhere, so the trim needs a search for the tick at which the walk first reached `loopAddress` --
    // the address list is ordered, so that is a lookup rather than a guess. That is the change to make next; it
    // is not this one, and it must be verified by note count and by the emitted byte range, because `ctest` was
    // 66 of 66 with every track silent. A SUITE THAT PASSES OVER AN EMPTY SEQUENCE IS NOT EVIDENCE.
    // ---- START A LOOPING TRACK AT ITS LOOP POINT, NOT AT THE SNAPSHOT'S ENTRY -----------------
    //
    // THE DEFECT, MEASURED AGAINST THE CARTRIDGE. Every track of the corpus ends its decode at a backward `$FA`,
    // and the decoder stops there -- "one pass plus a loop point" -- so the emitted track runs from the SNAPSHOT'S
    // MID-PLAY POSITION to the wrap. Hardware measurement over 150 s shows every track pointer reaching hundreds
    // of bytes BELOW that entry (slot 6 to $1F48 against a $20C6 entry), because the cartridge keeps looping and
    // therefore plays the whole loop body, of which the decoder has only the tail. Reading the two regions out of
    // the snapshot confirms both are real sequence data, so this is not a mis-read: THE EMITTED TRACK IS A
    // FRAGMENT, and the user hears it as "the sequences are jumbled and all over the place".
    //
    // AN EARLIER ATTEMPT AT THIS WAS REVERTED, AND THE REASON IT FAILED IS NOW KNOWN. It dropped every note with
    // `tick < source.loopTick` and silenced the entire sequence -- 119 of 119 notes on track 0 -- because
    // `loopTick` IS NOT THE LOOP POINT. The decoder sets it at the moment of the wrap, so it is the tick at the
    // END of the loop body, not the start; trimming before it trims everything. THE START IS `loopAddress`, and
    // its tick has to be found rather than read: the walk visited that address twice, once on its first pass and
    // once at the wrap, and the FIRST visit is the one that matters.
    //
    // AND THAT IS COMPUTABLE NOW, which it was not before: `Ff5Note` records its own `address` (added this
    // session), so the earliest event or note sitting at `loopAddress` gives the tick directly.
    //
    // THE COMMANDS ARE KEPT WHILE THE NOTES ARE DROPPED, which is also learned from the failed attempt: its first
    // version dropped both and `ff5_convert` caught it immediately -- "slot 32 -> program 47" went from one
    // occurrence to none -- because the pre-loop bytes carry the state the loop runs under (program, octave,
    // volume, ADSR, transpose). A loop body is not self-contained.
    std::int32_t loopStartTick = -1;
    if (source.loopsForever && source.loopAddress != 0) {
      for (const auto& ev : source.events) {
        if (ev.address == source.loopAddress) {
          loopStartTick = ev.tick;
          break;
        }
      }
      for (const auto& n : source.notes) {
        if (n.address == source.loopAddress && (loopStartTick < 0 || n.tick < loopStartTick)) {
          loopStartTick = n.tick;
        }
      }
      // ---- THE TRIM IS CONDITIONAL, AND THE CONDITION IS MEASURED (docs/44 section 11.12) ---------------
      //
      // Dropping every pre-loop note cost 2,397 notes across the corpus, 110 of them in `111 Tenderness in
      // the Air`. The content test above shows most of that material is the song's OPENING (material the loop
      // body never plays), while 35-25 tracks carry a genuine pass tail. So the drop is applied only when the
      // test says TAIL, and the notes are kept when it says OPENING or when the pre-loop is too short to tell
      // (the harmless direction -- see `ff5PreLoopIsPassTail` for why the asymmetry is deliberate).
      if (loopStartTick > 0) {
        std::size_t before = 0;
        while (before < source.notes.size() && source.notes[before].tick < loopStartTick) ++before;
        if (before > 0) {
          const std::span<const Ff5Note> preLoop(source.notes.data(), before);
          const std::span<const Ff5Note> body(source.notes.data() + before, source.notes.size() - before);
          if (options.trimPreLoopPassTails && ff5PreLoopIsPassTail(preLoop, body)) {
            ni = before;
            tally.bump("a looping track's pre-loop notes ARE a contiguous run of the loop body: dropped as the "
                       "tail of a pass the snapshot caught mid-way (docs/44 section 11.12)");
          } else if (ff5PreLoopIsPassTail(preLoop, body)) {
            // THE TAIL IS KEPT, AND THAT IS THE FIX. Dropping it deleted this track's opening notes while the
            // ticks of what survived stayed absolute, which moved the whole track later: MEASURED on
            // `116 Harvest` tracks 1/2/3 (tick 0 -> 752/1120/1104) and `101 Ahead on our Way` track 1 (0 ->
            // 144). See `Ff5ConvertOptions::trimPreLoopPassTails` for the whole measurement. Keeping it plays
            // a fragment of a pass first, which is what the cartridge was actually playing at that instant,
            // and it keeps the track in sync -- the right trade.
            tally.bump("a looping track's pre-loop notes ARE a run of the loop body: KEPT, because dropping "
                       "them moves the whole track later and desyncs it (see trimPreLoopPassTails)");
          } else {
            tally.bump("a looping track's pre-loop notes are NOT in the loop body: kept as the song's opening "
                       "(docs/44 section 11.12)");
          }
        }
      }
    }

    // ---- THE FF7 LOOP, WHICH WAS NOT BEING EMITTED AT ALL FOR THESE TRACKS --------------------
    //
    // MEASURED (`scratch/ff5/ab/probe_track_loops.cpp`, all 67 snapshots): the cartridge loops **340** tracks,
    // and the converted sequences carried a `0xC8` on only **249** of them -- **91 tracks across 27 songs**
    // came out with NO loop at all, every track of "Tenderness in the Air", "Reminiscence", "My Home, Sweet
    // Home" and "The Land Unknown" among them. That is the user's "looped sequences not looping", and
    // `psfinfo --loops` reads the same difference in the emitted file ("[1/8 loop]" where the FF7 reference
    // songs read "[14/14 loop]").
    //
    // THE CAUSE: only the source's own `$F0` command emitted a `0xC8`. A track that loops by the DRIVER's own
    // means -- a backward `$FA`/`$F9` jump, which is what the decoder records as `loopsForever` +
    // `loopAddress` -- was trimmed to one pass and closed with `0xA0 End`, so it played its body once and
    // stopped while the song looped around it.
    //
    // SO THE LOOP IS EMITTED FROM THE DECODER'S OWN ANSWER: `0xC8 LoopStart` at the tick the cartridge returns
    // to, and `0xCA LoopAgain` (the driver's for-ever back-edge; `akao_seq.cpp` case 0xCA) instead of `End`.
    // The pre-loop COMMANDS stay where they are -- they carry the state the loop runs under -- and the
    // pre-loop NOTES were already dropped by the trim above.
    // ---- WHEN THE SOURCE ALREADY CARRIES THE LOOP, THE FALLBACK MUST NOT ADD A SECOND ONE ----------------
    //
    // THE USER'S FLUTE REPORT: "The flute gets stuck in a loop (while the ending does loop and fade out, the
    // flute plays different notes than it currently is)." On `218 The Silent Beyond` the flute is track 0,
    // and its stream ends `$F0 07` at tick 3840 followed by seven `$F1`s -- a COUNTED loop that terminates,
    // after which the track's code runs out and the track stops. The converter emitted the counted loop as
    // `0xC8`/`0xC9` AND, because the decoder also reports `loopsForever` (its walk wrapped on that `$F1`),
    // a second `0xC8` at the same tick closed by `0xCA LoopAgain`. MEASURED through `akseq_track`: track 0
    // came out `LoopStart(3840), LoopStart(3840), LoopUntil(3864), LoopAgain(3984)` -- so the flute repeated a
    // 24-tick fragment FOR EVER, over the string ending the song actually loops at (the transport's loop is
    // 12480..17840).
    //
    // THE TEST IS THE TICK, AND IT HAS TO BE, because "the source has an `$F0` somewhere" is not enough:
    // `107 The Battle` track 0 carries an `$F0` at 3840 but its wrap is an `$FA Goto` back to tick 472, so
    // that track's for-ever loop IS the driver's and must keep the fallback. What distinguishes them is
    // whether an `$F0` sits exactly at the tick the cartridge returns to: 3840 == 3840 on Silent Beyond,
    // 3840 != 472 on The Battle.
    bool sourceCarriesTheWrap = false;
    bool driverJumpClosesThePass = false;
    for (const auto& ev : source.events) {
      if (ev.opcode == 0xF0 && ev.tick == loopStartTick) sourceCarriesTheWrap = true;
      // THE JUMP THAT ENDED THE WALK, if the walk ended on one. A `$FA`/`$F9` back-edge is the driver's
      // own wrap and needs the 0xCA fallback even when a counted `$F0` happens to sit at the same tick --
      // MEASURED on `108 Victory's Fanfare` track 4 (the snares), whose `$F0` at tick 456 is a counted
      // three-pass figure while its real wrap is the `$FA` at tick 648 back to 456. The old test saw the
      // `$F0` at the loop tick and concluded the source already carried the wrap, so the snare played ONE
      // pass -- the user's "the snare line plays once but isn't repeating".
      //
      // The Silent Beyond flute case that test was written for has NO jump at the end: its wrap was the
      // counted loop's `$F1`, and the walk's next `$FA` sits 1,152 ticks PAST the model's end, unvisited.
      // So the discriminator is an exact tick match with `source.endTick`, not "a jump exists".
      if ((ev.opcode == 0xFA || ev.opcode == 0xF9) && ev.tick == source.endTick) {
        driverJumpClosesThePass = true;
      }
    }
    const bool driverWrapNeedsFallback = source.loopsForever && source.loopAddress != 0 &&
                                         (!sourceCarriesTheWrap || driverJumpClosesThePass);
    bool loopStartEmitted = !driverWrapNeedsFallback;

    while (ei < source.events.size() || ni < source.notes.size()) {
      if (!loopStartEmitted && build.tick >= loopStartTick) {
        build.pushRaw(0xC8, Category::Loop, "LoopStart", {});
        loopStartEmitted = true;
      }
      const bool takeCommand =
          ei < source.events.size() &&
          (ni >= source.notes.size() || source.events[ei].tick <= source.notes[ni].tick);

      if (takeCommand) {
        const Ff5Event& ev = source.events[ei];
        // ---- THE OUTPUT CLOCK STOOD STILL ACROSS A TRACK'S HEADER, AND IT SWALLOWED EVERY MID-SONG TEMPO ----
        //
        // `build.tick` is the OUTPUT position and advances by note DURATIONS; an event's `tick` is the
        // decoder's ABSOLUTE source position. Those are the same number only once the first note has been
        // merged, and a track's commands before its first note were therefore all emitted at output tick 0.
        //
        // MEASURED, and this is the user's "tempos are off": on "111 Tenderness in the Air" the decoder finds
        // NINE `$F3` tempo commands at ticks 0, 48, 96, 144, 1680, 1728, 1776, 1824 and 1872, and the probe that
        // instruments this walk printed `walktick_before=0` for ALL NINE. The `$F3` handler skips a command at
        // tick 0 ("a tick-0 `$F3` is already the head tempo the prologue wrote", which is true of exactly one of
        // them), so EIGHT of the nine were silently dropped and the song played its whole length at its opening
        // tempo. The same mechanism drops any command in a header block, which is where FF5 puts them.
        //
        // THE FIX: a command's own tick is a FLOOR on the output position. `MAX` and not assignment, because the
        // note accumulator can legitimately be AHEAD of the next event's tick -- the trim below drops notes
        // before a loop point, and a rest is emitted without a note -- so moving the clock backwards would
        // duplicate the notes between the two positions. Moving it forwards is exactly "wait until the time the
        // source says this command happens".
        if (ev.tick > build.tick) build.tick = ev.tick;
        // NO `nextSounding` ARGUMENT ANY MORE. It existed to stand in for `$D6`'s missing length, and the
        // driver has a length: operand1 + 1, read out of `$FAC1` by the stepper at `$0AB8`. Passing the note's
        // duration as well would invite the next reader to use it again.
        emitFf5Command(build, ev, options, tally, song.profile);
        ++ei;
        // End: $F2 everywhere; $FC..$FF on FF5. SD2 ends only at $F2/$FE/$FF ($FC/$FD fall through).
        if (ev.opcode == 0xF2 ||
            (song.profile == AkaoV3Profile::Sd2 ? (ev.opcode == 0xFE || ev.opcode == 0xFF)
                                                : ev.opcode >= 0xFC)) {
          break;
        }
        continue;
      }

      const Ff5Note& note = source.notes[ni];
      Kind kind = Kind::Rest;
      if (note.cls == Ff5NoteClass::Note) {
        kind = Kind::Note;
      } else if (ff5ClassIsTie(note.cls)) {
        // A hold extends the note before it. With nothing sounding there is nothing to extend, so it
        // is emitted as a rest and counted rather than becoming a tie that extends nothing.
        if (build.haveSounding) {
          kind = Kind::Tie;
        } else {
          tally.bump("a hold with no preceding sounding note emitted as a rest");
        }
      }
      emitFf5NoteLike(build, static_cast<int>(note.duration), kind, note.key, tally);
      ++ni;
    }

    // ---- the tail ----------------------------------------------------------------------------
    // ---- AND EVERY `0xC8` THIS TRACK OPENED IS CLOSED, OR THE NESTING LEAKS --------------------------
    //
    // MEASURED (docs/44 section 11.4): 5 `0xC8 LoopStart`s across the corpus were left open at the track's
    // End. A leaked open is benign in today's reader -- it falls through to `End` -- but it is not a state a
    // converter should emit: the reader's loop stack is left holding an address, and any later close in the
    // same track silently spends it. So an open the source never closed is closed HERE, with `0xCA LoopAgain`,
    // which is what an FF5 `$F0` with no `$F1` means: the driver returns to the loop's start for ever.
    // AND A LOOP THAT OPENS AND CLOSES AT THE SAME TICK EXPRESSES NOTHING, so it is not emitted at all.
    //
    // Such a pair appeared on `218 The Silent Beyond` track 3 once the revisit cap learned to close a counted
    // loop it cannot finish: the cap closes the inner loop and resumes, the OUTER loop is then closed at the
    // track's end `0xCA`, and because the resume happened at the same tick the two events land adjacent --
    // `0xC8` at 480, `0xCA` at 480. MEASURED through `tools/ff5/diagnostics/ff5_export_1to1.py`: that pair was
    // the one thing the export did not round-trip (the import's track 3 ends at tick 480, the re-decoded export
    // at 288, so a 1:1 check that had been green went DIVERGENT). An empty loop plays nothing, so removing it
    // costs no music and is what the source means -- the `$F0` body was never re-entered.
    bool closedAnOpenLoop = false;
    while (!build.loopCounts.empty()) {
      build.loopCounts.pop_back();
      build.pushRaw(0xCA, Category::Loop, "LoopAgain", {});
      closedAnOpenLoop = true;
      tally.bump("a $F0 with no matching $F1 closed with 0xCA LoopAgain at the track's end");
    }
    // A `$D6` AT THE END OF A TRACK HAS NO FOLLOWING NOTE-LIKE EVENT TO DECIDE IT, so it is a pitch slide,
    // exactly as it would be before an attack. Flushed before the End so the glide still happens.
    flushPendingSlides(build);
    // AN OPEN SLUR IS CLOSED HERE TOO, for the same reason the loops are: an unclosed `0xCC` is a state this
    // converter invented and the reader would carry past the track's own End, so the span is finished before
    // whatever terminates the track.
    if (build.slurOpen) {
      build.pushRaw(0xCD, Category::Control, "SlurOff", {});
      build.slurOpen = false;
      tally.bump("a slur still open at the track's end was closed with 0xCD SlurOff");
    }
    // AND A LOOP THAT OPENS AND CLOSES AT THE SAME TICK EXPRESSES NOTHING, so it is not emitted at all.
    //
    // Such a pair appeared on `218 The Silent Beyond` track 3 once the revisit cap learned to close a counted
    // loop it cannot finish: the cap closes the inner loop and resumes, the OUTER loop is then closed at the
    // track's end with `0xCA`, and because the resume happened at the same tick the two events land adjacent --
    // `0xC8` at 480, `0xCA` at 480. MEASURED through `tools/ff5/diagnostics/ff5_export_1to1.py`: that pair was
    // the one thing the export did not round-trip (the import's track 3 ends at tick 480, the re-decoded export
    // at 288, so a 1:1 check that had been green went DIVERGENT). An empty loop plays nothing, so removing it
    // costs no music and is what the source means -- that `$F0` body was never re-entered.
    if (build.ff7 != nullptr && build.ff7->events.size() >= 2) {
      auto& ev = build.ff7->events;
      for (std::size_t i = 0; i + 1 < ev.size();) {
        if (ev[i].opcode == 0xC8 && ev[i + 1].opcode == 0xCA && ev[i].tick == ev[i + 1].tick) {
          ev.erase(ev.begin() + static_cast<std::ptrdiff_t>(i),
                   ev.begin() + static_cast<std::ptrdiff_t>(i + 2));
          tally.bump("an empty loop (0xC8 and 0xCA at one tick) dropped, because it plays nothing");
          continue;
        }
        ++i;
      }
    }
    if (driverWrapNeedsFallback && loopStartEmitted) {
      // A TRACK THAT LOOPS FOR EVER IS CLOSED WITH THE BACK-EDGE, NOT WITH `End`. The driver's `0xCA`
      // LoopAgain returns to the enclosing `0xC8` for ever, which is the FF5 behaviour being reproduced; an
      // `End` after it would be unreachable bytes, and the FF7 reference corpus terminates its looping tracks
      // at a loop point rather than at `End` (`psfinfo --disasm`: "termination: 13 at a loop point").
      //
      // AND ONLY WHEN THE FALLBACK CARRIED IT. This used to fire on `loopStartEmitted` alone, which is also
      // true when the source's own `$F0` supplied the loop -- so a track with a COUNTED loop got a for-ever
      // back-edge appended to it. That is the flute's report; see the note above `sourceCarriesTheWrap`.
      build.pushRaw(0xCA, Category::Loop, "LoopAgain", {});
      tally.bump("a track that loops for ever is emitted with 0xC8 LoopStart / 0xCA LoopAgain");
    } else if (build.ff7->events.empty() || build.ff7->events.back().opcode != 0xA0) {
      // AN `End` AFTER A `0xCA` IS UNREACHABLE, AND THE EXPORT DROPS IT -- but this branch is only reached
      // when the last event is NOT a back-edge, because the empty-loop cleanup above removes a `0xC8`/`0xCA`
      // pair that lands on one tick. MEASURED through `tools/ff5/diagnostics/ff5_export_1to1.py` on
      // `218 The Silent Beyond`: while that degenerate pair was still emitted, track 3's `End` sat behind a
      // `0xCA` at the same tick, the re-decoded export stopped at tick 288 against the import's 480, and a 1:1
      // check that had been green went DIVERGENT.
      build.pushRaw(0xA0, Category::End, "End", {});
    }
    build.ff7->endTick = build.tick;

    // Track truncation is READ from the decoder, never inferred. 96 tracks stop on an unresolved
    // jump and 102 loop forever across the corpus, so a complete walk is the exception.
    if (source.stoppedOnUnresolvedJump) {
      tally.bump("a track stopped on an unresolved jump and its tail is NOT converted");
    }
    if (source.loopsForever) tally.bump("a track loops for ever and is emitted as one pass");
    if (source.budgetExhausted) tally.bump("a track hit the event budget");
    build.haveSounding = false;
  }

  const base::Result<bool> laid = layOutSequence(seq);
  if (!laid.ok()) return fail<Sequence>(laid.error.code, laid.error.detail, laid.error.offset);

  seq.noteCount = 0;
  for (const Track& track : seq.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note) ++seq.noteCount;
    }
  }

  seq.diagnostics.push_back(
      "FF5 -> FF7: note lengths are decomposed exactly (FF5's four lengths FF7 lacks are each the "
      "sum of two FF7 lengths), so the tick timeline is preserved with no rounding");
  // ---- THE "FACTOR OF ABOUT FOUR" IS NOW CONFIRMED BY TWO INDEPENDENT ROUTES --------------------------
  //
  // The diagnostic below has always admitted this constant is unresolved. It is now measured, and the two
  // measurements share no method:
  //
  //   1. THE CARTRIDGE'S NOTE GRID, from a Mesen trace of the source .spc: onsets land on a 20-frame grid,
  //      333 ms, with 40-frame gaps exactly twice that. (docs/48 section 4b-i explains why only the SLOW notes
  //      were detectable -- the MCP answers about eighty times a second against sixty frames a second, so
  //      finer notes fall between samples. THE UNDERCOUNT IS WHAT MAKES THIS READING USEFUL: the notes that
  //      survive are the ones spaced every FOURTH position, which is why the surviving grid is coarse by
  //      exactly the factor at issue.)
  //
  //   2. OUR OWN EXPORT, through the PSF SPU MCP, which returns a FRAME-STAMPED note log:
  //         tempo 184.462 BPM, 6.7765 ms/tick (ppqn 48)
  //         notes on a 12-tick grid = 81.3 ms
  //
  //          333 ms / 81.3 ms = 4.10
  //
  // SO THE MUSIC PLAYS ABOUT FOUR TIMES TOO FAST -- the objective's third defect, "sequences are jumbled and
  // all over the place", stated as a number instead of an impression. And the keys are NOT the problem on this
  // path: the export's frame-stamped log matches the cartridge instrument for instrument (33 -> 53, 36 -> 74,
  // 37 -> 69, 39 -> 50, 40 -> 77, 41 -> 69), so what is wrong is WHEN the notes happen, not WHICH they are.
  //
  // NOT SETTLED, and why this is a confirmation rather than a fix: WHICH SIDE OF THE LAW IS WRONG. Dividing by
  // four makes the fast songs sensible and the slow ones absurd -- the measured operand range across the corpus
  // is 18 to 250, and a law LINEAR in the operand cannot span that musically in either direction (18 -> 4.9 BPM
  // and 250 -> 68 at a quarter scale; 18 -> 78 and 250 -> 1085 at four times). Either the operands are not all
  // tempos, or the law is not linear, and telling those apart needs the cartridge to say what ONE song's true
  // tempo is -- the same measurement the timing half of defect 3 keeps waiting on.
  //
  // AND A CORRECTION TO THIS FILE'S OWN WORDING, since it is the kind of thing that gets quoted onward: the
  // constant is not "about four" in the sense of being vaguely known. It is 4.10, measured, twice.
  //
  seq.diagnostics.push_back(
      "tempo: the driver's SPC700 timer is taken as the music tick, which is VGMTrans's law. A division "
      "by FOUR was tried and TAKEN BACK OUT: its only evidence was a cartridge onset grid from a detector "
      "sampling the register file twice per frame, and the ratio it appeared to confirm was the very "
      "undercount I had assumed to explain that detector. With the division applied this song played at a "
      "quarter speed. THE SHAPE OF THE LAW REMAINS OPEN: it is linear in the operand, and the corpus "
      "reaches operand 18 at 19.5 BPM against operand 250 at 271.3 -- a range no single line spans");
  for (const auto& [what, count] : tally.counts) {
    seq.diagnostics.push_back(std::to_string(count) + " x " + what);
  }
  for (const std::string& d : song.diagnostics) seq.diagnostics.push_back("decoder: " + d);

  // THE S-DSP ECHO STATE, from what THIS path measured. `convertFf5SongToFf7` receives the decoded song,
  // not the `.spc` bytes -- the shipped import runs decode -> mapping modal -> convert -- so there is no
  // register block to read. The caller's own measurements in `options` are used where present (the shell
  // reads them with `ff5EchoStateFromSpc` and passes delay and depth), and the corpus figures fill the
  // rest. WHICH IS WHICH is stated in `source`: FF5 seals EDL at 5 = 80 ms in all 57 templates, EFB is
  // $64 (100) in 43 of 57, EVOL is $19 (25) in 25 of 57, and FIR set 0 (identity) is selected in 56 of 56
  // (docs/44 section 5.2.1); FLG bit 5 is clear in all 68 snapshots, so the echo is enabled.
  {
    akseq::codec::akao::SnesEchoState echo;
    echo.present = true;
    const double delayMs = options.echoDelayMs > 0.0 ? options.echoDelayMs : 80.0;
    echo.delay = static_cast<std::uint8_t>(std::clamp<long>(std::lround(delayMs / 16.0), 0L, 15L));
    echo.feedback = 0x64;
    echo.volume = options.reverbDepth >= 0
                      ? static_cast<std::uint8_t>(
                            std::clamp((options.reverbDepth * 127 + 5120) / 10240, 0, 127))
                      : static_cast<std::uint8_t>(0x19);
    echo.fir = {0x7F, 0, 0, 0, 0, 0, 0, 0};
    echo.routingMask = echoRoutingMaskFromTracks(seq);
    echo.enabled = true;
    echo.source =
        "FF5 converter: EDL/EVOL from the import's measured echo state; EFB/FIR corpus defaults "
        "(docs/44 5.2.1), because this path has no .spc register block";
    seq.snesEcho = echo;
  }

  return ok(std::move(seq));
}

base::Result<Sequence> decodeFf5SpcToFf7(std::span<const std::uint8_t> spcBytes,
                                          const Ff5ConvertOptions& options) {
  base::Result<Ff5Song> decoded = decodeFf5SpcSong(spcBytes);
  if (!decoded.ok()) {
    return fail<Sequence>(decoded.error.code, decoded.error.detail, decoded.error.offset);
  }
  Ff5ConvertOptions effective = options;
  // THE SONG-GLOBAL ECHO DECISION, taken once, from the snapshot's OWN DSP echo registers rather
  // than from a per-song table. FF5 seals its echo delay at 80 ms in all 57 templates and selects
  // FIR set 0 in all 56 non-silent ones, so the tone is fixed and only the amount and the routing
  // vary; the routing is per-track and cannot be expressed, which is why EON is not emitted.
  //
  // THE DERIVATION ITSELF IS `ff5EchoStateFromSpc`, shared with the shell, BECAUSE THIS FUNCTION IS NOT
  // THE ONE THE APP IMPORTS THROUGH. See the helper's comment in the header: the shipped path decodes and
  // converts separately (the mapping modal sits between them), so this copy of the logic never ran and the
  // FF5 import carried no reverb cue at all.
  const Ff5EchoState echo = ff5EchoStateFromSpc(spcBytes);
  if (echo.readable) {
    effective.echoDelayMs = echo.echoDelayMs;
    effective.reverbDepth = echo.reverbDepth;
  }
  base::Result<Sequence> converted = convertFf5SongToFf7(decoded.value, effective);
  if (!converted.ok()) return converted;
  // THE SONG'S OWN S-DSP ECHO STATE, from the snapshot's 128-byte register block at 0x10100. This path
  // HAS the snapshot, so unlike `convertFf5SongToFf7` it does not need the corpus fallbacks: EON $4D,
  // EVOL $2C/$3C (the louder signed half is the song's amount, the same rule `ff5EchoStateFromSpc` uses),
  // EDL $7D, EFB $0D, FIR $0F..$7F and FLG $6C are read through the one shared reader. When EON is empty
  // the routing falls back to the union of the song's own `$E2` commands.
  converted.value.snesEcho = chip::snesEchoStateFromDsp(
      spcBytes.subspan(kSpcDspOffset, kSpcDspSize), "FF5 snapshot DSP registers (docs/44 5.2)");
  if (converted.value.snesEcho.routingMask == 0) {
    converted.value.snesEcho.routingMask = echoRoutingMaskFromTracks(converted.value);
  }
  return converted;
}

Ff5EchoState ff5EchoStateFromSpc(std::span<const std::uint8_t> spcBytes) {
  Ff5EchoState out;
  if (spcBytes.size() < kSpcDspOffset + kSpcDspSize) return out;
  const std::uint8_t* dsp = spcBytes.data() + kSpcDspOffset;
  out.readable = true;
  out.eon = dsp[0x4D];
  out.evol = std::max(dsp[0x2C], dsp[0x3C]);  // EVOL_L/EVOL_R: the louder half is the song's amount
  out.edl = dsp[0x7D];
  out.echoDelayMs = static_cast<double>(out.edl) * 16.0;
  out.routed = (out.eon != 0) && (out.evol != 0);
  // FF5's EVOL is a 7-bit register; v1 scales FF4's 0..127 onto FF7's 0..10240. -1 means "emit no cue",
  // which is the honest answer when nothing is routed into the echo unit or the wet path is silent.
  out.reverbDepth = out.routed
                        ? static_cast<int>((static_cast<unsigned>(out.evol) * 10240u) / 127u)
                        : -1;
  return out;
}

}  // namespace akseq::codec::snes
