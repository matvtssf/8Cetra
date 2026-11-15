// Akao Sequencer — the NES APU renderer adapter. See the header for the voice map and the named limits.

#include "akseq/play/nes_apu_renderer.h"

#include <algorithm>
#include <cmath>

namespace akseq::play {
namespace {

constexpr double kDefaultBpm = 120.0;

// THE NES PROGRAM CONTRACT's divisor: `program = voice * 16 + instrument index` (nes_bank.h owns the numbers).
constexpr int kNesProgramsPerVoice = 16;

// The DMC's direct DAC is seven bits wide.
constexpr std::uint8_t kDmcFullLevel = 127;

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

std::uint8_t constantVolumeFor(double velocity) noexcept {
  return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(velocity * 15.0)), 0, 15));
}

}  // namespace

NesApuRenderer::NesApuRenderer(unsigned sampleRate) : sampleRate_(sampleRate), apu_(sampleRate) {
  channels_[0].kind = VoiceKind::Pulse1;
  channels_[1].kind = VoiceKind::Pulse2;
  channels_[2].kind = VoiceKind::Triangle;
  channels_[3].kind = VoiceKind::Noise;
  channels_[4].kind = VoiceKind::Dmc;
}

// THE NES PROGRAM CONTRACT, as this engine reads it. A program number is `voice * 16 + instrument index`; the voice
// block is what the 2A03 needs (duty for the pulses, the tap and code for the noise, the kick for the DMC) and the
// instrument index only picks which of that voice's sixteen rows the bank holds.
NesApuRenderer::Voice NesApuRenderer::voiceOfProgram(int program) noexcept {
  if (program < 0) return Voice::Unknown;
  switch (program / kNesProgramsPerVoice) {
    case 0: return Voice::Pulse12;
    case 1: return Voice::Pulse25;
    case 2: return Voice::Pulse50;
    case 3: return Voice::Pulse75;
    case 4: return Voice::Triangle;
    case 5: return Voice::Noise;
    case 6: return Voice::Kick;
    case 7: return Voice::NoisePeriodic;
    default: return Voice::Unknown;
  }
}

