// Akao Sequencer — the NES APU renderer adapter. See the header for the voice map and the named limits.

#include "akseq/play/nes_apu_renderer.h"

#include "akseq/play/lfo_forms.h"

#include <algorithm>
#include <cmath>

namespace akseq::play {
namespace {

constexpr double kDefaultBpm = 120.0;

// THE NES PROGRAM CONTRACT's divisor: `program = voice * 16 + instrument index` (nes_bank.h owns the numbers).
constexpr int kNesProgramsPerVoice = 16;
// Higher-rooted octave copies occupy the Kick voice's spare slots (`nes_bank.h`: 97..101 = +1 oct, 102..106 = +2 oct).
constexpr int kNesHighProgramBase = 97;
constexpr int kNesHighProgramOctaveStep = 5;
constexpr int kNesHighProgramCount = 10;

// Continuous modulation cadence cap (~5.8 ms at 44.1 kHz); deterministic frame grid preserves buffer-size invariance.
constexpr std::uint64_t kMaxModulationStrideFrames = 256;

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

double evaluateLfoWave(int shape, double rateHz, double elapsedSeconds) noexcept {
  if (shape > 0 && shape < kLfoFormCount) {
    if (const LfoForm* form = lfoForm(static_cast<unsigned>(shape)); form != nullptr && form->count > 3) {
      const double loopLength = static_cast<double>(form->count - 3 - form->loopStart);
      if (loopLength > 0.0) {
        const double phase = std::max(0.0, elapsedSeconds * rateHz * loopLength);
        const double bounded = phase < 4.0e9 ? phase : 4.0e9;
        return static_cast<double>(form->value(static_cast<std::uint32_t>(bounded))) / 32768.0;
      }
    }
  }
  return std::sin(6.283185307179586 * rateHz * std::max(0.0, elapsedSeconds));
}

}  // namespace

NesApuRenderer::NesApuRenderer(unsigned sampleRate) : sampleRate_(sampleRate), apu_(sampleRate) {
  channels_[0].kind = VoiceKind::Pulse1;
  channels_[1].kind = VoiceKind::Pulse2;
  channels_[2].kind = VoiceKind::Triangle;
  channels_[3].kind = VoiceKind::Noise;
  channels_[4].kind = VoiceKind::Dmc;
  for (auto& gain : trackGainOverride_) gain.store(-1, std::memory_order_relaxed);
  for (auto& pan : trackPanOverride_) pan.store(-1, std::memory_order_relaxed);
}

// THE NES PROGRAM CONTRACT, as this engine reads it. A program number is `voice * 16 + instrument index`; the voice
// block is what the 2A03 needs (duty for the pulses, the tap and code for the noise, the kick for the DMC) and the
// instrument index only picks which of that voice's sixteen rows the bank holds.
NesApuRenderer::Voice NesApuRenderer::voiceOfProgram(int program) noexcept {
  if (program < 0) return Voice::Unknown;
  if (program >= kNesHighProgramBase && program < kNesHighProgramBase + kNesHighProgramCount) {
    switch ((program - kNesHighProgramBase) % kNesHighProgramOctaveStep) {
      case 0: return Voice::Pulse12;
      case 1: return Voice::Pulse25;
      case 2: return Voice::Pulse50;
      case 3: return Voice::Pulse75;
      case 4: return Voice::Triangle;
      default: return Voice::Unknown;
    }
  }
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
  nextModulationFrame_ = 0;
  std::size_t melodicTracks = 0;
  std::size_t pulseTracks = 0;
  std::size_t noiseTracks = 0;
  std::size_t kickTracks = 0;
  std::size_t planOrderTracks = 0;
  const auto takeLanes = [](Channel& channel, const ScheduleTrack& track) {
    // BOTH Volume (channel level / FF2-3 $E1-$EE) and Expression (0xA8/0xA9 envelopes from nesToAkao)
    // modulate the 2A03 constant-volume nibble. `stable_sort` preserves emission order on tied ticks
    // (nesToAkao emits an attack set before a same-tick fade ramp).
    for (const hub::HubControlPoint& control : track.controls) {
      if (control.param == hub::HubLevelParam::Volume) {
        channel.volumeLane.points.push_back(control);
      } else if (control.param == hub::HubLevelParam::Expression) {
        channel.expressionLane.points.push_back(control);
      }
    }
    const auto byControlTick = [](const hub::HubControlPoint& a, const hub::HubControlPoint& b) {
      return a.tick < b.tick;
    };
    std::stable_sort(channel.volumeLane.points.begin(), channel.volumeLane.points.end(), byControlTick);
    std::stable_sort(channel.expressionLane.points.begin(), channel.expressionLane.points.end(), byControlTick);

    channel.vibratos = track.vibratos;
    std::stable_sort(channel.vibratos.begin(), channel.vibratos.end(),
                     [](const hub::HubVibrato& a, const hub::HubVibrato& b) { return a.tick < b.tick; });
    channel.slides = track.slides;
    std::stable_sort(channel.slides.begin(), channel.slides.end(),
                     [](const hub::HubPitchSlide& a, const hub::HubPitchSlide& b) { return a.tick < b.tick; });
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
    takeLanes(channel, track);
    if (voice != Voice::Unknown) ++melodicTracks;
  }
  const bool isNesSource =
      schedule.sourceDriver == "nes" || schedule.sourceDriver == "ff1" ||
      schedule.sourceDriver == "ff2" || schedule.sourceDriver == "ff3";
  if (isNesSource && channels_[3].track >= 0 && !channels_[3].expressionLane.points.empty()) {
    const bool allHalved =
        std::all_of(channels_[3].expressionLane.points.begin(), channels_[3].expressionLane.points.end(),
                    [](const hub::HubControlPoint& point) { return point.value <= (64.0 / 127.0) + 1e-6; });
    if (allHalved) {
      // `nesToAkao` halves `isNoiseTrack` expression `(v+1)/2` solely to balance the PS1 SPU noise waveform;
      // undo that SPU compensation here so the 2A03 `$400C` register receives all 16 original nibbles `0..15`.
      channels_[3].noiseExpressionScale = 127.0 / 64.0;
    }
  }
  std::size_t levelPoints = 0;
  for (const Channel& channel : channels_) {
    levelPoints += channel.volumeLane.points.size() + channel.expressionLane.points.size();
  }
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
  apuEnabled_ = true;
  mutedTracksApplied_ = mutedTracks_.load(std::memory_order_relaxed);
  renderedFrames_ = 0;
  nextModulationFrame_ = 0;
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
  apuEnabled_ = true;
  mutedTracksApplied_ = mutedTracks_.load(std::memory_order_relaxed);
  renderedFrames_ = 0;
  nextModulationFrame_ = 0;
  dcX1_ = 0.0;
  dcY1_ = 0.0;
  dmcArmed_ = false;
  for (Channel& channel : channels_) {
    channel.next = 0;
    channel.active = false;
    channel.endTick = 0;
    channel.velocity = 1.0;
    channel.duty = -1;
    channel.volumeLane.next = 0;
    channel.volumeLane.current = 1.0;
    channel.volumeLane.rampStart = 1.0;
    channel.volumeLane.rampTarget = 1.0;
    channel.volumeLane.rampStartTick = 0;
    channel.volumeLane.rampEndTick = 0;
    channel.volumeLane.ramping = false;
    channel.expressionLane.next = 0;
    channel.expressionLane.current = 1.0;
    channel.expressionLane.rampStart = 1.0;
    channel.expressionLane.rampTarget = 1.0;
    channel.expressionLane.rampStartTick = 0;
    channel.expressionLane.rampEndTick = 0;
    channel.expressionLane.ramping = false;
    channel.writtenVolume = -1;
    channel.nextVibrato = 0;
    channel.hasVibrato = false;
    channel.activeVibrato = {};
    channel.nextSlide = 0;
    channel.activeSlide = false;
    channel.currentSlide = {};
    channel.slideStartPitch = 60.0;
    channel.noteBasePitch = 60.0;
    channel.noteStartTick = 0;
    channel.writtenPitchLo = -1;
    channel.writtenPitchHi = -1;
  }
  notesStarted_ = 0;
  notesEnded_ = 0;
}

void NesApuRenderer::releaseAll() noexcept {
  writeRegister(0x4015, 0x00);  // length counters to zero: every voice stops
  writeRegister(0x4011, 0x00);  // and the DMC's DAC level drops, so the kick cannot be left high
  dmcArmed_ = false;
  apuEnabled_ = false;
  for (Channel& channel : channels_) {
    channel.active = false;
  }
}

void NesApuRenderer::startNote(Channel& channel, const ScheduleNote& note) noexcept {
  if (!apuEnabled_) {
    writeRegister(0x4015, 0x0F);
    apuEnabled_ = true;
  }
  const double volLevel = std::clamp(channel.volumeLane.current, 0.0, 1.0);
  const double exprLevel =
      std::clamp(channel.expressionLane.current * channel.noiseExpressionScale, 0.0, 1.0);
  const int mixerGain =
      channel.track >= 0 && channel.track < 64
          ? trackGainOverride_[static_cast<std::size_t>(channel.track)].load(std::memory_order_relaxed)
          : -1;
  const double trackLevel =
      mixerGain >= 0 ? static_cast<double>(std::clamp(mixerGain, 0, 127)) / 127.0
                     : volLevel * exprLevel;
  const std::uint8_t volume = constantVolumeFor(note.velocity * trackLevel);
  channel.writtenVolume = volume;
  channel.noteStartTick = note.startTick;
  channel.noteBasePitch = note.pitch;
  channel.slideStartPitch = note.pitch;
  channel.activeSlide = false;
  channel.currentSlide = {};
  channel.writtenPitchLo = -1;
  channel.writtenPitchHi = -1;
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
      channel.writtenPitchLo = timer & 0xFF;
      channel.writtenPitchHi = (timer >> 8) & 0x07;
      // bit 5 (length halt = 0x20) + bit 4 (constant volume = 0x10) + the nibble; bits 7-6 are the duty.
      const std::uint8_t control =
          static_cast<std::uint8_t>(((duty & 0x03) << 6) | 0x30 | volume);
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4000 : 0x4004), control);
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4002 : 0x4006),
                         static_cast<std::uint8_t>(channel.writtenPitchLo));
      writeRegister(static_cast<std::uint16_t>(channel.kind == VoiceKind::Pulse1 ? 0x4003 : 0x4007),
                         static_cast<std::uint8_t>(channel.writtenPitchHi | 0x08));
      break;
    }
    case VoiceKind::Triangle: {
      const int timer = triangleTimerForPitch(note.pitch);
      channel.writtenPitchLo = timer & 0xFF;
      channel.writtenPitchHi = (timer >> 8) & 0x07;
      writeRegister(0x4008, 0xFF);  // linear counter control + length counter halt
      writeRegister(0x400A, static_cast<std::uint8_t>(channel.writtenPitchLo));
      writeRegister(0x400B, static_cast<std::uint8_t>(channel.writtenPitchHi | 0x08));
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
  const double volLevel = std::clamp(channel.volumeLane.current, 0.0, 1.0);
  const double exprLevel =
      std::clamp(channel.expressionLane.current * channel.noiseExpressionScale, 0.0, 1.0);
  const int mixerGain =
      channel.track >= 0 && channel.track < 64
          ? trackGainOverride_[static_cast<std::size_t>(channel.track)].load(std::memory_order_relaxed)
          : -1;
  const double trackLevel =
      mixerGain >= 0 ? static_cast<double>(std::clamp(mixerGain, 0, 127)) / 127.0
                     : volLevel * exprLevel;
  const std::uint8_t volume = constantVolumeFor(channel.velocity * trackLevel);
  if (static_cast<int>(volume) == channel.writtenVolume) return;
  channel.writtenVolume = static_cast<int>(volume);
  switch (channel.kind) {
    case VoiceKind::Pulse1:
      writeRegister(0x4000, static_cast<std::uint8_t>(((channel.duty & 0x03) << 6) | 0x30 | volume));
      break;
    case VoiceKind::Pulse2:
      writeRegister(0x4004, static_cast<std::uint8_t>(((channel.duty & 0x03) << 6) | 0x30 | volume));
      break;
    case VoiceKind::Noise:
      writeRegister(0x400C, static_cast<std::uint8_t>(0x30 | volume));
      break;
    case VoiceKind::Triangle:
    case VoiceKind::Dmc:
      break;  // no volume register the lane can own: named above
  }
}

