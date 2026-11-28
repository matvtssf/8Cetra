// Akao Sequencer - the resonant low-pass every filtered voice needs (2026-11-28).
//
// WHY THIS EXISTS. Two sources in this project drive a per-voice resonant low-pass and neither had one to
// drive: Conker's compact-sequence engine (CC33 = the resonance amount and the enable, CC34 = the cutoff, whose
// law is KEY-TRACKED: `n_csplayer.c` computes `filterPitch = 440 * 2^((cents/100 + CC34 - 64)/12)`, so 64 puts
// the corner exactly on the note) and Impulse Tracker (the pattern's Zxx cutoff, each instrument's IFC/IFR).
// Measured before writing this: `core/src/play/` contained no biquad, no state-variable filter and no
// resonance of any kind - the model could carry the commands and nothing could sound them.
//
// THE LAW. A topology-preserving-transform state-variable filter (Andrew Simper's "Cytomic" SVF form), which
// stays stable and coefficient-exact when the cutoff is swept fast - the case here, because both sources move
// the cutoff mid-note. `resonance` is normalized 0..1 and maps to Q geometrically, so 0 is a plain 2-pole
// roll-off (Q = 0.5, no peak) and 1 is a hard peak (Q = 12, +21.6 dB at the corner). The mapping is
// deliberately documented here rather than in a caller: a source that states its own Q (Conker's `amount/10`,
// i.e. 0..12.7) converts with `resonanceForQ`.
//
// The filter is BYPASSED by default and costs one branch per sample when it is: every family that drives no
// filter renders bit-identically to before this file existed (pinned by `resonant_filter`'s test).

#pragma once

#include <algorithm>
#include <cmath>

namespace akseq::play {

class ResonantFilter {
 public:
  // The Q range a normalized resonance selects. 0.5 is the flattest 2-pole response (no peak); 12 is the
  // strongest peak this build allows, which is already +21.6 dB and enough to make a swept filter obvious.
  static constexpr double kMinQ = 0.5;
  static constexpr double kMaxQ = 12.0;

  // THE SOURCE-STATES-ITS-OWN-Q CONVERSION (Conker: Q = CC33/10, 0..12.7): a value outside the range is
  // clamped rather than wrapped, so a bad file cannot make the filter unstable.
  [[nodiscard]] static double resonanceForQ(double q) noexcept {
    const double clamped = std::clamp(q, kMinQ, kMaxQ);
    // Geometric, because Q's audible effect is multiplicative: linear mapping bunches every interesting
    // resonance into the last few percent.
    return std::log(clamped / kMinQ) / std::log(kMaxQ / kMinQ);
  }

  void configure(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    update();
    reset();
  }

  [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

  // `cutoffHz` is clamped to (1 Hz, Nyquist - epsilon): a cutoff at or above Nyquist would make tan() blow up,
  // and a cutoff of 0 would silence the voice (a source that wants silence switches the filter off instead).
  void setParameters(double cutoffHz, double resonance) noexcept {
    cutoffHz_ = std::clamp(cutoffHz, 1.0, sampleRate_ * 0.5 - 1.0);
    resonance_ = std::clamp(resonance, 0.0, 1.0);
    update();
  }

  [[nodiscard]] double cutoffHz() const noexcept { return cutoffHz_; }
  [[nodiscard]] double resonance() const noexcept { return resonance_; }
  [[nodiscard]] double q() const noexcept { return q_; }

  void setEnabled(bool on) noexcept {
    if (on == enabled_) return;
    enabled_ = on;
    if (on) reset();  // a re-enabled filter must not remember the old note's state
  }
  [[nodiscard]] bool enabled() const noexcept { return enabled_; }

  void reset() noexcept {
    ic1_ = 0.0;
    ic2_ = 0.0;
  }

  // One sample, one channel. The state is per channel, so a stereo voice needs two instances (the engine keeps
  // one per voice per side).
  [[nodiscard]] float process(float input) noexcept {
    if (!enabled_) return input;
    const double x = static_cast<double>(input);
    const double v3 = x - ic2_;
    const double v1 = a1_ * ic1_ + a2_ * v3;
    const double v2 = ic2_ + a2_ * ic1_ + a3_ * v3;
    ic1_ = 2.0 * v1 - ic1_;
    ic2_ = 2.0 * v2 - ic2_;
    // THE LOW-PASS OUTPUT, with the resonance's own gain compensated so a hard Q does not simply make the voice
    // louder: without this a "more resonant" setting reads as "louder", which is the wrong knob.
    return static_cast<float>(v2 * makeup_);
  }

 private:
  void update() noexcept {
    q_ = kMinQ * std::pow(kMaxQ / kMinQ, resonance_);
    const double k = 1.0 / q_;
    const double g = std::tan(3.14159265358979323846 * cutoffHz_ / sampleRate_);
    a1_ = 1.0 / (1.0 + g * (g + k));
    a2_ = g * a1_;
    a3_ = g * a2_;
    // The peak gain of this form is roughly Q, so the makeup is sqrt(1/Q) - a compromise that keeps a resonant
    // sweep from running away while leaving the plain (Q = 0.5) case at unity.
    makeup_ = std::sqrt(kMinQ / q_) * std::sqrt(2.0) * 0.7071067811865476;
  }

  double sampleRate_ = 48000.0;
  double cutoffHz_ = 20000.0;
  double resonance_ = 0.0;
  double q_ = kMinQ;
  double a1_ = 0.0;
  double a2_ = 0.0;
  double a3_ = 0.0;
  double makeup_ = 1.0;
  double ic1_ = 0.0;
  double ic2_ = 0.0;
  bool enabled_ = false;
};

}  // namespace akseq::play
