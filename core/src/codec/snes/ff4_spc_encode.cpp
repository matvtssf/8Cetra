// Akao Sequencer — the FF4 (AKAO SNES V1) SPC output encoder.
//
// WHAT THIS IS. `snes_spc.h` states the rule the whole SNES output family follows: an exported `.spc` is
// the USER'S OWN UNEDITED SNAPSHOT with the song's bytes replaced — never a driver-plus-song bundle this
// project writes from scratch. This file is the FF4 half. It takes the FF7-shaped model
// (`codec::akao::Sequence`) and the caller's FF4 snapshot, validates the snapshot is an FF4 V1 one, copies
// it wholesale (driver image, tables, sample bank, directory, per-song zero page, SPC700 PC/registers and
// the S-DSP block), and rewrites ONLY:
//
//   * the eight little-endian track pointers at ARAM $2000 (`kFf4SongHeaderAddress`), docs/24 Section 1.1;
//   * the song's own byte streams, placed in the base's own song region (never over the sample bank);
//   * the SPC700 PC in the container header (offsets 0x25/0x26): a `.spc` resumes the APU at that PC, and
//     the base's is mid-song, so the writer points it at the driver's own track-init loader. Measured:
//     without it the driver keeps the base snapshot's dp $02..$11 runtime track pointers and reads the
//     replaced bytes from mid-command offsets (the user's "jumbled sequence");
//   * the per-slot pitch-scale bytes at ARAM $FF40..$FF4F for the slots a replaced sample bank uses
//     (`$FF00 + $DB operand`; the driver's ProgramChange handler at $0F13 reads them), so the converted
//     samples all play at the one unity scale instead of inheriting the base song's per-sample tuning;
//   * the 32-byte ID666 song title at file offset 0x2E, when the caller supplies one;
//   * the S-DSP echo registers from `Sequence::snesEcho` when the model carries that state.
//
// THE CONVERSION IS THE INVERSE OF `decodeSpcToFf7` / the FF4 sections of `akao_snes_v1.cpp`, so each
// mapping below is reviewable against a document that already exists (docs/24 Section 2-5, docs/27,
// docs/31, docs/45, docs/46, docs/77 Section 5.4):
//
//   V1 byte(s)               model event                         note
//   note opcode              Note (0x00-0x83)                    opcode = pitchIndex*15 + durationIndex
//   index 13 classes         Tie  (0x84-0x8E)                    tie extends the previous note
//   index 12 classes         Rest (0x8F-0x99)                    opcode = 12*15 + durationIndex
//   $DA / $E1 / $E2          Octave (0xA5)                       folded into the note bytes
//   $D2 len 0                Tempo (0xE8)                        ff4TempoToBpm inverted from the period
//   $D2 len > 0              TempoFade (0xE9)                    u16 length, target tempo
//   $DB                      ProgramChange (0xA1)                options.programMap, else the operand
//   $DD                      the ADSR bake (0xAD-0xB2, 0xB0, 0xBB, 0xB7, 0xBF) — see "THE BAKE"
//   $D6                      PitchSlide (0xA4)                   re-armed before the note it covers
//   $D7 / $D8 / $D9          Tremolo/Vibrato/PanLfo (0xB8/0xB4/0xBC + depth) — operand inverse
//   $E7 / $E8 / $E9          the three Offs (0xBA / 0xB6 / 0xBE)
//   $EA / $EB                ReverbOn / ReverbOff (0xC2 / 0xC3) per channel
//   $EC / $ED                NoiseOn / NoiseOff (0xC4 / 0xC5)
//   $EE / $EF                PitchModOn / Off (0xC6 / 0xC7)
//   $DF                      NoiseClock (0xAC)
//   $F2                      Volume (0xA3) / Expression (0xA8) / ExpressionFade (0xA9)
//   $F3                      Pan (0xAA) / PanFade (0xAB)         FF4 pan is 0..255, scaled by 127/255
//   $DC                      the converter's 0xA3+0xA8(+0xA9 chain) expansion — see "$DC PROGRAMS"
//   $E0 / $F0                LoopStart (0xC8) / LoopUntil (0xC9) FF4 loops forever; see "LOOPS"
//   $F4                      (a foreign unconditional Jump)      not emitted by the converter; dropped
//   $F1                      End (0xA0)
//
// ECHO PROVENANCE, because the base snapshot's DSP block is exact and a model's copy of it is not always.
// `Sequence::snesEcho.source` records where the state came from. A snapshot-derived state ("FF4 snapshot DSP
// registers ...", "FF5 snapshot DSP registers ...") is written into the exported DSP block. The ROM import
// path has no `.spc`, so its state is the measured FF4 CORPUS DEFAULTS ("FF4 ROM-import defaults ...",
// and the FF5/FF6 converters' equivalents): writing those over the base would replace the user's own
// measured registers with defaults, so the BASE'S BLOCK IS KEPT and the diagnostic says why. An unrecognised
// provenance keeps the base's block too. `present == false` is the PS1-SOURCE case: a PlayStation model
// carries no S-DSP state, and its own reverb (`0xC2`/`0xEA`) is converted to FF4's hardcoded echo by
// `reverbToEcho` (docs/87 section 4) -- writing the converted registers, or keeping the base's block when
// the song never used reverb. Every branch is asserted in tests/ff4_spc_export.cpp, tests/reverb_to_echo.cpp,
// including a real ROM-imported Prelude exported onto the Prelude snapshot.
//
// THE BAKE (the user's point 2, and the reason this file is long). FF4 V1 has NO ADSR command:
//
//   * its note-on path writes ADSR1 = $FF (instant attack, full sustain) and ADSR2 = $E0 (sustain level
//     100%, no sustain decrease) and then GAIN <- $02E1+x (docs/27 Section 2, docs/45 Section 4.1). It is
//     the GAIN register, plus the `$DC` software level program, that shapes the note;
//   * `$DD GainRelease <rate>` sets that per-voice GAIN byte from the driver's own table `$18C0` (= 0xA0 +
//     rate, rates 0..23), and that ONE byte is used BOTH as the gain decay after a level program ends and
//     as the release decay when the note ends (docs/27 Section 2-3). There is no separate attack, decay,
//     sustain-level or release field to put anywhere, and no per-instrument ADSR table to clone: the
//     ADSR1/2 values are constants in the driver's note-on code, and a snapshot does not carry the ROM's
//     per-song sample manifest. So this encoder cannot "clone the instrument-table entry" — it does the
//     one thing the target actually has:
//
//       ADSR change        -> representation
//       release rate 0xB2  -> $DD, at the GAIN rate whose MEASURED -60 dB time (docs/45 Section 2) is
//                             closest in ratio to the model release's measured PSX time;
//       decay 0xAE / 0xB0  -> $DD from the same measured fit, plus the driver's instant-to-GAIN `$DC`
//                             program so the decay is engaged while the note is held;
//       sustain rate 0xB1  -> $DD from the inverse of the converter's own GAIN -> PSX sustain-rate fit,
//                             when the base cannot supply the original rate (see below);
//       sustain level 0xAF -> only the two ends are representable: 100 % is GAIN rate 0 (hold) and 0 %
//                             is a decay to silence. An intermediate level has no FF4 equivalent and is
//                             counted and named;
//       attack 0xAD        -> NOT REPRESENTABLE: FF4 keys on with an instantaneous attack (ADSR1 = $FF).
//                             Counted and named, never silently dropped;
//       modes 0xB7/0xBB/0xBF -> hold/increase modes are counted; linear release is named as a loss.
//
//   For a model that came from this very base, the ORIGINAL FF4 values are recoverable exactly and the
//   encoder uses them: the converter's `$DD` fold (0xB0{0x0F,0x0F} + 0xBB + 0xB1 + 0xB2) is recognised as a
//   group and the rate is read from the base's own `$DD` command at the same tick. A model whose envelope
//   was EDITED has no matching base command, and the measured fit above is used — that is the real bake.
//
// $DC PROGRAMS. The converter expands `$DC <preset>` into an instant 0xA3 Volume + 0xA8 Expression followed
// by one 0xA9 ExpressionFade per monotonic run of the program (docs/27 Section 3). That expansion is
// re-inverted here: when the model shows the converter's own A3+A8 start (same tick, same operand) the
// encoder searches the BASE's driver data (`$1D00` pointer table, programs at $F900+) for the program whose
// expansion is exactly the model's, and writes `$DC <preset>` again. The preset INDEX is not in the model;
// the match recovers it, and a `$DC` match also restores the ADSR-off/GAIN engagement the expanded form
// loses. Where no program matches (a foreign model, or an edited volume curve) the events fall back to
// `$F2` set/fade writes and the difference is counted.
//
// THE NOTES ARE WRITTEN ONE MODEL EVENT PER V1 BYTE, with no note+tie run merged. That is load-bearing: a
// source tie byte and a converter-split tie (an FF4 length FF7 lacks, written as note + tie) produce the
// SAME two model events but mean different bytes, and writing them 1:1 is the only inverse that reproduces
// both (measured on 02 Red Wings and 40 Another Moon: merging shortened the model's audible note by two
// ticks per merged tie). The octave register uses `$DA` for a re-statement and FF4's one-byte `$E1`/`$E2`
// for a step, which is both smaller and what the source used. A model `0xA4` pitch slide is re-armed with
// `$D6` BEFORE the note it covers and disarmed with `$E6` where the model stops carrying 0xA4 (the converter
// folds `$E6` away, so the disarm is implicit in the model).
//
// SLURS. V1 has no slur/legato command (docs/77 Section 1 row "Slur / legato": FF4 "—"), so a slur span
// cannot be held: a contiguous span becomes a tie (no re-attack, but a pitch change inside it cannot be
// expressed) and a non-contiguous one is re-articulated. Both are counted, per track, with the number of
// notes whose pitch change a tie could not carry named separately.
//
// LOOPS. FF4 loops a track by jumping back for ever (docs/24 Section 2.1). The converter records ONE pass
// and puts the loop point in 0xC8/0xC9, filling 0xC9's operand with the repeats that fit the player's
// shared window. The inverse is FF4's own form: `$E0 0` (infinite) at the loop point and `$F0` where the
// body ends. The model's 0xC9 PASS COUNT is therefore not written as a count — FF4's own loop is infinite
// — and that conversion is reported. A NATIVE FF7 song has no 0xC8/0xC9 at all: its loop is an
// unconditional `0xEE Jump` back to a byte inside its own track (or, after the FF4 bake, the track's
// `loops`/`loopPoint` record with the jump event removed). That is the same object, so the writer emits
// `$E0 0` at the event the jump returned to and `$F0` at the end of the track - see findPlaybackLoop and
// the "the model's playback loop" diagnostics. One loop level per track is written and the choice is
// reported; a track with several backward jumps is named and left unlooped. The converter also UNROLLS
// FF4's COUNTED loops while it walks, so the
// model of a dense song can be larger than the bytes it came from; the exporter writes the literal model
// first and, only when that does not fit the base's own song region, recompresses verbatim-repeating
// command blocks into `$E0 count`..`$F0` on a second pass (FF4's own counted-loop form). The one pass that
// is kept is stated in the diagnostics.
//
// CONFLICTS WITH THE DOCUMENTS, RECORDED RATHER THAN HIDDEN.
//   1. `snes_spc.h`'s `noPanLine()` says "SNES AKAO has no per-voice pan command (docs/77 Section 3.8)".
//      That is false for FF4 V1: docs/77 Section 5.4 and the decoder both give `$F3 PanFade` (three
//      operands, u16 length + u8 pan), and the converter maps it to 0xAA/0xAB (`akao_snes_v1.cpp`,
//      case 0xF3). THIS ENCODER WRITES `$F3` and deliberately does NOT call `noPanLine()`.
//   2. docs/45 Section 2's measured GAIN table and docs/24 Section 12's hardware measurements disagree at
//      the fast rates (rate 17: 0.954 s in the table's "-60 dB" column, 2.44 s in docs/24). The bake uses
//      docs/45's table because the round's brief names it as the measured reference; the disagreement is
//      printed with the bake's diagnostic so it is visible with the numbers.
//   3. `SnesEchoState::fir` documents itself as "the eight coefficients, AS THE HARDWARE'S $0F..$7F
//      registers store them", while docs/31 Section 2 prints the register block "(coeff 7..0)". This
//      encoder follows the FIELD's own contract (fir[0] -> $0F ... fir[7] -> $7F). No importer fills the
//      field yet; the mapping is reported here so the two readings can be reconciled before one does.
//   4. `SpcExportOptions::gameTitle` has no writer in `SpcSnapshot` (there is `setTitle` for the song only),
//      so a non-empty game title cannot be stored; the base's field is kept and a diagnostic says so.
//   5. MEASURED, and it changes how the base is validated: `probeFf5Spc().isFf5` is TRUE for real FF4
//      snapshots (the FF4 driver's own direct page at $0C parses as a well-spaced pointer array; checked on
//      the Prelude). It is therefore NOT a negative test for FF4 and is only used to NAME a refusal; the
//      FF4 V1 VCmdExec fingerprint (docs/24 Section 1.2) is the actual gate. Likewise the eight-pointer
//      `looksLikeFf4Header` fact alone would reject 35 of the 67 FF4 fixtures in this tree, whose unused
//      track slots are zero - so it is corroboration, and a sparse-header snapshot is accepted on the
//      driver fingerprint with a diagnostic.
//
// WHAT IS DELIBERATELY NOT EMITTED, AND WHY. Commands FF4 V1 does not have are never invented: a foreign
// model's fine tuning, transpose, next-note-length, fix-note-length, meter and jumps are counted and named
// in the diagnostics. Every dropped class is counted in `SpcExportResult::droppedEvents`.
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/chip/snes_noise.h"  // S-DSP NCK <-> PSX noise clock

