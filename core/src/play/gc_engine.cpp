// Akao Sequencer — the GameCube DSP engine behind play::GcDspRenderer. See gc_engine.h for the contract and
// the named limits (envelope law approximated, the AUX reverb is a clean-room stand-in, 64 voices as the classic AX
// software model).

#include "akseq/play/gc_engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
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

// THE AX AUX ROOM (docs/194 §194.13, 2026-11-14). A CLEAN-ROOM feedback-delay reverb written from the published
// behaviour of the GameCube/Wii audio stack: AX mixes a dry voice sum and an AUX bus, and the game runs the effect
// on that bus with parameters IT supplies at runtime (the mh3-wii native-audio page documents the layering and the
// port's own ReverbHi effect; no code from it or from any game is used here). The room is pre-delay + four damped
// comb filters per side + two allpasses + a wet return; the numbers below are NAMED STAND-INS, not the game's
// preset, and the engine report/Song Info say so. Deterministic: no randomness, no time-dependent state beyond the
// sample history.
class GcAuxRoom {
 public:
  // The published behaviour names pre-delay, decay/damping and a wet/dry mix; the values come from the engine
  // config so a reference measurement can fit them (docs/194 §194.13) - the defaults are the first stand-in.
  static constexpr double kCombMs[4] = {29.7, 37.1, 41.1, 43.7};
  static constexpr double kStereoSpreadMs = 1.5;
  static constexpr double kAllpassMs[2] = {5.0, 1.7};
  static constexpr double kAllpassFeedback = 0.5;

  // THE DELAY (the user's ear for shop04: "it sounds like a delay"). Two stereo taps at 220 and 330 ms, the second
  // damped into the feedback path at 0.35, wet 0.55 - a clean-room stand-in for the game's runtime effect.
  static constexpr double kTap1Ms = 220.0;
  static constexpr double kTap2Ms = 330.0;
  static constexpr double kDelayFeedback = 0.35;
  static constexpr double kDelayDamping = 0.30;
  static constexpr double kDelayWet = 0.55;

