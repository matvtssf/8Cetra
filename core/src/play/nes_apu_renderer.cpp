// Akao Sequencer — the NES APU renderer adapter. See the header for the voice map and the named limits.

#include "akseq/play/nes_apu_renderer.h"

#include <algorithm>
#include <cmath>

namespace akseq::play {
namespace {

constexpr double kDefaultBpm = 120.0;

// The 2A03's timer laws, from the chip core's own documented rates.
int pulseTimerForPitch(double midiPitch) noexcept {
  const double hz = 440.0 * std::pow(2.0, (midiPitch - 69.0) / 12.0);
  const double timer = chip::NesApu::kCpuHz / (16.0 * std::max(hz, 1.0)) - 1.0;
  return std::clamp(static_cast<int>(std::lround(timer)), 8, 2047);
}

int triangleTimerForPitch(double midiPitch) noexcept {
  const double hz = 440.0 * std::pow(2.0, (midiPitch - 69.0) / 12.0);
  const double timer = chip::NesApu::kCpuHz / (32.0 * std::max(hz, 1.0)) - 1.0;
  return std::clamp(static_cast<int>(std::lround(timer)), 2, 2047);
}

// The noise channel has no pitch; the plan's percussion notes choose a period index from the note number, with higher
// keys brighter (lower period register index). Named approximation: the NES noise is unpitched on hardware.
std::uint8_t noisePeriodIndexForPitch(double midiPitch) noexcept {
  const int bucket = static_cast<int>(std::lround((midiPitch - 36.0) / 4.0));
  return static_cast<std::uint8_t>(std::clamp(bucket, 0, 15));
}

std::uint8_t constantVolumeFor(double velocity) noexcept {
  return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(velocity * 15.0)), 0, 15));
}

}  // namespace

NesApuRenderer::NesApuRenderer(unsigned sampleRate) : sampleRate_(sampleRate), apu_(sampleRate) {
  channels_[0].kind = VoiceKind::Pulse1;
  channels_[1].kind = VoiceKind::Pulse2;
  channels_[2].kind = VoiceKind::Triangle;
  channels_[3].kind = VoiceKind::Noise;
}

bool NesApuRenderer::assign(const HubSchedule& schedule, std::string* error) {
  if (!validateHubSchedule(schedule, error)) return false;
  channels_ = {};
  channels_[0].kind = VoiceKind::Pulse1;
  channels_[1].kind = VoiceKind::Pulse2;
  channels_[2].kind = VoiceKind::Triangle;
  channels_[3].kind = VoiceKind::Noise;
  report_.clear();
  notesStarted_ = 0;
  notesDropped_ = 0;
  notesEnded_ = 0;
  std::size_t melodic = 0;
  bool noiseUsed = false;
  const auto takeLevels = [](Channel& channel, const ScheduleTrack& track) {
    // THE LEVEL LANE IS THE DRIVER'S OWN ENVELOPE (projectNesSequence projects the 0..15 nibble as value/15).
    // Until this existed the renderer wrote one constant volume per note, so every NES note was flat for its
    // whole gate.
    for (const hub::HubControlPoint& control : track.controls) {
      if (control.param == hub::HubLevelParam::Volume) channel.levels.push_back(control);
    }
    std::stable_sort(channel.levels.begin(), channel.levels.end(),
                     [](const hub::HubControlPoint& a, const hub::HubControlPoint& b) {
                       return a.tick < b.tick;
                     });
  };
  for (const ScheduleTrack& track : schedule.tracks) {
    if (track.percussion) {
      if (noiseUsed) {
        notesDropped_ += track.notes.size();
        report_.push_back("nes: percussion track " + std::to_string(track.id) + " has no NES voice (the 2A03 has " +
                          "one noise channel, already assigned); " + std::to_string(track.notes.size()) +
                          " note(s) dropped");
        continue;
      }
      noiseUsed = true;
      Channel& channel = channels_[3];
      channel.track = track.id;
      channel.notes = track.notes;
      takeLevels(channel, track);
      continue;
    }
    if (melodic >= 3) {
      notesDropped_ += track.notes.size();
      report_.push_back("nes: melodic track " + std::to_string(track.id) +
                        " has no NES voice (pulse 1/2 and triangle are assigned); " +
                        std::to_string(track.notes.size()) + " note(s) dropped");
      continue;
    }
    Channel& channel = channels_[melodic];
    channel.track = track.id;
    channel.notes = track.notes;
    takeLevels(channel, track);
    ++melodic;
  }
  std::size_t levelPoints = 0;
  for (const Channel& channel : channels_) levelPoints += channel.levels.size();
  if (levelPoints > 0) {
    report_.push_back("nes: " + std::to_string(levelPoints) +
                      " level point(s) applied to the 2A03 constant-volume nibble as the song plays "
                      "(the driver's own envelope); the triangle has no volume register, so its lane is "
                      "named, not applied");
  }
  for (Channel& channel : channels_) {
    std::stable_sort(channel.notes.begin(), channel.notes.end(),
                     [](const ScheduleNote& a, const ScheduleNote& b) { return a.startTick < b.startTick; });
    channel.next = 0;
    channel.active = false;
  }
  std::size_t assigned = 0;
  for (const Channel& channel : channels_) assigned += channel.notes.size();
  report_.push_back("nes: " + std::to_string(assigned) + " note(s) assigned to the 2A03 voices (" +
                    std::to_string(melodic) + " melodic track(s), noise " + (noiseUsed ? "used" : "free") + ")");
  return true;
}

