// Akao Sequencer — PlayStation SPU pitch / sample step.
//
// A voice plays its 28-sample blocks at a programmable rate. Register 1F801C04h+N*10h ("ADPCM
// sample rate", VxPitch) is a 12.4 fixed-point step through the sample data: 0x1000 means "one
// sample per 44.1 kHz output sample", i.e. 44100 Hz, and 0 means "stopped".
//
// Source: [S1] nocash, "PSXSPX — SPU ADPCM Pitch", https://problemkaputt.de/psxspx-spu-adpcm-pitch.htm
//
//   Pitch Counter: Counter = Counter + Step ; Counter.Bit12 and up = sample within the block
//                  Counter.Bit3..11 = 8-bit interpolation index
//
// The register itself is 16 bits, but values above 0x3FFF are clipped to 0x4000 (4 samples per
// output sample) on hardware; the extra range only matters with pitch modulation, which is out of
// scope for M6.
//
// WHAT IS HERE NOW, AND WHAT IS STILL NOT
//   * 4-point Gaussian interpolation IS implemented — see spu_gauss.h and Voice::interpolated().
//     The index this file produces (bits 3..11 of the counter, of which the interpolation uses
//     bits 4..11) is the one the table needs.
//   * Pitch modulation (PMON) IS implemented — see modulatedStep() below and Voice::advanceTick.
//   * Noise mode IS implemented — see spu_noise.h. It does not belong in this file: the noise clock
//     is a chip-wide SPUCNT field, not a per-voice pitch.
//   * FM (the cross-channel amplitude modulation of the SPU's "FM" mode) is still not implemented;
//     nothing in the AKAO format reaches it.

#pragma once

#include <cstddef>
#include <cstdint>

#include "akseq/chip/spu_rate.h"

