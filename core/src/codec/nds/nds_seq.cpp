// Akao Sequencer — Nintendo DS "Nitro" sound: the SSEQ sequence decoder.
//
// WHAT THIS IS. An SSEQ file is one DS sequence: a 0x1C-byte chunk header (`SSEQ` + version + size +
// one `DATA` chunk) followed by per-track command streams. `nds_seq.h` states the contract; this file
// turns one SSEQ file into a fully linearised event list per track, which `nds_import.h` maps onto the
// model.
//
// THE LAYOUT AND THE COMMAND TABLE ARE MEASURED (docs/121 §4, scratch/nds/research/sseq/sseq.md §2-§4;
// 724/724 sequences of CT/FF3/FF4 decoded, and the note counts agree with the VGMTrans MIDI oracle
// 724/724). The parts this decoder must get right:
//
//   * The sequence data starts at file + 0x1C (the DATA chunk's data offset; every corpus sequence has
//     0x1C). A single-track stream starts there. A MULTI-TRACK sequence starts with `0xFE`, a u16 track
//     mask, then one 5-byte `0x93 <track u8> <offset u24>` entry per track except track 0, whose stream
//     starts after the last entry. Offsets in 0x93/0x94/0x95 are relative to that 0x1C data start.
//   * PPQN is 48. Only `0x80 WAIT` advances a track's clock; a NOTE's variable-length operand is its
//     GATE (when it releases), and it advances the clock only when `0xC7 NOTEWAIT` is on (off in this
//     corpus: every track starts with `C7 00`, so time comes from WAIT alone).
//   * `0xE1 TEMPO` is a two-byte (u16) BPM value. Each track may set it; the sequence-level tempo map is
//     the merge of every track's tempo events at the tick each was reached (see mergeTempos()).
//   * Control flow: `0x95 CALL` pushes a return address, `0xFD RETURN` pops it, `0x94 JUMP` changes the
//     program counter, `0xFF END` stops. In this corpus every JUMP is a BACKWARD infinite song loop
//     (1,816 of them) and calls nest at most one level (16,368 pairs). The decoder linearises calls
//     (inlines them) and, the FIRST time a jump lands on a byte offset already visited, proves the
//     infinite loop, records its tick window (the target's first-pass tick .. the jump's tick) and stops:
//     nothing after an infinite loop can be heard.
//   * `0xD4 LOOPSTART <count>` / `0xFC LOOPEND` are the other loop form. The tick at the 0xD4 is
//     remembered; a 0xFC with count 0 (all 13 corpus uses) proves the infinite loop the same way and
//     stops. A non-zero count unrolls that many extra passes, bounded by the event budget. (In the four
//     CT songs that combine both mechanisms the 0xFC terminates the track before the later JUMP; the
//     later bytes are dead code and are not decoded. This is the musically correct reading of a count-0
//     loop and it is why those four songs' event counts are below the research CSV's, while their
//     note/track counts agree.)
//
// WHAT IS DELIBERATELY NOT IMPLEMENTED. The embedded-command forms of `0xA0 RANDOM` / `0xA1 VARIABLE` /
// `0xA2 IF` replace an inner command's last operand, so their length depends on the embedded command.
// No sequence in CT/FF3/FF4 uses any of them (docs/121 §5), so they are REFUSED: the decoder emits one
// Undefined event carrying the source byte, counts it, reports the offset and stops the track. That is
// better than guessing a length and desynchronising the stream, and it costs nothing for this corpus.
// The same refusal covers every byte the command table leaves undefined (0x82-0x92, 0x96-0x9F, ...);
// in-stream 0x93 OPEN_TRACK / 0xFE ALLOC_TRACK are decoded with their measured lengths but reported as
// unsupported dynamic-track commands (also unused in the corpus). There are no variables, no conditionals
// and no dynamic tracks in any of the 724 sequences, so none of this loss is reachable here.
//
// The decoder is TOTAL: a truncated stream, an out-of-range target, an empty return stack, an event-budget
// overrun or an undefined opcode is reported per track and counted in `diagnostics`; it never throws and
// never reads outside the file span. Only an unusable SSEQ header fails the call (a named error).
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#include "akseq/codec/nds/nds_seq.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::nds {
namespace {

// The SSEQ chunk header plus the DATA chunk header: the sequence data starts at file + 0x1C.
constexpr std::size_t kChunkHeaderBytes = 0x1C;
constexpr std::uint32_t kSseqHeaderSize = 0x10;
constexpr std::uint32_t kSseqNumBlocks = 1;
constexpr std::uint32_t kDataOffset = 0x1C;
// The corpus' call nesting is 1; this is the bound that stops a malformed recursive call pair.
constexpr std::size_t kMaxCallDepth = 64;
// A variable-length quantity is 1..4 big-endian 7-bit groups (Nitro's own encoder writes 1..4).
constexpr std::size_t kMaxVlBytes = 4;

std::string hex32(std::uint32_t value) {
  char text[16];
  std::snprintf(text, sizeof(text), "0x%08X", value);
  return text;
}

std::string hexByte(unsigned value) {
  char text[8];
  std::snprintf(text, sizeof(text), "0x%02X", value);
  return text;
}

Error fail(Code code, std::string detail) {
  return Error{code, std::move(detail), 0};
}

[[nodiscard]] bool fits(std::span<const std::uint8_t> file, std::size_t at, std::size_t length) noexcept {
  return at <= file.size() && length <= file.size() - at;
}

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> file, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint32_t>(file[at]) |
                                    (static_cast<std::uint32_t>(file[at + 1]) << 8));
}

