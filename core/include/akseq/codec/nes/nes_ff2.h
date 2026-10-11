// Akao Sequencer — Final Fantasy II (NES, 1988) music decoder: Hiroshi Nakamura's engine in
// PRG bank $0D (docs/37, from Quantam's specification v1.0 + the everything8215 disassembly).
//
// WHAT CHANGED FROM FF1 (docs/37 §6): six octaves (C2-B7, triangle an octave lower for the same
// period), a REAL tempo (a global accumulator ticks every `75/operand` frames — BPM = 2·operand,
// default operand 75 = 150 BPM, max 360), rests that properly silence, ties that may appear
// anywhere while a note sounds, ONE FIXED 16-entry duration table, ADDRESS-addressed volume and
// pitch envelopes (not indices), the odd-loop break, and end-of-track + RESUME-PREVIOUS-TRACK.
// Still three channels (square 1, square 2, triangle) — the noise channel is not part of the
// music engine at all, and there is no DPCM (docs/37 §1, §7).
//
// THE WALK (driver-exact, same split as nes_ff1.h): a counted `$F7 nn`/`$F8-$FB` loop replays its
// body until `FC` expires the counter (one counter per channel — single level, unnested); `FD`
// ends the loop and jumps when the counter is ODD (the "play twice, different second pass"
// break); `FE` is a goto. Loops are recorded as EDGES with plays normalised, and the walk stops
// when control returns to an already-processed loop command or a goto forms a cycle — that is an
// FF2 song's infinite loop. `$FF` ends the whole track. Quantam's "Loop Shenanigans" (loops used
// as if/else and subroutines) are recorded as the edges they take on the FIRST pass; the walk is
// one pass for control flow whose destination was already visited, and everything it skips is a
// named state, never silence.
//
// ENVELOPES ARE DATA AT ADDRESSES. `$F6` carries a ctrl-1 byte and two envelope ADDRESSES
// ($FFFF = none). The model decodes the referenced envelope streams (docs/37 §3) so the
// conversion has the real curves, not just pointers: volume entries `Lv` (value nibble, wait
// frames), pitch entries `Lv` in sign-magnitude (0-7 = ADD to the period = pitch DOWN, 8-15 =
// SUBTRACT d-8 = pitch UP), `00` = end, `0o` = loop back o bytes. No FF2 volume envelope uses
// the loop [Q]; the decoder supports it anyway.
//
// THE NOTE AUTO-RELEASE AND MID-NOTE ENVELOPE CHANGES of FF2 (a tie need not follow its note,
// and envelope positions reset only at note-on) are recorded as the events themselves; the
// converter owns their interpretation (docs/39 §3.2).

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

// --- layout constants (docs/37 §§1-2; bank $0D, CPU $8000-$BFFF) ------------

inline constexpr std::uint16_t kFf2BankBase = 0x8000;
inline constexpr std::size_t kFf2BankWindowSize = 0x4000;

inline constexpr int kFf2ChannelCount = 3;      // square 1, square 2, triangle
inline constexpr int kFf2OctaveCount = 6;       // $F0-$F5; C2-B7 for squares
inline constexpr int kFf2LengthCodeCount = 16;  // the low nibble of a note/rest/tie byte
inline constexpr int kFf2MaxTempoOperand = 180; // $E0's operand; BPM = 2 * operand

// MIDI key of the engine's lowest C: octave 0 begins at C2 (docs/37 §2.3), so key =
// 36 + octave*12 + pitchClass spans C2(36)-B7(95) for the squares.
inline constexpr int kFf2BaseMidiKey = 36;  // C2

inline constexpr std::size_t kFf2MaxEventsPerTrack = 100000;

// The song pointer table: 31 little-endian words at CPU $9E0D (file offset $35E1D within the
// iNES/NSF image), each an address of a 3-word track header (docs/37 §1.1). Track ids $00-$1E.
inline constexpr std::uint16_t kFf2TrackTableCpu = 0x9E0D;
inline constexpr int kFf2TrackCount = 31;

// The ONE duration table (`$9CFD`, docs/37 §2.2): 16 tick counts, whole = 96 ticks at PPQN-48-like
// granularity. Quoted from the disassembly; the docs/37 table is the same numbers in decimal.
[[nodiscard]] std::span<const std::uint16_t, kFf2LengthCodeCount> ff2Durations() noexcept;

// The tick duration in SECONDS for a tempo operand: the accumulator ticks every `75/operand`
// frames at 60.0988 Hz, so `tickSeconds = 75 / (60.0988 * operand)` — at the default 75 that is
// exactly one frame. BPM = 2 * operand (docs/37 §2.4).
[[nodiscard]] double ff2TickSeconds(int tempoOperand) noexcept;
[[nodiscard]] double ff2TempoToBpm(int tempoOperand) noexcept;

// --- decoded envelope streams (docs/37 §3) ----------------------------------

struct Ff2VolumeEnvelope {
  // (value 0-15, wait frames) steps; `loopOffset` = byte offset within the stream where the loop
  // returns to, or -1 when the envelope terminates (`00`). The hardware volume is
  // floor(channelVolume * value / 15).
  std::uint16_t address = 0xFFFF;
  bool present = false;
  struct Step {
    std::uint8_t value = 0;
    std::uint8_t waitFrames = 0;
  };
  std::vector<Step> steps;
  int loopOffset = -1;
};

struct Ff2PitchEnvelope {
  // (signed period delta, wait frames); 0-7 = add (pitch DOWN), 8-15 = subtract d-8 (pitch UP).
  // Deltas are relative and cumulative on the LOW period byte, clamped to $100 boundaries
  // (docs/37 §3.2's centre-drift and stopped-slide artifacts).
  std::uint16_t address = 0xFFFF;
  bool present = false;
  struct Step {
    std::int8_t delta = 0;
    std::uint8_t waitFrames = 0;
  };
  std::vector<Step> steps;
  int loopOffset = -1;
};

