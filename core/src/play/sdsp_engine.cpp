// Akao Sequencer — the first native S-DSP renderer slice (docs/189 P3a). See sdsp_engine.h.

#include "akseq/play/sdsp_engine.h"

#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

namespace akseq::play {
namespace {

// The hub sample's own rate/key are the pitch reference when the projection carried them; otherwise the S-DSP's
// documented 32 kHz / key 60 (the engine's default is stated, never silently guessed from the BRR bytes).
constexpr double kSdspRate = 32000.0;
constexpr int kDefaultRootKey = 60;

std::optional<int> ordinalOfSampleId(const std::string& id) {
  const std::size_t colon = id.rfind(':');
  if (colon == std::string::npos || colon + 1 >= id.size()) return std::nullopt;
  int value = 0;
  for (std::size_t i = colon + 1; i < id.size(); ++i) {
    if (id[i] < '0' || id[i] > '9') return std::nullopt;
    value = value * 10 + (id[i] - '0');
    if (value > 100000) return std::nullopt;
  }
  return value;
}

}  // namespace

// TEMPO MAP (plan ticks -> host frames). One piecewise-constant BPM segment per tempo point; the tick grid is the
// schedule's own (docs/154 D-hub-1: keep the source's base). Defined here so both directions use one walk.
std::uint64_t SdspEngine::frameAtTick(std::int32_t tick) const noexcept {
  if (tick <= 0) return 0;
  const double ppqn = static_cast<double>(schedule_.ticksPerQuarter > 0 ? schedule_.ticksPerQuarter : 48);
  const double rate = static_cast<double>(config_.sampleRate);
  const auto bpmAt = [&](std::int32_t t) {
    double bpm = 120.0;
    for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
      if (point.tick > t) break;
      if (point.bpm > 0.0) bpm = point.bpm;
    }
    return bpm;
  };
  double frames = 0.0;
  std::int32_t at = 0;
  double bpm = bpmAt(0);
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick <= 0 || point.tick > tick) continue;
    frames += (static_cast<double>(point.tick - at) * 60.0 / (bpm * ppqn)) * rate;
    at = point.tick;
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  frames += (static_cast<double>(tick - at) * 60.0 / (bpm * ppqn)) * rate;
  return static_cast<std::uint64_t>(std::max(0.0, std::round(frames)));
}