[[nodiscard]] std::uint32_t readU32(std::span<const std::uint8_t> file, std::size_t at) noexcept {
  return static_cast<std::uint32_t>(file[at]) | (static_cast<std::uint32_t>(file[at + 1]) << 8) |
         (static_cast<std::uint32_t>(file[at + 2]) << 16) |
         (static_cast<std::uint32_t>(file[at + 3]) << 24);
}

[[nodiscard]] std::uint32_t readU24(std::span<const std::uint8_t> file, std::size_t at) noexcept {
  return static_cast<std::uint32_t>(file[at]) | (static_cast<std::uint32_t>(file[at + 1]) << 8) |
         (static_cast<std::uint32_t>(file[at + 2]) << 16);
}

[[nodiscard]] std::int32_t readS16(std::span<const std::uint8_t> file, std::size_t at) noexcept {
  return static_cast<std::int32_t>(static_cast<std::int16_t>(readU16(file, at)));
}

[[nodiscard]] bool matches(std::span<const std::uint8_t> file, std::size_t at, const char* text) noexcept {
  if (!fits(file, at, 4)) return false;
  for (std::size_t i = 0; i < 4; ++i) {
    if (file[at + i] != static_cast<std::uint8_t>(text[i])) return false;
  }
  return true;
}

// A variable-length quantity: big-endian 7-bit groups, high bit = "more bytes follow".
bool readVl(std::span<const std::uint8_t> file, std::size_t at, std::int32_t& value,
            std::uint8_t& byteCount) noexcept {
  std::uint32_t accumulated = 0;
  std::size_t n = 0;
  while (n < kMaxVlBytes) {
    if (at + n >= file.size()) return false;
    const std::uint8_t byte = file[at + n];
    ++n;
    accumulated = (accumulated << 7) | static_cast<std::uint32_t>(byte & 0x7F);
    if ((byte & 0x80) == 0) {
      value = static_cast<std::int32_t>(accumulated);
      byteCount = static_cast<std::uint8_t>(n);
      return true;
    }
  }
  return false;  // more than four groups: not a Nitro operand
}

// THE COMMAND-LENGTH MODEL (total bytes including the opcode), from docs/121 §4. Every opcode byte maps
// to exactly one shape here; a shape of Undefined means the format leaves the byte undefined (or it is
// one of the refused embedded forms), and its length is unknowable.
enum class Shape : std::uint8_t {
  Note,       // 0x00-0x7F: u8 velocity + VL gate          (2 + VL bytes)
  Vl,         // 0x80 WAIT, 0x81 PRG: VL operand            (1 + VL bytes)
  U8,         // 0xC0-0xD6: one u8 operand                 (2 bytes)
  U8S16,      // 0xB0-0xB6, 0xB8-0xBD: u8 + s16            (3 bytes)
  S16,        // 0xE0 MODDELAY, 0xE1 TEMPO, 0xE3 SWEEP      (3 bytes)
  U24,        // 0x94 JUMP, 0x95 CALL: u24 target           (4 bytes)
  U8U24,      // 0x93 OPEN_TRACK: u8 track + u24 offset     (5 bytes)
  U16,        // 0xFE ALLOC_TRACK: u16 mask                 (3 bytes)
  None,       // 0xFC LOOPEND, 0xFD RETURN, 0xFF END        (1 byte)
  Undefined,
};

[[nodiscard]] Shape shapeOf(std::uint8_t op) noexcept {
  if (op < 0x80) return Shape::Note;
  switch (op) {
    case 0x80:
    case 0x81: return Shape::Vl;
    case 0x93: return Shape::U8U24;
    case 0x94:
    case 0x95: return Shape::U24;
    case 0xFC:
    case 0xFD:
    case 0xFF: return Shape::None;
    case 0xFE: return Shape::U16;
    default: break;
  }
  if ((op >= 0xB0 && op <= 0xB6) || (op >= 0xB8 && op <= 0xBD)) return Shape::U8S16;
  if (op >= 0xC0 && op <= 0xD6) return Shape::U8;
  if (op == 0xE0 || op == 0xE1 || op == 0xE3) return Shape::S16;
  return Shape::Undefined;  // 0xA0-0xA2 (refused embedded forms), and every byte the table leaves open
}

