// Akao Sequencer — Nintendo Wii JAudio2 RSEQ decoder: implementation.
//
// See rseq.h for the measured container layout, the measured command table and the oracle result. This
// file only records HOW the walk is performed, because the walk is the part that can be wrong:
//
//  * A track is SIMULATED: `0x8A call` pushes the return address, `0xFD return` pops it, and a
//    subroutine therefore contributes its notes once per call with the tick it was called at. Static
//    reachability (walk every byte once) would flatten the repeated phrases and is not what the SMF
//    oracle contains.
//  * A back-edge — `0x89` whose operand is at or before the jump's own payload offset — ends that
//    track's pass. The corpus's SMFs hold exactly one intro plus one loop pass, and every track of a
//    document reaches its back-edge on the same tick, so the first back-edge is the loop end.
//  * Notes do NOT advance the clock; only `0x80 rest` does. That is the single most load-bearing
//    measured fact in this file: the oracle's note-on ticks are reproduced exactly because of it
//    (33,071/33,845 notes on (tick, pitch, velocity, gate), 100/110 songs identical as note sets).
//  * The parameter commands are decoded at their measured width and recorded, never interpreted.

#include "akseq/codec/wii/rseq.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace akseq::codec::wii {
namespace {

// Operand encodings the fixed table cannot express.
constexpr std::uint8_t kVariableOperands = 0xFE;  // note / rest: a VLQ follows
constexpr std::uint8_t kUnobserved = 0xFF;

constexpr std::uint8_t kOpRest = 0x80;
constexpr std::uint8_t kOpProgram = 0x81;
constexpr std::uint8_t kOpOpenTrack = 0x88;
constexpr std::uint8_t kOpJump = 0x89;
constexpr std::uint8_t kOpCall = 0x8A;
constexpr std::uint8_t kOpTimebase = 0xB0;
constexpr std::uint8_t kOpTempo = 0xE1;
constexpr std::uint8_t kOpReturn = 0xFD;
constexpr std::uint8_t kOpFin = 0xFF;

[[nodiscard]] std::uint16_t readBe16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[at]) << 8) | data[at + 1]);
}

[[nodiscard]] std::uint32_t readBe24(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 16) | (static_cast<std::uint32_t>(data[at + 1]) << 8) |
         static_cast<std::uint32_t>(data[at + 2]);
}

[[nodiscard]] std::uint32_t readBe32(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 24) | (static_cast<std::uint32_t>(data[at + 1]) << 16) |
         (static_cast<std::uint32_t>(data[at + 2]) << 8) | static_cast<std::uint32_t>(data[at + 3]);
}

// The family's VLQ: big-endian 7-bit groups, high bit set on every byte but the last. `83 00` is 384.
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

[[nodiscard]] int popcount16(std::uint16_t value) noexcept {
  int count = 0;
  for (int bit = 0; bit < 16; ++bit) {
    if ((value & static_cast<std::uint16_t>(1u << bit)) != 0) ++count;
  }
  return count;
}

[[nodiscard]] std::string hexByte(std::uint8_t byte) {
  constexpr char digits[] = "0123456789ABCDEF";
  std::string out = "0x";
  out.push_back(digits[(byte >> 4) & 0xFu]);
  out.push_back(digits[byte & 0xFu]);
  return out;
}

struct TrackStart {
  std::uint8_t id = 0;
  std::uint32_t offset = 0;  // payload-relative
  std::uint64_t tick = 0;    // the tick the track starts at (0 from the preamble, the open's tick mid-stream)
};

class Decoder {
 public:
  Decoder(std::span<const std::uint8_t> file, const RseqOptions& options) : file_(file), options_(options) {}

