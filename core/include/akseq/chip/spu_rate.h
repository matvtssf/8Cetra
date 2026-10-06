// Akao Sequencer — the SPU's own clock, and the host output rate.
//
// WHY THESE ARE DIFFERENT NUMBERS
//
// The PlayStation SPU is clocked at 44100 Hz. That single number defines four separate things: the
// ADPCM sample rate the pitch register is measured against (1000h = 44100 Hz), the rate the ADSR
// envelope and the volume sweep generators step at, the rate the noise LFSR counts at, and the rate
// the reverb unit halves for its own staging. None of those is a property of the host's sound card.
//
// A host that wants 48000 frames a second therefore cannot simply be handed 48000 frames of the old
// pipeline: the voices would have to be clocked 48000 times a second, which makes every ADSR segment
// 48000/44100 = 8.81% short, and every generator that is defined against the chip's clock runs fast
// by the same factor. The envelope is the one that is audible: a 1-second decay becomes 0.912 s.
//
// So the chip keeps TWO rates, and they are related by an exact integer ratio at every moment:
//
//   * kSpuNativeRate   44100 Hz — the chip's clock. NativeClock turns ticks of the output/internal
//                      clock into ticks of this one, exactly, with a carried remainder, so no drift
//                      is possible over any render length.
//   * outputRate       48000 Hz by default — how many frames a second the caller consumes.
//
// and a third, derived one:
//
//   * internalRate = outputRate * oversample — how many times a second render() evaluates the chip.
//                      Oversampling subdivides the output clock so the interpolation is evaluated
//                      on a finer grid and a decimation filter can remove the images the SPU's
//                      44100 Hz sampling leaves above the output Nyquist.
//
// THE PITCH REGISTER IS A RATIO, NOT A FREQUENCY
//
// VxPitch is documented as "1000h = 44100 Hz", and that is true of the hardware, whose clock IS
// 44100 Hz. In this codebase the register is consumed as a step in *source samples per output
// sample*, and every caller normalises it to the output rate before writing it:
//
//     Player::pitchFor:  pitch = 1000h * noteHz * cycleSamples / outputRate
//
// which is self-consistent AT ANY output rate: the voice then consumes
// (pitch/1000h) * outputRate = noteHz * cycleSamples source samples per second, so the loop plays at
// noteHz whether the output is 44100 or 48000. Making the chip instead divide the step by
// 44100/outputRate as well would flatten every note by 8.81% at 48000, because it would be applying
// the same correction twice. `Pitch::hertzAt` exists for the reporting case where an absolute
// frequency is genuinely wanted.

#pragma once

#include <cstdint>

namespace akseq::chip::spu {

// The chip's clock. Every hardware rate in this layer is defined against this number.
inline constexpr unsigned kSpuNativeRate = 44100;

// The default output rate, and the default internal oversampling factor. Both are configuration, not
// constants baked into the maths: ChipState carries them and render() honours whatever it is given.
inline constexpr unsigned kDefaultOutputRate = 48000;
inline constexpr unsigned kDefaultOversample = 2;

// Turns ticks of a clock running at `clockRate` into ticks of the chip's native clock, exactly.
//
// Exactness is the whole point. A 48000 Hz output needs 44100 native ticks per 48000 output ticks,
// which is not a whole number; doing that with a floating-point ratio accumulates a rounding error
// that a long render turns into a visible slip. This counts in integers with a carried remainder, so
// after any number of ticks the native count is floor(total * nativeRate / clockRate) exactly, and
// the remainder is never lost.
struct NativeClock {
  unsigned nativeRate = kSpuNativeRate;
  std::uint32_t accumulator = 0;

  void reset() noexcept { accumulator = 0; }

  // One tick of the `clockRate`-Hz clock. Returns how many native-clock ticks that tick completes
  // (0 or 1 for any clockRate above nativeRate; more only for a clock slower than the chip's own).
  [[nodiscard]] unsigned tick(unsigned clockRate) noexcept {
    if (clockRate == 0) return 0;
    accumulator += nativeRate;
    unsigned produced = 0;
    while (accumulator >= clockRate) {
      accumulator -= clockRate;
      ++produced;
    }
    return produced;
  }

  // Convenience for tests and for callers that want a count without stepping one tick at a time.
  [[nodiscard]] unsigned advance(unsigned ticks, unsigned clockRate) noexcept {
    unsigned produced = 0;
    for (unsigned i = 0; i < ticks; ++i) produced += tick(clockRate);
    return produced;
  }
};

}  // namespace akseq::chip::spu
