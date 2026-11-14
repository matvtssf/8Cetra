// Akao Sequencer — the GameCube DSP engine's native material (docs/189 D189-4).
//
// The source's GC ADPCM4 frames decoded once: this is the input's own samples in a form the GC engine can sound
// directly, with none of the PSX-side resample/encode the fallback bake does. A lightweight header so the input
// driver contract (which carries it inside `ImportedSong`) does not have to include the scheduler/renderer chain.
#ifndef AKSEQ_PLAY_GC_MATERIAL_H
#define AKSEQ_PLAY_GC_MATERIAL_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::play {

// ONE SAMPLE IN ITS DECODED FORM, as the engine sounds it. `id` is the hub's own namespaced identity
// ("gc:<bank>:<archive>#<wave>"); the PCM frames are the GC ADPCM4 decode (`codec::gc::decodeAdpcm4`), i.e. the
// source's own samples, not a target conversion.
struct GcNativeSample {
  std::string id;
  std::vector<std::int16_t> pcm;
  std::size_t loopStart = 0;
  std::size_t loopEnd = 0;
  bool looped = false;
  std::uint32_t sampleRate = 44100;
  int rootKey = 60;
};

struct GcNativeMaterial {
  std::vector<GcNativeSample> samples;
  std::vector<std::string> report;  // decode outcomes / named refusals for the import report
};


}  // namespace akseq::play

#endif  // AKSEQ_PLAY_GC_MATERIAL_H
