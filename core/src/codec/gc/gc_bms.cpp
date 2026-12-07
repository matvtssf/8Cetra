// Akao Sequencer — GameCube JAudio BMS decoder: implementation (see gc_bms.h for the measured command
// table and the static-reachability rule; docs/194 §194.3/§194.9).

#include "akseq/codec/gc/gc_bms.h"

#include <algorithm>
#include <map>
#include <cstddef>
#include <utility>

namespace akseq::codec::gc {
namespace {

constexpr std::uint8_t kVariable = 0xFF;

struct SegmentStart {
  std::uint32_t offset = 0;
  std::uint8_t track = kRootTrackId;
  // THE TICK THIS SEGMENT STARTS AT (2026-11-14). A track opened from the root starts at the tick the
  // openTrack ran; a jump target starts at the tick the jump ran. Without this the decoder accumulated
  // one clock across every track and reported the sum as the song's length.
  std::uint64_t tick = 0;
  // TRUE WHEN THIS SEGMENT WAS ENTERED THROUGH A CONDITIONAL BRANCH TARGET (0xC4/0xC8) - the walker takes
  // both sides of a condition it cannot evaluate, and this is what tells the two timelines apart
  // (docs/236). An openTrack inherits its opener's flag; a call and an unconditional jump are walked
  // inline and inherit it too.
  bool conditional = false;
};

[[nodiscard]] std::uint16_t readBe16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[at]) << 8) | data[at + 1]);
}

[[nodiscard]] std::uint32_t readBe24(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 16) | (static_cast<std::uint32_t>(data[at + 1]) << 8) |
         static_cast<std::uint32_t>(data[at + 2]);
}

[[nodiscard]] std::int16_t readBeS16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::int16_t>(readBe16(data, at));
}

[[nodiscard]] bool readVlq(std::span<const std::uint8_t> data, std::size_t& at, std::uint32_t& value) {
  value = 0;
  for (int i = 0; i < 5; ++i) {
    if (at >= data.size()) return false;
    const std::uint8_t byte = data[at++];
    value = (value << 7) | (byte & 0x7Fu);
    if ((byte & 0x80u) == 0) return true;
  }
  return false;
}

}  // namespace

std::uint8_t commandOperandCount(std::uint8_t opcode) noexcept {
  // operand bytes = count + 1 extra for each u16 parameter + 2 for each u24 parameter; a register parameter
  // occupies one byte (its register index). Table from the decompiled JASSeqParser::sCmdInfo.
  switch (opcode) {
    case 0xB1: return 3;   // NoteOn (reg, byte, byte)
    case 0xB2: return 1;   // NoteOff
    case 0xB3: return 5;   // Note (flags, note, velocity, u16 gate)
    case 0xB4: return 1;   // SetLastNote
    case 0xB8: return 2;   // ParamE
    case 0xB9: return 3;   // ParamI
    case 0xBA: return 4;   // ParamEI
    case 0xBB: return 5;   // ParamII
    case 0xC1: return 4;   // openTrack (id + u24)
    case 0xC2: return 1;   // closeTrack
    case 0xC3: return 3;   // call (u24)
    case 0xC4: return 4;   // call-if (flags + u24)
    case 0xC5: return 0;   // return
    case 0xC6: return 1;   // return-if
    case 0xC7: return 3;   // jump (u24)
    case 0xC8: return 4;   // jump-if (flags + u24)
    case 0xC9: return 2;   // loopStart (u16 count)
    case 0xCA: return 0;   // loopEnd
    case 0xCB: return 2;   // readPort
    case 0xCC: return 2;   // writePort
    case 0xD0: return 2;   // readPort into reg
    case 0xD1: return 2;   // writePort
    case 0xD2: return 1;   // checkPortImport
    case 0xD3: return 1;   // checkPortExport
    case 0xD4: return 2;   // parentWritePort
    case 0xD5: return 2;   // childWritePort
    case 0xD6: return 2;   // parentReadPort
    case 0xD7: return 2;   // childReadPort
    case 0xD8: return 3;   // load register (reg + s16)
    case 0xD9: return 3;   // reg (byte, byte, reg)
    case 0xDA: return 4;   // reg (byte, byte, u16)
    case 0xDB: return 2;   // regUni
    case 0xDC: return 6;   // regTblLoad (byte, byte, u24, reg)
    case 0xE0: return 2;   // tempo (u16)
    case 0xE1: return 2;   // bankPrg (u16)
    case 0xE2: return 1;   // bank
    case 0xE3: return 1;   // program
    case 0xE7: return 3;   // envScaleSet (byte + u16)
    case 0xE8: return 4;   // envSet (byte + u24)
    case 0xE9: return 10;  // simpleADSR (5 x u16)
    case 0xEA: return 3;   // busConnect (byte + u16)
    case 0xEB: return 1;   // iirCutOff
    case 0xEC: return 8;   // iirSet (4 x u16)
    case 0xED: return 3;   // firSet (u24)
    case 0xF1: return 1;   // wait byte
    case 0xF3: return 3;   // setIntTable (u24)
    case 0xF4: return 2;   // setInterrupt (u16)
    case 0xF5: return 2;   // disInterrupt (u16)
    case 0xF8: return 3;   // intTimer (byte + u16)
    case 0xF9: return 2;   // syncCPU
    case 0xF0: return kVariable;  // wait with MIDI value
    case 0xFD: return kVariable;  // printf/comment string
    case 0xB0: return 1;          // extension selector, no operands in the measured ext table
    default: return 0;            // 0xA0-0xAF, most NULL table entries, 0xFE/0xFF
  }
}

