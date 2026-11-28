// Akao Sequencer - the N64 AL aux bus (the game's own reverb), as a DSP block (2026-11-28, second rewrite).
//
// WHY THIS EXISTS. The N64 renderer's reverb so far has been this build's catalogue of the EAL/F-Zero-style
// session presets (`N64Reverb`), which is the wrong unit for GoldenEye 007 and Conker: each game builds its own aux
// bus from its own parameter block (`n_alFxNew`, located in the ROM) with SIX coupled delay taps on one line.
//
// THE LAW, from the decompilation (`libultrare/src/libultrare/audio/reverb.c` and `drvrNew.c`, read 2026-11-28):
//   * ONE master delay line per bus, `length` samples (GoldenEye: 160 ms = 6400 at 22.05 kHz), one write head;
//   * the bus input (the voices' send, mixed to mono) is written at the head;
//   * per section, in parameter order, the head reads TWO taps from the SAME line - `input` and `output` samples
//     behind it - and writes back to both:
//         b1 = line[head - input];  b2 = line[head - output];
//         if (ffcoef) { b2 += ffcoef * b1; if (!rs && !lp) line[head - output] = b2; }
//         if (fbcoef) { b1 += fbcoef * b2; line[head - input] = b1; }
//         if (lp)     b2 = onePole(b2);
//         if (!rs)    line[head - output] = b2;
//         if (gain)   out += gain * b2;
//   * a CHORUS section (`rs`) saves only its feedback tap - its output tap is resampled in the source, not stored.
//   * every mix is `aMix` in 16-BIT FIXED POINT: `out += (coef * in) >> 15` with s16 saturation, and the line is
//     s16. THE SATURATION IS NOT COSMETIC: it is the network's loss. Ported to float with no truncation the same
//     topology has a loop gain at or above 1 and self-oscillates - three earlier attempts here did exactly that
//     (measured tails of 0.72 at 1 s and 6 s, or 0.08 -> 0.05 -> 0.09). The previous build's answer was to DROP the
//     feedback writes, which is why the user heard "more like an echo than reverb": a multi-tap delay with no
//     recirculation has no tail. This version keeps the writes and does the arithmetic in s16, which is what the
//     hardware does and what bounds the loop.
//
// COEFFICIENTS: `fbcoef`/`ffcoef`/`gain` are Q15 (16384 = 0.5, 0x7FFF = 1.0), `fc` is a Q15 one-pole input
// amount (0x2500 = 0.289). The section low-pass is the source's `init_lpfilter` law: `fgain = 1 - fc`,
// `y[n] = fc*x[n] + fgain*y[n-1]`, with a 16-bit state (POLEF_STATE is `short[4]`).
//
// NAMED, NOT MODELLED: the chorus RESAMPLING (`rs` sections still feed their taps, but the modulated read is not
// re-created - the located GoldenEye block's only chorus section has gain 0 and output 0, so nothing of it is
// audible), and each bus's OUTPUT low-pass (the located block carries no amount for it, which the source bypasses).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "akseq/codec/n64/conker.h"

namespace akseq::play {

class ConkerAuxBus {
 public:
  // Configure from the ROM's located parameter blocks. Refuses (returns false) when a bus has no sections or a
  // nonsensical line length, so a bad block leaves the caller's previous unit in place instead of silence.
  bool configure(const codec::n64::ConkerFxParameters& parameters, double sampleRate) noexcept {
    buses_[0] = Bus{};
    buses_[1] = Bus{};
    sampleRate_ = sampleRate > 0.0 ? sampleRate : 48000.0;
    unmodelledChorus_ = 0;
    sections_ = 0;
    bool any = false;
    for (int b = 0; b < 2; ++b) {
      const codec::n64::ConkerFxBus& source = parameters.bus[b];
      if (source.sectionCount <= 0 || source.lengthSamples <= 0) continue;
      if (source.sections.empty()) continue;
      Bus& bus = buses_[b];
      bus.length = static_cast<std::size_t>(source.lengthSamples);
      bus.line.assign(bus.length, static_cast<std::int16_t>(0));
      bus.write = 0;
      for (const codec::n64::ConkerFxSection& section : source.sections) {
        Section out;
        out.input = std::max(0, section.inputSamples);
        out.output = std::max(0, section.outputSamples);
        // Q15, the scale `aMix` uses: 16384 is 0.5.
        out.feedforward = static_cast<double>(section.feedforward) / 32768.0;
        // The stored +-32768 is not reachable as a double pole: the hardware loses that energy on every pass, and a
        // float pole at exactly 1.0 is an oscillator, so the source's own saturation bounds it (see the header).
        out.feedback = std::clamp(static_cast<double>(section.feedback) / 32768.0, -kMaxPole, kMaxPole);
        out.gain = static_cast<double>(section.gain) / 32768.0;
        out.lowpass = section.lowpassCutoff != 0;
        if (out.lowpass) {
          // `init_lpfilter`: fc = the Q15 field, fgain = 1 - fc, y = fc*x + fgain*y_prev.
          const double fc = std::clamp(static_cast<double>(section.lowpassCutoff) / 32768.0, 0.0, 1.0);
          out.inputAmount = fc;
          out.feedbackAmount = std::clamp(1.0 - fc, 0.0, 1.0);
        }
        // A CHORUS section stores only its feedback tap; its output tap comes from the resampler in the source.
        out.chorus = section.chorusRate != 0;
        if (out.chorus) ++unmodelledChorus_;
        bus.sections.push_back(out);
        ++sections_;
      }
      any = true;
    }
    configured_ = any;
    return configured_;
  }

