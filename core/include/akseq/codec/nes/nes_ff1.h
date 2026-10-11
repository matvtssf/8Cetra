// Akao Sequencer — Final Fantasy (NES, 1987) music decoder: the 2A03 engine in PRG bank $0D.
//
// Sources, in authority order (docs/36 is the write-up of everything below):
//   * Entroper/FF1Disassembly (= Disch's commented disassembly), `Final Fantasy
//     Disassembly/bank_0D.asm` — the engine's own code and tables. The format comment is at
//     lines 25-49, the score walker `Music_DoScore` at $B194, the loop code `Music_LoopCode`
//     at $B217, and every table this header carries is a verbatim copy of the driver's LUT.
//   * GilGalad75's independent ASM6 rebuild of the same driver (GameFAQs 2010), which agrees
//     byte for byte everywhere it overlaps (one typo'd envelope line excepted — the
//     disassembly's ROM bytes are authoritative).
//   * docs/36-ff1-nes-music-format.md — this project's write-up, with the evidence tags.
//
// WHAT THE ENGINE IS (docs/36 §1): three music channels — square 1, square 2, triangle — each
// with its own byte stream. No noise in music (the driver's noise branch is an unused remnant),
// no DPCM (the only $4010-$4013 access in the whole ROM is the boot-time IRQ disable). One tick
// is one video frame (60.0988 Hz NTSC): `ch_lenctr` is decremented once per frame by `MusicPlay`
// and there is no tempo divider — "tempo" is which of SIX 16-entry note-length tables a channel
// reads, and the length-table pointer is PER CHANNEL ($B2B8 stores into `ch_lentblptr,X`), so
// two channels can play at different tempos. All of that is per-channel state in the model below.
//
// THE WALK IS DRIVER-EXACT, AND IT SPLITS THE TWO LOOP KINDS (docs/39 §6.2, docs/10 §10.8). The
// driver has ONE loop counter per channel (`Music_LoopCode`'s ch_loopctr), so counted loops
// cannot nest. A counted `$Dn` (n>0) REPLAYS its body: the counter arms to n on the first
// encounter and the walk follows the jump until the counter expires — the body plays n+1 times,
// which is the format's own bound, so the replay is finite and the decoded notes are exactly
// what the driver plays. An infinite `$D0` has no bound, so the walk stops when control returns
// to a `$D0` it has already processed — that repetition belongs to the loop edge and the
// consumer (the FF7 rule: the decoder does not unroll infinite loops; the player unrolls). Loop
// edges and their events are recorded ONCE, on the first encounter. The walk also stops at `$FF`
// (only the Ending track uses it) or at the event budget; every stop is a named state on the
// result rather than a silent one.
//
// THE REST QUIRK (docs/36 §2.2). `$C0-$CF` advances the timeline for every channel but only
// silences the TRIANGLE: "rests are really only rests for the triangle, and are more like
// 'sustain note' for the squares" (the disassembly's own comment on `Music_Rest`). The model
// records the rest event faithfully; applying the quirk is the consumer's job, because the model
// carries the channel kind.
//
// THE BUGGED OCTAVES (docs/36 §2.2). `$DC-$DF` mask `$07` but the frequency table has only four
// octaves (`lut_OctaveOffset` is six entries, "last two entries are useless"), so `$DC-$DF`
// index past the table. The walk records the event and marks the octave unrepresentable: a note
// played under it decodes with `key = -1` and a diagnostic, because the driver reads garbage
// periods that the model refuses to invent.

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

// --- layout constants (docs/36 §§1-2; bank $0D, CPU $8000-$BFFF) ------------

// The bank window the engine maps at CPU $8000. Stream offsets in this model are CPU addresses
// (the pointer table stores them that way, e.g. Prelude sq1 = $80C0), converted to indexes by
// subtracting this base.
inline constexpr std::uint16_t kFf1BankBase = 0x8000;
inline constexpr std::size_t kFf1BankWindowSize = 0x4000;  // $8000-$BFFF