  [[nodiscard]] bool run() {
    if (file_.size() < 0x10) {
      return fail(Code::TooSmall, "RSEQ body is shorter than the 0x10-byte header", 0);
    }
    if (std::memcmp(file_.data(), "RSEQ", 4) != 0) {
      return fail(Code::BadSignature, "RSEQ body does not start with \"RSEQ\"", 0);
    }
    if (readBe16(file_, 0x04) != kRseqBom) {
      return fail(Code::CorruptHeader, "RSEQ byte-order mark is not 0xFEFF", 0x04);
    }
    const std::uint16_t version = readBe16(file_, 0x06);
    if ((version >> 8) != 1) {
      return fail(Code::UnsupportedVersion, "RSEQ major version " + hexByte(static_cast<std::uint8_t>(version >> 8)) +
                                                " is not the measured version 1", 0x06);
    }
    sequence_.version = version;
    const std::uint32_t declared = readBe32(file_, 0x08);
    if (declared != file_.size()) {
      return fail(Code::CorruptHeader,
                  "RSEQ declares " + std::to_string(declared) + " bytes but the body is " +
                      std::to_string(file_.size()) + " bytes",
                  0x08);
    }
    const std::uint16_t headerSize = readBe16(file_, 0x0C);
    const std::uint16_t sectionCount = readBe16(file_, 0x0E);
    if (headerSize < 0x10 || headerSize > file_.size()) {
      return fail(Code::CorruptHeader, "RSEQ header size " + std::to_string(headerSize) + " is outside the body", 0x0C);
    }
    // The section table lives at 0x10 and must fit inside the declared header.
    if (static_cast<std::size_t>(0x10) + 8u * sectionCount > headerSize) {
      return fail(Code::CorruptHeader,
                  "RSEQ section table (" + std::to_string(sectionCount) + " entries) does not fit the header", 0x0E);
    }
    const std::size_t table = 0x10;
    std::span<const std::uint8_t> data;
    std::span<const std::uint8_t> labl;
    for (std::uint16_t i = 0; i < sectionCount; ++i) {
      const std::size_t at = table + 8u * i;
      const std::uint32_t offset = readBe32(file_, at);
      const std::uint32_t size = readBe32(file_, at + 4);
      // An all-zero entry is a placeholder some tools leave behind; anything else must be inside the body.
      if (offset == 0 && size == 0) continue;
      if (offset < 0x10 || static_cast<std::uint64_t>(offset) + size > file_.size() || size < 8) {
        return fail(Code::CorruptHeader, "RSEQ section " + std::to_string(i) + " is outside the body", at);
      }
      const auto section = file_.subspan(offset, size);
      if (std::memcmp(section.data(), "DATA", 4) == 0 && data.empty()) {
        data = section;
      } else if (std::memcmp(section.data(), "LABL", 4) == 0 && labl.empty()) {
        labl = section;
      }
    }
    if (data.empty()) return fail(Code::CorruptHeader, "RSEQ has no DATA section", 0x10);
    if (!parseData(data)) return false;
    if (!labl.empty() && !parseLabels(labl)) return false;
    return walk();
  }

  [[nodiscard]] Error error() const { return error_; }
  [[nodiscard]] RseqSequence take() { return std::move(sequence_); }

 private:
  [[nodiscard]] bool fail(Code code, std::string detail, std::size_t offset) {
    error_ = Error{.code = code, .detail = std::move(detail), .offset = offset};
    return false;
  }

  [[nodiscard]] bool parseData(std::span<const std::uint8_t> data) {
    if (data.size() < 12) return fail(Code::CorruptHeader, "RSEQ DATA section is shorter than its header", 0);
    const std::uint32_t size = readBe32(data, 4);
    if (size > data.size() || size < 12) {
      return fail(Code::CorruptHeader, "RSEQ DATA section size does not agree with its section entry", 4);
    }
    const std::uint32_t dataOffset = readBe32(data, 8);
    if (dataOffset < 12 || dataOffset > size) {
      return fail(Code::CorruptHeader, "RSEQ DATA dataOffset is outside the chunk", 8);
    }
    payload_ = file_.subspan(static_cast<std::size_t>(data.data() - file_.data()) + dataOffset, size - dataOffset);
    if (payload_.empty()) return fail(Code::CorruptHeader, "RSEQ DATA payload is empty", 12);
    sequence_.payloadOffset = static_cast<std::uint32_t>(payload_.data() - file_.data());
    sequence_.payloadSize = static_cast<std::uint32_t>(payload_.size());
    return true;
  }