  [[nodiscard]] bool configured() const noexcept { return configured_; }
  // THE MASTER WET GAIN, the same knob N64Reverb has (`reverbSendGain`): the transport's Reverb mix scales the
  // return, so a song's reverb can be balanced rather than only muted.
  void setMasterSendGain(double gain) noexcept { masterSendGain_ = std::clamp(gain, 0.0, 2.0); }
  [[nodiscard]] double masterSendGain() const noexcept { return masterSendGain_; }
  // WHICH BUS THE SEND FEEDS (2026-11-28, CC92): the source pulls a bus only for the voices whose channel selects
  // it (n_auxbus.c pulls the ones with flags99 >= 64), so a song naming bus 0 must not also hear bus 1's echo.
  void setActiveBus(int bus) noexcept { activeBus_ = (bus == 1) ? 1 : 0; }
  // THE BUS'S ROUTE FIELD (alSurround_ReverbSetup): 0 = mono, whose return carries the dry at unity; 1 = stereo,
  // wet only. The decompilation's default is 0 until the game selects an output mode.
  void setRoute(int route) noexcept { route_ = (route == 1) ? 1 : 0; }
  [[nodiscard]] int route() const noexcept { return route_; }
  [[nodiscard]] int activeBus() const noexcept { return activeBus_; }
  [[nodiscard]] std::size_t sectionCount() const noexcept { return sections_; }

  void reset() noexcept {
    for (Bus& bus : buses_) {
      std::fill(bus.line.begin(), bus.line.end(), static_cast<std::int16_t>(0));
      bus.write = 0;
      for (Section& section : bus.sections) section.state = 0;
    }
  }

  // One interleaved stereo block in, the same block's WET return added to `stereoInterleaved`. The same shape
  // `N64Reverb::process` has, so the renderer swaps one for the other without a second mix path.
  void process(const float* sendInterleaved, float* stereoInterleaved, std::size_t frames) noexcept {
    if (!configured_ || sendInterleaved == nullptr || stereoInterleaved == nullptr) return;
    Bus& bus = buses_[activeBus_];
    if (bus.length < 2) return;
    const std::size_t length = bus.length;
    for (std::size_t frame = 0; frame < frames; ++frame) {
      // THE BUS INPUT: the voices' send, mixed to one channel the way the source's two `aMix` calls do.
      const double in = 0.5 * (static_cast<double>(sendInterleaved[frame * 2]) +
                               static_cast<double>(sendInterleaved[frame * 2 + 1]));
      // THE LINE'S UNITS ARE s16 (-32768..32767), the source's own `r->base`; the send arrives normalized, so it
      // enters at full scale and the return leaves divided by the same 32768 (below). Without this the whole
      // network runs on integers around one and every tap is 90 dB down.
      bus.line[bus.write] = toS16(in * 32768.0);
      double sum = 0.0;
      for (Section& section : bus.sections) {
        const std::size_t inIndex =
            (bus.write + length - std::min<std::size_t>(static_cast<std::size_t>(section.input), length - 1)) %
            length;
        const std::size_t outIndex =
            (bus.write + length - std::min<std::size_t>(static_cast<std::size_t>(section.output), length - 1)) %
            length;
        double b1 = static_cast<double>(bus.line[inIndex]);
        double b2 = static_cast<double>(bus.line[outIndex]);
        if (section.feedforward != 0.0) {
          b2 = toS16Double(b2 + section.feedforward * b1);
          if (!section.chorus && !section.lowpass) bus.line[outIndex] = toS16(b2);
        }
        if (section.feedback != 0.0) {
          b1 = toS16Double(b1 + section.feedback * b2);
          bus.line[inIndex] = toS16(b1);
        }
        if (section.lowpass) {
          // `init_lpfilter`'s one pole with a 16-bit state.
          const double next = section.inputAmount * b2 + section.feedbackAmount * static_cast<double>(section.state);
          // TRUNCATE toward zero, as the hardware's s16 path does: `lround` lets a 1-LSB state sit on its own
          // fixed point for ever (measured: a -83 dB tail that never dies), truncation lets it fall to zero.
          section.state = static_cast<std::int16_t>(std::clamp(next, -32768.0, 32767.0));
          b2 = static_cast<double>(section.state);
        }
        if (!section.chorus) bus.line[outIndex] = toS16(b2);
        if (section.gain != 0.0) {
          // THE ROUTE-0 GAIN IS MULTIPLIED BY SQRT(2) (`u32 sp34 = d->gain * 1.4141999; clamp 0x7fff`): the mono
          // path makes up for tapping one line instead of two channels.
          const double makeUp = route_ == 0 ? 1.4141999483109 : 1.0;
          sum += section.gain * makeUp * b2;
        }
      }
      bus.write = (bus.write + 1) % length;
      // THE RETURN IS MIXED AT 0x5a82 = 0.707 (`aMix(ptr++, 0, 0x5a82, output, 0x4e0)`): the source's own return
      // gain, so a fully wet channel comes back at the level the game mixes it at.
      const double returnGain = kReturnGain * masterSendGain_;
      // THE RETURN IS WET ONLY (2026-11-28, the user's "reverb sounds like it has too much dry mixed into its
      // channel"). The AL crossfade - dry x (1 - send), send x fxmix, wet added back - is the ENGINE's
      // (`SdspEngine::renderWithSend`'s `auxSendCrossfade`), so a bus that also re-added its input at unity put the
      // sent voices' DRY into the wet channel a second time. The source's route-0 `aMix(0xc000/0x4000, input)` is
      // the surround output-mode path, not this one; `route()` stays readable for the report.
      const double dry = 0.0;
      const double wet = std::clamp(sum / 32768.0 * returnGain + dry, -1.0, 1.0);
      const double left = static_cast<double>(stereoInterleaved[frame * 2]) + wet;
      const double right = static_cast<double>(stereoInterleaved[frame * 2 + 1]) + wet;
      stereoInterleaved[frame * 2] = static_cast<float>(std::clamp(left, -4.0, 4.0));
      stereoInterleaved[frame * 2 + 1] = static_cast<float>(std::clamp(right, -4.0, 4.0));
    }
  }

