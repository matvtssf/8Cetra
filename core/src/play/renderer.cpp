// Akao Sequencer — the playback RENDERER boundary. See renderer.h.

#include "akseq/play/renderer.h"

namespace akseq::play {

SdspRenderer::SdspRenderer(const SdspEngineConfig& config) : config_(config) {}

bool SdspRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  return engine_.configure(config_, schedule, error);
}

void SdspRenderer::reset() noexcept { engine_.reset(); }

void SdspRenderer::releaseAll() noexcept { engine_.releaseAll(); }

void SdspRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  engine_.render(left, right, frames);
}

std::uint64_t SdspRenderer::frameAtTick(std::int32_t tick) const noexcept { return engine_.frameAtTick(tick); }

std::int32_t SdspRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return engine_.tickAtFrame(frame);
}

double SdspRenderer::tickAtFrameF(double frame) const noexcept { return engine_.tickAtFrameF(frame); }

double SdspRenderer::secondsAtTick(std::int32_t tick) const noexcept { return engine_.secondsAtTick(tick); }

double SdspRenderer::bpmAtTick(std::int32_t tick) const noexcept { return engine_.bpmAtTick(tick); }

std::int32_t SdspRenderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t SdspRenderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView SdspRenderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus SdspRenderer::status() const noexcept {
  const SdspEngineStatus& engineStatus = engine_.status();
  RendererStatus out;
  out.notesStarted = engineStatus.notesStarted;
  out.notesStolen = engineStatus.notesStolen;
  out.missingSamples = engineStatus.missingSamples;
  out.notesEnded = engineStatus.notesEnded;
  out.activeVoices = engineStatus.activeVoices;
  return out;
}

}  // namespace akseq::play
