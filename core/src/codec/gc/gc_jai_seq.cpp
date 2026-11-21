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
  std::int32_t parentTranspose = 0;
};

struct Walker {
  std::span<const std::uint8_t> bytes;
  JaiSequence& sequence;
  std::vector<QueueEntry>& queue;
  std::size_t steps = 0;
  std::size_t maxSteps = 4000000;
  JaiSeqDialect dialect = JaiSeqDialect::V1;

  void closeVoices(JaiSeqTrack& track, std::array<std::optional<std::size_t>, 7>& active, std::uint32_t tick) {
    for (auto& slot : active) {
      if (!slot.has_value()) continue;
      JaiSeqNote& note = track.notes[*slot];
      if (note.durationTicks == 0) note.durationTicks = std::max<std::uint32_t>(1, tick - note.startTick);
      slot.reset();
    }
  }

  void walkTrack(std::uint8_t id, std::uint32_t startPc, std::uint32_t startTick, std::int32_t parentTranspose = 0) {
    JaiSeqTrack track;
    track.id = id;
    std::uint32_t pc = startPc;
    std::uint32_t tick = startTick;
    std::uint16_t bank = 0;
    std::uint16_t program = 0;
    std::int32_t transpose = 0;
    std::array<std::optional<std::size_t>, 7> active{};
    std::vector<std::uint32_t> callstack;
    std::set<std::uint32_t> jumpTargets;
    bool stopped = false;
    while (pc < bytes.size() && steps < maxSteps) {
      ++steps;
      const std::uint8_t op = bytes[pc];
      // JAudio2 (v2) COMMAND SET. The table is the Galaxy modding wiki's measured JASSeqParser list (docs/194
      // §194.23); every length below is that table's operand list. A command the table marks and this walk does not
      // yet carry stops the track and is NAMED, never skipped by guesswork: a wrong operand length desynchronises
      // every following byte, which is how a parser "succeeds" with zero notes.
      if (dialect == JaiSeqDialect::V2) {
        if (op < 0x80) {
          if (pc + 3 > bytes.size()) {
            sequence.report.push_back("track " + std::to_string(id) + " note past EOF");
            break;
          }
          const std::uint8_t voice = bytes[pc + 1];
          const std::uint8_t velocity = bytes[pc + 2];
          std::size_t length = 3;
          std::uint32_t gateTicks = 0;
          bool gateUntilOff = false;
          if ((voice & 0x07) == 0 && voice != 0) {
            // A MIDI GATE note carries its own wait: 7 bits per byte, high bit = another byte follows.
            std::uint32_t wait = 0;
            std::size_t at = pc + 3;
            while (at < bytes.size() && at - (pc + 3) < 4) {
              const std::uint8_t b = bytes[at++];
              wait = (wait << 7) | (b & 0x7F);
              if ((b & 0x80) == 0) break;
            }
            length = at - pc;
            if (wait == 0) gateUntilOff = true; else gateTicks = wait;
            tick += gateTicks;
          }
          // A GATE NOTE states its voice with the low three bits clear (0x08 = voice 1, 0x10 = voice 2): the
          // voice index is the byte shifted down three, not the byte itself (measured against the wiki table).
          const std::uint8_t channel = (voice & 0x07) == 0 ? static_cast<std::uint8_t>(voice >> 3) : voice;
          if (channel >= 1 && channel <= 7) {
            JaiSeqNote note;
            note.startTick = tick - gateTicks;
            note.pitch = static_cast<std::uint8_t>(
                std::clamp<std::int32_t>(static_cast<std::int32_t>(op) + parentTranspose + transpose, 0, 127));
            note.velocity = velocity;
            note.bank = bank;
            note.program = program;
            note.voice = channel;
            if (gateUntilOff || gateTicks == 0) {
              // The length is the NEXT note-off's tick, or the next note on the same voice: closed below.
            } else {
              note.durationTicks = gateTicks;
            }
            track.notes.push_back(note);
            if (active[channel - 1].has_value()) {
              JaiSeqNote& previous = track.notes[*active[voice - 1]];
              if (previous.durationTicks == 0) {
                previous.durationTicks = std::max<std::uint32_t>(1, note.startTick - previous.startTick);
              }
            }
            active[channel - 1] = track.notes.size() - 1;
          }
          pc += length;
        } else if (op == 0x80) {
          pc += 1;  // cmdWaitByte: the table says it does nothing
        } else if (op >= 0x81 && op <= 0x87) {
          const std::uint8_t voice = op & 0x07;
          if (voice >= 1 && voice <= 7 && active[voice - 1].has_value()) {
            JaiSeqNote& note = track.notes[*active[voice - 1]];
            if (note.durationTicks == 0) note.durationTicks = std::max<std::uint32_t>(1, tick - note.startTick);
            active[voice - 1].reset();
          }
          pc += 1;
        } else if (op >= 0x90 && op <= 0x9F) {
          // parseRegCommand: {regBits} {targetOp} {params[(op&7)+1]}
          const std::size_t params = static_cast<std::size_t>(op & 0x07) + 1;
          pc += 3 + params;
        } else if (op >= 0xA0 && op <= 0xAF) {
          pc += 1;  // NULL
        } else if (op == 0xB8) {
          // cmdParamE {target} {param}: target 0 volume (0..127), 2 reverb, 3 pan.
          if (pc + 3 > bytes.size()) break;
          const std::uint8_t target = bytes[pc + 1];
          const std::uint8_t value = bytes[pc + 2];
          if (target == 0 || target == 2 || target == 3) {
            JaiSeqControl control;
            control.tick = tick;
            control.param = target == 0 ? 0 : (target == 2 ? 2 : 3);
            control.value = static_cast<float>(value & 0x7F) / 127.0F;
            track.controls.push_back(control);
          }
          pc += 3;
        } else if (op == 0xB9) {
          pc += 4;  // cmdParamI {target} {param16}
        } else if (op == 0xBA) {
          pc += 5;  // cmdParamEI {target} {param} {fade16}
        } else if (op == 0xBB) {
          pc += 6;  // cmdParamII {target} {param16} {fade16}
        } else if (op == 0xC1) {
          if (pc + 5 > bytes.size()) break;
          const std::uint8_t trackId = bytes[pc + 1];
          const std::uint32_t offset = be24(bytes, pc + 2);
          if (queue.size() < kMaxTracks && offset < bytes.size()) {
            queue.push_back({trackId, offset, parentTranspose + transpose});
          }
          pc += 5;
        } else if (op == 0xC2) {
          pc += 1;  // cmdCloseTrack
        } else if (op == 0xC3) {
          if (pc + 4 > bytes.size() || callstack.size() >= kMaxCallDepth) break;
          callstack.push_back(pc + 4);
          pc = be24(bytes, pc + 1);
        } else if (op == 0xC5 || op == 0xC6) {
          if (callstack.empty()) break;
          pc = callstack.back();
          callstack.pop_back();
        } else if (op == 0xC7) {
          if (pc + 4 > bytes.size()) break;
          const std::uint32_t target = be24(bytes, pc + 1);
          if (target >= bytes.size() || target <= pc || jumpTargets.count(target) != 0) {
            stopped = true;
            break;
          }
          jumpTargets.insert(target);
          pc = target;
        } else if (op == 0xD0 || op == 0xD1) {
          pc += 3;  // port read/write {a} {b}
        } else if (op == 0xD8) {
          // cmdRegLoad {setting} {unknown} {variable}: setting 0x62 sets the PPQN.
          if (pc + 4 > bytes.size()) break;
          if (bytes[pc + 1] == 0x62) sequence.timebase = bytes[pc + 3];
          pc += 4;
        } else if (op == 0xE0) {
          // cmdTempo {unknown} {bpm}
          if (pc + 3 > bytes.size()) break;
          const std::uint16_t bpm = bytes[pc + 2];
          if (sequence.tempo == 0) sequence.tempo = bpm;
          if (bpm != 0) sequence.tempoMap.push_back({.tick = tick, .bpm = bpm});
          pc += 3;
        } else if (op == 0xE1) {
          // cmdBankPrg {bank} {program}
          if (pc + 3 > bytes.size()) break;
          bank = bytes[pc + 1];
          program = bytes[pc + 2];
          pc += 3;
        } else if (op == 0xE2) {
          if (pc + 2 > bytes.size()) break;
          bank = bytes[pc + 1];
          pc += 2;
        } else if (op == 0xE3) {
          if (pc + 2 > bytes.size()) break;
          program = bytes[pc + 1];
          pc += 2;
        } else if (op == 0xE9) {
          pc += 11;  // cmdSimpleADSR: attack/sustain/decay/amplitude/release, 16 bits each
        } else if (op == 0xEA) {
          pc += 4;  // cmdBusConnect {a} {b} {c}
        } else if (op == 0xEB) {
          pc += 2;  // cmdIIRCutOff {cutoff}
        } else if (op == 0xEC) {
          pc += 9;  // cmdIIRSet {p1..p4} 16 bits each
        } else if (op == 0xED) {
          pc += 4;  // cmdFIRSet {pointer24}
        } else if (op == 0xF0) {
          // cmdWait {waitTime[n]}: 7 bits per byte, high bit = another byte follows.
          std::uint32_t wait = 0;
          std::size_t at = pc + 1;
          std::size_t used = 0;
          while (at < bytes.size() && used < 4) {
            const std::uint8_t b = bytes[at++];
            wait = (wait << 7) | (b & 0x7F);
            ++used;
            if ((b & 0x80) == 0) break;
          }
          tick += wait;
          pc = at;
        } else if (op == 0xFF) {
          break;
        } else {
          sequence.report.push_back("track " + std::to_string(id) + ": unknown JAudio2 opcode " +
                                    std::to_string(op) + " at " + std::to_string(pc));
          break;
        }
        continue;
      }
      if (op < 0x80) {
        if (pc + 3 > bytes.size()) { sequence.report.push_back("track " + std::to_string(id) + " note past EOF"); break; }
        const std::uint8_t voice = bytes[pc + 1];
        const std::uint8_t velocity = bytes[pc + 2];
        if (voice < 1 || voice > 7) { pc += 3; continue; }
        JaiSeqNote note;
        note.startTick = tick;
        note.pitch = static_cast<std::uint8_t>(
            std::clamp<std::int32_t>(static_cast<std::int32_t>(op) + parentTranspose + transpose, 0, 127));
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
        // writeTimeParam: [param idx] [value] [duration]. See gc_jai_seq.h for the parameter table and the value
        // forms; the engine normalizes by /32768 whatever the width, and a duration turns the write into a ramp.
        const std::uint8_t param = bytes[pc + 1];
        const std::uint8_t valueForm = op & 0x0C;   // 0x04 u8, 0x08 s16-from-8, 0x0C s16
        const std::uint8_t durationForm = op & 0x03;  // 0x00 immediate, 0x01 register, 0x02 u8, 0x03 u16
        const std::size_t valueSize = valueForm == 0x0C ? 2 : 1;
        const std::size_t durationSize = durationForm == 0x03 ? 2 : (durationForm == 0x00 ? 0 : 1);
        if (pc + 2 + valueSize + durationSize > bytes.size()) break;
        std::int32_t value = 0;
        if (valueForm == 0x04) {
          value = bytes[pc + 2];
        } else if (valueForm == 0x08) {
          const std::uint8_t byte = bytes[pc + 2];
          value = (byte & 0x80) != 0 ? (byte << 8) : ((byte << 8) | (byte << 1));
        } else {
          value = static_cast<std::int16_t>(be16(bytes, pc + 2));
        }
        std::uint32_t duration = 0;
        if (durationForm == 0x02) duration = bytes[pc + 2 + valueSize];
        else if (durationForm == 0x03) duration = be16(bytes, pc + 2 + valueSize);
        else if (durationForm == 0x01) duration = 0;  // the corpus uses no register-form duration
        JaiSeqControl control;
        control.tick = tick;
        control.param = param;
        control.value = static_cast<float>(value) / 32768.0F;
        control.durationTicks = duration;
        track.controls.push_back(control);
        pc += 2 + valueSize + durationSize;
      } else if (op == 0xA4 || op == 0xAC) {
        if (pc + (op == 0xAC ? 4 : 3) > bytes.size()) break;
        const std::uint8_t reg = bytes[pc + 1];
        const std::uint16_t value = op == 0xAC ? be16(bytes, pc + 2) : bytes[pc + 2];
        if (reg == 0x20) bank = value;
        else if (reg == 0x21) program = value;
        // Every write is carried, including bank/program: the projection needs register 7 (bend sense) and the
        // report counts the rest (docs/194 §194.18).
        track.registers.push_back({.tick = tick, .reg = reg, .value = value});
        pc += op == 0xAC ? 4 : 3;
      } else if (op == 0xC1) {
        if (pc + 5 > bytes.size()) break;
        const std::uint8_t trackId = bytes[pc + 1];
        const std::uint32_t offset = be24(bytes, pc + 2);
        if (queue.size() < kMaxTracks && offset < bytes.size()) {
            queue.push_back({trackId, offset, parentTranspose + transpose});
          }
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
        const std::uint16_t bpm = be16(bytes, pc + 1);
        if (sequence.tempo == 0) sequence.tempo = bpm;
        if (bpm != 0) sequence.tempoMap.push_back({.tick = tick, .bpm = bpm});
        pc += 3;
      } else if (op == 0xFE) {
        if (pc + 3 > bytes.size()) break;
        sequence.timebase = be16(bytes, pc + 1);
        pc += 3;
      } else if (op == 0xFF) {
        break;
      } else if (op == 0xA5 || op == 0xD2) {
        // MEASURED OPERAND LENGTH ONLY (2026-11-20, docs/194 §194.24). Luigi's Mansion's 81 cues use seven opcodes the
        // Sunshine-derived table never had; their operand lengths were recovered from the corpus itself - the only
        // assignment under which all 672 tracks walk cleanly to their final 0xFF with no unknown opcode left, a jump
        // from 630 clean tracks and 34,950 notes to 672 and 37,685. What each one DOES is not measured, so it is
        // carried and named, never invented: the walk treats it as a no-op with its measured operands.
        if (pc + 2 > bytes.size()) break;
        pc += 2;
      } else if (op == 0xAD || op == 0xD6) {
        pc += 1;  // measured: no operands (0xAD in 8 tracks, 0xD6 in 62)
      } else if (op == 0xD9) {
        // TRANSPOSE (2026-11-21; the command table in docs/194 §194.25 puts Transpose at 0xC0+25 with ONE argument).
        // It was carried with the earlier "two operands" guess, so a transposed track neither transposed nor kept the
        // walk aligned: a shifted drum track selects different kit pieces - the "drum kit pitches seem off" report -
        // and a melodic track plays at the wrong pitch.
        if (pc + 2 > bytes.size()) break;
        transpose = static_cast<std::int8_t>(bytes[pc + 1]);
        pc += 2;
      } else if (op == 0xDD || op == 0xDF) {
        if (pc + 3 > bytes.size()) break;
        pc += 3;  // carried, not interpreted (BusConnect / SetInterrupt operands)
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

// THE EARLIER JAS DIALECT (Luigi's Mansion; docs/194 §194.25). The decompilation (SomeJakeGuy/lm-decomp,
// libs/jaudio/src/jaudio/jammain_2.c, the "Jam_SeqmainNote" dispatcher) shows a command set that is NOT the
// Sunshine/Wind Waker one this file was written from, and the difference is exactly what made every Luigi's Mansion
// cue play on the wrong instruments: the bank/program writes are not `A4 <reg> <value>`, the note command carries a
// flags byte and possibly a duration, and the register writes have variable operand formats. The dispatch:
//   op < 0x80            note <flags:u8> <velocity:u8> [<gate:u8> <duration:n>]
//                        flags bit7 = key from a register, bits 6/5 note mode, bits 4/3 duration byte count,
//                        bits 2..0 voice; voice 0 = the extended form that carries gate + duration, and the
//                        carried duration IS the wait (the note consumes that many ticks).
//   (op & 0xF0) == 0x80  voice 0 = wait (1 byte, or 2 for voice 8); 1..7 = note off; 9..0xF = release then off
//   (op & 0xF0) == 0x90  timed parameter: <index:u8> + value by bits 3..2 + duration by bits 1..0
//   (op & 0xF0) == 0xA0  register parameter: value format from bits 3..2 (with 9/A/ B forms), then the register
//                        index byte; register 0x20 = bank, 0x21 = program, 6 = both, exactly as the decomp's
//                        Jam_WriteRegParam switch does it.
//   (op & 0xF0) == 0xB0  register command: <cmd:u8> [<argument mask:u8>] then cmd's own arguments, masked ones
//                        read from registers.
//   op >= 0xC0           the command table below (opcode - 0xC0): each argument is 1, 2 or 3 bytes or a register.
struct EarlyWalker {
  std::span<const std::uint8_t> bytes;
  JaiSequence& sequence;
  std::vector<QueueEntry>& queue;
  std::size_t steps = 0;
  std::size_t maxSteps = 4000000;
  std::size_t unknownOpcodes = 0;

  // Arglist[op - 0xC0] from the decompilation: 2 bits per argument - 0 = 1 byte, 1 = 2 bytes, 2 = 3 bytes,
  // 3 = register read. 0xC1 open track, 0xC3 call, 0xC7 jump, 0xD9 transpose, 0xFD tempo, 0xFE timebase.
  static constexpr std::uint16_t kArgTypes[64] = {
      0x0000, 0x0008, 0x0008, 0x0002, 0x0000, 0x0000, 0x0000, 0x0002, 0x0000, 0x0001, 0x0000, 0x0000,
      0x000c, 0x0000, 0x0000, 0x0003, 0x0005, 0x000c, 0x000c, 0x000f, 0x0000, 0x0000, 0x0000, 0x0008,
      0x0155, 0x0000, 0x0000, 0x0000, 0x0001, 0x0004, 0x0000, 0x0008, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0004, 0x0000, 0x0000, 0x0001, 0x0000, 0x0000, 0x0002, 0x0000, 0x0055, 0x0002, 0x0002, 0x0000,
      0x0000, 0x0000, 0x0028, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000,
      0x0000, 0x0001, 0x0001, 0x0000};

  bool readBytes(std::uint32_t& pc, std::uint32_t& out, int count) {
    if (pc + static_cast<std::uint32_t>(count) > bytes.size()) return false;
    out = 0;
    for (int i = 0; i < count; ++i) out = (out << 8) | bytes[pc + i];
    pc += static_cast<std::uint32_t>(count);
    return true;
  }

  bool readArgs(std::uint32_t& pc, std::uint16_t types, int count, std::uint32_t* args) {
    for (int i = 0; i < count; ++i) {
      const int type = types & 0x03;
      types >>= 2;
      const int width = type == 0 ? 1 : (type == 1 ? 2 : (type == 2 ? 3 : 1));
      if (!readBytes(pc, args[i], width)) return false;
    }
    return true;
  }

  void walkTrack(std::uint8_t id, std::uint32_t startPc, std::int32_t parentTranspose) {
    JaiSeqTrack track;
    track.id = id;
    std::uint32_t pc = startPc;
    std::uint32_t tick = 0;
    std::uint16_t bank = 0;
    std::uint16_t program = 0;
    std::int32_t transpose = 0;
    std::array<std::optional<std::size_t>, 7> active{};
    std::vector<std::uint32_t> callstack;
    std::vector<std::pair<std::uint32_t, int>> loops;
    std::set<std::uint32_t> jumpTargets;
    std::uint8_t regs[16] = {};
    bool stopped = false;
    while (pc < bytes.size() && steps < maxSteps) {
      ++steps;
      const std::uint8_t op = bytes[pc];
      ++pc;  // the operand reads below start after the opcode byte
      const std::int32_t finalTranspose = parentTranspose + transpose;
      if (op < 0x80) {
        std::uint32_t next = 0;
        if (!readBytes(pc, next, 1)) break;  // flags
        const std::uint8_t flags = static_cast<std::uint8_t>(next);
        std::uint32_t keyValue = op;
        if ((flags & 0x80) != 0) keyValue = regs[keyValue & 0x0F];
        std::uint32_t velocityValue = 0;
        if (!readBytes(pc, velocityValue, 1)) break;
        if (velocityValue >= 0x80) velocityValue = regs[(velocityValue - 0x80) & 0x0F];
        std::uint32_t duration = 0;
        bool hasDuration = false;
        if ((flags & 0x07) == 0) {
          std::uint32_t gate = 0;
          if (!readBytes(pc, gate, 1)) break;
          const int count = (flags >> 3) & 0x03;
          if (count > 0) {
            std::uint32_t value = 0;
            if (!readBytes(pc, value, count)) break;
            duration = value;
            hasDuration = value != 0;
          }
        }
        JaiSeqNote note;
        note.startTick = tick;
        note.pitch = static_cast<std::uint8_t>(std::clamp<std::int32_t>(
            static_cast<std::int32_t>(keyValue) + finalTranspose, 0, 127));
        note.velocity = static_cast<std::uint8_t>(velocityValue & 0x7F);
        note.bank = bank;
        note.program = program;
        note.voice = static_cast<std::uint8_t>(flags & 0x07);
        track.notes.push_back(note);
        const std::size_t index = track.notes.size() - 1;
        const std::size_t slotIndex = note.voice == 0 ? 0 : static_cast<std::size_t>(note.voice - 1) % active.size();
        if (active[slotIndex].has_value() && *active[slotIndex] != index) {
          JaiSeqNote& previous = track.notes[*active[slotIndex]];
          if (previous.durationTicks == 0) {
            previous.durationTicks = std::max<std::uint32_t>(1, tick - previous.startTick);
          }
          active[slotIndex].reset();
        }
        active[slotIndex] = index;
        if (hasDuration) tick += duration;
        continue;
      }
      if ((op & 0xF0) == 0x80) {
        int voice = op & 0x0F;
        int waitBytes = 1;
        bool isNoteOff = false;
        if (voice == 8) {
          waitBytes = 2;
          voice = 0;
        } else if (voice > 8) {
          voice -= 8;
          std::uint32_t release = 0;
          if (!readBytes(pc, release, 1)) break;
          isNoteOff = true;
        }
        if (!isNoteOff && voice == 0) {
          std::uint32_t wait = 0;
          if (!readBytes(pc, wait, waitBytes)) break;
          tick += wait;
          continue;
        }
        if (voice >= 1 && voice <= 7) {
          auto& slot = active[static_cast<std::size_t>(voice - 1)];
          if (slot.has_value()) {
            JaiSeqNote& previous = track.notes[*slot];
            if (previous.durationTicks == 0) previous.durationTicks = std::max<std::uint32_t>(1, tick - previous.startTick);
            slot.reset();
          }
        }
        continue;
      }
      if ((op & 0xF0) == 0x90) {
        std::uint32_t index = 0;
        if (!readBytes(pc, index, 1)) break;
        const std::uint8_t valueForm = op & 0x0C;     // 0x04 u8, 0x08 s16-from-8, 0x0C s16
        const std::uint8_t durationForm = op & 0x03;  // 0x00 immediate, 0x01 register, 0x02 u8, 0x03 u16
        std::uint32_t rawValue = 0;
        const int valueWidth = valueForm == 0x0C ? 2 : 1;
        if (!readBytes(pc, rawValue, valueWidth)) break;
        std::int32_t signedValue = 0;
        if (valueForm == 0x04) {
          signedValue = static_cast<std::int32_t>(rawValue & 0xFFu);
        } else if (valueForm == 0x08) {
          const std::uint8_t byte = static_cast<std::uint8_t>(rawValue & 0xFFu);
          signedValue = (byte & 0x80u) != 0 ? static_cast<std::int32_t>(static_cast<std::int16_t>(byte << 8))
                                            : static_cast<std::int32_t>((byte << 8) | (byte << 1));
        } else {
          signedValue = static_cast<std::int16_t>(rawValue & 0xFFFFu);
        }
        JaiSeqControl control;
        control.tick = tick;
        control.param = static_cast<std::uint8_t>(index);
        control.value = static_cast<float>(signedValue) / 32768.0F;
        const int durationWidth = durationForm == 0x03 ? 2 : (durationForm == 0 ? 0 : 1);
        if (durationWidth > 0) {
          std::uint32_t duration = 0;
          if (!readBytes(pc, duration, durationWidth)) break;
          control.durationTicks = durationForm == 0x01 ? 0 : duration;
        }
        track.controls.push_back(control);
        continue;
      }
      if ((op & 0xF0) == 0xA0) {
        std::uint32_t low = op & 0x0F;
        std::uint32_t format = low & 0x0C;
        std::uint32_t operation = low & 0x03;
        if (low == 0x0B) {
          format = 0;
          operation = 0x0B;
        } else if (low == 0x0A) {
          std::uint32_t control = 0;
          if (!readBytes(pc, control, 1)) break;
          format = control & 0x0C;
          operation = 0x0A;
        } else if (low == 0x09) {
          std::uint32_t control = 0;
          if (!readBytes(pc, control, 1)) break;
          format = control & 0x0C;
          if (format == 0x08) format = 0x10;
          operation = control & 0xF0;
        }
        std::uint32_t regIndex = 0;
        if (!readBytes(pc, regIndex, 1)) break;
        if (operation == 0x0A) {
          std::uint32_t source = 0;
          if (!readBytes(pc, source, 1)) break;
        }
        std::uint32_t value = 0;
        if (format == 0x10) {
          value = 0xFFFF;
        } else {
          const int width = format == 0x0C ? 2 : 1;
          if (!readBytes(pc, value, width)) break;
          if (format == 0x08) value = (value & 0xFF) << 8;
        }
        if (operation == 0x00) {
          if (regIndex == 0x20) {
            bank = static_cast<std::uint16_t>(value & 0xFF);
          } else if (regIndex == 0x21) {
            program = static_cast<std::uint16_t>(value & 0xFF);
          } else if (regIndex == 6) {
            bank = static_cast<std::uint16_t>((value >> 8) & 0xFF);
            program = static_cast<std::uint16_t>(value & 0xFF);
          } else if (regIndex < 16) {
            regs[regIndex] = static_cast<std::uint8_t>(value & 0xFF);
          }
        }
        JaiSeqRegisterWrite write;
        write.tick = tick;
        write.reg = static_cast<std::uint8_t>(regIndex);
        write.value = static_cast<std::uint16_t>(value);
        track.registers.push_back(write);
        continue;
      }
      if ((op & 0xF0) == 0xB0) {
        const bool fromRegister = (op & 0x08) != 0;
        const std::uint32_t maskBits = op & 0x07;
        std::uint32_t command = 0;
        if (!readBytes(pc, command, 1)) break;
        if (fromRegister) command = regs[command & 0x0F];
        std::uint16_t types = 0;
        if (!fromRegister || maskBits != 0) {
          std::uint32_t mask = 0;
          if (!readBytes(pc, mask, 1)) break;
          types = 0;
          std::uint8_t bit = 0x80;
          for (std::uint32_t i = 0; i < maskBits + 1; ++i) {
            if ((mask & bit) != 0) types = static_cast<std::uint16_t>(types | (0x03u << (2 * i)));
            bit = static_cast<std::uint8_t>(bit >> 1);
          }
        }
        if (command < 0xC0 || command > 0xFF) {
          ++unknownOpcodes;
          sequence.report.push_back("track " + std::to_string(id) + ": register command " + std::to_string(command) +
                                    " is not a sequence command");
          break;
        }
        const std::size_t slot = command - 0xC0;
        const std::uint16_t entry = kArgTypes[slot];
        int count = 0;
        for (std::uint16_t t = entry; t != 0 && count < 5; t >>= 2) ++count;
        std::uint32_t args[5] = {};
        const std::uint16_t merged = static_cast<std::uint16_t>(entry | types);
        if (!readArgs(pc, merged, count, args)) break;
        continue;
      }
      const std::size_t slot = static_cast<std::size_t>(op) - 0xC0;
      const std::uint16_t types = kArgTypes[slot];
      int count = 0;
      for (std::uint16_t t = types; t != 0 && count < 5; t >>= 2) ++count;
      std::uint32_t args[5] = {};
      // 0xC4 CallF / 0xC8 JmpF read their own condition byte and target (the decomp's Cmd_CallF): a condition byte,
      // then a 24-bit target - or, when the condition's high bit is set, a register index and a second form.
      if (op == 0xC4 || op == 0xC8) {
        std::uint32_t condition = 0;
        if (!readBytes(pc, condition, 1)) break;
        std::uint32_t target = 0;
        if ((condition & 0x80) != 0) {
          std::uint32_t extra = 0;
          if (!readBytes(pc, extra, 1)) break;
          if ((condition & 0x40) != 0) {
            if ((condition & 0x20) != 0) {
              if (!readBytes(pc, extra, 1)) break;
            } else {
              if (!readBytes(pc, target, 3)) break;
            }
          } else {
            if (!readBytes(pc, target, 3)) break;
          }
        } else {
          if (!readBytes(pc, target, 3)) break;
        }
        if (op == 0xC4) {
          if ((condition & 0x0F) != 0 && target < bytes.size() && callstack.size() < kMaxCallDepth) {
            callstack.push_back(pc);
            pc = target;
          }
        } else if ((condition & 0x0F) != 0 && target < bytes.size()) {
          pc = target;
        }
        continue;
      }
      if (!readArgs(pc, types, count, args)) break;
      if (op == 0xC1 || op == 0xC2) {
        const std::uint8_t child = static_cast<std::uint8_t>(args[0]);
        const std::uint32_t offset = args[1];
        if (offset < bytes.size() && queue.size() < 64) queue.push_back({child, offset, finalTranspose});
      } else if (op == 0xC3 || op == 0xC4) {
        if (args[0] < bytes.size() && callstack.size() < kMaxCallDepth) {
          callstack.push_back(pc);
          pc = args[0];
        }
      } else if (op == 0xC5 || op == 0xC6) {
        if (callstack.empty()) break;
        pc = callstack.back();
        callstack.pop_back();
      } else if (op == 0xC7 || op == 0xC8) {
        const std::uint32_t target = args[0];
        if (target >= bytes.size() || target <= pc || jumpTargets.count(target) != 0) {
          stopped = true;
          break;
        }
        jumpTargets.insert(target);
        pc = target;
      } else if (op == 0xC9) {
        if (loops.size() < 8) loops.push_back({pc, static_cast<int>(args[0])});
      } else if (op == 0xCA) {
        if (!loops.empty() && loops.back().second > 1) {
          --loops.back().second;
          pc = loops.back().first;
        } else if (!loops.empty()) {
          loops.pop_back();
        }
      } else if (op == 0xD9) {
        transpose = static_cast<std::int8_t>(args[0] & 0xFF);
      } else if (op == 0xDA) {
        break;
      } else if (op == 0xFD) {
        const std::uint16_t bpm = static_cast<std::uint16_t>(args[0]);
        if (sequence.tempo == 0) sequence.tempo = bpm;
        if (bpm != 0) sequence.tempoMap.push_back({.tick = tick, .bpm = bpm});
      } else if (op == 0xFE) {
        sequence.timebase = static_cast<std::uint16_t>(args[0]);
      } else if (op == 0xFF) {
        break;
      } else if (op == 0xFB) {
        ++unknownOpcodes;
        sequence.report.push_back("track " + std::to_string(id) + ": printf command is not supported");
        break;
      }
    }
    for (auto& slot : active) {
      if (!slot.has_value()) continue;
      JaiSeqNote& note = track.notes[*slot];
      if (note.durationTicks == 0) note.durationTicks = std::max<std::uint32_t>(1, tick - note.startTick);
      slot.reset();
    }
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

Result<JaiSequence> parseJaiSequence(std::span<const std::uint8_t> bytes, JaiSeqDialect dialect,
                                     std::size_t maxSteps) {
  if (bytes.empty()) return {.error = Error{.code = Code::TooSmall, .detail = "JAI sequence is empty"}};
  // DIALECT DETECTION: the early (Luigi's Mansion) command set is tried first and accepted only when it walks the
  // whole file with no unknown command; otherwise the Sunshine/Wind Waker table is used. This keeps one parser for
  // both without a flag on the disc format, and a file that the early table cannot read falls back unchanged.
  if (dialect == JaiSeqDialect::V1) {
    JaiSequence early;
    std::vector<QueueEntry> earlyQueue;
    EarlyWalker earlyWalker{bytes, early, earlyQueue, 0, maxSteps, 0};
    earlyWalker.walkTrack(255, 0, 0);
    std::size_t next = 0;
    std::size_t trackCount = 1;
    while (next < earlyQueue.size() && trackCount < kMaxTracks) {
      const QueueEntry entry = earlyQueue[next++];
      earlyWalker.walkTrack(entry.id, entry.pc, entry.parentTranspose);
      ++trackCount;
    }
    std::size_t earlyNotes = 0;
    bool earlyHasBankOrProgram = false;
    std::uint32_t earlyLength = 0;
    for (const auto& track : early.tracks) {
      earlyNotes += track.notes.size();
      earlyLength = std::max(earlyLength, track.endTick);
      if (track.bank != 0 || track.program != 0) earlyHasBankOrProgram = true;
    }
    early.lengthTicks = earlyLength;
    // THE DIALECTS BOTH "PARSE" A FILE, SO THE CHOICE NEEDS A DISCRIMINATOR (2026-11-21). The early command set is
    // accepted only when it found the thing that distinguishes it from the later one: a track that actually SET its
    // bank/program through the 0x20/0x21 register writes. Wind Waker's real sequences, walked with the early table,
    // happen to reach their end without an unknown opcode but produce notes of pitch 0 / velocity 0 on tracks whose
    // bank and program are both 0 - the signature of a desynchronised walk - and that parse then reported 20,518,029
    // ticks (85,424 seconds) for a 15 KB cue. Requiring a bank or program write sends those files back to the later
    // table where they belong, while Luigi's Mansion's cues (bank 4/6 set on every music track) still take the early
    // path.
    const double earlySeconds = early.tempo > 0 && early.timebase > 0
                                    ? static_cast<double>(earlyLength) * 60.0 /
                                          (static_cast<double>(early.tempo) * static_cast<double>(early.timebase))
                                    : 0.0;
    if (earlyWalker.unknownOpcodes == 0 && earlyNotes > 0 && earlyHasBankOrProgram &&
        (earlySeconds == 0.0 || earlySeconds < 3600.0)) {
      std::uint32_t length = 0;
      for (const auto& track : early.tracks) length = std::max(length, track.endTick);
      early.lengthTicks = length;
      early.report.push_back("JAI sequence (early command set): tempo " + std::to_string(early.tempo) +
                             ", timebase " + std::to_string(early.timebase) + ", " +
                             std::to_string(early.tracks.size()) + " track(s), " +
                             std::to_string(earlyNotes) + " note(s), " + std::to_string(length) + " tick(s)");
      return {.value = std::move(early)};
    }
  }
  JaiSequence sequence;
  std::vector<QueueEntry> queue;
  Walker walker{bytes, sequence, queue, 0, maxSteps, dialect};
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
