// Akao Sequencer — SNES AKAO Version 3 (Final Fantasy V) -> FF7 (AKAO VERSION_1_0) converter.
//
// The V3 twin of `akao_snes_v1.h`'s conversion half. It takes the decoder's `Ff5Song` and produces a
// `akseq::codec::akao::Sequence` that `akao::encode()` accepts with ZERO unclaimed bytes, so an FF5
// song plays and exports like an FF4 song.
//
// =============================================================================================
// EVERYTHING IN THIS FILE IS A CONSEQUENCE OF docs/44-ff5-snes-akao-reference.md OR OF THE FF5
// DRIVER'S OWN BYTES. Where it is neither, it says so and is tagged [?]/[C] at the point of use.
// =============================================================================================
//
// ---------------------------------------------------------------------------------------------
// 1. THE LENGTH DECOMPOSITION — PROVEN EXACT, AND NOT COPIED FROM FF4
// ---------------------------------------------------------------------------------------------
// FF7 packs the note length into the note opcode as `class*11 + lengthIndex` over ELEVEN lengths
// (`akao::deltaTimeTable()` = 192 96 48 24 12 6 3 32 16 8 4). FF5 has FIFTEEN
// (`$192F` = 192 144 96 64 72 48 32 36 24 16 12 8 6 4 3). FF5's set is a strict superset, and
// exactly FOUR of its values are absent from FF7 — 144, 64, 72 and 36 — each the exact sum of two
// FF7 lengths:
//
//     idx 1  144 = 96 + 48      idx 3   64 = 48 + 16
//     idx 4   72 = 48 + 24      idx 7   36 = 32 + 4
//
// So a note whose FF5 length FF7 cannot express is written as a note plus a TIE, and the clock
// advances by the FF5 length EXACTLY — never rounded, never padded. `ff5SplitNoteLength` is the one
// place that decision lives, and the test asserts exactness for all fifteen values **in FF5's index
// order** (the orderings differ, so a value-set argument is not a substitute for the assertion).
//
// A COINCIDENCE, STATED AS ONE: FF4's fifteen values are the same fifteen values in a different
// order (its (3,4) and (6,7) are swapped), so the four decompositions above coincide with v1's. That
// is a *result* of the two tables being permutations of each other, not a justification for copying
// v1's split — which is why the derivation is repeated here and asserted in this module's own test.
//
// ---------------------------------------------------------------------------------------------
// 2. THE HELD-NOTE CLASS — CONSUMED, NEVER RE-DECIDED
// ---------------------------------------------------------------------------------------------
// `noteIndex == 12` suppresses key-off for its voice and never re-keys it, so it extends the note
// before it: exactly what an FF7 TIE means. FF5's tie is *already* in the shape FF7 wants, because
// the driver loads its own duration for a tie (`$03FD MOV $3C+X,A` runs for every note byte, before
// the class split at `$0402`), so "extend the previous note by `table[myDurIndex]`" is the tie's
// meaning on both sides. The mapping is therefore exact rather than approximate.
//
// **THIS FILE MUST NOT CONTAIN THE CLASS BOUNDARY.** No `$B4`, no `$C2`, no `0xB4`, no `12` as a
// boundary. The classification comes from `Ff5Note::cls` / `ff5NoteClassName` /
// `ff5SuppressesKeyOff`, which resolve through the decoder's single named assumption
// (`kFf5Index12IsTie`, docs/44 section 4.1 and Q-14). If that constant flips, the conversion follows
// with no edit here. A test asserts this by checking behaviour against the constant, not a literal.
//
// ---------------------------------------------------------------------------------------------
// 3. VOLUME IS HALVED — the FF5 mixer does `LSR A` before the DSP's 7-bit registers
// ---------------------------------------------------------------------------------------------
// The site is ARAM `$0C9A` (`LSR A / MOV Y,A / MOV A,$35 / MOV $F2,A / MOV $F3,A`): the VALUE is
// halved on its way to the register. So `$D2`, `$D3`'s target, `$F5` and `$F8` all emit `operand >> 1`.
//
// AND AN EXPLICIT STARTING `0xA8` IS EMITTED BEFORE THE FIRST `0xA9` ON EVERY TRACK. docs/27 section 7
// records this tree shipping an expression fade that ran from the wrong place because nothing stated
// where it started. Without the anchor the fade begins at whatever the player last held.
//
// ---------------------------------------------------------------------------------------------
// 4. TEMPO — THE DERIVATION IS SETTLED; THE ABSOLUTE SCALE IS NOT, AND THAT IS SURVIVABLE
// ---------------------------------------------------------------------------------------------
// The driver's arithmetic, from the bytes:
//
//   * the main loop runs one pass per SPC700 timer-0 flag (`$028F MOV Y,$FD`), target `$24`
//     (`$024D`), i.e. 8000/(256-$24) = 36.3636 Hz;
//   * the note countdown `$3C+X` is decremented once per pass (`$0335`), and the tick routine
//     `$0304` has EXACTLY ONE CALLER (`$02C5`), so nothing runs it more often;
//   * `dp $7E` divides that: the carry out of `ADC $7E` at `$031D` gates the voice loop at
//     `$0325 BCC $0383`, and the increment is `dp $7D` (the tempo operand) because `dp $9C = $80`
//     makes the multiply contribute nothing.
//
// So `noteTicksPerSecond = 36.3636 * operand / 256`, and at 48 ticks per quarter note
// `bpm = noteTicksPerSecond * 60 / 48`. The ceiling is **45.28 BPM at operand 255** — not 45.45,
// which is the value at operand *256* and the operand is a byte — and the corpus operands 60..170
// give roughly 11..30 BPM, which is slower than the music actually sounds by a uniform factor of
// about four.
//
// THAT FACTOR IS CORROBORATED BY AN INDEPENDENT DATASET, AND BOTH UNITS ARE GIVEN SO THE DIRECTION
// CANNOT BE MISREAD. FF7's period and BPM are DIRECTLY proportional (`bpm = period * kBpmPerPeriod`,
// `kBpmPerPeriod` = 0.004651162, so period is about 215 x bpm) — **a HIGHER period is a HIGHER BPM
// and therefore FASTER.** Measured by calling the shipped functions rather than by reasoning about
// the name "period", which suggests a duration and would give the opposite answer:
//
//     period  2290 ->  10.65 BPM          period 25800 -> 120.00 BPM
//     period  6570 ->  30.56 BPM          period 41172 -> 191.50 BPM
//
//   the 93 real FF7 songs : periods  6570..41172 =   30.6..191.5 BPM
//   this FF5 mapping      : periods  2290.. 9734 =   10.7.. 45.3 BPM   SLOWER than every real song
//   the same periods x 4  : periods  9160..38936 =   42.6..181.1 BPM   inside FF7's band
//   the same periods / 4  : periods   572.. 2433 =    2.7.. 11.3 BPM   WRONG DIRECTION, 16x worse
//
// So the unresolved factor is about 4, and the correction to the period is to MULTIPLY it: this
// mapping's output is currently too SLOW, and dividing would make it slower still. That is not a
// derivation, but it is evidence from 93 songs that have nothing to do with FF5, and it is why the
// factor is quoted as about four with a fixed direction rather than as an unknown magnitude.
//
// **THE FACTOR IS UNIFORM, AND A UNIFORM FACTOR IS A CALIBRATION RATHER THAN A CORRECTNESS BUG.**
// It is not in the driver's control flow (one caller, one timer target, verified). It is either the
// effective grid or the SPC700 timer's own divisor, neither of which the fixture can settle. What
// matters for a conversion is that it is the SAME factor for every song and every operand: the
// ratios between songs, and the proportions inside a song, are exact.
//
// So the mapping is PROPORTIONAL through the single constant below, with no per-song correction and
// no PPQN chosen to flatter one song. The absolute scale is named as uncertain in diagnostics rather
// than tuned.
//
// **AND FOR A SONG WITH NO TEMPO COMMAND THERE IS NOTHING TO MAP.** 46 of 68 snapshots contain no
// tempo event at all; their `dp $7D` is not usable as that song's tempo because the driver's own
// init (`$0E10 MOV $7D,#$01`) is absent in 42 of them, so the value is probably stale state from a
// previously played song. Those songs get `kFf5TempoDefaultOperand` — a corpus default, a **choice
// rather than a recovery** — and the diagnostics say exactly that.
//
// The init value itself is REJECTED, and the number that rejects it is recorded: operand 1 gives
// 0.178 BPM, at which one 192-tick note lasts 1352 seconds. Principled, and unplayable.