bool NesApuRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  if (!assign(schedule, error)) return false;
  schedule_ = schedule;
  apu_.reset();
  writeRegister(0x4015, 0x0F);  // enable all four music channels
  renderedFrames_ = 0;
  dcX1_ = 0.0;
  dcY1_ = 0.0;
  return true;
}

void NesApuRenderer::writeRegister(std::uint16_t address, std::uint8_t value) noexcept {
  apu_.writeRegister(address, value);
  if (observer_) observer_(renderedFrames_, address, value);
}

void NesApuRenderer::reset() noexcept {
  apu_.reset();
  writeRegister(0x4015, 0x0F);
  renderedFrames_ = 0;
  dcX1_ = 0.0;
  dcY1_ = 0.0;
  for (Channel& channel : channels_) {
    channel.next = 0;
    channel.active = false;
    channel.endTick = 0;
  }
  notesStarted_ = 0;
  notesEnded_ = 0;
}

void NesApuRenderer::releaseAll() noexcept {
  writeRegister(0x4015, 0x00);  // length counters to zero: every voice stops
  for (Channel& channel : channels_) {
    channel.active = false;
  }
}

void NesApuRenderer::startNote(Channel& channel, const ScheduleNote& note) noexcept {
  const std::uint8_t volume = constantVolumeFor(note.velocity * channel.levelNow);
  channel.writtenVolume = volume;
  switch (channel.kind) {
    case VoiceKind::Pulse1:
    case VoiceKind::Pulse2: {
      const int timer = pulseTimerForPitch(note.pitch);
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4000 : 0x4004),
                         static_cast<std::uint8_t>(0x80 | 0x10 | volume));  // 50% duty, constant volume
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4002 : 0x4006),
                         static_cast<std::uint8_t>(timer & 0xFF));
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4003 : 0x4007),
                         static_cast<std::uint8_t>(((timer >> 8) & 0x07) | 0x08));
      break;
    }
    case VoiceKind::Triangle: {
      const int timer = triangleTimerForPitch(note.pitch);
      writeRegister(0x4008, 0xFF);  // linear counter control (not applied by the core; named limit)
      writeRegister(0x400A, static_cast<std::uint8_t>(timer & 0xFF));
      writeRegister(0x400B, static_cast<std::uint8_t>(((timer >> 8) & 0x07) | 0x08));
      break;
    }
    case VoiceKind::Noise: {
      writeRegister(0x400C, static_cast<std::uint8_t>(0x30 | volume));
      writeRegister(0x400E, noisePeriodIndexForPitch(note.pitch));
      writeRegister(0x400F, 0x08);
      break;
    }
  }
  channel.active = true;
  channel.endTick = note.startTick + std::max<std::int32_t>(1, note.durationTicks);
  channel.velocity = note.velocity;
  ++notesStarted_;
}

void NesApuRenderer::applyVolume(Channel& channel) noexcept {
  // THE 2A03'S CONSTANT-VOLUME FIELD, updated mid-note with the driver's own envelope level. Pulse 1/2 carry it
  // in $4000/$4004 bits 3-0 and the noise channel in $400C bits 3-0, alongside the same duty/envelope-mode bits
  // startNote writes; the TRIANGLE has no volume register at all (a driver controls it with $4011 and the
  // length/linear counters), so its lane is named in the report instead of being faked here.
  const std::uint8_t volume = constantVolumeFor(channel.velocity * channel.levelNow);
  if (volume == channel.writtenVolume) return;
  channel.writtenVolume = static_cast<int>(volume);
  switch (channel.kind) {
    case VoiceKind::Pulse1:
      writeRegister(0x4000, static_cast<std::uint8_t>(0x80 | 0x10 | volume));
      break;
    case VoiceKind::Pulse2:
      writeRegister(0x4004, static_cast<std::uint8_t>(0x80 | 0x10 | volume));
      break;
    case VoiceKind::Noise:
      writeRegister(0x400C, static_cast<std::uint8_t>(0x30 | volume));
      break;
    case VoiceKind::Triangle:
      break;  // no volume register: named above
  }
}

