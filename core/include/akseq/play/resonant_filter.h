// Akao Sequencer - the resonant low-pass, implemented from the game's own driver source (2026-11-28).
//
// THE LAW IS NO LONGER DERIVED OR GUESSED. The Conker's Bad Fur Day decompilation
// (https://github.com/DevOldSchool/conkers-bfd-decomp, `lib/libultrare/src/libultrare/audio/`) contains the
// driver this project reads: `n_resample2.c`'s `n_alLPFilterPull` runs a `CONKER_AUDIO_POLE_FILTER` per voice,
// fed by `n_alFxInitlpfilter_mono(&e->fx, 22050)` (`n_drvrNew.c`), and `n_cspctrl.c`'s `__n_cspRefreshFilter`
// sets the cutoff as `alSemitones2Ratio(key - keyBase + (CC34 - 64)) * 440 * pitchBend`. Reproduced verbatim:
//
//   __conker_audio_coefficients(rate=22050, f = cutoffHz + 10, Q = amount/10):
//     if (f >= rate - 200) f = rate - 200;
//     w    = atan2(f * PI, rate);          <-- atan, NOT tan: this is the engine's own warp
//     w2   = w * w;
//     k    = w * sqrt(2) / Q;
//     d    = 1 + w2 + k;
//     b0 = b2 = w2 / d;  b1 = 2 * b0;                  (feed-forward)
//     a1 = 2 * (w2 - 1) / d;  a2 = ((1 + w2) - k) / d; (feedback, subtracted)
//   and the coefficient table's fixed-point trim:  gain = (26768 - amount * 128) / 16384.
//
// Four things the first two versions of this file had wrong, all now taken from that source rather than inferred:
//
//   1. THE WARP. The corner is placed by `atan(pi f / rate)`, not by `tan(pi f / fs)` (TPT SVF) or by the RBJ
//      cookbook's `alpha = sin(w0)/2Q`. Those are close at low frequencies and diverge near Nyquist; the engine's
//      own curve is what a Conker song sounds like.
//   2. THE Q FLOOR. `n_alFxInitlpfilter_mono` does `if (amount < 10) amount = 10;` BEFORE dividing, so the
//      smallest Q the hardware can filter with is 1.0, not 0.1 and not 0.5 - an amount of 1 and an amount of 10
//      are the same filter.
//   3. THE CUTOFF OFFSET. The frequency handed to the coefficient routine is `filterPitch + 10.0f` Hz.
//   4. THE TRIM. The feed-forward coefficients are scaled by `(26768 - amount * 128)`, i.e. the passband is
//      +3.8 dB at amount 10 and -3.9 dB at 127. That is the engine's own headroom law for its resonant peak, not
//      an invented makeup gain: at 127 the peak is +22 dB and the broadband gain is cut to keep it in range.
//
// Designed at 22,050 Hz (the rate the engine computes coefficients for) and evaluated at the host rate: the
// normalized frequency is scaled by designRate/hostRate so the physical corner is preserved. BYPASS is
// bit-identical, so every family that drives no filter renders exactly as before.

#pragma once

#include <algorithm>
#include <cmath>

namespace akseq::play {

class ResonantFilter {
 public:
  enum class Mode {
    ConkerN64,
    ImpulseTracker,
  };

  // `n_alFxInitlpfilter_mono`'s own rate. The engine computes the coefficients for 22,050 Hz whatever the AI rate.
  static constexpr double kDesignRate = 22050.0;
  static constexpr double kPi = 3.14159265358979323846;