#pragma once

#include "akseq/base/error.h"
#include "akseq/chip/psx_reverb.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v3.h"

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// --- the constants the conversion turns on, all in one place --------------------------------

// `dp $7D`'s value in the snapshot when a song sends no tempo command. THE CORPUS MODE: 12 of the
// 68 snapshots hold exactly this, the median is 120 and the range is 1..170. It is a measured
// default, not a musical preference, and it is a CHOICE RATHER THAN A RECOVERY.
//
// IT IS NOW THE LAST RESORT RATHER THAN THE SECOND. The decoder resolves a song's tempo from `$F3`
// when the stream carries one and from the game's own `dp $7D` song state otherwise, so this is
// reached only by a song that has neither -- 2 of the 67 ROM songs, both of which read the driver's
// reset value. `kFf5TempoInitOperand` is declared in `akao_snes_v3.h`, beside `kFf5TempoDp`.
inline constexpr int kFf5TempoDefaultOperand = 130;

// What the driver leaves in the divider when it initialises a song (`$0E10 MOV $7D,#$01`). Kept
// because it is the driver's own value and a reader will ask why it is not the default: at the
// derived scale it is 0.178 BPM and a 192-tick note lasts 1352 s, so it is recorded as the REJECTED
// alternative together with the number that rejects it. The constant itself lives in
// `akao_snes_v3.h` so the decoder can refuse it too.
using snes::kFf5TempoInitOperand;

