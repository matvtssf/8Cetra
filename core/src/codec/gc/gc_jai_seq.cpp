// Akao Sequencer — JAI v1 sequence parser. See gc_jai_seq.h for the command set and the root-track model.
#include "akseq/codec/gc/gc_jai_seq.h"

#include <algorithm>
#include <array>
#include <optional>
#include <set>

namespace akseq::codec::gc {
namespace {

constexpr std::size_t kMaxTracks = 64;
constexpr std::size_t kMaxCallDepth = 64;

std::uint16_t be16(std::span<const std::uint8_t> d, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(d[at]) << 8) | d[at + 1]);
}
std::uint32_t be24(std::span<const std::uint8_t> d, std::size_t at) {
  return (static_cast<std::uint32_t>(d[at]) << 16) | (static_cast<std::uint32_t>(d[at + 1]) << 8) | d[at + 2];
}

struct QueueEntry {
  std::uint8_t id = 0;
  std::uint32_t pc = 0;
};

struct Walker {
  std::span<const std::uint8_t> bytes;
  JaiSequence& sequence;
  std::vector<QueueEntry>& queue;
  std::size_t steps = 0;
  std::size_t maxSteps = 4000000;

  void closeVoices(JaiSeqTrack& track, std::array<std::optional<std::size_t>, 7>& active, std::uint32_t tick) {
    for (auto& slot : active) {
      if (!slot.has_value()) continue;
      JaiSeqNote& note = track.notes[*slot];
      if (note.durationTicks == 0) note.durationTicks = std::max<std::uint32_t>(1, tick - note.startTick);
      slot.reset();
    }
  }

