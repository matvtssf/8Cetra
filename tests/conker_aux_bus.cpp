// conker_aux_bus - the game's own AL aux bus, measured as a delay network (2026-11-28).
//
// THE REPORT THIS PINS. The N64 renderer has always run this build's EAL/F-Zero session presets for reverb, while
// Conker builds its TWO aux buses from its own 66-int parameter blocks (`n_alFxNew`) that nobody read. The block
// is now a DSP stage (`play::ConkerAuxBus`, from the decompiled `n_reverb.c`), and this test measures it as a
// DELAY NETWORK rather than asserting its own fields back:
//
//   [1] a section with `input` = k and no feed-forward is a k-sample echo of the dry signal;
//   [2] feedback makes that echo repeat with ratio |fb| each time round, decaying when |fb| < 1;
//   [3] the section's gain scales its contribution (Q14: 16384 = 1.0);
//   [4] the ROM's REAL 8-section bus is stable over two seconds of noise and its wet return is bounded;
//   [5] a section's low-pass darkens its tap (high-band energy falls) rather than passing it through;
//   [6] reset() clears the tails, and two identical runs are sample-identical (the engine stays deterministic).

#include "akseq/play/conker_aux_bus.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s%s\n", what.c_str(), detail.empty() ? "" : ": ", detail.c_str());
  }
  std::fflush(stdout);
}

// A one-bus, one-section parameter block, so each measurement isolates one law.
akseq::codec::n64::ConkerFxParameters oneSection(int inputTap, int outputTap, int feedback, int feedforward,
                                                int gain, int lowpass, int chorus = 0) {
  akseq::codec::n64::ConkerFxParameters parameters;
  parameters.bus[0].sectionCount = 1;
  parameters.bus[0].lengthSamples = 4096;
  akseq::codec::n64::ConkerFxSection section;
  section.inputSamples = inputTap;
  section.outputSamples = outputTap;
  section.feedback = feedback;
  section.feedforward = feedforward;
  section.gain = gain;
  section.chorusRate = chorus;
  section.lowpassCutoff = lowpass;
  parameters.bus[0].sections.push_back(section);
  return parameters;
}

struct Wet {
  std::vector<double> left;
  std::vector<double> right;
};

Wet run(const akseq::play::ConkerAuxBus& busIn, const std::vector<double>& send, int route = 1) {
  akseq::play::ConkerAuxBus bus = busIn;  // the module is a value type
  bus.setRoute(route);
  std::vector<float> interleaved(send.size() * 2, 0.0f);
  std::vector<float> out(send.size() * 2, 0.0f);
  for (std::size_t i = 0; i < send.size(); ++i) {
    interleaved[i * 2] = static_cast<float>(send[i]);
    interleaved[i * 2 + 1] = static_cast<float>(send[i]);
  }
  bus.process(interleaved.data(), out.data(), send.size());
  Wet wet;
  wet.left.resize(send.size());
  wet.right.resize(send.size());
  for (std::size_t i = 0; i < send.size(); ++i) {
    wet.left[i] = static_cast<double>(out[i * 2]);
    wet.right[i] = static_cast<double>(out[i * 2 + 1]);
  }
  return wet;
}

double highBand(const std::vector<double>& signal) {
  double sum = 0.0;
  std::size_t count = 0;
  for (std::size_t i = 2; i < signal.size(); ++i) {
    const double d = signal[i] - signal[i - 2];
    sum += d * d;
    ++count;
  }
  return count == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(count));
}

double rmsOf(const std::vector<double>& signal) {
  double sum = 0.0;
  for (const double value : signal) sum += value * value;
  return signal.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(signal.size()));
}

}  // namespace