#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3.h"  // probeFf5Spc: the shared probe's separate FF4 fact
#include "akseq/codec/snes/reverb_to_echo.h"  // PS1 reverb -> FF4's hardcoded echo (docs/87 section 4)
#include "akseq/codec/snes/snes_conversion_table.h"  // THE GAIN <-> PSX ADSR conversion matrix
#include "akseq/play/akao_bank.h"           // the measured PSX release/decay times the bake fits against

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::snes {
namespace {

using base::Code;
using base::Error;
using base::Result;
namespace akao = akseq::codec::akao;

// --- small text helpers -------------------------------------------------------------------------------
std::string hexText(std::uint32_t value, int width) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  std::string out(static_cast<std::size_t>(width), '0');
  for (int i = width - 1; i >= 0; --i) {
    out[static_cast<std::size_t>(i)] = kDigits[value & 0xFu];
    value >>= 4;
  }
  return out;
}
std::string aramText(std::uint16_t address) { return "$" + hexText(address, 4); }

template <class T>
Result<T> failCode(Code code, std::string detail) {
  Result<T> failed{};
  failed.error = Error{code, std::move(detail), 0};
  return failed;
}

// =====================================================================================================
// THE BAKE'S MEASURED FIT (docs/45 Section 2 and docs/24 Section 12)
// =====================================================================================================
//
// The S-DSP GAIN rate -> time-to--60 dB table, MEASURED on hardware (docs/45 Section 2, Mesen 2 MCP). It is
// the authority the round's brief names for the bake, so it is the table the fit below uses. Rate 0 is a
// HOLD (the envelope never leaves its level), not a very slow decay, and is represented here by infinity.
// The values are milliseconds; the measured table's seconds were multiplied by 1000.
constexpr std::array<double, 32> kGainMeasuredMs = {
    std::numeric_limits<double>::infinity(), 52732.0, 39352.0, 32500.0, 25886.0, 19234.0, 15807.0,
    12419.0,                                 9008.0,  7269.0,  5663.0,  3735.0,  3121.0,  2493.0,
    1875.0,                                  1562.0,  1247.0,  954.0,   802.0,   645.0,   485.0,
    387.0,                                   326.0,   233.0,   183.0,   174.0,   133.0,   111.0,
    88.0,                                    71.0,    50.0,    29.0};

// The driver's `$DD` handler indexes the release table at ARAM $18C0, which is `0xA0 .. 0xB7`: rates 0..23.
// A rate above 23 has no way into the file, so every fit is clamped to this ceiling and a clamp is named.
// The ceiling is a fact of the conversion matrix (which also owns the fits that clamp to it), not this file's.
constexpr int kMaxGainRate = kFf4MaxGainRate;

constexpr int kPsxRateMask = 0x7F;  // the player masks a sustain/release operand with 0x7F
constexpr int kPsxFieldMask = 0x0F; // and a decay field / sustain level with 0x0F

// The measured GAIN rate whose time is closest, in RATIO, to `ms`. A ratio fit is used rather than a
// difference because these times span five orders of magnitude; picking by absolute difference would let an
// error in the minutes weigh more than an octave in the milliseconds.
std::uint8_t fitGainRateForTimeMs(double ms) {
  if (!(ms > 0.0) || !std::isfinite(ms)) return 0;  // an instant/silent envelope maps to hold
  int best = -1;
  double bestError = std::numeric_limits<double>::infinity();
  for (int rate = 1; rate <= kMaxGainRate; ++rate) {
    const double candidate = kGainMeasuredMs[static_cast<std::size_t>(rate)];
    const double error = std::fabs(std::log(candidate / ms));
    if (error < bestError) {
      bestError = error;
      best = rate;
    }
  }
  return static_cast<std::uint8_t>(best < 0 ? 0 : best);
}

// 0xB2 release rate -> GAIN rate. The PSX release time is measured through the playback layer's own SPU
// envelope model (`play::ff4ReleaseToSilenceMs`, the same function the bank builder measures with), and the
// comparison is against the measured S-DSP table above.
std::uint8_t fitGainRateForReleaseRate(int releaseRate) {
  const double psxMs = akseq::play::ff4ReleaseToSilenceMs(0, static_cast<unsigned>(releaseRate & kPsxRateMask));
  return fitGainRateForTimeMs(psxMs);
}

// 0xAE decay field -> GAIN rate. `play::ff4DecayToSilenceMs` is the PSX decay segment at sustain level 0
// scaled to -60 dB, i.e. exactly what `0xB0 {field, 0}` asks for (docs/24 Section 12's measured field
// times), so the two sides are comparable.
std::uint8_t fitGainRateForDecayField(int decayField) {
  const double psxMs =
      akseq::play::ff4DecayToSilenceMs(0, static_cast<unsigned>(decayField & kPsxFieldMask));
  return fitGainRateForTimeMs(psxMs);
}

// 0xB1 sustain rate -> GAIN rate. The inverse of the conversion matrix's own GAIN-rate -> PSX sustain-rate
// fit, read from `snes_conversion_table.h` (this file used to carry a 32-entry copy of that table). It is
// used only when the base cannot supply the original `$DD` rate. The forward fit maps rates 24 and 25 both
// to 40, so the inverse cannot tell those two apart; the matrix documents that collision and its clamp.

// =====================================================================================================
// THE BASE'S `$DC` PRESET TABLE, AND THE CONVERTER'S EXPANSION OF IT
// =====================================================================================================
//
// `$DC <preset>` (docs/27 Section 3, docs/45 Section 4.2) selects a level program: `$1D00` holds 16-bit
// pointers to byte programs at `$F900+`, walked one byte per driver tick and multiplied into the voice's
// volume; the terminating 0x00 clears ADSR1 and hands the voice to its GAIN decay. The converter expanded it
// into (docs/27 Section 3 / case 0xDC of akakao_snes_v1.cpp):
//
//   A3 Volume <first level>>1> ; A8 Expression <same> ; one A9 ExpressionFade per monotonic run
//
// so the inverse is: reproduce that expansion from the base's programs and pick the preset that matches.
struct Ff4PresetProgram {
  int index = 0;
  std::vector<std::uint8_t> levels;  // the program bytes, terminator excluded; empty for an empty program
};

struct DcFade {
  int length = 0;
  int target = 0;
};
struct DcExpansion {
  int start = 0;  // the A3/A8 operand
  std::vector<DcFade> fades;
};

// The converter's own run splitter, copied from `case 0xDC` (a converter inverse has to know the forward
// form exactly; if that handler changes, the preset recovery falls back to $F2 and the test says so).
DcExpansion expandDcProgram(const std::vector<std::uint8_t>& levels) {
  DcExpansion out;
  if (levels.empty()) return out;
  const auto levelToExpression = [](std::uint8_t level) {
    return static_cast<int>((level >> 1) & 0x7Fu);
  };
  out.start = levelToExpression(levels.front());
  std::size_t at = 1;
  while (at < levels.size()) {
    const bool rising = levels[at] > levels[at - 1];
    const bool falling = levels[at] < levels[at - 1];
    std::size_t end = at;
    while (end < levels.size() &&
           ((rising && levels[end] >= levels[end - 1]) ||
            (falling && levels[end] <= levels[end - 1]) ||
            (!rising && !falling && levels[end] == levels[end - 1]))) {
      ++end;
    }
    const std::size_t steps = end - at + ((rising || falling) ? 1u : 0u);
    if (rising || falling) {
      DcFade fade;
      fade.length = static_cast<int>(std::min<std::size_t>(steps, 255u));
      fade.target = levelToExpression(levels[end - 1]);
      out.fades.push_back(fade);
    }
    at = end;
  }
  return out;
}

std::vector<Ff4PresetProgram> readFf4PresetPrograms(std::span<const std::uint8_t> aram) {
  std::vector<Ff4PresetProgram> programs;
  const auto readU16 = [&](std::size_t at) -> std::uint16_t {
    if (at + 2u > aram.size()) return 0;
    return static_cast<std::uint16_t>(aram[at] | (aram[at + 1] << 8));
  };
  // The table's own first two entries are its identity (docs/27 Section 3 names $F900 and $F91B); a
  // snapshot whose boot copy never ran must be detected rather than read as programs.
  constexpr std::uint16_t kTable = 0x1D00;
  constexpr std::uint16_t kProgramLow = 0xF900;
  constexpr std::uint16_t kProgramHigh = 0xFC00;
  if (readU16(kTable) != kProgramLow || readU16(kTable + 2) != 0xF91B) return programs;
  for (int index = 0; index < 64; ++index) {
    const std::uint16_t pointer = readU16(static_cast<std::size_t>(kTable) + 2u * static_cast<std::size_t>(index));
    if (pointer < kProgramLow || pointer >= kProgramHigh) break;
    Ff4PresetProgram program;
    program.index = index;
    for (std::size_t at = pointer; at < aram.size() && at - pointer < 96u; ++at) {
      if (aram[at] == 0) break;
      program.levels.push_back(aram[at]);
    }
    programs.push_back(std::move(program));
  }
  return programs;
}

// The preset whose program turns ADSR off one tick after the note-on: the shortest program that is a single
// 0xFF level. Presets 11 and 13 are both exactly `FF 00` in every FF4 snapshot (docs/45 Section 4.2), so
// this lands on 11 (the lower index) and the choice is reported.
int gainEngagePresetIndex(const std::vector<Ff4PresetProgram>& presets) {
  int best = -1;
  std::size_t bestSize = std::numeric_limits<std::size_t>::max();
  for (const Ff4PresetProgram& program : presets) {
    if (program.levels.size() != 1 || program.levels.front() != 0xFF) continue;
    if (best < 0 || program.levels.size() < bestSize) {
      best = program.index;
      bestSize = program.levels.size();
    }
  }
  return best;
}

// =====================================================================================================
// BASE FACTS: VALIDATION, THE SONG REGION, AND THE CONVERTER-INVERSE HINTS
// =====================================================================================================
struct ConversionHint {
  std::int32_t tick = 0;
  std::uint8_t operand = 0;
};

// The pan commands are the one class whose operand is LOSSY in the model: FF4's pan byte is 0..255 and the
// converter scales it onto 0..127, and a fade's length is clamped to 255 because FF7's `0xAB` length is one
// byte while FF4's is 16-bit. Both losses are invertible only with the base's own command, which is what
// this hint carries.
struct PanHint {
  std::int32_t tick = 0;
  std::uint16_t length = 0;
  std::uint8_t target = 0;
};

struct BaseFacts {
  SpcFile spc;
  Ff4Song song;
  std::uint16_t songBase = 0;   // the base's first track stream byte (min non-zero pointer)
  std::uint16_t oldEnd = 0;     // one past the base song's last executed byte
  std::uint16_t limit = 0;      // first address the writer must not touch (a sample start)
  std::string limitSource;
  // THE DRIVER'S OWN SONG-START LOADER (see findFf4SongStartLoader). A `.spc` resumes the APU at the
  // PC stored in the file, and the supplied base was captured MID-SONG - its PC is the RTS at the end of
  // the DSP-write routine `$10E9`, so the driver would continue the base song's runtime positions in the
  // zero page instead of starting the song the file's `$2000` header describes. Entering this loader
  // instead makes the driver read the exported eight pointers and start from tick 0.
  std::uint16_t songStartLoader = 0;
  std::uint8_t baseSp = 0;             // the base's captured SPC700 stack pointer (SPC header 0x2B)
  std::uint16_t baseStackReturn = 0;   // what the loader's RET will pop: the base's own continuation
  // ARAM SPANS THAT HOLD NO DRIVER, SONG OR SAMPLE BYTE, where a track stream may be placed when the base's
  // own song region is too small for the exported model. Each pair is [start, end). Computed by walking the
  // base's own sample directory, so the writer can move the SONG without ever moving a sample.
  std::vector<std::pair<std::uint16_t, std::uint16_t>> freeRanges;
  std::vector<Ff4PresetProgram> presets;
  // The base's own $DC / $DD commands per track, in walk order. Used to recover the ORIGINAL FF4 operand
  // when the model came from this base (the converter's folds are then inverted exactly); a model whose
  // envelope was edited has no matching tick and the measured fit is used instead.
  std::vector<std::vector<ConversionHint>> dcHints;
  std::vector<std::vector<ConversionHint>> ddHints;
  std::vector<std::vector<PanHint>> panHints;
};

// The sample data's first address. The driver keeps its per-song sample table as a continuation of the
// S-DSP sample directory: DSP DIR register $5D gives the page, entries 0..7 are the resident boot samples
// and entries 64..79 (ARAM $1F00..$1F3F) are the song's own sample slots (docs/24 Section 1.3 / 4.0). Only
// those entry ranges are read: scanning all 256 directory entries would run into the song header at $2000.
std::uint16_t findSampleStart(const SpcFile& spc, std::uint16_t songEnd) {
  const std::uint32_t page = static_cast<std::uint32_t>(spc.dsp[0x5Du]) << 8;
  std::uint32_t best = 0x10000u;
  for (int slot = 0; slot < 80; ++slot) {
    const std::uint32_t at = page + 4u * static_cast<std::uint32_t>(slot);
    if (at + 3u >= spc.aram.size()) break;
    const std::uint16_t start =
        static_cast<std::uint16_t>(spc.aram[at] | (spc.aram[at + 1u] << 8));
    if (start == 0 || start == 0xFFFFu) continue;
    if (start <= songEnd) continue;  // a stale entry inside the song cannot be a sample start
    best = std::min<std::uint32_t>(best, start);
  }
  return static_cast<std::uint16_t>(best);
}

// THE DRIVER'S SONG-START LOADER, LOCATED BY ITS OWN BYTES.
//
// The user's report is that the exported `.spc` "plays with corrupted samples and a jumbled, wrong
// sequence" while this project's decoder re-reads it exactly. The reason is the container: a `.spc`
// restores the APU's ARAM, the DSP registers and the SPC700's PC/stack, and then the driver resumes
// whatever the captured program counter was doing. The supplied FF4 base is `01 The Prelude.spc`, whose
// PC (`$10ED`) is the RTS at the end of the DSP-write routine `$10E9`, so the driver carries on from
// the base song's mid-song state: its eight live track pointers are the runtime words at dp $02..$11,
// and they still point where the BASE song was when it was captured. Replacing the bytes under those
// pointers without resetting the state makes each track read from a mid-command offset of a different
// song's stream - measured: 4 of the 8 live pointers ended up outside their own track's new span, two
// tracks ran into `End`, and the exported sequence read as a jumble.
//
// The driver's own fix for that is in the snapshot, so no zero-page state is synthesised here: at ARAM
// `$1530` (the address in every one of the FF4 snapshots in this tree) the start-song path reads the
// eight pointers at `$2000` into dp `$02..$11`, sets each channel's active flag, clears the per-track
// modulator/GAIN/note state, resets the tempo counters, keys every voice off and returns. That is the
// routine the APU command dispatcher jumps to on a start-song command; the half above it
// (`$1432-$152F`) is the port-upload receiver, which cannot run in a standalone `.spc` because nothing
// feeds the APU ports - the song bytes are already at `$2000`. Entering at `$1530` therefore reproduces
// a real song start from the file's own bytes.
//
// The loader CANNOT be entered blind: it ends in `RET`, so the base's stack must hold a return address
// the driver can continue from. The base is an unedited snapshot that was executing the driver, so its
// own stack top is, by construction, such an address; this writer checks it is inside the driver image
// (`$0800..$18FF`) and REFUSES rather than guessing if it is not. It never rewrites the stack or SP.
constexpr std::array<std::uint8_t, 16> kFf4TrackInitPattern = {
    0x8D, 0x01, 0xCB, 0x8D, 0xCD, 0x00, 0xF5, 0x00,
    0x20, 0xD4, 0x02, 0xF5, 0x01, 0x20, 0xD4, 0x03};
// The loader's own tail at loader+0x73: `CALL $1012 ; CALL $0F5B ; CALL $103F ; RET`.
constexpr std::array<std::uint8_t, 10> kFf4TrackInitTail = {
    0x3F, 0x12, 0x10, 0x3F, 0x5B, 0x0F, 0x3F, 0x3F, 0x10, 0x6F};

[[nodiscard]] Result<std::uint16_t> findFf4SongStartLoader(std::span<const std::uint8_t> aram) {
  for (std::size_t at = 0x0800; at + kFf4TrackInitPattern.size() <= 0x1900; ++at) {
    if (!std::equal(kFf4TrackInitPattern.begin(), kFf4TrackInitPattern.end(), aram.begin() + at)) continue;
    const std::size_t tail = at + 0x73;
    if (tail + kFf4TrackInitTail.size() <= aram.size() &&
        std::equal(kFf4TrackInitTail.begin(), kFf4TrackInitTail.end(), aram.begin() + tail)) {
      return {static_cast<std::uint16_t>(at), {}};
    }
  }
  return failCode<std::uint16_t>(
      Code::UnsupportedVersion,
      "the base snapshot does not carry the FF4 driver's track-init loader (the 16-byte block that reads "
      "the eight pointers at ARAM $2000 into dp $02..$11, followed at +$73 by its three CALLs and RET). A "
      ".spc resumes the APU at its stored PC, which in a captured snapshot is mid-song, so without this "
      "block the export cannot make the driver start the song from tick 0 and this writer will not guess.");
}

Result<BaseFacts> readBaseFacts(const SpcSnapshot& base, std::vector<std::string>& diagnostics) {
  BaseFacts facts;
  const std::vector<std::uint8_t> bytes = base.toBytes();

  Result<SpcFile> spc = loadSpc(bytes);
  if (!spc.ok()) return {BaseFacts{}, spc.error};
  facts.spc = std::move(spc.value);

  // THE BASE MUST BE FF4, AND MUST SAY SO BY DRIVER RATHER THAN BY FILE NAME. Two independent facts are
  // asked for: the shared probe's FF4 header shape (eight in-range pointers at $2000), and the FF4 V1
  // driver's own VCmdExec fingerprint, which `decodeSpcSong` locates and reports. The fingerprint is the
  // stronger test (docs/24 Section 1.2; measured to occur in the FF4 image and in neither FF5 nor FF6), so
  // it is the gate and the header shape is the corroboration. This matters because 35 of the 67 FF4
  // snapshots in this tree have fewer than eight ACTIVE tracks, so an unused pointer slot is 0 and the
  // eight-pointer probe alone would reject those legitimate snapshots.
  //
  // `probe.isFf5` IS NOT A NEGATIVE TEST FOR AN FF4 SNAPSHOT, measured here: the FF4 driver's own direct
  // page at $0C also parses as a plausibly spaced pointer array, so the shared probe reports isFf5 for the
  // Prelude. It is only consulted to NAME the refusal when the FF4 driver fingerprint is absent.
  const Ff5Probe probe = probeFf5Spc(facts.spc);
  const auto refuseNotFf4 = [&](const std::string& why) -> Result<BaseFacts> {
    if (probe.isFf5) {
      return failCode<BaseFacts>(
          Code::UnsupportedVersion,
          "the base snapshot is an FF5 (AKAO SNES V3) snapshot: it carries that driver's zero-page track "
          "array and NOT the FF4 V1 driver this writer must follow (" + why + "). Export needs an FF4 "
          "snapshot of the same game as the song.");
    }
    return failCode<BaseFacts>(Code::UnsupportedVersion,
                               "the base snapshot is not an FF4 (AKAO SNES V1) snapshot: " + why);
  };
  Result<Ff4Song> song = decodeSpcSong(bytes);
  if (!song.ok()) {
    return refuseNotFf4("its song header could not be decoded (" + song.error.detail + ")");
  }
  facts.song = std::move(song.value);
  if (facts.song.tracks.empty()) {
    return refuseNotFf4("it has no track pointers at ARAM " + aramText(kFf4SongHeaderAddress) +
                        " (docs/24 Section 1.1)");
  }
  if (!facts.song.tables.commandLengthFromDriver) {
    return refuseNotFf4(
        "its driver's VCmdExec fingerprint (the command-length dispatch at ARAM $0C71, docs/24 Section "
        "1.2) is absent, so there is no driver image to follow; this exporter copies the user's own driver "
        "and never writes one");
  }
  diagnostics.push_back(
      "FF4 base: title '" + facts.spc.title + "', " + std::to_string(facts.song.tracks.size()) +
      " active track(s); the FF4 V1 driver's own tables were located in the snapshot (note lengths at " +
      aramText(facts.song.tables.noteLengthAddress) + ", command widths at " +
      aramText(facts.song.tables.commandLengthAddress) + "). The eight-pointer probe at ARAM $2000 reads " +
      (probe.looksLikeFf4Header ? "yes" : "no (unused slots are zero)") + ".");

  // THE SONG-START LOADER AND THE STACK IT RETURNS THROUGH (see the block comment above the finder).
  // The check is deliberately strict and refuses rather than guessing: the loader ends in `RET`, and a
  // base whose stack top does not address the driver image is a snapshot this writer cannot start.
  Result<std::uint16_t> loader = findFf4SongStartLoader(std::span<const std::uint8_t>(facts.spc.aram));
  if (!loader.ok()) return failCode<BaseFacts>(Code::UnsupportedVersion, loader.error.detail);
  facts.songStartLoader = loader.value;
  facts.baseSp = bytes[0x2Bu];  // SPC header 0x2B: the SPC700 SP captured with the snapshot
  if (facts.baseSp > 0xEFu) {
    return failCode<BaseFacts>(
        Code::CorruptHeader,
        "the base snapshot's SPC700 SP is $" + hexText(facts.baseSp, 2) +
            " (SPC header offset 0x2B), not a usable stack pointer; the song-start loader ends in RET, so "
            "this writer needs a stack the driver can continue from and will not invent one");
  }
  const std::uint16_t returnAt = static_cast<std::uint16_t>(0x0100u + facts.baseSp + 1u);
  facts.baseStackReturn = static_cast<std::uint16_t>(facts.spc.aram[returnAt] |
                                                     (facts.spc.aram[returnAt + 1u] << 8));
  if (facts.baseStackReturn < 0x0800u || facts.baseStackReturn >= 0x1900u) {
    return failCode<BaseFacts>(
        Code::CorruptHeader,
        "the base snapshot's stack top at ARAM " + aramText(returnAt) + " is " +
            aramText(facts.baseStackReturn) +
            ", outside the FF4 driver image ($0800..$18FF); the song-start loader at " +
            aramText(facts.songStartLoader) +
            " ends in RET, and this writer will not guess where the driver should continue. Export needs a "
            ".spc captured while the FF4 driver was running.");
  }
  diagnostics.push_back(
      "FF4 song start: the driver's own track-init loader is at ARAM " + aramText(facts.songStartLoader) +
      " (its 16-byte block reads the eight pointers at $2000 into dp $02..$11 and resets the per-track "
      "state). The exported container's SPC700 PC is set to it (SPC header offsets 0x25/0x26; the base had " +
      aramText(facts.spc.pc) + "), so the driver starts the exported song from tick 0 instead of resuming "
      "the base snapshot's mid-song positions. The loader RETs to the base's own continuation at " +
      aramText(facts.baseStackReturn) + " (SP $" + hexText(facts.baseSp, 2) + ", stack at ARAM " +
      aramText(returnAt) + "); SP and the stack are left untouched.");

  // THE SONG REGION: the base's own stream starts and the end of its bytes, then the first sample.
  std::uint16_t songBase = 0xFFFFu;
  for (const std::uint16_t pointer : facts.song.trackPointers) {
    if (pointer != 0) songBase = std::min(songBase, pointer);
  }
  constexpr std::uint16_t kHeaderEnd = kFf4SongHeaderAddress + 16;
  if (songBase < kHeaderEnd) {
    return failCode<BaseFacts>(
        Code::CorruptHeader,
        "the base's first track pointer is " + aramText(songBase) + ", inside the eight-pointer header at " +
            aramText(kFf4SongHeaderAddress) + ".." + aramText(static_cast<std::uint16_t>(kHeaderEnd - 1)) +
            "; there is no song region to write into");
  }
  facts.songBase = songBase;
  std::uint32_t oldEnd = kHeaderEnd;
  for (const Ff4Track& track : facts.song.tracks) {
    for (const Ff4Event& event : track.events) {
      const std::uint32_t end = static_cast<std::uint32_t>(event.address) + 1u + event.operandBytes;
      oldEnd = std::max<std::uint32_t>(oldEnd, std::min<std::uint32_t>(end, 0xFFFFu));
    }
  }
  facts.oldEnd = static_cast<std::uint16_t>(std::min<std::uint32_t>(oldEnd, 0xFFFFu));

  std::uint16_t sampleStart = findSampleStart(facts.spc, facts.oldEnd);
  std::string limitSource =
      "the first sample start in the S-DSP sample directory (DIR page " +
      aramText(static_cast<std::uint16_t>(static_cast<std::uint32_t>(facts.spc.dsp[0x5Du]) << 8)) +
      ", entries 0..79)";
  if (sampleStart == 0) {
    // No sample entry at all is a strange snapshot, but it is not this writer's job to invent one: the
    // resident boot sample block is the lowest data every FF4 snapshot has, so stop below it and say so.
    sampleStart = 0xC000;
    limitSource = "a conservative 0xC000 (no sample directory entry was found), below the resident boot "
                  "sample block at $CA70";
    diagnostics.push_back(
        "no sample start was found in the base's S-DSP sample directory: the song region is capped at " +
        aramText(sampleStart) + " and the cap is reported rather than assumed to be exact");
  }
  if (static_cast<std::uint32_t>(facts.oldEnd) > sampleStart) {
    return failCode<BaseFacts>(
        Code::CorruptHeader,
        "the base's own song bytes end at " + aramText(facts.oldEnd) +
            " but the first sample begins at " + aramText(sampleStart) +
            ": the song region is not free, and this writer will not write over a sample bank");
  }
  facts.limit = sampleStart;
  facts.limitSource = limitSource;

  // THE FREE SPANS. The user, 2026-10-19: a re-export of an imported song said "out of memory" although
  // only the sequence changed - the base's own song region (4080 bytes for the supplied FF4 snapshot) was
  // smaller than the edited model, and the writer would not spill past it because the next byte is a sample.
  // The base's own song bytes are dead once the export replaces them, and the ARAM between the sample bank
  // and the echo ring is unused, so both are usable for track streams. What is NOT usable is any byte a
  // sample occupies: the sample intervals are walked from the base's own DSP directory (each BRR block is
  // 9 bytes, the END flag is header bit 0), and the driver image / tables / zero page below the first sample
  // stay off limits, as does the echo ring at DSP $6D.
  {
    const std::uint32_t echoBase =
        static_cast<std::uint32_t>(facts.spc.dsp[0x6Du]) << 8;  // 0 when the register is 0
    const std::uint32_t stop = echoBase > sampleStart && echoBase < 0x10000u ? echoBase : 0xFFFFu;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> busy;
    busy.emplace_back(0u, sampleStart);  // driver image, tables, zero page and the base's own song bytes
    if (stop < 0xFFFFu) busy.emplace_back(stop, 0xFFFFu);
    const std::uint32_t page = static_cast<std::uint32_t>(facts.spc.dsp[0x5Du]) << 8;
    std::vector<std::uint32_t> sampleStarts;
    for (int slot = 0; slot < 80; ++slot) {
      const std::uint32_t at = page + 4u * static_cast<std::uint32_t>(slot);
      if (at + 3u >= facts.spc.aram.size()) break;
      const std::uint16_t start =
          static_cast<std::uint16_t>(facts.spc.aram[at] | (facts.spc.aram[at + 1u] << 8));
      if (start == 0 || start == 0xFFFFu || start < sampleStart || start >= stop) continue;
      sampleStarts.push_back(start);
    }
    std::sort(sampleStarts.begin(), sampleStarts.end());
    sampleStarts.erase(std::unique(sampleStarts.begin(), sampleStarts.end()), sampleStarts.end());
    for (const std::uint32_t start : sampleStarts) {
      // WALK THE BRR to its END block: the directory gives a start, never an end, and a guess at the end is
      // exactly how a writer would clip a sample's tail.
      std::uint32_t pos = start;
      while (pos + 9u <= facts.spc.aram.size() && pos < stop) {
        const std::uint8_t header = facts.spc.aram[pos];
        pos += 9u;
        if ((header & 0x01u) != 0u) break;  // END
      }
      if (pos > stop) pos = stop;
      if (pos > start) busy.emplace_back(start, pos);
    }
    std::sort(busy.begin(), busy.end());
    std::uint32_t cursor = sampleStart;
    for (const auto& [start, end] : busy) {
      if (start > cursor) {
        const std::uint32_t gapEnd = std::min<uint32_t>(start, 0xFFFFu);
        if (gapEnd > cursor + 32u) {
          facts.freeRanges.emplace_back(static_cast<std::uint16_t>(cursor),
                                        static_cast<std::uint16_t>(gapEnd));
        }
      }
      cursor = std::max(cursor, end);
    }
    if (cursor < stop && stop - cursor > 32u) {
      facts.freeRanges.emplace_back(static_cast<std::uint16_t>(cursor),
                                    static_cast<std::uint16_t>(stop));
    }
  }

  facts.presets = readFf4PresetPrograms(std::span<const std::uint8_t>(facts.spc.aram));
  if (facts.presets.empty()) {
    diagnostics.push_back(
        "the base does not carry the driver's $DC level-program table at ARAM $1D00/$F900: an envelope's "
        "instant-to-GAIN program cannot be re-emitted, and a model carrying the converter's 0xA3/0xA8/0xA9 "
        "expansion is written as $F2 volume commands instead");
  }

  // The converter-inverse hints: the base's own $DC and $DD commands per track, in walk order.
  facts.dcHints.assign(facts.song.tracks.size(), {});
  facts.ddHints.assign(facts.song.tracks.size(), {});
  facts.panHints.assign(facts.song.tracks.size(), {});
  for (std::size_t t = 0; t < facts.song.tracks.size(); ++t) {
    for (const Ff4Event& event : facts.song.tracks[t].events) {
      if (event.opcode == 0xDC) facts.dcHints[t].push_back(ConversionHint{event.tick, event.raw[0]});
      if (event.opcode == 0xDD) facts.ddHints[t].push_back(ConversionHint{event.tick, event.raw[0]});
      if (event.opcode == 0xF3) {
        PanHint hint;
        hint.tick = event.tick;
        hint.length = static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8));
        hint.target = event.raw[2];
        facts.panHints[t].push_back(hint);
      }
    }
  }

  char region[256];
  std::snprintf(region, sizeof(region),
                "FF4 song region: %s..%s of which the base's own song used %s; %s begins at %s, so %u "
                "byte(s) are writable.",
                aramText(facts.songBase).c_str(),
                aramText(static_cast<std::uint16_t>(facts.limit - 1)).c_str(),
                aramText(facts.oldEnd).c_str(), limitSource.c_str(), aramText(facts.limit).c_str(),
                static_cast<unsigned>(facts.limit - facts.songBase));
  diagnostics.push_back(region);
  return {std::move(facts), {}};
}