  // IMPULSE TRACKER 2.14 (WAV.MIX / Q.INC, calibrated against IT 2.14 FLTRCAL.WAV):
  //   fc(c) = 110 * 2^0.25 * 2^(c / 24)     (130.813 Hz at Z00 .. 5123.38 Hz at Z7F)
  //   q2(r) = 10^(-r * 3 / 320)             (matches QualityFactorTable[0..127]: 1.0 .. 0.06447)
  [[nodiscard]] static double itCutoffHzForValue(double cutoffValue) noexcept {
    const double clamped = std::clamp(cutoffValue, 0.0, 127.0);
    return 110.0 * std::pow(2.0, 0.25 + clamped / 24.0);
  }
  [[nodiscard]] static double itQualityFactorForAmount(int amount) noexcept {
    const int clamped = std::clamp(amount, 0, 127);
    return std::pow(10.0, -static_cast<double>(clamped) * 3.0 / 320.0);
  }

  // THE ENGINE'S TWO DERIVED QUANTITIES from a CC33 amount (0..127):
  //   Q     = max(amount, 10) / 10          (the source clamps the amount to 10 before dividing)
  //   trim  = (26768 - amount * 128) / 16384 (the coefficient table's fixed-point scaling)
  [[nodiscard]] static double qForAmount(int amount) noexcept {
    return std::max(amount, 10) / 10.0;
  }
  // NOTE the clamp is applied to the AMOUNT ITSELF by the source (`if (fx->amount < 10) fx->amount = 10;`), so the
  // coefficient trim uses the CLAMPED value too: amount 1 and amount 10 are the same filter in both terms.
  [[nodiscard]] static double trimForAmount(int amount) noexcept {
    return (26768.0 - static_cast<double>(std::max(amount, 10)) * 128.0) / 16384.0;
  }
  // THE CUTOFF THE DRIVER STATES, from `__n_cspRefreshFilter`:
  //   alSemitones2Ratio(key - keyBase + (CC34 - 64)) * 440 * pitchBend,  then + 10 Hz for the coefficients.
  [[nodiscard]] static double keyTrackedCutoffHz(double key, double keyBase, int cutoffSemitones,
                                                double cents = 0.0) noexcept {
    return 440.0 * std::pow(2.0, (key - keyBase + static_cast<double>(cutoffSemitones) + cents / 100.0) / 12.0);
  }

  void configure(double sampleRate) noexcept {
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    update();
    reset();
    targetCutoff_ = cutoffHz_;
    targetQ_ = q_;
    targetTrim_ = trim_;
    smoothing_ = false;
  }

  [[nodiscard]] Mode mode() const noexcept { return mode_; }
  void setMode(Mode mode) noexcept {
    if (mode == mode_) return;
    mode_ = mode;
    cutoffHz_ = clampCutoffHz(cutoffHz_);
    targetCutoff_ = clampCutoffHz(targetCutoff_);
    update();
  }

  [[nodiscard]] double sampleRate() const noexcept { return sampleRate_; }
  [[nodiscard]] double cutoffHz() const noexcept { return cutoffHz_; }
  [[nodiscard]] double q() const noexcept { return q_; }
  [[nodiscard]] double trim() const noexcept { return trim_; }

  // The cutoff as the driver states it, BEFORE its own +10 Hz coefficient offset (applied here so every caller
  // gets the engine's corner without repeating the constant).
  void setCutoffHz(double cutoffHz) noexcept {
    smoothing_ = false;
    const double clamped = clampCutoffHz(cutoffHz);
    if (clamped == cutoffHz_) return;
    cutoffHz_ = clamped;
    targetCutoff_ = clamped;
    update();
  }

  void setQ(double q) noexcept {
    smoothing_ = false;
    const double clamped = std::clamp(q, 0.05, 40.0);
    if (clamped == q_) return;
    q_ = clamped;
    targetQ_ = clamped;
    update();
  }

  // The fixed-point trim from the coefficient table. A source with no amount leaves it at unity.
  void setTrim(double trim) noexcept {
    smoothing_ = false;
    const double clamped = std::clamp(trim, 0.0, 4.0);
    if (clamped == trim_) return;
    trim_ = clamped;
    targetTrim_ = clamped;
  }