// SPC700 timer 0 at target $24. `$024D MOV $FA,#$24`, and no faster target exists in the driver.
// THE TIMER'S RATE, taken from VGMTrans' AKAO SNES model rather than derived here.
//
// VGMTrans (`AkaoSnesSeq::getTempoInBPM`) computes:
//
//     BPM = 60000000 / (SEQ_PPQN * (125 * TIMER0_FREQUENCY)) * (tempoValue / 256.0)
//
// Reading that as `ticksPerSecond = 125 * TIMER0_FREQUENCY` and `ticksPerQuarter = SEQ_PPQN` gives the SAME
// shape this file already used -- `ticksPerSecond / ticksPerQuarter * 60` -- with a different rate:
//
//     125 * 0x24 = 4500 Hz
//
// against the `8000 / (256 - 0x24)` = 34.48 Hz that was derived here from the S-DSP timer divider alone. The
// divider derivation is not wrong as arithmetic; it is the WRONG MODEL of what the sequence counts, which is
// why the absolute tempo never matched even after the ratio had been shown to preserve every interval. Both
// readings agree that the operand is a FRACTION OF A PERIOD (`operand / 256`), not a period in ticks -- that
// the two differ by a constant factor is exactly the "unresolved absolute scale" this project recorded
// against itself for several rounds.
//
// VGMTrans is the reference: it is a long-standing tool whose AKAO SNES handling has been checked against
// real rips, and `0x24` is the value its map gives V3. The formula is used as the MODEL; no code is copied.
inline constexpr double kFf5Timer0Hz = 125.0 * 0x24;

// Ticks per quarter note, the tree's convention and what `akao::kBpmPerPeriod` assumes.
inline constexpr double kFf5TicksPerQuarter = 48.0;

// FF5's fifteen note lengths, ARAM $192F, IN FF5's INDEX ORDER (docs/44 section 3.1). This is the
// fallback copy; the decoder reads the driver's own table when it can locate it.
[[nodiscard]] std::span<const std::uint8_t> ff5DocumentedConvertNoteLengths() noexcept;

// --- the length decomposition (section 1) -----------------------------------------------------

// One FF5 note length expressed as one or two FF7 lengths. `parts` is 1 or 2; with 2, the second
// part is what the format uses to hold a note longer than one length (a Tie, or a second Rest).
struct Ff5LengthSplit {
  int parts = 0;
  std::array<int, 2> ticks{};
  std::array<int, 2> index{};
};

