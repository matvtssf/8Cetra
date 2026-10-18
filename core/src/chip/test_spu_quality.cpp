// Akao Sequencer — does the High render quality actually improve anything, and by how much?
//
// THE QUESTION THIS FILE ANSWERS IS THE USER'S OWN: *"I've been hearing a lot of aliasing in the
// higher notes since the app's conception and am wondering if the high setting does anything... I was
// hoping it could use the best interpolation."*
//
// "It sounds better" is not a measurement. What is measured here is the interpolation's DISTORTION
// against an analytic signal, so the expected value is known exactly and no reference recording or
// golden file is involved.
//
// THE FIXTURE IS PERIODIC IN ONE BLOCK (28 samples), on purpose. A voice decodes blocks end to end, so
// a fixture that represents a single block is only self-consistent if the signal repeats every 28
// samples: then the value at position p is the value at p mod 28, and the same 28 samples describe
// every block the voice will ever play. All test frequencies are therefore m/28 cycles per sample,
// which is also why the numbers below are exact rather than approximate.
//
// Measured, in this order:
//   1. the kernel tables' own invariants (unity DC gain per phase, symmetry);
//   2. distortion at unity pitch, against the analytic signal — the headline figure;
//   3. the worst position in a block, so a boundary bug cannot hide in an average;
//   4. distortion at 2x pitch, on content the anti-alias filter is meant to keep;
//   5. THE FOLD: a bright tone played at 2.5x lands above Nyquist and folds into the band, which is
//      the aliasing the user described; its level is compared between the two paths;
//   6. the Faithful path is pinned to the hardware Gaussian, which protects every pinned render.
//
// The sine used by the analytic signals is the C library's, because the TEST may be precise by any
// means; the production tables use their own polynomial so the coefficients are platform-independent
// (spu_sinc.h says why).

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "akseq/chip/spu_gauss.h"
#include "akseq/chip/spu_pitch.h"
#include "akseq/chip/spu_sinc.h"
#include "akseq/chip/spu_voice.h"

