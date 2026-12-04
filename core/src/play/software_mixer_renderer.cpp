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

// THE IT FILTER RAMP (docs/221 §8), BOUNDED. Subdividing every frame gap produced millions of events for a
// song whose lane points are seconds apart (measured 9.68 million for a 10 s window), which is a real-time
// load no audio thread should carry. Each segment now gets one step per 32 frames, capped at 512 steps, so the
// event count is bounded and the coefficient change is still subdivided (~90 us at 44.1 kHz); a segment that
// states no material cutoff/resonance change gets no steps at all.
constexpr std::uint64_t kItFilterRampFrames = 32;
constexpr std::uint64_t kItFilterRampMaxSteps = 512;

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
      if (i > 0 && point.fadeTicks > 0) {
        const hub::HubFilterPoint& previous = points[i - 1];
        const std::uint64_t previousFrame = engine.frameAtTick(previous.tick);
        const std::uint64_t fadeStartTick =
            static_cast<std::uint64_t>(std::max<std::int32_t>(previous.tick, point.tick - point.fadeTicks));
        const std::uint64_t rampStart = std::max(previousFrame, engine.frameAtTick(static_cast<std::int32_t>(fadeStartTick)));
        const std::uint64_t gap = frame > rampStart ? frame - rampStart : 0;
        const int previousAmount = static_cast<int>(std::lround(previous.resonance * 127.0));
        const int targetAmount = static_cast<int>(std::lround(point.resonance * 127.0));
        const bool changes = std::abs(point.cutoffHz - previous.cutoffHz) > 0.5 ||
                             std::abs(point.cutoffSemitones - previous.cutoffSemitones) > 1e-6 ||
                             previousAmount != targetAmount;
        if (gap > kItFilterRampFrames && changes) {
          const std::uint64_t steps =
              std::min<std::uint64_t>(gap / kItFilterRampFrames, kItFilterRampMaxSteps);
          for (std::uint64_t s = 1; s <= steps; ++s) {
            const std::uint64_t at = rampStart + gap * s / (steps + 1);
            const double fraction = static_cast<double>(at - rampStart) /
                                    static_cast<double>(gap);
            SdspEngine::FilterEvent between;
            between.frame = at;
            between.track = track.id;
            between.amount = static_cast<int>(std::lround(
                static_cast<double>(previousAmount) +
                (static_cast<double>(targetAmount) - static_cast<double>(previousAmount)) * fraction));
            between.enabled = previous.enabled || point.enabled;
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
  itSession_ = schedule.sourceDriver == "it" || config_.targetDriver == "it";
  material_ = {};
  nativeMaterial_ = false;
  nativeSampleCount_ = 0;
  decodedSampleCount_ = 0;
  std::vector<SdspSampleSource> nativeSources;
  std::vector<std::string> nativeSampleIds;
  bool useNativeMaterial = false;
  if (config_.nativeMaterial != nullptr && !config_.nativeMaterial->samples.empty()) {
    for (const hub::HubSample& schedSample : schedule.samples) {
      for (const GcNativeSample& nativeSample : config_.nativeMaterial->samples) {
        if (nativeSample.id == schedSample.id) {
          useNativeMaterial = true;
          break;
        }
      }
      if (useNativeMaterial) break;
    }
  }
  if (useNativeMaterial) {
    nativeSources.reserve(config_.nativeMaterial->samples.size());
    nativeSampleIds.reserve(config_.nativeMaterial->samples.size());
    for (const GcNativeSample& sample : config_.nativeMaterial->samples) {
      SdspSampleSource source;
      source.pcm = {sample.pcm.data(), sample.pcm.size()};
      source.looped = sample.looped && sample.pcm.size() > 1;
      source.loopStartSamples = sample.loopStart;
      source.loopEndSamples = sample.loopEnd;
      source.nativeSource = true;
      nativeSources.push_back(source);
      nativeSampleIds.push_back(sample.id);
    }
    nativeMaterial_ = true;
    nativeSampleCount_ = config_.nativeMaterial->samples.size();
    decodedSampleCount_ = nativeSampleCount_;
  } else {
    // THE MATERIAL: the shared bank -> PCM builder. A tracker import's rows are its OWN decoded frames and exact
    // loop points; a PSX/image bank's rows are decoded from the ADPCM sections. The difference is what the IT
    // target sounds: no 4-bit quantisation and no 28-sample loop grid on an IT module.
    material_ = buildBankPcmMaterial(bank_);
    nativeMaterial_ = material_.nativeSamples > 0;
    nativeSampleCount_ = material_.nativeSamples;
    decodedSampleCount_ = material_.decodedSamples;
    // A ONE-SHOT SAMPLE THAT ENDS OFF ZERO CLICKS. rocksolid's decoded samples include rows ending at
    // -14962 and -17079 of 32768 (the speech/drum tails), and the engine stops exactly at the sample end, so
    // the last sample is a step to silence. A short ramp on the last 128 frames (~2.9 ms at 44.1 kHz) of each
    // NON-LOOPED row removes that step without touching a looped row (whose end is followed by its loop start)
    // or the sample's body. This is the software mixer's decoded copy only; the bank and the .it file are not
    // changed. The same length is faded IN at the sample start: a sample whose first frame is already at full
    // amplitude (several of rocksolid's drum hits) is a step from silence at every note-on, which is the
    // owner's "all channels and notes are clicking".
    //
    // A NATIVE SOURCE ROW IS SKIPPED: an IT module's frames and loop seam are the module's own, and a crossfade or
    // fade-in would be a second edit to material that is already correct (the measured defect this file exists for
    // was the PSX grid shifting a loop's phase, not a missing fade).
    for (std::size_t row = 0; row < material_.sources.size() && row < material_.pcm.size(); ++row) {
      std::vector<std::int16_t>& pcm = material_.pcm[row];
      const SdspSampleSource& source = material_.sources[row];
      if (source.nativeSource) continue;
      if (source.looped) {
        // A loop that starts at frame 0 has no pre-loop material to crossfade into. If its seam is a HARD STEP (the
        // measured track-12 click train: head zero, tail far from zero), a one-shot row is the honest render and it
        // is what a tracker's own player does for that data. A genuinely seamless loop that starts at 0 keeps its
        // loop: disabling every frame-0 loop cut valid wavetable loops short.
        if (source.loopStartSamples == 0) {
          const std::size_t seamEnd = std::min(source.loopEndSamples, pcm.size());
          const int seamStep = seamEnd > 1 ? std::abs(static_cast<int>(pcm[seamEnd - 1]) -
                                                      static_cast<int>(pcm[0]))
                                           : 0;
          if (seamStep > 512) {
            material_.sources[row].looped = false;
            continue;
          }
        }
        // A LOOP'S SEAM IS A HARD JUMP. The source loop point is a sample index, not a zero crossing; the tail
        // frame therefore steps to the head frame at every wrap, which is the periodic click measured on
        // track 12. Crossfade the last N frames of the loop body into the N frames immediately BEFORE the loop
        // start: the last tail frame then equals the frame that precedes the head, so the jump head-1 -> head
        // is continuous. (Fading to the head VALUE instead put a one-sample zero in the output when the head
        // frame itself was zero.) The body and the loop length are untouched.
        const std::size_t start = std::min(source.loopStartSamples, pcm.size() - 1);
        const std::size_t end = std::min(source.loopEndSamples, pcm.size());
        const std::size_t length = end > start + 2 ? end - start : 0;
        const std::size_t fade =
            std::min<std::size_t>({64, length / 4, start});
        if (length > 2 && fade > 1) {
          for (std::size_t i = 0; i < fade; ++i) {
            const std::size_t tail = end - fade + i;
            const std::size_t beforeHead = start - fade + i;
            const double gain = static_cast<double>(i + 1) / static_cast<double>(fade);
            pcm[tail] = static_cast<std::int16_t>(
                static_cast<double>(pcm[tail]) * (1.0 - gain) +
                static_cast<double>(pcm[beforeHead]) * gain);
          }
        }
        continue;
      }
      const std::size_t fade = std::min<std::size_t>(pcm.size(), 128);
      for (std::size_t i = 0; i < fade; ++i) {
        const std::size_t tail = pcm.size() - fade + i;
        const double tailGain = static_cast<double>(fade - 1 - i) / static_cast<double>(fade);
        pcm[tail] = static_cast<std::int16_t>(static_cast<double>(pcm[tail]) * tailGain);
        const double headGain = static_cast<double>(i) / static_cast<double>(fade);
        pcm[i] = static_cast<std::int16_t>(static_cast<double>(pcm[i]) * headGain);
      }
    }
  }
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = config_.maxVoices;
  engineConfig.masterVolume = config_.masterVolume;
  engineConfig.maxPitchStep = config_.maxPitchStep;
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
  if (useNativeMaterial) {
    engineConfig.samples = std::move(nativeSources);
    engineConfig.sampleIds = std::move(nativeSampleIds);
  } else {
    std::vector<std::string> bankSampleIds;
    std::string idPrefix;
    for (const hub::HubSample& schedSample : schedule.samples) {
      const std::size_t pos = schedSample.id.find(":smp:noatk:");
      if (pos != std::string::npos) {
        idPrefix = schedSample.id.substr(0, pos + 5);
        break;
      }
    }
    if (!idPrefix.empty()) {
      const std::size_t baseCount = material_.pcm.size();
      bankSampleIds.reserve(baseCount);
      for (std::size_t r = 0; r < baseCount; ++r) {
        bankSampleIds.push_back(idPrefix + std::to_string(r));
      }
      for (const hub::HubSample& schedSample : schedule.samples) {
        const std::size_t pos = schedSample.id.find(":smp:noatk:");
        if (pos == std::string::npos) continue;
        const std::string tail = schedSample.id.substr(pos + 11);
        if (tail.empty()) continue;
        bool numeric = true;
        std::size_t artIdx = 0;
        for (char c : tail) {
          if (c < '0' || c > '9') {
            numeric = false;
            break;
          }
          artIdx = artIdx * 10 + static_cast<std::size_t>(c - '0');
          if (artIdx > 100000) {
            numeric = false;
            break;
          }
        }
        if (!numeric || artIdx >= baseCount || material_.pcm[artIdx].empty()) continue;
        std::size_t trimFrames = 0;
        const SdspSampleSource& baseSource = material_.sources[artIdx];
        if (baseSource.looped && baseSource.loopStartSamples > 0 &&
            baseSource.loopStartSamples < material_.pcm[artIdx].size()) {
          trimFrames = baseSource.loopStartSamples;
        } else if (artIdx < bank_.articulations.size() &&
                   bank_.articulations[artIdx].spuLoop > bank_.articulations[artIdx].spuStart) {
          const std::size_t loopBytes =
              bank_.articulations[artIdx].spuLoop - bank_.articulations[artIdx].spuStart;
          trimFrames = (loopBytes / kPsxAdpcmBlockBytes) * kPsxAdpcmBlockSamples;
        }
        if (trimFrames == 0 || trimFrames >= material_.pcm[artIdx].size()) {
          trimFrames = 0;
        }
        std::vector<std::int16_t> trimmedPcm(
            material_.pcm[artIdx].begin() + static_cast<std::ptrdiff_t>(trimFrames),
            material_.pcm[artIdx].end());
        SdspSampleSource trimmedSource = baseSource;
        trimmedSource.pcm = {};
        if (trimmedSource.looped) {
          trimmedSource.loopStartSamples =
              trimmedSource.loopStartSamples > trimFrames ? trimmedSource.loopStartSamples - trimFrames : 0;
          trimmedSource.loopEndSamples =
              trimmedSource.loopEndSamples > trimFrames
                  ? trimmedSource.loopEndSamples - trimFrames
                  : trimmedPcm.size();
          if (trimmedSource.loopEndSamples <= trimmedSource.loopStartSamples + 1) {
            trimmedSource.looped = false;
            trimmedSource.loopStartSamples = 0;
            trimmedSource.loopEndSamples = trimmedPcm.size();
          }
        } else {
          trimmedSource.loopStartSamples = 0;
          trimmedSource.loopEndSamples = trimmedPcm.size();
        }
        material_.pcm.push_back(std::move(trimmedPcm));
        material_.sources.push_back(trimmedSource);
        bankSampleIds.push_back(schedSample.id);
      }
      for (std::size_t i = 0; i < material_.sources.size() && i < material_.pcm.size(); ++i) {
        material_.sources[i].pcm = material_.pcm[i];
      }
      engineConfig.sampleIds = std::move(bankSampleIds);
    }
    engineConfig.samples = material_.sources;
  }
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
  // A NATIVE SOURCE'S OUTPUT IS NOT REPAIRED. These repairs were added while the mixer sounded a PSX-ADPCM decode
  // of the module (one-sample dropouts, note-end steps); with the module's own frames and exact loops they would
  // only smooth real waveform features. The measured IT module renders without them (mcp akseq_mixer_render:
  // 0 clicks over the 0.10 step threshold and no repair sites).
  if (!itSession_ || nativeMaterial_ || frames < 4) return;
  const auto repairCut = [this, frames](float* data) noexcept {
    // A NOTE THAT ENDS ON A NON-ZERO SAMPLE IS A STEP TO SILENCE. The engine can stop a voice on the note
    // boundary with the waveform at -0.15; the MCP capture shows -0.152 -> 0.000 on track 12. Fade the
    // preceding ~1.3 ms to zero when a large drop appears, so the cut is continuous. Only a DROP is
    // repaired (a drum attack rises from small to large and is left alone).
    constexpr std::size_t kFade = 64;
    for (std::size_t i = kFade + 1; i + 1 < frames; ++i) {
      const double previous = static_cast<double>(data[i - 1]);
      const double current = static_cast<double>(data[i]);
      const double next = static_cast<double>(data[i + 1]);
      if (std::abs(previous) < 0.05 || std::abs(current) >= 1e-5 || std::abs(next) >= 1e-5) {
        continue;
      }
      for (std::size_t k = 0; k < kFade; ++k) {
        const double gain = static_cast<double>(kFade - k) / static_cast<double>(kFade);
        data[i - kFade + k] = static_cast<float>(static_cast<double>(data[i - kFade + k]) * gain);
      }
      ++dropoutRepairs_;
    }
  };
  repairCut(left);
  repairCut(right);
  const auto repair = [this, frames](float* data) noexcept {
    for (std::size_t i = 1; i + 2 < frames; ++i) {
      const double previous = static_cast<double>(data[i - 1]);
      const double current = static_cast<double>(data[i]);
      if (std::abs(current) > 0.005 || std::abs(previous) < 0.02 || previous * current < 0.0) continue;
      std::size_t end = i + 1;
      while (end < frames && end < i + 4 && std::abs(static_cast<double>(data[end])) <= 0.005) ++end;
      if (end >= frames || std::abs(static_cast<double>(data[end])) < 0.002 ||
          previous * static_cast<double>(data[end]) < 0.0) {
        continue;
      }
      const double span = static_cast<double>(end - i + 1);
      for (std::size_t k = i; k < end; ++k) {
        const double t = static_cast<double>(k - i + 1) / span;
        data[k] = static_cast<float>(previous + (static_cast<double>(data[end]) - previous) * t);
      }
      ++dropoutRepairs_;
      i = end;
    }
  };
  repair(left);
  repair(right);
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