// The one place the decomposition lives. Greedy largest-FF7-length-that-fits, then the remainder
// when FF7 has it. Exact for every one of FF5's fifteen values; `parts == 1` with a short total
// would signal a table that had stopped being exactly representable, and the caller keeps the
// difference in a running remainder rather than letting the timeline drift.
[[nodiscard]] Ff5LengthSplit ff5SplitNoteLength(int length) noexcept;

// --- the tempo law (section 4) ----------------------------------------------------------------

// The derived law: `kFf5Timer0Hz * operand / 256` ticks per second, converted to quarter-note BPM.
// PROPORTIONAL and monotone in `operand`; the absolute scale carries a uniform, unresolved factor
// of about four (see the header comment). Clamped at 0 for a non-positive operand.
// ---- THE FF5 (S-DSP) TO FF7 (PSX SPU) ADSR CONVERSION TABLES -----------------------------------------
//
// FROM docs/46-snes-psx-adsr-conversion.md SECTION 5, "Master Bidirectional Conversion Tables". That document
// measured both chips -- the S-DSP through Mesen 2 and the PSX SPU through the PSF SPU player -- and matched
// them BY MEASURED TIME rather than by register value, because the two encodings differ in WIDTH and, for
// attack and decay, in DIRECTION. The measured data is scratch/adsr_measured_conversion.json and the generator
// is tools/adsr_cross_conversion.py.
//
// WHY A COPY IS WRONG, in the document's own words: "On SNES, AR 15 is fastest (instant, 0.06 ms) and AR 0 is
// slowest (4096 ms). On PS1, AR 0 is fastest and higher AR values are slower. BLINDLY TRANSFERRING NIBBLES
// INVERTS THE MUSICAL ENVELOPE COMPLETELY (fast percussion becomes sluggish swells; slow pads become staccato
// hits)." The converter used to copy, which is what the user heard as trilling and slurring.
//
// INDEXED BY THE S-DSP FIELD, whose widths the decoder already extracts:
//
//   attack rate   AR  0..15   ($EB & 0x0F)   -> docs/46 section 5.1
//   decay rate    DR  0..7    ($EC & 0x07)   -> section 5.3
//   sustain level SL  0..7    ($ED & 0x07)   -> section 5.2, which is (SL*2)+1 and EXACT
//   sustain rate  SR  0..31   ($EE & 0x1F)   -> section 5.4
//
// Attacks the document measures as "Linear or Exp" use the LINEAR column, the lower of the two; the
// exponential alternative is within 1.6-3.2 per cent either way. The choice is recorded rather than implicit.
inline constexpr std::array<std::uint8_t, 16> kFf5AttackRateToFf7 = {
    65, 62, 59, 57, 54, 51, 49, 46, 43, 41, 38, 35, 33, 30, 27, 0};

// THE SAME TABLE'S **EXPONENTIAL** COLUMN, WITH ITS OWN MODE. docs/46 section 5.1 measures BOTH a linear and
// an exponential PS1 attack rate for each SNES AR and prints a "Recommended Mode" column: Exponential for AR
// 0, 1, 3, 4, 6, 7, 9, 10, 12 and 13 (its exponential error is 1.6-3.2 per cent against the linear column's
// 3.2-7.1), "Linear or Exp" for 2, 5, 8, 11 and 14, and **Linear (Instant)** for AR 15, whose exponential
// alternative is 81 per cent out.
//
// The plain `kFf5AttackRateToFf7` above is the LINEAR column, and pairing it with a linear mode is
// self-consistent -- but it is not the row the document recommends, and the exponential column with
// `kFf5AttackModeFf7 = 0x04` is. The two columns are different NUMBERS for the same mode, so they must not be
// mixed: a linear rate value read in exponential mode, or the reverse, is a duration error on every note.
inline constexpr std::array<std::uint8_t, 16> kFf5AttackRateToFf7Exp = {
    62, 59, 56, 54, 51, 48, 46, 43, 40, 38, 35, 32, 30, 27, 24, 0};

