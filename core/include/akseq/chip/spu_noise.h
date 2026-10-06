// Akao Sequencer — the SPU's noise generator (SPUCNT bit per voice, "NON").
//
// ---------------------------------------------------------------------------------------------
// WHAT THE HARDWARE DOES, AND ONE THING THE FEATURE REQUEST GETS WRONG
//
// A voice whose NON bit (1F801D94h/1F801D96h) is set does not play its ADPCM sample at all: the
// sample it multiplies by its envelope is the output of ONE pseudo-random generator that is shared
// by every noise voice on the chip.
//
// There is no per-voice noise clock. nocash is explicit:
//
//   "Defines the ADPCM sample rate (1000h = 44100Hz). This register (and PMON) does only affect the
//    ADPCM sample frequency (but not the Noise frequency, which is defined - and shared for all
//    voices - in the SPUCNT register)."
//   -- PSXSPX SPU ADPCM Pitch, on 1F801C04h (VxPitch)
//
// The sequencer side of this project agrees with that reading: the AKAO opcode table has a
// `0xAC NoiseClock` command with an operand (`core/src/codec/akao/akao_seq.cpp:52`), which is a
// register write to a chip-wide clock — it would be meaningless as a per-voice value, and there is
// no per-voice noise-pitch opcode. So the generator here is global and its rate comes from SPUCNT
// bits 8..13, and the request's "with its own clock derived from the voice pitch" is NOT what the
// hardware does. Implementing a per-voice clock would have been inventing a feature and calling it
// emulation; `setClock` is the register that actually controls it.
//
// ---------------------------------------------------------------------------------------------
// THE GENERATOR
//
// The LFSR is the one pcsx-r derived and DuckStation ships ("Dr Hell's noise waveform",
// src/core/spu.cpp UpdateNoise): a 32-bit shift register whose next bit comes from a 64-entry
// waveform table indexed by bits 10..15. One step happens when a free-running counter crosses a
// threshold set by the clock field:
//
//   level   = (8000h >> (clock >> 2)) << 16          ; threshold, in 16.16 units
//   count  += 10000h + freq_add[clock & 3]
//   if (count & FFFFh) >= freq_add[4] { count += 10000h; count -= freq_add[clock & 3] }
//   if count < level: return                          ; not yet
//   count %= level
//   level   = (level << 1) | wave_add[(level >> 10) & 3Fh]
//
// The rate that works out to is kSpuNativeRate * 2^((clock>>2) - 15) steps per second: 44100 Hz at
// clock 60..63, down to 1.35 Hz at clock 0..3. The voice reads the low 16 bits as a signed sample.
//
// The tables are a documented approximation of the hardware LFSR by a third party (pcsx-r), not a
// transcription of the chip's own ROM. That is recorded rather than hidden: the generator's rate,
// its 16-bit signed output and its shared-per-chip nature are hardware properties, while the exact
// bit sequence is that implementation's. A known-answer test pins our transcription of it so the
// two cannot drift apart silently.

#pragma once

#include <array>
#include <cstdint>

#include "akseq/chip/spu_rate.h"

namespace akseq::chip::spu {

// The waveform the shift register is fed with, one bit per step.
inline constexpr std::array<std::uint8_t, 64> kNoiseWaveAdd = {
    {1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0,
     0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1, 0, 1, 1, 0, 1, 0, 0, 1}};

// The fractional part of the counter increment: an extra 0/84/140/180 on top of 10000h, plus a
// rounding threshold of 210.
inline constexpr std::array<std::uint8_t, 5> kNoiseFreqAdd = {{0, 84, 140, 180, 210}};

struct NoiseGenerator {
  // Power-on state. Both implementations this is modelled on start the register at 1, not 0, so the
  // generator is never stuck on an all-zero register.
  std::uint32_t count = 0;
  std::uint32_t level = 1;
  std::uint32_t clock = 0;  // SPUCNT bits 8..13

  void reset() noexcept {
    count = 0;
    level = 1;
    clock = 0;
  }
  // Power-on state of the generator ONLY, keeping the clock register. A rewind means the generator
  // restarts, not that the driver's NoiseClock setting is lost.
  void resetState() noexcept {
    count = 0;
    level = 1;
  }

  // SPUCNT bits 8..13. Six bits, so a write of anything wider is masked the way the register is.
  void setClock(std::uint32_t value) noexcept { clock = value & 0x3Fu; }
  [[nodiscard]] std::uint32_t stepRateHz() const noexcept {
    return (kSpuNativeRate * (1u << (clock >> 2))) >> 15;
  }

  // The sample every noise voice multiplies by its envelope, as the hardware's signed 16-bit value.
  [[nodiscard]] std::int16_t sample() const noexcept {
    return static_cast<std::int16_t>(static_cast<std::uint16_t>(level & 0xFFFFu));
  }
  [[nodiscard]] std::uint32_t rawLevel() const noexcept { return level; }

  // One step of the free-running counter, i.e. one SPU output frame.
  void tick() noexcept {
    const std::uint32_t threshold = (0x8000u >> (clock >> 2)) << 16;
    count += 0x10000u + kNoiseFreqAdd[clock & 3u];
    if ((count & 0xFFFFu) >= kNoiseFreqAdd[4]) {
      count += 0x10000u;
      count -= kNoiseFreqAdd[clock & 3u];
    }
    if (count < threshold) return;
    count %= threshold;
    level = (level << 1) | kNoiseWaveAdd[(level >> 10) & 63u];
  }
};

}  // namespace akseq::chip::spu