void NesApuRenderer::applyPitch(Channel& channel, double exactTick) noexcept {
  if (!channel.active) return;
  if (channel.kind != VoiceKind::Pulse1 && channel.kind != VoiceKind::Pulse2 &&
      channel.kind != VoiceKind::Triangle) {
    return;
  }
  double pitch = channel.noteBasePitch;
  if (channel.activeSlide) {
    const std::int32_t slideEndTick =
        channel.currentSlide.tick + std::max<std::int32_t>(1, channel.currentSlide.durationTicks);
    if (exactTick >= static_cast<double>(slideEndTick)) {
      pitch = channel.currentSlide.endPitch;
    } else {
      const double span =
          static_cast<double>(std::max<std::int32_t>(1, channel.currentSlide.durationTicks));
      const double frac =
          std::clamp((exactTick - static_cast<double>(channel.currentSlide.tick)) / span, 0.0, 1.0);
      pitch = channel.slideStartPitch + (channel.currentSlide.endPitch - channel.slideStartPitch) * frac;
    }
  }
  if (channel.hasVibrato && channel.activeVibrato.depthCents > 0.0 && channel.activeVibrato.rateHz > 0.0) {
    const std::uint64_t delayEndFrame =
        frameAtTick(channel.noteStartTick + std::max(0, channel.activeVibrato.delayTicks));
    if (renderedFrames_ >= delayEndFrame) {
      const double elapsedSeconds =
          static_cast<double>(renderedFrames_ - delayEndFrame) / static_cast<double>(sampleRate_);
      const double wave =
          evaluateLfoWave(channel.activeVibrato.shape, channel.activeVibrato.rateHz, elapsedSeconds);
      pitch += wave * (channel.activeVibrato.depthCents * 0.5) / 100.0;
    }
  }
  const int timer =
      channel.kind == VoiceKind::Triangle ? triangleTimerForPitch(pitch) : pulseTimerForPitch(pitch);
  const int lo = timer & 0xFF;
  const int hi = (timer >> 8) & 0x07;
  if (lo == channel.writtenPitchLo && hi == channel.writtenPitchHi) return;
  if (channel.kind == VoiceKind::Pulse1) {
    writeRegister(0x4002, static_cast<std::uint8_t>(lo));
    if (hi != channel.writtenPitchHi) {
      writeRegister(0x4003, static_cast<std::uint8_t>(hi | 0x08));
    }
  } else if (channel.kind == VoiceKind::Pulse2) {
    writeRegister(0x4006, static_cast<std::uint8_t>(lo));
    if (hi != channel.writtenPitchHi) {
      writeRegister(0x4007, static_cast<std::uint8_t>(hi | 0x08));
    }
  } else {
    writeRegister(0x400A, static_cast<std::uint8_t>(lo));
    if (hi != channel.writtenPitchHi) {
      writeRegister(0x400B, static_cast<std::uint8_t>(hi | 0x08));
    }
  }
  channel.writtenPitchLo = lo;
  channel.writtenPitchHi = hi;
}