// The PS1 mode fields `adsrFromFields` reads: attack bit 0x04 = exponential, sustain bit 0x04 = exponential and
// bit 0x02 = DECREASE, release bit 0x04 = exponential. Every field below is a docs/46 section 5 row.
inline constexpr std::uint8_t kFf5AttackModeExponential = 0x04;
inline constexpr std::uint8_t kFf5AttackModeLinear = 0x00;      // AR 15, "Linear (Instant)"
inline constexpr std::uint8_t kFf5SustainModeHold = 0x01;      // SR 0: the S-DSP holds for ever
inline constexpr std::uint8_t kFf5SustainModeDecrease = 0x06;  // SR 1..31: exponential decrease
inline constexpr std::uint8_t kFf5ReleaseModeExponential = 0x04;
// docs/46 section 5.5: the SNES has NO configurable release -- KOFF is hardwired -- so the FF5/FF6 release is
// the PS1 equivalent of Standard KOFF: RR 6, Exponential, 7.94 ms measured, 0.8 per cent error. FF4's 0x04 is
// NOT this: it was chosen for FF4's GAIN-based declick envelope (docs/45), machinery FF5's driver does not
// have. The user corrected exactly this: "FF5 and FF6 should not be using FF4 ADSR."
inline constexpr std::uint8_t kFf5ReleaseRateFf7 = 6;

// The driver's own DEFAULT envelope, `$1A80` = eight identical `$FF/$E0` entries in all 68 fixtures. It is an
// FF5 value, so it converts through the same tables: AR 15 (instant, linear), DR 7, SL 7, SR 0 (hold).
inline constexpr std::uint8_t kFf5DefaultAdsr1 = 0xFF;
inline constexpr std::uint8_t kFf5DefaultAdsr2 = 0xE0;
inline constexpr std::array<std::uint8_t, 8> kFf5DecayRateToFf7 = {13, 12, 12, 11, 10, 10, 9, 8};
inline constexpr std::array<std::uint8_t, 32> kFf5SustainRateToFf7 = {
    127, 74, 72, 71, 70, 68, 67, 66, 64, 63, 62, 60, 59, 58, 56, 55,
    54,  52, 51, 50, 48, 47, 46, 44, 43, 42, 40, 39, 38, 36, 34, 30};

[[nodiscard]] double ff5BpmForTempoOperand(int operand) noexcept;

// The FF7 side, through v1's own inverse `period = round(bpm / kBpmPerPeriod)`. NOT the
// `60000000 / (bpm * 48)` form that `akao_snes_v1.h` records as wrong: that is not the inverse of
// the formula the player uses and it puts a 120 BPM song roughly a semitone-and-a-half's worth of
// speed away from where it belongs.
[[nodiscard]] std::uint16_t ff5PeriodForTempoOperand(int operand) noexcept;

// --- options ----------------------------------------------------------------------------------

// The FF5 mirror of `SnesConvertOptions`. Deliberately a SEPARATE type rather than a reuse of v1's:
// v1's `instrumentMapping` is keyed by FF4 sample ids and its `songSampleIds` is FF4's manifest, so
// sharing the struct would make one game's ids silently meaningful in the other.
struct Ff5ConvertOptions {
  // DROP A LOOPING TRACK'S PRE-LOOP MATERIAL WHEN IT LOOKS LIKE THE TAIL OF A PASS. OFF BY DEFAULT, AND
  // THAT DEFAULT IS A MEASURED REVERSAL.
  //
  // The trim exists because an FF5 snapshot's per-track cursor can be caught MID-PASS, so the material before
  // the loop point is sometimes the tail of a pass the cartridge had already played -- replaying it plays a
  // fragment, and dropping it plays the loop body from its start. That much is true.
  //
  // WHAT IS NOT TRUE IS THAT IT IS FREE. MEASURED over all 68 snapshots (526 tracks compared: the first NOTE
  // of the decoded FF5 source against the first NOTE of the converted FF7 stream), with the trim ON **four
  // tracks are moved off their true tick** -- `116 Harvest` tracks 1/2/3 from tick 0 to 752/1120/1104, and
  // `101 Ahead on our Way` track 1 from 0 to 144 -- because their opening notes were deleted while the ticks
  // of what survived stayed absolute. A track shifted by 1,120 ticks is a channel out of sync for its whole
  // length, which is the user's report ("all channels out of sync") in its measurable form. With the trim
  // OFF, **526 of 526 match the source exactly**.
  //
  // AND KEEPING IT COSTS NOTHING: with the trim OFF, all 67 ROM songs still export and re-walk under the FF7
  // program ceiling (`ff5_walkable_export`: 0 unwalkable) and its two note-count pins do not move. So the
  // size argument the trim was introduced for does not bind on this corpus.
  //
  // The capability is KEPT rather than deleted because the fragment it removes is real music, not a
  // mis-decode; it was simply the wrong default. A caller that wants the old behaviour turns this on.
  bool trimPreLoopPassTails = false;