inline constexpr int kFf1ChannelCount = 3;        // square 1, square 2, triangle
inline constexpr int kFf1OctaveCount = 4;         // $D8-$DB; the table has no more
inline constexpr int kFf1TempoTableCount = 6;     // $F9-$FE select one of six length tables
inline constexpr int kFf1LengthCodeCount = 16;    // the low nibble of a note/rest byte
inline constexpr int kFf1EnvPatternCount = 16;    // $E0-$EF
inline constexpr int kFf1EnvPatternSize = 32;     // entries per pattern, last one sustained
inline constexpr int kFf1EnvSpeedCount = 16;      // $F8's low nibble indexes this
inline constexpr int kFf1FreqCount = kFf1OctaveCount * 12;

// MIDI key of the engine's lowest C. The frequency table's first entry is $0357, and
// f = 1789773/(16·(855+1)) ≈ 130.9 Hz = C3 (docs/36 §2.2), so octave 0 spans C3-B3 and the
// engine's whole range is C3-B6 for the squares (the triangle sounds an octave lower for the same
// period — a property of the hardware, carried by the eventual sample's unity key, not by keys
// here).
inline constexpr int kFf1BaseMidiKey = 48;  // C3

// The event budget, in the spirit of akao_seq.h's kMaxEventsPerTrack: a runaway walk (a corrupted
// pointer table, a hand-edited stream) must terminate with a named state rather than spin.
inline constexpr std::size_t kFf1MaxEventsPerTrack = 100000;

// --- the driver's own tables (verbatim; every value cited in docs/36) -------

// `lut_NoteFreqs` at $B2F9 (file $37309): four octaves × twelve 11-bit timer periods, indexed
// [octave * 12 + pitchClass], octave 0 = C3. The same table serves squares and triangle.
[[nodiscard]] std::span<const std::uint16_t, kFf1FreqCount> ff1NoteFreqs() noexcept;

// `lut_NoteLengths` at $B359 (file $37369): six tempo tables of sixteen frame counts, indexed
// [tempoTable * 16 + lengthCode]. The frames-per-length law: one tick = one frame, so these are
// also the tick counts (docs/36 §3).
[[nodiscard]] std::span<const std::uint8_t, kFf1TempoTableCount * kFf1LengthCodeCount>
ff1TempoLengths() noexcept;

// `lut_EnvSpeeds` at $B3B9 (file $373C9): envelope traversal speeds in 8.3 fixed point
// (steps per frame × 8). A speed of $0C is 1.5 steps per frame. The top entry, $80, is 16
// steps per frame.
[[nodiscard]] std::span<const std::uint8_t, kFf1EnvSpeedCount> ff1EnvSpeeds() noexcept;

// `lut_EnvPatterns` at $B3C9 (file $373D9): sixteen 32-entry volume curves, `$0F` = full volume.
// The position is capped at $1F — the LAST entry is sustained forever — and the pattern restarts
// at every note-on but NOT at a rest (docs/36 §4).
[[nodiscard]] std::span<const std::uint8_t, kFf1EnvPatternCount * kFf1EnvPatternSize>
ff1EnvPatterns() noexcept;

// The volume a channel outputs at envelope position `pos` with pattern `pattern` and speed
// `speed` — the traversal law the disassembly implements (`MusicPlay` $B155-$B1A8): the speed
// accumulates in an 8.3 fraction, the whole part advances the position, and the position clamps
// at $1F. Exposed because both the FF1 tests and the eventual bank builder need the same curve
// the driver walks, not a re-derivation of it.
[[nodiscard]] std::uint8_t ff1EnvelopeVolumeAt(int pattern, int speed, int steps) noexcept;

// --- the decoded model ------------------------------------------------------

enum class Ff1Channel : std::uint8_t {
  Square1 = 0,
  Square2 = 1,
  Triangle = 2,
};

struct Ff1Note {
  std::int32_t tick = 0;          // frame at which the note starts (1 tick = 1/60.0988 s)
  std::int32_t key = 0;           // MIDI: kFf1BaseMidiKey + octave*12 + pitchClass; -1 = bugged
  std::int32_t lengthFrames = 0;  // frames until the next event (the full written span)
  std::uint8_t lengthCode = 0;    // the low nibble, as written
  std::uint8_t octave = 0;        // octave in force when the note played
  std::uint16_t offset = 0;       // CPU offset of the note byte
};

