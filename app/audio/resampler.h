// Akao Sequencer — streaming resampler for the device layer.
//
// WHY THIS EXISTS. The SPU produces 44.1 kHz. Most Windows endpoints mix at 48 kHz and will not
// accept 44.1 kHz in shared mode, so something has to convert. The obvious something --
// AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM -- was measured playing 8.9% FAST in this backend (see
// wasapi_output.cpp): the engine kept its 48 kHz event cadence (480 frames per event, ~103 events/s,
// measured) and consumed those frames as if they were 44.1 kHz samples. That is a semitone and a
// half of pitch error and a 9% tempo error, audible to anyone, and silent -- exactly the class of
// bug this project treats as worse than an honest failure.
//
// So the conversion happens here, in our code, driven by our own 44.1 kHz counter: the device says
// how many 48 kHz frames it wants, we compute how many 44.1 kHz frames that represents, ask the
// engine for exactly that many, and interpolate.
//
// QUALITY, STATED PLAINLY. Two-point LINEAR interpolation with no anti-imaging filter. That is a
// deliberate first implementation and a real limitation, not an oversight:
//
//   * the error is second-order in the fractional step: at 44.1 -> 48 kHz (step 0.91875) the
//     response droops ~0.9 dB at 10 kHz and ~3 dB at 18 kHz, and imaging appears above Nyquist;
//   * it is NOT transparent. If listening tests hear dullness or aliasing on cymbals, this is where
//     the answer is; the fix is a windowed-sinc polyphase kernel, a contained change behind this
//     same interface.
//
// INVARIANTS (what the tests pin):
//   * `process(out, n)` always writes exactly `n` frames and never reads outside its buffer;
//   * the resampling ratio is exact over any whole number of output frames (no accumulated drift:
//     the fractional position is carried as a double between calls, not rounded per call);
//   * output is continuous across calls -- the same input split differently gives the same output,
//     which is what a per-call resampler gets wrong;
//   * nothing allocates while the audio path is running: `feed` refuses to grow past `maxFrames`
//     and the caller drains first.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace akseq::audio {

class Resampler {
 public:
  Resampler(unsigned fromRate, unsigned toRate, unsigned channels)
      : fromRate_(fromRate == 0 ? 1u : fromRate),
        toRate_(toRate == 0 ? 1u : toRate),
        channels_(channels == 0 ? 1u : channels),
        step_(static_cast<double>(fromRate_) / static_cast<double>(toRate_)) {}

  [[nodiscard]] unsigned fromRate() const { return fromRate_; }
  [[nodiscard]] unsigned toRate() const { return toRate_; }
  [[nodiscard]] unsigned channels() const { return channels_; }
  [[nodiscard]] bool passthrough() const { return fromRate_ == toRate_; }

  // Input frames currently held (the interpolation tail).
  [[nodiscard]] std::size_t framesHeld() const { return count_; }

  // How many input frames the caller must supply so that `process(out, outputFrames)` can produce a
  // full, correctly-interpolated block. This is the exact requirement, not an estimate:
  //   consumed = ceil((pos + outputFrames * step) + 1) - count
  // The "+ 1" is the right-hand interpolation edge; `pos` is the carried fractional position.
  [[nodiscard]] std::size_t inputNeededFor(std::size_t outputFrames) const {
    if (outputFrames == 0) return 0;
    const double end = pos_ + static_cast<double>(outputFrames) * step_;
    // Highest input index touched: floor(end), plus the next one for interpolation. A whole-number
    // end needs one frame past it (index end and end+1), hence +1 after the floor.
    const std::size_t highest = static_cast<std::size_t>(end) + 1;
    const std::size_t need = highest + 1;  // frames required to exist
    return need > count_ ? need - count_ : 0;
  }

  // Appends `frames` interleaved input frames. Returns false (and appends nothing) when the internal
  // buffer would exceed `maxFrames`; the caller must `process` to drain, then retry. This is what
  // keeps the audio thread allocation-free, and refusing is deliberate: silently dropping input
  // would be an unaccounted loss.
  bool feed(const std::int16_t* input, std::size_t frames, std::size_t maxFrames) {
    if (frames == 0) return true;
    if (count_ + frames > maxFrames) return false;
    const std::size_t samples = (count_ + frames) * channels_;
    if (buffer_.size() < samples) buffer_.resize(samples);  // grows only before the stream runs hot
    for (std::size_t i = 0; i < frames * channels_; ++i) {
      buffer_[count_ * channels_ + i] = input[i];
    }
    count_ += frames;
    return true;
  }