void NesApuRenderer::stopChannel(Channel& channel) noexcept {
  if (!channel.active) return;
  // The gate: clear the channel's enable bit, then re-enable it for the next note (the length counter is silent while
  // the bit is 0, which is the 2A03's own note-off path).
  const std::uint8_t mask = static_cast<std::uint8_t>(1u << static_cast<unsigned>(channel.kind));
  writeRegister(0x4015, static_cast<std::uint8_t>(0x0F & ~mask));
  writeRegister(0x4015, 0x0F);
  channel.active = false;
  ++notesEnded_;
}

double NesApuRenderer::bpmAtTick(std::int32_t tick) const noexcept {
  double bpm = kDefaultBpm;
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick <= tick && point.bpm > 0.0) bpm = point.bpm;
  }
  return bpm;
}

std::uint64_t NesApuRenderer::frameAtTick(std::int32_t tick) const noexcept {
  if (tick <= 0) return 0;
  const double ppqn = std::max(1, schedule_.ticksPerQuarter);
  double frames = 0.0;
  std::int32_t cursor = 0;
  double bpm = kDefaultBpm;
  const auto framesPerTick = [&](double currentBpm) {
    return static_cast<double>(sampleRate_) * 60.0 / (currentBpm * ppqn);
  };
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick > tick) break;
    if (point.tick > cursor) {
      frames += static_cast<double>(point.tick - cursor) * framesPerTick(bpm);
      cursor = point.tick;
    }
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  frames += static_cast<double>(tick - cursor) * framesPerTick(bpm);
  return static_cast<std::uint64_t>(std::llround(frames));
}

std::int32_t NesApuRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  const double ppqn = std::max(1, schedule_.ticksPerQuarter);
  const double target = static_cast<double>(frame);
  double frames = 0.0;
  std::int32_t tick = 0;
  double bpm = kDefaultBpm;
  const auto framesPerTick = [&](double currentBpm) {
    return static_cast<double>(sampleRate_) * 60.0 / (currentBpm * ppqn);
  };
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    const double segment = (point.bpm > 0.0) ? static_cast<double>(point.tick - tick) * framesPerTick(bpm) : 0.0;
    if (frames + segment > target) break;
    frames += segment;
    tick = point.tick;
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  const double left = target - frames;
  return tick + static_cast<std::int32_t>(std::floor(left / framesPerTick(bpm)));
}

std::int32_t NesApuRenderer::lengthTicks() const noexcept { return schedule_.lengthTicks; }

void NesApuRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  const std::int32_t blockEndTick = tickAtFrame(renderedFrames_ + frames);
  for (Channel& channel : channels_) {
    // THE LEVEL LANE, ADVANCED BEFORE THE NOTES: a note keys on with the level its own tick holds.
    while (channel.nextLevel < channel.levels.size() &&
           channel.levels[channel.nextLevel].tick <= blockEndTick) {
      channel.levelNow = std::clamp(channel.levels[channel.nextLevel].value, 0.0, 1.0);
      ++channel.nextLevel;
      if (channel.active) applyVolume(channel);
    }
    if (channel.active && blockEndTick >= channel.endTick) stopChannel(channel);
    while (channel.next < channel.notes.size()) {
      const ScheduleNote& note = channel.notes[channel.next];
      if (note.startTick >= blockEndTick) break;
      if (channel.active) stopChannel(channel);  // one voice per channel: a new note preempts (counted as started)
      startNote(channel, note);
      ++channel.next;
    }
  }
  apu_.render(left, right, frames);
  // The APU mixer is unipolar; a one-pole DC blocker centres the signal on the transport's bus.
  for (std::size_t i = 0; i < frames; ++i) {
    const double x = static_cast<double>(left[i]);
    const double y = x - dcX1_ + 0.995 * dcY1_;
    dcX1_ = x;
    dcY1_ = y;
    const float sample = static_cast<float>(std::clamp(y, -1.0, 1.0));
    left[i] = sample;
    right[i] = sample;
  }
  renderedFrames_ += frames;
}

std::size_t NesApuRenderer::soundingVoiceCount() const noexcept {
  std::size_t count = 0;
  for (const Channel& channel : channels_) {
    if (channel.active) ++count;
  }
  return count;
}

SdspVoiceView NesApuRenderer::voiceView(std::size_t slot) const noexcept {
  SdspVoiceView view;
  if (slot < channels_.size()) {
    const Channel& channel = channels_[slot];
    view.active = channel.active;
    view.envelope = channel.active ? 1.0 : 0.0;
    view.track = channel.track;
  }
  return view;
}

RendererStatus NesApuRenderer::status() const noexcept {
  RendererStatus status;
  status.notesStarted = notesStarted_;
  status.notesStolen = notesDropped_;
  status.missingSamples = notesDropped_;
  status.notesEnded = notesEnded_;
  status.activeVoices = soundingVoiceCount();
  return status;
}

}  // namespace akseq::play