// =====================================================================================================
// ONE TRACK OF MODEL EVENTS -> V1 BYTECODE
// =====================================================================================================
struct EncoderContext {
  const BaseFacts& facts;
  const SpcExportOptions& options;
  std::vector<std::string>& diagnostics;
  // True when the model came from an AKAO (FF7-shaped) source, which is the only source whose `0xEE`
  // is the unconditional Jump this writer translates into FF4's `$E0 0`/`$F0` playback loop.
  bool translatePlaybackJump = false;
  // Every $DB operand the encoder actually wrote, so the per-slot tuning write ($FF40+operand) covers
  // exactly the programs the exported sequence can reach.
  std::array<bool, 256> writtenProgramOperands{};
  int jumpLoopsWritten = 0;
  int mappedPrograms = 0;
  int identityPrograms = 0;
  int belowForty = 0;
  int dcPresetRecovered = 0;
  int dcFallbackGroups = 0;
  int ddFromBase = 0;
  int ddFitted = 0;
};

class TrackEncoder {
 public:
  TrackEncoder(EncoderContext& context, std::size_t trackIndex, bool foldEnabled)
      : ctx_(context), trackIndex_(trackIndex), foldEnabled_(foldEnabled) {}

  void encode(const akao::Track& track);
  [[nodiscard]] const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }
  [[nodiscard]] int notes() const noexcept { return notesWritten_; }
  [[nodiscard]] int events() const noexcept { return eventsWritten_; }
  [[nodiscard]] int dropped() const noexcept { return dropped_; }

 private:
  // --- byte emitters -------------------------------------------------------------------------------
  void pushByte(std::uint8_t value) { bytes_.push_back(value); }
  // Every command's bytes are recorded, because the encoder compresses the unrolled counted loops the
  // converter expanded: a block of commands that repeats verbatim is written ONCE inside `$E0 count`..`$F0`
  // (see foldRepeats). The record is the block boundary the fold needs.
  struct EncodedCommand {
    std::uint32_t offset = 0;
    std::uint8_t length = 0;
    std::uint8_t opcode = 0;
    std::array<std::uint8_t, 3> operands{};
  };
  void recordCommand(std::uint8_t opcode, const std::uint8_t* operands, int operandsCount) {
    EncodedCommand command;
    command.offset = static_cast<std::uint32_t>(bytes_.size());
    command.length = static_cast<std::uint8_t>(1 + operandsCount);
    command.opcode = opcode;
    for (int i = 0; i < operandsCount && i < 3; ++i) {
      command.operands[static_cast<std::size_t>(i)] = operands[i];
    }
    commands_.push_back(command);
  }
  void emitCommand(std::uint8_t opcode, std::uint8_t a = 0, std::uint8_t b = 0, std::uint8_t c = 0,
                   int operands = 0) {
    const std::array<std::uint8_t, 3> raw{a, b, c};
    recordCommand(opcode, raw.data(), operands);
    pushByte(opcode);
    if (operands > 0) pushByte(a);
    if (operands > 1) pushByte(b);
    if (operands > 2) pushByte(c);
    ++eventsWritten_;
  }
  void emitNoteOpcode(int noteIndex, int durationIndex) {
    const int opcode = noteIndex * kFf4NoteIndexCount + durationIndex;
    recordCommand(static_cast<std::uint8_t>(opcode), nullptr, 0);
    pushByte(static_cast<std::uint8_t>(opcode));
    ++eventsWritten_;
  }
  void emitRest(int durationIndex) { emitNoteOpcode(kFf4RestIndex, durationIndex); }
  void emitTie(int durationIndex) { emitNoteOpcode(kFf4TieIndex, durationIndex); }
  void foldRepeats();

  // --- time ----------------------------------------------------------------------------------------
  int durationIndexFor(int ticks) const;
  std::vector<int> splitTicks(int ticks) const;
  bool advanceTo(std::int64_t tick);
  void emitRestSpan(int ticks);
  void emitTieSpan(int ticks);
  void emitNoteSpan(int key, int ticks);

  // --- the inverse commands -----------------------------------------------------------------------
  void ensureOctave(int key);
  void emitVolumeSet(int expression);
  void emitVolumeFade(int length, int expression);
  void emitPanSetOrFade(std::int64_t tick, int length, int panOperand);
  void emitTempo(int length, std::uint16_t period);
  void emitSlide(std::int64_t tick, int delay, int length, int semitones);
  void emitModulator(std::int64_t tick, std::uint8_t opcode, const std::uint8_t* raw, int operands);
  void emitDcGroup(const std::vector<akao::Event>& events, std::size_t* index);
  void emitBake(const std::vector<akao::Event>& events, std::size_t* index);
  void emitGainRate(int rate, const char* why);
  void emitGainEngage(std::int64_t tick);
  // The envelope events of one tick are a single state change: FF4 has ONE GAIN byte, so the LAST field the
  // model changes at that tick is what can be written. `flushGain` writes it when the tick's envelope run
  // ends (the next non-envelope event, a tick change, or the end of the track), which is also what keeps a
  // model carrying a whole ADSR block from emitting one $DD per field.
  void flushGain();
  // The model's own playback loop (a backward `0xEE Jump`, or the baked track's `loops`/`loopPoint`),
  // translated into FF4's `$E0 0` .. `$F0`.
  void findPlaybackLoop(const akao::Track& track);

  // --- diagnostics ---------------------------------------------------------------------------------
  void report(std::string line);
  void countDrop(std::uint8_t opcode, const char* reason);
  void finish();

  EncoderContext& ctx_;
  std::size_t trackIndex_ = 0;
  bool foldEnabled_ = false;
  std::vector<std::uint8_t> bytes_;
  std::vector<EncodedCommand> commands_;
  std::int64_t clock_ = 0;
  int octave_ = kFf4OctaveStart;
  bool octaveStated_ = false;
  int notesWritten_ = 0;
  int eventsWritten_ = 0;
  int dropped_ = 0;

  // The bake's one output: the last $DD rate written for this track.
  int lastGainRate_ = -1;
  bool dcEmitted_ = false;
  // The model's envelope state, for the non-converter ADSR path.
  int attackRate_ = -1;
  int decayField_ = -1;
  int sustainLevel_ = -1;
  int sustainRate_ = -1;
  int releaseRate_ = -1;
  int sustainMode_ = -1;
  int releaseMode_ = -1;
  enum class GainStage { None, Release, Decay, Sustain, Hold };
  GainStage stage_ = GainStage::None;
  bool engageTried_ = false;
  int engagePreset_ = -2;  // -2 = not looked up, -1 = none
  // The pending GAIN write for the current envelope run (see flushGain).
  int pendingGainRate_ = -1;
  bool pendingGainEngage_ = false;
  const char* pendingGainWhy_ = nullptr;
  std::int64_t lastEnvelopeTick_ = std::numeric_limits<std::int64_t>::min();

  // The model's slur state (0xCC/0xCD): V1 cannot hold a voice across a note boundary.
  bool slurArmed_ = false;
  // Whether the export has armed `$D6` without disarming it with `$E6` (see the note branch of encode()).
  bool slideArmedEmitted_ = false;

  // THE MODEL'S PLAYBACK LOOP, when the source is a native FF7 song: exactly one unconditional `0xEE`
  // Jump whose target is an event of THIS track at or before the jump. FF4's own form is `$E0 0` at the
  // target event and `$F0` at the jump (docs/24 Section 2.1), written by encode() at those two indexes.
  bool loopTranslation_ = false;
  std::size_t loopStartIndex_ = 0;
  std::size_t loopJumpIndex_ = 0;
  bool loopStartEmitted_ = false;
  std::int32_t loopStartTick_ = 0;
  std::int32_t loopJumpTick_ = 0;

  // Hints into the base's own commands, consumed monotonically.
  std::size_t dcHintCursor_ = 0;
  std::size_t ddHintCursor_ = 0;
  std::size_t panHintCursor_ = 0;
  [[nodiscard]] const PanHint* panHintAt(std::int32_t tick) {
    if (trackIndex_ >= ctx_.facts.panHints.size()) return nullptr;
    const std::vector<PanHint>& hints = ctx_.facts.panHints[trackIndex_];
    while (panHintCursor_ < hints.size() && hints[panHintCursor_].tick < tick) ++panHintCursor_;
    if (panHintCursor_ < hints.size() && hints[panHintCursor_].tick == tick) {
      return &hints[panHintCursor_++];
    }
    return nullptr;
  }

  // Counters for the per-track report.
  int keyClamped_ = 0;
  int slurNotes_ = 0;
  int slurPitchLost_ = 0;
  int attackLost_ = 0;
  int sustainLevelLost_ = 0;
  int sustainModeLost_ = 0;
  int releaseModeLost_ = 0;
  int resetLost_ = 0;
  int compressed_ = 0;
  int gapLeft_ = 0;
  int volumeRounding_ = 0;
  int panRounding_ = 0;
  int slideGroups_ = 0;
  int loopPassCounts_ = 0;
  std::array<int, 256> dropCounts_{};
  std::array<const char*, 256> dropReasons_{};
  bool terminated_ = false;
  bool loopOpened_ = false;

  [[nodiscard]] std::string prefix() const {
    return "FF4 track " + std::to_string(trackIndex_ + 1) + ": ";
  }
};