// The register mask's parameter widths: for each parameter of the command, bit (0x80 >> i) set means a
// register reference (one encoded byte); otherwise the default type (byte/u16/u24) applies.
std::uint8_t maskedOperandCount(std::uint8_t opcode, std::uint8_t mask) noexcept {
  const auto withTypes = [&](std::uint8_t count, std::uint16_t types) -> std::uint8_t {
    std::uint8_t bytes = 0;
    for (std::uint8_t i = 0; i < count; ++i) {
      std::uint8_t type = static_cast<std::uint8_t>((types >> (2 * i)) & 3u);
      if ((mask & static_cast<std::uint8_t>(0x80u >> i)) != 0) type = 3;
      bytes = static_cast<std::uint8_t>(bytes + (type == 0 ? 1 : type == 1 ? 2 : type == 2 ? 3 : 1));
    }
    return bytes;
  };
  switch (opcode) {
    case 0xB1: return withTypes(3, 0x0003);
    case 0xB2: return withTypes(1, 0x0000);
    case 0xB3: return withTypes(4, 0x0040);
    case 0xB4: return withTypes(1, 0x0000);
    case 0xB8: return withTypes(2, 0x0000);
    case 0xB9: return withTypes(2, 0x0004);
    case 0xBA: return withTypes(3, 0x0010);
    case 0xBB: return withTypes(3, 0x0014);
    case 0xC1: return withTypes(2, 0x0008);
    case 0xC2: return withTypes(1, 0x0000);
    case 0xC3: return withTypes(1, 0x0002);
    case 0xC4: return withTypes(2, 0x0008);
    case 0xC5: return 0;
    case 0xC6: return withTypes(1, 0x0000);
    case 0xC7: return withTypes(1, 0x0002);
    case 0xC8: return withTypes(2, 0x0008);
    case 0xC9: return withTypes(1, 0x0001);
    case 0xCA: return 0;
    case 0xCB: return withTypes(2, 0x0000);
    case 0xCC: return withTypes(2, 0x000C);
    case 0xD0: return withTypes(2, 0x0000);
    case 0xD1: return withTypes(2, 0x000C);
    case 0xD2: return withTypes(1, 0x0000);
    case 0xD3: return withTypes(1, 0x0000);
    case 0xD4: return withTypes(2, 0x000C);
    case 0xD5: return withTypes(2, 0x000C);
    case 0xD6: return withTypes(2, 0x0000);
    case 0xD7: return withTypes(2, 0x0000);
    case 0xD8: return withTypes(2, 0x0004);
    case 0xD9: return withTypes(3, 0x0030);
    case 0xDA: return withTypes(3, 0x0010);
    case 0xDB: return withTypes(2, 0x0000);
    case 0xDC: return withTypes(4, 0x00E0);
    case 0xE0: return withTypes(1, 0x0001);
    case 0xE1: return withTypes(1, 0x0001);
    case 0xE2: return withTypes(1, 0x0000);
    case 0xE3: return withTypes(1, 0x0000);
    case 0xE7: return withTypes(2, 0x0004);
    case 0xE8: return withTypes(2, 0x0008);
    case 0xE9: return withTypes(5, 0x0155);
    case 0xEA: return withTypes(2, 0x0004);
    case 0xEB: return withTypes(1, 0x0000);
    case 0xEC: return withTypes(4, 0x0055);
    case 0xED: return withTypes(1, 0x0002);
    case 0xF1: return withTypes(1, 0x0000);
    case 0xF3: return withTypes(1, 0x0002);
    case 0xF4: return withTypes(1, 0x0001);
    case 0xF5: return withTypes(1, 0x0001);
    case 0xF8: return withTypes(2, 0x0004);
    case 0xF9: return withTypes(1, 0x0001);
    default: return commandOperandCount(opcode);
  }
}

std::uint8_t fixedOperandCount(std::uint8_t opcode) noexcept { return commandOperandCount(opcode); }