namespace akseq::chip::spu {

// 0x1000 == 44100 Hz (one sample per output sample at the chip's own clock).
inline constexpr std::uint16_t kPitchUnity = 0x1000;
// Hardware clips the effective step to 0x4000 (176.4 kHz) when it is used for playback.
inline constexpr std::uint16_t kPitchMax = 0x4000;

// Pitch modulation (1F801D90h PMON): a voice's step is multiplied by the previous voice's
// post-envelope amplitude, which the hardware treats as an unsigned factor with 8000h as unity.
//
// The published sequence (nocash, "Pitch Counter"; DuckStation SampleVoice):
//   Factor = VxOUTX(x-1)          ; -8000h..+7FFFh, the previous voice's enveloped sample
//   Factor = Factor + 8000h       ; 0000h..FFFFh, i.e. 0.00 .. 1.99
//   Step   = SignExpand16to32(Step)          ; a documented glitch for VxPitch above 7FFFh
//   Step   = (Step * Factor) SAR 15
//   Step   = Step AND 0000FFFFh              ; the same glitch truncating the product back to 16
//   if Step > 3FFFh then Step = 4000h
// The two glitch steps matter only for a register above 7FFFh, which hardware does not produce, but
// they are implemented as written rather than simplified away.
[[nodiscard]] inline std::uint16_t modulatedStep(std::uint16_t step, std::int32_t previousVoiceValue) noexcept {
  const std::int32_t clamped = previousVoiceValue < -0x8000 ? -0x8000
                              : previousVoiceValue > 0x7FFF ? 0x7FFF
                                                            : previousVoiceValue;
  const std::uint32_t factor = static_cast<std::uint32_t>(clamped + 0x8000);
  const std::int32_t signExpanded = static_cast<std::int16_t>(step);
  const std::uint32_t product =
      static_cast<std::uint32_t>((signExpanded * static_cast<std::int32_t>(factor)) >> 15) & 0xFFFFu;
  return static_cast<std::uint16_t>(product);
}

// THE S-DSP'S OWN PITCH-MODULATION LAW (SNES sources), from the hardware emulator's source.
//
// The PSX law above is a *different chip*: it clips the effective step at 4x unity (0x4000), which is a
// real PSX hardware limit but wrong for an S-DSP song. Mesen's S-DSP (the fork under
// F:\InfinityTester\SNES Version\mesen-mcp, Core/SNES/DSP/DspVoice.cpp Step3c) computes
//
//     Pitch = VxPITCH + (((OutX[x-1] >> 5) * VxPITCH) >> 10)
//
// The result is the MODULATED PITCH REGISTER. It is deliberately not clamped here to the physical step
// ceiling: the 0x7FFF below is the interpolation-position saturation (Step4's `if(pos > 0x7FFF) pos =
// 0x7FFF`), which is reachable inside a single DSP sample's add but is NOT a legal sustained rate. The
// legal ceiling is applied by the voice as `Voice::stepLimit`, from `snesStepLimit()` below - see why in
// that function's comment. The depth itself is the point of this function and is proportional to `step`
// (the voice's pitch register, which encodes the sample rate), which is the "modulation depth is based on
// samplerate" behaviour.
[[nodiscard]] inline std::uint16_t snesModulatedStep(std::uint16_t step, std::int32_t previousVoiceValue,
                                                     int scalePercent = 100) noexcept {
  const std::int32_t scaled = previousVoiceValue * scalePercent / 100;
  const std::int32_t pitch = static_cast<std::int32_t>(step);
  const std::int32_t modulated = pitch + (((scaled >> 5) * pitch) >> 10);
  if (modulated <= 0) return 0;
  if (modulated > 0x7FFF) return 0x7FFF;
  return static_cast<std::uint16_t>(modulated);
}

// THE S-DSP'S PHYSICAL STEP CEILING, CONVERTED TO THIS CHIP'S STEP UNITS.
//
// Mesen's Step4 decodes at most ONE four-sample BRR group per DSP sample and the interpolation position
// saturates at 0x7FFF. A direct port of that loop (`scratch/ctsfx/pm/mesen_ref_sim.py`, report in the same
// directory) measures the long-run rate exactly: min(Pitch, 0x4000)/0x1000 source samples per 32000 Hz
// DSP sample. 0x4000 - four source samples per DSP sample - is therefore the hardware ceiling on the
// ADVANCE RATE, and it is a different thing from the 0x7FFF saturation of the position add.
//
// THE UNIT CONVERSION, which is the part that is easy to get wrong. `Voice::pitch` is in THIS model's
// units: 0x1000 is one source sample per OUTPUT sample (spu_pitch.h's PSX definition). A native S-DSP
// register V maps to that unit through the bank's stored sample rate: AkaoBank::pitchFor folds
// storedRateHz/44100 into the articulation's unity key and multiplies by kSpuNativeRate/outputRate, so
//     P_app = V * storedRateHz / outputRate.
// Hence the hardware ceiling V = 0x4000 is
//     P_app = 0x4000 * storedRateHz / outputRate,
// which for a typical 32000 Hz-stored BRR row is 11889 at 44100 Hz output and 10923 at 48000 Hz - NOT
// 0x4000 and certainly not 0x7FFF. Using 0x7FFF as the cap (the value the first S-DSP PM fix used) let a
// PM-pushed carrier advance up to EIGHT source samples per DSP sample where the hardware manages four:
// on randomized (register, modulator) pairs that is a p99 of 932 cents and a max of 1170 cents too fast,
// which is what the user heard as pitch modulation still being wrong after that fix.
//
// `storedRateHz` == 0 means "the caller does not know the row's rate"; the S-DSP's own 32000 Hz cartridge
// rate is then the honest default (say so when reporting). A caller that knows it must pass it.
[[nodiscard]] inline std::uint16_t snesStepLimit(std::uint32_t storedRateHz,
                                                 unsigned outputRate) noexcept {
  const std::uint32_t rate = storedRateHz != 0 ? storedRateHz : 32000u;
  const std::uint32_t out = outputRate != 0 ? outputRate : kSpuNativeRate;
  const std::uint64_t scaled = static_cast<std::uint64_t>(0x4000u) * rate;
  std::uint32_t limit = static_cast<std::uint32_t>((scaled + out / 2u) / out);
  if (limit < 1u) limit = 1u;
  if (limit > 0x7FFFu) limit = 0x7FFFu;
  return static_cast<std::uint16_t>(limit);
}


// A 12.4 fixed-point sample position within the decoded block.
//
// `counter` is kept wider than 16 bits because the hardware's own counter is (see the comment in
// DuckStation's SampleVoice about carry out of bit 12); the extra bits are unreachable at
// step <= 0x4000 but keep the arithmetic obviously overflow-free.
struct Pitch {
  // 64-BIT ON PURPOSE, and narrowing this back to 32 breaks a real song.
  //
  // The counter only ever grows: the whole part is read as a position and never consumed, because the
  // voice tracks its block position separately. That is fine until it overflows, and then `advance`
  // computes `(counter >> 12) - before` on a wrapped value and UNDERFLOWS to about 2^20. The caller
  // loops once per returned sample, so one output sample decodes a million ADPCM blocks.
  //
  // That is not hypothetical: `102a Opening ~ Bombing Mission` took 11 seconds of CPU to render 20
  // seconds of audio, with the entire cost inside a single second, because a note above unity pitch
  // pushed the counter past 2^32 about 15 seconds in. Every other song was fine. See docs/11 11.3.
  std::uint64_t counter = 0;