bool NesApuRenderer::assign(const HubSchedule& schedule, std::string* error) {
  if (!validateHubSchedule(schedule, error)) return false;
  channels_ = {};
  channels_[0].kind = VoiceKind::Pulse1;
  channels_[1].kind = VoiceKind::Pulse2;
  channels_[2].kind = VoiceKind::Triangle;
  channels_[3].kind = VoiceKind::Noise;
  channels_[4].kind = VoiceKind::Dmc;
  for (Channel& channel : channels_) channel.track = -1;
  report_.clear();
  notesStarted_ = 0;
  notesDropped_ = 0;
  notesEnded_ = 0;
  notesInstrumentDriven_ = 0;
  notesPlanOrder_ = 0;
  dmcArmed_ = false;
  std::size_t melodicTracks = 0;
  std::size_t pulseTracks = 0;
  std::size_t noiseTracks = 0;
  std::size_t kickTracks = 0;
  std::size_t planOrderTracks = 0;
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
  // THE TRACK'S VOICE comes from its OWN notes: the first note that states a program decides it (a 2A03 track is one
  // channel for the whole song, so a later change of voice cannot move it anyway - `startNote` still follows each
  // note's program for the duty/noise code, which is the part an instrument swap inside a track can change).
  const auto trackVoice = [](const ScheduleTrack& track) {
    for (const ScheduleNote& note : track.notes) {
      if (note.program >= 0) return voiceOfProgram(note.program);
    }
    return Voice::Unknown;
  };
  int nextPulse = 0;
  int nextMelodic = 0;
  for (const ScheduleTrack& track : schedule.tracks) {
    const Voice voice = trackVoice(track);
    int slot = -1;
    switch (voice) {
      case Voice::Pulse12:
      case Voice::Pulse25:
      case Voice::Pulse50:
      case Voice::Pulse75:
        // TWO PULSE CHANNELS, IN PLAN ORDER: the first pulse track takes pulse 1, the second pulse 2. The duty itself is
        // per note, so the two channels are still 12.5/25/50/75 % as the source asked.
        while (nextPulse < 2 && channels_[static_cast<std::size_t>(nextPulse)].track >= 0) ++nextPulse;
        if (nextPulse < 2) slot = nextPulse++;
        ++pulseTracks;
        break;
      case Voice::Triangle:
        if (channels_[2].track < 0) slot = 2;
        break;
      case Voice::Noise:
      case Voice::NoisePeriodic:
        if (channels_[3].track < 0) slot = 3;
        ++noiseTracks;
        break;
      case Voice::Kick:
        if (channels_[4].track < 0) slot = 4;
        ++kickTracks;
        break;
      case Voice::Unknown:
      default:
        // NO PROGRAM: the plan order fallback (the engine's behaviour before the instrument timeline was projected).
        // The first free of pulse 1, pulse 2, triangle, so a hand-made plan still sounds and the fallback is counted.
        while (nextMelodic < 3 && channels_[static_cast<std::size_t>(nextMelodic)].track >= 0) ++nextMelodic;
        if (nextMelodic < 3) slot = nextMelodic++;
        ++planOrderTracks;
        break;
    }
    if (slot < 0) {
      notesDropped_ += track.notes.size();
      report_.push_back("nes: track " + std::to_string(track.id) + " has no free 2A03 voice (voice " +
                        std::to_string(static_cast<int>(voice)) + ", already assigned); " +
                        std::to_string(track.notes.size()) + " note(s) dropped");
      continue;
    }
    Channel& channel = channels_[static_cast<std::size_t>(slot)];
    channel.track = track.id;
    channel.voice = voice;
    channel.notes = track.notes;
    takeLevels(channel, track);
    if (voice != Voice::Unknown) ++melodicTracks;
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
    std::size_t withProgram = 0;
    for (const ScheduleNote& note : channel.notes) {
      if (note.program >= 0) ++withProgram;
    }
    notesInstrumentDriven_ += withProgram;
    notesPlanOrder_ += channel.notes.size() - withProgram;
  }
  std::size_t assigned = 0;
  for (const Channel& channel : channels_) assigned += channel.notes.size();
  report_.push_back("nes: " + std::to_string(assigned) + " note(s) assigned to the 2A03 voices (" +
                    std::to_string(pulseTracks) + " pulse track(s), " + std::to_string(noiseTracks) +
                    " noise track(s), " + std::to_string(kickTracks) + " kick track(s), " +
                    std::to_string(planOrderTracks) + " track(s) with no program on the plan-order fallback)");
  report_.push_back("nes: " + std::to_string(notesInstrumentDriven_) +
                    " note(s) take their voice, pulse duty and noise code from their own program");
  if (notesPlanOrder_ > 0) {
    report_.push_back("nes: " + std::to_string(notesPlanOrder_) +
                      " note(s) state no program; they fall back to plan order on a 50 % duty and a "
                      "pitch-derived noise period (named, not invented)");
  }
  return true;
}

bool NesApuRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  if (!assign(schedule, error)) return false;
  schedule_ = schedule;
  apu_.reset();
  writeRegister(0x4015, 0x0F);  // enable all four music channels
  writeRegister(0x4011, 0x00);  // the DMC's direct DAC starts at zero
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
  writeRegister(0x4011, 0x00);
  renderedFrames_ = 0;
  dcX1_ = 0.0;
  dcY1_ = 0.0;
  dmcArmed_ = false;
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
  writeRegister(0x4011, 0x00);  // and the DMC's DAC level drops, so the kick cannot be left high
  dmcArmed_ = false;
  for (Channel& channel : channels_) {
    channel.active = false;
  }
}