// The enum command a one-u8-opcode byte means (0xC0..0xD6 is fully covered).
[[nodiscard]] SseqCommand u8Command(std::uint8_t op) noexcept {
  switch (op) {
    case 0xC0: return SseqCommand::Pan;
    case 0xC1: return SseqCommand::Volume;
    case 0xC2: return SseqCommand::PlayerVolume;
    case 0xC3: return SseqCommand::Transpose;
    case 0xC4: return SseqCommand::PitchBend;
    case 0xC5: return SseqCommand::BendRange;
    case 0xC6: return SseqCommand::Priority;
    case 0xC7: return SseqCommand::NoteWait;
    case 0xC8: return SseqCommand::Tie;
    case 0xC9: return SseqCommand::PortaControl;
    case 0xCA: return SseqCommand::ModDepth;
    case 0xCB: return SseqCommand::ModSpeed;
    case 0xCC: return SseqCommand::ModType;
    case 0xCD: return SseqCommand::ModRange;
    case 0xCE: return SseqCommand::PortaOn;
    case 0xCF: return SseqCommand::PortaTime;
    case 0xD0: return SseqCommand::Attack;
    case 0xD1: return SseqCommand::Decay;
    case 0xD2: return SseqCommand::Sustain;
    case 0xD3: return SseqCommand::Release;
    case 0xD4: return SseqCommand::LoopStart;
    case 0xD5: return SseqCommand::Expression;
    case 0xD6: return SseqCommand::PrintVariable;
    default: return SseqCommand::Undefined;
  }
}

enum class ReadStatus : std::uint8_t { Ok, UndefinedOpcode, Truncated };

// One command's classification: its enum command, total byte length and operand count.
struct Command {
  SseqCommand command = SseqCommand::Undefined;
  Shape shape = Shape::Undefined;
  std::size_t length = 0;
};

ReadStatus readCommand(std::span<const std::uint8_t> file, std::size_t pc, Command& out) noexcept {
  if (pc >= file.size()) return ReadStatus::Truncated;
  const std::uint8_t op = file[pc];
  out.shape = shapeOf(op);
  switch (out.shape) {
    case Shape::Note: {
      std::int32_t gate = 0;
      std::uint8_t gateBytes = 0;
      if (!readVl(file, pc + 2, gate, gateBytes)) return ReadStatus::Truncated;
      out.length = 2 + gateBytes;
      out.command = SseqCommand::Note;
      break;
    }
    case Shape::Vl: {
      std::int32_t value = 0;
      std::uint8_t bytes = 0;
      if (!readVl(file, pc + 1, value, bytes)) return ReadStatus::Truncated;
      out.length = 1 + bytes;
      out.command = op == 0x80 ? SseqCommand::Wait : SseqCommand::Program;
      break;
    }
    case Shape::U8:
      out.length = 2;
      out.command = u8Command(op);
      break;
    case Shape::U8S16:
      out.length = 3;
      out.command = SseqCommand::SetVariable;
      break;
    case Shape::S16:
      out.length = 3;
      if (op == 0xE0) {
        out.command = SseqCommand::ModDelay;
      } else if (op == 0xE1) {
        out.command = SseqCommand::Tempo;
      } else {
        out.command = SseqCommand::SweepPitch;
      }
      break;
    case Shape::U24:
      out.length = 4;
      out.command = op == 0x94 ? SseqCommand::Jump : SseqCommand::Call;
      break;
    case Shape::U8U24:
      out.length = 5;
      out.command = SseqCommand::OpenTrack;
      break;
    case Shape::U16:
      out.length = 3;
      out.command = SseqCommand::AllocateTrack;
      break;
    case Shape::None:
      out.length = 1;
      if (op == 0xFC) {
        out.command = SseqCommand::LoopEnd;
      } else if (op == 0xFD) {
        out.command = SseqCommand::Return;
      } else {
        out.command = SseqCommand::End;
      }
      break;
    case Shape::Undefined:
      out.length = 0;
      out.command = SseqCommand::Undefined;
      return ReadStatus::UndefinedOpcode;
  }
  if (!fits(file, pc, out.length)) return ReadStatus::Truncated;
  return ReadStatus::Ok;
}

// A tempo command as one track reached it, kept with the track's table position so the merge can apply
// the "lowest track index wins" law documented in nds_seq.h.
struct TrackTempo {
  std::int32_t tick = 0;
  int bpm = 120;
  int trackIndex = 0;
};

// One remembered 0xD4 loop frame. `remaining` is the number of EXTRA passes the 0xFC may take (0 means
// infinite, which is the only form the corpus uses).
struct LoopFrame {
  std::size_t bodyStart = 0;
  std::int32_t tick = 0;
  int remaining = 0;
};

struct DecodeContext {
  std::span<const std::uint8_t> file;
  std::uint32_t dataBase = kDataOffset;
  std::int32_t maxEventsPerTrack = 262144;
  int callExpansions = 0;
  std::vector<TrackTempo> tempo;
  std::vector<std::string> diagnostics;
};

std::string trackLabel(int index) { return "track " + std::to_string(index) + ": "; }