  // The whole engine law in one call: Q and trim from the CC33 amount, the corner from the driver's formula.
  //
  // A CHANGE WHILE THE FILTER IS RUNNING IS RAMPED, NOT JUMPED. The direct-form biquad's state belongs to the
  // old coefficients; replacing them in one sample makes the filter ring at the new corner, heard as a click or
  // "crumpled paper" during a cutoff sweep. A disabled filter (a note that has not started) still takes the
  // values immediately, which is what the tests and the note-on path want; an enabled one stores the target and
  // `process` moves cutoff/Q/trim toward it over about 2 ms (updating coefficients every 8 samples).
  void setFromEngineAmount(double cutoffHz, int amount) noexcept {
    const double targetCutoff = clampCutoffHz(cutoffHz);
    const double targetQ =
        mode_ == Mode::ImpulseTracker ? itQualityFactorForAmount(amount) : qForAmount(amount);
    const double targetTrim = mode_ == Mode::ImpulseTracker ? 1.0 : trimForAmount(amount);
    if (enabled_ && (targetCutoff != cutoffHz_ || targetQ != q_ || targetTrim != trim_)) {
      targetCutoff_ = targetCutoff;
      targetQ_ = targetQ;
      targetTrim_ = targetTrim;
      smoothing_ = true;
      smoothCounter_ = 0;
      return;
    }
    setCutoffHz(targetCutoff);
    setQ(targetQ);
    setTrim(targetTrim);
  }

  // A BULK SKIP LANDS ON THE TARGET. A seek advances whole spans instead of stepping `process` per sample, so a
  // pending parameter ramp never gets its per-step updates. Snapping it here gives the next rendered frame the
  // coefficients the source stated, which is the state a per-frame render would have settled to.
  void snapSmoothing() noexcept {
    if (!smoothing_) return;
    cutoffHz_ = targetCutoff_;
    q_ = targetQ_;
    trim_ = targetTrim_;
    smoothing_ = false;
    smoothCounter_ = 0;
    update();
  }

  void setEnabled(bool on) noexcept {
    if (on == enabled_) return;
    enabled_ = on;
    if (on) reset();  // a re-enabled filter must not remember another note's state
  }
  [[nodiscard]] bool enabled() const noexcept { return enabled_; }

  void reset() noexcept {
    x1_ = 0.0;
    x2_ = 0.0;
    y1_ = 0.0;
    y2_ = 0.0;
  }

  // The magnitude response this filter implements, evaluated from the same coefficients it runs with - an
  // independent check for the tests (nothing in the audio path calls it).
  [[nodiscard]] double magnitudeAt(double frequency) const noexcept {
    const double w = 2.0 * kPi * frequency / sampleRate_;
    const double cw = std::cos(w);
    const double c2w = std::cos(2.0 * w);
    const double sw = std::sin(w);
    const double s2w = std::sin(2.0 * w);
    const double numRe = trim_ * (b0_ + b1_ * cw + b2_ * c2w);
    const double numIm = trim_ * -(b1_ * sw + b2_ * s2w);
    const double denRe = 1.0 + a1_ * cw + a2_ * c2w;
    const double denIm = -(a1_ * sw + a2_ * s2w);
    const double num = std::sqrt(numRe * numRe + numIm * numIm);
    const double den = std::sqrt(denRe * denRe + denIm * denIm);
    return den > 0.0 ? num / den : 0.0;
  }