  [[nodiscard]] bool parseLabels(std::span<const std::uint8_t> labl) {
    if (labl.size() < 12) return fail(Code::CorruptHeader, "RSEQ LABL section is shorter than its header", 0);
    const std::uint32_t count = readBe32(labl, 8);
    if (12u + 4ull * count > labl.size()) {
      return fail(Code::CorruptHeader, "RSEQ LABL offset table does not fit the section", 8);
    }
    sequence_.labels.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      // Measured convention: the stored offsets are relative to the LABL section start + 8.
      const std::size_t entry = 8u + readBe32(labl, 12u + 4u * i);
      if (entry + 8 > labl.size()) {
        return fail(Code::CorruptHeader, "RSEQ LABL entry is outside the section", entry);
      }
      const std::uint32_t streamOffset = readBe32(labl, entry);
      const std::uint32_t nameLength = readBe32(labl, entry + 4);
      if (entry + 8u + nameLength > labl.size()) {
        return fail(Code::CorruptHeader, "RSEQ LABL name is outside the section", entry + 4);
      }
      RseqLabel label;
      label.offset = streamOffset;
      label.name.assign(reinterpret_cast<const char*>(labl.data() + entry + 8), nameLength);
      sequence_.labels.push_back(std::move(label));
    }
    return true;
  }

  // The preamble: [0xFE trackMask] 0xB0 timebase (0x88 track u24)* — see rseq.h for the measurements.
  [[nodiscard]] bool parsePreamble() {
    std::size_t at = 0;
    std::uint16_t mask = 0x0001;
    if (payload_[at] == 0xFE) {
      if (at + 3 > payload_.size()) return fail(Code::CorruptHeader, "RSEQ track mask is truncated", at);
      mask = readBe16(payload_, at + 1);
      at += 3;
    }
    sequence_.trackMask = mask;
    if (at + 2 > payload_.size()) return fail(Code::CorruptHeader, "RSEQ preamble is truncated", at);
    // THREE MEASURED PREAMBLE FORMS: most documents start with `0xB0 timebase` (MM9 states 96 in every
    // document), but documents can start directly with the `0x88` track table or with track 0's stream and carry
    // no timebase command. MEASURED 2026-11-14 (docs/197 §197.14): the Wii Shop Channel BRSAR's music document is
    // one of those, and the user's own MIDI/SF2 conversion of that bank (WIPL_BGM_SHOP.mid) uses SMF division 48
    // with the same tick numbers and tempo 148; at 96 ticks per quarter our playback ran twice as fast as the
    // conversion and the user reported exactly that ("the speed is too fast"). SSEQ, the NDS ancestor of RSEQ,
    // defaults to 48 ticks per quarter, so the timebase-less form now takes that default instead of 96.
    constexpr std::uint8_t kDefaultTimebase = 48;
    if (payload_[at] == kOpTimebase) {
      sequence_.timebase = payload_[at + 1];
      if (sequence_.timebase == 0) return fail(Code::CorruptHeader, "RSEQ timebase is zero", at + 1);
      at += 2;
    } else if (payload_[at] == kOpOpenTrack) {
      sequence_.timebase = kDefaultTimebase;
    } else if ((mask & 1u) != 0) {
      // THE THIRD MEASURED FORM: no timebase and no track table; track 0's stream starts here.
      sequence_.timebase = kDefaultTimebase;
    } else {
      return fail(Code::CorruptHeader,
                  "RSEQ preamble does not start with the timebase command 0xB0 or an openTrack 0x88 (found " +
                      hexByte(payload_[at]) + ")",
                  at);
    }
    std::vector<TrackStart> table;
    while (at < payload_.size() && payload_[at] == kOpOpenTrack) {
      if (at + 5 > payload_.size()) return fail(Code::CorruptHeader, "RSEQ track table entry is truncated", at);
      TrackStart entry;
      entry.id = payload_[at + 1];
      entry.offset = readBe24(payload_, at + 2);
      entry.tick = 0;
      if (entry.id == 0 || entry.id >= 16 || (mask & static_cast<std::uint16_t>(1u << entry.id)) == 0) {
        return fail(Code::CorruptHeader,
                    "RSEQ track table names track " + std::to_string(entry.id) + " which the mask does not", at);
      }
      table.push_back(entry);
      at += 5;
    }
    if (popcount16(mask) != static_cast<int>(table.size()) + ((mask & 1u) != 0 ? 1 : 0)) {
      return fail(Code::CorruptHeader,
                  "RSEQ track mask popcount " + std::to_string(popcount16(mask)) + " does not match " +
                      std::to_string(table.size() + ((mask & 1u) != 0 ? 1 : 0)) + " tracks",
                  0);
    }
    // TRACK 0 IS OPTIONAL (FF4 Wii's timebase-less form opens every track from the table and gives the mask
    // no bit 0). When it is present, its stream starts where the table ends; the other tracks start at their
    // table offsets.
    if ((mask & 1u) != 0) {
      pending_.push_back(TrackStart{.id = 0, .offset = static_cast<std::uint32_t>(at), .tick = 0});
    }
    for (const TrackStart& entry : table) {
      if (entry.offset >= payload_.size()) {
        return fail(Code::TrackOutOfRange, "RSEQ track " + std::to_string(entry.id) + " starts outside the payload",
                    entry.offset);
      }
      pending_.push_back(entry);
    }
    return true;
  }

  [[nodiscard]] bool walk() {
    if (!parsePreamble()) return false;
    // A mid-stream 0x88 would open a track at the tick it ran; the corpus opens tracks only in the
    // preamble (201 entries, zero in-stream), so this worklist normally holds exactly the preamble's.
    for (std::size_t index = 0; index < pending_.size(); ++index) {
      const TrackStart start = pending_[index];
      if (!walkTrack(start)) return false;
    }
    finalise();
    return true;
  }

  [[nodiscard]] bool walkTrack(const TrackStart& start) {
    RseqTrack track;
    track.id = start.id;
    track.start = start.offset;
    std::size_t pc = start.offset;
    std::uint64_t tick = start.tick;
    std::uint64_t steps = 0;
    std::vector<std::size_t> stack;
    // The tick at which each payload offset was first executed, so a back-edge can name its loop start
    // in ticks. The payload is a few KiB, so a flat table is cheaper than a map.
    std::vector<std::uint64_t> firstTick(payload_.size(), kNoTick);
    bool ended = false;
    while (!ended) {
      if (++steps > options_.maxSteps) {
        return fail(Code::EventLimit, "RSEQ decode exceeded the step budget", pc);
      }
      if (pc >= payload_.size()) {
        return fail(Code::CorruptHeader, "RSEQ track stream ran past the payload", pc);
      }
      const std::uint8_t opcode = payload_[pc];
      ++sequence_.opcodeCounts[opcode];
      if (firstTick[pc] == kNoTick) firstTick[pc] = tick;
      if (tick > options_.maxTicks) {
        return fail(Code::EventLimit, "RSEQ tick clock exceeded the tick budget", pc);
      }
      if (opcode < 0x80) {
        if (pc + 2 > payload_.size()) {
          return fail(Code::CorruptHeader, "RSEQ note operands ran past the payload", pc);
        }
        RseqNote note;
        note.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu));
        note.offset = static_cast<std::uint32_t>(pc);
        note.track = start.id;
        note.pitch = opcode;
        note.velocity = payload_[pc + 1];
        std::size_t at = pc + 2;
        if (!readVlq(payload_, at, note.gateTicks)) {
          return fail(Code::CorruptHeader, "RSEQ note gate VLQ is truncated", pc + 2);
        }
        if (sequence_.notes.size() >= options_.maxNotes) {
          return fail(Code::EventLimit, "RSEQ document has too many notes", pc);
        }
        sequence_.notes.push_back(note);
        ++track.noteCount;
        pc = at;
        continue;
      }
      if (opcode == kOpRest) {
        std::uint32_t wait = 0;
        std::size_t at = pc + 1;
        if (!readVlq(payload_, at, wait)) {
          return fail(Code::CorruptHeader, "RSEQ rest VLQ is truncated", pc + 1);
        }
        // A rest may never be zero in the corpus, but a zero rest would not be an error either.
        tick += wait;
        pc = at;
        continue;
      }
      const std::uint8_t operands = operandCount(opcode);
      if (operands == kUnobserved) {
        return fail(Code::UnknownOpcode, "unobserved RSEQ command " + hexByte(opcode) + " on track " +
                                             std::to_string(start.id),
                    pc);
      }
      if (pc + 1u + operands > payload_.size()) {
        return fail(Code::CorruptHeader, "RSEQ command " + hexByte(opcode) + " operands ran past the payload", pc);
      }
      recordCommand(start.id, static_cast<std::uint32_t>(pc), opcode, tick);
      const std::size_t next = pc + 1u + operands;
      switch (opcode) {
        case kOpJump: {
          const std::uint32_t target = readBe24(payload_, pc + 1);
          // A back-edge ends the pass: it is the loop. Forward jumps are followed.
          if (target <= pc) {
            track.looped = true;
            track.loopEndOffset = static_cast<std::uint32_t>(pc);
            track.loopEndTick = tick;
            track.loopStartOffset = target;
            track.loopStartTick = target < payload_.size() && firstTick[target] != kNoTick ? firstTick[target] : 0;
            track.endOffset = static_cast<std::uint32_t>(pc);
            track.endTick = tick;
            ended = true;
            break;
          }
          if (target >= payload_.size()) {
            return fail(Code::TrackOutOfRange, "RSEQ jump target is outside the payload", pc);
          }
          pc = target;
          break;
        }
        case kOpCall: {
          const std::uint32_t target = readBe24(payload_, pc + 1);
          if (target >= payload_.size()) {
            return fail(Code::TrackOutOfRange, "RSEQ call target is outside the payload", pc);
          }
          if (stack.size() >= options_.maxCallDepth) {
            return fail(Code::EventLimit, "RSEQ call nesting exceeded the depth limit", pc);
          }
          stack.push_back(next);
          pc = target;
          break;
        }
        case kOpReturn: {
          if (stack.empty()) {
            return fail(Code::TrackOutOfRange, "RSEQ return with an empty call stack", pc);
          }
          pc = stack.back();
          stack.pop_back();
          break;
        }
        case kOpFin: {
          track.endOffset = static_cast<std::uint32_t>(pc);
          track.endTick = tick;
          ended = true;
          break;
        }
        case kOpProgram: {
          sequence_.programs.push_back(RseqProgram{.tick = static_cast<std::uint32_t>(tick),
                                                   .track = start.id,
                                                   .program = payload_[pc + 1]});
          pc = next;
          break;
        }
        case kOpTempo: {
          sequence_.tempos.push_back(RseqTempo{.tick = static_cast<std::uint32_t>(tick),
                                               .track = start.id,
                                               .bpm = readBe16(payload_, pc + 1)});
          pc = next;
          break;
        }
        case kOpTimebase: {
          pc = next;
          break;
        }
        case kOpOpenTrack: {
          // Not present in the 132-file corpus, but a mid-stream open is a track and is walked at the
          // tick the open ran. Decoding it beats silently skipping the command.
          TrackStart opened;
          opened.id = payload_[pc + 1];
          opened.offset = readBe24(payload_, pc + 2);
          opened.tick = tick;
          if (opened.offset >= payload_.size()) {
            return fail(Code::TrackOutOfRange, "RSEQ openTrack target is outside the payload", pc);
          }
          pending_.push_back(opened);
          pc = next;
          break;
        }
        default: {
          pc = next;  // a parameter command: width measured, role not established
          break;
        }
      }
    }
    sequence_.tracks.push_back(track);
    return true;
  }

  void recordCommand(std::uint8_t track, std::uint32_t offset, std::uint8_t opcode, std::uint64_t tick) {
    RseqCommand command;
    command.tick = static_cast<std::uint32_t>(std::min<std::uint64_t>(tick, 0xFFFFFFFFu));
    command.offset = offset;
    command.track = track;
    command.opcode = opcode;
    const std::uint8_t count = operandCount(opcode);
    command.operandCount = count == kVariableOperands || count == kUnobserved ? 0 : count;
    for (std::uint8_t i = 0; i < command.operandCount && i < command.operands.size(); ++i) {
      command.operands[i] = payload_[offset + 1u + i];
    }
    sequence_.commands.push_back(command);
  }

  void finalise() {
    for (const RseqTrack& track : sequence_.tracks) {
      if (!track.looped) continue;
      sequence_.hasLoop = true;
      sequence_.loopStartOffset = track.loopStartOffset;
      sequence_.loopEndOffset = track.loopEndOffset;
      sequence_.loopStartTick = track.loopStartTick;
      sequence_.loopEndTick = track.loopEndTick;
      break;  // track 0's loop is the sequence loop (every track's loop ends on the same tick here)
    }
    // The parameter family: decoded at its measured width, recorded, and named as not projected.
    struct Role {
      std::uint8_t opcode;
      const char* detail;
    };
    static constexpr Role kRoles[] = {
        {0xC0, "u8; 0x40 in every occurrence (centre-pan-shaped; role not established)"},
        {0xC1, "u8; 100 in 211 of 264 occurrences (volume-shaped; role not established)"},
        {0xC4, "u8; operand 0x00..0xFF, 1812 of 2177 followed by a rest (parameter/prefix; role not established)"},
        {0xC5, "u8; operands 2..24 (role not established)"},
        {0xC7, "u8; 0x00 in every occurrence (the BRSAR has a single RBNK, so a bank select would read 0 here; role not established)"},
        {0xCA, "u8; operands 0..127 (role not established)"},
        {0xD0, "ADSR attack (u8)"},
        {0xD1, "ADSR decay (u8)"},
        {0xD2, "ADSR sustain (u8)"},
        {0xD3, "ADSR release (u8)"},
        {0xD5, "u8; operands 0..127 (expression-shaped; role not established)"},
    };
    for (const Role& role : kRoles) {
      const std::uint32_t count = sequence_.opcodeCounts[role.opcode];
      if (count == 0) continue;
      RseqUnprojected entry;
      entry.opcode = role.opcode;
      entry.count = count;
      entry.detail = std::string(opcodeName(role.opcode)) + " x" + std::to_string(count) + ": " + role.detail;
      sequence_.notProjected.push_back(std::move(entry));
    }
  }

  static constexpr std::uint64_t kNoTick = ~0ull;

  std::span<const std::uint8_t> file_;
  const RseqOptions& options_;
  Error error_{};
  RseqSequence sequence_{};
  std::span<const std::uint8_t> payload_{};
  std::vector<TrackStart> pending_;
};

}  // namespace

