// Akao Sequencer — Nintendo Wii JAudio2: the BRSEQ/RSEQ sequence container and its command stream.
//
// WHAT THIS IS. Mega Man 9 ships its music as a BRSAR whose sequence members are RSEQ documents
// (`scratch/wad/audio/rockman9.brsar`, 132 `SEQ_*` members; `scratch/mm9/brsar/` holds the extracted
// bodies this decoder is measured against). RSEQ is the JAudio2 member of the SSEQ family: a small
// big-endian container around a byte-code stream in which a note is a single byte (< 0x80) followed by
// velocity and a VLQ gate, and tracks are opened from a preamble table rather than from a file offset.
//
// THE CONTAINER IS MEASURED (132/132 files agree on every field below; the probe is
// `scratch/mm9/rseq/dump_rseq.py` and `scratch/mm9/rseq/survey_rseq.py`):
//
//   0x00  char[4]  "RSEQ"
//   0x04  u16      byte-order mark, 0xFEFF
//   0x06  u16      version 0x0100 in all 132 files (a major version != 1 is refused by name)
//   0x08  u32      file size; equals the member size in 132/132 files, so a mismatch is a refusal
//   0x0C  u16      header size 0x20 in all 132 files
//   0x0E  u16      section count 2 in all 132 files
//   0x10  section[count] { u32 offset, u32 size }        // 8 bytes each; the sections tile the file
//
//   DATA section (always section 0, always first):
//     0x00  char[4] "DATA"
//     0x04  u32     section size, INCLUDING this 12-byte chunk header
//     0x08  u32     dataOffset = 0x0C in all 132 files
//     0x0C  ...     the sequence payload (see below)
//
//   LABL section (optional by contract, present in all 132 files):
//     0x00  char[4] "LABL"
//     0x04  u32     section size
//     0x08  u32     count
//     0x0C  u32     offsets[count], each RELATIVE TO THE LABL SECTION START + 8 (measured: a file with
//                   four labels has its first entry at LABL+0x0C+0x10 and the stored offset 0x14)
//     ...   entry: { u32 streamOffset, u32 nameLength, char name[nameLength] }, padded to 4 bytes.
//                   `streamOffset` is payload-relative and the first label is always `SMF_*_Begin` = 0.
//                   The names are the game's own conversion names (`SMF_RM9017_S1_Track_3_LoopStart`),
//                   so they are ground truth for the track and loop layout and are exposed as labels.
//
// THE PAYLOAD IS MEASURED (132/132 files):
//
//   [ 0xFE, u16 trackMask ]        only when the sequence has more than one track
//   u8 0xB0, u8 timebase           timebase = 96 in 132/132 MM9 files, and the MIDI oracle's PPQN is 96;
//                                  a document that omits the command takes the format default, 48 (measured on
//                                  the Wii Shop Channel music against the user's MIDI conversion, docs/197 §197.14)
//                                  in 110/110 songs — this is ticks per quarter note
//   ( u8 0x88, u8 trackId, u24 offset ) *      one entry per track except track 0; 201 entries across
//                                  the corpus and popcount(trackMask) == 1 + entryCount in 132/132
//   ... track 0's command stream   (track 0 starts exactly after the table)
//
//   Track streams are interleaved in the payload as: track 0 body, track 0 subroutines, track 1 body,
//   its subroutines, ... A body ends with a back-edge jump plus 0xFF (it loops) or with 0xFF alone (it
//   stops); a subroutine ends with 0xFD (return). Jump and call operands are PAYLOAD-relative, not
//   track-relative — that is what makes the LABL loop-start labels equal the jump operands.
//
// THE COMMAND TABLE BELOW IS MEASURED, NOT ASSUMED. Every opcode listed was observed at a command
// position in the 132-file corpus and every stream was walked from its LABL anchor to a terminator with
// zero unknown opcodes (`scratch/mm9/rseq/calibrate.py`: 1360/1360 label-anchored blocks terminate
// cleanly). Widths are the number of operand bytes:
//
//   0x00..0x7F  note: [pitch][velocity][gate VLQ]      (gate = the note's sounding length in ticks)
//   0x80        rest: [ticks VLQ]                       (advances the track clock; a note does not)
//   0x81        program: [u8 program]                    (verified: the per-song program multiset equals
//                                                        the MIDI program-change multiset in 105/110 songs;
//                                                        the five exceptions are the songs where the SMF
//                                                        carries extra parts the game does not)
//   0x88        openTrack: [u8 track][u24 payload offset] (measured in preambles only: 201 occurrences
//                                                        across the corpus equal the preamble table, and
//                                                        0 occurrences inside a stream)
//   0x89        jump: [u24 payload offset]               (an operand <= the current offset is a back-edge:
//                                                        that is the loop. 264 occurrences = one per
//                                                        track, and every one of the corpus's 264
//                                                        `*_LoopStart` LABL labels equals a jump operand)
//   0x8A        call: [u24 payload offset]               (1763 occurrences, matched 1:1 by 0xFD returns)
//   0xB0        timebase: [u8 ticks per quarter]          (96 in MM9/FF4; absent = 48, docs/197 §197.14; preamble only)
//   0xC0        [u8]                                     (236 occurrences, operand 0x40 in ALL of them)
//   0xC1        [u8]                                     (264 occurrences, operand 100 in 211 of them)
//   0xC4        [u8]                                     (2177 occurrences, operand 0x00..0xFF; 1812 are
//                                                        immediately followed by a rest, so it is a
//                                                        parameter/prefix command)
//   0xC5        [u8]                                     (174 occurrences, operands 2..24)
//   0xC7        [u8]                                     (333 occurrences, operand 0x00 in ALL of them)
//   0xCA        [u8]                                     (7887 occurrences, operands 0..0x7F)
//   0xD5        [u8]                                     (2281 occurrences, operands 0..0x7F)
//   0xE1        tempo: [u16 BPM]                          (132 occurrences = exactly one per file; 109 of
//                                                        the 110 oracle songs match the SMF tempo map)
//   0xFD        return: no operands
//   0xFF        fin: no operands
//
// WHAT IS PROJECTED AND WHAT IS NOT. Notes (tick, track, pitch, velocity, gate), the tempo, the
// program change, the timebase, the track list and the loop are projected; the parameter commands
// (0xC0 0xC1 0xC4 0xC5 0xC7 0xCA 0xD5) are decoded at their measured width, recorded verbatim and
// named in `notProjected`, but their ROLES ARE NOT ESTABLISHED and no meaning is claimed for them.
// That they do not affect time is proven by the oracle: the timings below are tick-exact, so none of
// them can be a hidden wait. There is no bank command in this corpus, no note-off command (no
// occurrence of 0x82..0x87), and no command carrying a condition flag: the only control flow in the
// whole corpus is 0x89 jump, 0x8A call, 0xFD return and 0xFF fin, with no register indirection. A
// track's stream is straight-line code plus unconditional calls and one back-edge.
//
// The walk is SIMULATION, not static reachability: a call pushes the return address and the same
// subroutine contributes its notes once per call with the tick it was called at. That is what makes the
// repeated phrases of SEQ_STAGESELECT_S1 line up with the SMF. A back-edge (0x89 to an offset <= the
// current one) ends the track's pass, because the SMF oracle holds exactly one intro + loop pass.
//
// THE ORACLE (2026-11-14): `I:\music work\mm9_sequences\SEQ_*.mid`. 110 of the 132 members have a
// matching MIDI, and those 110 decode 33,845 notes (all 132 decode 35,045); 33,071 of the 33,845 match
// the SMF note-for-note on (tick, pitch, velocity, gate); 100 of the 110 songs are identical as note sets.
// The ten that differ are named in the test: six differ by exactly one note (the SMF has a 3-tick pickup
// the game's converter snapped to 0, note-off unchanged), three are songs whose SMF carries extra parts the
// game sequence does not, and SEQ_WILY2_S1's MIDI is a different arrangement (octave-transposed, 1392 vs 772
// notes). No difference is a decode artifact: every stream walks to a terminator.

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::wii {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The container's section tags, exposed because the extracted-folder route and the catalogues name them.
inline constexpr std::uint16_t kRseqHeaderSize = 0x20;
inline constexpr std::uint16_t kRseqVersion = 0x0100;
inline constexpr std::uint16_t kRseqBom = 0xFEFF;

struct RseqOptions {
  // A hung/oversized document is a named EventLimit, never an unbounded loop.
  std::uint32_t maxSteps = 4'000'000u;
  std::size_t maxNotes = 1'000'000u;
  // Call nesting: the corpus nests one level, the limit is a guard against malformed code.
  std::uint32_t maxCallDepth = 64u;
  // A tick clock that runs away is also an EventLimit (the corpus's longest document is 27,648 ticks).
  std::uint32_t maxTicks = 10'000'000u;
};

// One note-on. `tick` is the track's clock at the note; `gateTicks` is the encoded sounding length (the
// SMF oracle's note-off minus note-on, exactly, in 33,071 of the 33,845 oracle-bearing notes). `offset` is
// payload-relative so it can be compared to the LABL labels.
struct RseqNote {
  std::uint32_t tick = 0;
  std::uint32_t offset = 0;
  std::uint8_t track = 0;
  std::uint8_t pitch = 0;
  std::uint8_t velocity = 0;
  std::uint32_t gateTicks = 0;
};

// A projected program change (opcode 0x81). `program` is the MIDI program number the SMF's own program
// change agrees with; the bank is not in the stream (one RBNK in this BRSAR, RBNK_000).
struct RseqProgram {
  std::uint32_t tick = 0;
  std::uint8_t track = 0;
  std::uint8_t program = 0;
};

struct RseqTempo {
  std::uint32_t tick = 0;
  std::uint8_t track = 0;
  std::uint16_t bpm = 0;  // opcode 0xE1, u16 big-endian; 1..240 would be legal, the corpus is 88..180
};

// One decoded command, kept verbatim so the hub mapping (a later increment) owns the semantics and the
// report can name what was not projected. `operands` holds at most 4 bytes; longer encodings truncate.
struct RseqCommand {
  std::uint32_t tick = 0;
  std::uint32_t offset = 0;  // payload-relative
  std::uint8_t track = 0;
  std::uint8_t opcode = 0;
  std::uint8_t operandCount = 0;
  std::array<std::uint8_t, 8> operands{};
};

// A parameter command (or any other command) whose role this increment does NOT claim. `count` is the
// corpus-wide number of occurrences seen while decoding this document.
struct RseqUnprojected {
  std::uint8_t opcode = 0;
  std::uint32_t count = 0;
  std::string detail;  // one report line, e.g. "0xC4 u8 x2177: parameter command, role not established"
};

struct RseqTrack {
  std::uint8_t id = 0;
  std::uint32_t start = 0;   // payload-relative offset of the first command
  std::uint32_t endOffset = 0;
  std::uint64_t endTick = 0;  // the tick at which this track's pass ended
  std::uint32_t noteCount = 0;
  bool looped = false;        // ended on a back-edge
  std::uint32_t loopStartOffset = 0;
  std::uint32_t loopEndOffset = 0;
  std::uint64_t loopStartTick = 0;
  std::uint64_t loopEndTick = 0;
};

struct RseqLabel {
  std::uint32_t offset = 0;  // payload-relative, as stored in the LABL table
  std::string name;
};

struct RseqSequence {
  std::uint16_t version = kRseqVersion;
  std::uint16_t timebase = 0;    // ticks per quarter note: 0xB0's value, or 48 when the document omits it
  std::uint16_t trackMask = 0x0001;
  std::uint32_t payloadOffset = 0;  // file offset of the DATA payload (0x2C in every member)
  std::uint32_t payloadSize = 0;
  std::vector<RseqTrack> tracks;
  std::vector<RseqNote> notes;
  std::vector<RseqProgram> programs;
  std::vector<RseqTempo> tempos;
  std::vector<RseqCommand> commands;
  std::vector<RseqLabel> labels;
  std::vector<RseqUnprojected> notProjected;
  std::array<std::uint32_t, 256> opcodeCounts{};
  // The sequence's loop, taken from the first track that ends on a back-edge (track 0 in the whole
  // corpus, and every track's loop ends on the same tick there). Ticks are payload-absolute clocks.
  bool hasLoop = false;
  std::uint32_t loopStartOffset = 0;
  std::uint32_t loopEndOffset = 0;
  std::uint64_t loopStartTick = 0;
  std::uint64_t loopEndTick = 0;
};

// Decode one RSEQ member body. Named refusals: TooSmall for a short/empty buffer, BadSignature for a
// wrong magic, UnsupportedVersion for a major version other than 1, CorruptHeader for a byte-order mark,
// size, header/section table, DATA chunk or preamble that does not agree with the measured layout (with
// the failing byte offset), UnknownOpcode for a command byte outside the measured table (with the byte
// and its offset), TrackOutOfRange for a control-flow target outside the payload or a return with an
// empty call stack, EventLimit when a document exceeds the step/note/tick budgets.
[[nodiscard]] Result<RseqSequence> decodeRseq(std::span<const std::uint8_t> bytes,
                                              const RseqOptions& options = {});

// The command's stable name ("note", "rest", "tempo", "call", "jump", "return", "fin", "openTrack",
// "program", "timebase", "param-C0" ... "param-D5"); "unknown" for an unobserved opcode.
[[nodiscard]] std::string_view opcodeName(std::uint8_t opcode) noexcept;

// Operand bytes after the opcode for a fixed-width command, or 0xFF for the variable-width ones (note,
// rest) and for unobserved opcodes. Exposed for tests and for the report's "unknown command" path.
[[nodiscard]] std::uint8_t operandCount(std::uint8_t opcode) noexcept;

}  // namespace akseq::codec::wii