  void configure(double sampleRate, double preDelayMs, double combFeedback, double combDamping, double wetGain,
                 bool delayMode) {
    sampleRate_ = sampleRate;
    wetGain_ = wetGain;
    delayMode_ = delayMode;
    delaySize_ = std::max<std::size_t>(
        2, static_cast<std::size_t>(std::lround((kTap2Ms + 10.0) * sampleRate / 1000.0)));
    delayLeft_.assign(delaySize_, 0.0F);
    delayRight_.assign(delaySize_, 0.0F);
    delayIndex_ = 0;
    delayDampLeft_ = 0.0;
    delayDampRight_ = 0.0;
    tap1Samples_ = static_cast<std::size_t>(std::lround(kTap1Ms * sampleRate / 1000.0));
    tap2Samples_ = static_cast<std::size_t>(std::lround(kTap2Ms * sampleRate / 1000.0));
    preDelay_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(preDelayMs * sampleRate / 1000.0)));
    preLeft_.assign(preDelay_, 0.0F);
    preRight_.assign(preDelay_, 0.0F);
    for (std::size_t i = 0; i < combLeft_.size(); ++i) {
      combLeft_[i].configure(kCombMs[i] * sampleRate / 1000.0, combFeedback, combDamping);
      combRight_[i].configure((kCombMs[i] + kStereoSpreadMs) * sampleRate / 1000.0, combFeedback, combDamping);
    }
    for (std::size_t i = 0; i < allpassLeft_.size(); ++i) {
      allpassLeft_[i].configure((kAllpassMs[i]) * sampleRate / 1000.0, kAllpassFeedback);
      allpassRight_[i].configure((kAllpassMs[i] + 0.4) * sampleRate / 1000.0, kAllpassFeedback);
    }
    reset();
  }

  void reset() noexcept {
    std::fill(delayLeft_.begin(), delayLeft_.end(), 0.0F);
    std::fill(delayRight_.begin(), delayRight_.end(), 0.0F);
    delayIndex_ = 0;
    delayDampLeft_ = 0.0;
    delayDampRight_ = 0.0;
    std::fill(preLeft_.begin(), preLeft_.end(), 0.0F);
    std::fill(preRight_.begin(), preRight_.end(), 0.0F);
    preIndex_ = 0;
    for (auto& comb : combLeft_) comb.reset();
    for (auto& comb : combRight_) comb.reset();
    for (auto& allpass : allpassLeft_) allpass.reset();
    for (auto& allpass : allpassRight_) allpass.reset();
  }

  void process(const float* inLeft, const float* inRight, float* outLeft, float* outRight,
               std::size_t frames) noexcept {
    if (preDelay_ == 0 || preLeft_.size() != preDelay_) return;
    if (delayMode_) {
      for (std::size_t frame = 0; frame < frames; ++frame) {
        const std::size_t tap1 = (delayIndex_ + delaySize_ - tap1Samples_) % delaySize_;
        const std::size_t tap2 = (delayIndex_ + delaySize_ - tap2Samples_) % delaySize_;
        const double echoLeft = delayLeft_[tap1] * 0.70 + delayLeft_[tap2] * 0.50;
        const double echoRight = delayRight_[tap1] * 0.70 + delayRight_[tap2] * 0.50;
        delayDampLeft_ = delayLeft_[tap2] * (1.0 - kDelayDamping) + delayDampLeft_ * kDelayDamping;
        delayDampRight_ = delayRight_[tap2] * (1.0 - kDelayDamping) + delayDampRight_ * kDelayDamping;
        delayLeft_[delayIndex_] = static_cast<float>(inLeft[frame] + delayDampLeft_ * kDelayFeedback);
        delayRight_[delayIndex_] = static_cast<float>(inRight[frame] + delayDampRight_ * kDelayFeedback);
        delayIndex_ = (delayIndex_ + 1) % delaySize_;
        outLeft[frame] = static_cast<float>(echoLeft * kDelayWet);
        outRight[frame] = static_cast<float>(echoRight * kDelayWet);
      }
      return;
    }
    for (std::size_t frame = 0; frame < frames; ++frame) {
      preLeft_[preIndex_] = inLeft[frame];
      preRight_[preIndex_] = inRight[frame];
      const std::size_t read = (preIndex_ + 1) % preDelay_;
      const double delayedLeft = preLeft_[read];
      const double delayedRight = preRight_[read];
      preIndex_ = read;
      double wetLeft = 0.0;
      double wetRight = 0.0;
      for (std::size_t i = 0; i < combLeft_.size(); ++i) {
        wetLeft += combLeft_[i].process(delayedLeft);
        wetRight += combRight_[i].process(delayedRight);
      }
      wetLeft *= 0.25;
      wetRight *= 0.25;
      for (auto& allpass : allpassLeft_) wetLeft = allpass.process(wetLeft);
      for (auto& allpass : allpassRight_) wetRight = allpass.process(wetRight);
      outLeft[frame] = static_cast<float>(wetLeft * wetGain_);
      outRight[frame] = static_cast<float>(wetRight * wetGain_);
    }
  }

 private:
  struct Comb {
    std::vector<float> buffer;
    std::size_t index = 0;
    double feedback = 0.7;
    double damping = 0.25;
    double store = 0.0;
    void configure(double samples, double feedbackIn, double dampingIn) {
      buffer.assign(std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(samples))), 0.0F);
      feedback = feedbackIn;
      damping = dampingIn;
      reset();
    }
    void reset() noexcept {
      std::fill(buffer.begin(), buffer.end(), 0.0F);
      index = 0;
      store = 0.0;
    }
    double process(double input) noexcept {
      const double output = buffer[index];
      store = output * (1.0 - damping) + store * damping;
      buffer[index] = static_cast<float>(input + store * feedback);
      if (++index >= buffer.size()) index = 0;
      return output;
    }
  };
  struct Allpass {
    std::vector<float> buffer;
    std::size_t index = 0;
    double feedback = 0.5;
    void configure(double samples, double feedbackIn) {
      buffer.assign(std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(samples))), 0.0F);
      feedback = feedbackIn;
      reset();
    }
    void reset() noexcept {
      std::fill(buffer.begin(), buffer.end(), 0.0F);
      index = 0;
    }
    double process(double input) noexcept {
      const double stored = buffer[index];
      const double output = -input + stored;
      buffer[index] = static_cast<float>(input + stored * feedback);
      if (++index >= buffer.size()) index = 0;
      return output;
    }
  };

  double sampleRate_ = 44100.0;
  double wetGain_ = 0.70;
  bool delayMode_ = false;
  std::vector<float> delayLeft_;
  std::vector<float> delayRight_;
  std::size_t delaySize_ = 1;
  std::size_t delayIndex_ = 0;
  std::size_t tap1Samples_ = 1;
  std::size_t tap2Samples_ = 2;
  double delayDampLeft_ = 0.0;
  double delayDampRight_ = 0.0;
  std::size_t preDelay_ = 0;
  std::size_t preIndex_ = 0;
  std::vector<float> preLeft_;
  std::vector<float> preRight_;
  std::array<Comb, 4> combLeft_{};
  std::array<Comb, 4> combRight_{};
  std::array<Allpass, 2> allpassLeft_{};
  std::array<Allpass, 2> allpassRight_{};
};