struct Ff1Event {
  std::uint16_t offset = 0;   // CPU offset of the opcode byte
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  // The command's own operand byte where it has one (`$F8` envelope speed), else 0. Kept because
  // the hub landing must copy the SOURCE's bytes rather than re-derive them.
  std::uint8_t operand = 0;
  const char* mnemonic = "?";
};

// One `$D0`/`$D1-$D7` loop, recorded as an edge (docs/39 §6.2). The command sits at the END of
// its body — the destination is INSIDE the command — so `bodyBegin` is where control returns to
// and `atOffset` is where the body ends.
struct Ff1LoopEdge {
  std::uint16_t atOffset = 0;    // CPU offset of the loop command (the body's end)
  std::uint16_t bodyBegin = 0;   // CPU offset the command jumps back to
  std::int32_t plays = 0;        // NORMALISED: total plays per pass. Counted `$Dn`: n+1.
  bool infinite = false;         // `$D0`
};

struct Ff1Track {
  Ff1Channel channel = Ff1Channel::Square1;
  std::uint16_t startOffset = 0;  // CPU offset of the stream's first byte
  std::vector<Ff1Note> notes;
  std::vector<Ff1Event> events;
  std::vector<Ff1LoopEdge> loopEdges;
  std::vector<std::string> diagnostics;
  bool reachedEnd = false;        // terminated at `$FF` (only the Ending track)
  bool loopsForever = false;      // stopped at the return to an already-processed `$D0`
  bool budgetExhausted = false;
  std::uint16_t loopDest = 0;     // where the infinite loop returns to
  std::int32_t loopTick = 0;      // the tick of that return
  std::int32_t endTick = 0;       // the pass's end, counted loops replayed; the `$D0` is not

  // Channel state at the end of the pass. Tempo is per CHANNEL in this engine (docs/36 §2.2),
  // which is why it lives on the track and not on the song.
  int tempoTable = 0;             // 0..5, which length table is in force (`$F9-$FE`)
  int envPattern = 0;             // 0..15 (`$E0-$EF`)
  int envSpeedIndex = 0;          // 0..15 (`$F8`), an index into ff1EnvSpeeds()
  int octave = 0;                 // 0..3, or >3 if a bugged `$DC-$DF` was decoded
  int buggedNotes = 0;            // notes played under a bugged octave (key = -1)
};

struct Ff1Song {
  std::uint8_t trackNumber = 0;   // the engine's 1-based track id (bit 6 set on request)
  std::array<std::uint16_t, kFf1ChannelCount> streamOffsets{};  // CPU addresses, as stored
  std::vector<Ff1Track> tracks;   // three, in square 1 / square 2 / triangle order
  std::size_t noteCount = 0;
  std::vector<std::string> diagnostics;
};

// Decode one channel's stream. `startOffset` is a CPU address inside the bank window; `bank` is
// the bank-$0D image whose index 0 is CPU $8000. The walk is driver-exact (header comment):
// counted `$Dn` loops replay, the infinite `$D0` stops at its first return, and every
// termination is a named state on the result rather than a silent stop.
[[nodiscard]] Result<Ff1Track> decodeFf1Track(std::span<const std::uint8_t> bank,
                                              std::uint16_t startOffset, Ff1Channel channel);

// Decode all three streams of one song. `streamOffsets` are the three CPU pointers from the
// song's 8-byte pointer-table entry, in square 1 / square 2 / triangle order; `trackNumber` is
// the engine's 1-based id (1..24; bit 6 of the request byte, docs/36 §1). Pointers are validated
// to land inside the bank window — a pointer outside it is a CorruptData error, not a clamp.
[[nodiscard]] Result<Ff1Song> decodeFf1Song(std::span<const std::uint8_t> bank,
                                            const std::array<std::uint16_t, kFf1ChannelCount>&
                                                streamOffsets,
                                            std::uint8_t trackNumber);

}  // namespace akseq::codec::nes