// Decode an FF2 volume envelope at a bank address. `address` is a CPU address in the window;
// `$FFFF` is the documented "none" and returns a present=false envelope without error.
[[nodiscard]] Result<Ff2VolumeEnvelope> decodeFf2VolumeEnvelope(std::span<const std::uint8_t> bank,
                                                                std::uint16_t address);
// Decode an FF2 pitch envelope at a bank address ($FFFF = none).
[[nodiscard]] Result<Ff2PitchEnvelope> decodeFf2PitchEnvelope(std::span<const std::uint8_t> bank,
                                                              std::uint16_t address);

// --- the decoded model ------------------------------------------------------

enum class Ff2Channel : std::uint8_t {
  Square1 = 0,
  Square2 = 1,
  Triangle = 2,
};

struct Ff2Note {
  std::int32_t tick = 0;           // ticks (the fixed duration table's unit)
  std::int32_t key = 0;            // MIDI: kFf2BaseMidiKey + octave*12 + pitchClass
  std::int32_t lengthTicks = 0;    // this byte's span; following ties extend the sounding length
  std::uint8_t lengthCode = 0;
  std::uint8_t octave = 0;
  std::uint16_t offset = 0;        // CPU offset of the note byte
};

struct Ff2Instrument {
  // The `$F6` payload: the ctrl-1 template (duty/volume bits) and the two envelope addresses.
  std::uint8_t ctrl = 0x30;
  std::uint16_t volumeEnvelope = 0xFFFF;  // CPU address, or $FFFF = none
  std::uint16_t pitchEnvelope = 0xFFFF;
  // THE VOLUME ENVELOPE'S OWN STEPS, decoded where the bank is still in hand. For FF2 the audible
  // "volume macro" IS this curve — `floor(channelVolume * value / 15)`, docs/37 §3.1 — and the static
  // `$E1-$EF` write is IGNORED by the hardware whenever an envelope is selected (§2.3). Without these
  // steps the landing could only emit the static level, which is why the user heard no volume
  // expression on FF2's macro instruments at all.
  Ff2VolumeEnvelope volume;
};

struct Ff2Event {
  std::uint16_t offset = 0;
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  // The command's own operand byte where it has one (`$E0` tempo, `$F7` loop count), else 0. Kept
  // because the hub landing (nes_hub.cpp) must copy the SOURCE's bytes rather than re-derive them.
  std::uint8_t operand = 0;
  // `$F6`'s decoded payload, so an instrument change is transcribable at the tick it happened
  // instead of only as the track's final state.
  Ff2Instrument instrument{};
  const char* mnemonic = "?";
};

struct Ff2LoopEdge {
  enum class Kind : std::uint8_t {
    Begin,      // `$F7 nn` / `$F8-$FB` (counter armed; the body follows)
    End,        // `$FC` (decrement; jump while non-zero)
    OddBreak,   // `$FD` (jump when the counter is odd)
    Goto,       // `$FE`
  };
  Kind kind = Kind::Goto;
  std::uint16_t atOffset = 0;
  std::uint16_t destOffset = 0;
  std::int32_t count = 0;          // the armed counter for Begin (2-5, or the operand)
  bool infinite = false;           // a goto/return that closed a cycle: the walk stopped here
};

struct Ff2Track {
  Ff2Channel channel = Ff2Channel::Square1;
  bool present = false;           // the header's pointer was not $FFFF
  std::uint16_t startOffset = 0;
  std::vector<Ff2Note> notes;
  std::vector<Ff2Event> events;
  std::vector<Ff2LoopEdge> loopEdges;
  std::vector<std::string> diagnostics;
  bool reachedEnd = false;        // terminated at `$FF`
  bool loopsForever = false;      // stopped at a control-flow cycle
  bool budgetExhausted = false;
  std::uint16_t loopDest = 0;
  std::int32_t loopTick = 0;
  std::int32_t endTick = 0;
  // Channel state at the end of the pass. Tempo is GLOBAL (one accumulator) but recorded per
  // track as the value in force when that track's pass ended.
  int tempoOperand = 75;          // BPM = 2 * this; the accumulator's default (docs/37 §2.4)
  int channelVolume = 15;         // `$E1-$EF`; triangle never carries one
  int octave = 0;                 // 0..5; MUST be set before the first note (docs/37 §2.3)
  Ff2Instrument instrument{};
  int notesBeforeInstrument = 0;  // notes played before any `$F6` (a conversion diagnostic)
};

struct Ff2Song {
  std::uint8_t trackNumber = 0;   // 0..30, the pointer-table index
  std::array<std::uint16_t, kFf2ChannelCount> headerOffsets{};  // CPU addresses of the 3 headers
  std::vector<Ff2Track> tracks;
  std::size_t noteCount = 0;
  std::vector<std::string> diagnostics;
};

// Decode one channel. `startOffset` is a CPU address of the channel's first byte ($FFFF handling
// is the caller's — decodeFf2Song). Same termination contract as decodeFf1Track.
[[nodiscard]] Result<Ff2Track> decodeFf2Track(std::span<const std::uint8_t> bank,
                                              std::uint16_t startOffset, Ff2Channel channel);

// Decode one song: `trackNumber` indexes the 31-entry pointer table; the entry's three words are
// the channel stream addresses ($FFFF = absent channel). Streams that are absent decode as
// present=false, zero-event tracks.
[[nodiscard]] Result<Ff2Song> decodeFf2Song(std::span<const std::uint8_t> bank,
                                            std::uint8_t trackNumber);

}  // namespace akseq::codec::nes
