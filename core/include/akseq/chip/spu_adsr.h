// Akao Sequencer — PlayStation SPU ADSR envelope generator.
//
// The SPU gives every voice a 32-bit ADSR register split into four segments. This module owns the
// segment state machine and the level generator; it is deterministic in whole 44.1 kHz sample steps
// and has no dependencies beyond the two register words.
//
// ---------------------------------------------------------------------------------------------
// WHAT IS ESTABLISHED, AND WHAT IS NOT
//
// Established from [S1] (nocash, "PSXSPX — SPU Volume and ADSR Generator",
// https://problemkaputt.de/psxspx-spu-volume-and-adsr-generator.htm), which states the register
// fields and the rate equations outright:
//
//   Attack : bit15 exponential flag, bits14-10 shift (0..1F), bits9-8 step (0..3), always increasing
//   Decay  : always exponential decreasing, bits7-4 shift (0..0F), step fixed -8
//   Sustain: (high word) bit31 mode, bit30 direction, bits28-24 shift, bits23-22 step
//   Release: always decreasing, bits20-16 shift, step fixed -8
//   Sustain level: bits3-0, level = (N+1)*0x800
//
//   AdsrCycles = 1 SHL Max(0, ShiftValue-11)
//   AdsrStep   = StepValue SHL Max(0, 11-ShiftValue)
//   IF exponential AND increase AND AdsrLevel > 6000h THEN AdsrCycles = AdsrCycles*4
//   IF exponential AND decrease THEN AdsrStep = AdsrStep*AdsrLevel/8000h
//   AdsrLevel  = AdsrLevel + AdsrStep        (saturated to 0..7FFFh)
//
// NOT established from a primary source, and therefore modelled rather than claimed:
//
//   U-1. How the "cycles" of the equation relate to a hardware counter. This implementation takes
//        [S1] literally: an update interval of `cycles` samples, counted from scratch for each
//        update. Hardware-tested emulators instead free-run a 16-bit counter, which agrees on the
//        interval but can differ in phase by up to one sample, and they realise the exponential
//        increase differently again (they scale a counter increment rather than the interval, which
//        is why their rates for a given register value can differ from these by a factor of two).
//        The literal model is used here because it is the one that has a written source and because
//        the counter-scaling variant is easy to implement in a way that stalls the ramp entirely.
//        This is the single largest approximation in the envelope; if a future oracle (dossier O-2)
//        contradicts it, the interval handling in Ramp::reset/tick is what to change.
//   U-2. The rounding of the exponential decrement `AdsrStep*AdsrLevel/8000h`. Truncation toward
//        zero and floor differ by at most 1 LSB per update; floor is used here. No source states it.
//   U-3. The step encoding's exact bit widths for decay/release. [S1] gives the decay shift as
//        0..0Fh, and the same page's bit map gives a 5-bit "rate" for the envelope generator; this
//        module takes the shift as given and documents that a hardware test is still owed.
//   U-4. The "rate 0x7F never ticks" special case. It appears in hardware-tested emulators but is
//        not in [S1]; it is implemented because it is the safer failure mode (a segment that would
//        otherwise be able to hang), and is flagged as unverified.
//   U-5. What the segment transition does when decay overshoots the sustain level. The step is a
//        fixed step rather than a remaining-distance calculation, so the level can land BELOW the
//        target; Sustain's step is derived from 7-step and is never zero, so it then ramps back up
//        towards the ceiling. That follows from the equations, and test_spu_adsr pins it, but no
//        source describes the case and it is not obviously what a musical envelope should do.
//
// Design choice: the register decoding is exposed through a small `Register` struct rather than
// taking the raw 32-bit word, so the encoding of the word lives in one place (fromRegister).
// ---------------------------------------------------------------------------------------------

#pragma once

#include <cstdint>

namespace akseq::chip::spu {

enum class Phase : std::uint8_t {
  Off = 0,      // not sounding; no level updates at all
  Attack = 1,   // increasing to maximum, then -> Decay
  Decay = 2,    // exponential decrease to the sustain level, then -> Sustain
  Sustain = 3,  // hold/ramp until key off
  Release = 4,  // decrease to zero, then -> Off
};

[[nodiscard]] inline const char* phaseName(Phase phase) noexcept {
  switch (phase) {
    case Phase::Off: return "Off";
    case Phase::Attack: return "Attack";
    case Phase::Decay: return "Decay";
    case Phase::Sustain: return "Sustain";
    case Phase::Release: return "Release";
  }
  return "?";
}

// Decoded attack/decay words as the hardware takes them.
struct EnvelopeRegister {
  // Lower half-word (1F801C08h+N*10h).
  std::uint8_t attackShift = 0;   // bits 14-10
  std::uint8_t attackStep = 0;    // bits 9-8
  bool attackExponential = false; // bit 15
  std::uint8_t decayShift = 0;    // bits 7-4
  std::uint8_t sustainLevel = 0;  // bits 3-0, level = (N+1)*0x800