std::uint8_t operandCount(std::uint8_t opcode) noexcept {
  switch (opcode) {
    case 0x81: return 1;  // program
    case 0x88: return 4;  // openTrack: track u8 + u24 payload offset
    case 0x89: return 3;  // jump u24
    case 0x8A: return 3;  // call u24
    case 0xB0: return 1;  // timebase (ticks per quarter note)
    case 0xC0: return 1;
    case 0xC1: return 1;
    case 0xC4: return 1;
    case 0xC5: return 1;
    case 0xC7: return 1;
    case 0xCA: return 1;
    case 0xA1: return 0;  // variable prefix: the next command follows (FF4 Wii); no operand of its own
    case 0xD0: return 1;  // ADSR attack
    case 0xD1: return 1;  // ADSR decay
    case 0xD2: return 1;  // ADSR sustain
    case 0xD3: return 1;  // ADSR release
    case 0xD4: return 0;  // loop-start marker (SSEQ/RSEQ: no operand; the loop end is 0xFC)
    case 0xD5: return 1;
    case 0xFC: return 0;  // loop end marker (FF4 Wii)
    case 0xE1: return 2;  // tempo u16 big-endian BPM
    case 0xF0: return 4;  // extended command: subcommand u8 + three argument bytes (BrawlLib MML_EX_COMMAND)
    case 0xFD: return 0;  // return
    case 0xFF: return 0;  // fin
    // THE 0xB0/0xC0/0xD0 FAMILIES ALL TAKE ONE u8, and the 0xE0 family two bytes (mrst's RSEQ reader:
    // status 0xB0/0xC0/0xD0 -> U8, 0xE0 -> S16). FF4 Wii's sequences use commands this decoder had not
    // listed (C6 priority, D0-D3 ADSR, ...); treating the whole measured family uniformly lets the FF4 set
    // decode instead of failing at its first unlisted parameter command.
    case 0x80: return kVariableOperands;  // rest: a tick VLQ follows
    default:
      if (opcode >= 0xB0 && opcode <= 0xDF) return 1;
      if (opcode >= 0xE0 && opcode <= 0xEF) return 2;
      return opcode < 0x80 ? kVariableOperands : kUnobserved;
  }
}