GcDspRenderer::GcDspRenderer(const GcDspEngineConfig& config) : config_(config) {
  report_.push_back("GC DSP engine: " + std::to_string(config_.maxVoices) +
                    "-voice software pool (the AX voice count is unmeasured, docs/195; 64 stole voices in the "
                    "dense sections, docs/194 §194.13)");
  report_.push_back("GC envelopes: the hub ADSR lane fitted from the JAS volume oscillator (or its documented "
                    "default when the bank states none) shapes each voice; the piecewise vector curve is "
                    "approximated (docs/194 §194.11). The corpus's non-volume oscillators are 6 Pitch records in "
                    "TP (full-scale attack/sustain, a release contour below it) and no Pan/FX; they are carried "
                    "and named, not sounded, because the Pitch level's unit is unmeasured (docs/194 §194.7)");
  if (config_.auxReverb) {
    char room[320] = {};
    if (config_.auxEffect == GcDspEngineConfig::AuxEffect::Delay) {
      std::snprintf(room, sizeof(room),
                    "GC AX AUX delay: clean-room stand-in (taps 220/330 ms, feedback 0.35, wet 0.55, send %.2f, "
                    "per-track sends; the game's runtime effect is a delay for shop04 and the character is not in "
                    "the archive, docs/194 §194.13)",
                    config_.auxSend);
    } else {
      std::snprintf(room, sizeof(room),
                    "GC AX AUX reverb: clean-room stand-in room (pre-delay %.1f ms, feedback %.2f, damping %.2f, "
                    "wet %.2f, send %.2f; the game's AXFX parameters are not in the archive, docs/194 §194.13)",
                    config_.auxRoomPreDelayMs, config_.auxRoomFeedback, config_.auxRoomDamping,
                    config_.auxRoomWetGain, config_.auxSend);
    }
    report_.push_back(room);
  } else {
    report_.push_back("GC AX AUX reverb: disabled for this engine (dry); the game's AXFX parameters are not in "
                      "the archive (docs/194 §194.13)");
  }
}

GcDspRenderer::~GcDspRenderer() = default;

bool GcDspRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  report_.erase(report_.begin() + std::min<std::size_t>(3, report_.size()), report_.end());
  if (config_.material == nullptr || config_.material->samples.empty()) {
    if (error != nullptr) *error = "the GC DSP engine has no native material (no decoded ADPCM4 sample)";
    return false;
  }
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = std::max(1, config_.maxVoices);
  engineConfig.masterVolume = config_.masterVolume;  // calibrated against the in-game capture; the GC mix clips at 1.0
  engineConfig.weightedAuxSend = true;  // the GC/Wii AUX bus follows each track's source send (register 2)
  engineConfig.auxStandInSend = config_.auxStandInSend;
  engineConfig.targetDriver = config_.targetDriver;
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
  if (config_.auxReverb) {
    auxRoom_ = std::make_unique<GcAuxRoom>();
    auxRoom_->configure(static_cast<double>(config_.sampleRate), config_.auxRoomPreDelayMs,
                        config_.auxRoomFeedback, config_.auxRoomDamping, config_.auxRoomWetGain,
                        config_.auxEffect == GcDspEngineConfig::AuxEffect::Delay);
  } else {
    auxRoom_.reset();
  }
  report_.push_back("GC DSP engine: " + std::to_string(engineConfig.samples.size()) +
                    " native sample(s), " + std::to_string(engine_.plannedNotesWithSample()) + "/" +
                    std::to_string(engine_.plannedNotes()) + " planned note(s) resolve to a sample");
  if (engine_.status().notesKeyClamped != 0) {
    report_.push_back(std::to_string(engine_.status().notesKeyClamped) +
                      " note(s) outside every key region were clamped to the nearest region (JAudio law)");
  }
  return true;
}