// Walk one track's command stream with control-flow simulation. Fills `track`; appends tempo events and
// diagnostics to the shared context. Never reads outside `context.file`.
void decodeTrack(DecodeContext& context, int trackIndex, std::uint32_t start, SseqTrack& track) {
  const std::span<const std::uint8_t> file = context.file;
  track.index = trackIndex;
  if (start >= file.size()) {
    context.diagnostics.push_back(trackLabel(trackIndex) + "starts at file offset " + hex32(start) +
                                  ", outside the " + std::to_string(file.size()) + "-byte file");
    track.endTick = 0;
    return;
  }
  std::vector<std::uint8_t> visited(file.size(), 0);
  std::vector<std::int32_t> tickAt(file.size(), 0);
  std::vector<std::uint32_t> callStack;
  std::vector<LoopFrame> loopFrames;
  std::int32_t tick = 0;
  bool noteWait = false;
  std::size_t pc = start;

  for (;;) {
    if (static_cast<std::int32_t>(track.events.size()) >= context.maxEventsPerTrack) {
      context.diagnostics.push_back(trackLabel(trackIndex) + "hit the " +
                                    std::to_string(context.maxEventsPerTrack) +
                                    "-event budget and was stopped (a malformed stream, or a loop the "
                                    "control-flow rule cannot reach)");
      track.endTick = tick;
      return;
    }
    if (pc >= file.size()) {
      context.diagnostics.push_back(trackLabel(trackIndex) + "ran past the end of the file at offset " +
                                    hex32(static_cast<std::uint32_t>(pc)));
      track.endTick = tick;
      return;
    }
    Command command;
    const ReadStatus status = readCommand(file, pc, command);
    if (status == ReadStatus::UndefinedOpcode) {
      // One Undefined event carrying the source byte, then stop: an unknown-length byte cannot be stepped
      // over without desynchronising everything after it.
      SseqEvent event;
      event.command = SseqCommand::Undefined;
      event.opcode = file[pc];
      event.offset = static_cast<std::uint32_t>(pc);
      event.tick = tick;
      track.events.push_back(event);
      ++track.undefinedCommands;
      context.diagnostics.push_back(trackLabel(trackIndex) + "stopped at undefined opcode " +
                                    hexByte(file[pc]) + " at file offset " +
                                    hex32(static_cast<std::uint32_t>(pc)));
      track.endTick = tick;
      return;
    }
    if (status == ReadStatus::Truncated) {
      context.diagnostics.push_back(trackLabel(trackIndex) + "is truncated at file offset " +
                                    hex32(static_cast<std::uint32_t>(pc)) +
                                    " (a command's operands run past the " +
                                    std::to_string(file.size()) + "-byte file)");
      track.endTick = tick;
      return;
    }

    // The first visit to a command offset records the tick it was reached at: that is the tick a later
    // backward jump proves is the loop start.
    if (visited[pc] == 0) {
      visited[pc] = 1;
      tickAt[pc] = tick;
    }

    SseqEvent event;
    event.command = command.command;
    event.opcode = file[pc];
    event.offset = static_cast<std::uint32_t>(pc);
    event.tick = tick;
    event.operandBytes = static_cast<std::uint8_t>(command.length - 1);
    for (std::size_t i = 0; i + 1 < command.length && i < sizeof(event.raw); ++i) {
      event.raw[i] = file[pc + 1 + i];
    }

    switch (command.command) {
      case SseqCommand::Note: {
        std::int32_t gate = 0;
        std::uint8_t gateBytes = 0;
        readVl(file, pc + 2, gate, gateBytes);  // readCommand proved it decodes
        event.key = static_cast<int>(file[pc]);
        event.velocity = static_cast<int>(file[pc + 1]);
        event.gateTicks = gate;
        event.operand = event.velocity;  // the first operand is the velocity
        ++track.noteCount;
        if (noteWait) tick += gate;
        pc += command.length;
        break;
      }
      case SseqCommand::Wait: {
        std::int32_t value = 0;
        std::uint8_t bytes = 0;
        readVl(file, pc + 1, value, bytes);
        event.operand = value;
        tick += value;
        pc += command.length;
        break;
      }
      case SseqCommand::Program: {
        std::int32_t value = 0;
        std::uint8_t bytes = 0;
        readVl(file, pc + 1, value, bytes);
        event.operand = value;  // raw program | bank << 8, as stored
        pc += command.length;
        break;
      }
      case SseqCommand::Pan:
      case SseqCommand::Volume:
      case SseqCommand::PlayerVolume:
      case SseqCommand::BendRange:
      case SseqCommand::Priority:
      case SseqCommand::NoteWait:
      case SseqCommand::Tie:
      case SseqCommand::PortaControl:
      case SseqCommand::ModDepth:
      case SseqCommand::ModSpeed:
      case SseqCommand::ModType:
      case SseqCommand::ModRange:
      case SseqCommand::PortaOn:
      case SseqCommand::PortaTime:
      case SseqCommand::Attack:
      case SseqCommand::Decay:
      case SseqCommand::Sustain:
      case SseqCommand::Release:
      case SseqCommand::Expression:
      case SseqCommand::PrintVariable: {
        event.operand = static_cast<std::int32_t>(file[pc + 1]);
        if (command.command == SseqCommand::NoteWait) noteWait = file[pc + 1] != 0;
        pc += command.length;
        break;
      }
      case SseqCommand::Transpose:
      case SseqCommand::PitchBend: {
        // s8 operand: sign-extended into the event's first operand (the header's law).
        event.operand = static_cast<std::int32_t>(static_cast<std::int8_t>(file[pc + 1]));
        pc += command.length;
        break;
      }
      case SseqCommand::LoopStart: {
        event.operand = static_cast<std::int32_t>(file[pc + 1]);
        LoopFrame frame;
        frame.bodyStart = pc + 2;  // the 0xFC jumps back here (just after the 0xD4 operand)
        frame.tick = tick;
        frame.remaining = static_cast<int>(file[pc + 1]);
        loopFrames.push_back(frame);
        pc += command.length;
        break;
      }
      case SseqCommand::LoopEnd: {
        if (loopFrames.empty()) {
          context.diagnostics.push_back(trackLabel(trackIndex) + "reached 0xFC LOOPEND at file offset " +
                                        hex32(static_cast<std::uint32_t>(pc)) +
                                        " with no 0xD4 LOOPSTART before it");
          track.events.push_back(event);
          track.endTick = tick;
          return;
        }
        LoopFrame& frame = loopFrames.back();
        event.operand = frame.remaining;
        if (frame.remaining == 0) {
          // Infinite loop: the tick at the 0xD4 is the loop start, the tick now is the loop end.
          track.loops = true;
          track.loopStartTick = frame.tick;
          track.loopEndTick = tick;
          track.endTick = tick;
          track.events.push_back(event);  // the 0xFC that proves the loop is the track's last event
          return;
        }
        if (frame.remaining > 1) {
          --frame.remaining;
          pc = frame.bodyStart;
          break;
        }
        loopFrames.pop_back();
        pc += command.length;
        break;
      }
      case SseqCommand::Jump: {
        const std::uint32_t relative = readU24(file, pc + 1);
        const std::uint32_t target = context.dataBase + relative;
        event.operand = static_cast<std::int32_t>(target);  // absolute file offset of the destination
        event.operand2 = static_cast<std::int32_t>(relative);
        if (target >= file.size()) {
          context.diagnostics.push_back(trackLabel(trackIndex) + "jumps to file offset " + hex32(target) +
                                        ", outside the " + std::to_string(file.size()) + "-byte file");
          track.events.push_back(event);
          track.endTick = tick;
          return;
        }
        if (visited[target] != 0) {
          // The first jump that lands on an already-visited byte proves the infinite loop.
          track.loops = true;
          track.loopStartTick = tickAt[target];
          track.loopEndTick = tick;
          track.endTick = tick;
          track.events.push_back(event);  // the jump that proves the loop is the track's last event
          return;
        }
        pc = target;
        break;
      }
      case SseqCommand::Call: {
        const std::uint32_t relative = readU24(file, pc + 1);
        const std::uint32_t target = context.dataBase + relative;
        event.operand = static_cast<std::int32_t>(target);
        event.operand2 = static_cast<std::int32_t>(relative);
        if (target >= file.size()) {
          context.diagnostics.push_back(trackLabel(trackIndex) + "calls file offset " + hex32(target) +
                                        ", outside the " + std::to_string(file.size()) + "-byte file");
          track.events.push_back(event);
          track.endTick = tick;
          return;
        }
        if (callStack.size() >= kMaxCallDepth) {
          context.diagnostics.push_back(trackLabel(trackIndex) + "nests CALLs deeper than " +
                                        std::to_string(kMaxCallDepth) + " at file offset " +
                                        hex32(static_cast<std::uint32_t>(pc)) + "; stopped");
          track.events.push_back(event);
          track.endTick = tick;
          return;
        }
        ++context.callExpansions;
        callStack.push_back(static_cast<std::uint32_t>(pc) + 4);  // the RETURN resumes after the CALL
        pc = target;
        break;
      }
      case SseqCommand::Return: {
        if (callStack.empty()) {
          context.diagnostics.push_back(trackLabel(trackIndex) + "reached 0xFD RETURN at file offset " +
                                        hex32(static_cast<std::uint32_t>(pc)) +
                                        " with an empty call stack");
          track.events.push_back(event);
          track.endTick = tick;
          return;
        }
        pc = callStack.back();
        callStack.pop_back();
        break;
      }
      case SseqCommand::End: {
        track.reachedEnd = true;
        track.endTick = tick;
        track.events.push_back(event);  // the 0xFF is a real event (the importer's END)
        return;
      }
      case SseqCommand::Tempo: {
        event.operand = static_cast<std::int32_t>(readU16(file, pc + 1));  // BPM, direct
        TrackTempo tempo;
        tempo.tick = tick;
        tempo.bpm = static_cast<int>(readU16(file, pc + 1));
        tempo.trackIndex = trackIndex;
        context.tempo.push_back(tempo);
        pc += command.length;
        break;
      }
      case SseqCommand::ModDelay:
      case SseqCommand::SweepPitch: {
        event.operand = readS16(file, pc + 1);  // s16 operand, sign-extended
        pc += command.length;
        break;
      }
      case SseqCommand::SetVariable: {
        event.operand = static_cast<std::int32_t>(file[pc + 1]);  // the variable number
        event.operand2 = readS16(file, pc + 2);                   // the s16 value
        pc += command.length;
        break;
      }
      case SseqCommand::OpenTrack: {
        // A 0x93 in a stream is dynamic track allocation. The header form is handled structurally by
        // decodeSseq(); the stream form never occurs in the corpus and cannot be injected from a static
        // read, so it is carried as an event and reported rather than followed.
        event.operand = static_cast<std::int32_t>(file[pc + 1]);
        event.operand2 = static_cast<std::int32_t>(context.dataBase + readU24(file, pc + 2));
        context.diagnostics.push_back(trackLabel(trackIndex) + "uses a dynamic 0x93 OPEN_TRACK at file "
                                        "offset " + hex32(static_cast<std::uint32_t>(pc)) +
                                        "; dynamic tracks are unsupported and the event was carried only");
        pc += command.length;
        break;
      }
      case SseqCommand::AllocateTrack: {
        event.operand = static_cast<std::int32_t>(readU16(file, pc + 1));
        context.diagnostics.push_back(trackLabel(trackIndex) + "uses 0xFE ALLOC_TRACK at file offset " +
                                        hex32(static_cast<std::uint32_t>(pc)) +
                                        "; dynamic tracks are unsupported and the event was carried only");
        pc += command.length;
        break;
      }
      case SseqCommand::Undefined:
      case SseqCommand::Random:
      case SseqCommand::Variable:
      case SseqCommand::If:
        // Unreachable: readCommand() refuses these bytes before they get here. Kept so the switch covers
        // the whole enum without a default (a new enum value must be considered deliberately).
        break;
    }

    track.events.push_back(event);
  }
}

