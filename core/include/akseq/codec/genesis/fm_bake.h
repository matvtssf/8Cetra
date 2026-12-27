#pragma once

#include "akseq/base/error.h"
#include "akseq/config/fm_patch.h"

#include <cstdint>
#include <vector>

namespace akseq::codec::genesis {

// Options for converting one YM2612 operator patch into a PCM sample for a
// target that has no FM synth (NES, PSX, sample-based SNES drivers, ...).
struct FmBakeOptions {
  unsigned sampleRate = 44100;
  int key = 60;                 // MIDI key to render (all keys used get their own bake)
  double holdSeconds = 1.5;     // note-on/sustain window
  double tailSeconds = 0.35;    // release tail after note-off
  int oversample = 2;           // 1..4
  bool suggestLoop = true;      // compute a sustain-loop window
  double loopStartSeconds = 0.25;
  double loopEndSeconds = 0.0;  // 0 = holdSeconds - 0.1
};

struct FmBakeResult {
  std::vector<std::int16_t> pcm;   // mono, target sample rate
  unsigned sampleRate = 0;
  int rootKey = 60;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  bool looped = false;
  double peak = 0.0;
};

// Render one FmPatch with the same GenesisRenderer the editor plays, at the
// requested key and target rate.  This is deliberately a hub -> renderer
// conversion, not a second FM implementation.  Call per key actually used by
// the song (key-scaled envelopes are key-dependent); dedupe (patch, key) pairs.
[[nodiscard]] base::Result<FmBakeResult> bakeFmPatchToSample(
    const config::FmPatch& patch, const FmBakeOptions& options = {});

}  // namespace akseq::codec::genesis