  [[nodiscard]] float process(float input) noexcept {
    if (!enabled_) return input;
    if (smoothing_) {
      // ABOUT 2 ms: one step every 8 samples, with a per-step coefficient chosen for an exponential approach.
      if (++smoothCounter_ >= 8) {
        smoothCounter_ = 0;
        const double stepSeconds = 8.0 / sampleRate_;
        const double alpha = 1.0 - std::exp(-stepSeconds / 0.002);
        cutoffHz_ += (targetCutoff_ - cutoffHz_) * alpha;
        q_ += (targetQ_ - q_) * alpha;
        trim_ += (targetTrim_ - trim_) * alpha;
        if (std::abs(targetCutoff_ - cutoffHz_) < 0.01 && std::abs(targetQ_ - q_) < 1e-4 &&
            std::abs(targetTrim_ - trim_) < 1e-5) {
          cutoffHz_ = targetCutoff_;
          q_ = targetQ_;
          trim_ = targetTrim_;
          smoothing_ = false;
        }
        update();
      }
    }
    const double x = static_cast<double>(input);
    const double y = trim_ * (b0_ * x + b1_ * x1_ + b2_ * x2_) - a1_ * y1_ - a2_ * y2_;
    x2_ = x1_;
    x1_ = x;
    y2_ = y1_;
    y1_ = y;
    return static_cast<float>(y);
  }

 private:
  [[nodiscard]] double clampCutoffHz(double cutoffHz) const noexcept {
    if (mode_ == Mode::ImpulseTracker) {
      // IT 2.14 Z00..Z7F covers 130.813 Hz..5123.38 Hz; clamp external sources into that physical band.
      const double minHz = itCutoffHzForValue(0.0);
      const double maxHz = std::min(itCutoffHzForValue(127.0), std::max(minHz, sampleRate_ * 0.49));
      return std::clamp(cutoffHz, minHz, maxHz);
    }
    return std::clamp(cutoffHz, 1.0, kDesignRate - 200.0);
  }

  void update() noexcept {
    if (mode_ == Mode::ImpulseTracker) {
      // Jeffrey Lim's Impulse Tracker 2.14 (WAV.MIX / Q.INC) 2-pole resonant low-pass:
      //   r     = sampleRate / (2 * pi * cutoffHz)
      //   q2    = 10^(-amount * 3 / 320)  (carried in q_)
      //   d     = q2 * r + (q2 - 1)
      //   e     = r * r
      //   denom = 1 + d + e               (= q2 * (1 + r) + r^2 > 0, unconditionally stable)
      //   y[n]  = (1 / denom) * x[n] + ((d + 2e) / denom) * y[n-1] - (e / denom) * y[n-2]
      const double fc = clampCutoffHz(cutoffHz_);
      const double r = sampleRate_ / (2.0 * kPi * fc);
      const double q2 = std::clamp(q_, 0.01, 2.0);
      const double d = q2 * r + (q2 - 1.0);
      const double e = r * r;
      const double denom = 1.0 + d + e;
      trim_ = 1.0;
      b0_ = denom > 0.0 ? (1.0 / denom) : 1.0;
      b1_ = 0.0;
      b2_ = 0.0;
      a1_ = denom > 0.0 ? -((d + 2.0 * e) / denom) : 0.0;
      a2_ = denom > 0.0 ? (e / denom) : 0.0;
      return;
    }
    // THE ENGINE'S OWN WARP, at its own design rate, mapped onto the host rate so the corner is preserved.
    const double designHz = std::min(cutoffHz_ + 10.0, kDesignRate - 200.0);  // `frequency + 10.0f`
    const double wDesign = std::atan(kPi * designHz / kDesignRate);          // atan2f(f * PI, rate)
    const double w = wDesign * (kDesignRate / sampleRate_);
    const double w2 = w * w;
    const double k = w * 1.4142136573792 / q_;
    const double d = 1.0 + w2 + k;
    b0_ = w2 / d;
    b1_ = 2.0 * b0_;
    b2_ = b0_;
    a1_ = 2.0 * (w2 - 1.0) / d;
    a2_ = ((1.0 + w2) - k) / d;
  }

  Mode mode_ = Mode::ConkerN64;

  double sampleRate_ = 48000.0;
  double cutoffHz_ = 20000.0;
  double q_ = 1.0;
  double trim_ = 1.0;
  double targetCutoff_ = 20000.0;
  double targetQ_ = 1.0;
  double targetTrim_ = 1.0;
  bool smoothing_ = false;
  int smoothCounter_ = 0;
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