  // Writes exactly `outputFrames` frames. Callers should feed `inputNeededFor(outputFrames)` first;
  // if they did not, the shortfall is held at the last known sample and `starved()` becomes true so
  // it can be counted rather than clicking.
  std::size_t process(std::int16_t* out, std::size_t outputFrames) {
    if (outputFrames == 0) return 0;
    for (std::size_t f = 0; f < outputFrames; ++f) {
      const std::size_t index = static_cast<std::size_t>(pos_);
      if (index + 1 >= count_) {
        // Not enough input for a two-point interpolation. Hold the last sample, or silence when
        // nothing has ever been fed, and record that this was a starvation rather than a sample.
        starved_ = true;
        if (count_ == 0) {
          for (unsigned c = 0; c < channels_; ++c) out[f * channels_ + c] = 0;
        } else {
          const std::int16_t* held = buffer_.data() + (count_ - 1) * channels_;
          for (unsigned c = 0; c < channels_; ++c) out[f * channels_ + c] = held[c];
        }
      } else {
        const double frac = pos_ - static_cast<double>(index);
        const std::int16_t* a = buffer_.data() + index * channels_;
        const std::int16_t* b = a + channels_;
        for (unsigned c = 0; c < channels_; ++c) {
          const double value = static_cast<double>(a[c]) +
                               (static_cast<double>(b[c]) - static_cast<double>(a[c])) * frac;
          double rounded = value < 0.0 ? value - 0.5 : value + 0.5;  // round half away from zero
          if (rounded > 32767.0) rounded = 32767.0;
          if (rounded < -32768.0) rounded = -32768.0;
          out[f * channels_ + c] = static_cast<std::int16_t>(rounded);
        }
      }
      pos_ += step_;
    }
    compact();
    return outputFrames;
  }

  // True when the last `process` ran out of input: a genuine underrun at the device.
  [[nodiscard]] bool starved() const { return starved_; }
  void clearStarved() { starved_ = false; }

  void reset() {
    buffer_.clear();
    count_ = 0;
    pos_ = 0.0;
    starved_ = false;
  }

 private:
  // Drops fully-consumed input, keeping the frame the fractional position sits inside (and its
  // right neighbour), so interpolation continues seamlessly into the next call.
  void compact() {
    const std::size_t whole = static_cast<std::size_t>(pos_);
    if (whole == 0) return;
    if (whole >= count_) {
      // AUDIT UI-27: keeping ONE frame and clamping pos_ to 1.0 left the interpolator reading frame 1 of a
      // one-frame buffer -- an out-of-bounds read at exactly the moment the stream is starved. Keep the last
      // TWO frames (or all there is), re-seat pos_ relative to them, and clamp to `keep - 1` so there is still
      // a right neighbour to interpolate to.
      if (count_ == 0) {
        pos_ = 0.0;
        return;
      }
      const std::size_t keep = std::min<std::size_t>(2, count_);
      const std::size_t from = count_ - keep;
      for (std::size_t i = 0; i < keep * channels_; ++i) {
        buffer_[i] = buffer_[from * channels_ + i];
      }
      const std::size_t oldCount = count_;
      count_ = keep;
      pos_ -= static_cast<double>(oldCount - keep);
      if (pos_ < 0.0) pos_ = 0.0;
      if (pos_ > static_cast<double>(keep) - 1.0) pos_ = static_cast<double>(keep) - 1.0;
      return;
    }
    const std::size_t keep = count_ - whole;
    for (std::size_t i = 0; i < keep * channels_; ++i) {
      buffer_[i] = buffer_[whole * channels_ + i];
    }
    count_ = keep;
    pos_ -= static_cast<double>(whole);
  }
  const unsigned fromRate_;
  const unsigned toRate_;
  const unsigned channels_;
  const double step_;  // input frames per output frame

  std::vector<std::int16_t> buffer_;  // interleaved input awaiting interpolation
  std::size_t count_ = 0;             // frames of valid input in `buffer_`
  double pos_ = 0.0;                  // fractional read position within `buffer_`
  bool starved_ = false;
};

}  // namespace akseq::audio