bool NesApuRenderer::needsModulationTick(const Channel& channel, std::uint64_t frameNow) const noexcept {
  if (!channel.active) return false;
  if (channel.volumeLane.ramping || channel.expressionLane.ramping) return true;
  if (channel.kind == VoiceKind::Pulse1 || channel.kind == VoiceKind::Pulse2 ||
      channel.kind == VoiceKind::Triangle) {
    if (channel.activeSlide) return true;
    if (channel.hasVibrato && channel.activeVibrato.depthCents > 0.0 && channel.activeVibrato.rateHz > 0.0) {
      const std::uint64_t delayEndFrame =
          frameAtTick(channel.noteStartTick + std::max(0, channel.activeVibrato.delayTicks));
      if (frameNow >= delayEndFrame) return true;
    }
  }
  return false;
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

double NesApuRenderer::tickAtFrameF(double frame) const noexcept {
  if (frame <= 0.0) return 0.0;
  const double ppqn = std::max(1, schedule_.ticksPerQuarter);
  double frames = 0.0;
  std::int32_t tick = 0;
  double bpm = kDefaultBpm;
  const auto framesPerTick = [&](double currentBpm) {
    return static_cast<double>(sampleRate_) * 60.0 / (currentBpm * ppqn);
  };
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    const double segment =
        (point.bpm > 0.0 && point.tick > tick)
            ? static_cast<double>(point.tick - tick) * framesPerTick(bpm)
            : 0.0;
    if (frames + segment > frame) break;
    frames += segment;
    tick = std::max(tick, point.tick);
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  const double left = std::max(0.0, frame - frames);
  return static_cast<double>(tick) + left / framesPerTick(bpm);
}

double NesApuRenderer::secondsAtTick(std::int32_t tick) const noexcept {
  if (tick <= 0) return 0.0;
  const double ppqn = std::max(1, schedule_.ticksPerQuarter);
  double seconds = 0.0;
  std::int32_t cursor = 0;
  double bpm = kDefaultBpm;
  for (const hub::HubTempoPoint& point : schedule_.tempoMap) {
    if (point.tick > tick) break;
    if (point.tick > cursor) {
      seconds += static_cast<double>(point.tick - cursor) * 60.0 / (bpm * ppqn);
      cursor = point.tick;
    }
    if (point.bpm > 0.0) bpm = point.bpm;
  }
  seconds += static_cast<double>(tick - cursor) * 60.0 / (bpm * ppqn);
  return seconds;
}

double NesApuRenderer::exactTickAtFrame(std::uint64_t frame) const noexcept {
  return tickAtFrameF(static_cast<double>(frame));
}

std::int32_t NesApuRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return static_cast<std::int32_t>(std::floor(exactTickAtFrame(frame)));
}