void TrackEncoder::report(std::string line) { ctx_.diagnostics.push_back(prefix() + std::move(line)); }

void TrackEncoder::countDrop(std::uint8_t opcode, const char* reason) {
  ++dropped_;
  ++dropCounts_[opcode];
  dropReasons_[opcode] = reason;
}

int TrackEncoder::durationIndexFor(int ticks) const {
  const std::vector<std::uint16_t>& ladder = ctx_.facts.song.tables.noteLengths;
  for (std::size_t i = 0; i < ladder.size(); ++i) {
    if (static_cast<int>(ladder[i]) == ticks) return static_cast<int>(i);
  }
  return -1;
}

// Exact decomposition of an arbitrary tick count into the base driver's note lengths, fewest pieces first
// and then largest-first, so a split note's head is the longest piece. The base's own ladder is used (a
// snapshot whose driver table differs from the documented one must still be written with its own values).
std::vector<int> TrackEncoder::splitTicks(int ticks) const {
  std::vector<int> parts;
  if (ticks <= 0) return parts;
  const std::vector<std::uint16_t>& ladder = ctx_.facts.song.tables.noteLengths;
  int largest = 0;
  for (const std::uint16_t value : ladder) largest = std::max(largest, static_cast<int>(value));
  if (largest <= 0) return parts;
  int remaining = ticks;
  while (remaining > 1024) {
    parts.push_back(largest);
    remaining -= largest;
  }
  if (remaining <= 0) return parts;
  std::vector<int> count(static_cast<std::size_t>(remaining) + 1u, -1);
  std::vector<int> pick(static_cast<std::size_t>(remaining) + 1u, -1);
  count[0] = 0;
  for (int t = 1; t <= remaining; ++t) {
    for (std::size_t i = 0; i < ladder.size(); ++i) {
      const int value = static_cast<int>(ladder[i]);
      if (value > t) continue;
      const int previous = count[static_cast<std::size_t>(t - value)];
      if (previous < 0) continue;
      const int candidate = previous + 1;
      if (count[static_cast<std::size_t>(t)] < 0 || candidate < count[static_cast<std::size_t>(t)]) {
        count[static_cast<std::size_t>(t)] = candidate;
        pick[static_cast<std::size_t>(t)] = static_cast<int>(i);
      }
    }
  }
  if (count[static_cast<std::size_t>(remaining)] < 0) return {};
  std::vector<int> tail;
  for (int t = remaining; t > 0;) {
    const int index = pick[static_cast<std::size_t>(t)];
    if (index < 0) return {};
    tail.push_back(static_cast<int>(ladder[static_cast<std::size_t>(index)]));
    t -= tail.back();
  }
  std::sort(tail.begin(), tail.end(), [](int a, int b) { return a > b; });
  parts.insert(parts.end(), tail.begin(), tail.end());
  return parts;
}

// Advance the target clock to `tick`, filling the gap with rests. V1's clock moves only on note/tie/rest
// bytes, so an event that the model places in a silent gap needs the gap written as rests. A gap of 1 or 2
// ticks cannot be written at all (the shortest FF4 length is 3) and is named rather than smoothed over.
bool TrackEncoder::advanceTo(std::int64_t tick) {
  bool exact = true;
  while (clock_ < tick) {
    const std::int64_t gap = tick - clock_;
    const std::vector<int> parts = splitTicks(static_cast<int>(std::min<std::int64_t>(gap, 1 << 20)));
    if (!parts.empty()) {
      for (const int part : parts) {
        const int index = durationIndexFor(part);
        if (index < 0) break;
        emitRest(index);
        clock_ += part;
      }
      continue;
    }
    // The ladder cannot sum to the gap: take the largest length that fits and leave the rest for the next
    // step, which fills it or reports it. A gap of 1 or 2 can never be written.
    int best = 0;
    for (const std::uint16_t value : ctx_.facts.song.tables.noteLengths) {
      if (static_cast<std::int64_t>(value) <= gap) best = std::max(best, static_cast<int>(value));
    }
    if (best < 3) {
      ++gapLeft_;
      exact = false;
      break;
    }
    const int index = durationIndexFor(best);
    if (index < 0) break;
    emitRest(index);
    clock_ += best;
    ++gapLeft_;
    exact = false;
  }
  return exact;
}

void TrackEncoder::emitRestSpan(int ticks) {
  const std::vector<int> parts = splitTicks(ticks);
  if (parts.empty()) {
    ++gapLeft_;
    return;
  }
  for (const int part : parts) {
    const int index = durationIndexFor(part);
    if (index < 0) {
      ++gapLeft_;
      return;
    }
    emitRest(index);
    clock_ += part;
  }
}

void TrackEncoder::emitTieSpan(int ticks) {
  const std::vector<int> parts = splitTicks(ticks);
  if (parts.empty()) return;
  for (const int part : parts) {
    const int index = durationIndexFor(part);
    if (index < 0) return;
    emitTie(index);
    clock_ += part;
  }
}

void TrackEncoder::ensureOctave(int key) {
  const int clamped = std::clamp(key, 0, 191);
  if (clamped != key) ++keyClamped_;
  const int octave = clamped / 12;
  if (octaveStated_ && octave == octave_) return;
  const int delta = octaveStated_ ? octave - octave_ : 0;
  if (octaveStated_ && delta == 1) {
    // FF4's own octave-up/down are ONE byte; `$DA` re-states the register in two. The source used them, and
    // so does this encoder, which is both smaller and what a re-decode reads identically.
    emitCommand(0xE1);
  } else if (octaveStated_ && delta == -1) {
    emitCommand(0xE2);
  } else {
    emitCommand(0xDA, static_cast<std::uint8_t>(octave), 0, 0, 1);
  }
  octave_ = octave;
  octaveStated_ = true;
}

void TrackEncoder::emitNoteSpan(int key, int ticks) {
  const int safeTicks = std::max(ticks, 1);
  const int index = durationIndexFor(safeTicks);
  if (index >= 0) {
    ensureOctave(key);
    const int clamped = std::clamp(key, 0, 191);
    emitNoteOpcode(clamped % 12, index);
    ++notesWritten_;
    clock_ += safeTicks;
    return;
  }
  // Not one of the driver's fifteen lengths: write the note as a head plus ties (a rest run as rests), so
  // the clock still advances by EXACTLY the model's span. The sounding length loses two ticks per piece
  // (each FF4 note/tie cuts two), which is reported only when the split has more than one piece.
  const std::vector<int> parts = splitTicks(safeTicks);
  if (parts.empty()) {
    int best = 0;
    for (const std::uint16_t value : ctx_.facts.song.tables.noteLengths) {
      if (static_cast<std::int64_t>(value) <= safeTicks) best = std::max(best, static_cast<int>(value));
    }
    if (best <= 0) {
      ++gapLeft_;
      return;
    }
    ensureOctave(key);
    emitNoteOpcode(std::clamp(key, 0, 191) % 12, durationIndexFor(best));
    ++notesWritten_;
    clock_ += best;
    ++gapLeft_;
    return;
  }
  bool first = true;
  for (const int part : parts) {
    const int partIndex = durationIndexFor(part);
    if (partIndex < 0) break;
    if (first) {
      ensureOctave(key);
      emitNoteOpcode(std::clamp(key, 0, 191) % 12, partIndex);
      ++notesWritten_;
      first = false;
    } else {
      emitTie(partIndex);
    }
    clock_ += part;
  }
}

void TrackEncoder::emitVolumeSet(int expression) {
  const int volume = std::clamp(expression * 2, 0, 255);
  if (volume != expression * 2) ++volumeRounding_;
  emitCommand(0xF2, 0, 0, static_cast<std::uint8_t>(volume), 3);
}

void TrackEncoder::emitVolumeFade(int length, int expression) {
  const int volume = std::clamp(expression * 2, 0, 255);
  if (volume != expression * 2) ++volumeRounding_;
  const int clamped = std::clamp(length, 1, 0xFFFF);
  emitCommand(0xF2, static_cast<std::uint8_t>(clamped & 0xFF),
              static_cast<std::uint8_t>((clamped >> 8) & 0xFF), static_cast<std::uint8_t>(volume), 3);
}

// FF4 pan is a 0..255 byte; the converter wrote `(byte*127 + 127) / 255` into the model's 0..127 pan. The
// inverse cannot be exact for every byte, so the target byte nearest the model's pan is chosen (and the
// case where that is not a round-trip is counted).
void TrackEncoder::emitPanSetOrFade(std::int64_t tick, int length, int panOperand) {
  (void)tick;
  const int wanted = std::clamp(panOperand, 0, 127);
  int best = 0;
  int bestError = 0x7FFFFFFF;
  for (int candidate = 0; candidate <= 255; ++candidate) {
    const int mapped = (candidate * 127 + 127) / 255;
    const int error = std::abs(mapped - wanted) * 1000 + std::abs(candidate * 127 - wanted * 255);
    if (error < bestError) {
      bestError = error;
      best = candidate;
    }
  }
  if ((best * 127 + 127) / 255 != wanted) ++panRounding_;
  if (length <= 0) {
    emitCommand(0xF3, 0, 0, static_cast<std::uint8_t>(best), 3);
  } else {
    const int clamped = std::clamp(length, 1, 0xFFFF);
    emitCommand(0xF3, static_cast<std::uint8_t>(clamped & 0xFF),
                static_cast<std::uint8_t>((clamped >> 8) & 0xFF), static_cast<std::uint8_t>(best), 3);
  }
}

void TrackEncoder::emitTempo(int length, std::uint16_t period) {
  const double bpm = ff7BpmForPeriod(period);
  int best = 1;
  double bestError = std::numeric_limits<double>::infinity();
  for (int tempo = 1; tempo <= 255; ++tempo) {
    const double candidate = ff4TempoToBpm(tempo);
    const double error = std::fabs(candidate - bpm);
    if (error < bestError) {
      bestError = error;
      best = tempo;
    }
  }
  const int clampedLength = std::clamp(length, 0, 0xFFFF);
  emitCommand(0xD2, static_cast<std::uint8_t>(clampedLength & 0xFF),
              static_cast<std::uint8_t>((clampedLength >> 8) & 0xFF), static_cast<std::uint8_t>(best), 3);
}

void TrackEncoder::emitSlide(std::int64_t tick, int delay, int length, int semitones) {
  (void)tick;
  if (length <= 0) {
    emitCommand(0xD6, static_cast<std::uint8_t>(std::clamp(delay, 0, 255)), static_cast<std::uint8_t>(0),
                static_cast<std::uint8_t>(0), 2);
  } else {
    emitCommand(0xD6, static_cast<std::uint8_t>(std::clamp(delay, 0, 255)),
                static_cast<std::uint8_t>(std::clamp(length, 0, 255)),
                static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(semitones, -128, 127))), 3);
  }
}

// 0xB4/0xB8/0xBC (and their depth pairs) -> $D8/$D7/$D9. The rate inverse uses the converter's own law:
// its emitted code C renders at 243.858 / (C * 2) Hz (the shape's loop length is part of the rate law,
// docs/82 Section 1.1 as used by akakao_snes_v1.cpp), while FF4's law is 107 / (operand2 >> 1) Hz, so the
// operand is 2 * round(107 / Hz). The delay operand is the converter's `operand1 + 1`, so one is removed.
void TrackEncoder::emitModulator(std::int64_t tick, std::uint8_t opcode, const std::uint8_t* raw,
                                 int operands) {
  (void)tick;
  constexpr double kLfoStepHz = 243.858;
  constexpr double kFf4VibratoRateK = 107.0;
  const int delay = operands > 0 ? std::max(0, static_cast<int>(raw[0]) - 1) : 0;
  int rateOperand = 0;
  if (operands > 1 && raw[1] != 0) {
    const double hz = kLfoStepHz / (2.0 * static_cast<double>(raw[1]));
    const int divisor = static_cast<int>(std::lround(kFf4VibratoRateK / hz));
    if (divisor <= 0) {
      rateOperand = 0;
    } else if (divisor > 127) {
      rateOperand = 254;
    } else {
      rateOperand = divisor * 2;
    }
  }
  const int depth = operands > 2 ? raw[2] : 0;
  if (opcode == 0xB4) {
    if (depth > 0) {
      emitCommand(0xD8, static_cast<std::uint8_t>(std::clamp(delay, 0, 255)),
                  static_cast<std::uint8_t>(std::clamp(rateOperand, 0, 255)),
                  static_cast<std::uint8_t>(depth), 3);
    }
  } else if (opcode == 0xB8) {
    if (depth > 0) {
      emitCommand(0xD7, static_cast<std::uint8_t>(std::clamp(delay, 0, 255)),
                  static_cast<std::uint8_t>(std::clamp(rateOperand, 0, 255)),
                  static_cast<std::uint8_t>(depth), 3);
    }
  } else {  // 0xBC: the converter passed the FF4 rate operand through unchanged; the delay is not in the model
    emitCommand(0xD9, 0, static_cast<std::uint8_t>(raw[0] & 0xFF),
                static_cast<std::uint8_t>(depth), 3);
  }
}

void TrackEncoder::emitGainRate(int rate, const char* why) {
  const int clamped = std::clamp(rate, 0, kMaxGainRate);
  if (clamped == lastGainRate_) return;
  emitCommand(0xDD, static_cast<std::uint8_t>(clamped), 0, 0, 1);
  lastGainRate_ = clamped;
  report(std::string("$DD GainRelease ") + std::to_string(clamped) + " (" + why + ")");
}

void TrackEncoder::emitGainEngage(std::int64_t tick) {
  (void)tick;
  if (dcEmitted_) return;
  if (engagePreset_ == -2) engagePreset_ = gainEngagePresetIndex(ctx_.facts.presets);
  if (engagePreset_ < 0) return;
  emitCommand(0xDC, static_cast<std::uint8_t>(engagePreset_), 0, 0, 1);
  dcEmitted_ = true;
  report("$DC " + std::to_string(engagePreset_) +
         ": the driver's instant-to-GAIN level program, so the baked GAIN decay applies while the note is "
         "held (docs/45 Section 4.2)");
}

// The converter's `$DC` expansion, inverted. The model's A3+A8 (+A9 chain) is matched against the base
// driver's own level programs; a match is written back as `$DC <preset>`. No match falls back to `$F2`
// writes, and a fade whose tick has not been reached yet cannot be placed (V1's clock only moves on notes,
// ties and rests), so that loss is counted.
// THE MODEL'S LEVELS ARE THE CARTRIDGE'S MULTIPLIED BY THE TRACK'S LEVEL (`$134E`), so the 0xDC group
// is matched on SHAPE: every target as a fraction of the start. Comparing absolute values would fail
// every track whose own volume is not full - which is most of them - and the group would then be written
// as ordinary `$F2` fades, which consume time in the FF4 stream.
bool dcExpansionMatches(const DcExpansion& expansion, int modelStart,
                        const std::vector<DcFade>& modelFades) {
  if (expansion.start == 0 || modelStart == 0) return false;
  if (expansion.fades.size() != modelFades.size()) return false;
  const double scale = static_cast<double>(modelStart) / static_cast<double>(expansion.start);
  for (std::size_t i = 0; i < modelFades.size(); ++i) {
    if (expansion.fades[i].length != modelFades[i].length) return false;
    const double expected = static_cast<double>(expansion.fades[i].target) * scale;
    if (std::fabs(expected - static_cast<double>(modelFades[i].target)) > 1.5) return false;
  }
  return true;
}

