// Akao Sequencer — the SPU2 renderer implementation. See the header for the contract and the named limits.

#include "akseq/play/spu2_renderer.h"

#include <algorithm>
#include <utility>

namespace akseq::play {

Spu2Renderer::Spu2Renderer(const Spu2RendererConfig& config)
    : config_(config), bank_(config.bank) {}

bool Spu2Renderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  const auto fail = [error](std::string message) {
    if (error != nullptr) *error = std::move(message);
    return false;
  };
  material_ = buildBankPcmMaterial(bank_);
  if (material_.decodedSamples == 0) {
    return fail("the SPU2 renderer has no decodable bank material");
  }
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = config_.maxVoices;
  engineConfig.masterVolume = config_.masterVolume;
  engineConfig.targetDriver = config_.targetDriver;
  engineConfig.samples = material_.sources;
  std::string engineError;
  if (!engine_.configure(engineConfig, schedule, &engineError)) {
    return fail("the SPU2 engine refused the plan: " + engineError);
  }
  // THE SONG'S OWN ROOM (docs/122/123; the Player resolves the same way): the FFX driver configures a preset per song,
  // stored by the import in `Sequence::reverbType` and passed in here. A missing/out-of-range value keeps the driver's
  // startup default, Studio Large (3).
  resolvedPreset_ = (config_.reverbPreset >= 1 && config_.reverbPreset < 7) ? config_.reverbPreset : 3;
  for (int core = 0; core < static_cast<int>(chip::spu::kSpu2ReverbCores); ++core) {
    reverbConfigs_[static_cast<std::size_t>(core)] =
        chip::spu::spu2ReverbConfigForPreset(resolvedPreset_, core);
    reverbs_[static_cast<std::size_t>(core)].configure(&reverbConfigs_[static_cast<std::size_t>(core)],
                                                       static_cast<double>(config_.sampleRate));
    // THE MEASURED UNIT STARTS DISABLED (Player enables it from the song's reverb-on command). This engine's plan does
    // not carry that switch, so it runs the song's measured room ENABLED - and the report says so rather than leaving a
    // unit that silently emits zero wet energy (the unit test caught exactly that).
    reverbs_[static_cast<std::size_t>(core)].setEnabled(true);
    reverbs_[static_cast<std::size_t>(core)].setWetPercent(config_.reverbWetPercent);
  }
  report_.clear();
  report_.push_back("engine: PS2 SPU2 (software core, " + std::to_string(config_.maxVoices) +
                    "-voice pool over " + std::to_string(chip::spu::kSpu2ReverbCores) + " cores)");
  report_.push_back("native material: " + std::to_string(material_.decodedSamples) +
                    " PSX-ADPCM sample(s) decoded from the session bank (the SPU-ADPCM family both units share)");
  report_.push_back("reverb: measured SPU2 unit, preset " + std::to_string(resolvedPreset_) +
                    " on core 0 (" + std::to_string(reverbConfigs_[0].esa) + ".." +
                    std::to_string(reverbConfigs_[0].eea) + " area window); core 1 configured, NOT fed "
                    "(the plan carries no per-core voice routing)");
  report_.push_back("named: the SPU2 ADSR modes/rate tables are not separately modelled (the hub's seconds-based ADSR "
                    "lane is the envelope); no per-voice send amount in the plan (the wet bus is the voice sum)");
  return true;
}

void Spu2Renderer::reset() noexcept {
  engine_.reset();
  for (chip::spu::Spu2Reverb& unit : reverbs_) unit.reset();
}

void Spu2Renderer::releaseAll() noexcept { engine_.releaseAll(); }

void Spu2Renderer::render(float* left, float* right, std::size_t frames) noexcept {
  if (left == nullptr || right == nullptr || frames == 0) return;
  // THE TRANSPORT'S REVERB BUTTONS (the Player's law; see Renderer::setReverbBypassed): bypass hears the dry
  // mix only (the core-0 unit is not fed, so its tail freezes), solo sounds the wet return only.
  const bool reverbSolo = reverbSoloed_.load(std::memory_order_relaxed);
  const bool reverbBypass = reverbBypassed_.load(std::memory_order_relaxed);
  const bool unitFed = reverbSolo || !reverbBypass;
  if (dryLeft_.size() < frames) {
    dryLeft_.assign(frames, 0.0f);
    dryRight_.assign(frames, 0.0f);
    sendLeft_.assign(frames, 0.0f);
    sendRight_.assign(frames, 0.0f);
  }
  std::fill_n(dryLeft_.begin(), frames, 0.0f);
  std::fill_n(dryRight_.begin(), frames, 0.0f);
  engine_.renderWithSend(dryLeft_.data(), dryRight_.data(), sendLeft_.data(), sendRight_.data(), frames);
  chip::spu::Spu2Reverb& room = reverbs_[0];
  for (std::size_t frame = 0; frame < frames; ++frame) {
    float wetLeft = 0.0f;
    float wetRight = 0.0f;
    if (unitFed) room.process(sendLeft_[frame], sendRight_[frame], &wetLeft, &wetRight);
    // SOLO SOUNDS THE WET ONLY (the Player's mix law): the dry voices are muted for as long as the button is held.
    if (reverbSolo) {
      left[frame] += std::clamp(wetLeft, -1.0f, 1.0f);
      right[frame] += std::clamp(wetRight, -1.0f, 1.0f);
    } else {
      left[frame] += std::clamp(dryLeft_[frame] + wetLeft, -1.0f, 1.0f);
      right[frame] += std::clamp(dryRight_[frame] + wetRight, -1.0f, 1.0f);
    }
  }
}

std::uint64_t Spu2Renderer::frameAtTick(std::int32_t tick) const noexcept { return engine_.frameAtTick(tick); }

std::int32_t Spu2Renderer::tickAtFrame(std::uint64_t frame) const noexcept { return engine_.tickAtFrame(frame); }

double Spu2Renderer::tickAtFrameF(double frame) const noexcept { return engine_.tickAtFrameF(frame); }

double Spu2Renderer::secondsAtTick(std::int32_t tick) const noexcept { return engine_.secondsAtTick(tick); }

double Spu2Renderer::bpmAtTick(std::int32_t tick) const noexcept { return engine_.bpmAtTick(tick); }

std::int32_t Spu2Renderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t Spu2Renderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView Spu2Renderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus Spu2Renderer::status() const noexcept {
  const SdspEngineStatus& engineStatus = engine_.status();
  RendererStatus out;
  out.notesStarted = engineStatus.notesStarted;
  out.notesStolen = engineStatus.notesStolen;
  out.missingSamples = engineStatus.missingSamples;
  out.notesEnded = engineStatus.notesEnded;
  out.activeVoices = engineStatus.activeVoices;
  return out;
}

std::size_t Spu2Renderer::plannedNotes() const noexcept { return engine_.plannedNotes(); }

std::size_t Spu2Renderer::plannedNotesWithSample() const noexcept { return engine_.plannedNotesWithSample(); }

}  // namespace akseq::play
