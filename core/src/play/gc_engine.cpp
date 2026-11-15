// Akao Sequencer — the GameCube DSP engine behind play::GcDspRenderer. See gc_engine.h for the contract and
// the named limits (envelope law unmeasured, reverb dry, 64 voices as the classic AX software model).

#include "akseq/play/gc_engine.h"

#include <algorithm>
#include <span>

namespace akseq::play {
namespace {

RendererStatus makeStatus(const SdspEngineStatus& engine) {
  RendererStatus status;
  status.notesStarted = engine.notesStarted;
  status.notesStolen = engine.notesStolen;
  status.missingSamples = engine.missingSamples;
  status.notesEnded = engine.notesEnded;
  status.activeVoices = engine.activeVoices;
  return status;
}

}  // namespace

GcDspRenderer::GcDspRenderer(const GcDspEngineConfig& config) : config_(config) {
  report_.push_back("GC DSP engine: 64-voice software model (the AX voice count is unmeasured, docs/195)");
  report_.push_back("GC envelopes: the hub ADSR lane fitted from the JAS volume oscillator (or its documented "
                    "default when the bank states none) shapes each voice; the piecewise vector curve is "
                    "approximated (docs/194 §194.11)");
  report_.push_back("GC reverb room table is unmeasured: this renderer plays DRY (the declared GcDspReverb unit "
                    "is named, not built)");
}

bool GcDspRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  report_.erase(report_.begin() + std::min<std::size_t>(3, report_.size()), report_.end());
  if (config_.material == nullptr || config_.material->samples.empty()) {
    if (error != nullptr) *error = "the GC DSP engine has no native material (no decoded ADPCM4 sample)";
    return false;
  }
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = std::max(1, config_.maxVoices);
  engineConfig.masterVolume = 0.5;  // the shared output stage's stand-in for MVOL; it saturates at +/-1
  engineConfig.samples.reserve(config_.material->samples.size());
  engineConfig.sampleIds.reserve(config_.material->samples.size());
  for (const GcNativeSample& sample : config_.material->samples) {
    SdspSampleSource source;
    source.pcm = {sample.pcm.data(), sample.pcm.size()};
    source.looped = sample.looped && sample.pcm.size() > 1;
    source.loopStartSamples = sample.loopStart;
    source.loopEndSamples = sample.loopEnd;
    engineConfig.samples.push_back(source);
    engineConfig.sampleIds.push_back(sample.id);
  }
  // THE HUB'S OWN SAMPLE METADATA (rate/root key) is applied through the ids: SdspEngine's metadata loop looks
  // each schedule sample up in sampleIds, so the pitch law uses the GC wave's rate and base key, not the S-DSP's
  // 32 kHz default.
  if (!engine_.configure(engineConfig, schedule, error)) return false;
  report_.push_back("GC DSP engine: " + std::to_string(engineConfig.samples.size()) +
                    " native sample(s), " + std::to_string(engine_.plannedNotesWithSample()) + "/" +
                    std::to_string(engine_.plannedNotes()) + " planned note(s) resolve to a sample");
  if (engine_.status().notesKeyClamped != 0) {
    report_.push_back(std::to_string(engine_.status().notesKeyClamped) +
                      " note(s) outside every key region were clamped to the nearest region (JAudio law)");
  }
  return true;
}

void GcDspRenderer::reset() noexcept { engine_.reset(); }
void GcDspRenderer::releaseAll() noexcept { engine_.releaseAll(); }

void GcDspRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  engine_.render(left, right, frames);
}

std::uint64_t GcDspRenderer::frameAtTick(std::int32_t tick) const noexcept { return engine_.frameAtTick(tick); }

std::int32_t GcDspRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return engine_.tickAtFrame(frame);
}

std::int32_t GcDspRenderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t GcDspRenderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView GcDspRenderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus GcDspRenderer::status() const noexcept { return makeStatus(engine_.status()); }

std::size_t GcDspRenderer::nativeSamples() const noexcept {
  return config_.material == nullptr ? 0 : config_.material->samples.size();
}

std::size_t GcDspRenderer::plannedNotes() const noexcept { return engine_.plannedNotes(); }

std::size_t GcDspRenderer::plannedNotesWithSample() const noexcept {
  return engine_.plannedNotesWithSample();
}

}  // namespace akseq::play