std::int32_t NesApuRenderer::lengthTicks() const noexcept { return schedule_.lengthTicks; }

void NesApuRenderer::stepEventsAtCurrentFrame() noexcept {
  const std::uint64_t fNow = renderedFrames_;
  const double exactTick = exactTickAtFrame(fNow);
  const bool modDue = (fNow >= nextModulationFrame_);
  const std::uint64_t muteMask = mutedTracks_.load(std::memory_order_relaxed);
  if (muteMask != mutedTracksApplied_) {
    for (Channel& channel : channels_) {
      if (channel.active && channel.track >= 0 && channel.track < 64 &&
          (muteMask & (std::uint64_t{1} << channel.track)) != 0) {
        stopChannel(channel);
      }
    }
    mutedTracksApplied_ = muteMask;
  }
  if (dmcArmed_ && fNow >= dmcFallFrame_) {
    dmcArmed_ = false;
    // The core already dropped the level on the sample boundary; this is the driver's second `$4011` write in the trace.
    if (observer_) observer_(dmcFallFrame_, 0x4011, 0x00);
  }
  for (Channel& channel : channels_) {
    if (channel.active && fNow >= frameAtTick(channel.endTick)) stopChannel(channel);

    bool volumeTouched = false;
    if (channel.track >= 0 && channel.track < 64) {
      const int gain =
          trackGainOverride_[static_cast<std::size_t>(channel.track)].load(std::memory_order_relaxed);
      const int pan =
          trackPanOverride_[static_cast<std::size_t>(channel.track)].load(std::memory_order_relaxed);
      if (gain != channel.appliedGainOverride || pan != channel.appliedPanOverride) {
        channel.appliedGainOverride = gain;
        channel.appliedPanOverride = pan;
        volumeTouched = true;
      }
    }
    const auto advanceLane = [&](Channel::LevelLane& lane) {
      if (lane.ramping) {
        const std::uint64_t endFrame = frameAtTick(lane.rampEndTick);
        if (fNow >= endFrame) {
          lane.current = lane.rampTarget;
          lane.ramping = false;
          volumeTouched = true;
        } else if (modDue) {
          const double span =
              static_cast<double>(std::max<std::int32_t>(1, lane.rampEndTick - lane.rampStartTick));
          const double frac =
              std::clamp((exactTick - static_cast<double>(lane.rampStartTick)) / span, 0.0, 1.0);
          lane.current = lane.rampStart + (lane.rampTarget - lane.rampStart) * frac;
          volumeTouched = true;
        }
      }
      while (lane.next < lane.points.size()) {
        const hub::HubControlPoint& point = lane.points[lane.next];
        if (frameAtTick(point.tick) > fNow) break;
        ++lane.next;
        const double target = std::clamp(point.value, 0.0, 1.0);
        if (point.fadeTicks <= 0) {
          lane.current = target;
          lane.ramping = false;
        } else {
          const std::int32_t endTick = point.tick + point.fadeTicks;
          if (fNow >= frameAtTick(endTick)) {
            lane.current = target;
            lane.ramping = false;
          } else {
            lane.rampStart = lane.current;
            lane.rampTarget = target;
            lane.rampStartTick = point.tick;
            lane.rampEndTick = endTick;
            lane.ramping = true;
            const double span = static_cast<double>(point.fadeTicks);
            const double frac =
                std::clamp((exactTick - static_cast<double>(point.tick)) / span, 0.0, 1.0);
            lane.current = lane.rampStart + (lane.rampTarget - lane.rampStart) * frac;
          }
        }
        volumeTouched = true;
      }
    };
    advanceLane(channel.volumeLane);
    advanceLane(channel.expressionLane);

    bool pitchTouched = false;
    while (channel.nextVibrato < channel.vibratos.size()) {
      const hub::HubVibrato& vibrato = channel.vibratos[channel.nextVibrato];
      if (frameAtTick(vibrato.tick) > fNow) break;
      ++channel.nextVibrato;
      channel.activeVibrato = vibrato;
      channel.hasVibrato = (vibrato.depthCents > 0.0 && vibrato.rateHz > 0.0);
      pitchTouched = true;
    }

    if (channel.active && channel.hasVibrato && channel.activeVibrato.depthCents > 0.0 &&
        channel.activeVibrato.rateHz > 0.0 && channel.activeVibrato.delayTicks > 0 &&
        fNow == frameAtTick(channel.noteStartTick + channel.activeVibrato.delayTicks)) {
      pitchTouched = true;
    }
    if (channel.active && channel.activeSlide) {
      const std::uint64_t slideEndFrame = frameAtTick(
          channel.currentSlide.tick + std::max<std::int32_t>(1, channel.currentSlide.durationTicks));
      if (fNow >= slideEndFrame) {
        channel.noteBasePitch = channel.currentSlide.endPitch;
        channel.activeSlide = false;
        pitchTouched = true;
      }
    }

    bool noteStarted = false;
    while (channel.next < channel.notes.size()) {
      const ScheduleNote& note = channel.notes[channel.next];
      const std::uint64_t noteFrame = frameAtTick(note.startTick);
      if (noteFrame > fNow) break;
      while (channel.nextSlide < channel.slides.size() &&
             frameAtTick(channel.slides[channel.nextSlide].tick) < noteFrame) {
        ++channel.nextSlide;
      }
      const bool trackMuted = channel.track >= 0 && channel.track < 64 &&
                              (mutedTracksApplied_ & (std::uint64_t{1} << channel.track)) != 0;
      if (channel.active) stopChannel(channel);  // one voice per channel: a new note preempts (counted as started)
      if (!trackMuted) startNote(channel, note);
      ++channel.next;
      noteStarted = true;
    }

    while (channel.nextSlide < channel.slides.size()) {
      const hub::HubPitchSlide& slide = channel.slides[channel.nextSlide];
      if (frameAtTick(slide.tick) > fNow) break;
      ++channel.nextSlide;
      if (!channel.active) continue;
      if (slide.durationTicks <= 0 || fNow >= frameAtTick(slide.tick + slide.durationTicks)) {
        channel.noteBasePitch = slide.endPitch;
        channel.activeSlide = false;
      } else {
        double base = channel.noteBasePitch;
        if (channel.activeSlide) {
          const double span =
              static_cast<double>(std::max<std::int32_t>(1, channel.currentSlide.durationTicks));
          const double frac =
              std::clamp((exactTick - static_cast<double>(channel.currentSlide.tick)) / span, 0.0, 1.0);
          base = channel.slideStartPitch + (channel.currentSlide.endPitch - channel.slideStartPitch) * frac;
        }
        channel.slideStartPitch = base;
        channel.currentSlide = slide;
        channel.activeSlide = true;
      }
      pitchTouched = true;
    }

    if (channel.active) {
      if (volumeTouched) applyVolume(channel);
      const bool needPitch =
          pitchTouched ||
          (modDue && (channel.activeSlide ||
                      (channel.hasVibrato && channel.activeVibrato.depthCents > 0.0 &&
                       channel.activeVibrato.rateHz > 0.0))) ||
          (noteStarted && channel.hasVibrato && channel.activeVibrato.delayTicks <= 0 &&
           channel.activeVibrato.depthCents > 0.0 && channel.activeVibrato.rateHz > 0.0);
      if (needPitch) applyPitch(channel, exactTick);
    }
  }

  bool anyMod = false;
  for (const Channel& channel : channels_) {
    if (needsModulationTick(channel, fNow)) {
      anyMod = true;
      break;
    }
  }
  if (anyMod && nextModulationFrame_ <= fNow) {
    const std::int32_t nextTick = static_cast<std::int32_t>(std::floor(exactTick + 1e-9)) + 1;
    const std::uint64_t nextTickFrame = frameAtTick(nextTick);
    nextModulationFrame_ =
        std::max<std::uint64_t>(fNow + 1, std::min(nextTickFrame, fNow + kMaxModulationStrideFrames));
  }
}