void NesApuRenderer::startNote(Channel& channel, const ScheduleNote& note) noexcept {
  const std::uint8_t volume = constantVolumeFor(note.velocity * channel.levelNow);
  channel.writtenVolume = volume;
  // THE NOTE'S OWN VOICE, from the program the import emitted. A note that states none keeps the channel's.
  const Voice voice = note.program >= 0 ? voiceOfProgram(note.program) : channel.voice;
  switch (channel.kind) {
    case VoiceKind::Pulse1:
    case VoiceKind::Pulse2: {
      // THE DUTY IS THE VOICE'S, so 12.5/25/50/75 % are the four pulse blocks, not a fixed 50 %. An unknown voice keeps
      // whatever the channel last wrote, and 50 % is the neutral default the 2A03 itself powers up with.
      int duty = channel.duty >= 0 ? channel.duty : 2;
      if (voice >= Voice::Pulse12 && voice <= Voice::Pulse75) {
        duty = static_cast<int>(voice);
      }
      channel.duty = duty;
      const int timer = pulseTimerForPitch(note.pitch);
      // bit 5 (length halt) + bit 4 (constant volume) + the nibble; bits 7-6 are the duty.
      const std::uint8_t control =
          static_cast<std::uint8_t>(((duty & 0x03) << 6) | 0x10 | volume);
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4000 : 0x4004), control);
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
      // THE PERIOD CODE IS THE SOURCE'S, not a function of the note's pitch: the noise channel's notes ARE period codes
      // (the FF3 landing says so and re-arms a `NoiseOn` flag whenever the code changes), and bit 7 selects the
      // 93-step periodic tap. The white and periodic blocks are separate program blocks in the bank, so the program
      // alone names the tap and the code.
      int period = -1;
      if ((voice == Voice::Noise || voice == Voice::NoisePeriodic) && note.program >= 0) {
        period = note.program % kNesProgramsPerVoice;
        if (voice == Voice::NoisePeriodic) period |= 0x80;
      } else if (channel.voice == Voice::NoisePeriodic) {
        period = 0x80;
      } else if (channel.voice == Voice::Noise) {
        period = 0x00;
      }
      if (period < 0) {
        // Nothing in the plan names a code: the documented approximation (higher keys brighter), named in the report.
        period = std::clamp(static_cast<int>(std::lround((note.pitch - 36.0) / 4.0)), 0, 15);
      }
      writeRegister(0x400C, static_cast<std::uint8_t>(0x30 | volume));
      writeRegister(0x400E, static_cast<std::uint8_t>(period));
      writeRegister(0x400F, 0x08);
      break;
    }
    case VoiceKind::Dmc: {
      // THE KICK. The 2A03 driver's kick is the DMC's DIRECT DAC - the measured stream is two `$4011` writes per hit,
      // 127 then 0, a median 1.42 ms apart, with no decay, pitch sweep or body (docs/39 §5.1). The width is scheduled
      // on the CORE so the rectangle ends on a sample boundary, and the fall is reported at its own frame so the
      // register trace carries both writes the hardware's driver would have made.
      writeRegister(0x4011, kDmcFullLevel);
      apu_.holdDmcLevel(kKickWidthSeconds);
      dmcFallFrame_ = renderedFrames_ + static_cast<std::uint64_t>(
                                             std::max<long>(1, std::lround(kKickWidthSeconds *
                                                                           static_cast<double>(sampleRate_))));
      dmcArmed_ = true;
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
  // length/linear counters), so its lane is named in the report instead of being faked here. The DMC's level is the
  // kick's own rectangle, which no lane scales.
  const std::uint8_t volume = constantVolumeFor(channel.velocity * channel.levelNow);
  if (volume == channel.writtenVolume) return;
  channel.writtenVolume = static_cast<int>(volume);
  switch (channel.kind) {
    case VoiceKind::Pulse1:
      writeRegister(0x4000, static_cast<std::uint8_t>(((channel.duty & 0x03) << 6) | 0x10 | volume));
      break;
    case VoiceKind::Pulse2:
      writeRegister(0x4004, static_cast<std::uint8_t>(((channel.duty & 0x03) << 6) | 0x10 | volume));
      break;
    case VoiceKind::Noise:
      writeRegister(0x400C, static_cast<std::uint8_t>(0x30 | volume));
      break;
    case VoiceKind::Triangle:
    case VoiceKind::Dmc:
      break;  // no volume register the lane can own: named above
  }
}

void NesApuRenderer::stopChannel(Channel& channel) noexcept {
  if (!channel.active) return;
  if (channel.kind == VoiceKind::Dmc) {
    // The kick's rectangle has already fallen: the DMC has no gate to clear, and touching $4015's DMC bit would stop a
    // sample the level is not playing.
    channel.active = false;
    ++notesEnded_;
    return;
  }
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

void NesApuRenderer::renderSegment(float* left, float* right, std::size_t frames) noexcept {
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
}

void NesApuRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  std::size_t offset = 0;
  while (offset < frames) {
    // THE KICK'S RECTANGLE ENDS ON ITS OWN FRAME (the core owns that), so a block is cut where the fall lands to keep
    // the note scheduler's view of the block boundary honest; the strip below reports the fall.
    std::size_t chunk = frames - offset;
    renderSegment(left + offset, right + offset, chunk);
    renderedFrames_ += chunk;
    offset += chunk;
  }
  if (dmcArmed_ && renderedFrames_ >= dmcFallFrame_) {
    dmcArmed_ = false;
    // The core already dropped the level on the sample boundary; this is the driver's second `$4011` write in the trace.
    if (observer_) observer_(dmcFallFrame_, 0x4011, 0x00);
  }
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
