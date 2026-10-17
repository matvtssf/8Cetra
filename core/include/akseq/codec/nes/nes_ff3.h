// Akao Sequencer — Final Fantasy III (NES, 1990) music decoder: Hiroshi Nakamura's engine in
// PRG bank $36 (docs/38, from Quantam's specification v1.0 + the everything8215 disassembly).
//
// WHAT CHANGED FROM FF2 (docs/38 §7): FIVE channels (square 1, square 2, triangle, NOISE, and the
// kick — the DMC driven in direct-load mode, docs/38 §3), indexed ASR volume envelopes (41
// entries) and pitch envelopes (16 entries) in bank $36, note auto-release (sustain = 3/4 of the
// note's length), hardware-sweep access (`$F8`), noise presets (`$F9`/`$FA`), TWO loop levels,
// per-channel `$FF` ends, and direct-BPM tempo (the accumulator ticks at ≥ 150 — docs/38 §2.4).
//
// THE KICK CHANNEL IS NOT PITCHED. Its note handler is `LDA #$FF / STA $4011` gated by song
// volume ≥ 5 (docs/38 §3): every kick note is a full-scale DAC pulse. The model records kick
// notes as percussion events with key 0; the conversion synthesizes the pulse (docs/39 §5).
//
// NOISE NOTES CARRY NOISE VALUES, NOT MIDI KEYS. The noise key table (docs/38 §2.6, the driver's
// own 4-octave table at 36:87BD) maps the note byte to a `$400E` period byte: octaves 0-1 are
// white noise, 2-3 are periodic (tonal, ≈50 cents sharp), and octaves 4-5 exist only for the
// presets. Ff3Note.key on the noise channel is the RAW NOISE VALUE; the channel kind tells the
// consumer what it means.
//
// THE WALK (driver-exact, same split as nes_ff1.h/nes_ff2.h): counted `$FB` loops replay under
// their two-level counters (`$FC` decrements the inner counter and jumps while non-zero; `$FD`
// is the volta — when the inner counter's bit0 is set it ends the inner loop and jumps); the
// walk stops when control returns to an already-processed `$FB`/`$FE`, at `$FF`, or at the
// budget. Loops are recorded as edges with plays normalised (n+1 for a counted `$FB nn`).
//
// ENVELOPES ARE SELECTED BY INDEX (docs/38 §4): the model records the (duty, volume-envelope
// index, pitch-envelope index) triple per track; the shared tables live at fixed bank-$36
// addresses (36:9A7C volume, 36:9EAB pitch) and their decode is Phase 3's job, exactly as FF2's
// address-addressed envelopes are recorded by address.

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::nes {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// --- layout constants (docs/38 §§1-2; code+tables in bank $36, data across mapped banks) ----

inline constexpr std::uint16_t kFf3BankBase = 0x8000;
inline constexpr int kFf3ChannelCount = 5;         // sq1, sq2, tri, noise, kick
inline constexpr int kFf3OctaveCount = 6;          // $EF-$F4; C2-B7 for squares
inline constexpr int kFf3LengthCodeCount = 16;
inline constexpr int kFf3VolumeEnvCount = 41;      // $29 structures at 36:9A7C
inline constexpr int kFf3PitchEnvCount = 16;       // word[0x10] at 36:9EAB
inline constexpr int kFf3LoopLevels = 2;           // `$FB` nests two deep (docs/38 §5)

// MIDI key of the lowest C: the frequency table's first entry is $06AB ≈ 65.4 Hz = C2
// (docs/38 §2.2), so key = 36 + octave*12 + pitchClass spans C2(36)-B7(95+12... the engine's own
// six octaves span C2-B7 = MIDI 36-107 for the squares.
inline constexpr int kFf3BaseMidiKey = 36;  // C2

// The tempo accumulator's threshold (docs/38 §2.4): `36/8B31-8B4C` adds the tempo byte to a
// 16-bit counter every frame and fires a tick when it reaches $96 = 150 (the high-byte subtract
// is `SBC #$00`). tick = 2.5/t seconds; one tick is one frame at the default 150.
inline constexpr int kFf3TempoThreshold = 150;

inline constexpr std::size_t kFf3MaxEventsPerTrack = 100000;

// The song pointer tables (docs/38 §1.1): five segments, each an array of words at a fixed CPU
// address in a mapped bank. {first track id, table CPU address, containing-bank id}.
struct Ff3TableSegment {
  int firstTrack;             // first track id covered ($00-based)
  std::uint16_t tableCpu;     // CPU address of the segment's first entry
  std::uint8_t bank;          // the PRG bank mapped for it
};
inline constexpr Ff3TableSegment kFf3TrackTables[] = {
    {0x00, 0xA000, 0x37}, {0x19, 0xA000, 0x38}, {0x2B, 0x8C77, 0x36},
    {0x37, 0xB3AE, 0x39}, {0x3B, 0xB400, 0x09},
};
inline constexpr int kFf3SongCount = 65;  // $00-$40

// The driver's own duration table (36:8805, verbatim; identical values to FF2's — docs/38 §2.2).
[[nodiscard]] std::span<const std::uint16_t, kFf3LengthCodeCount> ff3Durations() noexcept;

// The noise key table (36:87BD, verbatim; docs/38 §2.6): SIX octaves × 12 keys → the `$400E`
// byte. Values ≥ $80 select the periodic mode (octaves 2-3); octave 4 is the closed-hi-hat row
// ($04) and octave 5 the snare row ($0B) — the two `$F9`/`$FA` presets.
[[nodiscard]] std::span<const std::uint8_t, 72> ff3NoiseKeys() noexcept;

// The frequency table (36:872D, verbatim): six octaves × twelve 11-bit periods, indexed
// [octave * 12 + pitchClass], octave 0 = C2. The same table serves squares and triangle.
[[nodiscard]] std::span<const std::uint16_t, 72> ff3NoteFreqs() noexcept;

// --- the decoded model ------------------------------------------------------

enum class Ff3Channel : std::uint8_t {
  Square1 = 0,
  Square2 = 1,
  Triangle = 2,
  Noise = 3,
  Kick = 4,
};

struct Ff3Note {
  std::int32_t tick = 0;
  std::int32_t key = 0;            // MIDI for sq/tri (36 + octave*12 + pitch); the RAW noise
                                   // value for noise; 0 for kick (no pitch)
  std::int32_t lengthTicks = 0;    // the written span; auto-release = 3/4 (docs/38 §4.2)
  std::uint8_t lengthCode = 0;
  std::uint8_t octave = 0;
  std::uint16_t offset = 0;        // CPU offset of the note byte
};

struct Ff3Event {
  std::uint16_t offset = 0;
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  // The command's own operand bytes where it has them (`$E0` tempo, `$F5-$F7` timbre, `$F8` sweep,
  // `$FB` loop count), else zero. Kept because the hub landing (nes_hub.cpp) must copy the SOURCE's
  // bytes rather than re-derive them.
  std::array<std::uint8_t, 2> operands{};
  std::uint8_t operandBytes = 0;
  const char* mnemonic = "?";
};

struct Ff3LoopEdge {
  enum class Kind : std::uint8_t {
    Begin,     // `$FB nn` (level armed)
    End,       // `$FC` (inner counter decremented; jump while non-zero)
    Volta,     // `$FD` (jump taken when the inner counter's bit0 is set)
    Goto,      // `$FE`
  };
  Kind kind = Kind::Goto;
  std::uint16_t atOffset = 0;
  std::uint16_t destOffset = 0;
  std::int32_t count = 0;
  bool infinite = false;
};

struct Ff3Track {
  Ff3Channel channel = Ff3Channel::Square1;
  bool present = false;
  std::uint16_t startOffset = 0;
  std::vector<Ff3Note> notes;
  std::vector<Ff3Event> events;
  std::vector<Ff3LoopEdge> loopEdges;
  std::vector<std::string> diagnostics;
  bool reachedEnd = false;
  bool loopsForever = false;
  bool budgetExhausted = false;
  std::uint16_t loopDest = 0;
  std::int32_t loopTick = 0;
  std::int32_t endTick = 0;
  // Channel state at the end of the pass.
  int tempo = 150;                 // BPM (docs/38 §2.4)
  bool tempoSeen = false;          // this channel's own stream sent `$E0` (see decodeFf3Song)
  int channelVolume = 15;          // `$E1-$EE`; 2..15
  int octave = 0;                  // 0..5
  int dutyPercent = 125;           // 125/25/50 ($F5-$F7); stored as the percent
  int volumeEnvIndex = -1;         // `$F5-$F7` operand 2 ($FF = none)
  int pitchEnvIndex = -1;          // operand 3 ($FF = none)
};

struct Ff3Song {
  std::uint8_t trackNumber = 0;    // $00-$40
  std::array<std::uint16_t, kFf3ChannelCount> streamOffsets{};  // CPU addresses, $FFFF = absent
  std::vector<Ff3Track> tracks;
  std::size_t noteCount = 0;
  std::vector<std::string> diagnostics;
};

// Decode one channel's stream. Same termination contract as decodeFf1Track/decodeFf2Track.
[[nodiscard]] Result<Ff3Track> decodeFf3Track(std::span<const std::uint8_t> bank,
                                              std::uint16_t startOffset, Ff3Channel channel);

// Decode one song from the five stream addresses (the caller resolved the pointer-table segment;
// docs/38 §6). `$FFFF` = absent channel. `trackNumber` must be $00-$40.
[[nodiscard]] Result<Ff3Song> decodeFf3Song(std::span<const std::uint8_t> bank,
                                            const std::array<std::uint16_t, kFf3ChannelCount>&
                                                streamOffsets,
                                            std::uint8_t trackNumber);

// ONE ASR VOLUME ENVELOPE, as the driver stores it: a directory entry holds pointers to the envelope's
// attack, decay and release data (ff3j.asm, bank $36, at $9A7C). Levels are 0..15, which is what the
// driver multiplies by the channel volume: `volume = channelVolume * (envelopeValue + modification)`.
//
// THE THREE PHASES ARE NOT THE SAME KIND OF TABLE (docs/38 §4.2):
//   * ATTACK is a plain byte list, one level per FRAME ($0-$F); it sets the starting level, and many FF3
//     "attack" tables are used as decays.
//   * DECAY and RELEASE are a FADE RATE plus a modification table: the first byte is the rate `r` in
//     hundredths of a level unit per frame (100 = one unit/frame), then `0LLLLLLL vv` = apply signed
//     offset `vv` for `L` frames, `1ooooooo` = loop back `o` bytes, `00` = end of table, after which the
//     fade continues unchanged.
//
// Reading the last two as LEVEL RUNS is the defect behind "the decay is still not working": envelope 0's
// decay pointer is `00 00` (rate 0, empty table) and the decoder returned seventeen "levels" for it, so
// the held trajectory saturated at 127. `attack` stays the level run it is; `decay`/`release` are kept
// VERBATIM for diagnostics, and the parsed form is `decayPhase`/`releasePhase`.
struct Ff3EnvelopePhase {
  std::uint8_t fadeRate = 0;  // hundredths of a level unit per frame; 100 = one unit per frame
  bool present = false;       // false when the pointer was unreadable or the data empty
  struct Step {
    std::uint8_t frames = 0;
    std::int8_t offset = 0;   // signed, as the driver adds it to the per-frame copy
  };
  std::vector<Step> steps;
  std::uint16_t loopTo = 0;   // `1ooooooo`: loop back this many bytes into the table; 0 = no loop
  bool loops = false;
  std::uint16_t pointer = 0;  // where the phase's data sits, for diagnostics
};

struct Ff3AsrEnvelope {
  std::vector<std::uint8_t> attack;   // the run stored inline, right after the entry's three pointers
  std::vector<std::uint8_t> decay;    // VERBATIM, diagnostics only - see `decayPhase`
  std::vector<std::uint8_t> release;  // VERBATIM, diagnostics only - see `releasePhase`
  Ff3EnvelopePhase decayPhase;
  Ff3EnvelopePhase releasePhase;
  std::uint16_t entry = 0;            // the entry's own address, for diagnostics
};

// THE LEVEL TRAJECTORY THE DRIVER ACTUALLY PLAYS, one level per frame, from the entry's own tables. The
// attack run is one level per frame; after it the decay phase's fade rate lowers the level while its
// modification table offsets the per-frame COPY (the driver keeps the faded value in $7FE4 and reloads
// $D5 from it every frame, so offsets do not accumulate). `ended` says the level reached 0, which is what
// ends the note (docs/38 §4.2).
//
// THE TRAJECTORY IS AS LONG AS THE ENVELOPE PLAYS, not as long as the tables are: a fade rate of 0 holds
// the level, and the caller's own note length decides where it stops. There is deliberately no "held"
// early exit - a held level must still produce one entry per frame, or a caller counting frames would see
// a three-entry table where the hardware plays three hundred frames.
struct Ff3EnvelopeLevels {
  std::vector<std::uint8_t> levels;  // 0..15, one per frame, silent once it reaches 0
  bool ended = false;
};
[[nodiscard]] Ff3EnvelopeLevels ff3EnvelopeLevels(const Ff3AsrEnvelope& envelope,
                                                  std::size_t maxFrames = 1024);

// THE TRAJECTORY THE DRIVER PLAYS FOR ONE NOTE OF `noteFrames` FRAMES, INCLUDING THE FORCED RELEASE.
//
// `ff3EnvelopeLevels` above plays the attack and then the sustain phase until the level reaches 0 - the
// whole story only for a note long enough for the envelope to die inside it. docs/38 §4.2: the driver sets
// the SUSTAIN time to 3/4 of the note's total length and then FORCES the release phase, so a note that has
// not decayed by then is faded out by its own release table (the entry's third pointer). A trajectory that
// stops at the note's end without that release CUTS the note where the hardware fades it - the user's
// Crystal Cave "missing a crescendo fade ... fade out", and the same defect on every FF3 note whose
// envelope outlives the note.
[[nodiscard]] Ff3EnvelopeLevels ff3EnvelopeLevelsForNote(const Ff3AsrEnvelope& envelope,
                                                       std::size_t noteFrames,
                                                       std::size_t maxFrames = 1024);

// Decode the whole volume-envelope directory. `window` is bank $36's $8000-$9FFF image, which is where the
// driver keeps it - NOT the music bank the streams come from. The count comes from the DRIVER's own table
// ($9A7C through $9ACC, 33 entries), not from a guess: docs/38 said 41 and the ROM says 33.
inline constexpr int kFf3VolumeEnvelopeCount = 33;
[[nodiscard]] Result<std::vector<Ff3AsrEnvelope>> decodeFf3VolumeEnvelopes(
    std::span<const std::uint8_t> window);

// ONE FF3 PITCH ENVELOPE (the vibrato/slide table), decoded from bank $36.
//
// `$F5-$F7`'s THIRD operand selects one of SIXTEEN entries. `36:9EAB` is a table of sixteen
// little-endian pointers (`word[0x10]`, docs/38 §4.1) and each entry's data is a run of TWO-BYTE
// pairs, not one-byte entries:
//
//     ff oo   apply signed period offset `oo` and hold it for `ff` frames
//     00      end of envelope
//     lo...   loop: the byte's high bit is set and the low seven bits are subtracted from the
//             CURRENT data offset, so `0xFC` returns three bytes (i.e. to the previous pair)
//
// This is docs/38 §4.1's format with the two BYTE-ORDER ERRORS the ROM settles: the pair is
// `LLLLLLLL oooooooo` = wait L frames THEN a signed offset (the doc prints it as `0LLLLLLL pp`),
// and the loop operand is relative to the OFFSET byte's own address (the doc's "move the envelope
// position back o bytes" without saying from where).
//
// VERIFIED against the ROM, `36:9EF4` = `18 00 | 06 FF | 06 01 | FC` (envelope 7): hold offset 0 for
// 24 frames, then -1 for 6, +1 for 6, and loop to the -1 pair. That is a 12-frame square in
// period-offset space = 5.01 Hz, and it is the envelope the hardware trace shows on FF3 song 42's
// first square (scratch/nes/ff3_battle2_song.jsonl: the low period byte holds $7E for 24 frames and
// then alternates $7D/$7E in exact 6-frame runs).
struct Ff3PitchEnvelope {
  std::uint16_t pointer = 0;   // the entry's own address in bank $36
  bool present = false;
  struct Step {
    std::uint8_t frames = 0;   // how long the offset is held
    std::int8_t offset = 0;    // signed period units, added to the low period byte
  };
  std::vector<Step> steps;
  // The loop's destination as an INDEX INTO `steps` (-1 when the envelope terminates instead).
  int loopStep = -1;
  // THE LEADING RUN OF ZERO-OFFSET STEPS IS THE ARMING DELAY: the driver writes nothing while the
  // offset is 0, so the note sits at its written period for those frames and the vibrato starts
  // after them. This is the delay an AKAO `0xB4` carries.
  std::uint16_t delayFrames = 0;
  // The largest |offset| AFTER the delay — the depth in NES period units (the unit is absolute, so
  // the cents it is worth depends on the note; see `nesPitchDepthForNote`).
  int amplitude = 0;
};

// Decode the sixteen FF3 pitch envelopes from bank $36's window (the same $8000-$9FFF image
// `decodeFf3VolumeEnvelopes` takes).
[[nodiscard]] Result<std::vector<Ff3PitchEnvelope>> decodeFf3PitchEnvelopes(
    std::span<const std::uint8_t> window);

// One step of an expanded envelope: a level (0..15) to write at an absolute tick.
struct Ff3EnvelopeStep {
  std::int32_t tick = 0;
  std::uint8_t level = 0;
};

// Expand an envelope into the steps the driver would play. THE TIMING IS PASSED IN, NOT ASSUMED:
// `stepTicks` is how many master ticks one driver call covers - `ff3EnvelopeStepTicks` below measures it -
// and `releaseTick` is where the release run begins (the driver's auto-release). Neither is guessed here.
//
// The attack run plays from `startTick`, the decay run follows it, and the release run is laid so it ENDS
// at `releaseTick`. Steps land at `startTick + round(i * stepTicks)`, so a fractional interval (a frame is
// 2.2 master ticks at Battle 2's 165 BPM, not a whole number of them) does not drift over a long run.
[[nodiscard]] std::vector<Ff3EnvelopeStep> ff3EnvelopeSteps(const Ff3AsrEnvelope& envelope,
                                                            std::int32_t startTick,
                                                            double stepTicks,
                                                            std::int32_t releaseTick);

// HOW LONG ONE ENVELOPE CALL IS, in the same master ticks `ff3EnvelopeSteps` takes.
//
// THE DRIVER CALLS ITS VOLUME-ENVELOPE ROUTINE ONCE PER NES FRAME, NOT ONCE PER MUSIC TICK
// (scratch/quantam/ff3j.asm):
//   `36/8B2D` "update music channels" adds the tempo to the tick accumulator, and when the sum does NOT
//   reach 150 it falls through to `36/8B86`, which calls `36/857D` "update channel envelopes" once for
//   every music channel. The tick path (`36/8B4E`) runs the channel SCRIPTS and then jumps back to the
//   accumulator test, so a frame that fires a tick still reaches the envelope call - the call is per
//   FRAME at every tempo. One call advances one level of the run it is in (`36/85FA`).
//
// So the step interval is one frame, and the caller's own tick law turns that into master ticks: a tick
// lasts `150/bpm` frames (docs/38 §2.4), which is `bpm/150` ticks per frame, and this import widens an NES
// tick to two master ticks (nes_hub.h's `kNesTicksToMaster`, the frame law whose reference tempo is 150).
// A step is therefore `2 * bpm / 150` master ticks: exactly 2 at 150 BPM, 2.2 at Battle 2's 165.
//
// MEASURED on the hardware (scratch/nes/ff3_battle2_song.jsonl, 1,789,773 Hz clock): in the first 10 s the
// driver writes $4000 and $4004 exactly 601 times each - 60.1 writes/s, the frame rate - and the attack
// run's paired levels (`0F 0F 0E 0E 0D ...`) each hold two frames, i.e. one run byte per frame. A fixed
// two master ticks is 1/2.2 = 10 % fast at 165 BPM, and it is the frame law's own value only at 150.
[[nodiscard]] double ff3EnvelopeStepTicks(double bpm) noexcept;

// THE DRIVER'S ENVELOPE, AS AN ARTICULATION'S ADSR.
//
// The NES has no per-voice ADSR: FF3's driver advances a 4-bit level once per `stepTicks` call
// (ff3EnvelopeSteps above). The PSX SPU has no per-call API either - it has an ADSR register - so an
// envelope that the driver plays by stepping a register has to become the articulation's envelope, and
// that is what this returns: the eight AKAO ADSR fields (`play::adsrFromFields`' own encoding) whose
// SPU trajectory is the closest fit to the driver's curve.
//
// `stepIntervalSeconds` is the real duration of one driver call (the caller owns it, because only the
// caller knows the tick law), `noteSeconds` is the note's own length. `missSeconds` is the RMS of the
// level error against the target curve, so a caller or a test can say HOW good the fit is instead of
// assuming it is good.
//
// The fit is over the region an ADSR can express: a linear attack (the driver's levels rise through the
// attack run), then decay/sustain to the envelope's own floor. The register values are searched, not
// derived, because the SPU's decay is exponential and the driver's runs are not - and the value that
// lands closest is the one worth writing, not the one a formula suggests.
struct Ff3EnvelopeAdsr {
  std::array<std::uint8_t, 8> fields = {0, 15, 15, 127, 0, 1, 1, 4};
  double missSeconds = 0.0;
};

[[nodiscard]] Ff3EnvelopeAdsr adsrForFf3Envelope(const Ff3AsrEnvelope& envelope,
                                                 double stepIntervalSeconds, double noteSeconds,
                                                 unsigned sampleRate = 44100);

// The window a whole envelope occupies when the driver plays it once: attack run, then decay run, at
// `stepTicks` per call. Used to turn the curve into a duration the ADSR fit can be measured against.
[[nodiscard]] std::int32_t ff3EnvelopeTicks(const Ff3AsrEnvelope& envelope,
                                            std::int32_t stepTicks);

// Milliseconds until a fitted envelope first reaches silence on the SPU model, or -1 when it holds for
// ever. This is the measurement behind "the fadeout is now an ADSR": a fitted envelope that never
// reaches zero is a hold, not the driver's fade.
[[nodiscard]] double adsrFallToSilenceMs(const std::array<std::uint8_t, 8>& fields,
                                         unsigned sampleRate = 44100);

// The level the same envelope has reached after `seconds` (0..0x7FFF), so a fall can be checked at a
// point rather than only at its end.
[[nodiscard]] double adsrLevelAtSeconds(const std::array<std::uint8_t, 8>& fields, double seconds,
                                        unsigned sampleRate = 44100);

}  // namespace akseq::codec::nes