void TrackEncoder::emitDcGroup(const std::vector<akao::Event>& events, std::size_t* index) {
  const std::size_t at = *index;
  const akao::Event& volume = events[at];
  const akao::Event& expression = events[at + 1u];
  // THE EFFECTIVE LEVEL: Volume x Expression, the two dimensions the model keeps separate and FF4 has
  // as one byte. `start` is what the rest of this function compares against the cartridge's programs and
  // writes into `$F2`, so it must be the product - not the Volume alone, which is 127 on every track and
  // was why an exported song lost the track's own scaling.
  const int start = static_cast<int>(
      (static_cast<int>(volume.raw[0]) * static_cast<int>(expression.raw[0]) + 63) / 127);
  advanceTo(volume.tick);
  std::vector<DcFade> modelFades;
  std::vector<akao::Event> fadeEvents;
  std::size_t next = at + 2u;
  std::int64_t fadeTick = volume.tick;
  while (next < events.size() && events[next].opcode == 0xA9) {
    DcFade fade;
    fade.length = static_cast<int>(events[next].raw[0]);
    fade.target = static_cast<int>(events[next].raw[1]);
    modelFades.push_back(fade);
    fadeEvents.push_back(events[next]);
    fadeTick += fade.length;
    ++next;
  }
  (void)fadeTick;
  // 1. The base's own $DC at this tick, in stream order: exact recovery for a model that came from this
  //    snapshot. It is used only when its expansion really is what the model carries.
  if (trackIndex_ < ctx_.facts.dcHints.size()) {
    const std::vector<ConversionHint>& hints = ctx_.facts.dcHints[trackIndex_];
    while (dcHintCursor_ < hints.size() && hints[dcHintCursor_].tick < volume.tick) ++dcHintCursor_;
    if (dcHintCursor_ < hints.size() && hints[dcHintCursor_].tick == volume.tick) {
      const int candidate = hints[dcHintCursor_].operand;
      for (const Ff4PresetProgram& program : ctx_.facts.presets) {
        if (program.index != candidate) continue;
        const DcExpansion expansion = expandDcProgram(program.levels);
        const bool matches = dcExpansionMatches(expansion, start, modelFades);
        if (matches) {
          emitCommand(0xDC, static_cast<std::uint8_t>(candidate), 0, 0, 1);
          dcEmitted_ = true;
          ++ctx_.dcPresetRecovered;
          ++dcHintCursor_;
          *index = next;
          return;
        }
      }
    }
  }
  // 2. Any program in the base's table whose expansion is the model's.
  int bestIndex = -1;
  std::size_t bestSize = std::numeric_limits<std::size_t>::max();
  for (const Ff4PresetProgram& program : ctx_.facts.presets) {
    const DcExpansion expansion = expandDcProgram(program.levels);
    const bool matches = dcExpansionMatches(expansion, start, modelFades);
    if (!matches) continue;
    if (bestIndex < 0 || program.levels.size() < bestSize) {
      bestIndex = program.index;
      bestSize = program.levels.size();
    }
  }
  if (bestIndex >= 0) {
    emitCommand(0xDC, static_cast<std::uint8_t>(bestIndex), 0, 0, 1);
    dcEmitted_ = true;
    ++ctx_.dcPresetRecovered;
    *index = next;
    return;
  }
  // 3. No program matches: write the volume/expression as $F2 commands.
  ++ctx_.dcFallbackGroups;
  emitVolumeSet(start);
  for (std::size_t i = 0; i < modelFades.size(); ++i) {
    if (fadeEvents[i].tick == clock_) {
      emitVolumeFade(modelFades[i].length, modelFades[i].target);
    } else {
      countDrop(0xA9, "an expansion fade at a future tick cannot be placed without its $DC program");
    }
  }
  *index = next;
}

// THE BAKE. Handles an ADSR-class event (0xAD..0xB3, 0xB0, 0xB7, 0xBB, 0xBF) and writes the one command
// FF4 has for it: `$DD GainRelease`, whose operand is the driver's GAIN rate (table $18C0, docs/27
// Section 2). The model's envelope stages share that one byte on the target, so the stage last changed wins
// and every conversion is named in this track's report.
void TrackEncoder::emitBake(const std::vector<akao::Event>& events, std::size_t* index) {
  const std::size_t at = *index;
  const akao::Event& event = events[at];
  const std::size_t size = events.size();

  // The envelope events of one tick are ONE state change (FF4 has a single GAIN byte): flush the previous
  // tick's decision when the tick moves, and let the run's last field decide.
  if (event.tick != lastEnvelopeTick_) {
    flushGain();
    lastEnvelopeTick_ = event.tick;
  }

  if (event.opcode == 0xB0) {
    // The converter's `$DD` fold: 0xB0 {decay 0x0F, sustain level 0x0F} + 0xBB + 0xB1 + 0xB2 {4}. Recognised
    // as one group so the ORIGINAL rate can be read back from the base's own $DD at this tick.
    const bool folded = at + 3u < size && events[at + 1u].opcode == 0xBB &&
                        events[at + 2u].opcode == 0xB1 && events[at + 3u].opcode == 0xB2 &&
                        events[at + 1u].tick == event.tick && events[at + 2u].tick == event.tick &&
                        events[at + 3u].tick == event.tick &&
                        events[at + 1u].raw[0] != 0 && (event.raw[0] & kPsxFieldMask) == kPsxFieldMask &&
                        (event.raw[1] & kPsxFieldMask) == kPsxFieldMask;
    if (folded) {
      const int sustainRate = static_cast<int>(events[at + 2u].raw[0]);
      int rate = -1;
      const char* source = "fitted from the model's sustain rate (the base has no $DD at this tick)";
      if (trackIndex_ < ctx_.facts.ddHints.size()) {
        const std::vector<ConversionHint>& hints = ctx_.facts.ddHints[trackIndex_];
        while (ddHintCursor_ < hints.size() && hints[ddHintCursor_].tick < event.tick) ++ddHintCursor_;
        if (ddHintCursor_ < hints.size() && hints[ddHintCursor_].tick == event.tick) {
          rate = hints[ddHintCursor_].operand & 0xFF;
          ddHintCursor_++;
          ++ctx_.ddFromBase;
          source = "restored from the base's own $DD at the same tick";
        }
      }
      if (rate < 0) {
        rate = sustainRate == kPsxRateMask
                   ? 0
                   : static_cast<int>(gainRateForPsxSustainRate(sustainRate));
        ++ctx_.ddFitted;
      }
      advanceTo(event.tick);
      flushGain();
      emitGainRate(rate, source);
      *index = at + 4u;
      return;
    }
  }

  advanceTo(event.tick);
  switch (event.opcode) {
    case 0xAD:
      attackRate_ = static_cast<int>(event.raw[0] & kPsxRateMask);
      ++attackLost_;
      break;
    case 0xAE:
      decayField_ = static_cast<int>(event.raw[0] & kPsxFieldMask);
      stage_ = GainStage::Decay;
      break;
    case 0xAF: {
      sustainLevel_ = static_cast<int>(event.raw[0] & kPsxFieldMask);
      if (sustainLevel_ >= 8) {
        stage_ = GainStage::Hold;
      } else {
        stage_ = GainStage::Decay;
      }
      // Only the two ends are exact: 100 % is FF4's GAIN hold and 0 % is a decay to silence. Anything
      // between them is a floor FF4 cannot hold, and it is counted.
      if (sustainLevel_ != 0 && sustainLevel_ != 15) ++sustainLevelLost_;
      break;
    }
    case 0xB1:
      sustainRate_ = static_cast<int>(event.raw[0] & kPsxRateMask);
      stage_ = sustainRate_ == kPsxRateMask ? GainStage::Hold : GainStage::Sustain;
      break;
    case 0xB2:
      releaseRate_ = static_cast<int>(event.raw[0] & kPsxRateMask);
      stage_ = GainStage::Release;
      break;
    case 0xB3:
      ++resetLost_;
      stage_ = GainStage::None;
      lastGainRate_ = -1;  // the model's reset cannot reset the target's GAIN byte; a later change re-emits
      break;
    case 0xB7:
      // Attack mode: FF4's attack is fixed to the driver's own instant attack.
      ++attackLost_;
      break;
    case 0xBB:
      sustainMode_ = static_cast<int>(event.raw[0]);
      if (sustainMode_ == 0x01) {
        stage_ = GainStage::Hold;
      } else if ((sustainMode_ & 0x06) != 0x06) {
        ++sustainModeLost_;
      }
      break;
    case 0xBF:
      releaseMode_ = static_cast<int>(event.raw[0]);
      if ((releaseMode_ & 0x04) == 0) ++releaseModeLost_;  // a linear release has no GAIN equivalent
      break;
    case 0xB0: {
      decayField_ = static_cast<int>(event.raw[0] & kPsxFieldMask);
      sustainLevel_ = static_cast<int>(event.raw[1] & kPsxFieldMask);
      if (sustainLevel_ >= 8) {
        stage_ = GainStage::Hold;
      } else {
        stage_ = GainStage::Decay;
      }
      if (sustainLevel_ != 0 && sustainLevel_ != 15) ++sustainLevelLost_;
      break;
    }
    default:
      break;
  }

  int rate = -1;
  const char* why = nullptr;
  switch (stage_) {
    case GainStage::Release:
      if (releaseRate_ >= 0) {
        rate = static_cast<int>(fitGainRateForReleaseRate(releaseRate_));
        why = "from the model's 0xB2 release rate, fitted against the measured GAIN table (docs/45 Section 2)";
      }
      break;
    case GainStage::Decay:
      if (decayField_ >= 0) {
        rate = static_cast<int>(fitGainRateForDecayField(decayField_));
        why = "from the model's decay field, fitted against the measured GAIN table (docs/45 Section 2)";
      }
      break;
    case GainStage::Sustain:
      if (sustainRate_ >= 0) {
        rate = static_cast<int>(gainRateForPsxSustainRate(sustainRate_));
        why = "from the model's 0xB1 sustain rate (inverse of the converter's own GAIN-to-sustain fit)";
      }
      break;
    case GainStage::Hold:
      rate = 0;
      why = "the model's 100% sustain is FF4's GAIN hold (rate 0)";
      break;
    case GainStage::None:
      break;
  }
  if (rate >= 0) {
    // A decay/level change must keep decaying WHILE THE NOTE IS HELD, and FF4's ADSR holds 100% until
    // something clears it: that something is the $DC level program, whose end switches the voice to GAIN.
    pendingGainRate_ = rate;
    pendingGainWhy_ = why;
    pendingGainEngage_ = (stage_ == GainStage::Decay || stage_ == GainStage::Sustain);
  }
  *index = at + 1u;
}

void TrackEncoder::flushGain() {
  if (pendingGainRate_ < 0) return;
  if (pendingGainEngage_) emitGainEngage(lastEnvelopeTick_);
  emitGainRate(pendingGainRate_, pendingGainWhy_ != nullptr ? pendingGainWhy_
                                                            : "fitted against the measured GAIN table");
  pendingGainRate_ = -1;
  pendingGainEngage_ = false;
  pendingGainWhy_ = nullptr;
}

// COUNTED-LOOP RECOMPRESSION. The converter UNROLLS FF4's counted loops while it walks (docs/24 Section 2.1:
// `$E0 count` pushes a loop, `$F0` closes it, and the converter's walk re-executes the body inline), so an
// unedited song's model can be many times the size of the bytes it came from - measured on "43 The Final
// Battle": 4,938 bytes for a song whose own region holds 4,080. The inverse is FF4's own form: a block of
// commands that repeats VERBATIM is written once inside `$E0 <passes-1>` .. `$F0`, which plays it the same
// number of times and is what the source used. The fold runs on the encoded command list (whole commands
// only, so no operand byte is ever split), refuses any block that itself contains loop/end/jump control
// flow (so an infinite loop's `$E0`/`$F0` pair is never folded and nesting stays balanced), and caps the
// pass count at 256 because `$E0`'s operand is one byte (operand 0 is "for ever", so 255 is the finite
// maximum: 256 passes). A fold is kept only when it saves bytes.
void TrackEncoder::foldRepeats() {
  const std::size_t count = commands_.size();
  if (count < 4) return;
  const auto packed = [&](std::size_t index) {
    const EncodedCommand& command = commands_[index];
    std::uint32_t value = command.opcode;
    for (int i = 0; i + 1 < static_cast<int>(command.length); ++i) {
      value |= static_cast<std::uint32_t>(command.operands[static_cast<std::size_t>(i)])
               << (8 * (i + 1));
    }
    return value;
  };
  const auto forbidden = [&](std::size_t index) {
    const std::uint8_t opcode = commands_[index].opcode;
    return opcode == 0xE0 || opcode == 0xF0 || opcode == 0xF1 || opcode == 0xF4 || opcode == 0xF5;
  };
  const auto sameCommand = [&](std::size_t a, std::size_t b) {
    return commands_[a].length == commands_[b].length && packed(a) == packed(b);
  };
  const auto blockEqual = [&](std::size_t a, std::size_t b, std::size_t length) {
    for (std::size_t k = 0; k < length; ++k) {
      if (!sameCommand(a + k, b + k)) return false;
      if (forbidden(a + k)) return false;
    }
    return true;
  };
  const auto blockBytes = [&](std::size_t a, std::size_t length) {
    std::size_t bytes = 0;
    for (std::size_t k = 0; k < length; ++k) bytes += commands_[a + k].length;
    return bytes;
  };

  std::vector<int> period(count, 0);
  std::vector<int> repeats(count, 0);
  bool anyFold = false;
  int work = 0;
  std::size_t scan = 0;
  while (scan + 1 < count && work < 2000000) {
    std::size_t bestPeriod = 0;
    std::size_t bestRepeats = 0;
    long long bestSaving = 0;
    const std::size_t scanEnd = std::min(count, scan + 4096);
    for (std::size_t next = scan + 1; next < scanEnd && work < 2000000; ++next) {
      if (!sameCommand(scan, next)) continue;
      const std::size_t candidate = next - scan;
      std::size_t run = 1;
      while (scan + (run + 1) * candidate <= count && work < 2000000 &&
             blockEqual(scan, scan + run * candidate, candidate)) {
        ++run;
        ++work;
      }
      if (run < 2) continue;
      run = std::min<std::size_t>(run, 256);
      const long long saved =
          static_cast<long long>(run - 1) * static_cast<long long>(blockBytes(scan, candidate)) - 3;
      if (saved > bestSaving) {
        bestSaving = saved;
        bestPeriod = candidate;
        bestRepeats = run;
      }
      if (bestPeriod > 0 && bestRepeats * bestPeriod >= 512) break;  // a big fold; stop scanning
    }
    if (bestPeriod > 0 && bestRepeats >= 2 && bestSaving > 0) {
      period[scan] = static_cast<int>(bestPeriod);
      repeats[scan] = static_cast<int>(bestRepeats);
      anyFold = true;
      scan += bestPeriod * bestRepeats;
    } else {
      ++scan;
    }
  }
  if (!anyFold) return;

  std::vector<std::uint8_t> folded;
  folded.reserve(bytes_.size());
  std::vector<EncodedCommand> foldedCommands;
  foldedCommands.reserve(commands_.size());
  const auto appendCommand = [&](std::size_t source) {
    EncodedCommand command = commands_[source];
    command.offset = static_cast<std::uint32_t>(folded.size());
    folded.push_back(command.opcode);
    for (int i = 0; i + 1 < static_cast<int>(command.length); ++i) {
      folded.push_back(command.operands[static_cast<std::size_t>(i)]);
    }
    foldedCommands.push_back(command);
  };
  const auto appendLoopCommand = [&](std::uint8_t opcode, bool withOperand, std::uint8_t operand) {
    EncodedCommand command;
    command.offset = static_cast<std::uint32_t>(folded.size());
    command.length = withOperand ? 2 : 1;
    command.opcode = opcode;
    command.operands[0] = operand;
    folded.push_back(opcode);
    if (withOperand) folded.push_back(operand);
    foldedCommands.push_back(command);
  };
  std::size_t index = 0;
  while (index < count) {
    if (period[index] > 0) {
      const auto passes = static_cast<std::size_t>(repeats[index]);
      const auto body = static_cast<std::size_t>(period[index]);
      appendLoopCommand(0xE0, true, static_cast<std::uint8_t>(passes - 1));
      for (std::size_t k = 0; k < body; ++k) appendCommand(index + k);
      appendLoopCommand(0xF0, false, 0);
      index += body * passes;
    } else {
      appendCommand(index);
      ++index;
    }
  }
  bytes_ = std::move(folded);
  commands_ = std::move(foldedCommands);
  eventsWritten_ = static_cast<int>(commands_.size());
  report("the model's unrolled counted loops were recompressed with $E0/$F0 where a block of commands "
         "repeats verbatim: " +
         std::to_string(bytes_.size()) + " byte(s) in the folded stream");
}

