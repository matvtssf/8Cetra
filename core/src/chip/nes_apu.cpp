// Akao Sequencer — the NES APU core. See the header for the measured laws and this increment's named limits.

#include "akseq/chip/nes_apu.h"

#include <algorithm>
#include <cmath>

namespace akseq::chip {
namespace {

constexpr std::array<std::uint8_t, 32> kLengthTable = {
    10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14,
    12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};

constexpr std::array<std::uint8_t, 32> kTriangleSequence = {15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0,
                                                            0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

}  // namespace

NesApu::NesApu(std::uint32_t sampleRate) : sampleRate_(sampleRate == 0 ? kNativeSampleRate : sampleRate) {
  cyclesPerSample_ = kCpuHz / static_cast<double>(sampleRate_);
  reset();
}

void NesApu::reset() noexcept {
  pulses_ = {};
  triangle_ = {};
  noise_ = {};
  dmcLevel_ = 0;
  dmcHoldSamples_ = 0.0;
  frameCarry_ = 0.0;
  frameStep_ = 0;
  mode5_ = false;
}

void NesApu::writeRegister(std::uint16_t address, std::uint8_t value) noexcept {
  switch (address) {
    case 0x4000:
    case 0x4004: {
      Pulse& pulse = pulses_[address == 0x4000 ? 0 : 1];
      pulse.duty = static_cast<std::uint8_t>((value >> 6) & 0x03);
      pulse.envelopeLoop = (value & 0x20) != 0;
      pulse.constantVolume = (value & 0x10) != 0;
      pulse.volume = static_cast<std::uint8_t>(value & 0x0F);
      if (pulse.constantVolume) pulse.envelopeDecay = pulse.volume;
      break;
    }
    case 0x4001:
    case 0x4005:
      // Sweep is parsed-but-not-applied (named limit).
      break;
    case 0x4002:
      pulses_[0].timer = static_cast<std::uint16_t>((pulses_[0].timer & 0x0700) | value);
      break;
    case 0x4003: {
      Pulse& pulse = pulses_[0];
      pulse.timer = static_cast<std::uint16_t>((pulse.timer & 0x00FF) | ((value & 0x07) << 8));
      pulse.lengthCounter = kLengthTable[static_cast<std::size_t>((value >> 3) & 0x1F)];
      if (pulse.enabled) {
        pulse.step = 0;
        pulse.phase = 0.0;
      }
      break;
    }
    case 0x4006:
      pulses_[1].timer = static_cast<std::uint16_t>((pulses_[1].timer & 0x0700) | value);
      break;
    case 0x4007: {
      Pulse& pulse = pulses_[1];
      pulse.timer = static_cast<std::uint16_t>((pulse.timer & 0x00FF) | ((value & 0x07) << 8));
      pulse.lengthCounter = kLengthTable[static_cast<std::size_t>((value >> 3) & 0x1F)];
      if (pulse.enabled) {
        pulse.step = 0;
        pulse.phase = 0.0;
      }
      break;
    }
    case 0x4008:
      triangle_.lengthHalt = (value & 0x80) != 0;
      break;
    case 0x400A:
      triangle_.timer = static_cast<std::uint16_t>((triangle_.timer & 0x0700) | value);
      break;
    case 0x400B:
      triangle_.timer = static_cast<std::uint16_t>((triangle_.timer & 0x00FF) | ((value & 0x07) << 8));
      triangle_.lengthCounter = kLengthTable[static_cast<std::size_t>((value >> 3) & 0x1F)];
      if (triangle_.enabled) {
        triangle_.step = 0;
        triangle_.phase = 0.0;
      }
      break;
    case 0x400C:
      noise_.envelopeLoop = (value & 0x20) != 0;
      noise_.constantVolume = (value & 0x10) != 0;
      noise_.volume = static_cast<std::uint8_t>(value & 0x0F);
      if (noise_.constantVolume) noise_.envelopeDecay = noise_.volume;
      break;
    case 0x400E:
      noise_.mode = (value & 0x80) != 0;
      noise_.periodIndex = static_cast<std::uint8_t>(value & 0x0F);
      break;
    case 0x400F:
      noise_.lengthCounter = kLengthTable[static_cast<std::size_t>((value >> 3) & 0x1F)];
      if (noise_.enabled) noise_.phase = 0.0;
      break;
    case 0x4010:
      // DMC rate/IRQ/loop: parsed but not applied (no memory reader - see the header).
      break;
    case 0x4011:
      // THE DIRECT DAC. The 2A03 keeps only the top seven bits of this register, and the level is the DMC channel's
      // whole contribution to the mixer while no sample is being fetched. This is the NES Final Fantasy kick's
      // entire sound (docs/39 §5.1: two writes, 127 then 0).
      dmcLevel_ = static_cast<std::uint8_t>(value & 0x7F);
      break;
    case 0x4012:
    case 0x4013:
      // DMC sample address/length: parsed but not applied (named limit).
      break;
    case 0x4015: {
      pulses_[0].enabled = (value & 0x01) != 0;
      pulses_[1].enabled = (value & 0x02) != 0;
      triangle_.enabled = (value & 0x04) != 0;
      noise_.enabled = (value & 0x08) != 0;
      if ((value & 0x01) == 0) pulses_[0].lengthCounter = 0;
      if ((value & 0x02) == 0) pulses_[1].lengthCounter = 0;
      if ((value & 0x04) == 0) triangle_.lengthCounter = 0;
      if ((value & 0x08) == 0) noise_.lengthCounter = 0;
      // BIT 4 IS THE DMC'S ENABLE. Disabling the channel does NOT reset the DAC level on hardware (the level holds
      // until something writes $4011), so neither does it here - the renderer owns the level.
      break;
    }
    case 0x4017:
      mode5_ = (value & 0x80) != 0;
      frameStep_ = 0;
      break;
    default:
      break;
  }
}

void NesApu::stepEnvelope(std::uint8_t& divider, std::uint8_t& decay, std::uint8_t volume, bool constantVolume,
                          bool loop, bool& enabled) noexcept {
  if (constantVolume) {
    decay = volume;
    return;
  }
  if (divider == 0) {
    divider = volume;
    if (decay > 0) {
      --decay;
    } else if (loop) {
      decay = 15;
    }
  } else {
    --divider;
  }
  (void)enabled;
}

void NesApu::clockEnvelopes() noexcept {
  stepEnvelope(pulses_[0].envelopeDivider, pulses_[0].envelopeDecay, pulses_[0].volume, pulses_[0].constantVolume,
               pulses_[0].envelopeLoop, pulses_[0].enabled);
  stepEnvelope(pulses_[1].envelopeDivider, pulses_[1].envelopeDecay, pulses_[1].volume, pulses_[1].constantVolume,
               pulses_[1].envelopeLoop, pulses_[1].enabled);
  stepEnvelope(noise_.envelopeDivider, noise_.envelopeDecay, noise_.volume, noise_.constantVolume,
               noise_.envelopeLoop, noise_.enabled);
}

void NesApu::stepFrameSequencer() noexcept {
  // NESdev APU Frame Counter, measured tables: 4-step mode clocks the ENVELOPES on every step (240 Hz), and the
  // length counters/sweeps on steps 2 and 4 (120 Hz); 5-step mode clocks envelopes on steps 1,2,3,5 and length on
  // 2 and 5 (≈192 Hz / ≈96 Hz). The previous draft clocked the envelope on step 1 only - measured against the
  // documented rate table, that was wrong.
  if (!mode5_) {
    clockEnvelopes();
    if (frameStep_ == 1 || frameStep_ == 3) stepLengthCounters();
    frameStep_ = (frameStep_ + 1) & 3;
    return;
  }
  if (frameStep_ != 3) clockEnvelopes();
  if (frameStep_ == 1 || frameStep_ == 4) stepLengthCounters();
  frameStep_ = (frameStep_ + 1) % 5;
}

void NesApu::stepLengthCounters() noexcept {
  for (Pulse& pulse : pulses_) {
    if (pulse.enabled && !pulse.envelopeLoop && pulse.lengthCounter > 0) --pulse.lengthCounter;
  }
  if (triangle_.enabled && !triangle_.lengthHalt && triangle_.lengthCounter > 0) --triangle_.lengthCounter;
  if (noise_.enabled && !noise_.envelopeLoop && noise_.lengthCounter > 0) --noise_.lengthCounter;
}

void NesApu::clockPulse(Pulse& pulse, double cpuCycles) noexcept {
  if (!pulse.enabled || pulse.lengthCounter == 0) {
    pulse.output = 0.0F;
    return;
  }
  const double period = 2.0 * (static_cast<double>(pulse.timer) + 1.0);  // CPU cycles per sequencer step
  const double dPhase = cpuCycles / (period * 8.0);
  const std::uint8_t pattern = kDutyPatterns[static_cast<std::size_t>(pulse.duty & 0x03)];
  const double u0 = pulse.phase * 8.0;
  const double u1 = u0 + dPhase * 8.0;
  double dutyAvg = 0.0;
  if (dPhase <= 0.0) {
    dutyAvg = static_cast<double>((pattern >> (static_cast<int>(std::floor(u0)) & 7)) & 1);
  } else {
    const int kStart = static_cast<int>(std::floor(u0));
    const int kEnd = static_cast<int>(std::floor(u1));
    double acc = 0.0;
    if (kStart == kEnd) {
      acc = static_cast<double>((pattern >> (kStart & 7)) & 1) * (u1 - u0);
    } else {
      acc += static_cast<double>((pattern >> (kStart & 7)) & 1) * (static_cast<double>(kStart + 1) - u0);
      const int fullSteps = kEnd - (kStart + 1);
      const int fullCycles = fullSteps >> 3;
      if (fullCycles > 0) {
        int ones = 0;
        for (int b = 0; b < 8; ++b) ones += (pattern >> b) & 1;
        acc += static_cast<double>(fullCycles * ones);
      }
      const int remSteps = fullSteps & 7;
      for (int s = 0; s < remSteps; ++s) {
        acc += static_cast<double>((pattern >> ((kStart + 1 + fullCycles * 8 + s) & 7)) & 1);
      }
      acc += static_cast<double>((pattern >> (kEnd & 7)) & 1) * (u1 - static_cast<double>(kEnd));
    }
    dutyAvg = acc / (u1 - u0);
  }
  pulse.phase = std::fmod(pulse.phase + dPhase, 1.0);
  if (pulse.phase < 0.0) pulse.phase += 1.0;
  const std::uint8_t volume = pulse.constantVolume ? pulse.volume : pulse.envelopeDecay;
  pulse.output = static_cast<float>(dutyAvg) * static_cast<float>(volume);
}

void NesApu::clockTriangle(double cpuCycles) noexcept {
  if (!triangle_.enabled || triangle_.lengthCounter == 0) {
    triangle_.output = 0.0F;
    triangle_.sounding = false;
    return;
  }
  triangle_.sounding = true;
  // THE TRIANGLE'S TIMER IS IN CPU CYCLES, NOT APU CYCLES - one step every (timer + 1) CPU cycles, 32 steps a
  // revolution, so f = CPU / (32 * (timer + 1)). The pulse channels step every OTHER CPU cycle (their 16 in the
  // pulse law is 8 steps x 2), and this function used to apply that same 2x here: the generated triangle ran an
  // OCTAVE LOW while `triangleFrequencyHz()` reported the correct law, so every check that read the law passed
  // and the audio was wrong (the NES landing also drops the triangle by 12 semitones because "channel 3 sounds
  // an octave lower than the squares", which turned the same slip into two octaves).
  const double period = static_cast<double>(triangle_.timer) + 1.0;  // CPU cycles per sequencer step
  triangle_.phase = std::fmod(triangle_.phase + cpuCycles / (period * 32.0), 1.0);
  if (triangle_.phase < 0.0) triangle_.phase += 1.0;
  const int index = static_cast<int>(triangle_.phase * 32.0) & 31;
  triangle_.output = static_cast<float>(kTriangleSequence[static_cast<std::size_t>(index)] - 7.5) / 7.5F;
}

void NesApu::clockNoise(double cpuCycles) noexcept {
  if (!noise_.enabled || noise_.lengthCounter == 0) {
    noise_.output = 0.0F;
    return;
  }
  noise_.phase += cpuCycles /
                  static_cast<double>(kNoisePeriodTable[static_cast<std::size_t>(noise_.periodIndex)]);
  while (noise_.phase >= 1.0) {
    noise_.phase -= 1.0;
    const std::uint16_t feedback = static_cast<std::uint16_t>(noise_.shift & 1) ^
                                   static_cast<std::uint16_t>((noise_.shift >> (noise_.mode ? 6 : 1)) & 1);
    noise_.shift = static_cast<std::uint16_t>((noise_.shift >> 1) | (feedback << 14));
  }
  const std::uint8_t volume = noise_.constantVolume ? noise_.volume : noise_.envelopeDecay;
  noise_.output = (noise_.shift & 1) ? 0.0F : static_cast<float>(volume);
}

void NesApu::mix() noexcept {
  const float p1 = pulses_[0].output;
  const float p2 = pulses_[1].output;
  // The triangle DAC term is silent only when the channel is NOT sounding: a sounding triangle at sequence position 0
  // is a real -1 output, not silence (the previous draft mapped silence to the mid-point, leaving a DC term).
  const float t = triangle_.sounding ? (triangle_.output * 7.5F + 7.5F) : 0.0F;
  const float n = noise_.output;
  // THE DMC TERM. The TND formula's three inputs are the triangle's DAC level, the noise volume and the DMC's direct
  // DAC level; without `d` the 2A03's whole DMC output - the NES Final Fantasy kick - was absent from the mix no
  // matter what the renderer wrote to $4011.
  const float d = static_cast<float>(dmcLevel_);
  const float pulseOut = 95.88F / (8128.0F / (p1 + p2) + 100.0F);
  const float tndOut = 159.79F / (1.0F / (t / 8227.0F + n / 12241.0F + d / 22638.0F) + 100.0F);
  const float mixed = pulseOut + tndOut;
  // The mixer's own scale is 0..~1 with 0 = silence (the DAC is unipolar; a transport that needs a centred bus applies
  // its own DC block). Clamp only to the float bus's [-1,1] range.
  lastMix_ = std::clamp(mixed, 0.0F, 1.0F);
}

void NesApu::holdDmcLevel(double seconds) noexcept {
  dmcHoldSamples_ = std::max(1.0, seconds * static_cast<double>(sampleRate_));
}

void NesApu::render(float* left, float* right, std::size_t frames) noexcept {
  for (std::size_t i = 0; i < frames; ++i) {
    // The frame clock advances on exact fractional CPU time per sample so long renders stay locked to 240 Hz.
    frameCarry_ += cyclesPerSample_ * (240.0 / kCpuHz);
    while (frameCarry_ >= 1.0) {
      frameCarry_ -= 1.0;
      stepFrameSequencer();
    }
    // THE SCHEDULED DAC HOLD EXPIRES ON A SAMPLE BOUNDARY, not at a render block's edge: the kick is 1.42-1.5 ms
    // (about 66 samples at 44.1 kHz) and a block-sized quantisation would stretch it by up to a whole block.
    if (dmcHoldSamples_ > 0.0) {
      dmcHoldSamples_ -= 1.0;
      if (dmcHoldSamples_ <= 0.0) {
        dmcHoldSamples_ = 0.0;
        dmcLevel_ = 0;
      }
    }
    clockPulse(pulses_[0], cyclesPerSample_);
    clockPulse(pulses_[1], cyclesPerSample_);
    clockTriangle(cyclesPerSample_);
    clockNoise(cyclesPerSample_);
    mix();
    left[i] = lastMix_;
    right[i] = lastMix_;
  }
}

double NesApu::pulseFrequencyHz(int channel) const noexcept {
  if (channel < 0 || channel > 1) return 0.0;
  const Pulse& pulse = pulses_[static_cast<std::size_t>(channel)];
  if (pulse.timer == 0) return 0.0;
  return kCpuHz / (16.0 * (static_cast<double>(pulse.timer) + 1.0));
}

double NesApu::triangleFrequencyHz() const noexcept {
  if (triangle_.timer == 0) return 0.0;
  return kCpuHz / (32.0 * (static_cast<double>(triangle_.timer) + 1.0));
}

double NesApu::noiseFrequencyHz() const noexcept {
  const double period = static_cast<double>(kNoisePeriodTable[static_cast<std::size_t>(noise_.periodIndex)]);
  return kCpuHz / period;
}

std::uint8_t NesApu::pulseVolume(int channel) const noexcept {
  if (channel < 0 || channel > 1) return 0;
  const Pulse& pulse = pulses_[static_cast<std::size_t>(channel)];
  return pulse.constantVolume ? pulse.volume : pulse.envelopeDecay;
}

bool NesApu::channelActive(int channel) const noexcept {
  switch (channel) {
    case 0:
      return pulses_[0].enabled && pulses_[0].lengthCounter > 0;
    case 1:
      return pulses_[1].enabled && pulses_[1].lengthCounter > 0;
    case 2:
      return triangle_.enabled && triangle_.lengthCounter > 0;
    case 3:
      return noise_.enabled && noise_.lengthCounter > 0;
    default:
      return false;
  }
}

}  // namespace akseq::chip