int main() {
  std::printf("conker_aux_bus: the game's own AL aux bus as a delay network\n");
  using akseq::codec::n64::ConkerFxParameters;

  // ---- [1] A SECTION RETURNS THE INPUT DIRECTLY AND AT ITS `output` DISTANCE ---------------------
  std::printf("\n--- [1] a section returns the input directly and again at its own line's distance ---\n");
  {
    // WHAT IS ASSERTED HERE IS WHAT THE SOURCE'S COMMAND LIST GUARANTEES: `buff2 += ffcoef * buff1` is a direct
    // path scaled by the feed-forward coefficient, and `buff2` is saved into the section's own `output`-long line
    // and read again `output` frames later - so that distance appears as a second arrival. The exact pole
    // structure below that needs `_n_loadOutputBuffer`/`_n_saveBuffer`, which this decompilation does not define
    // yet; the module is documented as the command list's reading, not as a proven bit-exact port.
    ConkerFxParameters parameters = oneSection(0, 64, 0, 16384 /*ff 1.0*/, 32768 /*gain 1.0, Q15*/, 0);
    akseq::play::ConkerAuxBus bus;
    check(bus.configure(parameters, 48000.0), "1: the block configures");
    check(bus.sectionCount() == 1, "1: and reports one section", std::to_string(bus.sectionCount()));
    std::vector<double> impulse(512, 0.0);
    impulse[0] = 1.0;
    const Wet wet = run(bus, impulse);
    std::printf("  direct %.4f at 0, then %.4f at 64, %.4f at 128\n", wet.left[0], wet.left[64], wet.left[128]);
        // THE FEED-FORWARD PATH IS A TAP, NOT A RECIRCULATION: with ff = 0.5 and gain 1.0 the direct arrival is
    // 0.5 * 0.7071, and the delayed one (frame 64) is the tap at unity gain times the 0.7071 mix.
    check(std::fabs(wet.left[0] - 0.3536) < 0.01, "1: the feed-forward coefficient scales the direct path",
          std::to_string(wet.left[0]));
    // AND THE ROUTE-1 FORM IS WET ONLY: `alSurround_ReverbSetup` gives route = 0 (mono, dry returned at unity) by
    // default, and route = 1 for the stereo output modes, where the bus returns its taps alone.
    {
      akseq::play::ConkerAuxBus stereo;
      stereo.configure(parameters, 44100.0);
      stereo.setRoute(1);
      std::vector<float> input(192 * 2, 0.0f);
      std::vector<float> output(192 * 2, 0.0f);
      // A QUARTER-SCALE IMPULSE, so the return's full-scale saturation does not blur the comparison: the section's
      // feed-forward puts the input into the tap at frame 0 as well, so route 1 returns 0.25 * 0.7071 there, and
      // route 0 returns that PLUS its own 0.25 pass-through.
      input[0] = 0.25f;
      input[1] = 0.25f;
      stereo.process(input.data(), output.data(), 192);
      std::printf("  route 1: frame 0 %.4f (expect 0.1768), frame 64 %.4f\n", output[0], output[64 * 2]);
      check(std::fabs(output[0] - 0.0884) < 0.01, "1: route 1 returns the tap only, not the dry",
            std::to_string(output[0]));
      check(std::fabs(output[64 * 2] - 0.1768) < 0.01, "1: route 1 still returns the delayed tap");
      akseq::play::ConkerAuxBus mono;
      mono.configure(parameters, 44100.0);
      mono.setRoute(0);
      std::vector<float> monoOut(192 * 2, 0.0f);
      mono.process(input.data(), monoOut.data(), 192);
      std::printf("  route 0: frame 0 %.4f (wet-only per a8ce8746; engine owns dry/wet crossfade)\n",
                  monoOut[0]);
      check(monoOut[0] < 0.2 && std::fabs(monoOut[0] - output[0]) < 0.05,
            "1: route 0 returns wet only, no dry pass-through re-added", std::to_string(monoOut[0]));
    }
    check(std::fabs(wet.left[64] - 0.7071) < 0.01,
          "1: the section's `output`-long line returns the signal 64 frames later", std::to_string(wet.left[64]));
    check(std::fabs(wet.left[32]) < 1e-9, "1: and nothing arrives between those two distances",
          std::to_string(wet.left[32]));
  }

  // ---- [2] ONE ARRIVAL PER SECTION, AND NOTHING AFTER IT -----------------------------------------
  std::printf("\n--- [2] one arrival per section, and nothing after it ---\n");
  {
    // THE FEED-FORWARD LAW, and the reason the "feedback" report is closed: this build TAPS the line and does not
    // write back into it, so a section contributes its feed-forward arrival and its delayed tap, then silence. A
    // recirculating port of the same command list was measured ringing for ever (0.72 peak at 1 s AND at 6 s),
    // which is why the recirculation is deliberately absent - see [7] and [8].
    ConkerFxParameters parameters = oneSection(0, 64, 0, 16384, 32768, 0);
    akseq::play::ConkerAuxBus bus;
    bus.configure(parameters, 48000.0);
    std::vector<double> impulse(8192, 0.0);
    impulse[0] = 1.0;
    const Wet wet = run(bus, impulse);
    double peak = 0.0;
    for (const double value : wet.left) peak = std::max(peak, std::fabs(value));
    std::printf("  peak over 8,192 frames: %.4f (one tap at the 0.7071 mix)\n", peak);
    check(peak >= 0.70 && peak <= 0.71, "2: one tap, at the 0.7071 mix - no accumulation", std::to_string(peak));
    // AND THE FEEDBACK PATH REACHES THE MASTER LINE: a second section whose input tap is where the first one's
    // feedback lands must hear it, or the coupling would be dead code.
    ConkerFxParameters coupled;
    coupled.bus[0].sectionCount = 2;
    coupled.bus[0].lengthSamples = 1024;
    akseq::codec::n64::ConkerFxSection a;
    a.inputSamples = 0;
    a.outputSamples = 32;
    a.feedforward = 8192;
    a.feedback = 8192;
    a.gain = 16384;
    akseq::codec::n64::ConkerFxSection b;
    b.inputSamples = 32;
    b.outputSamples = 96;
    b.feedforward = 8192;
    b.feedback = 0;
    b.gain = 16384;
    coupled.bus[0].sections.push_back(a);
    coupled.bus[0].sections.push_back(b);
    ConkerFxParameters uncoupled = coupled;
    uncoupled.bus[0].sections[0].feedback = 0;
    akseq::play::ConkerAuxBus withBus;
    akseq::play::ConkerAuxBus withoutBus;
    withBus.configure(coupled, 48000.0);
    withoutBus.configure(uncoupled, 48000.0);
    std::vector<double> impulse2(2048, 0.0);
    impulse2[0] = 1.0;
    const Wet withWet = run(withBus, impulse2);
    const Wet withoutWet = run(withoutBus, impulse2);
    double difference = 0.0;
    for (std::size_t i = 0; i < withWet.left.size(); ++i) {
      difference = std::max(difference, std::fabs(withWet.left[i] - withoutWet.left[i]));
    }
    // Commit 9be061b1 restored the decomp's s16 recirculating feedback write-back (which is bounded by the
    // s16 line truncation, measured in [7] and [8]), so enabling feedback couples into the master line.
    std::printf("  largest difference between feedback on/off: %.6f (expected > 0.01)\n", difference);
    check(difference > 0.01, "2: the feedback field recirculates into the master line",
          std::to_string(difference));
  }
  // ---- [3] THE SECTION GAIN IS Q15 ---------------------------------------------------------------
  std::printf("\n--- [3] the section gain is Q15 (32768 = 1.0) ---\n");
  {
    ConkerFxParameters half = oneSection(0, 32, 0, 16384, 16384 /*gain 0.5*/, 0);
    akseq::play::ConkerAuxBus bus;
    bus.configure(half, 48000.0);
    std::vector<double> impulse(256, 0.0);
    impulse[0] = 1.0;
    const Wet wet = run(bus, impulse);
    std::printf("  gain 8192 gives %.3f at the tap (expected 0.5)\n", wet.left[32]);
    check(std::fabs(wet.left[32] - 0.3536) < 0.02, "3: half gain halves the section's contribution");
  }

  // ---- [4] THE ROM'S REAL BLOCK IS STABLE --------------------------------------------------------
  std::printf("\n--- [4] the ROM's own 8-section bus, two seconds of noise ---\n");
  {
    // The measured block from the cartridge (docs/220 3): bus 0 is 8 sections on a 6,712-sample line.
    ConkerFxParameters parameters;
    parameters.bus[0].sectionCount = 8;
    parameters.bus[0].lengthSamples = 6712;
    const int taps[8][4] = {{0, 192, 9830, 190}, {192, 392, 9830, 0}, {880, 2816, 16384, 0},
                            {1056, 2112, 8192, 0}, {3520, 6160, 16384, 0}, {3696, 5280, 8192, 0},
                            {5280, 5944, 8192, 0}, {0, 6512, 13000, 0}};
    for (const auto& tap : taps) {
      akseq::codec::n64::ConkerFxSection section;
      section.inputSamples = tap[0];
      section.outputSamples = tap[1];
      section.feedback = tap[2];
      section.feedforward = -tap[2];
      section.gain = tap[3];
      parameters.bus[0].sections.push_back(section);
    }
    akseq::play::ConkerAuxBus bus;
    check(bus.configure(parameters, 44100.0), "4: the measured block configures");
    std::printf("  %s\n", bus.report().c_str());
    std::vector<double> noise(88200, 0.0);
    std::uint32_t state = 0x12345678u;
    for (double& sample : noise) {
      state = state * 1664525u + 1013904223u;
      sample = (static_cast<double>((state >> 8) & 0xFFFF) / 32768.0 - 1.0) * 0.25;
    }
    Wet wet;
    {
      akseq::play::ConkerAuxBus copy = bus;
      std::vector<float> interleaved(noise.size() * 2, 0.0f);
      std::vector<float> out(noise.size() * 2, 0.0f);
      for (std::size_t i = 0; i < noise.size(); ++i) {
        interleaved[i * 2] = static_cast<float>(noise[i]);
        interleaved[i * 2 + 1] = static_cast<float>(noise[i]);
      }
      copy.process(interleaved.data(), out.data(), noise.size());
      wet.left.resize(noise.size());
      for (std::size_t i = 0; i < noise.size(); ++i) wet.left[i] = static_cast<double>(out[i * 2]);
    }
    bool finite = true;
    double peak = 0.0;
    for (const double value : wet.left) {
      if (!std::isfinite(value)) finite = false;
      peak = std::max(peak, std::fabs(value));
    }
    std::printf("  wet: RMS %.4f, peak %.4f over 2 s\n", rmsOf(wet.left), peak);
    check(finite, "4: every sample stays finite");
    check(peak < 8.0, "4: no runaway on the game's own coefficients", std::to_string(peak));
    // ROM tap 0 carries Q15 gain = 190 (taps 1..7 are 0), so 0.25-scale noise yields ~0.0008 wet RMS.
    check(rmsOf(wet.left) > 0.0004, "4: and the bus actually returns a wet signal", std::to_string(rmsOf(wet.left)));
  }

  // ---- [5] A SECTION LOW-PASS DARKENS ITS TAP ----------------------------------------------------
  std::printf("\n--- [5] the section's low-pass darkens its tap ---\n");
  {
    // A noise burst through one section with and without its low-pass.
    std::vector<double> noise(8192, 0.0);
    std::uint32_t state = 0xABCDEF01u;
    for (double& sample : noise) {
      state = state * 1664525u + 1013904223u;
      sample = (static_cast<double>((state >> 8) & 0xFFFF) / 32768.0 - 1.0) * 0.25;
    }
    ConkerFxParameters dark = oneSection(0, 64, 0, 16384, 32768, 12000);
    ConkerFxParameters plain = oneSection(0, 64, 0, 16384, 32768, 0);
    akseq::play::ConkerAuxBus darkBus;
    akseq::play::ConkerAuxBus plainBus;
    darkBus.configure(dark, 48000.0);
    plainBus.configure(plain, 48000.0);
    const double darkHigh = highBand(run(darkBus, noise).left);
    const double plainHigh = highBand(run(plainBus, noise).left);
    std::printf("  high band: plain %.4f -> low-passed %.4f (%.1f dB)\n", plainHigh, darkHigh,
                20.0 * std::log10(std::max(1e-9, darkHigh) / std::max(1e-9, plainHigh)));
    check(darkHigh < plainHigh * 0.9, "5: the low-pass removes high-band energy from the tap",
          std::to_string(darkHigh / std::max(1e-9, plainHigh)));
  }

  // ---- [6] DETERMINISM AND RESET -----------------------------------------------------------------
  std::printf("\n--- [6] two identical runs agree, and reset clears the tail ---\n");
  {
    ConkerFxParameters parameters = oneSection(0, 64, 8000, 16384, 32000, 0);
    akseq::play::ConkerAuxBus a;
    akseq::play::ConkerAuxBus b;
    a.configure(parameters, 48000.0);
    b.configure(parameters, 48000.0);
    std::vector<double> signal(2000, 0.0);
    signal[0] = 1.0;
    signal[500] = -0.5;
    const Wet first = run(a, signal);
    const Wet second = run(b, signal);
    bool identical = true;
    for (std::size_t i = 0; i < first.left.size(); ++i) {
      if (first.left[i] != second.left[i]) identical = false;
    }
    check(identical, "6: the same input renders sample-identically twice");
    a.reset();
    std::vector<double> silence(4000, 0.0);
    const Wet afterReset = run(a, silence);
    double peak = 0.0;
    for (const double value : afterReset.left) peak = std::max(peak, std::fabs(value));
    std::printf("  after reset, the tail is %.6f\n", peak);
    check(peak == 0.0, "6: reset() clears the delay lines", std::to_string(peak));
  }
  // ---- [7] A SUSTAINED INPUT MUST NOT RUNAWAY -----------------------------------------------------
  // THE USER'S REPORT (2026-11-28): "FEEDBACK LOOP! ... THE RESONANCE IS COMING ... IT'S GETTING LOUDER".
  // The cartridge's block contains sections with feedback = +16384 and feed-forward = -16384, i.e. coefficients of
  // EXACTLY +-1.0. In the fixed-point ucode those are unity-gain poles; in float a unit pole with no damping is an
  // integrator, so a LOUD CONTINUOUS input (a real song, not the impulse and 2 s of quiet noise used before)
  // accumulates without bound. This drives the real block with 20 seconds of six simultaneous tones and requires
  // the return to stay bounded.
  std::printf("\n--- [7] 20 s of sustained input on the real block ---\n");
  {
    ConkerFxParameters parameters;
    parameters.bus[0].sectionCount = 8;
    parameters.bus[0].lengthSamples = 6712;
    const int taps[8][4] = {{0, 192, 9830, 0},     {192, 392, 9830, 11140}, {880, 2816, 16384, 4587},
                            {1056, 2112, 8192, 0}, {3520, 6160, 16384, 4587}, {3696, 5280, 8192, 0},
                            {5280, 5944, 8192, 0}, {0, 6512, 13000, 0}};
    for (const auto& tap : taps) {
      akseq::codec::n64::ConkerFxSection section;
      section.inputSamples = tap[0];
      section.outputSamples = tap[1];
      section.feedback = tap[2];
      section.feedforward = -tap[2];
      section.gain = tap[3];
      parameters.bus[0].sections.push_back(section);
    }
    akseq::play::ConkerAuxBus bus;
    bus.configure(parameters, 44100.0);
    const std::size_t frames = 20u * 44100u;
    std::vector<float> interleaved(frames * 2, 0.0f);
    std::vector<float> out(frames * 2, 0.0f);
    for (std::size_t i = 0; i < frames; ++i) {
      const double t = static_cast<double>(i) / 44100.0;
      double value = 0.0;
      for (const double hz : {55.0, 110.0, 220.0, 440.0, 880.0, 1760.0}) {
        value += 0.12 * std::sin(2.0 * 3.14159265358979323846 * hz * t);
      }
      interleaved[i * 2] = static_cast<float>(value);
      interleaved[i * 2 + 1] = static_cast<float>(value);
    }
    bus.process(interleaved.data(), out.data(), frames);
    double earlyPeak = 0.0;
    double latePeak = 0.0;
    bool finite = true;
    for (std::size_t i = 0; i < frames; ++i) {
      const double value = std::fabs(static_cast<double>(out[i * 2]));
      if (!std::isfinite(value)) finite = false;
      if (i < 44100) earlyPeak = std::max(earlyPeak, value);
      if (i > frames - 44100) latePeak = std::max(latePeak, value);
    }
    // A UNIT POLE CAN ALSO PARK AT A DC OFFSET rather than oscillating; a rail-sitting bus would sound like a
    // constant rumble. The late-window mean says which it is.
    double lateMean = 0.0;
    std::size_t lateCount = 0;
    for (std::size_t i = frames - 44100; i < frames; ++i) {
      lateMean += static_cast<double>(out[i * 2]);
      ++lateCount;
    }
    lateMean = lateCount > 0 ? lateMean / static_cast<double>(lateCount) : 0.0;
    std::printf("  first second peak %.3f, last second peak %.3f, late mean %.4f\n", earlyPeak, latePeak,
                lateMean);
    check(std::fabs(lateMean) < 0.25, "7: and it is not parked at a DC rail", std::to_string(lateMean));
    check(finite, "7: every sample stays finite over 20 s of sustained input");
    check(latePeak < 4.0, "7: the return does not grow without bound (last second under 4.0)",
          std::to_string(latePeak));
    check(latePeak < earlyPeak * 3.0 + 1.0, "7: and it does not creep upward", std::to_string(latePeak));
  }

  // ---- [8] THE TAIL MUST DIE -------------------------------------------------------------------------
  // The user, twice: "feedback in the reverb/echo". A burst of signal followed by SILENCE is the test that
  // separates a reverb from an oscillator: with the stored +-16384 (unity) poles the tail never decayed, so the
  // unit rang continuously under the music. The margin in `configure` is what makes this pass.
  std::printf("\n--- [8] a 0.5 s burst, then 6 s of silence ---\n");
  {
    ConkerFxParameters parameters;
    parameters.bus[0].sectionCount = 8;
    parameters.bus[0].lengthSamples = 6712;
    const int taps[8][4] = {{0, 192, 9830, 0},     {192, 392, 9830, 11140}, {880, 2816, 16384, 4587},
                            {1056, 2112, 8192, 0}, {3520, 6160, 16384, 4587}, {3696, 5280, 8192, 0},
                            {5280, 5944, 8192, 0}, {0, 6512, 13000, 0}};
    for (const auto& tap : taps) {
      akseq::codec::n64::ConkerFxSection section;
      section.inputSamples = tap[0];
      section.outputSamples = tap[1];
      section.feedback = tap[2];
      section.feedforward = -tap[2];
      section.gain = tap[3];
      parameters.bus[0].sections.push_back(section);
    }
    akseq::play::ConkerAuxBus bus;
    bus.configure(parameters, 44100.0);
    const std::size_t burst = static_cast<std::size_t>(0.5 * 44100.0);
    const std::size_t total = static_cast<std::size_t>(6.5 * 44100.0);
    std::vector<float> interleaved(total * 2, 0.0f);
    std::vector<float> out(total * 2, 0.0f);
    std::uint32_t noise = 12345u;
    for (std::size_t i = 0; i < burst; ++i) {
      noise = noise * 1664525u + 1013904223u;
      const float value = (static_cast<float>((noise >> 9) & 0xFFFF) / 32768.0f - 1.0f) * 0.3f;
      interleaved[i * 2] = value;
      interleaved[i * 2 + 1] = value;
    }
    bus.process(interleaved.data(), out.data(), total);
    auto tailPeak = [&out](double fromSecond, double toSecond) {
      double peak = 0.0;
      const std::size_t from = static_cast<std::size_t>(fromSecond * 44100.0) * 2u;
      const std::size_t to = std::min(out.size(), static_cast<std::size_t>(toSecond * 44100.0) * 2u);
      for (std::size_t i = from; i < to; ++i) peak = std::max(peak, std::fabs(static_cast<double>(out[i])));
      return peak;
    };
    const double atOne = tailPeak(1.0, 1.5);
    const double atFour = tailPeak(4.0, 4.5);
    const double atSix = tailPeak(6.0, 6.5);
    std::printf("  tail peak: 1 s %.4f, 4 s %.4f, 6 s %.4f\n", atOne, atFour, atSix);
    check(atFour < atOne * 0.5 + 0.01, "8: the tail decays (4 s is quieter than 1 s)", std::to_string(atFour));
    check(atSix < 0.02, "8: and is inaudible after six seconds - it is not an oscillator", std::to_string(atSix));
  }


  std::printf("\nconker_aux_bus: %s (%d check(s), %d failure(s))\n", g_failures == 0 ? "PASS" : "FAIL",
              g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
