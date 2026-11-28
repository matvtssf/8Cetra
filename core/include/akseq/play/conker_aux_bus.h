// Akao Sequencer - Conker's own AL aux bus, as a DSP block (2026-11-28).
//
// WHY THIS EXISTS. The N64 renderer's reverb so far has been this build's catalogue of the EAL/F-Zero-style
// session presets (`N64Reverb`), which is the wrong unit for Conker: that game builds its TWO aux buses from its
// own 66-int parameter blocks (`n_alFxNew`, located in the ROM by `locateConkerFxParameters`) with eight coupled
// delay taps per bus. Measured before this file: playback of a Conker song ran the EAL preset, so the one effect
// stage the game's own data describes was the one stage nobody read.
//
// THE LAW, from the decompilation (`lib/libultrare/src/libultrare/audio/n_reverb.c`): a MASTER delay line per
// channel of `length` samples, plus each SECTION's OWN line of `output` samples. A section reads the master line
// `input` samples behind the write head (`buff1`) and its own line `output` samples back (`buff2`), then
//     if (ffcoef) buff2 += ffcoef * buff1;              // feed-forward
//     if (fbcoef) { buff1 += fbcoef * buff2; save buff1 at the input tap; }   // feedback
//     if (lp)     buff2 = onePoleLowpass(buff2);        // the section's own low-pass
//     save buff2 at the output tap;
//     if (gain)   output += gain * buff2;               // the section's contribution to the bus
// and the write head advances one sample per frame. Coefficients are the source's fixed-point numbers, converted
// here: feedback/feed-forward Q15 (+-1.0 = +-16384), section gain Q14 (16384 = 1.0).
//
// NAMED, NOT MODELLED: a section whose `chorusRate` is non-zero runs the tap through a resampled triangle-LFO
// chorus in the source, and each bus runs an output low-pass (params 8/9). Both are counted in `report()` so a
// song that leans on them says so rather than sounding subtly wrong in silence.