namespace {
// THE JAS v1 OPERAND WIDTHS (adapted from Jasper's VGMTrans fork, src/main/formats/JaiSeqScanner.cpp, the
// ReadEvent switch; docs/194 §194.8). kV1Unknown is not a width: it means the opcode is not in the v1 grammar and
// the decode stops by name at that offset. The note opcode is the pitch itself and carries [voice][velocity].
constexpr std::uint8_t kV1Unknown = 0xFF;
std::uint8_t v1OperandCount(std::uint8_t opcode) noexcept {
  if (opcode < 0x80) return 2;
  switch (opcode) {
    case 0x80: return 1;
    case 0x81: case 0x82: case 0x83: case 0x84: case 0x85: case 0x86: case 0x87: return 0;
    case 0x88: return 2;
    case 0x94: return 2;  // PERF: type, value u8
    case 0x96: return 3;  // PERF: type, value u8, duration u8
    case 0x97: return 4;  // PERF: type, value u8, duration u16
    case 0x98: return 2;  // PERF: type, value s8
    case 0x9A: return 3;
    case 0x9B: return 4;
    case 0x9C: return 3;
    case 0x9E: return 4;
    case 0x9F: return 5;
    case 0xA4: return 2;  // param set: param, value u8 (0x20 bank, 0x21 program)
    case 0xAC: return 3;  // param set: param, value u16
    case 0xC1: return 4;  // open track: track u8, address u24
    case 0xC2: return 1;
    case 0xC3: return 3;  // call u24
    case 0xC4: return 4;  // call conditional: mode u8, address u24
    case 0xC5: return 0;
    case 0xC6: return 1;
    case 0xC7: return 3;  // jump u24
    case 0xC8: return 4;
    case 0xCB: return 2;
    case 0xE6: case 0xE7: return 2;
    case 0xF4: return 1;
    case 0xF9: return 2;
    case 0xFD: return 2;  // timebase u16 (v2: a comment string)
    case 0xFE: return 2;  // tempo u16
    case 0xFF: return 0;
    default: return kV1Unknown;
  }
}
}  // namespace
std::string_view opcodeName(std::uint8_t opcode) noexcept {
  if (opcode < 0x80) return "note";
  switch (opcode) {
    case 0x80: return "wait8";
    case 0x81: return "noteOff";
    case 0x88: return "wait16";
    case 0xC1: return "openTrack";
    case 0xC2: return "openTrackBros";
    case 0xC3: return "call";
    case 0xC4: return "callConditional";
    case 0xC5: return "return";
    case 0xC6: return "returnConditional";
    case 0xC7: return "jump";
    case 0xC8: return "jumpConditional";
    case 0xC9: return "loopStart";
    case 0xCA: return "loopEnd";
    case 0xE0: return "tempo";
    case 0xD8: return "loadRegister";
    case 0xE2: return "bank";
    case 0xE3: return "program";
    case 0xF0: return "waitVar";
    case 0xF9: return "syncCpu";
    case 0xFD: return "comment";
    case 0xFF: return "fin";
    default: return "command";
  }
}