// Merge every track's tempo events into one tick-ordered lane. Tempo is a sequence-global value on the
// DS: when SEVERAL TRACKS set it at the same tick, the lowest track index wins (nds_seq.h) and a diagnostic
// names the conflict; identical values at the same tick collapse to one entry silently. A SINGLE track
// writing tempo more than once at one tick is not a conflict at all: the commands execute in stream order,
// so the last write is the value in force (an initial `E1` followed by a change at tick 0 is ordinary).
std::vector<SseqTempo> mergeTempos(std::vector<TrackTempo> events, std::vector<std::string>& diagnostics) {
  std::vector<SseqTempo> merged;
  if (events.empty()) return merged;
  std::stable_sort(events.begin(), events.end(), [](const TrackTempo& a, const TrackTempo& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.trackIndex < b.trackIndex;
  });
  std::size_t begin = 0;
  while (begin < events.size()) {
    std::size_t end = begin + 1;
    while (end < events.size() && events[end].tick == events[begin].tick) ++end;
    // Sorted by track within the tick group, so `events[begin].trackIndex` is the lowest track present.
    const int lowestTrack = events[begin].trackIndex;
    const TrackTempo* chosen = &events[begin];
    bool mixedTracks = false;
    for (std::size_t i = begin; i < end; ++i) {
      if (events[i].trackIndex == lowestTrack) {
        chosen = &events[i];  // the last write from the lowest track wins
      } else {
        mixedTracks = true;
      }
    }
    merged.push_back(SseqTempo{chosen->tick, chosen->bpm});
    if (mixedTracks) {
      for (std::size_t i = begin; i < end; ++i) {
        if (events[i].trackIndex == lowestTrack || events[i].bpm == chosen->bpm) continue;
        diagnostics.push_back("tempo conflict at tick " + std::to_string(chosen->tick) + ": track " +
                              std::to_string(lowestTrack) + " sets " + std::to_string(chosen->bpm) +
                              " BPM and track " + std::to_string(events[i].trackIndex) + " sets " +
                              std::to_string(events[i].bpm) +
                              " BPM; the lowest track index is used (the DS tempo is sequence-global)");
        break;
      }
    }
    begin = end;
  }
  return merged;
}

}  // namespace