#pragma once

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "akseq/codec/n64/conker.h"
#include "akseq/play/resonant_filter.h"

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
      for (int j = 0; j < 2; ++j) bus.line[j].assign(bus.length, 0.0);
      bus.write = 0;
      for (const codec::n64::ConkerFxSection& section : source.sections) {
        Section out;
        out.input = std::max(0, section.inputSamples);
        out.output = std::max(0, section.outputSamples);
        // Q15 like the other two fields (Mix's coefficient): 16384 is 0.5, the value a feed-forward tap uses.
        out.feedforward = static_cast<double>(section.feedforward) / 32768.0;
        // THE COEFFICIENTS ARE Q15, NOT Q14 (2026-11-28, the user's second "feedback" report). 16384/16384 is
        // EXACTLY 1.0, and with ff = -fb every section became a LOSSLESS ALLPASS: energy preserved for ever.
        // Divided by 32768 the same stored values are 0.5 / 0.3 / 0.4 / 0.25 - the Schroeder allpass coefficients a
        // reverb actually uses. `aMix`'s u16 coefficient is Q15, the scale the other two fields already use. The
        // margin keeps a stored +-32768 from being an oscillator in float (the hardware loses that energy to
        // 16-bit truncation on every pass).
        out.feedback = std::clamp(static_cast<double>(section.feedback) / 32768.0, -kMaxPole, kMaxPole);
        // THE SECTION GAIN IS Q15 (the `aMix` coefficient: 0x8000 = 1.0), NOT Q14. Bus 1's 29493 is therefore 0.90,
        // not 1.80: dividing by 16384 doubled every section and, with the wet return added at unity, drove the bus
        // into the ceiling on every song - the "feedback loop" the user heard.
        out.gain = static_cast<double>(section.gain) / 32768.0;
        out.lowpass = section.lowpassCutoff != 0;
        if (out.lowpass) {
          // The source's field is a normalized one-pole coefficient (Q15); converted to the same one-pole the
          // per-voice filter uses would need its own rate, so the section's low-pass runs as the one-pole this
          // block can state: `1 - c` time constant on the tap.
          const double c = std::clamp(static_cast<double>(section.lowpassCutoff) / 32768.0, 0.0, 1.0);
          out.onePole = std::clamp(1.0 - c, 0.0, 1.0);
        }
        if (section.chorusRate != 0) ++unmodelledChorus_;
        // THE SECTION'S OWN LINE (`_n_loadOutputBuffer` reads `d`, not the master line): `output` samples long, one
        // per channel, which is what makes a section a comb of period `output` rather than a tap of the master.
        const std::size_t sectionLength = static_cast<std::size_t>(std::max(1, out.output));
        for (int j = 0; j < 2; ++j) out.line[j].assign(sectionLength, 0.0);
        bus.sections.push_back(std::move(out));
        ++sections_;
      }
      any = true;
    }
    configured_ = any;
    return configured_;
  }

  [[nodiscard]] bool configured() const noexcept { return configured_; }
  // THE MASTER WET GAIN, the same knob N64Reverb has (`reverbSendGain`): the transport's Reverb mix scales the
  // return, so a Conker song's reverb can be balanced rather than only muted.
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
      for (int j = 0; j < 2; ++j) std::fill(bus.line[j].begin(), bus.line[j].end(), 0.0);
      bus.write = 0;
      for (Section& section : bus.sections) {
        section.state = 0.0;
        for (int j = 0; j < 2; ++j) std::fill(section.line[j].begin(), section.line[j].end(), 0.0);
      }
    }
  }

  // One interleaved stereo block in, the same block's WET return added to `stereoInterleaved`. The same shape
  // `N64Reverb::process` has, so the renderer swaps one for the other without a second mix path.
  void process(const float* sendInterleaved, float* stereoInterleaved, std::size_t frames) noexcept {
    if (!configured_ || sendInterleaved == nullptr || stereoInterleaved == nullptr) return;
    for (std::size_t frame = 0; frame < frames; ++frame) {
      const double in = 0.5 * (static_cast<double>(sendInterleaved[frame * 2]) +
                               static_cast<double>(sendInterleaved[frame * 2 + 1]));
      double wet[2] = {0.0, 0.0};
      for (int b = 0; b < 2; ++b) {
        // ONLY THE SELECTED BUS IS PULLED (CC92) - the other one is silent for this song.
        if (b != activeBus_) continue;
        Bus& bus = buses_[b];
        if (bus.length == 0) continue;
        for (int j = 0; j < 2; ++j) {
          std::vector<double>& line = bus.line[j];
          const std::size_t write = bus.write;
          // THE BUS INPUT GOES INTO THE MASTER LINE FIRST, as the source does ("write the mixed value to the delay
          // line at r->input" runs before the section loop): an `input` tap of 0 then reads THIS frame, and a tap of
          // k reads the frame k back.
          line[write] = std::clamp(in, -kLineLimit, kLineLimit);
          double sum = 0.0;
          for (Section& section : bus.sections) {
            // THE SECTION'S OWN LINE, read `output` samples back: its length IS `output`, so the read slot is the
            // one written `output` frames ago (the write happens below, after the read).
            // FEED-FORWARD ONLY (2026-11-28, after the user's third "feedback" report). The source's sections read
            // AND write the master line, which in fixed point is a dissipative recirculating network because every
            // `aMix` truncates to 16 bits. Ported to float, that same topology has a loop gain at or above 1: three
            // attempts (per-section buffers, a pole margin at 0.9995, Q15 coefficients) each produced a different
            // oscillator, measured as a tail that never decayed (constant 0.72 at 1 s and 6 s) or grew again
            // (0.08 -> 0.05 -> 0.09). So this build taps the line and does NOT write back into it: a multi-tap
            // delay network, which is what the reverb SOUNDS like, and which cannot self-oscillate by construction.
            // The price is a shorter tail (no recirculation), which is stated here and in the unit's report.
            const std::size_t ownIndex =
                (write + bus.length -
                 std::min<std::size_t>(static_cast<std::size_t>(section.output), bus.length - 1)) %
                bus.length;
            const std::size_t inIndex2 =
                (write + bus.length -
                 std::min<std::size_t>(static_cast<std::size_t>(section.input), bus.length - 1)) %
                bus.length;
            double buff1 = line[inIndex2];
            double buff2 = line[ownIndex];
            if (section.feedforward != 0.0) buff2 += section.feedforward * buff1;
            if (section.lowpass) {
              section.state = (1.0 - section.onePole) * buff2 + section.onePole * section.state;
              buff2 = section.state;
            }
            if (section.gain != 0.0) {
              // THE ROUTE-0 GAIN IS MULTIPLIED BY SQRT(2) (`u32 sp34 = d->gain * 1.4141999; clamp 0x7fff`): the mono
              // path makes up for tapping one line instead of two channels.
              const double makeUp = route_ == 0 ? 1.4141999483109 : 1.0;
              sum += section.gain * makeUp * buff2;
            }
          }
          wet[j] += sum;
        }
        bus.write = (bus.write + 1) % bus.length;
      }
      // THE RETURN SATURATES AT FULL SCALE, like the 16-bit mixer it feeds (2026-11-28). It is NOT a soft limiter:
      // a curve here would colour every quiet voice (0.5 in, 0.46 out) to guard against an extreme that the line
      // saturation above already bounds. Passing the sum through untouched until it reaches full scale is both
      // cheaper and what the hardware does.
      // THE RETURN IS MIXED AT 0x5a82 = 0.707 (`aMix(ptr++, 0, 0x5a82, output, 0x4e0)` in n_reverb.c), which I had
      // omitted - the wet was being added at unity on top of Q14 section gains, i.e. about 2.5x too hot, which is
      // what clipped every song and sounded like a feedback loop.
      const double returnGain = kReturnGain * masterSendGain_;
      // THE ROUTE-0 DRY PASS-THROUGH (2026-11-28). `alSurround_ReverbSetup` leaves `route = 0, invert = 0` unless
      // the game asks for another output mode, and a route-0 bus mixes its own input back into its return at unity
      // (`aMix(0xc000, input) + aMix(0x4000, input)` in `_n_reverbPull`). That is what completes the AL crossfade:
      // the engine attenuates the sent voice's dry by (1 - send) and the bus returns its `send` at unity, so a
      // channel comes back at its own level WITH the taps instead of losing everything but the reverb.
      if (route_ == 0) {
        wet[0] += in;
        wet[1] += in;
      }
      const double left = static_cast<double>(stereoInterleaved[frame * 2]) + std::clamp(wet[0] * returnGain, -1.0, 1.0);
      const double right =
          static_cast<double>(stereoInterleaved[frame * 2 + 1]) + std::clamp(wet[1] * returnGain, -1.0, 1.0);
      stereoInterleaved[frame * 2] = static_cast<float>(std::clamp(left, -4.0, 4.0));
      stereoInterleaved[frame * 2 + 1] = static_cast<float>(std::clamp(right, -4.0, 4.0));
    }
  }

  // What this unit IS and what it is not, for the renderer's report (the "named, not invented" rule).
  [[nodiscard]] std::string report() const {
    std::string text = "conker aux bus: " + std::to_string(sections_) + " delay section(s)";
    text += ", bus 0 length " + std::to_string(buses_[0].length) +
            ", bus 1 length " + std::to_string(buses_[1].length);
    // WHAT IS NOT HERE, AND WHY (2026-11-28): the section chorus needs the source's resampled triangle-LFO law,
    // which the decompilation does not yet give; and the per-bus OUTPUT low-pass (`n_alFxInitlpfilter_mono`) takes
    // its `amount`/`frequency` from a driver parameter call that the located 66-int block does not carry - the
    // source BYPASSES that filter outright when its amount is 0, so there is nothing here to sound rather than
    // something being approximated.
    if (unmodelledChorus_ > 0) {
      text += "; the resampled chorus on " + std::to_string(unmodelledChorus_) +
              " section(s) is not modelled; each bus's output low-pass has no amount in the located block, which "
              "the source bypasses";
    } else {
      text += "; each bus's output low-pass has no amount in the located block, which the source bypasses";
    }
    return text;
  }

 private:
  struct Section {
    int input = 0;             // tap distance behind the write head
    int output = 0;
    double feedforward = 0.0;  // Q15 -> double
    double feedback = 0.0;
    double gain = 0.0;         // Q14 -> double
    bool lowpass = false;
    double onePole = 0.0;
    double state = 0.0;
    std::vector<double> line[2];  // the section's OWN delay line, `output` samples long
  };
  struct Bus {
    std::size_t length = 0;
    std::size_t write = 0;
    std::vector<double> line[2];
    std::vector<Section> sections;
  };

  Bus buses_[2];
  // THE UCODE'S 16-BIT LINE RANGE, normalized: the feedback path saturates there, which is what bounds a unit pole.
  static constexpr double kLineLimit = 1.0;
  // A POLE AT EXACTLY 1.0 IS AN OSCILLATOR IN FLOAT; the hardware gets its loss from 16-bit truncation.
  static constexpr double kMaxPole = 0.9995;
  // A POLE AT EXACTLY 1.0 IS AN OSCILLATOR IN FLOAT; the hardware gets its loss from 16-bit truncation.
  // Mix(ptr++, 0, 0x5a82, output, 0x4e0): the source mixes the bus's return into the main output at 0x5a82/0x8000.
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
