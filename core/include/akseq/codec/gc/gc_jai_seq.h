// Akao Sequencer — JAI v1 (Wind Waker) sequence bytecode parser, into a neutral track/note model.
//
// THE COMMAND SET (wwsynth's JAI v1 reference, confirmed against the Wind Waker disc):
//   0x00..0x7F  note <voice:u8> <velocity:u8>       (voice 1..7)
//   0x80        wait <u8>;  0x81..0x87 voice off <voice>;  0x88 wait <u16>
//   0xF0 wait <varlen>;     0xF1 wait <u8>
//   0x94..0x9F  set perf <type:u8> <value> [duration]  (0 volume, 1 pitch, 2 reverb, 3 pan)
//   0xA4/0xAC   set param <type:u8> <value:u8|u16>     (0x20 bank, 0x21 program)
//   0xC1 open track <track:u8> <offset:u24>
//   0xC3/0xC4 call/call-if; 0xC5/0xC6 return/return-if; 0xC7/0xC8 jump/jump-if
//   0xFD tempo <u16>; 0xFE timebase <u16>; 0xFF track end
// The sequence has no header: pc 0 is the ROOT track (id 255) whose open-track commands start the music tracks.
// Time is JAI's own: one tick = 60 / (tempo * timebase) seconds; tempo/timebase come from the root track.
#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

struct JaiSeqNote {
  std::uint32_t startTick = 0;
  std::uint32_t durationTicks = 0;
  std::uint8_t pitch = 0;
  std::uint8_t velocity = 0;
  std::uint16_t bank = 0;
  std::uint16_t program = 0;
  std::uint8_t voice = 0;
};

// ONE `writeTimeParam` COMMAND (opcodes 0x94..0x9F). The first operand is NOT a semantic type: it is the index of
// the engine's TIMED PARAMETER (JASystem AInnerParam_, 0x10 bytes per entry), and the value is normalized the way
// the engine does it — `value / 32768` — with the value FORM chosen by the opcode's bits:
//   0x94 u8 (raw byte), 0x98 s16-from-8 (byte<<8 | byte<<1, or byte<<8 when the high bit is set),
//   0x9C s16. The duration bits are 0x02 = u8 duration and 0x00 = immediate (the corpus uses 0x9A/0x9E with a
//   one-byte duration = a RAMP over that many ticks).
// THE PARAMETER INDICES (measured against the decompiled engine, docs/194 §194.18):
//   0 volume, 1 pitch, 2 fxmix (FX send), 3 pan, 4 dolby, 5 dist filter, 6/7/8 osc0 depth/rate/bias,
//   9/10/11 osc1 depth/rate/bias, 12.. IIR filters, 16 pause volume, 17 mixer delay balance.
struct JaiSeqControl {
  std::uint32_t tick = 0;
  std::uint8_t param = 0;  // AInnerParam_ index (0 volume, 1 pitch, 2 fxmix, 3 pan, 9 osc1 depth, 10 osc1 rate)
  float value = 0.0F;      // normalized the engine's way: value / 32768 (pitch is signed)
  std::uint32_t durationTicks = 0;  // >0 = a ramp over this many ticks (the engine's mStepPerTick)
};

// ONE `writeRegParam` COMMAND (0xA4 = u8 value, 0xAC = u16 value). Sound Mario Sunshine writes register 7
// (REG_BEND_SENSE, default 12) before its pitch bends, plus 0x20/0x21 (bank/program) and the pan-power registers
// 8..12; the bank/program writes are consumed by the walker itself, the rest are carried for the projection.
struct JaiSeqRegisterWrite {
  std::uint32_t tick = 0;
  std::uint8_t reg = 0;
  std::uint16_t value = 0;
};

struct JaiSeqTrack {
  std::uint8_t id = 0;
  std::vector<JaiSeqNote> notes;
  std::vector<JaiSeqControl> controls;
  std::vector<JaiSeqRegisterWrite> registers;
  std::uint32_t endTick = 0;
  std::uint16_t bank = 0;
  std::uint16_t program = 0;
};

struct JaiSeqTempo {
  std::uint32_t tick = 0;
  std::uint16_t bpm = 0;
};

struct JaiSequence {
  std::uint16_t tempo = 0;
  std::uint16_t timebase = 0;
  std::vector<JaiSeqTempo> tempoMap;
  std::vector<JaiSeqTrack> tracks;
  std::uint32_t lengthTicks = 0;
  std::vector<std::string> report;
};

// WHICH JAS COMMAND SET THE STREAM USES (docs/194 §194.23). Sim JAS (Super Mario Sunshine, Wind Waker) reads the v1
// set; JAudio2 (Super Mario Galaxy and later Wii titles) reads the v2 set, whose notes state a VOICE (1..7) and a
// velocity, whose tempo is E0, whose PPQN is D8/0x62, and whose bank/program are E1/E2/E3 instead of register
// writes. The two dialects disagree on nearly every opcode above 0x80, so the walk picks one table, never a mix.
enum class JaiSeqDialect : std::uint8_t {
  V1 = 0,
  V2 = 1,
};

// Parse one JAI sequence. The walk follows the root track, the tracks it opens, calls and forward jumps;
// a back edge (a jump to a pc already visited) ends that track's walk so a loop cannot hang the parser.
[[nodiscard]] Result<JaiSequence> parseJaiSequence(std::span<const std::uint8_t> bytes,
                                                   JaiSeqDialect dialect = JaiSeqDialect::V1,
                                                   std::size_t maxSteps = 4000000);

}  // namespace akseq::codec::gc
