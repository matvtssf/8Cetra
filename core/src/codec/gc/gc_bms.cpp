// Akao Sequencer — GameCube JAudio BMS decoder: implementation (see gc_bms.h for the measured command
// table and the static-reachability rule; docs/194 §194.3/§194.9).

#include "akseq/codec/gc/gc_bms.h"

#include <algorithm>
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

std::uint8_t fixedOperandCount(std::uint8_t opcode) noexcept {
  switch (opcode) {
    case 0x80: return 1;   // wait8
    case 0x88: return 2;   // wait16
    case 0x91: return 4;
    case 0x94: return 2;
    case 0x96: return 3;
    case 0x97: return 4;
    case 0x98: return 2;
    case 0x9A: return 3;
    case 0x9B: return 4;
    case 0x9C: return 3;
    case 0x9E: return 4;
    case 0x9F: return 5;
    case 0xA0: return 2;
    case 0xA1: return 2;
    case 0xA2: return 2;
    case 0xA3: return 2;
    case 0xA4: return 2;
    case 0xA5: return 2;
    case 0xA6: return 2;
    case 0xA7: return 2;
    case 0xA9: return 4;
    case 0xAA: return 4;
    case 0xAB: return 2;
    case 0xAC: return 3;
    case 0xAD: return 3;
    case 0xAE: return 3;
    case 0xAF: return 3;
    case 0xB8: return 2;   // set register u8
    case 0xB9: return 3;   // set register s16
    case 0xBA: return 4;   // measured: opcode + 4 operands, then a track open in both corpus hits
    case 0xBC: return 0;
    case 0xBE: return 2;
    case 0xC2: return 1;   // openTrackBros
    case 0xC3: return 3;   // call
    case 0xC4: return 4;   // callConditional: flags + address
    case 0xC5: return 0;   // return
    case 0xC6: return 1;   // returnConditional
    case 0xC7: return 3;   // jump
    case 0xC8: return 4;   // jumpConditional: flags + address
    case 0xC9: return 0;   // loop start
    case 0xCA: return 0;   // loop end
    case 0xCB: return 2;   // read port
    case 0xCC: return 2;   // write port
    case 0xCD: return 1;
    case 0xCE: return 1;
    case 0xCF: return 1;   // wait register
    case 0xD0: return 2;
    case 0xD1: return 2;
    case 0xD2: return 2;
    case 0xD3: return 1;
    case 0xD4: return 2;
    case 0xD5: return 1;
    case 0xD6: return 1;
    case 0xD7: return 2;
    case 0xD8: return 3;   // load register: reg u8 + value s16
    case 0xD9: return 3;
    case 0xDA: return 3;
    case 0xDB: return 4;
    case 0xDC: return 11;  // measured (libJAudio skip(11) agrees)
    case 0xDD: return 3;
    case 0xDE: return 1;
    case 0xDF: return 4;
    case 0xE0: return 2;   // tempo s16
    case 0xE1: return 1;
    case 0xE2: return 1;   // bank
    case 0xE3: return 1;   // program
    case 0xE4: return 1;
    case 0xE5: return 0;
    case 0xE6: return 2;
    case 0xE7: return 2;
    case 0xE9: return 13;
    case 0xEA: return 3;
    case 0xEB: return 2;
    case 0xEC: return 1;
    case 0xED: return 3;
    case 0xEE: return 3;
    case 0xEF: return 2;
    case 0xF1: return 1;
    case 0xF3: return 3;
    case 0xF4: return 1;
    case 0xF6: return 0;
    case 0xF9: return 2;   // sync CPU
    case 0xFF: return 0;   // FIN
    default: return kVariable;
  }
}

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

Result<GcBmsSequence> decodeBms(std::span<const std::uint8_t> bytes, const GcBmsOptions& options) {
  if (bytes.size() < 2) {
    return {.error = {.code = Code::TooSmall, .detail = "BMS document is empty", .offset = 0}};
  }
  GcBmsSequence sequence;
  std::vector<bool> visited(bytes.size(), false);
  std::vector<SegmentStart> worklist;
  worklist.push_back({.offset = 0, .track = kRootTrackId, .tick = 0});
  std::uint32_t steps = 0;
  std::uint64_t tick = 0;  // the current segment's clock
  const auto recordCommand = [&](std::uint32_t at, std::uint8_t track, std::uint8_t opcode,
                                 std::span<const std::uint8_t> operands) {
    GcBmsCommand command;
    command.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu));
    command.offset = at;
    command.track = track;
    command.opcode = opcode;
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
        const std::uint8_t flags = bytes[pc];
        note.velocity = bytes[pc + 1];
        pc += 2;
        if ((flags & 7u) == 0) {
          if (!readVlq(bytes, pc, note.gateTicks)) {
            return {.error = {.code = Code::CorruptHeader, .detail = "note gate VLQ is truncated", .offset = pc}};
          }
          note.hasGate = true;
        }
        if (sequence.notes.size() >= options.maxNotes) {
          return {.error = {.code = Code::EventLimit, .detail = "BMS document has too many notes", .offset = at}};
        }
        sequence.notes.push_back(note);
        continue;
      }
      if (opcode >= 0x81 && opcode <= 0x87) continue;  // note-off
      if (opcode == 0xFD) {                            // comment: NUL-terminated ASCII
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
        worklist.push_back({.offset = address, .track = trackId, .tick = tick});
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
        worklist.push_back({.offset = address, .track = segment.track, .tick = tick});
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
        worklist.push_back({.offset = address, .track = segment.track, .tick = tick});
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
        worklist.push_back({.offset = address, .track = segment.track, .tick = tick});
        break;
      }
      if (opcode == 0xC5 || opcode == 0xC6) {  // return / return-conditional end this segment
        recordCommand(at, segment.track, opcode, {});
        break;
      }
      if (opcode == 0xE0) {  // tempo s16
        if (pc + 2 > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "tempo operand past the file", .offset = pc}};
        }
        const std::array<std::uint8_t, 2> operands = {bytes[pc], bytes[pc + 1]};
        sequence.tempos.push_back(readBeS16(bytes, pc));
        pc += 2;
        recordCommand(at, segment.track, opcode, operands);
        continue;
      }
      if (opcode == 0xD8) {  // load register: reg u8 + value s16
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
      if (opcode >= 0xB1 && opcode <= 0xB7) {  // flags byte, then 2 (0x40) / 4 (0x80) operand bytes
        if (pc >= bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "flag command operand past the file", .offset = pc}};
        }
        const std::uint8_t flags = bytes[pc++];
        std::size_t extra = 0;
        if (flags == 0x40) {
          extra = 2;
        } else if (flags == 0x80) {
          extra = 4;
        }
        if (pc + extra > bytes.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "flag command operands past the file", .offset = pc}};
        }
        std::vector<std::uint8_t> operands;
        operands.reserve(1 + extra);
        operands.push_back(flags);
        for (std::size_t i = 0; i < extra; ++i) operands.push_back(bytes[pc + i]);
        pc += extra;
        recordCommand(at, segment.track, opcode, operands);
        continue;
      }
      const std::uint8_t operandCount = fixedOperandCount(opcode);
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
      if (opcode == 0x80) {
        tick += bytes[pc];
      } else if (opcode == 0x88) {
        tick += readBe16(bytes, pc);
      } else if (opcode == 0xCF) {
        sequence.notProjected.push_back("wait-register commands are not projected (register state unmeasured)");
      }
      pc += operandCount;
      if (opcode == 0xFF) break;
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

}  // namespace akseq::codec::gc
