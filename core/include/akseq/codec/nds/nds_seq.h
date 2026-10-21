// Akao Sequencer — Nintendo DS "Nitro" sound: the SSEQ sequence decoder.
//
// WHAT THIS IS. An SSEQ file is a sequence for the DS's ARM7 sound driver: a chunk header, a DATA chunk,
// and then per-track command streams. A `.mini2sf` song selects one of these through the SDAT record
// index (`nds_sdat.h`). This decoder turns one SSEQ file into a neutral, fully-linearised event list per
// track, which `nds_import.h` maps onto the FF7-shaped model.
//
// THE FORMAT IS MEASURED (docs/121 §4 has the full 256-row command table with [M]/[C]/[U] tags and the
// census counts). The parts an importer must not get wrong:
//
//   * PPQN IS 48 TICKS PER QUARTER NOTE. A track's clock only advances on `0x80 WAIT`; a note's operand
//     duration is its GATE (when it releases), not time. `0xC7 NOTEWAIT` switches a track to "a note also
//     waits", and in this corpus every track starts with `C7 00` (off), so time comes from WAIT alone.
//   * TEMPO `0xE1` IS A TWO-BYTE BPM VALUE (not a period, not a u8): 150 is 150 BPM. Tempo is per
//     sequence; the decoder merges every track's tempo events into one tick-sorted list.
//   * A NOTE IS `key(0..0x7F), u8 velocity(0..127), variable-length gate(ticks)`.
//   * OFFSETS IN `0x93`/`0x94`/`0x95` ARE RELATIVE TO THE DATA CHUNK'S DATA (file + 0x1C), not the file
//     start and not the track data start. With any other base, 63 of CT's 87 multi-track sequences
//     overlap tracks and the VGMTrans note-count oracle collapses (docs/121 §4.2).
//   * MULTI-TRACK FORM: the DATA data begins with `0xFE`, a u16 track mask, then one 5-byte
//     `0x93 <track> <u24 offset>` entry per track except track 0, whose stream starts right after them.
//     The mask's popcount is 1 + the entry count in every multi-track sequence of all three sets.
//   * CONTROL FLOW: the only jumps in the corpus are BACKWARD, infinite song loops (1,816 of them);
//     CALL/RETURN nests at most one level (16,368 pairs). There are no conditional jumps, no `0xA0`-`0xA2`
//     random/variable/if commands, no variables and no dynamic track allocation in any of the 724
//     sequences. The decoder linearises calls (inline expansion) and, on the FIRST backward jump or an
//     infinite `0xD4`/`0xFC` loop, records the loop's tick window and STOPS — anything after an infinite
//     loop cannot be heard.
//
// The decoder is total: a bounds failure, an undefined opcode, an empty return stack or a loop that never
// repeats is reported per track and counted, never thrown. The census test asserts those counts are zero
// over the fixture corpus (docs/121 §9).
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::nds {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The DS sound driver's tick resolution. One quarter note = 48 ticks; the model's own PPQN is 48 too
// (`codec::akao::kPpqn`), which is why an SSEQ timeline converts to the model without a rescale.
inline constexpr int kSseqPpqn = 48;

// THE COMMAND SET THE DECODER NAMES. Every opcode byte maps to exactly one of these; an opcode with no
// meaning in GBATEK/loveemu/NitroStudio/VGMTrans is `Undefined` (and never occurs in the fixture corpus).
enum class SseqCommand : std::uint8_t {
  Note = 0,       // 0x00-0x7F: key + velocity + gate
  Wait,           // 0x80: advance the track clock
  Program,        // 0x81: instrument program (operand = program | bank << 8)
  Undefined,      // a byte no reference defines, or one this decoder refuses
  OpenTrack,      // 0x93: header track-table entry (in-stream use would be dynamic allocation)
  Jump,           // 0x94: unconditional jump (all corpus uses are backward loops)
  Call,           // 0x95: subroutine call
  Random,         // 0xA0
  Variable,       // 0xA1
  If,             // 0xA2
  SetVariable,    // 0xB0 .. 0xBD: set/add/sub/mul/div/shift/rand, compare family
  Pan,            // 0xC0: 0..127, 64 centre
  Volume,         // 0xC1: 0..127 (amplitude law: (v/127)^2)
  PlayerVolume,   // 0xC2: player (song) volume 0..127
  Transpose,      // 0xC3: s8 semitones
  PitchBend,      // 0xC4: s8, full scale = the 0xC5 range
  BendRange,      // 0xC5: u8 semitones (default 2)
  Priority,       // 0xC6: u8 0..127
  NoteWait,       // 0xC7: u8 flag; 1 = notes also advance the clock
  Tie,            // 0xC8: u8 flag
  PortaControl,   // 0xC9: u8 key
  ModDepth,       // 0xCA: u8
  ModSpeed,       // 0xCB: u8
  ModType,        // 0xCC: u8 0=pitch, 1=volume, 2=pan
  ModRange,       // 0xCD: u8
  PortaOn,        // 0xCE: u8 flag
  PortaTime,      // 0xCF: u8
  Attack,         // 0xD0: u8 0..127 (127 = fastest)
  Decay,          // 0xD1: u8 0..127
  Sustain,        // 0xD2: u8 0..127 (level, 127 = full)
  Release,        // 0xD3: u8 0..127 (127 = longest)
  LoopStart,      // 0xD4: u8 count (0 = infinite)
  Expression,     // 0xD5: u8 0..127
  PrintVariable,  // 0xD6: debug print
  ModDelay,       // 0xE0: s16
  Tempo,          // 0xE1: u16 BPM
  SweepPitch,     // 0xE3: s16
  LoopEnd,        // 0xFC
  Return,         // 0xFD
  AllocateTrack,  // 0xFE (stream form; header form is structural)
  End,            // 0xFF
};

// One decoded command. `tick` is the track clock's value when the command is reached.
struct SseqEvent {
  SseqCommand command = SseqCommand::Undefined;
  std::uint8_t opcode = 0;       // the source byte (the note key for a Note)
  std::uint8_t operandBytes = 0; // operand bytes the command carried (provenance)
  std::uint8_t raw[4] = {};      // the operand bytes exactly as stored
  std::uint32_t offset = 0;      // byte offset of the command inside the SSEQ file
  std::int32_t tick = 0;
  // The first operand, sign-extended where the command is signed (Transpose/PitchBend, ModDelay,
  // SweepPitch). For Program this is the raw `program | bank << 8` value.
  std::int32_t operand = 0;
  std::int32_t operand2 = 0;     // second operand where the command has one (tempo = bpm in `operand`)
  int key = -1;                  // Note: the note key (0..127)
  int velocity = 0;              // Note: 0..127
  int gateTicks = 0;             // Note: the operand duration (when the note releases)
};

// One track's linearised playback. `index` is the DS hardware channel the SSEQ's track table assigns.
struct SseqTrack {
  int index = 0;
  std::vector<SseqEvent> events;
  std::int32_t endTick = 0;    // the tick of the Last event, or the point the track ended
  bool reachedEnd = false;     // ended at 0xFF
  bool loops = false;          // an infinite loop was found
  std::int32_t loopStartTick = 0;  // tick the loop returns to
  std::int32_t loopEndTick = 0;    // tick the loop jumps back from
  int noteCount = 0;
  int undefinedCommands = 0;
};

struct SseqTempo {
  std::int32_t tick = 0;
  int bpm = 120;
};

struct SseqSequence {
  std::uint32_t fileSize = 0;
  std::vector<SseqTrack> tracks;
  std::vector<SseqTempo> tempo;  // merged across tracks, one per tick, ascending
  std::int32_t endTick = 0;
  int undefinedCommands = 0;
  int callExpansions = 0;
  std::vector<std::string> diagnostics;
};

struct SseqDecodeOptions {
  // The DS has 16 hardware channels; the track table can in principle name more (not in this corpus).
  int maxTracks = 16;
  // A bound on linearised events per track, so a malformed file cannot exhaust memory. The corpus
  // maximum is far below this (docs/121 §5).
  int maxEventsPerTrack = 262144;
};

// Decode one SSEQ file. `fileBytes` starts at the `SSEQ` chunk header (the FAT file body), exactly as
// `Sdat::sequenceFile()` returns it. A sequence whose header is not SSEQ fails with a named error; a
// sequence that decodes with reports (undefined bytes, truncated tracks) SUCCEEDS with the counts in the
// result, so the importer can report rather than drop a song.
[[nodiscard]] Result<SseqSequence> decodeSseq(std::span<const std::uint8_t> fileBytes,
                                              const SseqDecodeOptions& options = {});

// The command's name, for diagnostics ("WAIT", "PITCHBEND", ...). Untranslated, like an opcode mnemonic.
[[nodiscard]] std::string_view sseqCommandName(SseqCommand command) noexcept;

}  // namespace akseq::codec::nds