  // FF5 sample id -> FF7 program. Authoritative, consulted before any name-based fallback.
  std::map<int, int> instrumentMapping;

  // The song's own sample ids in directory-slot order (slots 32+, zeros removed), i.e. what
  // `Ff5Song::sampleIds` carries. Empty means the converter treats the program number itself as the
  // sample id and records that in diagnostics.
  std::vector<int> songSampleIds;

  // FF7 program -> name, used ONLY for the name-based fallback when `instrumentMapping` has no entry.
  std::map<int, std::string> ff7ProgramNames;

  // FF5 sample id -> name, overriding the built-in table.
  std::map<int, std::string> ff5SampleNames;

  // FF5 SAMPLE ID -> the semitones the NOTATION is transposed by. The source sound is not retuned;
  // this moves where notes are named and placed for the target. Empty applies nothing.
  std::map<int, int> instrumentTransposeSemitones;

  // Convert FF5 volume fades to `0xA9 ExpressionFade`. When false they are dropped and counted.
  bool convertSwellsToExpressionFade = true;

  // PSX SPU reverb preset written into the sequence header. FF5's echo is boot configuration: its
  // delay is 80 ms in all 57 templates and its FIR set is 0 in all 56 non-silent ones, so the preset
  // is chosen from the snapshot's own DSP echo registers rather than from a per-song table.
  int reverbType = 7;

  // WHETHER THE PRESET IS DERIVED FROM THE SONG'S OWN ECHO STATE, exactly as FF4's converter does it. When
  // true (the default), the preset comes from `psxReverbFromEchoDelay` -- the SAME table and rule FF4 uses, included
  // rather than copied so the two drivers cannot drift -- and `reverbType` above is ignored. When false,
  // `reverbType` is written as given, which is the pass-through that made FF4 (and then FF5) import with NO
  // reverb at all, because the shell fed 7 and `reverbPresetForType` rejects it.
  bool deriveReverbFromEcho = true;

  // The echo delay in milliseconds, when a caller has MEASURED it. 0 means "read it from the snapshot's own
  // DSP block" (`$7D` EDL * 16 ms), which is what the snapshot-based FF5 path does.
  double echoDelayMs = 0.0;

  // THE "REPLACE SOUNDBANK" SWITCH, and it changes what a ProgramChange MEANS:
  //   false - the FF7 program the mapping chose, resolved against the FF7 bank;
  //   true  - the FF5 SAMPLE ID, resolved against the FF5 bank's own program map.
  bool useSampleIdsAsPrograms = false;

  // THE SONG-GLOBAL REVERB DEPTH, or -1 for none. FF5's echo routing is PER-TRACK (its EON mask)
  // and FF7's 0xC2/0xC3 are global, so a per-track on/off cannot be expressed and is not attempted —
  // docs/31 records that emitting a global boolean for FF4 shipped exactly that defect. What CAN be
  // expressed is one global decision, and `decodeFf5SpcToFf7` derives it from the snapshot's own DSP
  // echo registers. A caller using `convertFf5SongToFf7` directly supplies it, or leaves -1.
  int reverbDepth = -1;

  // THE HEADER'S 16-BIT ID AT 0x04. An AKAO sequence carries one, and an FF7 song's is its index in the
  // soundtrack -- 101 "The Prelude" reads 96. This converter wrote 0 and the exported PSF then did not
  // play: measured with `psf_spu_trace`, the driver initialised its voices and idled (245 register writes,
  // 2 KEYON) against a known-good FF7 export's 2486 writes and 188 KEYON, with no voice ever active.
  //
  // 0 IS NOT A SONG INDEX, so it was never a plausible id; the default keeps it non-zero. A caller that
  // knows the source song's ordinal passes it, which is what the FF5 import does.
  int songId = 1;
};

// --- the conversion census (slice 1) ----------------------------------------------------------