// The end-of-track report: one line per loss class with its count, so the export dialog can show what the
// target could not carry without re-deriving it from the byte stream.
void TrackEncoder::finish() {
  flushGain();  // a track that ends inside an envelope run still gets its one $DD
  if (loopTranslation_ && !terminated_) {
    // THE BAKED FORM of the model's loop: its jump event was removed by the target bake, so the closing
    // edge is the end of the track. `$F0` returns to the `$E0 0` written at the loop point, and a
    // looping V1 track never reaches `$F1` (docs/24 Section 2.1).
    advanceTo(clock_);
    emitCommand(0xF0);
    terminated_ = true;
    report("the model's playback loop closes with FF4 $F0 at the end of the track (tick " +
           std::to_string(clock_) + "); FF4's loop is infinite, so the track ends there and no $F1 is "
           "written");
  }
  if (!terminated_) {
    advanceTo(clock_);
    emitCommand(0xF1);
    terminated_ = true;
  }
  if (foldEnabled_) foldRepeats();
  if (attackLost_ > 0) {
    report(std::to_string(attackLost_) +
           " attack event(s) (0xAD/0xB7) not representable: FF4 keys on with the driver's fixed "
           "instantaneous attack (ADSR1=$FF, docs/27 Section 2); no attack rate can be written");
  }
  if (sustainLevelLost_ > 0) {
    report(std::to_string(sustainLevelLost_) +
           " sustain-level event(s) (0xAF/0xB0) could only be approximated: FF4's GAIN decays to silence, "
           "so an intermediate sustain floor has no register; the decay-to-silence form was used");
  }
  if (sustainModeLost_ > 0) {
    report(std::to_string(sustainModeLost_) +
           " sustain-mode event(s) (0xBB) have no FF4 equivalent: the GAIN register has no increase mode");
  }
  if (releaseModeLost_ > 0) {
    report(std::to_string(releaseModeLost_) +
           " linear-release event(s) (0xBF) not representable: FF4's release is an exponential GAIN decay");
  }
  if (resetLost_ > 0) {
    report(std::to_string(resetLost_) +
           " ADSR reset event(s) (0xB3) not representable: FF4 has no command that restores an instrument's "
           "own envelope, so the last baked GAIN rate stands until the model changes it again");
  }
  if (keyClamped_ > 0) {
    report(std::to_string(keyClamped_) + " note key(s) were clamped into the FF4 0..191 key space");
  }
  if (compressed_ > 0) {
    report(std::to_string(compressed_) +
           " event(s) fell earlier than the target clock (a model may place several events at one tick, "
           "but V1's clock only moves forward); they were written at the current clock");
  }
  if (gapLeft_ > 0) {
    report(std::to_string(gapLeft_) +
           " silent gap(s) of 1-2 ticks (or an unsplittable span) could not be written: the FF4 ladder's "
           "shortest length is 3 ticks");
  }
  if (slurNotes_ > 0 || slurPitchLost_ > 0) {
    report(std::to_string(slurNotes_) +
           " slurred note(s): V1 has no slur command (docs/77 Section 1), so a contiguous span became a tie "
           "and " +
           std::to_string(slurPitchLost_) +
           " pitch change(s) inside a tie could not be carried; a non-contiguous span was re-articulated");
  }
  if (loopPassCounts_ > 0) {
    report(std::to_string(loopPassCounts_) +
           " loop(s) carry a model pass count (0xC9): FF4 loops a track for ever (E0 count 0 / F0), so the "
           "count is not written; the loop point is");
  }
  if (volumeRounding_ > 0) {
    report(std::to_string(volumeRounding_) +
           " volume operand(s) were stored as an odd FF4 byte and became one lower on the way back "
           "(the converter halves the byte; the inverse doubles it)");
  }
  if (panRounding_ > 0) {
    report(std::to_string(panRounding_) +
           " pan operand(s) could not be recovered exactly: FF4's 0..255 byte maps onto 0..127 with integer "
           "rounding, so the inverse picks the nearest byte");
  }
  if (slideGroups_ > 0) {
    report(std::to_string(slideGroups_) +
           " pitch slide(s) were re-armed with $D6 before the note they cover; the converter's 0xA4 is a "
           "one-shot ramp and FF4's $D6 is an arm re-loaded at every key-on, so the ramp starts from the "
           "note's own pitch as the source did");
  }
  for (int opcode = 0; opcode < 256; ++opcode) {
    if (dropCounts_[static_cast<std::size_t>(opcode)] == 0) continue;
    report("0x" + hexText(static_cast<std::uint32_t>(opcode), 2) + " dropped " +
           std::to_string(dropCounts_[static_cast<std::size_t>(opcode)]) + " time(s): " +
           (dropReasons_[static_cast<std::size_t>(opcode)] != nullptr
                ? dropReasons_[static_cast<std::size_t>(opcode)]
                : "not representable in AKAO SNES V1"));
  }
}

// THE MODEL'S PLAYBACK LOOP. A native FF7 track ends in ONE unconditional `0xEE Jump` back to a byte
// offset inside its own track: that back-edge IS the song loop (measured on the source with
// `psfinfo --disasm "FF7 999 Unused.psf"`: 10 tracks, every one "loops (returns to +0xNN)", its Jump the
// last event at tick 5760-5762). FF4 has the same object under different bytes: `$E0 0` marks the loop
// point and `$F0` closes it as an infinite loop (docs/24 Section 2.1). So the translation is:
//
//   event whose `offset` == Jump.target  ->  write `$E0 0` immediately before that event's bytes
//   the Jump event itself               ->  write `$F0` in its place
//
// Rules, all reported rather than silently applied:
//   * only ONE backward jump per track is translatable - FF4 nests `$E0`/`$F0` but the model unrolls
//     counted loops, and an FF4 writer's `$E0` is infinite; several back-edges would need a nesting
//     decision the model does not carry. A track with more is left as before (the jumps are counted).
//   * the target must be an event of the SAME track. FF7 tracks may share a loop tail across tracks;
//     FF4 can only jump within one track, so a cross-track target is not translated and is named.
//   * a model that already carries FF4's own `0xC8`/`0xC9` markers (an FF4 or converted source) is not
//     touched: those are written as `$E0`/`$F0` by their own branch, and translating the jump too would
//     open a second loop level.
//   * a FORWARD jump is a branch, not a loop, and is left to the existing drop accounting.
//
// THE BAKE SENDS A SECOND FORM, and it is the one the PS1 -> FF4 export actually uses. The FF4 bake
// (play::detail::bakeForFf4, `dropEventsByOpcode`) REMOVES the `0xEE` event before the writer sees the
// model, but it keeps the decoder's own loop record on the track: the FF7 decoder sets `Track::loops`
// and `Track::loopPoint` (the jump target's byte offset) when the unconditional jump returns to an
// already-visited byte (`akao_seq.cpp`, the `visited[cur]` guard). So a track with `loops == true` and a
// `loopPoint` that names one of its events is the same loop: `$E0 0` goes before that event and `$F0`
// at the end of the track, because the jump was the track's last event. Both forms are handled here.
void TrackEncoder::findPlaybackLoop(const akao::Track& track) {
  const std::vector<akao::Event>& events = track.events;
  if (!ctx_.translatePlaybackJump) return;
  for (const akao::Event& event : events) {
    if (event.opcode == 0xC8 || event.opcode == 0xC9) return;  // FF4-shaped loop already present
  }
  int candidates = 0;
  std::size_t startIndex = 0;
  std::size_t jumpIndex = 0;
  for (std::size_t jump = 0; jump < events.size(); ++jump) {
    const akao::Event& event = events[jump];
    if (event.opcode != 0xEE || event.category != akao::Category::Jump) continue;
    std::size_t target = events.size();
    for (std::size_t index = 0; index < jump; ++index) {
      if (events[index].offset == event.target) {
        target = index;
        break;
      }
    }
    if (target == events.size()) continue;               // not an event of this track
    if (events[target].tick > event.tick) continue;      // a forward branch, not the loop
    ++candidates;
    if (candidates == 1) {
      startIndex = target;
      jumpIndex = jump;
    }
  }
  if (candidates == 1) {
    loopTranslation_ = true;
    loopStartIndex_ = startIndex;
    loopJumpIndex_ = jumpIndex;
    ++ctx_.jumpLoopsWritten;
    return;
  }
  if (candidates > 1) {
    report("the model has " + std::to_string(candidates) +
           " backward jumps; FF4's $E0/$F0 closes ONE infinite loop per track, so only the jumps are "
           "counted as dropped and no loop is written for this track");
  }
  if (candidates == 0 && track.loops && track.loopPoint != 0) {
    // THE BAKED FORM: the jump event is gone, its target is still on the track as `loopPoint`.
    std::size_t start = events.size();
    for (std::size_t index = 0; index < events.size(); ++index) {
      if (events[index].offset >= track.loopPoint) {
        start = index;
        break;
      }
    }
    if (start < events.size()) {
      loopTranslation_ = true;
      loopStartIndex_ = start;
      loopJumpIndex_ = events.size();  // the closing edge is the end of the written track
      ++ctx_.jumpLoopsWritten;
      report("the model's playback loop (track loop point at source byte offset 0x" +
             hexText(track.loopPoint, 4) + ") was written as FF4 $E0 0 (infinite) before the event at tick " +
             std::to_string(events[start].tick) + " and $F0 at the end of the track");
    }
  }
}

