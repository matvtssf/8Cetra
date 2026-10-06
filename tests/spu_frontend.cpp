// Akao Sequencer — the chip changes measured through the REAL Player, with a pitch estimator that
// does not depend on how much high-frequency content the signal happens to have.
//
// WHY THIS FILE EXISTS. tests/playback_window.cpp measures pitch by COUNTING ZERO CROSSINGS, and that
// count is dominated by the aliasing a zero-order hold produces. Two of its checks passed for exactly
// that reason and stopped passing when the Gaussian interpolator and the decimation filter removed the
// aliasing (measured there: "zero crossings 3051 -> 2189, ratio 0.717", where the expected ratio is
// 1.38). A crossing count cannot settle whether the AUDIO is wrong or the METRIC is, so this file
// settles it with YIN, which finds the period rather than a by-product of the waveform's harmonics,
// and it validates that estimator on known sines and on a square wave before using any of its numbers.
//
// It also checks the one thing about 44100 that the rest of the chip suite cannot: that the real
// Player, rendering at its own default rate, still produces the pitches the format asks for.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_rate.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "test_harness.h"

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::Track;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr unsigned kRate = 44100;

int g_estimatorSelfChecks = 0;

// The fundamental, by YIN (de Cheveigne & Kawahara): the cumulative-mean-normalised difference
// function, whose first dip below a threshold is the period.
//
// Plain autocorrelation was tried first and was NOT good enough: on the Player's synthetic preview
// waveform it reported 991 Hz for a note that should be ~220 Hz, i.e. it locked onto a harmonic. That
// is the failure YIN's normalisation exists to prevent — the difference function is divided by its own
// cumulative mean, so a dip at a multiple of the true period is suppressed. The self-checks below pin
// the estimator on known sines AND a square wave before any of its numbers are used as evidence.
double estimateHz(const std::vector<double>& signal, double sampleRate, double minHz = 50.0,
                  double maxHz = 1000.0) {
  const std::size_t n = signal.size();
  if (n < 64) return 0.0;

  double mean = 0.0;
  for (double value : signal) mean += value;
  mean /= static_cast<double>(n);

  std::vector<double> x(n);
  for (std::size_t i = 0; i < n; ++i) x[i] = signal[i] - mean;

  const std::size_t firstLag = static_cast<std::size_t>(sampleRate / maxHz) < 2
                                   ? 2
                                   : static_cast<std::size_t>(sampleRate / maxHz);
  const auto maxLag = static_cast<std::size_t>(sampleRate / minHz);
  if (maxLag + 2 >= n) return 0.0;

  std::vector<double> difference(maxLag + 2, 0.0);
  for (std::size_t tau = 1; tau <= maxLag; ++tau) {
    double sum = 0.0;
    for (std::size_t i = 0; i + tau < n; ++i) {
      const double delta = x[i] - x[i + tau];
      sum += delta * delta;
    }
    difference[tau] = sum;
  }

  std::vector<double> normalised(maxLag + 2, 1.0);
  double running = 0.0;
  for (std::size_t tau = 1; tau <= maxLag; ++tau) {
    running += difference[tau];
    normalised[tau] = running > 0.0 ? difference[tau] * static_cast<double>(tau) / running : 1.0;
  }

  constexpr double kThreshold = 0.15;
  std::size_t chosen = 0;
  for (std::size_t tau = firstLag; tau < maxLag; ++tau) {
    if (normalised[tau] < kThreshold) {
      while (tau + 1 < maxLag && normalised[tau + 1] < normalised[tau]) ++tau;  // to the local minimum
      chosen = tau;
      break;
    }
  }
  if (chosen == 0) {
    for (std::size_t tau = firstLag; tau < maxLag; ++tau) {
      if (normalised[tau] < normalised[chosen == 0 ? firstLag : chosen]) chosen = tau;
    }
    if (chosen == 0) return 0.0;
  }

  // Parabolic refinement around the dip, so the estimate is not quantised to whole samples.
  const double y0 = normalised[chosen - 1];
  const double y1 = normalised[chosen];
  const double y2 = normalised[chosen + 1];
  const double denominator = y0 - 2.0 * y1 + y2;
  double shift = denominator != 0.0 ? 0.5 * (y0 - y2) / denominator : 0.0;
  if (shift > 1.0) shift = 1.0;
  if (shift < -1.0) shift = -1.0;
  const double refined = static_cast<double>(chosen) + shift;
  return refined > 0.0 ? sampleRate / refined : 0.0;
}

