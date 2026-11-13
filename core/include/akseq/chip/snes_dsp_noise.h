// Akao Sequencer — the S-DSP's shared noise GENERATOR (docs/189 P3c-7), from the documented hardware law.
//
// WHAT IT IS. One 15-bit linear-feedback generator is shared by all eight voices; the NON register ($3D) selects
// which voices output it instead of their BRR sample, and the FLG register's bits 0..4 ($6C) give the ONE noise
// clock for every voice (0 = stopped; the rate periods are the same "1,3,5 SHL n" table the ADSR/GAIN rates use).
//
// NAMING NOTE: `chip/snes_noise.h` is a different, older module (the noise CLOCK conversion law between the S-DSP's
// NCK and the PSX SPU's clock, shared by the converters/writers). This header is the GENERATOR itself; the two are
// deliberately separate files so one agent's clock conversion cannot collide with the renderer's LFSR.
//
// THE LAW, verbatim from fullsnes: the level starts at -4000h and, at the selected noise rate, updates as
//   Level = ((Level SHR 1) AND 3FFFh) OR ((Level.Bit0 XOR Level.Bit1) SHL 14)
// The result is a signed 15-bit value (-4000h..+3FFFh) that REPLACES the sample going into the voice's envelope and
// volume; the voice's pitch and the Gaussian interpolation have no effect on it (hardware note: the pitch registers
// are ignored and gaussian interpolation is not applied on noise). Fullsnes also notes that a BRR block with End+
// Mute still ends the voice: the caller's sample/loop handling keeps that behaviour because the engine keeps the
// BRR cursor running.
//
// ONE CLOCK, NOT PER VOICE. The counter here is advanced once per S-DSP 32 kHz tick by the caller; the engine steps
// it on its host clock (32 kHz / host rate), the same named host-rate approximation as its resampler.

#ifndef AKSEQ_CHIP_SNES_DSP_NOISE_H
#define AKSEQ_CHIP_SNES_DSP_NOISE_H

#include <cstdint>

namespace akseq::chip::snes {

class SdspNoise {
 public:
  // The 5-bit rate's period in 32 kHz samples (0 = stopped). This is the documented "1,3,5 SHL n" table.
  [[nodiscard]] static int periodForRate(int rateIndex) noexcept;

  void reset() noexcept;  // level back to its power-on value (-4000h)
  // FLG bits 0..4. Rate 0 stops the generator (the level holds).
  void configure(int rateIndex) noexcept;
  void step() noexcept;  // one 32 kHz tick of the clock
  [[nodiscard]] std::int16_t level() const noexcept;  // signed 15-bit output, -16384..16383
  [[nodiscard]] int rate() const noexcept { return rate_; }

 private:
  int rate_ = 0;
  int phase_ = 0;
  std::uint32_t level_ = 0x4000;  // 15-bit two's complement representation of -4000h
};

}  // namespace akseq::chip::snes

#endif  // AKSEQ_CHIP_SNES_DSP_NOISE_H