void TrackEncoder::encode(const akao::Track& track) {
  const std::vector<akao::Event>& events = track.events;
  findPlaybackLoop(track);
  std::size_t index = 0;
  while (index < events.size()) {
    const akao::Event& event = events[index];
    // Anything that is not an envelope field ends the current envelope run, so its one GAIN write is
    // flushed first (at the run's own tick; the write never moves the clock).
    const bool envelopeEvent = event.opcode == 0xAD || event.opcode == 0xAE || event.opcode == 0xAF ||
                               event.opcode == 0xB0 || event.opcode == 0xB1 || event.opcode == 0xB2 ||
                               event.opcode == 0xB3 || event.opcode == 0xB7 || event.opcode == 0xBB ||
                               event.opcode == 0xBF;
    if (!envelopeEvent) flushGain();
    // THE LOOP POINT goes immediately before the target event's own bytes, after any rest gap that
    // precedes it (so the gap belongs to the intro and is not replayed on every pass).
    if (loopTranslation_ && index == loopStartIndex_ && !loopStartEmitted_) {
      advanceTo(event.tick);
      emitCommand(0xE0, 0, 0, 0, 1);  // $E0 count 0: loop for ever (docs/24 Section 2.1)
      loopStartEmitted_ = true;
      loopStartTick_ = event.tick;
      report("the model's playback loop was written as FF4 $E0 0 (infinite) before the event at tick " +
             std::to_string(event.tick) + " (source byte offset 0x" + hexText(event.offset, 4) + ")");
    }
    // END terminates the V1 track (F1). A model can carry variants; the category decides.
    if (event.category == akao::Category::End || event.opcode == 0xA0) {
      advanceTo(event.tick);
      if (loopTranslation_ && loopStartEmitted_ && !terminated_) {
        // THE MODEL'S OWN End AFTER ITS PLAYBACK LOOP IS UNREACHABLE ON FF4. `$F0` returns to the `$E0 0`,
        // so nothing after it executes: a real looping FF4 track has no `$F1` (docs/24 Section 2.1), and
        // VGMTrans decodes bytes placed after `$F0` as if they were a continuation - measured on the
        // CONSOLIDATED 999 export: `F0 F1` at the end of all eight tracks made VGMTrans read 647 notes
        // against the sequencer's 599, with 48 phantom notes at ticks 5808..6334. The non-consolidated
        // export, whose jump carried the closing edge in place, already wrote `$F0` alone and decoded
        // 599/599; this branch makes the consolidated path write the same stream.
        emitCommand(0xF0);
        terminated_ = true;
        report("the model's own End follows its playback loop; it is unreachable after FF4 $F0 and is not "
               "written (no $F1 after a loop, docs/24 Section 2.1)");
        ++index;
        break;
      }
      if (loopStartEmitted_ && !terminated_) {
        // A model that ends before its own loop jump never reaches the `$F0`; close the `$E0` pair so
        // the written stream stays balanced, and say so.
        emitCommand(0xF0);
        report("the model ended before its loop jump; the open $E0 was closed with $F0 so the stream is "
               "balanced, and the track loops from there");
      }
      emitCommand(0xF1);
      terminated_ = true;
      ++index;
      break;
    }
    if (event.category == akao::Category::Note && event.opcode <= kFf4NoteMaxOpcode) {
      advanceTo(event.tick);
      // ONE MODEL EVENT, ONE V1 BYTE - no note+tie run is merged. That is not a style choice: a source tie
      // byte and a converter-split tie (an FF4 length FF7 lacks, written as note + tie) produce the SAME two
      // model events, but they mean different bytes. Writing them 1:1 is the only inverse that reproduces
      // BOTH: the FF4 decoder re-reads note + tie as note + tie (same model), and the converter's split is
      // undone because the two model deltas are two FF4 lengths. Measured on 02 Red Wings and 40 Another
      // Moon: merging them shortened the model's audible note by two ticks per merged tie (192 -> 190),
      // which the sweep section of tests/ff4_spc_export.cpp caught.
      if (index + 1u < events.size() && events[index + 1u].opcode == 0xA4 &&
          events[index + 1u].tick == event.tick + event.deltaTime) {
        // The converter's slide-split note: Note(head), 0xA4 at the head's end, then ties. The slide is
        // re-armed with $D6 BEFORE the note (the source's own mechanism), the note byte keeps the head's own
        // length, and the ties that follow are written 1:1 by the Tie branch.
        const int head = std::max<std::int32_t>(event.deltaTime, 1);
        emitSlide(event.tick, head - 1, static_cast<int>(events[index + 1u].raw[0]),
                  static_cast<int>(static_cast<std::int8_t>(events[index + 1u].raw[1])));
        emitNoteSpan(event.key, head);
        slideArmedEmitted_ = true;
        ++slideGroups_;
        index += 2u;
        continue;
      }
      // `$D6 PitchSlideOn` is an ARM in FF4: it stays armed for every later key-on until `$E6`. The model
      // has no E6 event at all (the converter FOLDS it into "stop emitting 0xA4"), so the disarm is implicit:
      // the first note after the last A4-carrying note is where the source's E6 stood. Without this the
      // export kept bending notes the source played straight (measured on 20 Fabul, note at tick 768).
      if (slideArmedEmitted_) {
        emitCommand(0xE6);
        slideArmedEmitted_ = false;
      }
      const int ticks = std::max<std::int32_t>(event.deltaTime, 1);
      if (slurArmed_) {
        // No slur in V1: a contiguous span is a tie (no re-attack, but the pitch cannot move), anything
        // else re-articulates. Both are counted.
        if (event.tick == clock_ && clock_ > 0) {
          emitTieSpan(ticks);
          ++slurNotes_;
          ++slurPitchLost_;
        } else {
          emitNoteSpan(event.key, ticks);
          ++slurNotes_;
        }
      } else {
        emitNoteSpan(event.key, ticks);
      }
      ++index;
      continue;
    }
    if (event.category == akao::Category::Tie) {
      advanceTo(event.tick);
      emitTieSpan(std::max<std::int32_t>(event.deltaTime, 1));
      ++index;
      continue;
    }
    if (event.category == akao::Category::Rest) {
      advanceTo(event.tick);
      emitRestSpan(std::max<std::int32_t>(event.deltaTime, 1));
      ++index;
      continue;
    }

    // --- control / loop / jump events -------------------------------------------------------------
    if (event.tick < clock_) ++compressed_;
    switch (event.opcode) {
      case 0xA1: {  // ProgramChange: options.programMap, else the model's own operand
        int operand = static_cast<int>(event.raw[0]);
        const auto mapped = ctx_.options.programMap.find(operand);
        if (mapped != ctx_.options.programMap.end()) {
          operand = mapped->second;
          ++ctx_.mappedPrograms;
        } else {
          ++ctx_.identityPrograms;
          if (operand < 0x40) ++ctx_.belowForty;
        }
        advanceTo(event.tick);
        emitCommand(0xDB, static_cast<std::uint8_t>(std::clamp(operand, 0, 255)), 0, 0, 1);
        ctx_.writtenProgramOperands[static_cast<std::size_t>(std::clamp(operand, 0, 255))] = true;
        ++index;
        break;
      }
      case 0xA3:
      case 0xA8: {
        // The converter's $DC expansion starts with A3 Volume + A8 Expression at one tick with one value.
        // THE PAIR IS RECOGNISED BY TICK AND OPCODE, NOT BY EQUAL VALUES (2026-10-27). It used to
        // require `A8 == A3` byte for byte, because the converter always wrote the program's first level
        // into BOTH. With the 0xDC level now treated as the MULTIPLIER the driver makes it (`$134E`), the
        // two carry different numbers - Volume 127 and the track's own Expression, e.g. 75 - and the
        // group was then taken apart: its fade chain was written as ordinary `$F2` fades, which CONSUME
        // time in the FF4 stream and moved Main Theme track 5 note 26 by 47 ticks. `emitDcGroup` now
        // combines the two values into the effective level instead.
        if (event.opcode == 0xA3 && index + 1u < events.size() &&
            events[index + 1u].opcode == 0xA8 && events[index + 1u].tick == event.tick) {
          emitDcGroup(events, &index);
        } else {
          advanceTo(event.tick);
          emitVolumeSet(static_cast<int>(event.raw[0]));
          ++index;
        }
        break;
      }
      case 0xA5:
        // The octave register is FOLDED into the note bytes: the model's note keys are absolute and
        // `ensureOctave` writes `$DA` whenever a note needs a different octave, so the event itself has no
        // bytes to write. It is representable, not dropped.
        ++index;
        break;
      case 0xA9: {  // a fade that is not part of a recovered DC group
        advanceTo(event.tick);
        if (event.tick == clock_) {
          emitVolumeFade(static_cast<int>(event.raw[0]), static_cast<int>(event.raw[1]));
        } else {
          countDrop(0xA9, "an ExpressionFade whose tick is ahead of the stream cannot be placed");
        }
        ++index;
        break;
      }
      case 0xAA: {
        // FF4's pan byte is 0..255; the model's 0..127 lost the low bits, so the base's own $F3 is used
        // when it maps to exactly the model's pan (an unedited command). Otherwise the nearest byte is used.
        const int pan = static_cast<int>(event.raw[0]);
        const PanHint* hint = panHintAt(event.tick);
        advanceTo(event.tick);
        if (hint != nullptr && hint->length == 0 &&
            static_cast<int>((static_cast<int>(hint->target) * 127 + 127) / 255) == pan) {
          emitCommand(0xF3, 0, 0, hint->target, 3);
        } else {
          emitPanSetOrFade(event.tick, 0, pan);
        }
        ++index;
        break;
      }
      case 0xAB: {
        const int length = static_cast<int>(event.raw[0]);
        const int pan = static_cast<int>(event.raw[1]);
        const PanHint* hint = panHintAt(event.tick);
        advanceTo(event.tick);
        const bool hintMatches =
            hint != nullptr && std::min<int>(hint->length, 255) == length &&
            static_cast<int>((static_cast<int>(hint->target) * 127 + 127) / 255) == pan;
        if (hintMatches) {
          emitCommand(0xF3, static_cast<std::uint8_t>(hint->length & 0xFF),
                      static_cast<std::uint8_t>((hint->length >> 8) & 0xFF), hint->target, 3);
        } else {
          emitPanSetOrFade(event.tick, length, pan);
        }
        ++index;
        break;
      }
      case 0xE8:
        advanceTo(event.tick);
        emitTempo(0, static_cast<std::uint16_t>(event.raw[0] | (event.raw[1] << 8)));
        ++index;
        break;
      case 0xE9:
        advanceTo(event.tick);
        emitTempo(static_cast<int>(event.raw[0]),
                  static_cast<std::uint16_t>(event.raw[1] | (event.raw[2] << 8)));
        ++index;
        break;
      case 0xEA: {  // the PSX reverb depth -> FF4's EchoVolume, the inverse of the full-scale mapping
        // THE OPERAND'S UNITS ARE THE DECODER'S, and the doc conflict is recorded rather than hidden.
        // The model's depth is the 16-bit 0..10240 full-wet value the PS1 side writes; FF4's `$D4`
        // EchoVolume takes ONE operand, and this writer's 0..127 reading of it is the one
        // `akao_snes_v1.cpp` case 0xD4 inverts (volume -> `depth = lround(volume * 10240 / 127)`), so
        // the inverse is `volume = lround(depth * 127 / 10240)`. docs/31 5.1 and its measured Prelude
        // (D4 operand 0x46 = 70, EVOL register 0x23 = 35) instead read the operand as 0..255 halved by
        // the driver; the decoder wins here for round-trip consistency, exactly as `reverb_to_echo.h`
        // records. This is also the scaled operand the static converted echo's EVOL is computed with,
        // so an exported song's first command and its DSP block agree.
        const int depth = static_cast<int>(event.raw[0]) | (static_cast<int>(event.raw[1]) << 8);
        const double scaled =
            static_cast<double>(depth) * 127.0 / static_cast<double>(chip::kPsxReverbDepthFullWet);
        const int volume = std::clamp(static_cast<int>(std::lround(scaled)), 0, 127);
        advanceTo(event.tick);
        // THE DRIVER HALVES THE OPERAND (EVOL = operand >> 1, 2026-11-09 -- measured: D4 70 runs EVOL 35, as the
        // note above already recorded), and the importer now reads it that way, so the operand is 2 x EVOL.
        emitCommand(0xD4, static_cast<std::uint8_t>(volume * 2), 0, 0, 1);
        ++index;
        break;
      }
      case 0xC2:
        advanceTo(event.tick);
        emitCommand(0xEA);
        ++index;
        break;
      case 0xC3:
        advanceTo(event.tick);
        emitCommand(0xEB);
        ++index;
        break;
      case 0xEC:
      case 0xC4:
        advanceTo(event.tick);
        emitCommand(0xEC);
        ++index;
        break;
      case 0xED:
      case 0xC5:
        advanceTo(event.tick);
        emitCommand(0xED);
        ++index;
        break;
      case 0xC6:
        advanceTo(event.tick);
        emitCommand(0xEE);
        ++index;
        break;
      case 0xC7:
        advanceTo(event.tick);
        emitCommand(0xEF);
        ++index;
        break;
      case 0xDF:
      case 0xAC: {
        // THE NOISE CLOCK, WRITTEN AS THE DRIVER TAKES IT (docs/128). FF4's `$DF` operand is the S-DSP's
        // 5-bit FLG.NCK (the handler at ARAM $0F4D opens `AND A,#$1F` and merges the result into FLG's low
        // bits), so a converted SNES model's bit-7 operand is written back byte-exactly. A
        // PlayStation-sourced model carries the PSX SPUCNT clock instead, and the writer converts it to
        // the nearest NCK. This used to do the opposite (convert a flagged NCK to a PSX clock and write
        // THAT as the operand), so an FF4 export of a noise-using song asked the driver for a clock it
        // never carried - another form of the user's "noise clock does not match" report.
        const std::uint8_t operand = akseq::chip::snesNckOperandForModel(event.raw[0]);
        advanceTo(event.tick);
        emitCommand(0xDF, operand, 0, 0, 1);
        ++index;
        break;
      }
      case 0xB6:
        advanceTo(event.tick);
        emitCommand(0xE8);
        ++index;
        break;
      case 0xBA:
        advanceTo(event.tick);
        emitCommand(0xE7);
        ++index;
        break;
      case 0xBE:
        advanceTo(event.tick);
        emitCommand(0xE9);
        ++index;
        break;
      case 0xB4:
      case 0xB8:
      case 0xBC: {
        const bool hasDepth = index + 1u < events.size() &&
                              events[index + 1u].opcode ==
                                  static_cast<std::uint8_t>(event.opcode == 0xB4   ? 0xB5
                                                            : event.opcode == 0xB8 ? 0xB9
                                                                                   : 0xBD) &&
                              events[index + 1u].tick == event.tick;
        std::array<std::uint8_t, 3> raw{event.raw[0], event.raw[1], 0};
        int operands = (event.opcode == 0xBC) ? 2 : 3;
        if (event.opcode == 0xBC) {
          raw[0] = event.raw[0];
          raw[1] = 0;
          raw[2] = hasDepth ? events[index + 1u].raw[0] : 0;
        } else if (hasDepth) {
          raw[2] = events[index + 1u].raw[0];
        } else {
          countDrop(event.opcode, "an LFO arm with no depth event cannot be written: FF4 derives the rate "
                                  "from those same operands");
        }
        advanceTo(event.tick);
        if (raw[2] > 0 || event.opcode == 0xBC) {
          emitModulator(event.tick, event.opcode, raw.data(), operands);
        }
        index += hasDepth ? 2u : 1u;
        break;
      }
      case 0xAD:
      case 0xAE:
      case 0xAF:
      case 0xB0:
      case 0xB1:
      case 0xB2:
      case 0xB3:
      case 0xB7:
      case 0xBB:
      case 0xBF:
        emitBake(events, &index);
        break;
      case 0xA4:  // a pitch slide with no note head in front of it: arm it where it stands
        advanceTo(event.tick);
        emitSlide(event.tick, 0, static_cast<int>(event.raw[0]),
                  static_cast<int>(static_cast<std::int8_t>(event.raw[1])));
        ++slideGroups_;
        ++index;
        break;
      case 0xC8: {
        // An infinite loop in FF4 is E0 count 0 .. F0. The model's matching 0xC9 pass count is a
        // player-side shared-window number, not an FF4 count (see the file header).
        bool hasClose = false;
        for (std::size_t scan = index + 1u; scan < events.size(); ++scan) {
          if (events[scan].opcode == 0xC9) {
            hasClose = true;
            break;
          }
        }
        advanceTo(event.tick);
        if (hasClose) {
          emitCommand(0xE0, 0x00, 0, 0, 1);
          loopOpened_ = true;
        }
        ++index;
        break;
      }
      case 0xC9:
        advanceTo(event.tick);
        if (loopOpened_) {
          emitCommand(0xF0);
          loopOpened_ = false;
          if (event.raw[0] > 1) ++loopPassCounts_;
        } else {
          countDrop(0xC9, "a LoopUntil with no LoopStart was not written (FF4 needs E0 before F0)");
        }
        ++index;
        break;
      case 0xCC:
        slurArmed_ = true;
        advanceTo(event.tick);
        ++index;
        break;
      case 0xCD:
        slurArmed_ = false;
        advanceTo(event.tick);
        ++index;
        break;
      case 0xD0:
      case 0xD1:
        countDrop(event.opcode, "full-length-note mode has no FF4 equivalent (FF4 always cuts 2 ticks)");
        ++index;
        break;
      case 0xFD:
      case 0xFE:
        countDrop(event.opcode, "FF4 V1 has no time-signature/measure command");
        ++index;
        break;
      case 0xC0:
      case 0xC1:
        countDrop(event.opcode, "FF4 has no transpose command; the model's note keys are already absolute");
        ++index;
        break;
      case 0xA2:
        countDrop(0xA2, "FF4 has no next-note-length override");
        ++index;
        break;
      case 0xDC:
        countDrop(0xDC, "FF4 has no fix-note-length command");
        ++index;
        break;
      case 0xD8:
      case 0xD9:
        countDrop(event.opcode, "FF4 has no fine-tuning command (its tuning is a per-instrument table)");
        ++index;
        break;
      case 0xEE:
        if (loopTranslation_ && index == loopJumpIndex_) {
          // The translated loop's closing edge: `$F0` jumps back to the `$E0` written at the target.
          // A looping V1 track never reaches `$F1` (docs/24 Section 2.1), so the End is suppressed.
          advanceTo(event.tick);
          emitCommand(0xF0);
          loopJumpTick_ = event.tick;
          terminated_ = true;
          report("the model's playback loop closes with FF4 $F0 at the jump (tick " +
                 std::to_string(event.tick) + "); FF4's loop is infinite, so the track ends there and no "
                 "$F1 is written");
          ++index;
          break;
        }
        countDrop(event.opcode,
                  "FF7 control flow has no counterpart in AKAO SNES V1 (a forward or cross-track jump; "
                  "FF4 can only loop within one track and only with $E0/$F0)");
        ++index;
        break;
      case 0xEF:
      case 0xF0:
      case 0xF1:
      case 0xF2:
      case 0xF3:
        countDrop(event.opcode, "FF7 control flow has no counterpart in AKAO SNES V1");
        ++index;
        break;
      case 0xD2:
      case 0xD3:
      case 0xD4:
      case 0xD5:
      case 0xD6:
      case 0xD7:
      case 0xDA:
      case 0xDB:
      case 0xDD:
      case 0xDE:
      case 0xE0:
      case 0xE1:
      case 0xE2:
      case 0xE3:
      case 0xE4:
      case 0xE5:
      case 0xE6:
      case 0xE7:
      case 0xEB:
        // V1 opcodes that cannot appear in an FF7-shaped model; named rather than silently skipped.
        countDrop(event.opcode, "V1 opcode carried by the model; there is no FF7-shaped equivalent here");
        ++index;
        break;
      default:
        countDrop(event.opcode, "unknown model opcode");
        ++index;
        break;
    }
  }
  finish();
}

// =====================================================================================================
// CONTAINER / ECHO
// =====================================================================================================
//
// WHEN THE MODEL'S ECHO MAY REPLACE THE BASE SNAPSHOT'S DSP BLOCK. The rule "follow the user's unedited
// driver" means the base's DSP registers are the exact echo of the song the user exported, so the model's
// state may replace them ONLY when the model itself carries that snapshot's measurements. Provenance is
// recorded by the importers in `SnesEchoState::source`:
//   * EXACT - "FF4 snapshot DSP registers (docs/31)", "FF5 snapshot DSP registers (docs/44 5.2)": read from
//     a real .spc; the export writes it (this is the normal SPC path);
//   * DEFAULTS - "FF4 ROM-import defaults ...", "FF5 converter: ...", "FF6 converter: ...": the ROM path has
//     no .spc, so its EFB/FIR/EVOL/EDL are corpus measurements, not this song's registers. Writing them
//     over the base would replace exact measured registers with defaults, so the BASE'S BLOCK IS KEPT and
//     the reason is reported (both branches are asserted in tests/ff4_spc_export.cpp);
//   * anything else is not a provenance this writer can vouch for: the base's block is kept and said so;
//   * `present == false`: a PlayStation source (or a model carrying nothing). Its own `0xC2`/`0xEA`
//     reverb is converted to FF4's hardcoded echo with `reverbToEcho` when the song used reverb; a dry
//     song keeps the base's block (a dry PS1 song must not acquire an echo).
enum class EchoProvenance { None, Exact, Defaults, Unknown };

[[nodiscard]] bool sourceStartsWith(const std::string& source, const char* prefix) {
  return source.rfind(prefix, 0) == 0;
}

[[nodiscard]] EchoProvenance echoProvenanceOf(const akao::SnesEchoState& echo) {
  if (!echo.present) return EchoProvenance::None;
  if (sourceStartsWith(echo.source, "FF4 snapshot DSP registers") ||
      sourceStartsWith(echo.source, "FF5 snapshot DSP registers")) {
    return EchoProvenance::Exact;
  }
  if (sourceStartsWith(echo.source, "FF4 ROM-import defaults") ||
      sourceStartsWith(echo.source, "FF5 converter:") ||
      sourceStartsWith(echo.source, "FF6 converter:")) {
    return EchoProvenance::Defaults;
  }
  return EchoProvenance::Unknown;
}

void writeSnesEcho(SpcSnapshot& out, const akao::SnesEchoState& echo) {
  out.setDsp(0x4D, echo.routingMask);  // EON, the per-voice echo routing
  out.setDsp(0x2C, static_cast<std::uint8_t>(echo.volume & 0x7F));  // EVOL L
  out.setDsp(0x3C, static_cast<std::uint8_t>(echo.volume & 0x7F));  // EVOL R (FF4 writes L == R)
  out.setDsp(0x7D, static_cast<std::uint8_t>(echo.delay & 0x0F));   // EDL, 16 ms units
  out.setDsp(0x0D, static_cast<std::uint8_t>(echo.feedback & 0x7F));  // EFB
  // FIR: `SnesEchoState::fir` is documented as the coefficients "as the hardware's $0F..$7F registers store
  // them", so fir[0] lands at $0F (the register-order reading; docs/31 Section 2 prints the block reversed
  // and the conflict is recorded in this file's header).
  for (int tap = 0; tap < 8; ++tap) {
    out.setDsp(static_cast<std::uint8_t>(0x0F + 0x10 * tap),
               echo.fir[static_cast<std::size_t>(tap)]);
  }
  // FLG bit 5 DISABLES echo writes (docs/31 Section 1), so `enabled` means the bit is clear. Only bit 5 is
  // touched: the noise frequency, mute and soft-reset bits are the base's state.
  const std::uint8_t flags = out.dspReg(0x6C);
  out.setDsp(0x6C, static_cast<std::uint8_t>(echo.enabled ? (flags & ~0x20u) : (flags | 0x20u)));
}

}  // namespace