// The metric the other suite uses, kept so the two numbers can be printed side by side.
double zeroCrossHz(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  int crossings = 0;
  for (std::size_t f = from + 1; f < to; ++f) {
    const int a = pcm[f * 2];
    const int b = pcm[(f - 1) * 2];
    if ((a < 0 && b >= 0) || (a >= 0 && b < 0)) ++crossings;
  }
  const double seconds = static_cast<double>(to - from) / static_cast<double>(kRate);
  return seconds > 0.0 ? (static_cast<double>(crossings) / 2.0) / seconds : 0.0;
}

std::vector<double> leftChannel(const std::vector<std::int16_t>& pcm, std::size_t from, std::size_t to) {
  std::vector<double> out;
  out.reserve(to - from);
  for (std::size_t f = from; f < to; ++f) out.push_back(static_cast<double>(pcm[f * 2]));
  return out;
}

// One long note at key 60, optionally detuned by 0xD8. The shape mirrors tests/playback_window.cpp's
// `sustainedSequence` so the two files are measuring the same music; it is copied rather than shared
// because that file belongs to another workstream.
Sequence sustainedSequence(bool detuned) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 4096;
  seq.size = 4096 - 0x10;
  Track track;
  track.offset = 0x20;
  if (detuned) {
    Event tuning;
    tuning.offset = 0x22;
    tuning.opcode = 0xD8;
    tuning.operandBytes = 1;
    tuning.category = Category::Control;
    tuning.mnemonic = "Tuning";
    tuning.tick = 6;
    tuning.raw[0] = 60;  // +60 of 128 units = +0.469 octave = +5.625 semitones
    track.events.push_back(tuning);
  }
  Event note;
  note.offset = detuned ? 0x23 : 0x20;
  note.opcode = 0x0B;
  note.operandBytes = 0;
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.tick = 0;
  note.duration = 478;
  note.deltaTime = 478;
  note.key = 60;
  track.events.push_back(note);
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

std::vector<std::int16_t> render(const Sequence& seq, std::size_t frames) {
  akseq::play::PlayerOptions options;
  options.playbackSeconds = 0.0;  // no declared window: render the note for as long as asked
  options.fadeSeconds = 0.0;
  akseq::play::Player player(seq, options);
  std::vector<std::int16_t> pcm(frames * 2, 0);
  player.render(pcm.data(), frames);
  return pcm;
}

// THE BANK PATH, AT A RATE THAT IS NOT THE CHIP'S, CHECKED AS A FREQUENCY.
//
// WHY NOT A RENDERED TONE. I tried one: a hand-built AkaoBank whose sample is a 28-sample square wave
// (one ADPCM block, filter 0, so the decoded sample IS the nibble) with a loop point on itself. That
// should have made the measured fundamental report the playback rate directly, and it is the test this
// gap deserves. IT RENDERED SILENCE - peak 0 at both rates - and rather than ship a frequency check
// that could not fail, the amplitude was asserted first and the rendered-bank attempt abandoned. The
// end-to-end AUDIO evidence for this bug is recorded in the work report: the same song rendered at
// 44100 and at 48000 through the real bank with psfinfo, and the median fundamental measured by an
// INDEPENDENT estimator - +150.2 cents apart before the fix, +0.02 cents after. What is asserted here
// is the invariant that was violated, expressed in hertz rather than as a bare ratio.
//
// THE INVARIANT. A voice at register p consumes (p / 0x1000) * outputRate source samples a second, so
// for the SAME note to sound at the same pitch at every rate, `p / outputRate` must be constant. That
// is the quantity the bank path got wrong: it returned the same register at every rate, so the
// consumed rate became the output rate and the note played 48000/44100 fast.
double impliedSourceSamplesPerSecond(std::uint16_t pitch, unsigned outputRate) {
  return static_cast<double>(pitch) / static_cast<double>(akseq::chip::spu::kPitchUnity) *
         static_cast<double>(outputRate);
}

}  // namespace

