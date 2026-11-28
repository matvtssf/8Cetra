// Akao Sequencer — the software-mixer renderer implementation. See the header for the contract and the named limits.

#include "akseq/play/software_mixer_renderer.h"

#include "akseq/play/sdsp_engine.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace akseq::play {
namespace {

constexpr std::size_t kPsxAdpcmBlockBytes = 16;
constexpr std::size_t kPsxAdpcmBlockSamples = 28;

// THE IT FILTER RAMP (docs/221 §8). IT bakes a cutoff/resonance step per tick, and the direct-form
// `ResonantFilter` receives each step as one coefficient jump - the "crumpled paper" heard during a sweep. The
// hub lane is tick-domain, but the engine's filter events are frame-domain, so this expands each IT lane
// segment into small frame steps (about 1.5 ms at 44.1 kHz) and hands the result to the engine's public
// `setFilterEvents`. The model, the tabs and the exported module are untouched; only the software mixer's own
// engine gets the ramp. `setFilterEvents` is what the N64 renderer already uses for its filter moves, so this
// is the same engine seam, not a second filter.
constexpr std::uint64_t kItFilterRampFrames = 8;

std::vector<SdspEngine::FilterEvent> itFilterRamp(const HubSchedule& schedule,
                                                  const SdspEngine& engine) {
  std::vector<SdspEngine::FilterEvent> events;
  for (const ScheduleTrack& track : schedule.tracks) {
    if (track.filters.empty()) continue;
    std::vector<hub::HubFilterPoint> points = track.filters;
    std::stable_sort(points.begin(), points.end(),
                     [](const hub::HubFilterPoint& a, const hub::HubFilterPoint& b) {
                       return a.tick < b.tick;
                     });
    for (std::size_t i = 0; i < points.size(); ++i) {
      const hub::HubFilterPoint& point = points[i];
      const std::uint64_t frame = engine.frameAtTick(point.tick);
      if (i > 0) {
        const hub::HubFilterPoint& previous = points[i - 1];
        const std::uint64_t previousFrame = engine.frameAtTick(previous.tick);
        if (frame > previousFrame) {
          const int previousAmount = static_cast<int>(std::lround(previous.resonance * 127.0));
          const int targetAmount = static_cast<int>(std::lround(point.resonance * 127.0));
          for (std::uint64_t at = previousFrame + kItFilterRampFrames; at < frame;
               at += kItFilterRampFrames) {
            const double fraction = static_cast<double>(at - previousFrame) /
                                    static_cast<double>(frame - previousFrame);
            SdspEngine::FilterEvent between;
            between.frame = at;
            between.track = track.id;
            between.amount = static_cast<int>(std::lround(
                static_cast<double>(previousAmount) +
                (static_cast<double>(targetAmount) - static_cast<double>(previousAmount)) * fraction));
            between.enabled = previous.enabled;
            if (previous.cutoffHz > 0.0 && point.cutoffHz > 0.0) {
              between.cutoffHz =
                  previous.cutoffHz * std::pow(point.cutoffHz / previous.cutoffHz, fraction);
            } else {
              between.cutoffSemitones = previous.cutoffSemitones +
                                        (point.cutoffSemitones - previous.cutoffSemitones) * fraction;
            }
            events.push_back(between);
          }
        }
      }
      SdspEngine::FilterEvent event;
      event.frame = frame;
      event.track = track.id;
      event.cutoffHz = point.cutoffHz;
      event.cutoffSemitones = point.cutoffSemitones;
      event.amount = static_cast<int>(std::lround(point.resonance * 127.0));
      event.enabled = point.enabled;
      events.push_back(event);
    }
  }
  return events;
}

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
  // THE IT FILTER'S HEADROOM (docs/221 §8). The resonant filter's source law carries a fixed-point trim:
  // at low resonance it is >1 (1.63 at amount 0, ~1.26 at the rocksolid 48), so a filtered IT mix used to
  // reach full scale and hard-clip at the engine's output stage. Measured on rocksolid: the filtered path
  // peaked at 1.000 and clipped 34 samples in 2 s (about 17 a second - the audible "click click click"),
  // while the same song with no filter lane peaked at 0.885 and never clipped. The software mixer therefore
  // leaves 15% headroom for an IT plan that actually carries filter points, so the filter can be loud without
  // the output stage saturating; a plan with no filter keeps the caller's volume untouched.
  bool hasFilterLane = false;
  for (const ScheduleTrack& track : schedule.tracks) {
    if (!track.filters.empty()) {
      hasFilterLane = true;
      break;
    }
  }
  if (schedule.sourceDriver == "it" && hasFilterLane) {
    engineConfig.masterVolume *= 0.85;
  }
  outputMasterVolume_ = engineConfig.masterVolume;
  engineConfig.targetDriver = config_.targetDriver;
  engineConfig.samples = material_.sources;
  const bool configured = engine_.configure(engineConfig, schedule, error);
  if (configured && schedule.sourceDriver == "it") {
    std::vector<SdspEngine::FilterEvent> events = itFilterRamp(schedule, engine_);
    if (!events.empty()) engine_.setFilterEvents(std::move(events));
  }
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