// True when the decoder's class is the one an FF7 TIE should carry. ASKED of the decoder rather than
// decided here: `kFf5Index12IsTie` is its single named assumption (docs/44 section 4.1, Q-14), and
// **no opcode range appears in this file**. If the assumption flips, this follows with no edit.
[[nodiscard]] constexpr bool ff5ClassIsTie(Ff5NoteClass cls) noexcept {
  switch (cls) {
    case Ff5NoteClass::Index12:
      return kFf5Index12IsTie;
    case Ff5NoteClass::Index13:
      return !kFf5Index12IsTie;
    case Ff5NoteClass::Note:
      return false;
  }
  return false;
}

// What a conversion WOULD emit, and what it would have to drop, gathered without producing a
// sequence. Exposed for two reasons rather than one:
//
//   * completeness is a property of the CORPUS, not of one song, and a caller wants to measure it
//     across all 68 fixtures rather than assert it about one;
//   * the emitter's own operand census is an independent check on the decoder's walk. A desync shows
//     up here as operands that resolve to nothing, and this count comes from the decoded events
//     rather than from a second walker.
struct Ff5ConvertCensus {
  std::size_t tracks = 0;

  // Note classes, from the decoder's `cls` and never from the raw opcode.
  std::size_t notes = 0;
  std::size_t ties = 0;
  std::size_t rests = 0;

  // THE EXACTNESS CHECK, in ticks. `totalTicks` sums every note's FF5 duration; `emittedTicks` sums
  // the FF7 parts the decomposition produces. They must be equal for every song, and that equality
  // is the length-preservation property, asserted at song scope.
  std::int64_t totalTicks = 0;
  std::int64_t emittedTicks = 0;

  // A split note emits TWO FF7 events, so this exceeds the note count. It is what the byte-coverage
  // budget is spent on.
  std::size_t noteEvents = 0;

  // A held-note class with no preceding sounding note has nothing to extend, so it cannot become a
  // tie. It is emitted as a rest and counted here rather than silently becoming a tie that extends
  // nothing.
  std::size_t tieWithNoPrecedingNote = 0;

  // A duration the decomposition could not express at all (shorter than every FF7 length, or not
  // positive). Zero for the whole corpus; counted so that a `totalTicks != emittedTicks` mismatch is
  // explained rather than mysterious.
  std::size_t undecomposable = 0;

  // Command opcode -> times seen. Every one of these must be mapped or explicitly dropped in
  // slice 2, and these counts are the evidence that none was missed.
  std::map<int, std::size_t> commandCounts;

  // `$EA` operand -> times seen. The independent desync check: a walk reading from the wrong offset
  // produces operand values outside the directory's range, and they appear here.
  std::map<int, std::size_t> programOperands;

  // TRACK TRUNCATION, read from the decoder rather than assumed. A track that stopped early still
  // contributes events, and a caller must never mistake a truncated track for a complete one.
  std::size_t reachedEnd = 0;
  std::size_t stoppedOnUnresolvedJump = 0;
  std::size_t budgetExhausted = 0;
  std::size_t loopsForever = 0;
};

// Walk every track of a decoded song exactly as the emitter would, and report what it would produce.
// Emits nothing and cannot fail.
[[nodiscard]] Ff5ConvertCensus ff5CensusForConversion(const Ff5Song& song);

// --- the song's own echo state, read from a snapshot's DSP block ---------------------------------

