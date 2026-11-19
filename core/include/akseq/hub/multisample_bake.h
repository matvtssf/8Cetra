#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "akseq/hub/hub_score.h"

namespace akseq::hub {

// Returns true when the target driver natively supports key-split multi-sample regions or
// key-mapped drum kits under a single program slot (FF8/FF9/FFX/N64/GC/Wii/NDS/SF2/IT/MIDI).
// Single-sample-per-program targets (FF7/FF4/FF5/FF6/SNES/Lufia/CT/NES) return false and
// require sample/program changes to be baked directly into the sequence.
[[nodiscard]] bool driverSupportsNativeMultisample(std::string_view targetDriverId);

struct MultiSampleBakeResult {
  HubScore score;
  bool applied = false;
  std::size_t splitInstruments = 0;
  std::size_t allocatedPrograms = 0;
  std::size_t programChangesInserted = 0;
  std::size_t overflowedSlots = 0;
  std::vector<std::string> diagnostics;
};

// Splits multi-region melodic instruments and multi-key drum kits into single-sample programs
// (0..127) and injects deduplicated HubProgramChange events into track timelines when
// !driverSupportsNativeMultisample(targetDriverId). Never modifies `input`; passes `input`
// through unchanged when the target driver natively supports multi-sample instruments.
[[nodiscard]] MultiSampleBakeResult bakeMultiSampleInstrumentsForTarget(
    const HubScore& input, std::string_view targetDriverId);

}  // namespace akseq::hub