namespace {

int checksRun = 0;
int checksFailed = 0;

void check(bool condition, const char* what) {
  ++checksRun;
  if (!condition) {
    ++checksFailed;
    std::printf("  FAIL: %s\n", what);
  }
}

constexpr double kPi = 3.14159265358979323846;

// A component at `cycles` per source sample, phase-shifted so the sum has no huge peak.
[[nodiscard]] double tone(double cycles, double amplitude, double position, double phase = 0.0) noexcept {
  return amplitude * std::sin(2.0 * kPi * (cycles * position + phase));
}

// THE 1x TEST SIGNAL: three components inside the source band, the highest at 10/28 = 0.357 cycles per
// sample (72% of Nyquist), which is a bright instrument rather than a pathological one. Every
// component is periodic in 28 samples, so one block describes the signal for ever.
[[nodiscard]] double analyticSample(double position) noexcept {
  return tone(2.0 / 28.0, 9000.0, position) + tone(5.0 / 28.0, 4000.0, position, 0.2) +
         tone(10.0 / 28.0, 2000.0, position, 0.4);
}

// THE 2x SIGNAL: band-limited so it lives inside the passband the anti-alias kernel keeps at pitch 2
// (cutoff at Nyquist/2 = 0.25 cycles/sample, with the transition band above ~0.15).
[[nodiscard]] double analyticHighNoteSample(double position) noexcept {
  return tone(1.0 / 28.0, 9000.0, position) + tone(2.0 / 28.0, 4000.0, position, 0.2) +
         tone(3.0 / 28.0, 2000.0, position, 0.4);
}

// Fill a voice's wide reconstruction window from `source`. `prior24_`/`ahead24_` are the fields the
// sinc path reads; filling them is the whole fixture, and no ADPCM decode is involved because the
// interpolators are what is under test.
template <typename Source>
void fillVoiceWindowWith(akseq::chip::spu::Voice& voice, Source source) noexcept {
  for (unsigned i = 0; i < akseq::chip::spu::kSincHalfTaps; ++i) {
    voice.prior24_[i] = static_cast<std::int16_t>(
        std::lround(source(static_cast<double>(static_cast<int>(i) - 24))));
  }
  for (unsigned i = 0; i < akseq::chip::spu::kSamplesPerBlock; ++i) {
    voice.block.samples[i] = static_cast<std::int16_t>(std::lround(source(static_cast<double>(i))));
  }
  for (unsigned i = 0; i < akseq::chip::spu::kSincHalfTaps; ++i) {
    voice.ahead24_[i] = static_cast<std::int16_t>(std::lround(
        source(static_cast<double>(static_cast<int>(akseq::chip::spu::kSamplesPerBlock) +
                                   static_cast<int>(i)))));
  }
  voice.hasAhead = true;
  voice.hasSamples = true;
  voice.on = true;
  voice.sampleIndex = 0;
}

struct ErrorReport {
  double rms = 0.0;       // RMS of (interpolated - analytic), in counts
  double signalRms = 0.0; // RMS of the analytic signal over the same positions, in counts
  [[nodiscard]] double db() const {
    return signalRms > 0.0 ? 20.0 * std::log10(std::max(rms, 1.0e-12) / signalRms) : -120.0;
  }
};

// The interpolation error over the whole block at `kPhases` fractional positions per sample, so a
// defect at a block edge cannot hide behind an average of the middle.
template <typename Source>
[[nodiscard]] ErrorReport measureError(akseq::chip::spu::Voice& voice, Source source, bool sinc) noexcept {
  constexpr int kPhases = 64;
  double sumError = 0.0;
  double sumSignal = 0.0;
  int count = 0;
  for (unsigned index = 0; index < akseq::chip::spu::kSamplesPerBlock; ++index) {
    for (int phase = 0; phase < kPhases; ++phase) {
      voice.sampleIndex = index;
      voice.pitchCounter.counter =
          (static_cast<std::uint64_t>(index) << 12) |
          (static_cast<std::uint64_t>(phase) * 4096ULL / static_cast<std::uint64_t>(kPhases));
      const double t = static_cast<double>(index) + static_cast<double>(phase) / kPhases;
      const double want = source(t);
      const double got = static_cast<double>(sinc ? voice.interpolatedSinc() : voice.interpolated());
      sumError += (got - want) * (got - want);
      sumSignal += want * want;
      ++count;
    }
  }
  ErrorReport report;
  report.rms = std::sqrt(sumError / static_cast<double>(count));
  report.signalRms = std::sqrt(sumSignal / static_cast<double>(count));
  return report;
}

// The worst single position, so a boundary defect (a window that is too short at a block's first or
// last sample) cannot hide inside an RMS.
template <typename Source>
[[nodiscard]] double worstPositionError(akseq::chip::spu::Voice& voice, Source source, bool sinc) noexcept {
  constexpr int kPhases = 32;
  double worst = 0.0;
  for (unsigned index = 0; index < akseq::chip::spu::kSamplesPerBlock; ++index) {
    for (int phase = 0; phase < kPhases; ++phase) {
      voice.sampleIndex = index;
      voice.pitchCounter.counter =
          (static_cast<std::uint64_t>(index) << 12) |
          (static_cast<std::uint64_t>(phase) * 4096ULL / static_cast<std::uint64_t>(kPhases));
      const double t = static_cast<double>(index) + static_cast<double>(phase) / kPhases;
      const double want = source(t);
      const double got = static_cast<double>(sinc ? voice.interpolatedSinc() : voice.interpolated());
      worst = std::max(worst, std::fabs(got - want));
    }
  }
  return worst;
}

// One Goertzel bin: the magnitude of a single frequency in a block of samples. Enough for "is there
// energy at the frequency the fold lands on, and how much".
[[nodiscard]] double goertzelMagnitude(const std::vector<double>& samples, double cyclesPerSample) noexcept {
  const double omega = 2.0 * kPi * cyclesPerSample;
  const double coeff = 2.0 * std::cos(omega);
  double s1 = 0.0;
  double s2 = 0.0;
  for (const double sample : samples) {
    const double s0 = sample + coeff * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  const double real = s1 - s2 * std::cos(omega);
  const double imag = s2 * std::sin(omega);
  return std::sqrt(real * real + imag * imag) / static_cast<double>(samples.size());
}

}  // namespace

int main() {
  using namespace akseq::chip::spu;

  std::printf("spu quality: the High render path against the hardware Gaussian\n");

  // ---- 1. the kernel tables themselves ----------------------------------------------------
  // A polyphase kernel is only usable if every phase has unity DC gain (a residual would make a
  // sustained tone wobble at the interpolator's phase rate) and if phase 0 is symmetric (linear phase,
  // no phase distortion). Checked for every band, because each is built with a different stretch.
  {
    bool allUnity = true;
    bool allSymmetric = true;
    for (unsigned band = 0; band < kSincBands; ++band) {
      const SincTable<kSincPhases, kSincTaps, kSincHalfTaps>& table = sincBank().bands[band];
      for (unsigned phase = 0; phase < kSincPhases; ++phase) {
        std::int64_t sum = 0;
        for (unsigned tap = 0; tap < kSincTaps; ++tap) sum += table.rows[phase][tap];
        if (sum != kSincScale) allUnity = false;
      }
      for (unsigned tap = 0; tap < kSincHalfTaps; ++tap) {
        if (table.rows[0][tap] != table.rows[0][kSincTaps - 1 - tap]) allSymmetric = false;
      }
    }
    check(allUnity, "every phase of every sinc band has exactly unity DC gain");
    check(allSymmetric, "phase 0 of every band is symmetric about its centre tap");
    std::printf("  kernel: %u bands x %u phases x %u taps, unity DC gain exact\n", kSincBands, kSincPhases,
                kSincTaps);
  }

  // ---- 2. distortion at unity pitch -------------------------------------------------------
  {
    Voice gaussVoice;
    fillVoiceWindowWith(gaussVoice, &analyticSample);
    Voice sincVoice;
    fillVoiceWindowWith(sincVoice, &analyticSample);

    const ErrorReport gauss = measureError(gaussVoice, &analyticSample, /*sinc=*/false);
    const ErrorReport sinc = measureError(sincVoice, &analyticSample, /*sinc=*/true);
    const double improvementDb = gauss.db() - sinc.db();
    std::printf("  at unity pitch: gaussian %.1f counts (%.1f dB), sinc %.3f counts (%.1f dB)\n",
                gauss.rms, gauss.db(), sinc.rms, sinc.db());
    std::printf("  improvement: %.1f dB\n", improvementDb);
    check(gauss.rms > 10.0, "the hardware gaussian has a real, measurable interpolation error");
    check(sinc.rms < 2.0, "the sinc interpolator reconstructs the analytic signal to under two counts RMS");
    check(improvementDb > 20.0, "the sinc interpolator is at least 20 dB more accurate than the gaussian");

    const double gaussWorst = worstPositionError(gaussVoice, &analyticSample, /*sinc=*/false);
    const double sincWorst = worstPositionError(sincVoice, &analyticSample, /*sinc=*/true);
    std::printf("  worst single position: gaussian %.1f counts, sinc %.3f counts\n", gaussWorst, sincWorst);
    check(sincWorst < 4.0, "no position in the block, edges included, exceeds four counts of error");
  }

  // ---- 3. distortion at 2x pitch, inside the anti-alias passband ---------------------------
  {
    Voice gaussVoice;
    fillVoiceWindowWith(gaussVoice, &analyticHighNoteSample);
    gaussVoice.lastStep_ = 0x2000;
    Voice sincVoice;
    fillVoiceWindowWith(sincVoice, &analyticHighNoteSample);
    sincVoice.lastStep_ = 0x2000;

    // Sample only where the voice would read at exactly 2 source samples per output sample.
    constexpr int kPositions = 4096;
    double gaussError = 0.0;
    double sincError = 0.0;
    double signalEnergy = 0.0;
    for (int i = 0; i < kPositions; ++i) {
      const double sourcePosition = static_cast<double>(i) * 2.0;
      const double want = analyticHighNoteSample(sourcePosition);
      const unsigned index = static_cast<unsigned>(sourcePosition) % kSamplesPerBlock;
      const unsigned fraction =
          static_cast<unsigned>((sourcePosition - std::floor(sourcePosition)) * 4096.0) & 0xFFFu;
      gaussVoice.sampleIndex = index;
      gaussVoice.pitchCounter.counter = (static_cast<std::uint64_t>(index) << 12) | fraction;
      sincVoice.sampleIndex = index;
      sincVoice.pitchCounter.counter = (static_cast<std::uint64_t>(index) << 12) | fraction;
      const double gaussValue = static_cast<double>(gaussVoice.interpolated());
      const double sincValue = static_cast<double>(sincVoice.interpolatedSinc());
      gaussError += (gaussValue - want) * (gaussValue - want);
      sincError += (sincValue - want) * (sincValue - want);
      signalEnergy += want * want;
    }
    const double gaussDb = 10.0 * std::log10(gaussError / std::max(signalEnergy, 1.0e-9));
    const double sincDb = 10.0 * std::log10(sincError / std::max(signalEnergy, 1.0e-9));
    std::printf("  at 2x pitch: gaussian %.1f dB, sinc %.1f dB (%.1f dB better)\n", gaussDb, sincDb,
                gaussDb - sincDb);
    check(gaussDb > -30.0, "at 2x pitch the gaussian's error is a real part of what is heard");
    check(gaussDb - sincDb > 20.0, "at 2x pitch the sinc path is at least 20 dB cleaner than the gaussian");
  }

  // ---- 4. THE FOLD THE USER HEARS, AND ITS SUPPRESSION ------------------------------------
  //
  // The aliasing mechanism itself, not a proxy for it. A source tone at 9/28 = 0.321 cycles/sample
  // (14.2 kHz at 44.1 kHz - an ordinary bright sample) played at pitch 2.5 comes out at 0.80
  // cycles/output-sample, above Nyquist, and folds to 0.20 - a 9.6 kHz whistle that is not in the
  // music. Nothing downstream can remove it; the fold has to be prevented by low-passing the SOURCE
  // before it is read faster, which is what the band's stretched kernel does.
  {
    constexpr double kToneCycles = 9.0 / 28.0;
    constexpr std::uint16_t kPitch = 0x2800;  // 2.5x: fractional, so interpolation is exercised
    constexpr unsigned kPositions = 4096;
    const double played = kToneCycles * (static_cast<double>(kPitch) / 4096.0);
    double aliasCycles = played;
    while (aliasCycles > 0.5) aliasCycles = 1.0 - aliasCycles;

    auto fillTone = [](akseq::chip::spu::Voice& voice) {
      constexpr double kTone = 9.0 / 28.0;
      for (unsigned i = 0; i < akseq::chip::spu::kSincHalfTaps; ++i) {
        voice.prior24_[i] = static_cast<std::int16_t>(std::lround(
            12000.0 * std::sin(2.0 * kPi * kTone * static_cast<double>(static_cast<int>(i) - 24))));
      }
      for (unsigned i = 0; i < akseq::chip::spu::kSamplesPerBlock; ++i) {
        voice.block.samples[i] = static_cast<std::int16_t>(
            std::lround(12000.0 * std::sin(2.0 * kPi * kTone * static_cast<double>(i))));
      }
      for (unsigned i = 0; i < akseq::chip::spu::kSincHalfTaps; ++i) {
        voice.ahead24_[i] = static_cast<std::int16_t>(std::lround(
            12000.0 * std::sin(2.0 * kPi * kTone *
                               static_cast<double>(static_cast<int>(kSamplesPerBlock) + static_cast<int>(i)))));
      }
      voice.hasAhead = true;
      voice.hasSamples = true;
      voice.on = true;
    };

    auto foldedLevel = [&](bool sinc) {
      Voice voice;
      fillTone(voice);
      voice.pitch = kPitch;
      voice.lastStep_ = kPitch;  // the band the render loop would have set
      std::vector<double> output;
      output.reserve(kPositions);
      for (unsigned n = 0; n < kPositions; ++n) {
        const double sourcePosition = static_cast<double>(n) * (static_cast<double>(kPitch) / 4096.0);
        const unsigned index = static_cast<unsigned>(sourcePosition) % kSamplesPerBlock;
        const unsigned fraction =
            static_cast<unsigned>((sourcePosition - std::floor(sourcePosition)) * 4096.0) & 0xFFFu;
        voice.sampleIndex = index;
        voice.pitchCounter.counter = (static_cast<std::uint64_t>(index) << 12) | fraction;
        output.push_back(static_cast<double>(sinc ? voice.interpolatedSinc() : voice.interpolated()));
      }
      return goertzelMagnitude(output, aliasCycles);
    };

    const double gaussFold = foldedLevel(false);
    const double sincFold = foldedLevel(true);
    const double reductionDb = 20.0 * std::log10(std::max(gaussFold, 1.0e-9) / std::max(sincFold, 1.0e-9));
    std::printf("  pitch 2.5, source %.3f cycles (%.1f kHz at 44.1k), folded bin at %.3f cycles/output\n",
                kToneCycles, kToneCycles * 44.1, aliasCycles);
    std::printf("    gaussian fold %.1f counts, sinc fold %.2f counts (%.1f dB lower)\n", gaussFold, sincFold,
                reductionDb);
    check(gaussFold > 20.0, "the hardware gaussian folds a bright high note into the audible band");
    check(reductionDb > 12.0, "the anti-aliased High path suppresses that fold by at least 12 dB");
  }

  // ---- 5. THE LOOKAHEAD: the voice decodes one block ahead, correctly -----------------------
  //
  // The sinc kernel needs the samples AFTER the read position, so `decodeCurrentBlock(..., true)`
  // decodes the next block early — with a COPY of the filter history, so the voice's own state is
  // untouched. This checks that against an independent decode: the ahead samples must be exactly what
  // the next block decodes to, and the retained history must be the previous block's tail. A wrong
  // lookahead would not crash; it would crackle at every block boundary, which is exactly the kind of
  // defect a measurement catches and a listening test attributes to the wrong thing.
  {
    Ram ram;
    // Arbitrary but deterministic bytes: the decoder is a pure function of them, and this test is
    // about the lookahead copying the right data, not about audio quality. BYTE 1 IS THE FLAG BYTE,
    // and it is cleared on every block so the lookahead follows the linear next-block path: with the
    // loop-end bit set the hardware (and the lookahead) jumps to the repeat address instead, which is
    // correct behaviour but not what this check is about.
    for (std::uint32_t block = 0; block < 4; ++block) {
      std::array<std::uint8_t, kBlockBytes> bytes{};
      for (unsigned i = 0; i < kBlockBytes; ++i) {
        bytes[i] = static_cast<std::uint8_t>((block * 37u + i * 11u) & 0xFFu);
      }
      bytes[1] = 0x00;  // no loop end, no repeat, no loop start
      ram.writeFileBlock(block, bytes.data());
    }

    // Independent decode of blocks 0 and 1, the way the hardware would: block 1 starts from the
    // history block 0 left behind.
    History history{};
    Block block0{};
    Block block1{};
    {
      std::array<std::uint8_t, kBlockBytes> bytes{};
      for (unsigned i = 0; i < kBlockBytes; ++i) bytes[i] = ram.read(i);
      decodeBlock(bytes.data(), block0, history);
      for (unsigned i = 0; i < kBlockBytes; ++i) bytes[i] = ram.read(kBlockBytes + i);
      decodeBlock(bytes.data(), block1, history);
    }

    Voice voice;
    voice.startBlock = 0;
    voice.on = true;
    voice.decodeCurrentBlock(ram, /*withLookahead=*/true);

    bool blockMatches = true;
    for (unsigned i = 0; i < kSamplesPerBlock; ++i) {
      if (voice.block.samples[i] != block0.samples[i]) blockMatches = false;
    }
    bool aheadMatches = true;
    for (unsigned i = 0; i < kSincHalfTaps; ++i) {
      if (voice.ahead24_[i] != block1.samples[i]) aheadMatches = false;
    }
    bool priorIsSilence = true;
    for (unsigned i = 0; i < kSincHalfTaps; ++i) {
      if (voice.prior24_[i] != 0) priorIsSilence = false;
    }
    check(blockMatches, "a sinc voice decodes its current block exactly as the hardware does");
    check(aheadMatches, "the lookahead decodes the NEXT block's first samples exactly");
    check(priorIsSilence, "before the first block the wide history is silent, as the kernel needs");

    // Cross into the next block the way the render loop does, and check the retained history is the
    // block that was just left.
    voice.sampleIndex = kSamplesPerBlock - 1;
    voice.advanceTick(ram, kPitchUnity, 1, Interpolation::Sinc);
    bool priorIsPreviousTail = true;
    for (unsigned i = 0; i < kSincHalfTaps; ++i) {
      const std::size_t from = kSamplesPerBlock - kSincHalfTaps + i;
      if (voice.prior24_[i] != block0.samples[from]) priorIsPreviousTail = false;
    }
    check(priorIsPreviousTail, "crossing a block retains the previous block's tail for the wide window");
  }

  // ---- 6. the cost of the High path --------------------------------------------------------
  //
  // A quality setting that cannot keep up with real time is not a quality setting. The benchmark is
  // the worst case the chip can present: all 24 voices audible and moving, one second of 48 kHz audio
  // rendered through the same `render()` entry point the Player uses, at the same oversampling factor
  // the Player selects for each mode (2x faithful, 4x high). The figure printed is audio-seconds per
  // wall-second, i.e. the headroom multiplier; anything above 1 means the render keeps up.
  {
    auto benchmark = [](Interpolation mode, unsigned oversample) {
      ChipState state;
      state.outputRate = 48000;
      state.oversample = oversample;
      state.interpolation = mode;
      state.setMainVolume(0x3FFF, 0x3FFF);
      // One self-looping block (loop-end + repeat to itself) gives the decoder a block to fetch for
      // ever, so the measurement includes the decode the real path performs.
      std::array<std::uint8_t, kBlockBytes> bytes{};
      for (unsigned i = 0; i < kBlockBytes; ++i) bytes[i] = static_cast<std::uint8_t>((i * 29u + 7u) & 0xFFu);
      bytes[0] = 0x1C;  // shift 12, filter 1: a decoded signal with real movement
      bytes[1] = 0x03;  // loop end + repeat
      state.ram.writeFileBlock(0, bytes.data());
      for (std::size_t v = 0; v < kVoiceCount; ++v) {
        Voice& voice = state.voices[v];
        voice.startBlock = 0;
        voice.loop.repeatAddress = 0;
        voice.pitch = static_cast<std::uint16_t>(0x1000 + v * 0x80);  // spread across ~2 octaves
        voice.setVolume(0x3FFF, 0x3FFF);
        voice.keyOn(state.ram);
        // A slow attack and a sustain at full level: the benchmark is about the render cost, so the
        // voices must stay audible for the whole second. Built field by field because an aggregate
        // initialiser would be a narrowing conversion for the boolean flags.
        EnvelopeRegister envelope;
        envelope.attackShift = 12;  // slowest attack
        envelope.attackStep = 3;
        envelope.decayShift = 0;
        envelope.sustainLevel = 15;  // hold at the top
        envelope.sustainShift = 0;
        envelope.sustainStep = 3;
        envelope.releaseShift = 0;
        voice.configure(envelope);
      }
      constexpr std::size_t kFrames = 48000;  // one second
      std::vector<std::int16_t> out(kFrames * 2, 0);
      const auto started = std::chrono::steady_clock::now();
      render(state, out.data(), kFrames);
      const auto finished = std::chrono::steady_clock::now();
      return std::chrono::duration<double>(finished - started).count();
    };

    // One warm-up pass each, so the sinc tables are built before either measurement (they are a
    // function-local static, and paying for them inside the timed region would misattribute the cost).
    (void)benchmark(Interpolation::Sinc, 4);
    const double faithfulSeconds = benchmark(Interpolation::Hardware, 2);
    const double highSeconds = benchmark(Interpolation::Sinc, 4);
    const double ratio = highSeconds / std::max(faithfulSeconds, 1.0e-9);
    std::printf("  24 voices, 1 s of 48 kHz audio: faithful %.1f ms, high %.1f ms (%.1fx)\n",
                faithfulSeconds * 1000.0, highSeconds * 1000.0, ratio);
    std::printf("  real-time headroom: faithful %.0fx, high %.0fx\n", 1.0 / faithfulSeconds,
                1.0 / highSeconds);
    check(highSeconds < 1.0, "one second of 24-voice High audio renders in well under a second");
    check(ratio < 10.0, "the High path costs less than ten times the faithful one");
  }

  // ---- 7. the faithful path is untouched ---------------------------------------------------
  // The Gaussian is the default render. This pins it: if a future edit routes the default through the
  // sinc kernel, every pinned render in the suite would change, and this check names the cause at the
  // source instead.
  {
    Voice voice;
    fillVoiceWindowWith(voice, &analyticSample);
    voice.sampleIndex = 5;
    voice.pitchCounter.counter = (5ULL << 12) | 1234ULL;
    const std::int32_t gauss = voice.interpolated();
    const std::int32_t expected =
        gaussInterpolate(voice.block.samples[2], voice.block.samples[3], voice.block.samples[4],
                         voice.block.samples[5],
                         static_cast<std::uint32_t>((voice.pitchCounter.counter >> 4) & 0xFFULL));
    check(gauss == expected, "the default interpolation is still exactly the hardware gaussian");
  }

  std::printf("spu quality: %s (%d checks)\n", checksFailed == 0 ? "PASS" : "FAIL", checksRun);
  return checksFailed == 0 ? 0 : 1;
}