std::int32_t SdspEngine::tickAtFrame(std::uint64_t frame) const noexcept {
  std::int32_t lo = 0;
  std::int32_t hi = schedule_.lengthTicks > 0 ? schedule_.lengthTicks : 1;
  // A bounded binary search over the monotone tick->frame map; the plan's length is the upper bound.
  while (lo < hi) {
    const std::int32_t mid = lo + (hi - lo + 1) / 2;
    if (frameAtTick(mid) <= frame) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo;
}

SdspEngine::SdspEngine() = default;
SdspEngine::~SdspEngine() = default;

std::size_t SdspEngine::voiceCount() const noexcept { return voices_.size(); }

bool SdspEngine::configure(const SdspEngineConfig& config, const HubSchedule& schedule,
                           std::string* error) {
  const auto fail = [&](const std::string& sentence) {
    if (error != nullptr) *error = "sdsp engine: " + sentence;
    return false;
  };
  if (config.sampleRate < 8000) return fail("the host sample rate must be at least 8000 Hz");
  if (config.maxVoices <= 0) return fail("maxVoices must be positive");
  if (!validateHubSchedule(schedule, nullptr)) return fail("the plan failed validateHubSchedule");

  config_ = config;
  schedule_ = schedule;
  status_ = SdspEngineStatus{};
  renderedFrames_ = 0;
  noteOns_.clear();
  noteOffs_.clear();
  nextNoteOn_ = 0;
  nextNoteOff_ = 0;

  // ---- the sample set: decode once, keep the loop the caller's DIR says ---------------------------------
  samples_.clear();
  samples_.reserve(config_.samples.size());
  for (const SdspSampleSource& source : config_.samples) {
    DecodedSample decoded;
    const BrrStream stream = decodeBrr(source.brr);
    decoded.pcm = stream.pcm;
    decoded.looping = source.looped && stream.ended && !stream.pcm.empty();
    if (decoded.looping) {
      const std::size_t loopSample = source.loopBlock * 16;
      decoded.loopStart = std::min(loopSample, stream.pcm.size() > 1 ? stream.pcm.size() - 2 : 0);
      decoded.loopEnd = stream.pcm.size();
      if (decoded.loopEnd <= decoded.loopStart + 1) decoded.looping = false;
    }
    decoded.sourceRate = kSdspRate;
    decoded.rootKey = kDefaultRootKey;
    samples_.push_back(std::move(decoded));
  }
  // The hub's own sample rows are the pitch/rate reference when they exist for this ordinal.
  for (const hub::HubSample& sample : schedule_.samples) {
    const std::optional<int> ordinal = ordinalOfSampleId(sample.id);
    if (!ordinal.has_value() || *ordinal < 0 || static_cast<std::size_t>(*ordinal) >= samples_.size()) continue;
    DecodedSample& decoded = samples_[static_cast<std::size_t>(*ordinal)];
    if (sample.sampleRate > 0) decoded.sourceRate = static_cast<double>(sample.sampleRate);
    decoded.rootKey = sample.rootKey;
  }

  // ---- schedule the notes: resolve the sample, the track's ADSR lane and its volume control --------------
  std::uint64_t nextNoteId = 1;
  for (const ScheduleTrack& track : schedule_.tracks) {
    for (const ScheduleNote& note : track.notes) {
      NoteOn on;
      on.frame = frameAtTick(note.startTick);
      on.noteId = nextNoteId++;
      on.pitch = note.pitch;
      on.gain = std::clamp(note.velocity, 0.0, 1.0);
      // The track's volume control in force at the note (the hub's 0..1 unit); a percussion/melodic distinction
      // does not change the sample resolution here — the instrument region does that.
      for (const hub::HubControlPoint& control : track.controls) {
        if (control.tick > note.startTick) break;
        if (control.param == hub::HubLevelParam::Volume) on.gain *= std::clamp(control.value, 0.0, 1.0);
      }
      // The ADSR lane in force at the note: the latest lane entry at or before its tick; a track with none gets
      // the engine's documented default (a short attack, a small decay to 0.8, a short release).
      for (const hub::HubAdsrLane& lane : track.envelopes) {
        if (lane.tick > note.startTick) break;
        on.attackSeconds = std::max(0.0, lane.attackSeconds);
        on.decaySeconds = std::max(0.0, lane.decaySeconds);
        on.sustainLevel = std::clamp(lane.sustainLevel, 0.0, 1.0);
        on.releaseSeconds = std::max(0.0, lane.releaseSeconds);
      }
      // The instrument's region for the note's key -> its sample identity -> the caller's ordinal.
      on.sampleIndex = -1;
      const int key = static_cast<int>(std::lround(note.pitch));
      for (const hub::HubInstrument& instrument : schedule_.instruments) {
        if (instrument.id != note.instrumentId) continue;
        for (const hub::HubRegion& region : instrument.regions) {
          if (key < region.lowKey || key > region.highKey) continue;
          if (const std::optional<int> ordinal = ordinalOfSampleId(region.sample);
              ordinal.has_value() && *ordinal >= 0 &&
              static_cast<std::size_t>(*ordinal) < samples_.size()) {
            on.sampleIndex = *ordinal;
          }
          break;
        }
        break;
      }
      noteOns_.push_back(on);
      NoteOff off;
      off.frame = frameAtTick(note.startTick + std::max<std::int32_t>(1, note.durationTicks));
      off.noteId = on.noteId;
      noteOffs_.push_back(off);
    }
  }
  std::stable_sort(noteOns_.begin(), noteOns_.end(),
                   [](const NoteOn& a, const NoteOn& b) { return a.frame < b.frame; });
  std::stable_sort(noteOffs_.begin(), noteOffs_.end(),
                   [](const NoteOff& a, const NoteOff& b) { return a.frame < b.frame; });
  voices_.assign(static_cast<std::size_t>(config_.maxVoices), Voice{});
  if (error != nullptr) error->clear();
  return true;
}

void SdspEngine::reset() noexcept {
  for (Voice& voice : voices_) voice = Voice{};
  nextNoteOn_ = 0;
  nextNoteOff_ = 0;
  renderedFrames_ = 0;
  status_ = SdspEngineStatus{};
}

void SdspEngine::startNote(const NoteOn& note) noexcept {
  if (note.sampleIndex < 0) {
    ++status_.missingSamples;
    return;
  }
  for (Voice& voice : voices_) {
    if (voice.active) continue;
    const DecodedSample& sample = samples_[static_cast<std::size_t>(note.sampleIndex)];
    voice = Voice{};
    voice.active = true;
    voice.noteId = note.noteId;
    voice.sampleIndex = note.sampleIndex;
    voice.gain = note.gain;
    voice.attackSeconds = note.attackSeconds;
    voice.decaySeconds = note.decaySeconds;
    voice.sustainLevel = note.sustainLevel;
    voice.releaseSeconds = note.releaseSeconds;
    voice.stage = Voice::Stage::Attack;
    voice.stageSeconds = 0.0;
    voice.envelope = 0.0;
    voice.position = 0.0;
    // The S-DSP's rate law: a sample plays at 2^((note-root)/12) of its own rate, resampled to the host.
    voice.step = (sample.sourceRate / static_cast<double>(config_.sampleRate)) *
                 std::pow(2.0, (note.pitch - static_cast<double>(sample.rootKey)) / 12.0);
    voice.step = std::clamp(voice.step, 1.0 / 64.0, 64.0);
    ++status_.notesStarted;
    return;
  }
  ++status_.notesDropped;
}

void SdspEngine::releaseNote(std::uint64_t noteId) noexcept {
  for (Voice& voice : voices_) {
    if (!voice.active || voice.noteId != noteId) continue;
    if (voice.stage == Voice::Stage::Release) return;
    voice.stage = Voice::Stage::Release;
    voice.stageSeconds = 0.0;
    return;
  }
}

void SdspEngine::applyEvents(std::uint64_t frameLimit) noexcept {
  while (nextNoteOff_ < noteOffs_.size() && noteOffs_[nextNoteOff_].frame <= frameLimit) {
    releaseNote(noteOffs_[nextNoteOff_].noteId);
    ++nextNoteOff_;
  }
  while (nextNoteOn_ < noteOns_.size() && noteOns_[nextNoteOn_].frame <= frameLimit) {
    startNote(noteOns_[nextNoteOn_]);
    ++nextNoteOn_;
  }
}

void SdspEngine::renderVoice(Voice& voice, float* left, float* right) noexcept {
  const DecodedSample& sample = samples_[static_cast<std::size_t>(voice.sampleIndex)];
  if (sample.pcm.size() < 2) {
    voice.active = false;
    ++status_.notesEnded;
    return;
  }
  const std::size_t index = static_cast<std::size_t>(voice.position);
  if (index + 1 >= sample.pcm.size()) {
    if (sample.looping) {
      const double length = static_cast<double>(sample.loopEnd - sample.loopStart);
      voice.position = static_cast<double>(sample.loopStart) +
                       std::fmod(voice.position - static_cast<double>(sample.loopStart), length);
      return;
    }
    voice.active = false;
    ++status_.notesEnded;
    return;
  }
  const std::size_t next = index + 1 < sample.pcm.size() ? index + 1 : index;
  const double fraction = voice.position - static_cast<double>(index);
  const double interpolated = static_cast<double>(sample.pcm[index]) * (1.0 - fraction) +
                              static_cast<double>(sample.pcm[next]) * fraction;
  const double value = (interpolated / 32768.0) * voice.envelope * voice.gain * config_.masterVolume;
  *left += static_cast<float>(value);
  *right += static_cast<float>(value);
}

void SdspEngine::render(float* left, float* right, std::size_t frames) noexcept {
  if (left == nullptr || right == nullptr) return;
  const double hostRate = static_cast<double>(config_.sampleRate);
  for (std::size_t frame = 0; frame < frames; ++frame) {
    applyEvents(renderedFrames_);
    for (Voice& voice : voices_) {
      if (!voice.active) continue;
      // ---- the envelope, advanced one host sample (seconds-based; the chip-rate law is the next increment) ----
      const double dt = 1.0 / hostRate;
      switch (voice.stage) {
        case Voice::Stage::Attack:
          voice.envelope = voice.attackSeconds <= 0.0 ? 1.0
                                                      : std::min(1.0, voice.envelope + dt / voice.attackSeconds);
          if (voice.envelope >= 1.0) {
            voice.stage = Voice::Stage::Decay;
            voice.stageSeconds = 0.0;
          }
          break;
        case Voice::Stage::Decay: {
          const double span = std::max(1e-4, voice.decaySeconds);
          voice.envelope = std::max(voice.sustainLevel, 1.0 - (1.0 - voice.sustainLevel) * (voice.stageSeconds / span));
          voice.stageSeconds += dt;
          if (voice.stageSeconds >= span) voice.stage = Voice::Stage::Sustain;
          break;
        }
        case Voice::Stage::Sustain:
          voice.envelope = voice.sustainLevel;
          break;
        case Voice::Stage::Release: {
          const double span = std::max(1e-4, voice.releaseSeconds);
          // A released note decays exponentially over its release time (reachable to silence, unlike a linear ramp
          // that would either stop early or never reach zero in fixed point).
          voice.envelope *= std::max(0.0, 1.0 - dt / span);
          if (voice.envelope <= 0.001) {
            voice.active = false;
            ++status_.notesEnded;
            continue;
          }
          break;
        }
        default:
          voice.active = false;
          ++status_.notesEnded;
          continue;
      }
      renderVoice(voice, left + frame, right + frame);
      voice.position += voice.step;
    }
    ++renderedFrames_;
  }
  std::size_t active = 0;
  for (const Voice& voice : voices_) {
    if (voice.active) ++active;
  }
  status_.activeVoices = active;
}

}  // namespace akseq::play