Result<SseqSequence> decodeSseq(std::span<const std::uint8_t> fileBytes, const SseqDecodeOptions& options) {
  Result<SseqSequence> out{};
  if (fileBytes.size() < kChunkHeaderBytes) {
    out.error = fail(Code::TooSmall,
                     "SSEQ file is " + std::to_string(fileBytes.size()) +
                         " bytes, shorter than the " + std::to_string(kChunkHeaderBytes) +
                         "-byte SSEQ/DATA chunk header");
    return out;
  }
  if (!matches(fileBytes, 0, "SSEQ")) {
    out.error = fail(Code::BadSignature,
                     "the file does not start with the SSEQ magic (first bytes " +
                         hexByte(fileBytes[0]) + " " + hexByte(fileBytes[1]) + " " + hexByte(fileBytes[2]) +
                         " " + hexByte(fileBytes[3]) + ")");
    return out;
  }
  if (readU16(fileBytes, 4) != 0xFEFF || readU16(fileBytes, 6) != 0x0100) {
    out.error = fail(Code::UnsupportedVersion,
                     "unexpected SSEQ byte order/version " + hex32(readU32(fileBytes, 4)) +
                         " (expected 0xFEFF then version 0x0100)");
    return out;
  }
  const std::uint32_t fileSize = readU32(fileBytes, 8);
  const std::uint32_t headerSize = readU16(fileBytes, 0x0C);
  const std::uint32_t numBlocks = readU16(fileBytes, 0x0E);
  if (headerSize != kSseqHeaderSize || numBlocks != kSseqNumBlocks) {
    out.error = fail(Code::CorruptHeader,
                     "SSEQ header size/block count is " + std::to_string(headerSize) + "/" +
                         std::to_string(numBlocks) + " (expected " + std::to_string(kSseqHeaderSize) + "/" +
                         std::to_string(kSseqNumBlocks) + ")");
    return out;
  }
  if (fileSize != fileBytes.size()) {
    out.error = fail(Code::CorruptHeader,
                     "SSEQ size word is " + hex32(fileSize) + " but the file body is " +
                         std::to_string(fileBytes.size()) + " bytes");
    return out;
  }
  if (!matches(fileBytes, 0x10, "DATA")) {
    out.error = fail(Code::BadSignature, "the SSEQ chunk does not carry a DATA block at +0x10");
    return out;
  }
  const std::uint32_t dataSize = readU32(fileBytes, 0x14);
  const std::uint32_t dataOffset = readU32(fileBytes, 0x18);
  if (dataOffset != kDataOffset) {
    // All 724 corpus sequences have dataOffset 0x1C, and every 0x93/0x94/0x95 offset is relative to it
    // (docs/121 §4.2). A different base would decode the wrong bytes, so this decoder refuses it by name
    // instead of guessing a base that is not measured.
    out.error = fail(Code::CorruptHeader,
                     "DATA data offset is " + hex32(dataOffset) + " (this decoder implements the measured "
                         "0x1C base)");
    return out;
  }
  if (static_cast<std::uint64_t>(0x10) + dataSize != fileBytes.size()) {
    out.error = fail(Code::CorruptHeader,
                     "DATA chunk size " + hex32(dataSize) + " describes " +
                         std::to_string(static_cast<std::uint64_t>(0x10) + dataSize) + " bytes but the file "
                         "is " + std::to_string(fileBytes.size()));
    return out;
  }

  SseqSequence sequence;
  sequence.fileSize = fileSize;
  DecodeContext context;
  context.file = fileBytes;
  context.dataBase = kDataOffset;
  context.maxEventsPerTrack = options.maxEventsPerTrack > 0 ? options.maxEventsPerTrack : 1;

  // ---- the track table -----------------------------------------------------------------------------
  struct TrackEntry {
    int index = 0;
    std::uint32_t start = 0;
  };
  std::vector<TrackEntry> entries;
  const std::size_t dataAt = kDataOffset;
  std::uint32_t trackMask = 0;
  if (fileBytes[dataAt] == 0xFE) {
    if (!fits(fileBytes, dataAt, 3)) {
      out.error = fail(Code::CorruptHeader, "the multi-track header (0xFE + u16 mask) is truncated");
      return out;
    }
    trackMask = readU16(fileBytes, dataAt + 1);
    std::size_t pos = dataAt + 3;
    while (pos < fileBytes.size() && fileBytes[pos] == 0x93) {
      if (!fits(fileBytes, pos, 5)) {
        out.error = fail(Code::CorruptHeader,
                         "a 0x93 track-table entry at file offset " + hex32(static_cast<std::uint32_t>(pos)) +
                             " is truncated");
        return out;
      }
      TrackEntry entry;
      entry.index = static_cast<int>(fileBytes[pos + 1]);
      entry.start = kDataOffset + readU24(fileBytes, pos + 2);
      entries.push_back(entry);
      pos += 5;
    }
    // Track 0's stream starts right after the last 0x93 entry.
    entries.insert(entries.begin(), TrackEntry{0, static_cast<std::uint32_t>(pos)});
    // The mask's popcount is 1 + the 0x93 count in every measured multi-track sequence (docs/121 §2.5);
    // a mismatch is a diagnostic (the table still decodes), not a refusal, because the mask is not load
    // bearing for the event stream.
    int maskTracks = 0;
    for (unsigned bit = 0; bit < 16; ++bit) {
      if ((trackMask & (1u << bit)) != 0) ++maskTracks;
    }
    if (maskTracks != static_cast<int>(entries.size())) {
      context.diagnostics.push_back("track mask " + hex32(trackMask) + " names " +
                                    std::to_string(maskTracks) + " track(s) but the 0x93 table decodes " +
                                    std::to_string(entries.size()) + " (the table is used)");
    }
  } else {
    entries.push_back(TrackEntry{0, static_cast<std::uint32_t>(dataAt)});
  }
  if (static_cast<int>(entries.size()) > options.maxTracks) {
    context.diagnostics.push_back("the sequence names " + std::to_string(entries.size()) +
                                  " tracks; decoding the first " + std::to_string(options.maxTracks) +
                                  " (the DS has 16 hardware channels)");
    entries.resize(static_cast<std::size_t>(std::max(0, options.maxTracks)));
  }
  std::vector<std::uint8_t> seenIndex(static_cast<std::size_t>(std::max(options.maxTracks, 16)), 0);
  for (const TrackEntry& entry : entries) {
    if (entry.index >= 0 && entry.index < 16) {
      if (seenIndex[static_cast<std::size_t>(entry.index)] != 0) {
        context.diagnostics.push_back("the track table names track " + std::to_string(entry.index) +
                                      " more than once");
      }
      seenIndex[static_cast<std::size_t>(entry.index)] = 1;
    } else {
      context.diagnostics.push_back("the track table names hardware channel " +
                                    std::to_string(entry.index) + ", outside the DS's 0..15 channels");
    }
  }

  // ---- every track ---------------------------------------------------------------------------------
  sequence.tracks.reserve(entries.size());
  for (const TrackEntry& entry : entries) {
    SseqTrack track;
    decodeTrack(context, entry.index, entry.start, track);
    sequence.undefinedCommands += track.undefinedCommands;
    sequence.tracks.push_back(std::move(track));
  }

  // ---- the sequence-level aggregates ---------------------------------------------------------------
  sequence.callExpansions = context.callExpansions;
  sequence.tempo = mergeTempos(std::move(context.tempo), context.diagnostics);
  sequence.endTick = 0;
  for (const SseqTrack& track : sequence.tracks) {
    sequence.endTick = std::max(sequence.endTick, track.endTick);
  }
  sequence.diagnostics = std::move(context.diagnostics);
  out.value = std::move(sequence);
  return out;
}

