#pragma once

#include "akseq/base/error.h"
#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <string>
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

// A non-FM target (IT module, PS1, a sound-library driver) consumes sample rows,
// not YM2612 operator state.  Bake every Genesis FM row one-for-one into
// `AkaoBank::sourcePcm`, at the row's unity key, and mark the copied row as a
// Dac sample.  The original FM bank is left untouched.  Other rows (already
// sampled RF5C/PWM/DAC/CDA) are preserved as-is.
struct GenesisBankBakeOptions {
  unsigned sampleRate = 44100;
  int oversample = 2;
  double holdSeconds = 1.5;
  double tailSeconds = 0.35;
};

struct GenesisBankBakeResult {
  play::AkaoBank bank;
  int bakedFmRows = 0;
  int skippedFmRows = 0;
  int alreadySampledRows = 0;
  std::vector<std::string> report;
};

// True when the bank carries at least one FM row that still needs sampling for a non-FM target.
// A bank already baked by bakeGenesisBankForSampledTarget has no such rows (they become kind Dac).
[[nodiscard]] bool hasUnbakedGenesisFm(const play::AkaoBank& bank) noexcept;

[[nodiscard]] base::Result<GenesisBankBakeResult> bakeGenesisBankForSampledTarget(
    const play::AkaoBank& source, const GenesisBankBakeOptions& options = {});

}  // namespace akseq::codec::genesis