std::uint64_t NesApuRenderer::nextEventFrame(std::uint64_t limitFrame) const noexcept {
  const std::uint64_t fNow = renderedFrames_;
  std::uint64_t nextFrame = limitFrame;
  const auto consider = [&](std::uint64_t candidate) noexcept {
    if (candidate > fNow && candidate < nextFrame) nextFrame = candidate;
  };
  if (dmcArmed_) consider(dmcFallFrame_);
  for (const Channel& channel : channels_) {
    if (channel.active) consider(frameAtTick(channel.endTick));
    if (channel.next < channel.notes.size()) consider(frameAtTick(channel.notes[channel.next].startTick));
    if (channel.volumeLane.next < channel.volumeLane.points.size()) {
      consider(frameAtTick(channel.volumeLane.points[channel.volumeLane.next].tick));
    }
    if (channel.volumeLane.ramping) consider(frameAtTick(channel.volumeLane.rampEndTick));
    if (channel.expressionLane.next < channel.expressionLane.points.size()) {
      consider(frameAtTick(channel.expressionLane.points[channel.expressionLane.next].tick));
    }
    if (channel.expressionLane.ramping) consider(frameAtTick(channel.expressionLane.rampEndTick));
    if (channel.nextVibrato < channel.vibratos.size()) {
      consider(frameAtTick(channel.vibratos[channel.nextVibrato].tick));
    }
    if (channel.active && channel.hasVibrato && channel.activeVibrato.depthCents > 0.0 &&
        channel.activeVibrato.rateHz > 0.0 && channel.activeVibrato.delayTicks > 0) {
      consider(frameAtTick(channel.noteStartTick + channel.activeVibrato.delayTicks));
    }
    if (channel.nextSlide < channel.slides.size()) {
      consider(frameAtTick(channel.slides[channel.nextSlide].tick));
    }
    if (channel.active && channel.activeSlide) {
      consider(frameAtTick(
          channel.currentSlide.tick + std::max<std::int32_t>(1, channel.currentSlide.durationTicks)));
    }
    if (needsModulationTick(channel, fNow)) {
      consider(nextModulationFrame_);
    }
  }
  return nextFrame;
}