std::string_view sseqCommandName(SseqCommand command) noexcept {
  switch (command) {
    case SseqCommand::Note: return "NOTE";
    case SseqCommand::Wait: return "WAIT";
    case SseqCommand::Program: return "PRG";
    case SseqCommand::Undefined: return "UNDEFINED";
    case SseqCommand::OpenTrack: return "OPEN_TRACK";
    case SseqCommand::Jump: return "JUMP";
    case SseqCommand::Call: return "CALL";
    case SseqCommand::Random: return "RANDOM";
    case SseqCommand::Variable: return "VARIABLE";
    case SseqCommand::If: return "IF";
    case SseqCommand::SetVariable: return "SETVAR";
    case SseqCommand::Pan: return "PAN";
    case SseqCommand::Volume: return "VOL";
    case SseqCommand::PlayerVolume: return "MAINVOL";
    case SseqCommand::Transpose: return "TRANSPOSE";
    case SseqCommand::PitchBend: return "PITCHBEND";
    case SseqCommand::BendRange: return "BENDRANGE";
    case SseqCommand::Priority: return "PRIORITY";
    case SseqCommand::NoteWait: return "NOTEWAIT";
    case SseqCommand::Tie: return "TIE";
    case SseqCommand::PortaControl: return "PORTACTRL";
    case SseqCommand::ModDepth: return "MODDEPTH";
    case SseqCommand::ModSpeed: return "MODSPEED";
    case SseqCommand::ModType: return "MODTYPE";
    case SseqCommand::ModRange: return "MODRANGE";
    case SseqCommand::PortaOn: return "PORTASW";
    case SseqCommand::PortaTime: return "PORTATIME";
    case SseqCommand::Attack: return "ATTACK";
    case SseqCommand::Decay: return "DECAY";
    case SseqCommand::Sustain: return "SUSTAIN";
    case SseqCommand::Release: return "RELEASE";
    case SseqCommand::LoopStart: return "LOOPSTART";
    case SseqCommand::Expression: return "EXPRESSION";
    case SseqCommand::PrintVariable: return "PRINTVAR";
    case SseqCommand::ModDelay: return "MODDELAY";
    case SseqCommand::Tempo: return "TEMPO";
    case SseqCommand::SweepPitch: return "SWEEPPITCH";
    case SseqCommand::LoopEnd: return "LOOPEND";
    case SseqCommand::Return: return "RETURN";
    case SseqCommand::AllocateTrack: return "ALLOC_TRACK";
    case SseqCommand::End: return "END";
  }
  return "?";
}

}  // namespace akseq::codec::nds