Result<GcBmsSequence> decodeBmsSyntax(std::span<const std::uint8_t> bytes, const GcBmsOptions& options,
                                     GcBmsSyntax syntax) {
  const bool v1 = syntax == GcBmsSyntax::V1;
  if (bytes.size() < 2) {
    return {.error = {.code = Code::TooSmall, .detail = "BMS document is empty", .offset = 0}};
  }
  GcBmsSequence sequence;
  if (v1) sequence.timebase = 48;  // JAS v1 default PPQN (the fork's GetHeaderInfo; 0xFD may override)
  std::vector<bool> visited(bytes.size(), false);
  // THE TICK AT WHICH EACH COMMAND OFFSET WAS FIRST WALKED (2026-11-15). The visited flag above only marks
  // SEGMENT STARTS, so a jump back into the middle of an already-walked segment (a music loop) looked like a new
  // segment and the whole loop body was decoded a SECOND time - indoor.bms planned 38,761 ticks against its
  // 19,630-tick back-edge, and the song played twice. A jump into a walked command is the loop's start; its first
  // tick is the loop's start tick.
  constexpr std::uint64_t kUnvisited = ~std::uint64_t{0};
  std::vector<std::uint64_t> firstTick(bytes.size(), kUnvisited);
  std::vector<SegmentStart> worklist;
  worklist.push_back({.offset = 0, .track = kRootTrackId, .tick = 0});
  std::uint32_t steps = 0;
  std::uint64_t tick = 0;  // the current segment's clock
  // The current segment's `conditional` flag, readable from the recordCommand lambda below (which is declared
  // before the walk starts). One read for every recorded command and note (docs/236).
  bool currentConditional = false;
  // The demo's two-operand register writes (0x90..0x93/0x95/0x99/0x9D) that the corpus measured: consumed, named.
  std::size_t demoRegisterWrites = 0;
  const auto recordCommand = [&](std::uint32_t at, std::uint8_t track, std::uint8_t opcode,
                                 std::span<const std::uint8_t> operands) {
    GcBmsCommand command;
    command.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu));
    command.offset = at;
    command.track = track;
    command.opcode = opcode;
    command.conditional = currentConditional;
    const auto count = static_cast<std::uint8_t>(std::min<std::size_t>(operands.size(), command.operands.size()));
    command.operandCount = count;
    std::copy_n(operands.begin(), count, command.operands.begin());
    sequence.commands.push_back(command);
  };
  while (!worklist.empty()) {
    const SegmentStart segment = worklist.back();
    worklist.pop_back();
    if (segment.offset >= bytes.size() || visited[segment.offset]) continue;
    visited[segment.offset] = true;
    std::size_t pc = segment.offset;
    tick = segment.tick;  // this segment's own clock
    currentConditional = segment.conditional;
    // THE CALL/RETURN STACK (2026-11-15). A JAS call is synchronous: the callee's notes/waits advance the
    // caller's clock, and the caller resumes at the RETURN tick. The old code pushed every call as a separate
    // worklist segment at the call's tick and continued the caller at that same tick, so indoor.bms's six calls
    // at tick 490 stacked all six subroutines' notes on one tick (the user's "fists") and desynced the track.
    // Calls now walk the callee inline and return with the advanced clock.
    std::vector<std::size_t> callReturns;
    while (true) {
      if (++steps > options.maxSteps) {
        return {.error = {.code = Code::EventLimit,
                          .detail = "BMS decode exceeded the step budget",
                          .offset = pc}};
      }
      if (pc >= bytes.size()) {
        return {.error = {.code = Code::CorruptHeader, .detail = "BMS segment ran past the file", .offset = pc}};
      }
      const std::uint32_t at = static_cast<std::uint32_t>(pc);
      if (firstTick[at] == kUnvisited) firstTick[at] = tick;
      const std::uint8_t opcode = bytes[pc++];
      ++sequence.opcodeCounts[opcode];
      if (opcode < 0x80) {
        if (pc + 2 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "note operands past the file", .offset = pc}};
        }
        GcBmsNote note;
        note.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu));
        note.offset = at;
        note.track = segment.track;
        note.pitch = opcode;
        note.conditional = currentConditional;
        if (v1) {
          // JAS v1: [pitch][voice 1..8][velocity]. The middle byte is a VOICE (0x81..0x87 later ends that voice's
          // note); there are no note-id flags and no gate byte. A voice outside 1..8 is a corrupt document, not a
          // command we silently reinterpret.
          note.noteId = bytes[pc];
          note.velocity = bytes[pc + 1];
          pc += 2;
          if (note.noteId < 1 || note.noteId > 8) {
            return {.error = {.code = Code::CorruptHeader, .detail = "v1 note voice is outside 1..8", .offset = at}};
          }
        } else {
          const std::uint8_t flags = bytes[pc];
          note.velocity = bytes[pc + 1];
          note.noteId = static_cast<std::uint8_t>(flags & 7u);
          pc += 2;
          if (note.noteId == 0) {
            if (!readVlq(bytes, pc, note.gateTicks)) {
              return {.error = {.code = Code::CorruptHeader, .detail = "note gate VLQ is truncated", .offset = pc}};
            }
            note.hasGate = true;
            // JAS: execNoteOnGate arms the note then WAITS the gate, so the track's next command is that far on.
            tick += note.gateTicks;
          }
        }
        if (sequence.notes.size() >= options.maxNotes) {
          return {.error = {.code = Code::EventLimit, .detail = "BMS document has too many notes", .offset = at}};
        }
        sequence.notes.push_back(note);
        continue;
      }
      if (!v1 && opcode >= 0x90 && opcode <= 0x9F) {  // register-masked command: mask byte, command byte, operands
        if (pc + 2 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "register-command header past the file", .offset = pc}};
        }
        const std::uint8_t nested = bytes[pc + 1];
        // THE HYBRID FORM (measured on the Wind Waker demo, 2026-11-14): these documents use the v2 note shape
        // but route 0x94..0x9F through the JAS v1 PERF form - the byte after the opcode is a PERF type (0..3),
        // not a register mask, and the byte after THAT is a value, never a register command (>= 0xA0). When the
        // second byte is not a valid nested command, decode the v1 PERF width instead of refusing the document;
        // a real register command always has a nested opcode >= 0xA0 and keeps the existing path.
        if (nested < 0xA0 && v1OperandCount(opcode) != kV1Unknown) {
          const std::uint8_t perfWidth = v1OperandCount(opcode);
          if (pc + perfWidth > bytes.size()) {
            return {.error = {.code = Code::CorruptHeader, .detail = "PERF operands past the file", .offset = pc}};
          }
          recordCommand(at, segment.track, opcode, bytes.subspan(pc, perfWidth));
          pc += perfWidth;
          continue;
        }
        if (nested < 0xA0) {
          // THE DEMO'S OTHER REGISTER FORM (measured 2026-11-14): 0x90..0x93/0x95/0x99/0x9D carry two operands -
          // a register index and a value - in the Wind Waker demo. The fork's v1 grammar does not name them and
          // the v2 register-mask form does not apply (its nested command is always >= 0xA0), so the corpus is the
          // measurement: consume two operands and count the command, never interpret it.
          if (pc + 2 > bytes.size()) {
            return {.error = {.code = Code::CorruptHeader, .detail = "register write operands past the file", .offset = pc}};
          }
          recordCommand(at, segment.track, opcode, bytes.subspan(pc, 2));
          ++demoRegisterWrites;
          pc += 2;
          continue;
        }
        const std::array<std::uint8_t, 2> header = {bytes[pc], bytes[pc + 1]};
        pc += 2;
        recordCommand(at, segment.track, opcode, header);
        // The nested command is decoded exactly as it would be at top level; the register mask only changes
        // WHERE a parameter's value comes from, not how many bytes it occupies (a register parameter still
        // occupies one byte: the register index).
        if (nested == 0xF0) {  // wait with a MIDI value
          std::uint32_t wait = 0;
          if (!readVlq(bytes, pc, wait)) {
            return {.error = {.code = Code::CorruptHeader, .detail = "register wait operand past the file", .offset = pc}};
          }
          tick += wait;
          continue;
        }
        if (nested == 0xFD) {  // printf/comment string
          const auto end = std::find(bytes.begin() + static_cast<std::ptrdiff_t>(pc), bytes.end(), 0);
          if (end == bytes.end()) {
            return {.error = {.code = Code::CorruptHeader, .detail = "unterminated register comment", .offset = at}};
          }
          pc = static_cast<std::size_t>(std::distance(bytes.begin(), end)) + 1u;
          continue;
        }
        if (nested < 0xA0) {
          constexpr char digits[] = "0123456789ABCDEF";
          std::string detail = "unobserved JAudio register command 0x";
          detail.push_back(digits[(opcode >> 4) & 0xFu]);
          detail.push_back(digits[opcode & 0xFu]);
          detail += " nested 0x";
          detail.push_back(digits[(nested >> 4) & 0xFu]);
          detail.push_back(digits[nested & 0xFu]);
          return {.error = {.code = Code::UnknownOpcode, .detail = std::move(detail), .offset = at}};
        }
        const std::uint8_t nestedWidth = maskedOperandCount(nested, header[0]);
        if (nestedWidth == kVariable) {
          constexpr char digits[] = "0123456789ABCDEF";
          std::string detail = "unobserved JAudio register command 0x";
          detail.push_back(digits[(nested >> 4) & 0xFu]);
          detail.push_back(digits[nested & 0xFu]);
          return {.error = {.code = Code::UnknownOpcode, .detail = std::move(detail), .offset = at}};
        }
        if (pc + nestedWidth > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "register command operands past the file", .offset = pc}};
        }
        recordCommand(at, segment.track, nested, bytes.subspan(pc, nestedWidth));
        if (nested == 0xF1) {
          // The nested command's operand is a wait byte: advance this track's clock.
          if (nestedWidth == 1) tick += bytes[pc];
        }
        if (nested == 0xE0 && nestedWidth == 2) {
          // A register-masked tempo whose value is a LITERAL still states a BPM (one whose value comes from a
          // register occupies one byte and cannot be resolved here). `tempos` is the flat census of 0xE0 BPM
          // values, so it carries this one too; the command list is what the import's tempo map reads.
          sequence.tempos.push_back(readBeS16(bytes, pc));
        }
        pc += nestedWidth;
        continue;
      }
      if (opcode == 0x80 || opcode == 0x88) {  // WAIT: the clock advances, so the next note is later on the track
        const std::uint8_t width = opcode == 0x80 ? 1 : 2;
        if (pc + width > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "wait operand past the file", .offset = pc}};
        }
        const std::uint32_t wait = opcode == 0x80 ? bytes[pc] : readBe16(bytes, pc);
        recordCommand(at, segment.track, opcode, bytes.subspan(pc, width));
        tick += wait;
        pc += width;
        continue;
      }
      if (opcode >= 0x81 && opcode <= 0x87) {  // note-off, low nibble = note id (0x80/0x88 are waits)
        const std::uint8_t noteId = static_cast<std::uint8_t>(opcode & 0x0Fu);
        recordCommand(at, segment.track, opcode, {});
        if (noteId != 0) sequence.noteOffs.push_back({.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu)),
                                                         .offset = at, .track = segment.track,
                                                         .noteId = noteId});
        continue;
      }
      if (v1 && opcode == 0xFD) {  // timebase: ticks per beat (v2 uses 0xFD for a comment label)
        if (pc + 2 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "v1 timebase operand past the file", .offset = pc}};
        }
        sequence.timebase = readBe16(bytes, pc);
        recordCommand(at, segment.track, opcode, bytes.subspan(pc, 2));
        pc += 2;
        continue;
      }
      if (v1 && opcode == 0xFE) {  // tempo: BPM (v2 uses 0xE0)
        if (pc + 2 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "v1 tempo operand past the file", .offset = pc}};
        }
        sequence.tempos.push_back(static_cast<std::int16_t>(readBe16(bytes, pc)));
        recordCommand(at, segment.track, opcode, bytes.subspan(pc, 2));
        pc += 2;
        continue;
      }
      if (!v1 && opcode == 0xFD) {                            // comment: NUL-terminated ASCII
        const auto end = std::find(bytes.begin() + static_cast<std::ptrdiff_t>(pc), bytes.end(), 0);
        if (end == bytes.end()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "unterminated comment", .offset = at}};
        }
        std::string label;
        label.reserve(static_cast<std::size_t>(std::distance(bytes.begin() + static_cast<std::ptrdiff_t>(pc), end)));
        for (auto it = bytes.begin() + static_cast<std::ptrdiff_t>(pc); it != end; ++it) {
          const auto ch = *it;
          label.push_back(ch >= 0x20 && ch <= 0x7E ? static_cast<char>(ch) : '?');
        }
        sequence.labels.push_back(std::move(label));
        recordCommand(at, segment.track, opcode, {});
        pc = static_cast<std::size_t>(std::distance(bytes.begin(), end)) + 1u;
        continue;
      }
      if (!v1 && opcode == 0xB3) {  // Note command (v2): flags, note, velocity, u16 gate (JAS cmdNote)
        if (pc + 5 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "note command operands past the file", .offset = pc}};
        }
        const std::uint8_t flags = bytes[pc];
        const std::uint8_t note = bytes[pc + 1];
        const std::uint8_t velocity = bytes[pc + 2];
        const std::uint16_t gate = readBe16(bytes, pc + 3);
        recordCommand(at, segment.track, opcode, bytes.subspan(pc, 5));
        pc += 5;
        GcBmsNote decoded;
        decoded.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu));
        decoded.offset = at;
        decoded.track = segment.track;
        decoded.pitch = note;
        decoded.velocity = velocity;
        decoded.noteId = static_cast<std::uint8_t>(flags & 7u);
        decoded.conditional = currentConditional;
        if (decoded.noteId == 0) {
          decoded.gateTicks = gate;
          decoded.hasGate = true;
          tick += gate;
        }
        if (sequence.notes.size() >= options.maxNotes) {
          return {.error = {.code = Code::EventLimit, .detail = "BMS document has too many notes", .offset = at}};
        }
        sequence.notes.push_back(decoded);
        continue;
      }
      if (opcode == 0xF0) {  // wait VLQ
        std::uint32_t wait = 0;
        if (!readVlq(bytes, pc, wait)) {
          return {.error = {.code = Code::CorruptHeader, .detail = "wait VLQ is truncated", .offset = at}};
        }
        const std::array<std::uint8_t, 4> operands = {static_cast<std::uint8_t>((wait >> 24) & 0xFFu),
                                                      static_cast<std::uint8_t>((wait >> 16) & 0xFFu),
                                                      static_cast<std::uint8_t>((wait >> 8) & 0xFFu),
                                                      static_cast<std::uint8_t>(wait & 0xFFu)};
        recordCommand(at, segment.track, opcode, operands);
        tick += wait;
        continue;
      }
      if (opcode == 0xC1) {  // open track (track id, address)
        if (pc + 4 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "openTrack operands past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 4> operands = {bytes[pc], bytes[pc + 1], bytes[pc + 2], bytes[pc + 3]};
        const std::uint8_t trackId = bytes[pc];
        const std::uint32_t address = readBe24(bytes, pc + 1);
        pc += 4;
        recordCommand(at, segment.track, opcode, operands);
        sequence.tracks.push_back({.id = trackId, .start = address});
        // JAS v1 tracks start their own clock at 0 (the fork opens each as an independent sequence); a v2 open
        // inherits the opening track's clock, which is the measured v2 behaviour. A child opened from a
        // conditional branch is itself conditional.
        worklist.push_back({.offset = address, .track = trackId, .tick = v1 ? 0u : tick,
                            .conditional = segment.conditional});
        continue;
      }
      if (opcode == 0xC3) {  // call
        if (pc + 3 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "call operand past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 3> operands = {bytes[pc], bytes[pc + 1], bytes[pc + 2]};
        const std::uint32_t address = readBe24(bytes, pc);
        pc += 3;
        recordCommand(at, segment.track, opcode, operands);
        // A call is synchronous: walk the callee inline, then resume the caller at its return tick (which the
        // callee's waits have advanced). Keep the return address on this segment's stack.
        if (callReturns.size() >= 64) {
          return {.error = {.code = Code::EventLimit, .detail = "JAS call stack exceeded", .offset = at}};
        }
        if (address >= bytes.size()) {
          // The old walker silently skipped an out-of-file call target; keep that tolerance (the demo corpus has
          // documents whose call operands point past the file). The caller just continues after the call.
          continue;
        }
        callReturns.push_back(pc);
        pc = address;
        continue;
      }
      if (opcode == 0xC4 || opcode == 0xC8) {  // conditional call/jump: flags + address
        if (pc + 4 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "conditional jump operands past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 4> operands = {bytes[pc], bytes[pc + 1], bytes[pc + 2], bytes[pc + 3]};
        const std::uint32_t address = readBe24(bytes, pc + 1);
        pc += 4;
        recordCommand(at, segment.track, opcode, operands);
        if (address < at && !sequence.hasLoop) {
          sequence.hasLoop = true;
          sequence.loopStartOffset = address;
          sequence.loopEndOffset = at;
          sequence.loopEndTick = tick;
        }
        // A BACK-EDGE INTO WALKED CODE IS THE LOOP, not a second pass through the body.
        if (address < bytes.size() && firstTick[address] != kUnvisited) {
          continue;
        }
        // THE TARGET IS THE OTHER SIDE OF A CONDITION THE WALKER CANNOT EVALUATE: mark it, so the tempo map
        // can keep this branch's timeline off the song's own (docs/236). The fallthrough stays on the
        // opener's path - it is what plays when the condition is false.
        worklist.push_back({.offset = address, .track = segment.track, .tick = tick, .conditional = true});
        continue;
      }
      if (opcode == 0xC7) {  // jump
        if (pc + 3 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "jump operand past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 3> operands = {bytes[pc], bytes[pc + 1], bytes[pc + 2]};
        const std::uint32_t address = readBe24(bytes, pc);
        pc += 3;
        recordCommand(at, segment.track, opcode, operands);
        if (address < at && !sequence.hasLoop) {
          sequence.hasLoop = true;
          sequence.loopStartOffset = address;
          sequence.loopEndOffset = at;
          sequence.loopEndTick = tick;
        }
        // The unconditional back-edge: record the loop and stop this path; do not walk the body again.
        if (address < bytes.size() && firstTick[address] != kUnvisited) {
          break;
        }
        if (address >= bytes.size()) {
          break;  // an out-of-file jump target ends this path (the old walker skipped it silently)
        }
        // A forward jump stays INLINE so a call's return address survives the jump.
        pc = address;
        continue;
      }
      if (opcode == 0xC5 || opcode == 0xC6) {  // return / return-conditional end this segment
        const std::uint8_t operandCount = opcode == 0xC6 ? 1 : 0;
        if (pc + operandCount > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "return operand past the file", .offset = pc}};
        }
        recordCommand(at, segment.track, opcode, bytes.subspan(pc, operandCount));
        if (operandCount != 0) pc += operandCount;
        // Return to the caller's continuation with the callee's advanced clock; a return outside any call ends
        // this segment.
        if (!callReturns.empty()) {
          pc = callReturns.back();
          callReturns.pop_back();
          continue;
        }
        break;
      }
      if (!v1 && opcode == 0xE0) {  // tempo s16 (v2; v1 uses 0xFE)
        if (pc + 2 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "tempo operand past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 2> operands = {bytes[pc], bytes[pc + 1]};
        sequence.tempos.push_back(readBeS16(bytes, pc));
        pc += 2;
        recordCommand(at, segment.track, opcode, operands);
        continue;
      }
      if (!v1 && opcode == 0xD8) {  // load register (v2): reg u8 + value s16
        if (pc + 3 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "loadRegister operands past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 3> operands = {bytes[pc], bytes[pc + 1], bytes[pc + 2]};
        const std::uint8_t reg = bytes[pc];
        const std::int16_t value = readBeS16(bytes, pc + 1);
        pc += 3;
        if (reg == 0x62 && value > 0) sequence.timebase = static_cast<std::uint16_t>(value);
        if (reg == 0x63) sequence.transpose = value;
        recordCommand(at, segment.track, opcode, operands);
        continue;
      }
      if (!v1 && opcode == 0xB2) {  // NoteOff command (v2): one byte = note id, same pairing as 0x8n
        if (pc + 1 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "noteOff operand past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 1> operand = {bytes[pc]};
        recordCommand(at, segment.track, opcode, operand);
        sequence.noteOffs.push_back({.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu)),
                                     .offset = at, .track = segment.track, .noteId = bytes[pc]});
        pc += 1;
        continue;
      }
      // v1 uses its own width table (unknown opcodes stop by name); v2 uses the measured table.
      const std::uint8_t operandCount = v1 ? v1OperandCount(opcode) : fixedOperandCount(opcode);
      if (operandCount == kVariable) {
        constexpr char digits[] = "0123456789ABCDEF";
        std::string detail = "unobserved JAudio command 0x";
        detail.push_back(digits[(opcode >> 4) & 0xFu]);
        detail.push_back(digits[opcode & 0xFu]);
        return {.error = {.code = Code::UnknownOpcode, .detail = std::move(detail), .offset = at}};
      }
      if (pc + operandCount > bytes.size()) {
        return {.error = {.code = Code::CorruptHeader, .detail = "command operands past the file", .offset = pc}};
      }
      recordCommand(at, segment.track, opcode, bytes.subspan(pc, operandCount));
      if (opcode == 0xF1 && operandCount == 1) tick += bytes[pc];  // wait byte (JAS cmdWaitByte)
      pc += operandCount;
      if (opcode == 0xFF) break;
    }
  }
  // GIVE MIDI-STYLE NOTES THEIR REAL LENGTH (2026-11-14). A note with noteId != 0 has no gate; JAS ends it at the
  // matching note-off (0x8n or 0xB2). Without this every sustained note was 1 tick - the user's "all notes are
  // little note blips". The static walk visits segments in DFS order, so BOTH sides are grouped per track and
  // sorted by tick before the FIFO pairing; a single global cursor matched only 30 of 1434.
  {
    std::map<std::uint8_t, std::uint32_t> trackEnd;
    std::map<std::uint8_t, std::vector<std::size_t>> notesByTrack;
    for (std::size_t i = 0; i < sequence.notes.size(); ++i) {
      const GcBmsNote& note = sequence.notes[i];
      notesByTrack[note.track].push_back(i);
      trackEnd[note.track] = std::max(trackEnd[note.track],
                                      note.tick + (note.hasGate ? note.gateTicks : 1u));
    }
    for (const GcBmsNoteOff& off : sequence.noteOffs) {
      trackEnd[off.track] = std::max(trackEnd[off.track], off.tick);
    }
    std::stable_sort(sequence.noteOffs.begin(), sequence.noteOffs.end(),
                     [](const GcBmsNoteOff& left, const GcBmsNoteOff& right) {
                       if (left.track != right.track) return left.track < right.track;
                       return left.tick < right.tick;
                     });
    std::size_t offIndex = 0;
    std::size_t paired = 0;
    std::size_t unmatched = 0;
    for (auto& [track, noteIndices] : notesByTrack) {
      std::stable_sort(noteIndices.begin(), noteIndices.end(), [&](std::size_t left, std::size_t right) {
        if (sequence.notes[left].tick != sequence.notes[right].tick) {
          return sequence.notes[left].tick < sequence.notes[right].tick;
        }
        return sequence.notes[left].offset < sequence.notes[right].offset;
      });
      std::vector<std::size_t> open[9];  // FIFO per note id (v2 1..7; v1 1..8, where the id is the voice)
      std::size_t noteCursor = 0;
      while (offIndex < sequence.noteOffs.size() && sequence.noteOffs[offIndex].track < track) ++offIndex;
      std::size_t trackOff = offIndex;
      while (trackOff < sequence.noteOffs.size() && sequence.noteOffs[trackOff].track == track) {
        const GcBmsNoteOff& off = sequence.noteOffs[trackOff];
        // Open every MIDI-style note that starts at or before this note-off.
        while (noteCursor < noteIndices.size() && sequence.notes[noteIndices[noteCursor]].tick <= off.tick) {
          const std::size_t index = noteIndices[noteCursor++];
          GcBmsNote& note = sequence.notes[index];
          if (note.noteId == 0) continue;
          if (note.noteId <= 8) open[note.noteId].push_back(index);
        }
        if (off.noteId >= 1 && off.noteId <= 8 && !open[off.noteId].empty()) {
          const std::size_t index = open[off.noteId].front();
          open[off.noteId].erase(open[off.noteId].begin());
          GcBmsNote& note = sequence.notes[index];
          note.gateTicks = std::max<std::uint32_t>(1, off.tick - note.tick);
          note.hasGate = true;
          ++paired;
        }
        ++trackOff;
      }
      offIndex = trackOff;
      // Anything still open has no note-off: sustain to the track's end (named below).
      // ALSO QUEUE THE NOTES AFTER THE LAST NOTE-OFF. They were never opened because opening happens
      // while walking note-offs; without this they kept the 1-tick placeholder and a chord at the tail of a
      // track was inaudible (the user's "only one note is playing" on GameCube chords; d_lv07 has four
      // note-on id 1 events at tick 16598 after the last id-1 note-off at 16594).
      while (noteCursor < noteIndices.size()) {
        const std::size_t index = noteIndices[noteCursor++];
        GcBmsNote& note = sequence.notes[index];
        if (note.noteId == 0 || note.noteId > 8) continue;
        open[note.noteId].push_back(index);
      }
      for (std::uint8_t id = 1; id <= 8; ++id) {
        for (const std::size_t index : open[id]) {
          GcBmsNote& note = sequence.notes[index];
          const auto end = trackEnd.find(track);
          note.gateTicks = end == trackEnd.end() ? 1u : std::max<std::uint32_t>(1, end->second - note.tick);
          note.hasGate = true;
          ++unmatched;
        }
      }
    }
    if (paired != 0 || unmatched != 0) {
      sequence.notProjected.push_back(std::to_string(paired) +
                                      " MIDI-style note(s) got their length from a note-off; " +
                                      std::to_string(unmatched) +
                                      " had none and sustain to their track's end");
    }
  }
  const auto countRange = [&](std::uint8_t first, std::uint8_t last) {
    std::uint32_t total = 0;
    for (std::uint32_t op = first; op <= last; ++op) total += sequence.opcodeCounts[op];
    return total;
  };
  const std::uint32_t perf = countRange(0x94, 0x9F);
  const std::uint32_t arithmetic = countRange(0xA0, 0xAF);
  const std::uint32_t flags = countRange(0xB1, 0xB7);
  const std::uint32_t ports = countRange(0xCB, 0xCE) + sequence.opcodeCounts[0xD1] + sequence.opcodeCounts[0xD2] +
                              sequence.opcodeCounts[0xD3] + sequence.opcodeCounts[0xD4];
  if (demoRegisterWrites != 0) {
    sequence.notProjected.push_back(std::to_string(demoRegisterWrites) +
                                    " register write(s) use the demo's two-operand [register][value] form; consumed, "
                                    "not interpreted (docs/194 §194.8)");
  }
  if (perf != 0) {
    sequence.notProjected.push_back(std::to_string(perf) +
                                    " performance/modulation commands are not projected (GC modulation law unmeasured)");
  }
  if (arithmetic != 0) {
    sequence.notProjected.push_back(std::to_string(arithmetic) +
                                    " register arithmetic/compare commands are not projected (condition law unmeasured)");
  }
  if (flags != 0) {
    sequence.notProjected.push_back(std::to_string(flags) + " conditional flag commands are not projected");
  }
  if (ports != 0) {
    sequence.notProjected.push_back(std::to_string(ports) + " register/port writes are not projected");
  }
  if (!sequence.hasLoop) {
    sequence.notProjected.push_back("no loop back-edge found; the song plays once");
  }
  return {.value = std::move(sequence)};
}

Result<GcBmsSequence> decodeBms(std::span<const std::uint8_t> bytes, const GcBmsOptions& options) {
  return decodeBmsSyntax(bytes, options, GcBmsSyntax::V2);
}

Result<GcBmsSequence> decodeBmsV1(std::span<const std::uint8_t> bytes, const GcBmsOptions& options) {
  return decodeBmsSyntax(bytes, options, GcBmsSyntax::V1);
}

}  // namespace akseq::codec::gc
