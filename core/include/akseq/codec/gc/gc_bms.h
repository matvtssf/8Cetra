// Akao Sequencer — Nintendo GameCube / Wii JAudio: the BMS sequence bytecode (decoder half).
//
// WHAT THIS IS. A JAudio sequence file (a `.bms` member of the game's sequence archive, docs/194 §194.3) is
// a small program on tracks. Offset 0 is the ROOT track; `0xC1` opens child tracks at FILE OFFSETS and a
// track runs until `0xFF` (FIN). The engine walks it with a 16-bit notes/tempo/timebase state; this module
// decodes a document into the note/track/command events the canonical model and the catalogue consume.
//
// THE COMMAND TABLE IS MEASURED (docs/194 §194.3; tools/gc_jaudio_probe.py is the reference census; the
// widths were cross-checked against libJAudio's merged JA1/JA2 interpreter, `[C]`, and accepted `[V]` only
// where this corpus agreed):
//
//   opcode < 0x80        note: [pitch][flags][velocity][gate VLQ when (flags & 7) == 0]
//   0x80                 wait  u8 ticks
//   0x81..0x87           note-off (voice = low bits)
//   0x88                 wait  u16 ticks
//   0xF0                 wait  VLQ ticks
//   0xCF                 wait  register (1 byte; not projected)
//   0xC1                 openTrack (track u8, address u24)
//   0xC2                 openTrackBros (1 byte)
//   0xC3                 call  u24
//   0xC4                 callConditional (flags u8, address u24)
//   0xC5                 return (0)
//   0xC6                 returnConditional (flags u8)
//   0xC7                 jump  u24 (an unconditional back-edge is a loop)
//   0xC8                 jumpConditional (flags u8, address u24; a back-edge is a loop)
//   0xC9 / 0xCA          loop start / loop end markers (no operands)
//   0xFF                 FIN (0)
//   0xFD                 comment: NUL-terminated ASCII operand (the corpus's `A_LOOP_START` labels)
//   0xF9                 sync CPU (2 bytes)
//   0xE0                 tempo s16 (BPM)
//   0xD8                 load register: reg u8 + value s16 (0x62 = timebase ticks/beat, 0x63 = transpose)
//   0xE2 / 0xE3          bank / program select (1 byte each)
//   0x94..0x9F           performance/modulation commands (2-5 bytes; not projected in this increment)
//   0xA0..0xAF           register arithmetic/compare (2-5 bytes; not projected)
//   0xB1..0xB7           flags byte, then 2 bytes when 0x40 / 4 when 0x80 (else none); not projected
//   0xB8 / 0xB9          set register u8 / s16
//   0xBA                 FOUR operands (measured; the two corpus occurrences both put a track open after it)
//   0xBC                 no operands
//   0xBE                 2 bytes
//   0xCB..0xD4           port/register writes and track state (1-4 bytes)
//   0xD5/0xD6/0xDE/0xF1/0xF4  1 byte
//   0xDB/0xDC/0xDD/0xDF  4/11/3/4 bytes
//   0xD9/0xDA/0xE4/0xE6..0xEF  register/track state (1-3 bytes; see fixedOperandCount)
//
// THE WALKER IS STATIC REACHABILITY, NOT SIMULATION. Conditional jumps depend on registers this decoder
// does not evaluate (the arithmetic lives in the 0xA0..0xAF family, itself not projected), so a jump is
// treated as a control-flow edge: the target becomes a new segment and the fallthrough continues. That is
// loop-safe by construction and decodes every opened track once; it is why two documents in the TP corpus
// fail by name instead of hanging (docs/194 §194.9). A genuine engine model belongs to the DSP renderer
// round.
//
// WALKING BOTH SIDES OF A CONDITION PUTS TWO TIMELINES ON ONE CLOCK (docs/236). A position-dispatch document
// (Twilight Princess `field_link_day.bms`) polls a port and jumps to a handler per position; the engine plays
// ONE of them, the walker records all of them, each at the tick of whichever conditional jump reached it
// first. So every decoded event carries `conditional`: TRUE when the segment holding it was entered through a
// 0xC4/0xC8 TARGET. The path with `conditional == false` is the sequence's own default playback (no condition
// taken); a consumer that needs ONE timeline - the tempo map does - reads that path and names the rest.

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The root track's id: JAS opens playable tracks with an explicit id; the root segment belongs to no
// numbered track, so its notes/commands carry this sentinel.
inline constexpr std::uint8_t kRootTrackId = 0xFF;

struct GcBmsOptions {
  // A hung/oversized document is a named EventLimit, never an unbounded loop.
  std::uint32_t maxSteps = 4'000'000u;
  std::size_t maxNotes = 1'000'000u;
};