  void walkTrack(std::uint8_t id, std::uint32_t startPc, std::uint32_t startTick) {
    JaiSeqTrack track;
    track.id = id;
    std::uint32_t pc = startPc;
    std::uint32_t tick = startTick;
    std::uint16_t bank = 0;
    std::uint16_t program = 0;
    std::array<std::optional<std::size_t>, 7> active{};
    std::vector<std::uint32_t> callstack;
    std::set<std::uint32_t> jumpTargets;
    bool stopped = false;
    while (pc < bytes.size() && steps < maxSteps) {
      ++steps;
      const std::uint8_t op = bytes[pc];
      if (op < 0x80) {
        if (pc + 3 > bytes.size()) { sequence.report.push_back("track " + std::to_string(id) + " note past EOF"); break; }
        const std::uint8_t voice = bytes[pc + 1];
        const std::uint8_t velocity = bytes[pc + 2];
        if (voice < 1 || voice > 7) { pc += 3; continue; }
        JaiSeqNote note;
        note.startTick = tick;
        note.pitch = op;
        note.velocity = velocity;
        note.bank = bank;
        note.program = program;
        note.voice = voice;
        track.notes.push_back(note);
        active[voice - 1] = track.notes.size() - 1;
        pc += 3;
      } else if (op == 0x80) {
        if (pc + 2 > bytes.size()) break;
        tick += bytes[pc + 1];
        pc += 2;
      } else if (op >= 0x81 && op <= 0x87) {
        const std::uint8_t voice = op & 0x07;
        if (voice >= 1 && voice <= 7 && active[voice - 1].has_value()) {
          JaiSeqNote& note = track.notes[*active[voice - 1]];
          if (note.durationTicks == 0) note.durationTicks = std::max<std::uint32_t>(1, tick - note.startTick);
          active[voice - 1].reset();
        }
        pc += 1;
      } else if (op == 0x88) {
        if (pc + 3 > bytes.size()) break;
        tick += be16(bytes, pc + 1);
        pc += 3;
      } else if (op == 0xF0) {
        std::uint32_t value = 0;
        std::size_t at = pc + 1;
        std::size_t used = 0;
        while (at < bytes.size() && used < 4) {
          const std::uint8_t b = bytes[at];
          value = (value << 7) | (b & 0x7F);
          ++at;
          ++used;
          if ((b & 0x80) == 0) break;
        }
        tick += value;
        pc = at;
      } else if (op == 0xF1) {
        if (pc + 2 > bytes.size()) break;
        tick += bytes[pc + 1];
        pc += 2;
      } else if (op >= 0x94 && op <= 0x9F) {
        const std::uint8_t type = bytes[pc + 1];
        const std::uint8_t mode = op & 0xFC;
        const std::size_t valueSize = mode == 0x9C ? 2 : 1;
        if (pc + 2 + valueSize > bytes.size()) break;
        std::int32_t value = 0;
        if (mode == 0x94) value = bytes[pc + 2];
        else if (mode == 0x98) value = static_cast<std::int8_t>(bytes[pc + 2]);
        else if (mode == 0x9C) value = static_cast<std::int16_t>(be16(bytes, pc + 2));
        std::uint32_t duration = 0;
        if ((op & 0x03) == 0x02) duration = bytes[pc + 2 + valueSize];
        else if ((op & 0x03) == 0x03) duration = be16(bytes, pc + 2 + valueSize);
        const float normalized = mode == 0x9C ? static_cast<float>(value) / 32767.0F
                                              : static_cast<float>(static_cast<std::int8_t>(value)) / 127.0F;
        JaiSeqControl control;
        control.tick = tick;
        control.type = type;
        control.value = normalized;
        control.durationTicks = duration;
        track.controls.push_back(control);
        pc += 2 + valueSize + ((op & 0x03) == 0x02 ? 1 : ((op & 0x03) == 0x03 ? 2 : 0));
      } else if (op == 0xA4 || op == 0xAC) {
        if (pc + (op == 0xAC ? 4 : 3) > bytes.size()) break;
        const std::uint8_t type = bytes[pc + 1];
        const std::uint16_t value = op == 0xAC ? be16(bytes, pc + 2) : bytes[pc + 2];
        if (type == 0x20) bank = value;
        else if (type == 0x21) program = value;
        pc += op == 0xAC ? 4 : 3;
      } else if (op == 0xC1) {
        if (pc + 5 > bytes.size()) break;
        const std::uint8_t trackId = bytes[pc + 1];
        const std::uint32_t offset = be24(bytes, pc + 2);
        if (queue.size() < kMaxTracks && offset < bytes.size()) queue.push_back({trackId, offset});
        pc += 5;
      } else if (op == 0xC3) {
        if (pc + 4 > bytes.size() || callstack.size() >= kMaxCallDepth) break;
        callstack.push_back(pc + 4);
        pc = be24(bytes, pc + 1);
      } else if (op == 0xC4) {
        if (pc + 5 > bytes.size() || callstack.size() >= kMaxCallDepth) break;
        callstack.push_back(pc + 5);
        pc = be24(bytes, pc + 2);
      } else if (op == 0xC5 || op == 0xC6) {
        if (callstack.empty()) break;
        pc = callstack.back();
        callstack.pop_back();
      } else if (op == 0xC7 || op == 0xC8) {
        const std::uint32_t target = op == 0xC7 ? (pc + 4 <= bytes.size() ? be24(bytes, pc + 1) : 0)
                                                : (pc + 5 <= bytes.size() ? be24(bytes, pc + 2) : 0);
        if (target >= bytes.size() || target <= pc || jumpTargets.count(target) != 0) {
          stopped = true;
          break;
        }
        jumpTargets.insert(target);
        pc = target;
      } else if (op == 0xCB || op == 0xCC || op == 0xE6 || op == 0xE7) {
        if (pc + 3 > bytes.size()) break;
        pc += 3;
      } else if (op == 0xF4) {
        if (pc + 2 > bytes.size()) break;
        pc += 2;
      } else if (op == 0xFD) {
        if (pc + 3 > bytes.size()) break;
        sequence.tempo = be16(bytes, pc + 1);
        pc += 3;
      } else if (op == 0xFE) {
        if (pc + 3 > bytes.size()) break;
        sequence.timebase = be16(bytes, pc + 1);
        pc += 3;
      } else if (op == 0xFF) {
        break;
      } else {
        sequence.report.push_back("track " + std::to_string(id) + ": unknown opcode " + std::to_string(op) + " at " +
                                  std::to_string(pc));
        break;
      }
    }
    closeVoices(track, active, tick);
    track.endTick = tick;
    track.bank = bank;
    track.program = program;
    if (stopped || steps >= maxSteps) {
      sequence.report.push_back("track " + std::to_string(id) + " stopped at a loop/step limit (pc " +
                                std::to_string(pc) + ", tick " + std::to_string(tick) + ")");
    }
    sequence.tracks.push_back(std::move(track));
  }
};

}  // namespace

Result<JaiSequence> parseJaiSequence(std::span<const std::uint8_t> bytes, std::size_t maxSteps) {
  if (bytes.empty()) return {.error = Error{.code = Code::TooSmall, .detail = "JAI sequence is empty"}};
  JaiSequence sequence;
  std::vector<QueueEntry> queue;
  Walker walker{bytes, sequence, queue, 0, maxSteps};
  // The root track is pc 0; the tracks it opens run from tick 0.
  walker.walkTrack(255, 0, 0);
  std::size_t next = 0;
  std::size_t trackCount = 1;
  while (next < queue.size() && trackCount < kMaxTracks) {
    const QueueEntry entry = queue[next++];
    walker.walkTrack(entry.id, entry.pc, 0);
    ++trackCount;
  }
  std::uint32_t length = 0;
  std::size_t notes = 0;
  for (const auto& track : sequence.tracks) {
    length = std::max(length, track.endTick);
    notes += track.notes.size();
  }
  sequence.lengthTicks = length;
  sequence.report.push_back("JAI sequence: tempo " + std::to_string(sequence.tempo) + ", timebase " +
                            std::to_string(sequence.timebase) + ", " + std::to_string(sequence.tracks.size()) +
                            " track(s), " + std::to_string(notes) + " note(s), " + std::to_string(length) +
                            " tick(s)");
  return {.value = std::move(sequence)};
}

}  // namespace akseq::codec::gc