  // Upper half-word (1F801C0Ah+N*10h).
  bool sustainExponential = false;    // bit 31
  bool sustainDecreasing = false;     // bit 30
  std::uint8_t sustainShift = 0;      // bits 28-24
  std::uint8_t sustainStep = 0;       // bits 23-22
  bool releaseExponential = false;    // bit 21
  std::uint8_t releaseShift = 0;      // bits 20-16

  // Split the 32-bit register word as the SPU does: two 16-bit writes, low half first.
  [[nodiscard]] static EnvelopeRegister fromRegister(std::uint32_t word) noexcept;
};

inline constexpr std::int32_t kEnvelopeMax = 0x7FFF;

[[nodiscard]] inline std::int32_t sustainLevelOf(std::uint8_t sustainLevel) noexcept {
  return (static_cast<std::int32_t>(sustainLevel) + 1) * 0x800;
}

// One linear/exponential ramp segment. Exposed separately from the state machine because the same
// generator also drives the volume sweep registers, and because it is the part worth unit-testing.
//
// The model is [S1]'s rate equation in its literal form:
//
//     cycles = 1 << max(0, shift - 11)          samples between level updates
//     step   = stepValue << max(0, 11 - shift)  how far the level moves per update
//     level  = level + step                     applied once per `cycles` samples, saturated 0..7FFF
//
// so a larger shift means a finer but more frequent-step ramp and the overall slope stays comparable.
// For exponential increase, [S1] quadruples `cycles` above 0x6000 — the condition is on the level in
// force WHEN the update is due, so the quartering is applied dynamically in tick(). It used to be
// baked in at reset() instead (as a quartered step for shift < 10, a quadrupled interval otherwise),
// which made every exponential attack that starts below 0x6000 run at the slow rate from sample 0.
// The measured cost: a CT PSX pad (SNTp record ADSR1 = 0xB9FF, shift 14 / step 3 / exponential)
// reaches the ceiling in 114,664 samples (2.60 s) on the hardware law, and took 262,136 samples
// (5.95 s) with the reset-time quartering — the user's "sy77 sample's attack is far too slow"
// (oracle: PSF-SPU-Player ENVX rises from 0 at 0.672 s to the 0x7FFF ceiling at ~3.3 s). The test
// suite pins both the fast case and the slow-pad case so a regression cannot pass silently.
struct Ramp {
  std::uint32_t counter = 0;  // samples elapsed in the current update interval
  std::uint32_t cycles = 1;   // samples per update; 0 means "this segment never updates"
  std::int32_t step = 0;
  std::uint8_t rate = 0;  // shift<<2 | step, as used by the rate equations
  bool decreasing = false;
  bool exponential = false;

  // `rateMask` is 0x7F for 7-bit rates and 0x1F<<2 for 5-bit rates; all bits set means "never
  // ticks" (U-4).
  void reset(std::uint8_t rate_, std::uint8_t rateMask, bool decreasing_, bool exponential_) noexcept;

  // Advance one 44.1 kHz sample. Returns true if a level update was applied this sample.
  bool tick(std::int32_t& level) noexcept;
};

// The voice envelope: a ramp plus the segment state machine.
struct Envelope {
  Ramp ramp;
  Phase phase = Phase::Off;
  std::int32_t level = 0;
  EnvelopeRegister reg{};

  void configure(const EnvelopeRegister& reg_) noexcept { reg = reg_; }

  // Key on: level restarts at 0 and the attack segment begins.
  void keyOn() noexcept;
  // Key off: enter release. Ignored when already off or already releasing (hardware does not
  // restart a release).
  void keyOff() noexcept;
  // Force the voice silent (End+Mute loop flag).
  void forceOff() noexcept;

  // Advance one 44.1 kHz sample, applying any segment transition.
  void tick() noexcept;

  // Load the ramp for the current phase. Called on key on / key off and at every transition.
  void updateRamp() noexcept;

  [[nodiscard]] bool isOn() const noexcept { return phase != Phase::Off; }
  // True while the phase contributes audio: Off means silent. This is the SPU's own notion of
  // "voice sounding", and the mixer uses it so that a floored envelope cannot leak a DC offset.
  [[nodiscard]] std::int32_t currentLevel() const noexcept { return level; }

  // Level the current segment is heading for; used only to decide transitions.
  [[nodiscard]] std::int32_t target() const noexcept;
};

}  // namespace akseq::chip::spu