// WHICH JAS GENERATION A DOCUMENT IS. The v2 grammar (Twilight Princess / SMG, docs/194 §194.3) is the table the
// walker was measured on; the v1 grammar (The Wind Waker, the JAI init generation) differs where it matters:
//   note-on      v1: [pitch][voice 1..8][velocity] - the middle byte is a VOICE, and a note-off 0x81..0x87 names
//                    the voice; there is no gate byte and no note-id flags (v2: [pitch][flags][velocity][gate]).
//   waits        same opcodes (0x80 u8, 0x88 u16, 0xF0 VLQ).
//   PERF         0x94/0x96/0x97/0x98/0x9A/0x9B/0x9C/0x9E/0x9F are type/value/[duration] forms (v2: register-masked
//                commands at 0x90..0x9F).
//   timebase     0xFD u16 (v2: 0xFD is a NUL-terminated comment label).
//   tempo        0xFE u16 (v2: 0xE0 s16).
//   params       0xA4 param,u8 / 0xAC param,u16; param 0x20 = bank, 0x21 = program (v2: 0xE2/0xE3).
// The v1 table is adapted from Jasper's VGMTrans fork (github.com/magcius/vgmtrans, zlib licence), file
// src/main/formats/JaiSeqScanner.cpp, whose comments name the commands after JASystem::TSeqParser from The Wind
// Waker's framework.map; see docs/194 §194.8 and the About acknowledgement.
enum class GcBmsSyntax : std::uint8_t { V2 = 0, V1 = 1 };

struct GcBmsNote {
  std::uint32_t tick = 0;
  std::uint32_t offset = 0;
  std::uint8_t track = kRootTrackId;  // the opened track id this note belongs to (0xFF for the root track)
  std::uint8_t pitch = 0;
  std::uint8_t voice = 0;
  std::uint8_t velocity = 0;
  // THE NOTE-ID BYTE (flags & 7): 0 = gate-style (gateTicks is the track's wait), 1..7 = MIDI-style, whose
  // length comes from the matching note-off and is filled by the decoder's post-process (2026-11-14).
  std::uint8_t noteId = 0;
  std::uint32_t gateTicks = 0;
  bool hasGate = false;
  // TRUE when the note's segment was entered through a CONDITIONAL branch target (0xC4/0xC8): the walker
  // cannot evaluate the condition, so this note is one the engine may never play. See the header's note.
  bool conditional = false;
};

// One note-off command, kept so MIDI-style notes can be given their real duration after the walk.
struct GcBmsNoteOff {
  std::uint32_t tick = 0;
  std::uint32_t offset = 0;
  std::uint8_t track = kRootTrackId;
  std::uint8_t noteId = 0;
};

// One decoded command, kept verbatim so the model mapping (a later increment) owns the semantics and the
// import report can name what it did not project.
struct GcBmsCommand {
  std::uint32_t tick = 0;
  std::uint32_t offset = 0;
  std::uint8_t track = kRootTrackId;
  std::uint8_t opcode = 0;
  std::uint8_t operandCount = 0;
  std::array<std::uint8_t, 16> operands{};
  // TRUE when the command's segment was entered through a CONDITIONAL branch target (0xC4/0xC8). The import
  // reads this to keep a position handler's tempo off the song's tempo map (docs/236).
  bool conditional = false;
};

struct GcBmsTrack {
  std::uint8_t id = 0;
  std::uint32_t start = 0;
};

struct GcBmsSequence {
  std::vector<GcBmsTrack> tracks;        // opened tracks, root is the implicit first one
  std::vector<GcBmsNote> notes;
  std::vector<GcBmsNoteOff> noteOffs;  // MIDI-style note ends (0x8n / 0xB2)
  std::vector<GcBmsCommand> commands;
  std::vector<std::string> labels;       // 0xFD comment operands in decode order
  std::vector<std::int16_t> tempos;      // BPM values seen through 0xE0, in order
  std::uint16_t timebase = 0;            // 0xD8 0x62 value (ticks per beat); 0 = not found
  std::int16_t transpose = 0;            // 0xD8 0x63 value
  bool hasLoop = false;
  std::uint32_t loopStartOffset = 0;     // back-edge target (the loop's start)
  std::uint32_t loopEndOffset = 0;       // the jump that closes it (its tick is the loop end)
  std::uint64_t loopEndTick = 0;
  std::array<std::uint32_t, 256> opcodeCounts{};  // census histogram (tests and the import report)
  std::vector<std::string> notProjected;  // named import-report lines for facts this increment cannot carry
};

// Decode one BMS document. Named errors: BadSignature/TooSmall for an empty document, UnknownOpcode with
// the failing offset (documents in the corpus that hit a condition-gated opcode), EventLimit when a
// document exceeds the step/note budget, CorruptHeader when an operand leaves the file.
[[nodiscard]] Result<GcBmsSequence> decodeBms(std::span<const std::uint8_t> bytes,
                                              const GcBmsOptions& options = {});

// The same walker with the JAS generation named by the caller (a v1 tree is known from its `.ibnk`/`.wsys` banks
// or from the document's own grammar; the caller decides, the decoder does not guess).
[[nodiscard]] Result<GcBmsSequence> decodeBmsSyntax(std::span<const std::uint8_t> bytes,
                                                    const GcBmsOptions& options, GcBmsSyntax syntax);

// The v1 grammar shortcut (decodeBmsSyntax with GcBmsSyntax::V1).
[[nodiscard]] Result<GcBmsSequence> decodeBmsV1(std::span<const std::uint8_t> bytes,
                                                const GcBmsOptions& options = {});

// The command's stable name ("note", "wait8", "jump", "comment", ...); "unknown" for an unobserved opcode.
[[nodiscard]] std::string_view opcodeName(std::uint8_t opcode) noexcept;

// Operand bytes after the opcode for a fixed-width command, or 0xFF when the opcode is variable/unknown
// (note, comment, B1..B7). Exposed for tests and for the report's "unknown command" path.
[[nodiscard]] std::uint8_t fixedOperandCount(std::uint8_t opcode) noexcept;

}  // namespace akseq::codec::gc