  // What this unit IS and what it is not, for the renderer's report (the "named, not invented" rule).
  [[nodiscard]] std::string report() const {
    std::string text = "N64 aux bus (the game's own AL_FX_CUSTOM network): " + std::to_string(sections_) +
                       " delay tap(s) on one recirculating line";
    text += ", bus 0 length " + std::to_string(buses_[0].length) + ", bus 1 length " +
            std::to_string(buses_[1].length);
    text += "; s16 line, s16 aMix arithmetic (the hardware's own loss, which is what bounds the loop)";
    if (unmodelledChorus_ > 0) {
      text += "; the chorus RESAMPLING on " + std::to_string(unmodelledChorus_) +
              " section(s) is not modelled (its taps still feed the line; the located GoldenEye block's only "
              "chorus section has gain 0)";
    }
    text += "; each bus's output low-pass has no amount in the located block, which the source bypasses";
    return text;
  }

 private:
  struct Section {
    int input = 0;              // tap distance behind the write head
    int output = 0;
    double feedforward = 0.0;   // Q15 -> double
    double feedback = 0.0;
    double gain = 0.0;
    bool lowpass = false;
    bool chorus = false;
    double inputAmount = 0.0;    // fc
    double feedbackAmount = 0.0; // 1 - fc
    std::int16_t state = 0;      // POLEF_STATE is `short[4]`
  };
  struct Bus {
    std::size_t length = 0;
    std::size_t write = 0;
    std::vector<std::int16_t> line;  // ONE line per bus, s16 like the source's `r->base`
    std::vector<Section> sections;
  };

  static std::int16_t toS16(double value) noexcept {
    return static_cast<std::int16_t>(std::clamp(std::lround(value), -32768L, 32767L));
  }
  static double toS16Double(double value) noexcept {
    return static_cast<double>(std::clamp(std::lround(value), -32768L, 32767L));
  }

  Bus buses_[2];
  // The stored coefficients can name a pole at exactly 1.0; the hardware's s16 truncation is the loss, and this
  // clamp keeps a float pole from oscillating even if a block stores 0x8000.
  static constexpr double kMaxPole = 0.9995;
  // `aMix(0, 0x5a82, output, 0x4e0)`: the source mixes the bus's return into the main output at 0x5a82/0x8000.
  static constexpr double kReturnGain = 0.7071067811865476;
  double masterSendGain_ = 1.0;
  int activeBus_ = 0;
  int route_ = 0;
  double sampleRate_ = 48000.0;
  std::size_t sections_ = 0;
  std::size_t unmodelledChorus_ = 0;
  bool configured_ = false;
};

}  // namespace akseq::play