void GcDspRenderer::reset() noexcept {
  engine_.reset();
  if (auxRoom_ != nullptr) auxRoom_->reset();
}
void GcDspRenderer::releaseAll() noexcept { engine_.releaseAll(); }

void GcDspRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  // THE TRANSPORT'S REVERB BUTTONS (the Player's law; see Renderer::setReverbBypassed): bypass hears the dry
  // mix only (the AUX room is not fed, so its tail freezes), solo sounds the AUX return only.
  const bool reverbSolo = reverbSoloed_.load(std::memory_order_relaxed);
  const bool reverbBypass = reverbBypassed_.load(std::memory_order_relaxed);
  const bool auxAudible = auxRoom_ != nullptr && (reverbSolo || !reverbBypass);
  if (!auxAudible || left == nullptr || right == nullptr || frames == 0) {
    engine_.render(left, right, frames);
    // SOLO WITH NO ROOM (a dry-only config): the wet-only request has nothing to sound, so the block is
    // silence rather than the dry mix — the same answer the Player's wet-only branch gives without a unit.
    if (reverbSolo && left != nullptr && right != nullptr && frames != 0) {
      std::fill_n(left, frames, 0.0F);
      std::fill_n(right, frames, 0.0F);
    }
    return;
  }
  if (sendLeft_.size() < frames) {
    sendLeft_.resize(frames);
    sendRight_.resize(frames);
    wetLeft_.resize(frames);
    wetRight_.resize(frames);
  }
  // THE AUX BUS: the engine taps every voice BEFORE the main volume; the room's return is added to the dry output
  // at the same main-volume gain (0.5, matching engineConfig.masterVolume) and scaled by the named stand-in send.
  engine_.renderWithSend(left, right, sendLeft_.data(), sendRight_.data(), frames);
  auxRoom_->process(sendLeft_.data(), sendRight_.data(), wetLeft_.data(), wetRight_.data(), frames);
  const float returnGain = static_cast<float>(config_.auxSend * config_.masterVolume);
  for (std::size_t frame = 0; frame < frames; ++frame) {
    // SOLO SOUNDS THE WET ONLY (the Player's mix law): the dry voices are muted for as long as the button is held.
    if (reverbSolo) {
      left[frame] = std::clamp(wetLeft_[frame] * returnGain, -1.0F, 1.0F);
      right[frame] = std::clamp(wetRight_[frame] * returnGain, -1.0F, 1.0F);
    } else {
      left[frame] = std::clamp(left[frame] + wetLeft_[frame] * returnGain, -1.0F, 1.0F);
      right[frame] = std::clamp(right[frame] + wetRight_[frame] * returnGain, -1.0F, 1.0F);
    }
  }
}

std::uint64_t GcDspRenderer::frameAtTick(std::int32_t tick) const noexcept { return engine_.frameAtTick(tick); }

std::int32_t GcDspRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return engine_.tickAtFrame(frame);
}

double GcDspRenderer::tickAtFrameF(double frame) const noexcept { return engine_.tickAtFrameF(frame); }

double GcDspRenderer::secondsAtTick(std::int32_t tick) const noexcept { return engine_.secondsAtTick(tick); }

double GcDspRenderer::bpmAtTick(std::int32_t tick) const noexcept { return engine_.bpmAtTick(tick); }

std::int32_t GcDspRenderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t GcDspRenderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView GcDspRenderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus GcDspRenderer::status() const noexcept { return makeStatus(engine_.status()); }

std::size_t GcDspRenderer::voiceCapacity() const noexcept {
  return static_cast<std::size_t>(std::max(1, config_.maxVoices));
}

std::size_t GcDspRenderer::nativeSamples() const noexcept {
  return config_.material == nullptr ? 0 : config_.material->samples.size();
}

std::size_t GcDspRenderer::plannedNotes() const noexcept { return engine_.plannedNotes(); }

std::size_t GcDspRenderer::plannedNotesWithSample() const noexcept {
  return engine_.plannedNotesWithSample();
}

}  // namespace akseq::play
