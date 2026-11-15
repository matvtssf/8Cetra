// Akao Sequencer — the NES APU (2A03) sound core (docs/189 §189.5 P5 groundwork).
//
// WHY THIS EXISTS. docs/189 P5 asks for the NES's own engine behind `play::Renderer`; a Renderer needs a deterministic
// sample generator first. This is that generator: the five channels the 2A03 exposes to music (two pulse, triangle,
// noise, plus the frame sequencer that clocks their envelopes/length counters), at the NTSC CPU rate. It is a CORE, not
// yet a `Renderer` adapter - the next round wires it to a `HubSchedule`.
//
// MEASURED HARDWARE FACTS (the laws the checks pin; sources are the standard 2A03 timing tables):
//   * NTSC CPU clock 1,789,773 Hz; frame sequencer at 240 Hz (quarter/half-frame clocks).
//   * Pulse: timer period = (timer+1)*2 CPU cycles per sequencer step; 8-step duty patterns; frequency =
//     CPU / (16 * (timer + 1)). Triangle: 32-step, CPU / (32 * (timer + 1)). Noise: the 16-entry NTSC period table.
//   * Length counter table and the 4/5-step frame sequencing are the documented values.
//   * Mixer: the non-linear `pulse_out`/`tnd_out` formulas (95.88/(8128/(p1+p2)+100) and
//     159.79/(1/(t/8227+n/12241)+100)).
//
// NAMED limits of this increment: sweep units are parsed but not applied; the triangle's linear counter is not applied;
// sample output is the mono mix at the requested rate (fractional CPU-cycle stepping, so a sample can land mid-cycle -
// the error is below one CPU cycle and is stated, not hidden).
//
// THE DMC CHANNEL IS ITS OUTPUT LEVEL (`$4011`), NOT A MEMORY READER. The 2A03's delta-modulation channel can play a
// sample out of CPU memory, and none of the drivers this core serves uses that: the NES Final Fantasy kick is the
// `$4011` DIRECT DAC - the measured stream is exactly two writes per hit (127 then 0, median 1.42 ms apart, no decay,
// no sweep; docs/39 §5.1 and `nes_bank.h`'s `kNesKickWidthMs`). So `$4011` sets the DAC level and the level enters the
// mixer's TND formula as the `d` term, which is what makes the kick a full-scale rectangle instead of silence. `$4010`
// (rate/IRQ/loop), `$4012`/`$4013` (address/length) and the memory fetch are parsed-but-not-modelled and named here.
#pragma once

#include <array>
#include <cstdint>
#include <cstddef>

namespace akseq::chip {

class NesApu {
 public:
  static constexpr double kCpuHz = 1789773.0;
  static constexpr std::uint32_t kNativeSampleRate = 44100;
  // The DMC DAC is seven bits wide (the register keeps 0..127).
  static constexpr std::uint8_t kDmcMaxLevel = 127;

  explicit NesApu(std::uint32_t sampleRate = kNativeSampleRate);

  void reset() noexcept;
  // 0x4000..0x4017, the APU register window.
  void writeRegister(std::uint16_t address, std::uint8_t value) noexcept;
  // HOLD THE DMC'S DAC AT ITS CURRENT LEVEL FOR `seconds`, then drop it to zero. THE KICK'S SHAPE, at the core's
  // own sample resolution: the 2A03 driver's kick is two `$4011` writes (127 then 0) a measured 1.42-1.5 ms apart
  // (docs/39 §5.1), and an import cannot emit the second write as a sequence command - so the width is scheduled
  // here instead of being approximated to a render block. A `$4011` write inside the window re-arms it.
  void holdDmcLevel(double seconds) noexcept;
  // Render `frames` of the mono mix; both outputs get the same signal (the APU has no pan).
  void render(float* left, float* right, std::size_t frames) noexcept;

  // --- introspection for checks (no rendering side effects) ------------------------------------------
  [[nodiscard]] double pulseFrequencyHz(int channel) const noexcept;
  [[nodiscard]] double triangleFrequencyHz() const noexcept;
  [[nodiscard]] double noiseFrequencyHz() const noexcept;
  [[nodiscard]] std::uint8_t pulseVolume(int channel) const noexcept;
  [[nodiscard]] bool channelActive(int channel) const noexcept;  // 0/1 pulse, 2 triangle, 3 noise
  [[nodiscard]] std::uint8_t dmcLevel() const noexcept { return dmcLevel_; }  // $4011, 0..127
  [[nodiscard]] bool frameCounterMode5() const noexcept { return mode5_; }

 private:
  struct Pulse {
    std::uint8_t duty = 0;
    std::uint8_t volume = 15;
    bool envelopeLoop = false;
    bool constantVolume = false;
    std::uint16_t timer = 0;
    std::uint8_t lengthCounter = 0;
    std::uint8_t envelopeDivider = 0;
    std::uint8_t envelopeDecay = 15;
    bool enabled = false;
    int cycle = 0;
    int step = 0;
    double phase = 0.0;
    float output = 0.0F;
  };
  struct Triangle {
    std::uint16_t timer = 0;
    std::uint8_t lengthCounter = 0;
    bool enabled = false;
    bool sounding = false;  // clocked channel with a non-zero length counter (the mixer's t term)
    int cycle = 0;
    int step = 0;
    double phase = 0.0;
    float output = 0.0F;
  };
  struct Noise {
    std::uint8_t periodIndex = 0;
    bool mode = false;
    std::uint8_t volume = 15;
    bool envelopeLoop = false;
    bool constantVolume = false;
    std::uint16_t timer = 0;
    std::uint8_t lengthCounter = 0;
    std::uint8_t envelopeDivider = 0;
    std::uint8_t envelopeDecay = 15;
    bool enabled = false;
    std::uint16_t shift = 1;
    int cycle = 0;
    double phase = 0.0;
    float output = 0.0F;
  };

  static constexpr std::array<std::uint16_t, 16> kNoisePeriodTable = {
      4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068};
  static constexpr std::array<std::uint8_t, 8> kDutyPatterns = {0x01, 0x03, 0x07, 0x0F, 0x1F, 0x3F, 0x7F, 0xFF};

  void stepFrameSequencer() noexcept;
  void clockEnvelopes() noexcept;
  void stepEnvelope(std::uint8_t& divider, std::uint8_t& decay, std::uint8_t volume,
                    bool constantVolume, bool loop, bool& enabled) noexcept;
  void stepLengthCounters() noexcept;
  void clockPulse(Pulse& pulse, int cpuCycles) noexcept;
  void clockTriangle(int cpuCycles) noexcept;
  void clockNoise(int cpuCycles) noexcept;
  void mix() noexcept;

  std::uint32_t sampleRate_ = kNativeSampleRate;
  double cyclesPerSample_ = kCpuHz / static_cast<double>(kNativeSampleRate);
  double cpuCarry_ = 0.0;
  double frameCarry_ = 0.0;
  bool mode5_ = false;
  int frameStep_ = 0;
  float lastMix_ = 0.0F;
  std::array<Pulse, 2> pulses_{};
  Triangle triangle_{};
  Noise noise_{};
  // $4011's direct DAC level, 0..127: the DMC channel's contribution to the mixer. See the header's note on why the
  // memory reader is not modelled.
  std::uint8_t dmcLevel_ = 0;
  // Sample-accurate countdown of the scheduled DAC hold (0 = none armed).
  double dmcHoldSamples_ = 0.0;
};

}  // namespace akseq::chip