// WHAT THE CARTRIDGE'S ECHO WAS DOING, and the two `Ff5ConvertOptions` fields it fills.
//
// WHY THIS IS A FUNCTION RATHER THAN A BLOCK INSIDE `decodeFf5SpcToFf7`, which is where it used to live:
// THE SHIPPED IMPORT PATH NEVER CALLED THAT FUNCTION. `openSpcBytes` -- which is what BOTH the FF5 ROM
// import (via `buildFf5SpcFromRom`) and the `.spc` open route run -- decodes with `decodeFf5SpcSong` and
// then converts with `convertFf5SongToFf7`, because it must show the mapping modal between the two. So it
// never reached the one place that derived the echo state, `options.reverbDepth` kept its struct default of
// **-1**, and the converter's `if (options.reverbDepth >= 0)` never fired: NO `0xC2 ReverbOn` and NO
// `0xEA ReverbDepth` were written, every channel stayed dry, and the card still read `Hall` because the
// PRESET is chosen from `echoDelayMs` separately. The user heard the result: "Reverb is working for FF6 but
// not quite for FF5 yet."
//
// So the derivation lives here, once, and both callers use it. `routed` is EON != 0 -- at least one voice
// is sent to the echo unit -- and `reverbDepth` is that song's EVOL scaled onto the player's full-wet
// range, or -1 when nothing is routed or the wet path is silent.
struct Ff5EchoState {
  bool routed = false;            // EON != 0: at least one voice reaches the echo unit
  int reverbDepth = -1;           // the `0xEA` depth, or -1 for "emit no reverb cue"
  double echoDelayMs = 0.0;       // EDL x 16 ms
  std::uint8_t eon = 0;
  std::uint8_t evol = 0;
  std::uint8_t edl = 0;
  bool readable = false;          // false when the image is too short to hold a DSP block
};

[[nodiscard]] Ff5EchoState ff5EchoStateFromSpc(std::span<const std::uint8_t> spcBytes);

// --- entry points -----------------------------------------------------------------------------

// Decode an FF5 `.spc` snapshot AND convert it. One call, mirroring `decodeSpcToFf7`.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeFf5SpcToFf7(
    std::span<const std::uint8_t> spcBytes, const Ff5ConvertOptions& options = {});

// Convert an already-decoded song. Exposed so a caller that has run the decoder once (the mapping
// modal, which needs the sample list before it can supply `instrumentMapping`) does not decode twice.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> convertFf5SongToFf7(
    const Ff5Song& song, const Ff5ConvertOptions& options = {});

// --- exposed for tests ------------------------------------------------------------------------

// The FF7 opcode emitted for a tie of the given FF7 length index (`12*11 + index` = 0x84..0x8E).
[[nodiscard]] constexpr std::uint8_t ff5Ff7TieOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(12 * 11 + lengthIndex);
}

// The FF7 opcode emitted for a rest of the given FF7 length index (`13*11 + index` = 0x8F..0x99).
[[nodiscard]] constexpr std::uint8_t ff5Ff7RestOpcode(int lengthIndex) noexcept {
  return static_cast<std::uint8_t>(13 * 11 + lengthIndex);
}

// The FF7 opcode emitted for a note: `(key % 12) * 11 + lengthIndex` (0x00..0x83).
[[nodiscard]] constexpr std::uint8_t ff5Ff7NoteOpcode(int key, int lengthIndex) noexcept {
  return static_cast<std::uint8_t>((key % 12) * 11 + lengthIndex);
}

// FF7's key ceiling, DERIVED FROM THE FORMAT rather than from a MIDI convention. A key is spelled as
// `octave * 12 + (op / 11)`:
//   * the octave is a FOUR-BIT field -- `akao_seq.cpp` reads `case 0xA5: octave = e.operand & 0x0F;` (and
//     `0xA6`/`0xA7` are `(octave ± 1) & 0x0F`), so octave runs 0..15;
//   * the note index is `op / 11`, and the encoder's note opcodes top out at `0xD1`, i.e. index 13, so the
//     largest faithful key is `15 * 12 + 13 = 193`.
// **191 is therefore the practical ceiling, NOT 127** -- 127 is MIDI's convention and this format carries more.
// MEASURED CONSEQUENCE, and the reason this is not a fold at 127: `Royal Palace` emits keys 169 and 173 after the
// octave-origin fix, and BOTH ARE REPRESENTABLE here, so folding them would discard pitch the target can spell.
// The source's over-ceiling notes stay at their own key and the S-DSP's `0x3FFF` register limit remains a
// PLAYBACK limit (docs/44 section 11.14).
//
// AND THE SIBLING DRIVER AGREES BY MEASUREMENT, not by accident: `akao_snes_v4_convert.h`'s `kFf6Ff7KeyMax` is
// 191 and its converter bumps `"note key clamped to FF7's 191 ceiling"` at the same number, and
// `akao_snes_v1.cpp` clamps to `0..191` too. One ceiling, three drivers.
inline constexpr int kFf5Ff7KeyMax = 191;

}  // namespace akseq::codec::snes
