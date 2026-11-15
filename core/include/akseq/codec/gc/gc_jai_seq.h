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

struct JaiSeqControl {
  std::uint32_t tick = 0;
  std::uint8_t type = 0;  // 0 volume, 1 pitch, 2 reverb, 3 pan
  float value = 0.0F;
  std::uint32_t durationTicks = 0;  // >0 for a slide
};

struct JaiSeqTrack {
  std::uint8_t id = 0;
  std::vector<JaiSeqNote> notes;
  std::vector<JaiSeqControl> controls;
  std::uint32_t endTick = 0;
  std::uint16_t bank = 0;
  std::uint16_t program = 0;
};

struct JaiSequence {
  std::uint16_t tempo = 0;
  std::uint16_t timebase = 0;
  std::vector<JaiSeqTrack> tracks;
  std::uint32_t lengthTicks = 0;
  std::vector<std::string> report;
};

// Parse one JAI v1 sequence. The walk follows the root track, the tracks it opens, calls and forward jumps;
// a back edge (a jump to a pc already visited) ends that track's walk so a loop cannot hang the parser.
[[nodiscard]] Result<JaiSequence> parseJaiSequence(std::span<const std::uint8_t> bytes, std::size_t maxSteps = 4000000);

}  // namespace akseq::codec::gc