void NesApuRenderer::renderSegment(float* left, float* right, std::size_t frames) noexcept {
  apu_.render(left, right, frames);
  // THE MIXER PAN: the 2A03 has one mono output, so a per-track pan can only be applied to the mono
  // mix when every sounding track agrees on the same override (the single-track/mixer-fader case). If
  // tracks carry different pan overrides there is no hardware separation to honour, and the song stays
  // centred rather than inventing a routing. -1 (the default) is the song's own pan and changes nothing.
  int sharedPan = -1;
  bool conflictingPan = false;
  for (const Channel& channel : channels_) {
    if (!channel.active || channel.track < 0 || channel.track >= 64) continue;
    const int pan =
        trackPanOverride_[static_cast<std::size_t>(channel.track)].load(std::memory_order_relaxed);
    if (pan < 0) continue;
    if (sharedPan < 0) {
      sharedPan = pan;
    } else if (sharedPan != pan) {
      conflictingPan = true;
      break;
    }
  }
  const double panValue =
      sharedPan >= 0 && !conflictingPan ? static_cast<double>(std::clamp(sharedPan, 0, 127)) : 64.0;
  const double leftPanGain = panValue <= 64.0 ? 1.0 : (127.0 - panValue) / 63.0;
  const double rightPanGain = panValue >= 64.0 ? 1.0 : panValue / 64.0;
  // The APU mixer is unipolar; a one-pole DC blocker centres the signal on the transport's bus.
  for (std::size_t i = 0; i < frames; ++i) {
    const double x = static_cast<double>(left[i]);
    const double y = x - dcX1_ + 0.995 * dcY1_;
    dcX1_ = x;
    dcY1_ = y;
    const float sample = static_cast<float>(std::clamp(y, -1.0, 1.0));
    left[i] = static_cast<float>(sample * leftPanGain);
    right[i] = static_cast<float>(sample * rightPanGain);
  }
}

void NesApuRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  std::size_t offset = 0;
  while (offset < frames) {
    stepEventsAtCurrentFrame();
    const std::uint64_t nextFrame = nextEventFrame(renderedFrames_ + (frames - offset));
    const std::size_t chunk = static_cast<std::size_t>(
        std::min<std::uint64_t>(frames - offset, nextFrame - renderedFrames_));
    renderSegment(left + offset, right + offset, chunk);
    renderedFrames_ += chunk;
    offset += chunk;
  }
  if (dmcArmed_ && renderedFrames_ >= dmcFallFrame_) {
    dmcArmed_ = false;
    // The core already dropped the level on the sample boundary; this is the driver's second `$4011` write in the trace.
    if (observer_) observer_(dmcFallFrame_, 0x4011, 0x00);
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