// =====================================================================================================
// THE ENTRY POINT
// =====================================================================================================
base::Result<SpcExportResult> exportFf4Spc(const codec::akao::Sequence& sequence,
                                           const SpcSnapshot& base,
                                           const SpcExportOptions& options) {
  SpcExportResult result;
  Result<BaseFacts> factsResult = readBaseFacts(base, result.diagnostics);
  if (!factsResult.ok()) return {SpcExportResult{}, factsResult.error};
  BaseFacts facts = std::move(factsResult.value);

  // WHICH TRACKS. The S-DSP has eight voices and FF4 V1 fixes voice t to track t (docs/31 Section 3.3), so
  // the first `maxTracks` (capped at eight) model tracks are written and the rest are counted. The caller's
  // export modal has already warned and may have consolidated before reaching here (docs/87 Section 3).
  const int trackLimit = std::clamp(options.maxTracks, 0, static_cast<int>(kFf4TrackCount));
  const int modelTracks = static_cast<int>(sequence.tracks.size());
  const int writeTracks = std::min(modelTracks, trackLimit);
  result.droppedTracks = std::max(0, modelTracks - writeTracks);
  if (modelTracks > trackLimit) {
    result.diagnostics.push_back(droppedTracksLine(result.droppedTracks));
  }
  if (writeTracks <= 0) {
    return failCode<SpcExportResult>(Code::NoSequence,
                                     "the model has no track to write: the exporter writes the first " +
                                         std::to_string(trackLimit) +
                                         " track(s) and this model carries none");
  }

  // THE ENCODING, IN UP TO TWO PASSES. The first pass writes the model literally, which is what reproduces
  // the base's own command stream most closely. If that does not fit the base's song region (the converter
  // UNROLLS FF4's counted loops, so a dense song's model can be larger than the bytes it came from), a
  // second pass recompresses verbatim-repeating command blocks with `$E0`/`$F0` - FF4's own counted-loop
  // form - and that is reported. The diagnostics of the pass that is kept are the ones appended.
  std::vector<std::vector<std::uint8_t>> encoded;
  std::vector<std::string> encodeDiagnostics;
  std::optional<EncoderContext> context;
  const auto totalBytes = [&]() {
    std::size_t total = 0;
    for (const std::vector<std::uint8_t>& bytes : encoded) total += bytes.size();
    return total;
  };
  const auto runPass = [&](bool fold) {
    encodeDiagnostics.clear();
    context.emplace(EncoderContext{facts, options, encodeDiagnostics});
    context->translatePlaybackJump = sequence.driver == akao::SourceDriver::Akao;
    encoded.assign(static_cast<std::size_t>(writeTracks), {});
    result.notesWritten = 0;
    result.eventsWritten = 0;
    result.droppedEvents = 0;
    for (int track = 0; track < writeTracks; ++track) {
      TrackEncoder encoder(*context, static_cast<std::size_t>(track), fold);
      encoder.encode(sequence.tracks[static_cast<std::size_t>(track)]);
      result.notesWritten += encoder.notes();
      result.eventsWritten += encoder.events();
      result.droppedEvents += encoder.dropped();
      encoded[static_cast<std::size_t>(track)] = encoder.bytes();
    }
  };

  const std::size_t capacity = static_cast<std::size_t>(facts.limit) - facts.songBase;
  runPass(false);
  std::size_t needed = totalBytes();
  bool recompressed = false;
  if (needed > capacity) {
    runPass(true);
    needed = totalBytes();
    recompressed = true;
  }
  result.diagnostics.insert(result.diagnostics.end(), encodeDiagnostics.begin(),
                            encodeDiagnostics.end());
  if (recompressed) {
    result.diagnostics.push_back(
        "the model's unrolled counted loops were recompressed with $E0/$F0 for the whole song: without "
        "it the literal stream did not fit the base's own song region (the converter unrolls those loops "
        "while it walks, so a dense song's model can be larger than the bytes it came from)");
  }
  // WHERE THE TRACK STREAMS GO. The base's own song region first, exactly as before. When the model needs
  // more than that region holds, the free ARAM spans computed from the base's own sample directory are used:
  // the user's rule (2026-10-19) is that an edited/imported song must re-export without "out of memory" and
  // WITHOUT the samples being touched, so the writer spills into the unused ARAM between the sample bank and
  // the echo ring rather than failing. Every sample byte stays where it was; only the eight pointers change.
  std::vector<std::uint16_t> trackAddress(static_cast<std::size_t>(writeTracks), 0);
  bool placedInFreeSpace = false;
  if (needed <= capacity) {
    std::uint32_t cursor = facts.songBase;
    for (int track = 0; track < writeTracks; ++track) {
      trackAddress[static_cast<std::size_t>(track)] = static_cast<std::uint16_t>(cursor);
      cursor += static_cast<std::uint32_t>(encoded[static_cast<std::size_t>(track)].size());
    }
  } else {
    // FIRST THE BASE'S OWN SONG REGION (what an unedited song still uses), THEN THE FREE SPANS for the rest:
    // the common case is a song that outgrew 4080 bytes by a little, not by the whole address space.
    std::uint32_t songCursor = facts.songBase;
    std::vector<std::uint16_t> cursors;
    cursors.reserve(facts.freeRanges.size());
    std::uint32_t freeTotal = 0;
    for (const auto& [start, end] : facts.freeRanges) {
      cursors.push_back(start);
      freeTotal += static_cast<std::uint32_t>(end) - static_cast<std::uint32_t>(start);
    }
    bool allPlaced = true;
    for (int track = 0; track < writeTracks && allPlaced; ++track) {
      const std::size_t size = encoded[static_cast<std::size_t>(track)].size();
      if (songCursor + size <= facts.limit) {
        trackAddress[static_cast<std::size_t>(track)] = static_cast<std::uint16_t>(songCursor);
        songCursor += static_cast<std::uint32_t>(size);
        continue;
      }
      bool placed = false;
      for (std::size_t span = 0; span < facts.freeRanges.size(); ++span) {
        const std::uint16_t spanEnd = facts.freeRanges[span].second;
        const std::uint32_t available =
            static_cast<std::uint32_t>(spanEnd) - static_cast<std::uint32_t>(cursors[span]);
        if (available >= size) {
          trackAddress[static_cast<std::size_t>(track)] = cursors[span];
          cursors[span] = static_cast<std::uint16_t>(cursors[span] + size);
          placed = true;
          break;
        }
      }
      if (!placed) allPlaced = false;
    }
    if (!allPlaced) {
      return failCode<SpcExportResult>(
          Code::EventLimit,
          "the encoded song needs " + std::to_string(needed) + " byte(s) even after loop recompression, but "
          "the base's song region " + aramText(facts.songBase) + ".." +
              aramText(static_cast<std::uint16_t>(facts.limit - 1)) + " holds " +
              std::to_string(capacity) + " byte(s), and the free ARAM spans between the sample bank and the "
              "echo ring (" + std::to_string(freeTotal) + " byte(s) usable) cannot hold the remaining track "
              "stream(s) either. Shorten the song or export into a snapshot whose song region has room; no "
              "sample would have been overwritten by this export.");
    }
    placedInFreeSpace = true;
    std::string placedLine =
        "the song region " + aramText(facts.songBase) + ".." +
        aramText(static_cast<std::uint16_t>(facts.limit - 1)) + " holds " + std::to_string(capacity) +
        " byte(s) but the model needs " + std::to_string(needed) +
        "; the track streams were placed in the base snapshot's FREE ARAM SPANS instead, so every sample and "
        "the driver image stay byte-identical (the songs pointers at " + aramText(kFf4SongHeaderAddress) +
        " are the only bytes changed)";
    result.diagnostics.push_back(std::move(placedLine));
  }

  SpcSnapshot out = base;
  for (int track = 0; track < writeTracks; ++track) {
    const std::vector<std::uint8_t>& bytes = encoded[static_cast<std::size_t>(track)];
    const std::uint16_t at = trackAddress[static_cast<std::size_t>(track)];
    if (!out.writeAramBlock(at, std::span<const std::uint8_t>(bytes.data(), bytes.size()))) {
      return failCode<SpcExportResult>(Code::EventLimit,
                                       "internal: the track stream at " + aramText(at) +
                                           " did not fit in ARAM");
    }
    out.writeAramWord(static_cast<std::uint16_t>(kFf4SongHeaderAddress + 2 * track), at);
  }
  (void)placedInFreeSpace;
  for (int slot = writeTracks; slot < static_cast<int>(kFf4TrackCount); ++slot) {
    out.writeAramWord(static_cast<std::uint16_t>(kFf4SongHeaderAddress + 2 * slot), 0);
  }

  // THE SONG START: point the restored SPC700 at the driver's own track-init loader (see the block
  // comment above findFf4SongStartLoader). Only the container's PC changes - the same two header bytes
  // that stored the base's mid-song PC. SP, the other captured registers and the stack are NOT touched:
  // the base is an unedited snapshot that was executing the driver, so its own stack top is the
  // continuation the loader's RET returns to, and readBaseFacts has already checked that address is
  // inside the driver image (it refuses otherwise).
  out.setPc(facts.songStartLoader);
  result.diagnostics.push_back(
      "FF4 song start written: SPC header offsets 0x25/0x26 (the SPC700 PC) = " +
      aramText(facts.songStartLoader) + ", was " + aramText(facts.spc.pc) +
      "; entering the driver's own loader at " + aramText(facts.songStartLoader) +
      " makes it read the exported eight pointers at $2000 into dp $02..$11 and reset the per-track "
      "state, so playback starts at tick 0 instead of resuming the base snapshot's mid-song positions");

  // THE PER-SLOT TUNING BYTES, when the caller's program map put the song's programs into the target's
  // own sample-slot window (0x40..0x4F) - i.e. when the bank was replaced (the PS1 -> BRR transcode and
  // the cross-SNES transplant both hand the writer exactly that map). The FF4 driver's ProgramChange
  // handler at ARAM $0F13 is `MOV !$02C1+X,A ; MOV Y,A ; MOV A,!$FF00+Y ; MOV !$0300+X,A ; RET`, and the
  // note-on code multiplies the note's period by that byte at $0A87-$0A9A: the byte at $FF00+operand is a
  // per-slot PITCH SCALE (the project's own law: `ff4Tuning`, core/src/play/akao_bank.cpp: byte 0x00 =
  // unity, 0xE3 = 0.887 = -2.24 semitones). The base's table was written for the base song's samples, so
  // inheriting it detunes the new slots differently: measured in Mesen on 999 Unused, two tracks playing
  // the same note on DIFFERENT slots sounded $12F2 vs $10DE, which is 200.2 cents - exactly the ratio of
  // the inherited bytes (0xFF vs 0xE3). The converted samples are all encoded at the S-DSP's own 32 kHz
  // natural rate (play::transcodePs1SamplesToBrr), so all of their slots must read the ONE unity scale
  // 0x00; it is written explicitly so a stale base value cannot survive. Only the used slots in the
  // window are written; every other byte of $FF00..$FFFF is the base's.
  bool replacedSampleSlots = false;
  for (const auto& [program, operand] : options.programMap) {
    (void)program;
    if (operand >= 0x40 && operand <= 0x4F) {
      replacedSampleSlots = true;
      break;
    }
  }
  if (replacedSampleSlots) {
    std::string written;
    std::string kept;
    for (int slot = 0x40; slot <= 0x4F; ++slot) {
      if (!context->writtenProgramOperands[static_cast<std::size_t>(slot)]) continue;
      // The per-slot pitch-scale byte: the caller's map wins; otherwise the base snapshot's byte is KEPT.
      // The PS1 -> BRR transcode writes its own computed bytes into the snapshot it hands over (the
      // driver's own `$FF00 + operand` table), so the converted slots arrive here already correct - the
      // writer must not clobber them with a default. A caller that replaces a bank without a transcode can
      // supply SpcExportOptions::slotTuning explicitly.
      const auto tuned = options.slotTuning.find(slot);
      const std::string at = "$" + hexText(static_cast<std::uint32_t>(0xFF00 + slot), 4);
      if (tuned != options.slotTuning.end()) {
        out.writeAram(static_cast<std::uint16_t>(0xFF00 + slot),
                      static_cast<std::uint8_t>(std::clamp(tuned->second, 0, 255)));
        if (!written.empty()) written += ", ";
        written += at + "=$" + hexText(static_cast<std::uint32_t>(std::clamp(tuned->second, 0, 255)), 2);
      } else {
        if (!kept.empty()) kept += ", ";
        kept += at + "=$" + hexText(static_cast<std::uint32_t>(out.readAram(
                                         static_cast<std::uint16_t>(0xFF00 + slot))), 2);
      }
    }
    result.diagnostics.push_back(
        "FF4 per-slot tuning: the ProgramChange handler reads the byte at $FF00+operand as a pitch scale "
        "(byte 0x00 = unity, 0x01..0x7F = 1 + b/256, 0x80..0xFF = b/256). " +
        (written.empty() ? std::string("No caller-supplied slotTuning bytes were given; ")
                         : ("Caller-supplied bytes written: " + written + ". ")) +
        "Base snapshot bytes kept for the remaining used slot(s): " +
        (kept.empty() ? std::string("none")
                      : kept + " (the PS1 -> BRR transcode writes its computed absolute-pitch bytes into "
                               "this table before the writer runs)") +
        ". No other entry of $FF00..$FFFF was touched.");
  }

  if (!options.title.empty()) out.setTitle(options.title);
  if (!options.gameTitle.empty()) {
    result.diagnostics.push_back(
        "the game title '" + options.gameTitle +
        "' was not written: SpcSnapshot has a song-title writer (0x2E) and no ID666 game-title writer, so "
        "the base's game field is kept");
  }

  // THE ECHO, BY PROVENANCE (see the enum above). Only a model that carries a REAL snapshot's registers may
  // replace the base's DSP block; the ROM path's corpus defaults must not overwrite the exact registers the
  // user's snapshot holds, and both decisions are reported.
  const EchoProvenance echoProvenance = echoProvenanceOf(sequence.snesEcho);
  if (!options.writeEchoState) {
    result.diagnostics.push_back(
        "echo: options.writeEchoState is false, so the base snapshot's DSP block is kept untouched" +
        std::string(sequence.snesEcho.present ? " (the model does carry S-DSP echo state)" : ""));
  } else {
    switch (echoProvenance) {
      case EchoProvenance::Exact: {
        writeSnesEcho(out, sequence.snesEcho);
        char echoLine[320];
        std::snprintf(echoLine, sizeof(echoLine),
                      "S-DSP echo written from the model's snapshot-derived state (source: %s): EON %s, "
                      "EVOL %u, EDL %u (16 ms units), EFB %u, FIR set %s, FLG echo writes %s",
                      sequence.snesEcho.source.c_str(),
                      ("$" + hexText(sequence.snesEcho.routingMask, 2)).c_str(),
                      static_cast<unsigned>(sequence.snesEcho.volume),
                      static_cast<unsigned>(sequence.snesEcho.delay),
                      static_cast<unsigned>(sequence.snesEcho.feedback),
                      sequence.snesEcho.fir[0] == 0x7F && sequence.snesEcho.fir[1] == 0 &&
                              sequence.snesEcho.fir[2] == 0 && sequence.snesEcho.fir[3] == 0 &&
                              sequence.snesEcho.fir[4] == 0 && sequence.snesEcho.fir[5] == 0 &&
                              sequence.snesEcho.fir[6] == 0 && sequence.snesEcho.fir[7] == 0
                          ? "0 (identity)"
                          : "from the model",
                      sequence.snesEcho.enabled ? "enabled" : "disabled");
        result.diagnostics.push_back(echoLine);
        break;
      }
      case EchoProvenance::Defaults:
        result.diagnostics.push_back(
            "echo: the model's state is corpus defaults (source: '" + sequence.snesEcho.source +
            "'); the base snapshot's DSP block is kept, which is the only exact echo available for this "
            "song. Writing the defaults would replace registers the user's snapshot measured.");
        break;
      case EchoProvenance::Unknown:
        result.diagnostics.push_back(
            "echo: the model's provenance (source: '" + sequence.snesEcho.source +
            "') is not a snapshot-derived one this writer trusts; the base snapshot's DSP block is kept "
            "rather than writing an unverified state");
        break;
      case EchoProvenance::None: {
        // THE PS1 REVERB -> FF4'S HARDCODED ECHO (the user's 2026-10-18 request; docs/87 section 4).
        // A PlayStation source carries no S-DSP state at all -- `SnesEchoState::present` is false for
        // every PS1 source (`akao_seq.h`) -- but its `0xC2`/`0xEA` reverb events are real, and the base
        // snapshot's DSP block is some OTHER song's FF4 echo rather than this song's. `reverbToEcho`
        // converts the PS1 amount and routing into FF4's measured house echo (EDL 5, EFB 0x46, identity
        // FIR set 0, EVOL from the loudest 0xEA depth; docs/31 sections 2.3, 5.1 and 5.2) and returns no
        // state for a dry song, in which case the base's block is kept exactly as before.
        const ReverbToEchoResult converted = reverbToEcho(sequence, "ff4");
        if (!converted.report.songUsedReverb) {
          result.diagnostics.push_back(
              "echo: the model carries no S-DSP echo state and no PS1 reverb event, so the base "
              "snapshot's DSP block is kept (a dry song must not acquire an echo)");
          break;
        }
        writeSnesEcho(out, converted.echo);
        result.diagnostics.insert(result.diagnostics.end(), converted.diagnostics.begin(),
                                  converted.diagnostics.end());
        break;
      }
    }
  }

  if (context->mappedPrograms + context->identityPrograms > 0) {
    result.diagnostics.push_back(
        "ProgramChange: " + std::to_string(context->mappedPrograms) + " mapped through options.programMap, " +
        std::to_string(context->identityPrograms) + " written as the model's own operand");
  }
  if (context->jumpLoopsWritten > 0) {
    result.diagnostics.push_back(
        std::to_string(context->jumpLoopsWritten) +
        " track(s) carry the model's playback loop as FF4 $E0 0 (loop point) .. $F0 (body end): the model's "
        "unconditional backward jump is the song loop, FF4's own form is an infinite $E0/$F0 pair (docs/24 "
        "Section 2.1), and the loop point is the event the jump returned to. Only ONE loop level per track "
        "is written; a track with several backward jumps is named and left unlooped rather than guessed.");
  }
  if (context->belowForty > 0) {
    result.diagnostics.push_back(
        std::to_string(context->belowForty) +
        " ProgramChange operand(s) below 0x40 were written. The FF4 driver stores the operand in the voice's "
        "SRCN field, so a value below 0x40 selects a resident boot sample, not the song's instrument: supply "
        "SpcExportOptions::programMap (model program -> 0x40 + sample-directory slot) for a model whose "
        "programs are FF4 sample ids");
  }
  if (context->dcPresetRecovered > 0 || context->dcFallbackGroups > 0) {
    result.diagnostics.push_back(
        "$DC level programs: " + std::to_string(context->dcPresetRecovered) +
        " recovered as a preset and " + std::to_string(context->dcFallbackGroups) +
        " written as $F2 volume commands (the model does not carry the preset index; the base's own $1D00 "
        "programs are the table the match was made against)");
  }
  if (context->ddFromBase > 0 || context->ddFitted > 0) {
    result.diagnostics.push_back(
        "ADSR bake: " + std::to_string(context->ddFromBase) +
        " GAIN rate(s) restored exactly from the base's own $DD commands and " +
        std::to_string(context->ddFitted) +
        " fitted against the measured GAIN table (docs/45 Section 2); attack and intermediate sustain "
        "levels are named per track above, not silently dropped");
  }

  result.tracksWritten = writeTracks;
  char summary[384];
  std::snprintf(summary, sizeof(summary),
                "FF4 SPC export: %d track(s), %d note(s), %d written event(s), %d dropped event(s); %u "
                "byte(s) written into the base's song region %s..%s (%u byte(s) available).",
                result.tracksWritten, result.notesWritten, result.eventsWritten, result.droppedEvents,
                static_cast<unsigned>(needed), aramText(facts.songBase).c_str(),
                aramText(static_cast<std::uint16_t>(facts.limit - 1)).c_str(),
                static_cast<unsigned>(capacity));
  result.diagnostics.push_back(summary);
  result.spc = out.toBytes();
  return {std::move(result), {}};
}

}  // namespace akseq::codec::snes