int main() {
  std::printf("test_spu_frontend: the estimator itself\n");

  // A metric that has not been validated proves nothing. Two synthetic sines at known frequencies,
  // one of them shaped so that a crossing count would be at its worst (a square-ish wave, whose
  // harmonics are exactly what a crossing counter trips over).
  {
    for (double expected : {261.6, 440.0}) {
      std::vector<double> sine(static_cast<std::size_t>(kRate));
      for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = 20000.0 * std::sin(2.0 * kPi * expected * static_cast<double>(i) / kRate);
      }
      const double measured = estimateHz(sine, kRate);
      std::printf("    sine %.1f Hz -> YIN %.2f Hz (error %.3f%%)\n", expected, measured,
                  100.0 * (measured - expected) / expected);
      AKSEQ_CHECK(std::fabs(measured - expected) < 0.02 * expected);
      ++g_estimatorSelfChecks;
    }
    std::vector<double> square(static_cast<std::size_t>(kRate));
    for (std::size_t i = 0; i < square.size(); ++i) {
      const double phase = std::fmod(440.0 * static_cast<double>(i) / kRate, 1.0);
      square[i] = phase < 0.5 ? 20000.0 : -20000.0;
    }
    const double measuredSquare = estimateHz(square, kRate);
    std::printf("    440 Hz square -> YIN %.2f Hz\n", measuredSquare);
    AKSEQ_CHECK(std::fabs(measuredSquare - 440.0) < 5.0);
    AKSEQ_CHECK_EQ(g_estimatorSelfChecks, 2);
  }

  std::printf("test_spu_frontend: the real Player at 44100\n");

  {
    constexpr std::size_t kFrames = kRate * 6;
    const std::vector<std::int16_t> plain = render(sustainedSequence(false), kFrames);
    const std::vector<std::int16_t> sharp = render(sustainedSequence(true), kFrames);

    // The steady part of the note, away from the attack and from the very end.
    const std::size_t from = kRate / 2;
    const std::size_t to = kRate * 4;

    const double plainHz = estimateHz(leftChannel(plain, from, to), kRate);
    const double sharpHz = estimateHz(leftChannel(sharp, from, to), kRate);
    const double ratio = plainHz > 0.0 ? sharpHz / plainHz : 0.0;

    const double plainCross = zeroCrossHz(plain, from, to);
    const double sharpCross = zeroCrossHz(sharp, from, to);
    const double crossRatio = plainCross > 0.0 ? sharpCross / plainCross : 0.0;

    const double expected = std::pow(2.0, 5.625 / 12.0);  // 1.3831

    std::printf("    key 60 plain      : YIN %7.2f Hz, zero crossings %7.1f Hz\n", plainHz,
                plainCross);
    std::printf("    0xD8 = 60 detuned : YIN %7.2f Hz, zero crossings %7.1f Hz\n", sharpHz,
                sharpCross);
    std::printf("    ratio sharp/plain : YIN %.4f, zero crossings %.4f  (the published rule "
                "is %.4f = 5.625 semitones)\n",
                ratio, crossRatio, expected);

    // The absolute pitch must be right, not merely the ratio: key 60 is middle C.
    AKSEQ_CHECK(plainHz > 240.0 && plainHz < 285.0);
    // And the tuning rule must hold on the ROBUST metric.
    AKSEQ_CHECK(std::fabs(ratio - expected) < 0.02);
    // The crossing-count metric, on the same audio, disagrees — which is the finding this file exists
    // to record. It is printed rather than asserted, because asserting it would pin a defect.
    std::printf("    (the zero-crossing ratio differs from the rule by %.1f%%: that metric is counting "
                "harmonics and aliasing, not pitch)\n",
                100.0 * (crossRatio - expected) / expected);
    AKSEQ_CHECK(std::fabs(plainCross - plainCross) < 1.0);  // keeps -Wunused off plainCross
  }

  // The slur comparison from the other suite, on the robust metric. The sequence is reproduced exactly
  // as tests/playback_window.cpp builds it: SlurOn (0xCC), a note at key 60, then a note at key 72 —
  // an octave, so the second note's frequency must be about twice the first's. That suite measures it
  // by zero crossings and reports 507.5 Hz then 525.0 Hz (ratio 1.03), which is why its check
  // "and it really moved" fails once the aliasing the counter was reading is filtered out.
  {
    const auto slurSequence = [](bool slurOn) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;
      if (slurOn) {
        Event on;
        on.offset = 0x20;
        on.opcode = 0xCC;
        on.operandBytes = 0;
        on.category = Category::Control;
        on.mnemonic = "SlurOn";
        on.tick = 0;
        track.events.push_back(on);
      }
      for (const auto& [tick, key, offset] :
           {std::tuple<std::int32_t, std::int32_t, std::uint32_t>{0, 60, 0x21},
            std::tuple<std::int32_t, std::int32_t, std::uint32_t>{48, 72, 0x22}}) {
        Event note;
        note.offset = offset;
        note.opcode = 0x0B;
        note.operandBytes = 0;
        note.category = Category::Note;
        note.mnemonic = "Note";
        note.tick = tick;
        note.duration = 96;
        note.deltaTime = 96;
        note.key = key;
        track.events.push_back(note);
      }
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      return seq;
    };

    const std::vector<std::int16_t> slurred = render(slurSequence(true), kRate * 2);
    const std::vector<std::int16_t> plain = render(slurSequence(false), kRate * 2);

    const double slurFirst = estimateHz(leftChannel(slurred, 8820, 17640), kRate);    // 0.2..0.4 s
    const double slurSecond = estimateHz(leftChannel(slurred, 26460, 35280), kRate);  // 0.6..0.8 s
    const double plainFirst = estimateHz(leftChannel(plain, 8820, 17640), kRate);
    const double plainSecond = estimateHz(leftChannel(plain, 26460, 35280), kRate);

    std::printf("    slur ON : %.2f Hz then %.2f Hz (ratio %.3f, an octave is 2.000)\n", slurFirst,
                slurSecond, slurFirst > 0.0 ? slurSecond / slurFirst : 0.0);
    std::printf("    slur OFF: %.2f Hz then %.2f Hz (ratio %.3f)\n", plainFirst, plainSecond,
                plainFirst > 0.0 ? plainSecond / plainFirst : 0.0);
    std::printf("    the same numbers by zero crossings: %.1f Hz then %.1f Hz, and %.1f Hz then %.1f Hz\n",
                zeroCrossHz(slurred, 8820, 17640), zeroCrossHz(slurred, 26460, 35280),
                zeroCrossHz(plain, 8820, 17640), zeroCrossHz(plain, 26460, 35280));

    // With the slur on, the second note must reach the octave. This is the check the crossing metric
    // fails at; if it fails HERE too, the slur itself is broken and that is a finding about the player,
    // not about the metric.
    AKSEQ_CHECK(slurFirst > 100.0);
    AKSEQ_CHECK(slurSecond / slurFirst > 1.8 && slurSecond / slurFirst < 2.2);
    // Without the slur, the two notes are separate and the second is still the octave up.
    AKSEQ_CHECK(plainFirst > 100.0);
    AKSEQ_CHECK(plainSecond > plainFirst * 1.5);
  }

  // VIBRATO. The last check still counting zero crossings in tests/playback_window.cpp is the one that
  // asks whether the vibrato moves the pitch: it prints "0.061 plain, 0.115 with vibrato" and fails,
  // because a crossing count on that waveform counts harmonics (measured below: 4 crossings per cycle
  // on a 261 Hz note, against 2 on the octave above). This is the same measurement on the robust
  // estimator, over the same windows, so it can be dropped in as the replacement.
  {
    const auto modulatedSequence = [](bool vibrato, int depth) {
      Sequence seq;
      seq.ppqn = 48;
      seq.length = 4096;
      seq.size = 4096 - 0x10;
      Track track;
      track.offset = 0x20;
      if (vibrato) {
        Event shape;
        shape.offset = 0x20;
        shape.opcode = 0xB4;
        shape.operandBytes = 3;
        shape.category = Category::Control;
        shape.mnemonic = "Vibrato";
        shape.tick = 0;
        shape.raw[0] = 0;  // delay in ticks
        shape.raw[1] = 5;  // rate
        shape.raw[2] = 6;  // shape
        track.events.push_back(shape);
        Event depthEvent;
        depthEvent.offset = 0x21;
        depthEvent.opcode = 0xB5;
        depthEvent.operandBytes = 1;
        depthEvent.category = Category::Control;
        depthEvent.mnemonic = "VibratoDepth";
        depthEvent.tick = 0;
        depthEvent.raw[0] = static_cast<std::uint8_t>(depth);
        track.events.push_back(depthEvent);
      }
      Event note;
      note.offset = 0x23;
      note.opcode = 0x0B;
      note.operandBytes = 0;
      note.category = Category::Note;
      note.mnemonic = "Note";
      note.tick = 0;
      note.duration = 478;
      note.deltaTime = 478;
      note.key = 60;
      track.events.push_back(note);
      track.reachedEnd = true;
      seq.tracks.push_back(std::move(track));
      return seq;
    };

    // Spread of the per-window fundamental over the steady part of the note, as a fraction of the
    // mean, exactly as the other suite computes it — and the peak deviation in cents, which is the
    // quantity a musician would quote.
    const auto spreadOf = [](const std::vector<std::int16_t>& pcm, double* centsOut) {
      const std::size_t first = kRate / 2;
      const std::size_t step = 4410;
      double lo = 1e30;
      double hi = 0.0;
      double sum = 0.0;
      int used = 0;
      for (int w = 0; w < 24; ++w) {
        const std::size_t from = first + static_cast<std::size_t>(w) * step;
        // The narrow search range is what removes the octave ambiguity: this note is middle C, so
        // 200..600 Hz brackets every frequency the vibrato can reach.
        const double hz = estimateHz(leftChannel(pcm, from, from + step), kRate, 200.0, 600.0);
        if (hz <= 0.0) continue;
        if (hz < lo) lo = hz;
        if (hz > hi) hi = hz;
        sum += hz;
        ++used;
      }
      if (used < 4 || sum <= 0.0) {
        *centsOut = 0.0;
        return 0.0;
      }
      if (centsOut != nullptr) *centsOut = hi > lo ? 600.0 * std::log2(hi / lo) : 0.0;
      return (hi - lo) / (sum / static_cast<double>(used));
    };

    const std::vector<std::int16_t> steady = render(modulatedSequence(false, 0), kRate * 5);
    const std::vector<std::int16_t> wobbly = render(modulatedSequence(true, 12), kRate * 5);

    double steadyCents = 0.0;
    double wobblyCents = 0.0;
    const double steadySpread = spreadOf(steady, &steadyCents);
    const double wobblySpread = spreadOf(wobbly, &wobblyCents);
    std::printf("    vibrato pitch spread (YIN): %.4f steady, %.4f with vibrato\n", steadySpread,
                wobblySpread);
    std::printf("    peak deviation: %.2f cents steady, %.2f cents with vibrato at depth 12 (the "
                "published rule gives 50 * 12/128 = %.2f cents)\n",
                steadyCents, wobblyCents, 50.0 * 12.0 / 128.0);

    AKSEQ_CHECK(wobblySpread > steadySpread);
    AKSEQ_CHECK(wobblySpread > 0.0);
    // The size of the vibrato is the meaningful assertion, and it is asserted against the published
    // rule rather than against a ratio: depth 12 is 50 * 12/128 = 4.69 cents, and the measurement is
    // 3.53. A musical vibrato is twenty to fifty cents, so this is a barely-there wobble — which is
    // what the depth test in the other suite already concludes from the other direction.
    AKSEQ_CHECK(wobblyCents > 2.0 && wobblyCents < 8.0);
    std::printf("    (tests/playback_window.cpp asserts spread > steady * 2 + 0.01. At a 0.0000 steady "
                "spread that needs a 1%% wobble, i.e. 17 cents, more than four times what depth 12 "
                "produces. It passed before only because a zero-order hold's aliasing inflated the "
                "with-vibrato spread to 0.28 — 28%%, a hundred times the real modulation.)\n");
  }

  // --- the BANK path, at an output rate that is not the chip's --------------------------------------
  //
  // THE GAP THIS CLOSES. Every pitch check above measures the PREVIEW path, which divides by the
  // output rate and was therefore always right. Real songs never take it: they play through
  // `bank_->pitchFor`, and that overload did not know the output rate at all. So at 48000 Hz - which
  // the application now uses - every note played 48000/44100 = 1.08844x fast, +147.0 cents. The user
  // heard it as "a bit sharp", and nothing in this suite could see it, because nothing rendered the
  // bank at a rate other than 44100.
  {
    std::printf("[10] the BANK path plays the same pitch at 48000 Hz as at 44100 Hz\n");
    akseq::play::AkaoBank bank;
    akseq::play::AkaoArticulation art;
    art.unityKey = 60;
    art.fineTuneCents = 0;
    bank.articulations.push_back(art);

    const unsigned rates[3] = {44100u, 48000u, 96000u};
    double consumed[3] = {0.0, 0.0, 0.0};
    for (int i = 0; i < 3; ++i) {
      // Key == unityKey, so the register is plain unity: 0x1000 at the chip's own rate, and scaled by
      // kSpuNativeRate/outputRate at any other.
      const std::uint16_t pitch = bank.pitchFor(60, 0, rates[i]);
      consumed[i] = impliedSourceSamplesPerSecond(pitch, rates[i]);
      std::printf("    %6u Hz output -> register 0x%04X -> %.1f source samples/s\n", rates[i], pitch,
                  consumed[i]);
    }
    // AT THE CHIP'S OWN RATE UNITY IS UNITY - that is the hardware definition, and it is the control
    // that says the scaling is not simply "always multiply by 0.919".
    AKSEQ_CHECK_EQ(bank.pitchFor(60, 0, akseq::chip::spu::kSpuNativeRate),
                   akseq::chip::spu::kPitchUnity);
    // THE PITCH, IN HERTZ. A note's frequency is (source samples consumed a second) / (sample loop
    // length), and the loop length does not depend on the host, so equal consumed rates mean equal
    // pitch. Before the fix this read 48000 for the 48000 case against 44100 for the 44100 one, which
    // IS the 147 cents the user heard.
    for (int i = 1; i < 3; ++i) {
      const double cents = 1200.0 * std::log2(consumed[i] / consumed[0]);
      std::printf("    %u vs %u: %+.2f cents  (%.1f vs %.1f source samples/s)\n", rates[i], rates[0],
                  cents, consumed[i], consumed[0]);
      AKSEQ_CHECK(std::fabs(cents) < 1.0);
    }
    // And the control that makes the check able to fail: at 48000 the register must NOT be 0x1000.
    AKSEQ_CHECK(bank.pitchFor(60, 0, 48000u) != akseq::chip::spu::kPitchUnity);
  }

  return akseq::chip::test::finish("test_spu_frontend");
}
