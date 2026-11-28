// Akao Sequencer - the resonant low-pass both of this project's filtered sources need (2026-11-28).
//
// WHY THIS EXISTS. Two sources drive a per-voice resonant low-pass and neither had one to drive: Conker's
// compact-sequence engine (CC33 amount = the resonance AND the enable, CC34 = the cutoff, CC35 = the smoothing;
// `n_drvrNew.c`'s `n_alFxInitlpfilter`) and Impulse Tracker (Zxx cutoff + resonance, IFC/IFR). Measured before
// the first version: `core/src/play/` contained no biquad, no state-variable filter and no resonance at all.
//
// THE LAW IS THE ENGINE'S OWN, and the first version of this file got it wrong in three measurable ways:
//
//   1. THE REFERENCE. Conker's cutoff is `440 * 2^((key - keyBase + CC34 - 64)/12) * pitchBend * vibrato` Hz
//      (docs/220's law table, from `__n_cspFilterPitch`). The 440 Hz reference belongs to **key == keyBase**
//      - the sample's own base key - NOT to the note's absolute pitch. The first version resolved it from the
//      played note's frequency (440 Hz at A4), which detunes the corner by (69 - keyBase) semitones: up to two
//      octaves on a sample based at C4. The cutoff is resolved by the caller and stated in Hz here.
//   2. THE Q. The engine's Q is `amount/10`, i.e. 0.1 .. 12.7, and a Q BELOW 0.5 is a real, very damped
//      filter. The first version mapped a source's Q through a normalized 0.5..12 knob, so every amount below
//      5 collapsed to the same damping. `setQ()` takes the engine's number directly.
//   3. THE PEAK. The reference filter is the standard RBJ cookbook 2-pole low-pass (the SDK's `alFxFilter`:
//      `b0 = (1-cos w0)/2, b1 = 1-cos w0, b2 = b0, a0 = 1+alpha, a1 = -2 cos w0, a2 = 1-alpha`), whose peak at
//      the corner is about Q dB and whose passband is unity. The first version multiplied the output by an
//      invented `sqrt(minQ/Q)` makeup, which turned a Q = 12 peak from +21.6 dB into +7.8 dB.
//
// So: a direct-form biquad with the RBJ coefficients, unity passband, no makeup, `setQ()` in the engine's own
// units, and a BYPASS that is bit-identical for every family that drives no filter.

#pragma once

#include <algorithm>
#include <cmath>

namespace akseq::play {

class ResonantFilter {
 public:
  // The Q range accepted. The engine's own maximum is 12.7 (CC33 127 / 10); a source whose Q is stated directly
  // uses `setQ`, which accepts down to 0.05 - a one-step amount is a real, heavily damped filter and the first
  // version's 0.5 floor erased it. The NORMALIZED 0..1 form is a different axis: 0 is the Butterworth response
  // (Q = 0.7071, no peak, which is what "no resonance" means to a tracker) and 1 is the maximum peak.
  static constexpr double kMinQ = 0.05;
  static constexpr double kButterworthQ = 0.7071067811865476;
  static constexpr double kMaxQ = 20.0;

  // THE CUTOFF THE ENGINE'S LAW RESOLVES, in Hz: `440 * 2^((key - keyBase + cc - 64 + cents)/12)`. A caller with a
  // key-tracked source computes it per voice and hands it here; a caller with an absolute source (a tracker's
  // Zxx) passes the frequency it projects. Kept as a static so both the engine and the hub projection agree on
  // the reference point, which is the mistake the first version made.
  [[nodiscard]] static double keyTrackedCutoffHz(double key, double keyBase, int cutoffSemitones,
                                                double cents = 0.0) noexcept {
    return 440.0 * std::pow(2.0, (key - keyBase + static_cast<double>(cutoffSemitones) + cents / 100.0) / 12.0);
  }

  void configure(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    update();
    reset();
  }

  [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }

  // `resonance01` is the 0..1 form (a source that has no Q of its own); `setQ` is the engine's own units.
  void setParameters(double cutoffHz, double resonance01) noexcept {
    setCutoffHz(cutoffHz);
    setQ(kButterworthQ * std::pow(kMaxQ / kButterworthQ, std::clamp(resonance01, 0.0, 1.0)));
  }

  void setCutoffHz(double cutoffHz) noexcept {
    const double clamped = std::clamp(cutoffHz, 1.0, sampleRate_ * 0.5 - 1.0);
    if (clamped == cutoffHz_) return;
    cutoffHz_ = clamped;
    update();
  }

