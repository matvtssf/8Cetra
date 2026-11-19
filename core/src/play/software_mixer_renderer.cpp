// Akao Sequencer — the software-mixer renderer implementation. See the header for the contract and the named limits.

#include "akseq/play/software_mixer_renderer.h"

#include <algorithm>
#include <utility>

namespace akseq::play {
namespace {

constexpr std::size_t kPsxAdpcmBlockBytes = 16;
constexpr std::size_t kPsxAdpcmBlockSamples = 28;

}  // namespace

SoftwareMixerRenderer::SoftwareMixerRenderer(const SoftwareMixerConfig& config, const AkaoBank& bank)
    : config_(config), bank_(bank) {}

bool SoftwareMixerRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  // THE MATERIAL: the shared bank -> PCM builder decodes every merged articulation row once (same decode the SPU2 engine
  // sounds); a row that cannot be located is left empty and the engine counts its notes as missing.
  material_ = buildBankPcmMaterial(bank_);
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = config_.maxVoices;
  engineConfig.masterVolume = config_.masterVolume;
  engineConfig.targetDriver = config_.targetDriver;
  engineConfig.samples = material_.sources;
  const bool configured = engine_.configure(engineConfig, schedule, error);
  return configured;
}

void SoftwareMixerRenderer::reset() noexcept { engine_.reset(); }

void SoftwareMixerRenderer::releaseAll() noexcept { engine_.releaseAll(); }

void SoftwareMixerRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  engine_.render(left, right, frames);
}

std::uint64_t SoftwareMixerRenderer::frameAtTick(std::int32_t tick) const noexcept {
  return engine_.frameAtTick(tick);
}

std::int32_t SoftwareMixerRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return engine_.tickAtFrame(frame);
}

double SoftwareMixerRenderer::tickAtFrameF(double frame) const noexcept { return engine_.tickAtFrameF(frame); }

double SoftwareMixerRenderer::secondsAtTick(std::int32_t tick) const noexcept {
  return engine_.secondsAtTick(tick);
}

double SoftwareMixerRenderer::bpmAtTick(std::int32_t tick) const noexcept { return engine_.bpmAtTick(tick); }

std::int32_t SoftwareMixerRenderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t SoftwareMixerRenderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView SoftwareMixerRenderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus SoftwareMixerRenderer::status() const noexcept {
  const SdspEngineStatus& engineStatus = engine_.status();
  RendererStatus out;
  out.notesStarted = engineStatus.notesStarted;
  out.notesStolen = engineStatus.notesStolen;
  out.missingSamples = engineStatus.missingSamples;
  out.notesEnded = engineStatus.notesEnded;
  out.activeVoices = engineStatus.activeVoices;
  return out;
}

std::size_t SoftwareMixerRenderer::plannedNotes() const noexcept { return engine_.plannedNotes(); }

std::size_t SoftwareMixerRenderer::plannedNotesWithSample() const noexcept {
  return engine_.plannedNotesWithSample();
}

}  // namespace akseq::play