std::string_view opcodeName(std::uint8_t opcode) noexcept {
  if (opcode < 0x80) return "note";
  switch (opcode) {
    case 0x80: return "rest";
    case 0x81: return "program";
    case 0x88: return "openTrack";
    case 0x89: return "jump";
    case 0x8A: return "call";
    case 0xB0: return "timebase";
    case 0xC0: return "param-C0";
    case 0xC1: return "param-C1";
    case 0xC4: return "param-C4";
    case 0xC5: return "param-C5";
    case 0xC7: return "param-C7";
    case 0xCA: return "param-CA";
    case 0xA1: return "variable";
    case 0xD0: return "attack";
    case 0xD1: return "decay";
    case 0xD2: return "sustain";
    case 0xD3: return "release";
    case 0xD4: return "loopStart";
    case 0xD5: return "param-D5";
    case 0xFC: return "loopEnd";
    case 0xE1: return "tempo";
    case 0xF0: return "extended";
    case 0xFD: return "return";
    case 0xFF: return "fin";
    default: return "unknown";
  }
}

Result<RseqSequence> decodeRseq(std::span<const std::uint8_t> bytes, const RseqOptions& options) {
  Decoder decoder(bytes, options);
  if (!decoder.run()) {
    return {.error = decoder.error()};
  }
  return {.value = decoder.take()};
}

}  // namespace akseq::codec::wii