  void setQ(double q) noexcept {
    const double clamped = std::clamp(q, kMinQ, kMaxQ);
    if (clamped == q_) return;
    q_ = clamped;
    update();
  }

  [[nodiscard]] double cutoffHz() const noexcept { return cutoffHz_; }
  [[nodiscard]] double q() const noexcept { return q_; }
  [[nodiscard]] double resonance() const noexcept {
    return std::log(q_ / kButterworthQ) / std::log(kMaxQ / kButterworthQ);
  }
  // The engine's own Q for an amount (CC33): `amount/10`.
  static double qForAmount(int amount) noexcept {
    return std::clamp(static_cast<double>(amount) / 10.0, kMinQ, kMaxQ);
  }
  // A source that states its own Q in the normalized form.
  static double resonanceForQ(double q) noexcept {
    const double clamped = std::clamp(q, kMinQ, kMaxQ);
    return std::log(clamped / kButterworthQ) / std::log(kMaxQ / kButterworthQ);
  }

  void setEnabled(bool on) noexcept {
    if (on == enabled_) return;
    enabled_ = on;
    if (on) reset();  // a re-enabled filter must not remember the previous note's state
  }
  [[nodiscard]] bool enabled() const noexcept { return enabled_; }

  void reset() noexcept {
    x1_ = 0.0;
    x2_ = 0.0;
    y1_ = 0.0;
    y2_ = 0.0;
  }

  // The magnitude response this filter implements, as an independent analytic check for the tests: the RBJ
  // low-pass evaluated at `frequency` Hz. Nothing in the audio path calls it.
  [[nodiscard]] double magnitudeAt(double frequency) const noexcept {
    const double w0 = 2.0 * kPi * cutoffHz_ / sampleRate_;
    const double alpha = std::sin(w0) / (2.0 * q_);
    const double b0 = (1.0 - std::cos(w0)) / 2.0;
    const double b1 = 1.0 - std::cos(w0);
    const double b2 = b0;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * std::cos(w0);
    const double a2 = 1.0 - alpha;
    const double w = 2.0 * kPi * frequency / sampleRate_;
    const double cw = std::cos(w);
    const double c2w = std::cos(2.0 * w);
    const double sw = std::sin(w);
    const double s2w = std::sin(2.0 * w);
    const double numRe = b0 + b1 * cw + b2 * c2w;
    const double numIm = -(b1 * sw + b2 * s2w);
    const double denRe = a0 + a1 * cw + a2 * c2w;
    const double denIm = -(a1 * sw + a2 * s2w);
    const double num = std::sqrt(numRe * numRe + numIm * numIm);
    const double den = std::sqrt(denRe * denRe + denIm * denIm);
    return den > 0.0 ? num / den : 0.0;
  }

  // One sample, one channel. The state is per channel, so a stereo voice needs two instances (the engine keeps
  // one per voice because a voice's filter runs before panning).
  [[nodiscard]] float process(float input) noexcept {
    if (!enabled_) return input;
    const double x = static_cast<double>(input);
    const double y = b0_ * x + b1_ * x1_ + b2_ * x2_ - a1_ * y1_ - a2_ * y2_;
    x2_ = x1_;
    x1_ = x;
    y2_ = y1_;
    y1_ = y;
    return static_cast<float>(y);
  }

 private:
  static constexpr double kPi = 3.14159265358979323846;

  void update() noexcept {
    const double w0 = 2.0 * kPi * cutoffHz_ / sampleRate_;
    const double cosW0 = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * q_);
    const double a0 = 1.0 + alpha;
    b0_ = ((1.0 - cosW0) / 2.0) / a0;
    b1_ = (1.0 - cosW0) / a0;
    b2_ = b0_;
    a1_ = (-2.0 * cosW0) / a0;
    a2_ = (1.0 - alpha) / a0;
  }

  double sampleRate_ = 48000.0;
  double cutoffHz_ = 20000.0;
  double q_ = 0.7071067811865476;
  double b0_ = 1.0;
  double b1_ = 0.0;
  double b2_ = 0.0;
  double a1_ = 0.0;
  double a2_ = 0.0;
  double x1_ = 0.0;
  double x2_ = 0.0;
  double y1_ = 0.0;
  double y2_ = 0.0;
  bool enabled_ = false;
};

}  // namespace akseq::play