  // Remainder carried by advanceTick() when the chip is oversampled. Kept in the counter rather than
  // in the caller so that a Pitch's position is fully described by the object.
  std::uint32_t oversamplePhase = 0;

  // Reset to the start of the first block, as key on does.
  void reset() noexcept {
    counter = 0;
    oversamplePhase = 0;
  }

  // Add one output sample's worth of pitch and return how far the voice moved in whole samples
  // (0..3 with a legal step). The fractional part stays in the counter, so repeated calls are
  // exactly equivalent to one call with the accumulated step — a property a test asserts.
  //
  // `stepLimit` exists for the S-DSP law: an S-DSP pitch-modulated voice may run up to 0x7FFF (the
  // interpolation position saturates there), where a PSX voice is clipped at 0x4000. Everything that does
  // not pass a limit keeps the PSX behaviour byte-identically.
  [[nodiscard]] static std::uint16_t clampStep(std::uint16_t step, std::uint16_t stepLimit) noexcept {
    return step > stepLimit ? stepLimit : step;
  }

  // The PSX-limit form, kept as an overload for callers (and the chip's existing tests) that predate the
  // S-DSP limit; a voice that passes no limit is a PSX voice and clamps at 0x4000.
  [[nodiscard]] static std::uint16_t clampStep(std::uint16_t step) noexcept {
    return clampStep(step, kPitchMax);
  }

  [[nodiscard]] std::uint32_t advance(std::uint16_t step, std::uint16_t stepLimit = kPitchMax) noexcept {
    const std::uint64_t before = counter >> 12;
    counter += clampStep(step, stepLimit);
    // The delta is small even though the counter is not; the cast is of the difference, not the total.
    return static_cast<std::uint32_t>((counter >> 12) - before);
  }

  // One tick of an internal clock running `oversample` times faster than the output clock.
  //
  // The register is a step in source samples per OUTPUT sample (see spu_rate.h: callers normalise it
  // to the output rate), so one internal tick moves the voice by step/oversample. That division is
  // exact and carries a remainder, which is what makes `oversample` internal ticks land on exactly
  // the same position as one output tick: without the remainder the voice would lose up to half a
  // sample per output frame and the whole song would drift flat.
  [[nodiscard]] std::uint32_t advanceTick(std::uint16_t step, unsigned oversample,
                                          std::uint16_t stepLimit = kPitchMax) noexcept {
    if (oversample <= 1) return advance(step, stepLimit);
    const std::uint32_t scaled = clampStep(step, stepLimit);
    oversamplePhase += scaled;
    const std::uint32_t whole = oversamplePhase / oversample;
    oversamplePhase %= oversample;
    const std::uint64_t before = counter >> 12;
    counter += whole;
    return static_cast<std::uint32_t>((counter >> 12) - before);
  }


  // Whole sample positions the counter currently sits past a block boundary.
  [[nodiscard]] std::uint64_t sampleIndex() const noexcept { return counter >> 12; }

  // Consume whole sample positions, leaving the fractional part untouched.
  void consume(std::uint32_t whole) noexcept { counter -= whole << 12; }

  // Fractional position within the current sample, 0..0xFFF in 1/4096 units. The hardware's
  // interpolation index is bits 3..11 of the counter; kept for the future interpolation work.
  [[nodiscard]] std::uint32_t fraction12() const noexcept { return counter & 0x0FFFu; }
  // Counter.Bit4..11 — the 8-bit index into the Gaussian table (spu_gauss.h). Bit 3 is below the
  // table's resolution and is deliberately not part of the index.
  [[nodiscard]] std::uint32_t interpolationIndex() const noexcept {
    return (counter >> 4) & 0xFFu;
  }

  // Nominal frequency the step produces AT THE CHIP'S OWN 44100 Hz CLOCK, for reporting only.
  // Integer arithmetic, so no floating-point determinism question arises (dossier §4.7). Note this
  // is not the frequency a caller hears: the register is a ratio and callers normalise it to the
  // output rate (spu_rate.h explains why), so use hertzAt() when an absolute number is wanted.
  [[nodiscard]] static std::uint32_t hertz(std::uint16_t step) noexcept {
    return hertzAt(step, kSpuNativeRate);
  }
  [[nodiscard]] static std::uint32_t hertzAt(std::uint16_t step, unsigned outputRate) noexcept {
    return static_cast<std::uint32_t>(
        (static_cast<std::uint64_t>(clampStep(step, kPitchMax)) * outputRate) / kPitchUnity);
  }
};

}  // namespace akseq::chip::spu

