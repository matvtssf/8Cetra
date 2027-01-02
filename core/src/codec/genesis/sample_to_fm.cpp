#include "akseq/codec/genesis/sample_to_fm.h"

#include "akseq/chip/ym2612_eg.h"
#include "akseq/codec/genesis/fm_bake.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/psx_envelope_law.h"
#include "fm_cycle_fit.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kAnalysisRate = 44100.0;
constexpr double kYmNativeRate = 7670454.0 / 144.0;
constexpr double kPsgClock = 3579545.0;
constexpr int kEnvelopePoints = 24;
constexpr int kFitHarmonics = 16;
constexpr int kNoiseHarmonics = 56;

constexpr std::array<std::uint8_t, 8> kAlgorithmCarrierMask{
    0x08u, 0x08u, 0x08u, 0x08u, 0x0Au, 0x0Eu, 0x0Eu, 0x0Fu};

constexpr std::uint8_t kYmDetune[4][32] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8},
    {1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16},
    {2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22},
};

struct Rng {
  std::uint32_t state = 0x9E3779B9u;

  explicit Rng(std::uint32_t seed = 0x9E3779B9u) : state(seed == 0u ? 1u : seed) {}

  std::uint32_t nextU32() noexcept {
    std::uint32_t x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
  }

  double next01() noexcept { return static_cast<double>(nextU32() & 0xFFFFFFu) / 16777216.0; }
  int range(int lo, int hi) noexcept {
    if (hi <= lo) return lo;
    return lo + static_cast<int>(nextU32() % static_cast<std::uint32_t>(hi - lo + 1));
  }
};

double midiToHz(double midi) noexcept { return 440.0 * std::pow(2.0, (midi - 69.0) / 12.0); }

int keyToFnumBlock(double pitch, std::uint16_t& fnumOut, std::uint8_t& blockOut) noexcept {
  const double hz = midiToHz(pitch);
  const double value = hz * 1048576.0 / kYmNativeRate;
  int block = std::clamp(static_cast<int>(std::floor(pitch / 12.0)) - 1, 0, 7);
  double fnumDouble = value / std::ldexp(1.0, block - 1);
  while (fnumDouble > 2047.0 && block < 7) {
    ++block;
    fnumDouble *= 0.5;
  }
  if (!std::isfinite(fnumDouble)) fnumDouble = 0.0;
  fnumOut = static_cast<std::uint16_t>(std::clamp(std::lround(fnumDouble), 0L, 2047L));
  blockOut = static_cast<std::uint8_t>(block);
  return chip::ym2612::keycode(fnumOut, blockOut);
}

void trimSilence(std::vector<float>& samples) {
  if (samples.empty()) return;
  double peak = 0.0;
  for (float s : samples) peak = std::max(peak, std::abs(static_cast<double>(s)));
  if (peak < 1.0e-7) return;
  const double threshold = std::max(0.001, peak * 0.008);
  std::size_t first = 0;
  while (first < samples.size() && std::abs(static_cast<double>(samples[first])) < threshold) ++first;
  std::size_t last = samples.size();
  while (last > first && std::abs(static_cast<double>(samples[last - 1])) < threshold) --last;
  if (first == samples.size() || last <= first) return;
  const std::size_t keepPre = std::min<std::size_t>(first, 24);
  const std::size_t keepPost = std::min<std::size_t>(samples.size() - last, 192);
  samples = std::vector<float>(samples.begin() + static_cast<std::ptrdiff_t>(first - keepPre),
                               samples.begin() + static_cast<std::ptrdiff_t>(last + keepPost));
}

void removeDc(std::vector<float>& samples) {
  if (samples.empty()) return;
  double mean = 0.0;
  for (float s : samples) mean += static_cast<double>(s);
  mean /= static_cast<double>(samples.size());
  for (float& s : samples) s = static_cast<float>(static_cast<double>(s) - mean);
}

double signalPeak(const std::vector<float>& samples) {
  double peak = 0.0;
  for (float s : samples) peak = std::max(peak, std::abs(static_cast<double>(s)));
  return peak;
}

double signalRms(const std::vector<float>& samples) {
  if (samples.empty()) return 0.0;
  double sum = 0.0;
  for (float s : samples) sum += static_cast<double>(s) * static_cast<double>(s);
  return std::sqrt(sum / static_cast<double>(samples.size()));
}

void normalizeInPlace(std::vector<float>& samples, double targetPeak = 0.92) {
  const double peak = signalPeak(samples);
  if (peak <= 1.0e-9) return;
  const double scale = targetPeak / peak;
  for (float& s : samples) s = static_cast<float>(static_cast<double>(s) * scale);
  return;
}

std::vector<float> resampleToFloat(const std::vector<std::int16_t>& source, double srcRate,
                                   double dstRate, double pitchRatio = 1.0,
                                   std::size_t maxFrames = 0) {
  std::vector<float> out;
  if (source.empty() || srcRate <= 0.0 || dstRate <= 0.0) return out;
  const double step = (srcRate / dstRate) * pitchRatio;
  if (!(step > 0.0)) return out;
  std::size_t frames = static_cast<std::size_t>(
      std::max(0.0, std::floor((static_cast<double>(source.size()) - 1.0) / step)) + 1.0);
  if (maxFrames > 0) frames = std::min(frames, maxFrames);
  out.reserve(frames);
  const double last = static_cast<double>(source.size() - 1);
  for (std::size_t i = 0; i < frames; ++i) {
    const double pos = std::min(last, static_cast<double>(i) * step);
    const std::size_t i0 = static_cast<std::size_t>(pos);
    const std::size_t i1 = std::min(source.size() - 1, i0 + 1);
    const double f = pos - static_cast<double>(i0);
    const double value = static_cast<double>(source[i0]) * (1.0 - f) +
                         static_cast<double>(source[i1]) * f;
    out.push_back(static_cast<float>(value / 32768.0));
  }
  return out;
}

std::vector<float> envelopeOf(const std::vector<float>& samples, int points) {
  std::vector<float> env(static_cast<std::size_t>(std::max(1, points)), 0.0f);
  if (samples.empty()) return env;
  const std::size_t n = samples.size();
  double peak = 0.0;
  for (int e = 0; e < points; ++e) {
    const std::size_t begin = (n * static_cast<std::size_t>(e)) / static_cast<std::size_t>(points);
    const std::size_t end = std::max(begin + 1, (n * static_cast<std::size_t>(e + 1)) /
                                                  static_cast<std::size_t>(points));
    double sum = 0.0;
    std::size_t count = 0;
    for (std::size_t i = begin; i < std::min(end, n); ++i) {
      sum += static_cast<double>(samples[i]) * static_cast<double>(samples[i]);
      ++count;
    }
    const double rms = count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0;
    env[static_cast<std::size_t>(e)] = static_cast<float>(rms);
    peak = std::max(peak, rms);
  }
  if (peak > 1.0e-9) {
    for (float& v : env) v = static_cast<float>(static_cast<double>(v) / peak);
  }
  return env;
}

void evaluateHarmonicBins(const std::vector<float>& samples, std::size_t start,
                          std::size_t length, double f0, double sampleRate, int count,
                          std::vector<double>& amplitudes) {
  amplitudes.assign(static_cast<std::size_t>(std::max(0, count)), 0.0);
  if (samples.empty() || count <= 0 || length < 16) return;
  start = std::min(start, samples.size());
  length = std::min(length, samples.size() - start);
  if (length < 16) return;
  std::vector<double> window(length);
  double windowSum = 0.0;
  for (std::size_t i = 0; i < length; ++i) {
    const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) /
                                          static_cast<double>(length - 1));
    window[i] = w;
    windowSum += w;
  }
  if (windowSum <= 0.0) return;
  for (int k = 1; k <= count; ++k) {
    const double hz = f0 * static_cast<double>(k);
    if (hz >= sampleRate * 0.5) break;
    const double omega = 2.0 * kPi * std::fmod(hz, sampleRate) / sampleRate;
    const double rotCos = std::cos(omega);
    const double rotSin = std::sin(omega);
    double c = 1.0;
    double s = 0.0;
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = 0; i < length; ++i) {
      const double x = static_cast<double>(samples[start + i]) * window[i];
      // e^{-i*omega*i} = c - i*s; advance by the complex rotator each step.
      re += x * c;
      im -= x * s;
      const double nextC = c * rotCos - s * rotSin;
      const double nextS = s * rotCos + c * rotSin;
      c = nextC;
      s = nextS;
    }
    amplitudes[static_cast<std::size_t>(k - 1)] = 2.0 * std::hypot(re, im) / windowSum;
  }
}

double estimatePitchHz(const std::vector<float>& samples, double sampleRate, double* confidenceOut) {
  if (confidenceOut != nullptr) *confidenceOut = 0.0;
  if (samples.size() < 256 || sampleRate <= 0.0) return 0.0;
  std::vector<double> x(samples.begin(), samples.end());
  double mean = std::accumulate(x.begin(), x.end(), 0.0) / static_cast<double>(x.size());
  for (double& v : x) v -= mean;
  std::size_t start = x.size() / 4;
  std::size_t window = std::min<std::size_t>(x.size() - start, 2048);
  if (window < 256) {
    start = 0;
    window = x.size();
  }
  const std::size_t minLag = std::max<std::size_t>(8, static_cast<std::size_t>(sampleRate / 2000.0));
  const std::size_t maxLag = std::min<std::size_t>(window / 2, static_cast<std::size_t>(sampleRate / 45.0));
  if (maxLag <= minLag + 2) return 0.0;
  double energy = 0.0;
  for (std::size_t i = 0; i < window; ++i) energy += x[start + i] * x[start + i];
  if (energy <= 1.0e-12) return 0.0;
  std::vector<double> corr(maxLag + 1, 0.0);
  for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
    double dot = 0.0;
    double e1 = 0.0;
    double e2 = 0.0;
    const std::size_t n = std::min<std::size_t>(window - lag, 4096);
    for (std::size_t i = 0; i < n; ++i) {
      const double a = x[start + i];
      const double b = x[start + i + lag];
      dot += a * b;
      e1 += a * a;
      e2 += b * b;
    }
    corr[lag] = (e1 > 1.0e-12 && e2 > 1.0e-12) ? dot / std::sqrt(e1 * e2) : 0.0;
  }
  double best = -1.0;
  std::size_t bestLag = 0;
  for (std::size_t lag = minLag + 1; lag < maxLag; ++lag) {
    if (corr[lag] >= corr[lag - 1] && corr[lag] > corr[lag + 1] && corr[lag] > best) {
      best = corr[lag];
      bestLag = lag;
    }
  }
  // A periodic signal has maxima at every period multiple.  The first strong
  // maximum is the fundamental; the later ones are octave errors.
  if (bestLag != 0 && best > 0.2) {
    for (std::size_t lag = minLag + 1; lag < bestLag; ++lag) {
      if (corr[lag] >= corr[lag - 1] && corr[lag] > corr[lag + 1] &&
          corr[lag] >= best * 0.92) {
        bestLag = lag;
        best = corr[lag];
        break;
      }
    }
  }
  if (bestLag == 0) {
    best = -1.0;
    for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
      if (corr[lag] > best) {
        best = corr[lag];
        bestLag = lag;
      }
    }
  }
  if (bestLag == 0 || best < 0.1) return 0.0;
  if (bestLag > minLag && bestLag < maxLag) {
    const double y0 = corr[bestLag - 1];
    const double y1 = corr[bestLag];
    const double y2 = corr[bestLag + 1];
    const double denom = y0 - 2.0 * y1 + y2;
    if (std::abs(denom) > 1.0e-9) {
      const double offset = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
      if (confidenceOut != nullptr) *confidenceOut = std::clamp(y1 - 0.25 * (y0 - y2) * offset, 0.0, 1.0);
      return sampleRate / (static_cast<double>(bestLag) + offset);
    }
  }
  if (confidenceOut != nullptr) *confidenceOut = std::clamp(best, 0.0, 1.0);
  return sampleRate / static_cast<double>(bestLag);
}

int midiKeyForHz(double hz) noexcept {
  if (!(hz > 0.0) || !std::isfinite(hz)) return 60;
  return std::clamp(static_cast<int>(std::lround(69.0 + 12.0 * std::log2(hz / 440.0))), 0, 127);
}

// YIN cumulative-mean-normalized-difference fundamental estimator covering
// 45 Hz..4500 Hz.  Used to align fitted FM pitch with a sample's actual
// waveform pitch when its header rootKey/fineTuneCents is octave- or cent-shifted.
double estimateFundamentalHz(const std::vector<float>& samples, double sampleRate,
                             double nominalHz, double* confidenceOut) {
  (void)nominalHz;
  if (confidenceOut != nullptr) *confidenceOut = 0.0;
  if (samples.size() < 64 || sampleRate <= 0.0) return 0.0;

  std::size_t start = samples.size() >= 1024 ? samples.size() / 4 : 0;
  std::size_t window = std::min<std::size_t>(samples.size() - start, 2048);
  if (window < 64) {
    start = 0;
    window = std::min<std::size_t>(samples.size(), 2048);
  }
  const std::size_t minLag =
      std::max<std::size_t>(4, static_cast<std::size_t>(std::floor(sampleRate / 4500.0)));
  const std::size_t maxLag =
      std::min<std::size_t>(window / 2, static_cast<std::size_t>(std::ceil(sampleRate / 45.0)));
  if (maxLag <= minLag + 2) return 0.0;

  std::vector<double> x(window, 0.0);
  double mean = 0.0;
  for (std::size_t i = 0; i < window; ++i) mean += static_cast<double>(samples[start + i]);
  mean /= static_cast<double>(window);
  double energy = 0.0;
  for (std::size_t i = 0; i < window; ++i) {
    const double v = static_cast<double>(samples[start + i]) - mean;
    x[i] = v;
    energy += v * v;
  }
  if (energy <= 1.0e-12) return 0.0;

  std::vector<double> cmndf(maxLag + 1, 1.0);
  double runningSum = 0.0;
  for (std::size_t tau = 1; tau <= maxLag; ++tau) {
    const std::size_t n = std::min<std::size_t>(window - tau, 1024);
    double diff = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
      const double d = x[i] - x[i + tau];
      diff += d * d;
    }
    runningSum += diff;
    cmndf[tau] = runningSum > 1.0e-15 ? (diff * static_cast<double>(tau)) / runningSum : 1.0;
  }

  constexpr double kYinThreshold = 0.15;
  std::size_t bestTau = 0;
  for (std::size_t tau = minLag; tau <= maxLag; ++tau) {
    if (cmndf[tau] < kYinThreshold) {
      while (tau + 1 <= maxLag && cmndf[tau + 1] < cmndf[tau]) ++tau;
      bestTau = tau;
      break;
    }
  }
  if (bestTau == 0) {
    double bestVal = 1.0e9;
    for (std::size_t tau = minLag; tau <= maxLag; ++tau) {
      if (cmndf[tau] < bestVal) {
        bestVal = cmndf[tau];
        bestTau = tau;
      }
    }
  }
  if (bestTau == 0) return 0.0;

  auto refineTau = [&](std::size_t tau) -> double {
    if (tau > minLag && tau < maxLag) {
      const double y0 = cmndf[tau - 1];
      const double y1 = cmndf[tau];
      const double y2 = cmndf[tau + 1];
      const double denom = y0 - 2.0 * y1 + y2;
      if (std::abs(denom) > 1.0e-12) {
        const double offset = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
        return static_cast<double>(tau) + offset;
      }
    }
    return static_cast<double>(tau);
  };

  // Sub-octave guard: avoid locking onto the 2nd harmonic on bright timbres.
  const std::size_t doubleTau = bestTau * 2;
  if (doubleTau + 1 <= maxLag && cmndf[doubleTau] < 0.20) {
    const double fSub = sampleRate / (2.0 * refineTau(bestTau));
    std::vector<double> amps;
    evaluateHarmonicBins(samples, start, window, fSub, sampleRate, 4, amps);
    double maxAmp = 0.0;
    for (double a : amps) maxAmp = std::max(maxAmp, a);
    if (maxAmp > 1.0e-9 && amps.size() >= 1 && amps[0] >= 0.25 * maxAmp) {
      bestTau = doubleTau;
    }
  }

  const double refined = refineTau(bestTau);
  if (!(refined > 0.0)) return 0.0;
  if (confidenceOut != nullptr) {
    *confidenceOut = std::clamp(1.0 - cmndf[bestTau], 0.0, 1.0);
  }
  return sampleRate / refined;
}

struct PreparedSource {
  SampleToFmSource source{};
  int sourceRootKey = 60;
  int fitKey = 60;
  double effectiveF0 = 261.6255653;
  int detectedPitchOffsetCents = 0;
  double sourceUnnormPeak = 0.0;
  double sourceUnnormRms = 0.0;
  double sourceReleaseSeconds = 0.12;
  bool hasExplicitRelease = false;
  std::vector<float> fitTarget;  // 44.1 kHz, trimmed, pitch-matched, peak 0.92
  std::vector<float> rawPitchTarget;
};

PreparedSource prepareSource(const SampleToFmSource& source, const SampleToFmOptions& options) {
  PreparedSource prep;
  prep.source = source;
  if (source.rootKey >= 0 && source.rootKey <= 127) prep.sourceRootKey = source.rootKey;
  else prep.sourceRootKey = 60;
  prep.fitKey = (options.fitKey >= 0 && options.fitKey <= 127) ? options.fitKey : prep.sourceRootKey;
  if (source.pcm.empty() || source.sampleRate == 0) return prep;

  // Unfold looped source PCM up to the analysis cap before resampling so short
  // sustain loops can be analysed across their full audible decay and morph span.
  std::vector<std::int16_t> unfolded;
  const std::vector<std::int16_t>* srcPcm = &source.pcm;
  const std::size_t cap = static_cast<std::size_t>(
      std::max(0.05, options.maxAnalysisSeconds) * kAnalysisRate);
  if (source.looped && source.pcm.size() > 1) {
    const std::size_t loopEnd =
        (source.loopEnd > source.loopStart && source.loopEnd <= source.pcm.size())
            ? static_cast<std::size_t>(source.loopEnd)
            : source.pcm.size();
    const std::size_t loopStart = std::min<std::size_t>(source.loopStart, loopEnd - 1);
    const std::size_t loopLen = loopEnd - loopStart;
    const double maxPitchUp = std::pow(2.0, 24.0 / 12.0);
    const std::size_t neededSrc = std::min<std::size_t>(
        static_cast<std::size_t>(std::ceil((std::max(0.25, options.maxAnalysisSeconds) + 0.25) *
                                           static_cast<double>(source.sampleRate) * maxPitchUp)),
        static_cast<std::size_t>(source.sampleRate) * 4u);
    if (loopLen >= 2 && source.pcm.size() < neededSrc) {
      unfolded.reserve(neededSrc);
      unfolded.insert(unfolded.end(), source.pcm.begin(),
                      source.pcm.begin() + static_cast<std::ptrdiff_t>(loopEnd));
      while (unfolded.size() < neededSrc) {
        const std::size_t take = std::min(loopLen, neededSrc - unfolded.size());
        unfolded.insert(unfolded.end(),
                        source.pcm.begin() + static_cast<std::ptrdiff_t>(loopStart),
                        source.pcm.begin() + static_cast<std::ptrdiff_t>(loopStart + take));
      }
      srcPcm = &unfolded;
    }
  }

  const std::size_t prefixCap = static_cast<std::size_t>(
      std::ceil((std::max(0.25, options.maxAnalysisSeconds) + 0.65) * kAnalysisRate));
  prep.rawPitchTarget = resampleToFloat(*srcPcm, static_cast<double>(source.sampleRate),
                                        kAnalysisRate, 1.0, std::max<std::size_t>(prefixCap, 2u * 44100u));
  trimSilence(prep.rawPitchTarget);
  if (source.rootKey < 0 && options.fitKey < 0) {
    double confidence = 0.0;
    const double hz = estimatePitchHz(prep.rawPitchTarget, kAnalysisRate, &confidence);
    if (hz > 0.0 && confidence >= 0.2) {
      prep.sourceRootKey = midiKeyForHz(hz);
      prep.fitKey = prep.sourceRootKey;
    }
  }
  const double semitones = static_cast<double>(prep.fitKey - prep.sourceRootKey) +
                           static_cast<double>(source.fineTuneCents) / 100.0;
  const double ratio = std::pow(2.0, semitones / 12.0);
  prep.fitTarget = resampleToFloat(*srcPcm, static_cast<double>(source.sampleRate), kAnalysisRate,
                                   ratio, prefixCap);
  trimSilence(prep.fitTarget);
  removeDc(prep.fitTarget);
  if (prep.fitTarget.size() > cap) prep.fitTarget.resize(cap);

  // Measure the actual waveform fundamental before envelope shaping so octave-
  // or cent-shifted game samples fit at their true sounding pitch and carry the
  // exact offset in FmPatch::pitchOffsetCents.
  {
    double conf = 0.0;
    const double nominalHz = midiToHz(static_cast<double>(prep.fitKey));
    const double measuredHz = estimateFundamentalHz(prep.fitTarget, kAnalysisRate, nominalHz, &conf);
    if (measuredHz >= 45.0 && measuredHz <= 4500.0 && conf >= 0.45) {
      const double measuredPitch = 69.0 + 12.0 * std::log2(measuredHz / 440.0);
      int offsetCents = std::clamp(
          static_cast<int>(std::lround((measuredPitch - static_cast<double>(prep.fitKey)) * 100.0)),
          -3600, 3600);
      if (std::abs(offsetCents) <= 3) offsetCents = 0;
      prep.detectedPitchOffsetCents = offsetCents;
    }
    prep.effectiveF0 = midiToHz(static_cast<double>(prep.fitKey) +
                                static_cast<double>(prep.detectedPitchOffsetCents) / 100.0);
  }

  // Apply the articulation's ADSR when present and non-neutral so the fitter
  // matches the audible decayed voice rather than a flat raw sustain loop.
  if (source.hasAdsr && !prep.fitTarget.empty()) {
    const play::PsxEnvelopeTimes env = play::measurePsxEnvelope(source.adsrFields, kAnalysisRate);
    prep.sourceReleaseSeconds =
        env.releaseHolds ? 0.08 : std::clamp(env.releaseSeconds, 0.008, 2.0);
    prep.hasExplicitRelease = true;
    const bool hasShape =
        !env.attackHolds &&
        (env.attackSeconds > 0.002 || env.sustainLevel < 0.99 || env.sustainDecaySeconds > 0.001);
    if (hasShape) {
      double g = env.attackSeconds > 0.002 ? 0.0 : 1.0;
      int stage = env.attackSeconds > 0.002
                      ? 0
                      : ((env.sustainLevel < 0.99 && env.decaySeconds > 0.002) ? 1 : 2);
      const double atkInc = 1.0 / std::max(1.0, env.attackSeconds * kAnalysisRate);
      const double decMul =
          env.decaySeconds > 0.0005 ? std::exp(-6.907755 / (env.decaySeconds * kAnalysisRate)) : 0.0;
      const double susMul =
          env.sustainDecaySeconds > 0.001
              ? std::exp(-6.907755 / (env.sustainDecaySeconds * kAnalysisRate))
              : 1.0;
      const double susLvl = std::clamp(env.sustainLevel, 0.0, 1.0);
      if (stage == 2 && susLvl < 0.99) g = susLvl;
      for (float& s : prep.fitTarget) {
        if (stage == 0) {
          g += atkInc;
          if (g >= 1.0) {
            g = 1.0;
            stage = susLvl < 0.99 ? 1 : 2;
          }
        } else if (stage == 1) {
          g = susLvl + (g - susLvl) * decMul;
          if (g <= susLvl + 1.0e-4) {
            g = susLvl;
            stage = 2;
          }
        } else {
          g *= susMul;
        }
        s = static_cast<float>(static_cast<double>(s) * g);
      }
    }
  }

  prep.sourceUnnormPeak = signalPeak(prep.fitTarget);
  prep.sourceUnnormRms = signalRms(prep.fitTarget);
  normalizeInPlace(prep.fitTarget, 0.92);
  return prep;
}

struct EnvelopeFeatures {
  double attackSeconds = 0.005;
  double decaySeconds = 0.08;
  double sustainRatio = 0.7;
  double tailDecayDb = 0.0;
  double releaseSeconds = 0.12;
  bool hasExplicitRelease = false;
};

EnvelopeFeatures measureEnvelope(const std::vector<float>& target, double sampleRate) {
  EnvelopeFeatures f;
  std::vector<float> env = envelopeOf(target, 64);
  if (env.empty()) return f;
  const double seconds = static_cast<double>(target.size()) / sampleRate;
  double peak = 0.0;
  int peakIndex = 0;
  for (int i = 0; i < static_cast<int>(env.size()); ++i) {
    if (env[static_cast<std::size_t>(i)] > peak) {
      peak = env[static_cast<std::size_t>(i)];
      peakIndex = i;
    }
  }
  if (peak <= 1.0e-6) return f;
  // The envelope starts at the sample onset, so the useful "attack" is the
  // time to reach 90% of the first peak.  Measure it on a fine onset grid:
  // a 64-point envelope over the whole analysed sample can only resolve the
  // attack to ~13 ms, which is coarser than many FM attacks and made short
  // plucks fit with the wrong rate.
  const std::vector<float> fineEnv = envelopeOf(target, 256);
  float finePeak = 0.0f;
  for (float v : fineEnv) finePeak = std::max(finePeak, v);
  int reached = 0;
  while (reached < static_cast<int>(fineEnv.size()) &&
         fineEnv[static_cast<std::size_t>(reached)] < 0.9f * finePeak) {
    ++reached;
  }
  f.attackSeconds = std::clamp(static_cast<double>(reached + 1) * seconds /
                                   static_cast<double>(std::max<std::size_t>(1, fineEnv.size())),
                               0.0005, 0.50);
  const int tailStart = static_cast<int>(env.size()) * 3 / 4;
  double tail = 0.0;
  int tailCount = 0;
  for (int i = tailStart; i < static_cast<int>(env.size()); ++i) {
    tail += env[static_cast<std::size_t>(i)];
    ++tailCount;
  }
  tail = tailCount > 0 ? tail / static_cast<double>(tailCount) : peak;
  f.sustainRatio = std::clamp(tail / peak, 0.0005, 1.0);
  const double peakTime = static_cast<double>(peakIndex) * seconds / static_cast<double>(env.size());
  double decayTime = seconds - peakTime;
  for (int i = peakIndex + 1; i < static_cast<int>(env.size()); ++i) {
    const double level = env[static_cast<std::size_t>(i)] / peak;
    if (level <= f.sustainRatio + 0.08 * (1.0 - f.sustainRatio)) {
      decayTime = static_cast<double>(i - peakIndex) * seconds / static_cast<double>(env.size());
      break;
    }
  }
  f.decaySeconds = std::clamp(decayTime, 0.02, 1.5);
  double mid = 0.0;
  int midCount = 0;
  for (int i = static_cast<int>(env.size()) / 2; i < tailStart; ++i) {
    mid += env[static_cast<std::size_t>(i)];
    ++midCount;
  }
  mid = midCount > 0 ? mid / static_cast<double>(midCount) : tail;
  f.tailDecayDb = std::max(0.0, 20.0 * std::log10(std::max(mid, 1.0e-4) / std::max(tail, 1.0e-4)));
  return f;
}

int nearestAttackRate(double seconds, int keyCode) {
  int bestRate = 31;
  double bestError = std::numeric_limits<double>::max();
  // The whole YM2612 attack-rate range: slow sample attacks need rates below
  // 16, and restricting the search there forced every slow swell to start fast.
  for (int r = 0; r <= 31; ++r) {
    const double t = chip::ym2612::attackSeconds(r, keyCode, 0);
    // Rate 31 is immediate in the renderer; treat it as a tiny attack.
    const double adjusted = (r == 31) ? 0.0005 : t;
    const double err = std::abs(std::log(std::max(adjusted, 0.0005)) -
                                std::log(std::max(seconds, 0.0005)));
    if (err < bestError) {
      bestError = err;
      bestRate = r;
    }
  }
  return bestRate;
}

int nearestDecayRate(double seconds, int sustainLevel, int keyCode) {
  if (sustainLevel <= 0) return 0;
  int bestRate = 0;
  double bestError = std::numeric_limits<double>::max();
  for (int r = 0; r <= 31; ++r) {
    const double t = chip::ym2612::decaySeconds(r, sustainLevel, keyCode, 0);
    const double err = std::abs(std::log(std::max(t, 0.002)) -
                                std::log(std::max(seconds, 0.002)));
    if (err < bestError) {
      bestError = err;
      bestRate = r;
    }
  }
  return bestRate;
}

int nearestReleaseRate(double seconds, int keyCode) {
  int bestRr = 10;
  double bestError = std::numeric_limits<double>::max();
  for (int rr = 2; rr <= 15; ++rr) {
    const double t = chip::ym2612::decaySeconds(rr * 2 + 1, 15, keyCode, 0);
    const double err = std::abs(std::log(std::max(t, 0.002)) -
                                std::log(std::max(seconds, 0.002)));
    if (err < bestError) {
      bestError = err;
      bestRr = rr;
    }
  }
  return bestRr;
}

void applyEnvelopeFit(config::FmPatch& patch, const EnvelopeFeatures& f, int keyCode,
                      int templateIndex, bool fitEnvelope) {
  const std::uint8_t releaseRate =
      static_cast<std::uint8_t>(f.hasExplicitRelease ? nearestReleaseRate(f.releaseSeconds, keyCode) : 10);
  const auto fitted = [&](config::FmOperator& op) {
    op.attackRate = fitEnvelope ? static_cast<std::uint8_t>(nearestAttackRate(f.attackSeconds, keyCode)) : 31;
    const double attenuationDb = -20.0 * std::log10(std::max(f.sustainRatio, 0.0005));
    const int sl = fitEnvelope ? std::clamp(static_cast<int>(std::lround(attenuationDb / 3.0)), 0, 15) : 0;
    op.sustainLevel = static_cast<std::uint8_t>(sl);
    op.decayRate = fitEnvelope
                       ? static_cast<std::uint8_t>(nearestDecayRate(f.decaySeconds, sl, keyCode))
                       : 0;
    const bool continues = f.tailDecayDb > 1.5;
    op.sustainRate = (fitEnvelope && continues) ? op.decayRate : 0;
    op.releaseRate = releaseRate;
  };
  const std::uint8_t carriers = kAlgorithmCarrierMask[patch.algorithm & 7u];
  for (unsigned i = 0; i < 4; ++i) {
    config::FmOperator& op = patch.operators[i];
    const bool carrier = (carriers & (1u << i)) != 0u;
    if (templateIndex == 0) {
      op.attackRate = 31;
      op.decayRate = 0;
      op.sustainLevel = 0;
      op.sustainRate = 0;
      op.releaseRate = releaseRate;
    } else if (carrier || templateIndex == 1) {
      fitted(op);
    } else if (templateIndex == 2) {
      fitted(op);
      op.attackRate = 31;
      op.decayRate = static_cast<std::uint8_t>(std::max(0, static_cast<int>(op.decayRate) / 2));
      op.sustainLevel = static_cast<std::uint8_t>(std::min<int>(4, op.sustainLevel));
    } else if (templateIndex == 3) {
      fitted(op);
      op.attackRate = 31;
      op.decayRate = static_cast<std::uint8_t>(
          std::clamp(static_cast<int>(op.decayRate) + 6, 4, 31));
      op.sustainLevel = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainLevel) + 2, 4, 12));
      op.sustainRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainRate) + 4, 0, 31));
    } else if (templateIndex == 4) {
      fitted(op);
      op.attackRate = 31;
      op.decayRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.decayRate) + 3, 2, 31));
      op.sustainLevel = static_cast<std::uint8_t>(std::min<int>(6, op.sustainLevel));
      op.sustainRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainRate) + 2, 0, 31));
    } else if (templateIndex == 5) {
      // Bowed string / warm pad template: modulator rises at or slower than the carrier
      // (avoiding the instant AR=31 buzz that makes FM strings sound like brass) and
      // keeps warm low feedback with subtle chorus detune on multi-carrier algorithms.
      fitted(op);
      const int carAr = fitEnvelope
                            ? std::clamp(nearestAttackRate(std::max(0.035, f.attackSeconds), keyCode), 8, 22)
                            : 18;
      op.attackRate = static_cast<std::uint8_t>(std::clamp(carAr - 2, 8, 20));
      op.decayRate = static_cast<std::uint8_t>(std::min<int>(8, op.decayRate));
      op.sustainLevel = static_cast<std::uint8_t>(std::min<int>(3, op.sustainLevel));
      op.sustainRate = 0;
      op.totalLevel = static_cast<std::uint8_t>(std::max<int>(22, op.totalLevel));
    } else {
      // Percussive melodic mallet-snap template (timpani / marimba / xylophone):
      // crisp AR=31 modulator transient that decays rapidly to a deep sustain level,
      // leaving the resonant fundamental carrier clean after the initial knock.
      fitted(op);
      op.attackRate = 31;
      op.decayRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.decayRate) + 12, 18, 28));
      op.sustainLevel = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainLevel) + 6, 10, 15));
      op.sustainRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainRate) + 4, 0, 12));
    }
  }
  if (templateIndex == 5) {
    patch.feedback = std::min<std::uint8_t>(patch.feedback, 3u);
    int carCount = 0;
    for (unsigned i = 0; i < 4; ++i) {
      if ((carriers & (1u << i)) == 0u) continue;
      if (carCount == 1) patch.operators[i].detune = 1u;
      else if (carCount == 2) patch.operators[i].detune = 5u;
      else if (carCount == 3) patch.operators[i].detune = 2u;
      ++carCount;
    }
  }
}

config::FmPatch defaultCandidatePatch(std::uint8_t algorithm) {
  config::FmPatch patch;
  patch.algorithm = algorithm & 7u;
  patch.feedback = 0;
  patch.lfoEnabled = false;
  patch.lfoRate = 0;
  patch.ams = 0;
  patch.pms = 0;
  for (config::FmOperator& op : patch.operators) {
    op = config::FmOperator{};
    op.mul = 1;
    op.detune = 0;
    op.totalLevel = 127;
    op.rateScaling = 0;
    op.attackRate = 31;
    op.decayRate = 0;
    op.sustainRate = 0;
    op.releaseRate = 12;
    op.sustainLevel = 0;
    op.ssgEg = 0;
    op.amplitudeModulation = false;
  }
  return patch;
}

std::vector<int> topHarmonics(const std::vector<float>& harmonics, int count) {
  std::vector<int> order;
  order.reserve(harmonics.size());
  for (int i = 0; i < static_cast<int>(harmonics.size()); ++i) order.push_back(i + 1);
  std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
    return harmonics[static_cast<std::size_t>(a - 1)] > harmonics[static_cast<std::size_t>(b - 1)];
  });
  order.resize(std::min<std::size_t>(order.size(), static_cast<std::size_t>(std::max(0, count))));
  return order;
}

config::FmPatch seedPatch(std::uint8_t algorithm, Rng& rng, std::size_t seedIndex,
                          const std::vector<float>& harmonics, const EnvelopeFeatures& env,
                          int keyCode, const SampleToFmOptions& options) {
  config::FmPatch patch = defaultCandidatePatch(algorithm);
  const std::uint8_t carriers = kAlgorithmCarrierMask[algorithm & 7u];
  const bool additiveFamily = algorithm >= 4;
  const bool harmonicSeed = additiveFamily && (seedIndex % 3 != 2);
  static constexpr std::array<int, 18> kMulPool{
      1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2};
  std::vector<int> top = topHarmonics(harmonics, 4);
  if (static_cast<int>(top.size()) < 4) {
    for (int h = static_cast<int>(top.size()) + 1; h <= 4; ++h) top.push_back(h);
  }
  // For the additive algorithms, the carrier rows directly represent partials.
  int carrierSlot = 0;
  for (unsigned i = 0; i < 4; ++i) {
    config::FmOperator& op = patch.operators[i];
    const bool carrier = (carriers & (1u << i)) != 0u;
    if (harmonicSeed && carrier) {
      int harmonic = 1;
      if (carrierSlot == 0 || top[static_cast<std::size_t>(carrierSlot)] != 1) {
        const int candidate = top[static_cast<std::size_t>(std::min<int>(
            carrierSlot, static_cast<int>(top.size()) - 1))];
        harmonic = (carrierSlot == 0) ? 1 : candidate;
      }
      if (carrierSlot > 0 && harmonic == 1) {
        harmonic = top[static_cast<std::size_t>(std::min<int>(
            carrierSlot == 1 ? 1 : carrierSlot == 2 ? 2 : 3,
            static_cast<int>(top.size()) - 1))];
      }
      op.mul = static_cast<std::uint8_t>(std::clamp(harmonic, 1, 15));
      const double amp = harmonics[static_cast<std::size_t>(std::clamp(harmonic, 1, 16) - 1)];
      const double peak = std::max(1.0e-4, static_cast<double>(harmonics[0]));
      op.totalLevel = static_cast<std::uint8_t>(std::clamp(
          static_cast<int>(std::lround(-20.0 * std::log10(std::max(amp, 1.0e-4) / peak) / 0.75)),
          0, 127));
      ++carrierSlot;
    } else if (carrier) {
      op.mul = carrierSlot == 0 ? 1 : static_cast<std::uint8_t>(std::clamp(top[carrierSlot], 1, 15));
      op.totalLevel = carrierSlot == 0 ? 0 : static_cast<std::uint8_t>(rng.range(10, 46));
      ++carrierSlot;
    } else {
      op.mul = static_cast<std::uint8_t>(kMulPool[static_cast<std::size_t>(rng.range(0, 17))]);
      const bool silentMod = harmonicSeed && (rng.range(0, 4) != 0);
      op.totalLevel = silentMod ? 127 : static_cast<std::uint8_t>(rng.range(4, 64));
      if (!options.fitEnvelope && op.mul == 1 && rng.range(0, 4) == 0) op.mul = 2;
    }
    if (!harmonicSeed && carrier) {
      op.totalLevel = static_cast<std::uint8_t>(rng.range(0, 22));
      if (carrierSlot == 0) op.mul = 1;
      ++carrierSlot;
    }
    if (!options.fitDetune) {
      op.detune = 0;
    } else if (rng.range(0, 5) == 0) {
      static constexpr std::array<std::uint8_t, 8> kDt{0, 1, 2, 3, 4, 5, 6, 7};
      op.detune = kDt[static_cast<std::size_t>(rng.range(0, 7))];
    }
  }
  // A single-carrier algorithm cannot be purely additive with four carriers,
  // so seed a live modulation path even when the carrier rows were harmonic.
  if (!additiveFamily) {
    patch.operators[3].mul = 1;  // carrier: fundamental
    if (harmonics[0] < 0.08f) patch.operators[3].mul = static_cast<std::uint8_t>(std::clamp(top[0], 1, 15));
    patch.operators[3].totalLevel = 0;
    for (int i = 0; i < 3; ++i) {
      if (rng.range(0, 5) == 0) patch.operators[static_cast<std::size_t>(i)].totalLevel = 127;
      else patch.operators[static_cast<std::size_t>(i)].totalLevel =
          static_cast<std::uint8_t>(rng.range(4, 52));
    }
  }
  for (int i = 0; i < 4; ++i) {
    if ((carriers & (1u << i)) != 0u) {
      // Carriers must be audible; vary the balance rather than silencing one.
      if (patch.operators[static_cast<std::size_t>(i)].totalLevel >= 120) {
        patch.operators[static_cast<std::size_t>(i)].totalLevel =
            static_cast<std::uint8_t>(rng.range(0, 18));
      }
    }
  }
  patch.feedback = (options.fitFeedback && rng.range(0, 2) != 0) ? static_cast<std::uint8_t>(rng.range(0, 7)) : 0;
  const int envTemplate = static_cast<int>(seedIndex % 5u);
  applyEnvelopeFit(patch, env, keyCode, envTemplate, options.fitEnvelope);
  return patch;
}

struct TargetFeatures {
  std::vector<float> signal;
  std::vector<float> envelope;
  std::vector<float> harmonics;
  EnvelopeFeatures envelopeFeatures;
  int keyCode = 0;
  double f0 = 440.0;
};

TargetFeatures targetFeaturesOf(const std::vector<float>& target, int fitKey,
                                int pitchOffsetCents = 0) {
  TargetFeatures f;
  f.signal = target;
  f.envelope = envelopeOf(target, 32);
  f.harmonics.resize(kFitHarmonics, 0.0f);
  const double effectivePitch =
      static_cast<double>(fitKey) + static_cast<double>(pitchOffsetCents) / 100.0;
  f.f0 = midiToHz(effectivePitch);
  std::uint16_t fnum = 0;
  std::uint8_t block = 0;
  f.keyCode = keyToFnumBlock(effectivePitch, fnum, block);
  f.envelopeFeatures = measureEnvelope(target, kAnalysisRate);
  const std::size_t begin = target.size() >= 2048 ? std::min(target.size() - 2048, target.size() / 5) : 0;
  std::vector<double> amps;
  evaluateHarmonicBins(target, begin, std::min<std::size_t>(2048, target.size() - begin), f.f0,
                       kAnalysisRate, kFitHarmonics, amps);
  double peak = 0.0;
  for (double a : amps) peak = std::max(peak, a);
  for (std::size_t i = 0; i < std::min(amps.size(), f.harmonics.size()); ++i) {
    f.harmonics[i] = peak > 1.0e-9 ? static_cast<float>(amps[i] / peak) : 0.0f;
  }
  return f;
}

// A compact C++ YM2612 voice used only for the search loop.  It follows the
// same four-operator topology, fixed-point operator table, envelope rate law
// and native-rate interpolation as GenesisRenderer; final candidates are
// rescored through GenesisRenderer itself.
class FastYmSynth {
 public:
  FastYmSynth() {
    const SineTables& t = sineTables();
    logsin_ = t.logsin;
    exptab_ = t.exptab;
  }

  void start(const config::FmPatch& patch, int key, double outputRate) {
    patch_ = patch;
    outputRate_ = outputRate;
    ymStep_ = kYmNativeRate / outputRate;
    ymPhase_ = 0.0;
    egDiv_ = 0;
    egCounter_ = 0;
    feedbackPrev_[0] = feedbackPrev_[1] = 0;
    memory_ = 0;
    prevSample_ = curSample_ = 0;
    std::uint16_t fnum = 0;
    std::uint8_t block = 0;
    keyCode_ = keyToFnumBlock(
        static_cast<double>(key) + static_cast<double>(patch_.pitchOffsetCents) / 100.0,
        fnum, block);
    for (std::size_t i = 0; i < 4; ++i) {
      const config::FmOperator& op = patch_.operators[i];
      int dt = kYmDetune[op.detune & 3u][keyCode_];
      if ((op.detune & 4u) != 0) dt = -dt;
      const std::int32_t base = (static_cast<std::int32_t>(fnum) << block) >> 1;
      const std::int32_t inc20 = op.mul != 0 ? (base + dt) * op.mul : (base + dt) >> 1;
      op_[i].phase = 0.0;
      op_[i].increment = static_cast<double>(inc20) / 1048576.0;
      const int arScaled = chip::ym2612::effectiveRate(op.attackRate, keyCode_, op.rateScaling);
      if (op.attackRate != 0 && arScaled >= 62) {
        op_[i].env = 0;
        op_[i].state = op.sustainLevel == 0 ? 2 : 1;
      } else {
        op_[i].env = 1023;
        op_[i].state = 0;
      }
    }
  }

  void render(std::size_t frames, std::vector<float>& out) {
    out.assign(frames, 0.0f);
    for (std::size_t frame = 0; frame < frames; ++frame) {
      ymPhase_ += ymStep_;
      while (ymPhase_ >= 1.0) {
        ymPhase_ -= 1.0;
        if (++egDiv_ >= 3) {
          egDiv_ = 0;
          stepEnvelopes();
        }
        prevSample_ = curSample_;
        curSample_ = fmSample();
      }
      const double mono = static_cast<double>(prevSample_) +
                          (static_cast<double>(curSample_) - static_cast<double>(prevSample_)) * ymPhase_;
      out[frame] = static_cast<float>(std::clamp(mono * (0.5 / 8192.0), -1.0, 1.0));
    }
  }

 private:
  struct SineTables {
    std::array<std::uint16_t, 256> logsin{};
    std::array<std::uint16_t, 256> exptab{};
    SineTables() {
      for (int i = 0; i < 256; ++i) {
        const double s = std::sin((2.0 * static_cast<double>(i) + 1.0) * kPi / 1024.0);
        logsin[static_cast<std::size_t>(i)] =
            static_cast<std::uint16_t>(std::lround(-std::log2(s) * 256.0));
        exptab[static_cast<std::size_t>(i)] =
            static_cast<std::uint16_t>(std::lround((std::pow(2.0, static_cast<double>(i) / 256.0) - 1.0) * 1024.0));
      }
    }
  };

  struct Op {
    double phase = 0.0;
    double increment = 0.0;
    int env = 1023;
    int state = 3;
  };

  static const SineTables& sineTables() {
    static const SineTables tables;
    return tables;
  }

  int opOutput(const Op& op, const config::FmOperator& patchOp, int modIndex) const noexcept {
    if (op.env >= 1023 && patchOp.totalLevel >= 127) return 0;
    int level = op.env + (static_cast<int>(patchOp.totalLevel) << 3);
    if (level > 0x3FF) level = 0x3FF;
    std::uint32_t phaseIndex = static_cast<std::uint32_t>(op.phase * 1024.0) & 0x3FFu;
    phaseIndex = (phaseIndex + static_cast<std::uint32_t>(modIndex)) & 0x3FFu;
    std::uint32_t q = phaseIndex & 0xFFu;
    if ((phaseIndex & 0x100u) != 0) q ^= 0xFFu;
    const std::uint32_t l = static_cast<std::uint32_t>(logsin_[q]) +
                            (static_cast<std::uint32_t>(level) << 2);
    if ((l >> 8) >= 13u) return 0;
    int out = static_cast<int>(((static_cast<std::uint32_t>(exptab_[(l & 0xFFu) ^ 0xFFu]) | 0x400u) << 2) >>
                               (l >> 8));
    if ((phaseIndex & 0x200u) != 0) out = -out;
    return out;
  }

  void stepEnvelopes() {
    ++egCounter_;
    for (std::size_t i = 0; i < 4; ++i) {
      const config::FmOperator& patchOp = patch_.operators[i];
      Op& op = op_[i];
      const int sl = patchOp.sustainLevel == 15 ? 0x3E0 : static_cast<int>(patchOp.sustainLevel) << 5;
      if (op.state == 1 && op.env >= sl) op.state = 2;
      int rate = 0;
      switch (op.state) {
        case 0: rate = patchOp.attackRate; break;
        case 1: rate = patchOp.decayRate; break;
        case 2: rate = patchOp.sustainRate; break;
        default: rate = patchOp.releaseRate * 2 + 1; break;
      }
      const int scaled = rate != 0
                             ? std::min(63, rate * 2 + (keyCode_ >> (3 - std::min(3, static_cast<int>(patchOp.rateScaling)))))
                             : 0;
      const int shift = chip::ym2612::egShift(scaled);
      if (shift > 0 && (egCounter_ & ((1u << shift) - 1u)) != 0) continue;
      const int inc = chip::ym2612::kEgInc[chip::ym2612::egRow(scaled)][(egCounter_ >> shift) & 7u];
      switch (op.state) {
        case 0:
          if (scaled >= 62) op.env = 0;
          else op.env += ((~op.env) * inc) >> 4;
          if (op.env <= 0) {
            op.env = 0;
            op.state = patchOp.sustainLevel == 0 ? 2 : 1;
          }
          break;
        case 1:
          op.env += inc;
          if (op.env >= sl) op.state = 2;
          break;
        default:
          op.env += inc;
          break;
      }
      if (op.env > 0x3FF) op.env = 0x3FF;
    }
  }

  std::int32_t fmSample() noexcept {
    for (Op& op : op_) {
      op.phase += op.increment;
      if (op.phase >= 1.0) op.phase -= std::floor(op.phase);
    }
    std::int32_t feedback = 0;
    if (patch_.feedback != 0) {
      feedback = (feedbackPrev_[0] + feedbackPrev_[1]) >> (10 - patch_.feedback);
    }
    const auto out = [&](int opIndex, std::int32_t mod) {
      return opOutput(op_[static_cast<std::size_t>(opIndex)],
                      patch_.operators[static_cast<std::size_t>(opIndex)], mod);
    };
    const std::int32_t o1 = out(0, feedback);
    feedbackPrev_[0] = feedbackPrev_[1];
    feedbackPrev_[1] = o1;
    std::int32_t o2 = 0;
    std::int32_t o3 = 0;
    std::int32_t o4 = 0;
    std::int32_t acc = 0;
    switch (patch_.algorithm & 7u) {
      case 0:
        o2 = out(1, o1 >> 1);
        o3 = out(2, memory_ >> 1);
        o4 = out(3, o3 >> 1);
        memory_ = o2;
        acc = o4;
        break;
      case 1:
        o2 = out(1, 0);
        o3 = out(2, memory_ >> 1);
        o4 = out(3, o3 >> 1);
        memory_ = o1 + o2;
        acc = o4;
        break;
      case 2:
        o2 = out(1, 0);
        o3 = out(2, memory_ >> 1);
        o4 = out(3, (o1 + o3) >> 1);
        memory_ = o2;
        acc = o4;
        break;
      case 3:
        o2 = out(1, o1 >> 1);
        o3 = out(2, 0);
        o4 = out(3, (memory_ + o3) >> 1);
        memory_ = o2;
        acc = o4;
        break;
      case 4:
        o2 = out(1, o1 >> 1);
        o3 = out(2, 0);
        o4 = out(3, o3 >> 1);
        acc = o2 + o4;
        break;
      case 5:
        o2 = out(1, o1 >> 1);
        o3 = out(2, memory_ >> 1);
        o4 = out(3, o1 >> 1);
        memory_ = o1;
        acc = o2 + o3 + o4;
        break;
      case 6:
        o2 = out(1, o1 >> 1);
        o3 = out(2, 0);
        o4 = out(3, 0);
        acc = o2 + o3 + o4;
        break;
      default:
        o2 = out(1, 0);
        o3 = out(2, 0);
        o4 = out(3, 0);
        acc = o1 + o2 + o3 + o4;
        break;
    }
    // Apply YM2612 9-bit DAC discontinuity matching fm_cycle_fit / hardware.
    std::int32_t scaled = std::clamp(acc >> 5, -257, 256);
    scaled = scaled < 0 ? scaled - 3 : scaled + 4;
    return scaled << 5;
  }

  config::FmPatch patch_{};
  double outputRate_ = kAnalysisRate;
  double ymStep_ = 1.0;
  double ymPhase_ = 0.0;
  int egDiv_ = 0;
  std::uint32_t egCounter_ = 0;
  std::array<Op, 4> op_{};
  std::int32_t feedbackPrev_[2]{0, 0};
  std::int32_t memory_ = 0;
  std::int32_t prevSample_ = 0;
  std::int32_t curSample_ = 0;
  int keyCode_ = 0;
  std::array<std::uint16_t, 256> logsin_{};
  std::array<std::uint16_t, 256> exptab_{};
};

struct Score {
  double total = 0.0;
  double harmonic = 0.0;
  double waveform = 0.0;
  double envelope = 0.0;
  double attack = 0.0;
  double residual = 1.0;
};

double cosineSimilarity(const std::vector<double>& a, const std::vector<double>& b) {
  const std::size_t n = std::min(a.size(), b.size());
  double dot = 0.0;
  double na = 0.0;
  double nb = 0.0;
  for (std::size_t i = 0; i < n; ++i) {
    dot += a[i] * b[i];
    na += a[i] * a[i];
    nb += b[i] * b[i];
  }
  if (na <= 1.0e-15 || nb <= 1.0e-15) return 0.0;
  return std::clamp(dot / std::sqrt(na * nb), 0.0, 1.0);
}

double envelopeSimilarity(const std::vector<float>& a, const std::vector<float>& b, int count) {
  const int n = std::min({count, static_cast<int>(a.size()), static_cast<int>(b.size())});
  if (n <= 0) return 0.0;
  double error = 0.0;
  for (int i = 0; i < n; ++i) {
    const double da = 20.0 * std::log10(std::max(0.001, static_cast<double>(a[static_cast<std::size_t>(i)])));
    const double db = 20.0 * std::log10(std::max(0.001, static_cast<double>(b[static_cast<std::size_t>(i)])));
    error += std::abs(da - db);
  }
  return std::clamp(1.0 - (error / static_cast<double>(n)) / 36.0, 0.0, 1.0);
}

Score scoreSignals(const TargetFeatures& target, const std::vector<float>& candidate,
                   const SampleToFmOptions& options) {
  Score score;
  if (target.signal.size() < 64 || candidate.size() < 64) return score;
  const std::size_t n = std::min(target.signal.size(), candidate.size());
  std::vector<float> a(target.signal.begin(), target.signal.begin() + static_cast<std::ptrdiff_t>(n));
  std::vector<float> b(candidate.begin(), candidate.begin() + static_cast<std::ptrdiff_t>(n));
  removeDc(a);
  removeDc(b);
  if (signalPeak(a) <= 1.0e-7 || signalPeak(b) <= 1.0e-7) return score;
  normalizeInPlace(a, 0.92);
  normalizeInPlace(b, 0.92);
  const std::vector<float> envA = envelopeOf(a, kEnvelopePoints);
  const std::vector<float> envB = envelopeOf(b, kEnvelopePoints);
  score.envelope = envelopeSimilarity(envA, envB, kEnvelopePoints);
  // Attack accuracy is scored on a fine onset envelope (about 1.5 ms per point
  // on a 0.36 s evaluation): the old four-point envelope over the whole clip
  // could not distinguish a 5 ms pluck from a 40 ms swell.
  const std::vector<float> envFineA = envelopeOf(a, 96);
  const std::vector<float> envFineB = envelopeOf(b, 96);
  const double attackWindowSeconds =
      std::clamp(target.envelopeFeatures.attackSeconds * 2.5, 0.03, 0.25);
  const int attackPoints = std::clamp(
      static_cast<int>(std::ceil(attackWindowSeconds * kAnalysisRate /
                                 static_cast<double>(std::max<std::size_t>(1, n)) * 96.0)),
      4, 96);
  score.attack = envelopeSimilarity(envFineA, envFineB, attackPoints);
  const std::size_t bodyStart = n >= 2048 ? std::min(n - 2048, n / 5) : 0;
  const std::size_t bodyLen = std::min<std::size_t>(2048, n - bodyStart);
  constexpr int kScoreHarmonics = 24;
  std::vector<double> ha;
  std::vector<double> hb;
  std::vector<double> ta;
  std::vector<double> tb;
  evaluateHarmonicBins(a, bodyStart, bodyLen, target.f0, kAnalysisRate, kScoreHarmonics, ta);
  evaluateHarmonicBins(b, bodyStart, bodyLen, target.f0, kAnalysisRate, kScoreHarmonics, tb);
  double pa = 0.0;
  double pb = 0.0;
  for (double v : ta) pa = std::max(pa, v);
  for (double v : tb) pb = std::max(pb, v);
  for (double v : ta) ha.push_back(pa > 1.0e-12 ? v / pa : 0.0);
  for (double v : tb) hb.push_back(pb > 1.0e-12 ? v / pb : 0.0);
  // Combine linear cosine similarity with perceptually weighted log-dB harmonic match
  // and penalize excess upper-harmonic brightness so fits are not shrill or buzzy.
  const double cosineH = cosineSimilarity(ha, hb);
  double dbErr = 0.0;
  double dbWeightSum = 0.0;
  double totalEa = 0.0, highEa = 0.0;
  double totalEb = 0.0, highEb = 0.0;
  for (std::size_t i = 0; i < std::min(ha.size(), hb.size()); ++i) {
    const double ea = ha[i] * ha[i];
    const double eb = hb[i] * hb[i];
    totalEa += ea;
    totalEb += eb;
    if (i >= 7) {
      highEa += ea;
      highEb += eb;
    }
    const double da = 20.0 * std::log10(std::max(ha[i], 0.00178));  // -55 dB floor
    const double db = 20.0 * std::log10(std::max(hb[i], 0.00178));
    if (da > -54.0 || db > -40.0) {
      const double w = 1.0 / (1.0 + 0.07 * static_cast<double>(i));
      const double excessScale = (i >= 6 && db > da) ? 2.2 : 1.0;
      dbErr += w * excessScale * std::abs(da - db);
      dbWeightSum += w;
    }
  }
  const double logHarmonic =
      dbWeightSum > 0.0 ? std::clamp(1.0 - (dbErr / dbWeightSum) / 24.0, 0.0, 1.0) : cosineH;
  const double highRatioA = totalEa > 1.0e-12 ? highEa / totalEa : 0.0;
  const double highRatioB = totalEb > 1.0e-12 ? highEb / totalEb : 0.0;
  const double brightnessExcessPenalty =
      highRatioB > highRatioA + 0.03 ? std::min(0.25, (highRatioB - highRatioA - 0.03) * 0.85) : 0.0;
  score.harmonic =
      std::clamp(0.55 * cosineH + 0.45 * logHarmonic - brightnessExcessPenalty, 0.0, 1.0);

  // Waveform matching: a short body window with phase search.  Coarse lags
  // keep this cheap enough for thousands of screening evaluations.
  const std::size_t wfStart = std::min(bodyStart, n - std::min<std::size_t>(n, 1024));
  const std::size_t wfLen = std::min<std::size_t>(1024, n - wfStart);
  const double period = std::clamp(kAnalysisRate / std::max(20.0, target.f0), 8.0, 2048.0);
  const int maxLag = std::min(static_cast<int>(period * 0.5), static_cast<int>(wfLen / 3));
  const int coarse = std::max(1, static_cast<int>(period / 48.0));
  double bestCorr = 0.0;
  auto corrAt = [&](int lag) -> double {
    const int t0 = static_cast<int>(wfStart);
    const int c0 = t0 + lag;
    if (c0 < 0 || c0 + static_cast<int>(wfLen) > static_cast<int>(n)) return 0.0;
    double dot = 0.0, na = 0.0, nb = 0.0;
    for (std::size_t i = 0; i < wfLen; ++i) {
      const double x = a[static_cast<std::size_t>(t0) + i];
      const double y = b[static_cast<std::size_t>(c0) + i];
      dot += x * y;
      na += x * x;
      nb += y * y;
    }
    return (na > 1.0e-12 && nb > 1.0e-12) ? dot / std::sqrt(na * nb) : 0.0;
  };
  int coarseBestLag = 0;
  for (int lag = -maxLag; lag <= maxLag; lag += coarse) {
    const double c = corrAt(lag);
    if (c > bestCorr) {
      bestCorr = c;
      coarseBestLag = lag;
    }
  }
  for (int lag = std::max(-maxLag, coarseBestLag - coarse); lag <= std::min(maxLag, coarseBestLag + coarse); ++lag) {
    const double c = std::abs(corrAt(lag));
    if (c > bestCorr) bestCorr = c;
  }
  score.waveform = std::clamp(bestCorr, 0.0, 1.0);

  double hw = std::max(0.0, options.harmonicWeight);
  double ww = std::max(0.0, options.waveformWeight);
  double ew = std::max(0.0, options.envelopeWeight);
  double aw = std::max(0.0, options.attackWeight);
  if (hw + ww + ew + aw <= 1.0e-9) {
    hw = 1.0;
    ww = 0.55;
    ew = 0.65;
    aw = 0.50;
  }
  score.total = (hw * score.harmonic + ww * score.waveform + ew * score.envelope + aw * score.attack) /
                (hw + ww + ew + aw);
  score.total = std::clamp(score.total, 0.0, 1.0);
  score.residual = 1.0 - score.total;
  return score;
}

struct Evaluator {
  TargetFeatures target;
  SampleToFmOptions options;
  std::size_t evalFrames = 0;
  FastYmSynth synth;
  std::vector<float> buffer;
  double weightHarmonic = 1.0;
  double weightWaveform = 0.55;
  double weightEnvelope = 0.65;
  double weightAttack = 0.50;
  std::uint64_t evaluations = 0;

  Score evaluate(const config::FmPatch& patch) {
    synth.start(patch, prepareKey(), kAnalysisRate);
    synth.render(evalFrames, buffer);
    ++evaluations;
    return scoreSignals(target, buffer, options);
  }

  int prepareKey() const {
    if (options.fitKey >= 0) return std::clamp(options.fitKey, 0, 127);
    return targetKey_;
  }

  int targetKey_ = 60;
};

void mutatePatch(config::FmPatch& patch, Rng& rng, const SampleToFmOptions& options,
                 const EnvelopeFeatures& env, int keyCode) {
  const int kind = rng.range(0, 11);
  if (kind == 0 && options.fitFeedback) {
    patch.feedback = (rng.range(0, 1) == 0)
                         ? static_cast<std::uint8_t>(std::clamp(static_cast<int>(patch.feedback) +
                                                                    (rng.range(0, 1) == 0 ? -1 : 1),
                                                                0, 7))
                         : static_cast<std::uint8_t>(rng.range(0, 7));
    return;
  }
  if (kind == 1) {
    static constexpr std::array<int, 7> kDeltas{1, 2, 4, 8, 12, 24, 48};
    auto& op = patch.operators[static_cast<std::size_t>(rng.range(0, 3))];
    const int delta = kDeltas[static_cast<std::size_t>(rng.range(0, 6))] *
                      (rng.range(0, 1) == 0 ? -1 : 1);
    op.totalLevel = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.totalLevel) + delta, 0, 127));
    return;
  }
  if (kind == 2 || kind == 3) {
    auto& op = patch.operators[static_cast<std::size_t>(rng.range(0, 3))];
    static constexpr std::array<std::uint8_t, 16> kMuls{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    op.mul = kMuls[static_cast<std::size_t>(rng.range(0, 15))];
    return;
  }
  if (kind == 4 && options.fitDetune) {
    auto& op = patch.operators[static_cast<std::size_t>(rng.range(0, 3))];
    op.detune = static_cast<std::uint8_t>(rng.range(0, 7));
    return;
  }
  auto& op = patch.operators[static_cast<std::size_t>(rng.range(0, 3))];
  switch (rng.range(0, 4)) {
    case 0:
      op.attackRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.attackRate) +
                                                               (rng.range(0, 1) == 0 ? -2 : 2),
                                                           12, 31));
      break;
    case 1:
      op.decayRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.decayRate) +
                                                              rng.range(-4, 4),
                                                          0, 31));
      break;
    case 2:
      op.sustainRate = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainRate) +
                                                                rng.range(-4, 4),
                                                            0, 31));
      break;
    case 3:
      op.sustainLevel = static_cast<std::uint8_t>(std::clamp(static_cast<int>(op.sustainLevel) +
                                                                 rng.range(-2, 2),
                                                             0, 15));
      break;
    default:
      applyEnvelopeFit(patch, env, keyCode, rng.range(1, 4), true);
      break;
  }
}

void renderCandidatePreview(const config::FmPatch& patch, int key, double holdSeconds,
                            SampleToFmCandidate* out) {
  FmBakeOptions bake;
  bake.useSmartLoop = false;
  bake.sampleRate = 44100;
  bake.oversample = 2;
  bake.key = key;
  bake.holdSeconds = std::max(0.05, holdSeconds);
  bake.tailSeconds = 0.22;
  bake.suggestLoop = false;
  const base::Result<FmBakeResult> baked = bakeFmPatchToSample(patch, bake);
  if (!baked.ok()) return;
  std::vector<float> floats;
  floats.reserve(baked.value.pcm.size());
  for (std::int16_t s : baked.value.pcm) floats.push_back(static_cast<float>(s) / 32768.0f);
  normalizeInPlace(floats, 0.92);
  out->renderedPcm.clear();
  out->renderedPcm.reserve(floats.size());
  for (float s : floats) {
    out->renderedPcm.push_back(static_cast<std::int16_t>(std::clamp(
        static_cast<int>(std::lround(static_cast<double>(s) * 32767.0)), -32768, 32767)));
  }
  out->previewRate = baked.value.sampleRate;
  out->previewKey = key;
}

}  // namespace

SampleToFmTargetCapabilities sampleToFmTargetCapabilities(SampleToFmTarget target) noexcept {
  SampleToFmTargetCapabilities c;
  switch (target) {
    case SampleToFmTarget::MegaDrive:
      break;
    case SampleToFmTarget::MegaDriveSegaCd:
      c.segaCdPcm = true;
      c.rf5c164Channels = 8;
      c.rf5c164RamBytes = 64u * 1024u;
      break;
    case SampleToFmTarget::MegaDrive32X:
      c.pwm32x = true;
      c.pwmChannels = 2;
      break;
    case SampleToFmTarget::MegaDriveSegaCd32X:
      c.segaCdPcm = true;
      c.pwm32x = true;
      c.rf5c164Channels = 8;
      c.rf5c164RamBytes = 64u * 1024u;
      c.pwmChannels = 2;
      break;
  }
  return c;
}

bool sampleToFmDestinationAvailable(SampleToFmTarget target,
                                    SampleToFmDestination destination) noexcept {
  const SampleToFmTargetCapabilities c = sampleToFmTargetCapabilities(target);
  switch (destination) {
    case SampleToFmDestination::Ym2612Dac: return true;
    case SampleToFmDestination::SegaCdRf5c164: return c.segaCdPcm;
    case SampleToFmDestination::Pwm32x: return c.pwm32x;
  }
  return false;
}

unsigned sampleToFmDestinationBaseRate(SampleToFmDestination destination) noexcept {
  switch (destination) {
    case SampleToFmDestination::Ym2612Dac: return 44100;
    case SampleToFmDestination::SegaCdRf5c164: return 32552;  // 12.5 MHz / 384, rounded to Hz
    case SampleToFmDestination::Pwm32x: return 22020;
  }
  return 44100;
}

const char* sampleToFmTargetName(SampleToFmTarget target) noexcept {
  switch (target) {
    case SampleToFmTarget::MegaDrive: return "Mega Drive";
    case SampleToFmTarget::MegaDriveSegaCd: return "Mega Drive + Sega CD PCM";
    case SampleToFmTarget::MegaDrive32X: return "Mega Drive + 32X PWM";
    case SampleToFmTarget::MegaDriveSegaCd32X: return "Mega Drive + Sega CD PCM + 32X PWM";
  }
  return "Mega Drive";
}

const char* sampleToFmDestinationName(SampleToFmDestination destination) noexcept {
  switch (destination) {
    case SampleToFmDestination::Ym2612Dac: return "YM2612 channel-6 DAC";
    case SampleToFmDestination::SegaCdRf5c164: return "Sega CD RF5C164 PCM";
    case SampleToFmDestination::Pwm32x: return "32X PWM";
  }
  return "YM2612 channel-6 DAC";
}

const char* sampleTimbreClassName(SampleTimbreClass timbre) noexcept {
  switch (timbre) {
    case SampleTimbreClass::Auto: return "Auto";
    case SampleTimbreClass::GenericMelodic: return "Melodic";
    case SampleTimbreClass::PercussiveMelodic: return "Percussive Melodic (Mallet/Timpani)";
    case SampleTimbreClass::BowedString: return "Bowed String / Pad";
    case SampleTimbreClass::BrassWind: return "Brass / Wind";
    case SampleTimbreClass::PluckedKey: return "Plucked / Key";
    case SampleTimbreClass::OrganPad: return "Organ / Sustained";
    case SampleTimbreClass::SquareSynth: return "Square Synth";
    case SampleTimbreClass::PercussionDrum: return "Drum / Percussion";
    case SampleTimbreClass::NoiseEffect: return "Noise / FX";
  }
  return "Melodic";
}

std::size_t sampleToFmSourceCount(const play::AkaoBank& bank,
                                  std::span<const std::uint8_t> sourceImage) noexcept {
  std::size_t count = 0;
  const bool imageBacked = bank.sourceDriverId.empty() || isPsxDriverId(bank.sourceDriverId);
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    if (i < bank.genesisPatches.size()) {
      const config::GenesisPatch& voice = bank.genesisPatches[i];
      if (voice.kind == config::GenesisVoiceKind::Fm && voice.hasFm) continue;
    }
    if (i < bank.sourcePcm.size() && !bank.sourcePcm[i].pcm.empty()) {
      const unsigned rate = bank.sourcePcm[i].sampleRate > 0 ? bank.sourcePcm[i].sampleRate
                                                             : bank.articulations[i].storedRateHz;
      if (rate > 0) ++count;
      continue;
    }
    const play::AkaoArticulation& articulation = bank.articulations[i];
    if (!sourceImage.empty() && articulation.sourceBrrOffset > 0 &&
        articulation.sourceBrrBytes >= 18 &&
        static_cast<std::uint64_t>(articulation.sourceBrrOffset) + articulation.sourceBrrBytes <=
            sourceImage.size()) {
      ++count;
      continue;
    }
    if (!imageBacked || bank.samples.empty()) continue;
    const play::AkaoSampleCollection* collection = bank.collectionForArticulation(i);
    const std::uint8_t* data = collection != nullptr ? collection->samples.data() : bank.samples.data();
    const std::size_t size = collection != nullptr ? collection->samples.size() : bank.samples.size();
    const std::uint32_t dest = collection != nullptr ? collection->spuDest : bank.spuDest;
    if (data != nullptr && size >= 16 && articulation.spuStart >= dest &&
        articulation.spuStart - dest + 16 <= size) {
      ++count;
    }
  }
  return count;
}

SampleToFmAnalysis analyzeSampleToFm(const SampleToFmSource& source, const SampleToFmOptions& options) {
  SampleToFmAnalysis a;
  if (source.pcm.empty() || source.sampleRate == 0) {
    a.error = "source sample has no PCM data";
    return a;
  }
  if (source.sampleRate < 2000 || source.sampleRate > 384000) {
    a.error = "source sample rate is outside the supported range";
    return a;
  }
  PreparedSource prep = prepareSource(source, options);
  if (prep.fitTarget.empty()) {
    a.error = "source sample is silent";
    return a;
  }
  a.sourceRootKey = prep.sourceRootKey;
  a.rootKey = prep.fitKey;
  a.fundamentalHz = prep.effectiveF0;
  a.sourceSeconds = static_cast<double>(source.pcm.size()) / static_cast<double>(source.sampleRate);
  a.analysedSeconds = static_cast<double>(prep.fitTarget.size()) / kAnalysisRate;
  a.frames = static_cast<int>(prep.fitTarget.size());
  a.peak = signalPeak(prep.fitTarget);
  a.rms = signalRms(prep.fitTarget);
  a.envelope = envelopeOf(prep.fitTarget, kEnvelopePoints);
  const EnvelopeFeatures ef = measureEnvelope(prep.fitTarget, kAnalysisRate);
  a.attackMs = ef.attackSeconds * 1000.0;
  const std::size_t bodyStart = prep.fitTarget.size() >= 2048
                                    ? std::min(prep.fitTarget.size() - 2048, prep.fitTarget.size() / 5)
                                    : 0;
  const std::size_t bodyLen = std::min<std::size_t>(2048, prep.fitTarget.size() - bodyStart);
  std::vector<double> amps;
  evaluateHarmonicBins(prep.fitTarget, bodyStart, bodyLen, a.fundamentalHz, kAnalysisRate,
                       kNoiseHarmonics, amps);
  double ampPeak = 0.0;
  double harmonicPower = 0.0;
  for (double amp : amps) {
    ampPeak = std::max(ampPeak, amp);
    harmonicPower += 0.5 * amp * amp;
  }
  a.harmonics.assign(kFitHarmonics, 0.0f);
  for (int i = 0; i < kFitHarmonics && i < static_cast<int>(amps.size()); ++i) {
    a.harmonics[static_cast<std::size_t>(i)] =
        ampPeak > 1.0e-12 ? static_cast<float>(amps[static_cast<std::size_t>(i)] / ampPeak) : 0.0f;
  }
  // Total signal power in the analysed body, so the harmonic total can be a
  // meaningful share.  The Hann-window factor is included on both sides.
  double bodyPower = 0.0;
  double windowPower = 0.0;
  if (bodyLen > 1) {
    for (std::size_t i = 0; i < bodyLen; ++i) {
      const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) /
                                            static_cast<double>(bodyLen - 1));
      const double x = static_cast<double>(prep.fitTarget[bodyStart + i]) * w;
      bodyPower += x * x;
      windowPower += w * w;
    }
    const double meanW2 = windowPower / static_cast<double>(bodyLen);
    harmonicPower *= meanW2 * static_cast<double>(bodyLen);
    a.noiseRatio = bodyPower > 1.0e-12
                       ? std::clamp(1.0 - harmonicPower / bodyPower, 0.0, 1.0)
                       : 0.0;
  }
  double confidence = 0.0;
  if (source.rootKey < 0 && options.fitKey < 0) {
    const double hz = estimatePitchHz(prep.rawPitchTarget, kAnalysisRate, &confidence);
    if (hz > 0.0) confidence = std::max(confidence, 0.25);
  } else {
    confidence = 1.0;
  }
  a.pitchConfidence = confidence;

  // Spectral centroid over a Hann-windowed body slice (used for noise-rate matching).
  {
    const std::size_t nSpec = std::min<std::size_t>(512, prep.fitTarget.size());
    const std::size_t specStart = prep.fitTarget.size() > nSpec
                                      ? std::min(prep.fitTarget.size() - nSpec, prep.fitTarget.size() / 8)
                                      : 0;
    double weightedHz = 0.0;
    double magSum = 0.0;
    const int bins = static_cast<int>(nSpec / 2);
    for (int k = 1; k < bins; ++k) {
      double re = 0.0;
      double im = 0.0;
      const double freq = static_cast<double>(k) * kAnalysisRate / static_cast<double>(nSpec);
      if (freq > 20000.0) break;
      for (std::size_t i = 0; i < nSpec; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) /
                                              static_cast<double>(std::max<std::size_t>(1, nSpec - 1)));
        const double ang = -2.0 * kPi * static_cast<double>(k * i) / static_cast<double>(nSpec);
        const double x = static_cast<double>(prep.fitTarget[specStart + i]) * w;
        re += x * std::cos(ang);
        im += x * std::sin(ang);
      }
      const double mag = std::hypot(re, im);
      weightedHz += freq * mag;
      magSum += mag;
    }
    a.noiseCentroidHz = magSum > 1.0e-9 ? std::clamp(weightedHz / magSum, 110.0, 22050.0) : 2000.0;
  }

  // 100% square wave detector: compare odd/even harmonic distribution + crest flatness.
  {
    static constexpr std::array<double, kFitHarmonics> kIdealSquare{
        1.0, 0.0, 1.0 / 3.0, 0.0, 1.0 / 5.0, 0.0, 1.0 / 7.0, 0.0,
        1.0 / 9.0, 0.0, 1.0 / 11.0, 0.0, 1.0 / 13.0, 0.0, 1.0 / 15.0, 0.0};
    double dot = 0.0;
    double na = 0.0;
    double nb = 0.0;
    for (int i = 0; i < kFitHarmonics; ++i) {
      const double hv = static_cast<double>(a.harmonics[static_cast<std::size_t>(i)]);
      const double sv = kIdealSquare[static_cast<std::size_t>(i)];
      dot += hv * sv;
      na += hv * hv;
      nb += sv * sv;
    }
    const double sqCos = (na > 1.0e-12 && nb > 1.0e-12) ? (dot / std::sqrt(na * nb)) : 0.0;
    const double h0 = std::max(1.0e-6, static_cast<double>(a.harmonics[0]));
    const double h2 = static_cast<double>(a.harmonics[1]);
    const double h3 = static_cast<double>(a.harmonics[2]);
    const double h4 = static_cast<double>(a.harmonics[3]);
    const double h5 = static_cast<double>(a.harmonics[4]);
    const double h6 = static_cast<double>(a.harmonics[5]);
    const double h8 = static_cast<double>(a.harmonics[7]);
    const double evenRatio = std::sqrt(h2 * h2 + h4 * h4 + h6 * h6 + h8 * h8) / h0;
    const double h3Ratio = h3 / h0;
    const double h5Ratio = h5 / h0;
    double rmsToPeak = 0.0;
    if (bodyLen >= 32) {
      double bSum = 0.0;
      double bPeak = 0.0;
      for (std::size_t i = 0; i < bodyLen; ++i) {
        const double v = static_cast<double>(prep.fitTarget[bodyStart + i]);
        bSum += v * v;
        bPeak = std::max(bPeak, std::abs(v));
      }
      if (bPeak > 1.0e-6) rmsToPeak = std::sqrt(bSum / static_cast<double>(bodyLen)) / bPeak;
    }
    const double evenPenalty = std::clamp(1.0 - evenRatio / 0.35, 0.0, 1.0);
    const double crestScore = std::clamp((rmsToPeak - 0.65) / 0.25, 0.0, 1.0);
    a.squareScore = std::clamp(sqCos * 0.65 + evenPenalty * 0.20 + crestScore * 0.15, 0.0, 1.0);
    a.isSquareWave = !source.isDrum && a.pitchConfidence >= 0.65 && a.noiseRatio <= 0.22 &&
                     a.squareScore >= 0.80 && evenRatio <= 0.18 &&
                     h3Ratio >= 0.20 && h3Ratio <= 0.55 && h5Ratio >= 0.08 && rmsToPeak >= 0.75;
  }

  // Drum & pure-noise classification + best available destination for the target.
  a.isDrumLike = source.isDrum ||
                 (!source.looped && a.sourceSeconds <= 0.45 && a.attackMs <= 20.0 &&
                  (a.pitchConfidence < 0.35 || a.noiseRatio >= 0.45));
  a.isNoiseLike = !a.isSquareWave && a.noiseRatio >= 0.60 && a.pitchConfidence < 0.30;
  if (sampleToFmDestinationAvailable(options.target, SampleToFmDestination::SegaCdRf5c164)) {
    a.recommendedDestination = SampleToFmDestination::SegaCdRf5c164;
  } else if (sampleToFmDestinationAvailable(options.target, SampleToFmDestination::Pwm32x)) {
    a.recommendedDestination = SampleToFmDestination::Pwm32x;
  } else {
    a.recommendedDestination = SampleToFmDestination::Ym2612Dac;
  }
  if (a.isSquareWave) {
    a.recommendedMode = SampleToFmMode::PsgTone;
  } else if (a.isDrumLike) {
    a.recommendedMode = SampleToFmMode::DacCopy;
  } else if (a.isNoiseLike) {
    a.recommendedMode = SampleToFmMode::PsgNoise;
  } else {
    a.recommendedMode = SampleToFmMode::FmRebuild;
  }

  // Early-attack transient ratio (first 20 ms vs 45..120 ms body) and DSP timbre family
  // classification (timpani/marimba mallet snap vs slow bowed strings vs brass vs pluck).
  {
    const std::size_t nEarly = std::min<std::size_t>(
        prep.fitTarget.size(), static_cast<std::size_t>(0.022 * kAnalysisRate));
    const std::size_t bodyStartT = std::min<std::size_t>(
        prep.fitTarget.size(), static_cast<std::size_t>(0.045 * kAnalysisRate));
    const std::size_t bodyEndT = std::min<std::size_t>(
        prep.fitTarget.size(), static_cast<std::size_t>(0.160 * kAnalysisRate));
    auto rmsRange = [&](std::size_t lo, std::size_t hi) {
      if (hi <= lo) return 0.0;
      double s = 0.0;
      for (std::size_t i = lo; i < hi; ++i) {
        const double v = static_cast<double>(prep.fitTarget[i]);
        s += v * v;
      }
      return std::sqrt(s / static_cast<double>(hi - lo));
    };
    auto diffEnergyRange = [&](std::size_t lo, std::size_t hi) {
      if (hi <= lo + 1) return 0.0;
      double s = 0.0;
      for (std::size_t i = lo + 1; i < hi; ++i) {
        const double d = static_cast<double>(prep.fitTarget[i]) - static_cast<double>(prep.fitTarget[i - 1]);
        s += d * d;
      }
      return std::sqrt(s / static_cast<double>(hi - lo - 1));
    };
    const double earlyRms = rmsRange(0, nEarly);
    const double bodyRms = rmsRange(bodyStartT, bodyEndT);
    const double earlyHf = diffEnergyRange(0, nEarly) / std::max(1.0e-5, earlyRms);
    const double bodyHf = diffEnergyRange(bodyStartT, bodyEndT) / std::max(1.0e-5, bodyRms);
    const double ampRatio = earlyRms / std::max(1.0e-5, bodyRms);
    const double hfRatio = earlyHf / std::max(1.0e-5, bodyHf);
    a.attackTransientRatio = std::clamp(0.55 * ampRatio + 0.45 * hfRatio, 0.2, 12.0);

    double upperHarm = 0.0;
    for (std::size_t i = 4; i < a.harmonics.size(); ++i) {
      upperHarm += static_cast<double>(a.harmonics[i]);
    }
    const double upperShare = upperHarm / std::max(1.0e-5, static_cast<double>(a.harmonics[0]));
    if (a.isSquareWave) {
      a.detectedTimbre = SampleTimbreClass::SquareSynth;
    } else if (a.isDrumLike) {
      a.detectedTimbre = SampleTimbreClass::PercussionDrum;
    } else if (a.isNoiseLike) {
      a.detectedTimbre = SampleTimbreClass::NoiseEffect;
    } else if (a.attackMs <= 16.0 && ef.sustainRatio < 0.60 &&
               (a.attackTransientRatio >= 1.55 || hfRatio >= 1.45)) {
      a.detectedTimbre = SampleTimbreClass::PercussiveMelodic;
    } else if (a.attackMs >= 32.0 && ef.sustainRatio >= 0.45) {
      a.detectedTimbre = SampleTimbreClass::BowedString;
    } else if (a.attackMs <= 28.0 && ef.sustainRatio >= 0.55 && upperShare >= 1.35) {
      a.detectedTimbre = SampleTimbreClass::BrassWind;
    } else if (a.attackMs <= 18.0 && ef.sustainRatio < 0.55) {
      a.detectedTimbre = SampleTimbreClass::PluckedKey;
    } else if (ef.sustainRatio >= 0.72) {
      a.detectedTimbre = SampleTimbreClass::OrganPad;
    } else {
      a.detectedTimbre = SampleTimbreClass::GenericMelodic;
    }
  }

  a.valid = true;
  char buf[256];
  std::snprintf(buf, sizeof buf, "%.2f s, %.1f Hz (MIDI %d), %.0f%% harmonic",
                a.analysedSeconds, a.fundamentalHz, a.rootKey, (1.0 - a.noiseRatio) * 100.0);
  a.summary = buf;
  if (a.recommendedMode == SampleToFmMode::PsgTone) {
    a.recommendation = "Detected 100% square wave: recommended SN76489 PSG Tone channel.";
  } else if (a.recommendedMode == SampleToFmMode::DacCopy) {
    a.recommendation = std::string("Drum/percussion detected: recommended ") +
                       sampleToFmDestinationName(a.recommendedDestination) + ".";
  } else if (a.recommendedMode == SampleToFmMode::PsgNoise) {
    a.recommendation = "Noise-dominant sample: recommended 2-channel PSG Noise (Noise + silent Tone 3 clock).";
  } else if (a.analysedSeconds < 0.08) {
    a.recommendation = "Short hit: FM Rebuild is fast; DAC Copy may keep more of the attack.";
  } else {
    a.recommendation = "Pitched material: try FM Rebuild across the algorithms, then compare the residual.";
  }
  return a;
}

SampleToFmDacResult convertSampleToYmDac(const SampleToFmSource& source, const SampleToFmOptions& options) {
  SampleToFmDacResult r;
  r.destination = options.destination;
  if (source.pcm.empty() || source.sampleRate == 0) {
    r.error = "source sample has no PCM data";
    return r;
  }
  if (!sampleToFmDestinationAvailable(options.target, options.destination)) {
    r.error = std::string(sampleToFmDestinationName(options.destination)) +
              " is not available on the selected target";
    return r;
  }
  const unsigned destRate = sampleToFmDestinationBaseRate(options.destination);
  r.sampleRate = destRate;
  r.rootKey = source.rootKey >= 0 ? source.rootKey : (options.fitKey >= 0 ? options.fitKey : 60);
  const double step = static_cast<double>(source.sampleRate) / static_cast<double>(destRate);
  const std::size_t frames = static_cast<std::size_t>(
      std::max(0.0, std::floor(static_cast<double>(source.pcm.size() - 1) / step)) + 1.0);
  if (frames == 0) {
    r.error = "source sample is too short";
    return r;
  }
  std::vector<float> converted;
  converted.reserve(frames);
  Rng rng(options.dacSeed == 0 ? 0x2612u : options.dacSeed);
  const double jitter = options.dacJitter ? std::clamp(options.dacJitterAmount, 0.0, 1.0) : 0.0;
  const double last = static_cast<double>(source.pcm.size() - 1);
  for (std::size_t i = 0; i < frames; ++i) {
    double pos = static_cast<double>(i) * step;
    if (jitter > 0.0) {
      // Deterministic sub-sample timing wobble, bounded to a quarter frame.
      pos += (rng.next01() * 2.0 - 1.0) * jitter * 0.25 * step;
    }
    pos = std::clamp(pos, 0.0, last);
    const std::size_t i0 = static_cast<std::size_t>(pos);
    const std::size_t i1 = std::min(source.pcm.size() - 1, i0 + 1);
    const double f = pos - static_cast<double>(i0);
    converted.push_back(static_cast<float>(
        (static_cast<double>(source.pcm[i0]) * (1.0 - f) + static_cast<double>(source.pcm[i1]) * f) /
        32768.0));
  }
  double peak = signalPeak(converted);
  if (options.dacNormalize && peak > 1.0e-9) {
    normalizeInPlace(converted, 0.90);
    peak = signalPeak(converted);
  }
  r.pcm.resize(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    double v = static_cast<double>(converted[i]);
    double q = v;
    if (options.destination == SampleToFmDestination::Ym2612Dac) {
      if (options.dacQuantize) {
        double dither = 0.0;
        if (jitter > 0.0) dither = (rng.next01() - rng.next01()) * jitter * 0.5 / 128.0;
        q = std::clamp(static_cast<double>(std::lround((v + dither) * 127.0)), -128.0, 127.0) / 128.0;
      }
    } else if (options.destination == SampleToFmDestination::SegaCdRf5c164) {
      double dither = 0.0;
      if (jitter > 0.0) dither = (rng.next01() - rng.next01()) * jitter * 0.5 / 127.0;
      q = std::clamp(static_cast<double>(std::lround((v + dither) * 127.0)), -127.0, 127.0) / 127.0;
    } else {
      // 32X PWM is a 12-bit duty stream; quantise to 12 signed bits at source.
      q = std::clamp(static_cast<double>(std::lround(v * 2047.0)), -2048.0, 2047.0) / 2048.0;
    }
    switch (options.destination) {
      case SampleToFmDestination::Ym2612Dac: {
        const int value = std::clamp(static_cast<int>(std::lround(q * 128.0)), -128, 127);
        r.pcm[i] = static_cast<std::int16_t>(value * 256);
        break;
      }
      case SampleToFmDestination::SegaCdRf5c164: {
        const int value = std::clamp(static_cast<int>(std::lround(q * 127.0)), -127, 127);
        r.pcm[i] = static_cast<std::int16_t>(value * 256);
        break;
      }
      case SampleToFmDestination::Pwm32x: {
        const int value = std::clamp(static_cast<int>(std::lround(q * 2048.0)), -2048, 2047);
        r.pcm[i] = static_cast<std::int16_t>(value * 16);
        break;
      }
    }
  }
  r.peak = signalPeak(converted);
  r.rms = signalRms(converted);
  // A DAC row is one-shot unless its SOURCE sample actually carries a loop.  The batch
  // path used to borrow the selected row's Loop checkbox for every job, which made a
  // non-looping drum follow whatever row happened to be selected before "Auto Convert
  // All".  Requiring source.looped here keeps that policy at the conversion boundary too.
  const bool wantLoop = options.dacLoop && source.looped;
  const std::uint32_t srcStart = wantLoop && options.dacLoopStart != 0
                                     ? options.dacLoopStart
                                     : source.loopStart;
  const std::uint32_t srcEnd = wantLoop && options.dacLoopEnd != 0
                                   ? options.dacLoopEnd
                                   : (source.loopEnd != 0 ? source.loopEnd : static_cast<std::uint32_t>(source.pcm.size()));
  if (wantLoop) {
    const std::uint32_t start = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(frames, static_cast<std::uint64_t>(std::llround(srcStart / step))));
    const std::uint32_t end = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(frames, static_cast<std::uint64_t>(std::llround(srcEnd / step))));
    if (end > start + 16u) {
      r.looped = true;
      r.loopStart = start;
      r.loopEnd = end;
    }
  }
  if (!r.looped) {
    r.loopStart = 0;
    r.loopEnd = static_cast<std::uint32_t>(frames);
  }
  switch (options.destination) {
    case SampleToFmDestination::Ym2612Dac:
      r.encodedBytes = frames;
      break;
    case SampleToFmDestination::SegaCdRf5c164:
      r.encodedBytes = frames + 1u;
      break;
    case SampleToFmDestination::Pwm32x:
      r.encodedBytes = frames * 4u;
      break;
  }
  char buf[256];
  std::snprintf(buf, sizeof buf, "%u Hz, %zu frames, %zu bytes%s%s",
                destRate, frames, r.encodedBytes, r.looped ? ", looped" : ", one-shot",
                options.dacJitter ? ", jitter on" : "");
  r.summary = buf;
  r.ok = true;
  return r;
}

SampleToFmPsgResult convertSampleToPsg(const SampleToFmSource& source, const SampleToFmOptions& options) {
  SampleToFmPsgResult out;
  if (source.pcm.empty() || source.sampleRate == 0) {
    out.error = "source sample has no PCM data";
    return out;
  }
  const SampleToFmAnalysis analysis = analyzeSampleToFm(source, options);
  if (!analysis.valid) {
    out.error = analysis.error.empty() ? "sample analysis failed" : analysis.error;
    return out;
  }
  PreparedSource prep = prepareSource(source, options);
  if (prep.fitTarget.size() < 64) {
    out.error = "sample is too short for PSG conversion";
    return out;
  }
  const EnvelopeFeatures env = measureEnvelope(prep.fitTarget, kAnalysisRate);

  config::GenesisPatch patch;
  patch.hasFm = false;
  patch.psgEnvActive = true;
  patch.psgAttackSec = static_cast<float>(std::clamp(env.attackSeconds, 0.0, 0.5));
  patch.psgDecaySec = static_cast<float>(std::clamp(env.decaySeconds, 0.005, 1.5));
  patch.psgSustainLevel = static_cast<float>(std::clamp(env.sustainRatio, 0.02, 1.0));
  patch.psgSustainDecaySec = env.tailDecayDb > 1.5
                                 ? static_cast<float>(std::clamp(env.decaySeconds * 2.0, 0.05, 4.0))
                                 : 0.0f;
  patch.psgReleaseSec = static_cast<float>(
      prep.hasExplicitRelease ? std::clamp(prep.sourceReleaseSeconds, 0.008, 2.0) : 0.06);
  // GenesisRenderer renders PCM at kMasterScale=0.5 and PSG at 0.5 * (2304/8192).
  constexpr double kPsgNominalScale = 0.5 * (2304.0 / 8192.0);
  patch.psgGain = std::clamp((prep.sourceUnnormRms * 0.5) / std::max(1.0e-5, kPsgNominalScale), 0.15, 1.0);

  const bool isNoise = options.mode == SampleToFmMode::PsgNoise;
  if (!isNoise) {
    patch.kind = config::GenesisVoiceKind::PsgTone;
    patch.sourceChannel = -1;
    patch.psgNoiseControl = 0;
    patch.psgPitchOffsetCents = prep.detectedPitchOffsetCents;
    char buf[160];
    std::snprintf(buf, sizeof buf, "PSG Square Tone (offset %+d ct, gain %.2f)",
                  patch.psgPitchOffsetCents, patch.psgGain);
    out.summary = buf;
  } else {
    patch.kind = config::GenesisVoiceKind::PsgNoise;
    patch.sourceChannel = 3;
    bool periodic = false;
    if (options.psgNoiseTypeOverride == 1) periodic = false;
    else if (options.psgNoiseTypeOverride == 2) periodic = true;
    else periodic = analysis.pitchConfidence >= 0.35 && analysis.noiseCentroidHz < 2200.0;
    patch.psgNoiseControl = periodic ? 0x03u : 0x07u;  // NF=3: clocked by silent Tone 3!

    std::uint16_t bestPeriod = 16;
    if (periodic) {
      const double targetTone3Hz = std::clamp(prep.effectiveF0 * 8.0, 110.0, 55000.0);
      bestPeriod = static_cast<std::uint16_t>(
          std::clamp<long>(std::lround(kPsgClock / (32.0 * targetTone3Hz)), 1L, 1023L));
    } else {
      // Sweep SN76489 10-bit Tone 3 periods and match the target's 8-band log-energy profile + centroid.
      const auto bandProfile = [](const std::vector<float>& sig) {
        constexpr std::size_t kN = 512;
        const std::size_t n = std::min(kN, sig.size());
        std::array<double, 8> bands{};
        double weighted = 0.0;
        double sumMag = 0.0;
        for (std::size_t k = 1; k < n / 2; ++k) {
          const double hz = static_cast<double>(k) * kAnalysisRate / static_cast<double>(n);
          if (hz > 20000.0) break;
          double re = 0.0, im = 0.0;
          for (std::size_t i = 0; i < n; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) /
                                                  static_cast<double>(std::max<std::size_t>(1, n - 1)));
            const double ang = -2.0 * kPi * static_cast<double>(k * i) / static_cast<double>(n);
            const double x = static_cast<double>(sig[i]) * w;
            re += x * std::cos(ang);
            im += x * std::sin(ang);
          }
          const double mag = std::hypot(re, im);
          const int b = std::clamp(static_cast<int>(std::log2(std::max(110.0, hz) / 110.0)), 0, 7);
          bands[static_cast<std::size_t>(b)] += mag * mag;
          weighted += hz * mag;
          sumMag += mag;
        }
        double norm = 0.0;
        for (double v : bands) norm += v;
        if (norm > 1.0e-12) {
          for (double& v : bands) v = std::sqrt(v / norm);
        }
        const double centroid = sumMag > 1.0e-9 ? weighted / sumMag : 2000.0;
        return std::pair{bands, centroid};
      };
      const auto [targetBands, targetCentroid] = bandProfile(prep.fitTarget);
      static constexpr std::array<double, 20> kCandidateHz{
          140.0, 200.0, 280.0, 400.0, 560.0, 800.0, 1100.0, 1500.0, 2100.0, 2900.0,
          3800.0, 5000.0, 6500.0, 8200.0, 10500.0, 13000.0, 16000.0, 19500.0, 24000.0, 30000.0};
      double bestErr = std::numeric_limits<double>::max();
      for (double hz : kCandidateHz) {
        const std::uint16_t period = static_cast<std::uint16_t>(
            std::clamp<long>(std::lround(kPsgClock / (32.0 * hz)), 1L, 1023L));
        const double shiftHz = kPsgClock / (16.0 * static_cast<double>(period));
        std::vector<float> testSig(512, 0.0f);
        std::uint16_t lfsr = 0x8000u;
        double phase = 0.0;
        const double dt = shiftHz / kAnalysisRate;
        for (std::size_t i = 0; i < testSig.size(); ++i) {
          phase += dt;
          if (phase >= 1.0) {
            phase -= std::floor(phase);
            const unsigned fb = (lfsr & 1u) ^ ((lfsr >> 3) & 1u);
            lfsr = static_cast<std::uint16_t>((lfsr >> 1) | (fb << 15));
          }
          testSig[i] = (lfsr & 1u) != 0 ? 1.0f : -1.0f;
        }
        const auto [candBands, candCentroid] = bandProfile(testSig);
        double bandErr = 0.0;
        for (int b = 0; b < 8; ++b) {
          const double d = targetBands[static_cast<std::size_t>(b)] - candBands[static_cast<std::size_t>(b)];
          bandErr += d * d;
        }
        const double centErr = std::abs(std::log2(std::max(110.0, candCentroid) /
                                                  std::max(110.0, targetCentroid)));
        const double err = bandErr + 0.35 * centErr;
        if (err < bestErr) {
          bestErr = err;
          bestPeriod = period;
        }
      }
    }
    patch.psgNoiseHz = kPsgClock / (32.0 * static_cast<double>(bestPeriod));
    out.tone3Period = bestPeriod;
    out.tone3Hz = patch.psgNoiseHz;
    char buf[192];
    std::snprintf(buf, sizeof buf, "PSG %s Noise + silent Tone 3 (period %u, %.0f Hz)",
                  periodic ? "Periodic" : "White",
                  static_cast<unsigned>(bestPeriod), patch.psgNoiseHz);
    out.summary = buf;
  }

  // Render preview through the real GenesisRenderer so audition & chart match playback.
  SampleToFmAuditionRequest req;
  req.kind = SampleToFmAuditionRequest::Kind::PsgPatch;
  req.key = prep.fitKey;
  req.sampleRate = 44100;
  req.psgPatch = patch;
  const play::AkaoBank auditionBank = makeSampleToFmAuditionBank(req);
  play::HubSchedule sched;
  sched.ticksPerQuarter = 48;
  hub::HubTempoPoint tp;
  tp.tick = 0;
  tp.bpm = 120.0;
  sched.tempoMap.push_back(tp);
  play::ScheduleTrack tr;
  play::ScheduleNote note;
  note.startTick = 0;
  note.durationTicks = static_cast<std::int32_t>(std::max<long>(12L, std::lround(analysis.analysedSeconds * 96.0)));
  note.pitch = static_cast<double>(prep.fitKey);
  note.velocity = 1.0;
  note.program = 0;
  tr.notes.push_back(note);
  sched.tracks.push_back(tr);
  sched.lengthTicks = note.durationTicks + 24;

  play::GenesisRendererConfig cfg;
  cfg.sampleRate = 44100;
  cfg.oversample = 2;
  cfg.targetDriver = "genesis";
  play::GenesisRenderer renderer(cfg, auditionBank);
  std::string cfgError;
  if (renderer.configureFromPlan(sched, &cfgError)) {
    const std::size_t totalFrames = std::min<std::size_t>(
        static_cast<std::size_t>(44100.0 * std::max(0.15, analysis.analysedSeconds + 0.12)),
        static_cast<std::size_t>(44100 * 3));
    std::vector<float> left(totalFrames, 0.0f);
    std::vector<float> right(totalFrames, 0.0f);
    renderer.render(left.data(), right.data(), totalFrames);
    out.renderedPcm.resize(totalFrames);
    for (std::size_t i = 0; i < totalFrames; ++i) {
      out.renderedPcm[i] = static_cast<std::int16_t>(
          std::clamp<long>(std::lround(static_cast<double>(left[i]) * 32767.0), -32768L, 32767L));
    }
    const TargetFeatures tf =
        targetFeaturesOf(prep.fitTarget, prep.fitKey, patch.psgPitchOffsetCents);
    out.score = scoreSignals(tf, left, options).total;
  }

  out.patch = std::move(patch);
  out.previewRate = 44100;
  out.previewKey = prep.fitKey;
  out.ok = true;
  return out;
}

SampleToFmResult convertSampleToFm(const SampleToFmSource& source, const SampleToFmOptions& options,
                                   const SampleToFmProgress& progress,
                                   std::atomic<bool>* cancel) {
  const auto clockStart = std::chrono::steady_clock::now();
  SampleToFmResult result;
  result.source = source;
  result.options = options;
  result.analysis = analyzeSampleToFm(source, options);
  if (!result.analysis.valid) {
    result.error = result.analysis.error.empty() ? "sample analysis failed" : result.analysis.error;
    return result;
  }
  // DAC copy is always cheap and is also useful beside an FM result.
  result.dac = convertSampleToYmDac(source, options);
  if (options.mode == SampleToFmMode::DacCopy) {
    if (!result.dac.ok) {
      result.error = result.dac.error;
      return result;
    }
    result.ok = true;
    result.elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - clockStart).count();
    return result;
  }
  if (options.mode == SampleToFmMode::PsgTone || options.mode == SampleToFmMode::PsgNoise) {
    result.psg = convertSampleToPsg(source, options);
    result.ok = result.psg.ok;
    if (!result.ok) result.error = result.psg.error;
    result.elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - clockStart).count();
    if (progress) progress(1, 1, "Done");
    return result;
  }
  PreparedSource prep = prepareSource(source, options);
  if (prep.fitTarget.size() < 64) {
    result.error = "sample is too short for FM fitting";
    return result;
  }
  TargetFeatures tf =
      targetFeaturesOf(prep.fitTarget, prep.fitKey, prep.detectedPitchOffsetCents);
  tf.envelopeFeatures.releaseSeconds = prep.sourceReleaseSeconds;
  tf.envelopeFeatures.hasExplicitRelease = prep.hasExplicitRelease;
  Evaluator evaluator;
  evaluator.target = tf;
  evaluator.options = options;
  evaluator.targetKey_ = prep.fitKey;
  evaluator.options.fitKey = prep.fitKey;
  evaluator.evalFrames = std::min<std::size_t>(prep.fitTarget.size(),
                                               static_cast<std::size_t>(0.36 * kAnalysisRate));
  evaluator.evalFrames = std::max<std::size_t>(evaluator.evalFrames, 512);
  evaluator.evalFrames = std::min<std::size_t>(evaluator.evalFrames, prep.fitTarget.size());
  int algorithmMask = options.algorithmMask & 0xFF;
  if (algorithmMask == 0) algorithmMask = 0xFF;
  int algorithms = 0;
  for (int a = 0; a < 8; ++a) {
    if ((algorithmMask & (1 << a)) != 0) ++algorithms;
  }
  if (algorithms <= 0) {
    result.error = "no algorithms selected";
    return result;
  }
  const int screenPerAlg = std::clamp(options.screenCandidates * 20, 128, 2400);
  const int ilsStarts = std::clamp(options.refineBudget, 12, 96);
  const int finalSweeps = std::clamp(options.refineRounds * 3, 2, 8);
  const int totalUnits = algorithms * (options.fitAttackSustain ? 3 : 2) +
                         (options.fitTimeMorph ? algorithms : 0);
  int done = 0;
  auto reportProgress = [&](const char* stage, bool force = false) {
    if (progress && (force || true)) progress(done, std::max(1, totalUnits), stage);
  };

  // Stage A: Extract a clean folded sustain-loop cycle and run BPS_Engine's
  // 4-stage integer YM2612 single-cycle optimizer across enabled algorithms.
  const double periodSamples = std::clamp(kAnalysisRate / std::max(20.0, tf.f0), 6.0, 2048.0);
  std::size_t sustainStart = prep.fitTarget.size() / 4;
  if (source.looped && source.loopEnd > source.loopStart && source.sampleRate > 0) {
    const double semitones = static_cast<double>(prep.fitKey - prep.sourceRootKey) +
                             static_cast<double>(source.fineTuneCents) / 100.0;
    const double step = (static_cast<double>(source.sampleRate) / kAnalysisRate) *
                        std::pow(2.0, semitones / 12.0);
    if (step > 0.0) {
      const std::size_t mappedLoop = static_cast<std::size_t>(std::llround(source.loopStart / step));
      if (mappedLoop + static_cast<std::size_t>(periodSamples) < prep.fitTarget.size()) {
        sustainStart = mappedLoop;
      }
    }
  }
  const std::size_t sustainAvail = prep.fitTarget.size() > sustainStart
                                       ? prep.fitTarget.size() - sustainStart
                                       : prep.fitTarget.size();
  const std::vector<double> sustainCycle =
      extractFoldedCycle(prep.fitTarget, sustainStart,
                         std::min<std::size_t>(sustainAvail, static_cast<std::size_t>(periodSamples * 8.0) + 16),
                         periodSamples, 64);

  CycleFitConfig cycleCfg;
  cycleCfg.algorithmMask = algorithmMask;
  cycleCfg.allowMul0 = true;
  cycleCfg.fitFeedback = options.fitFeedback;
  cycleCfg.fitDetune = options.fitDetune;
  cycleCfg.screenPerAlgorithm = screenPerAlg;
  cycleCfg.poolSize = 20;
  cycleCfg.ilsStarts = ilsStarts;
  cycleCfg.ilsSweeps = 2;
  cycleCfg.ilsTlStep = 4;
  cycleCfg.finalSweeps = finalSweeps;
  cycleCfg.points = 128;
  cycleCfg.harmonicWeight = std::max(0.1, options.harmonicWeight);
  cycleCfg.waveformWeight = std::max(0.0, options.waveformWeight);
  cycleCfg.seed = options.dacSeed == 0 ? 0x2612u : options.dacSeed;

  reportProgress("Fitting sustain-loop timbre", true);
  const CycleFitResult cycleFit = fitCycleToFm(sustainCycle, cycleCfg, cancel);
  if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
    result.error = "cancelled";
    return result;
  }
  evaluator.evaluations += cycleFit.evaluations;
  done += algorithms;
  reportProgress("Fitting attack and envelopes", true);

  std::vector<std::pair<double, config::FmPatch>> perAlgorithmBest(8);
  for (int a = 0; a < 8; ++a) perAlgorithmBest[static_cast<std::size_t>(a)].first = -1.0;

  // Stage B: Attack + sustain-loop carrier & modulator envelope fitting.
  const std::size_t atkLen = std::min<std::size_t>(
      prep.fitTarget.size(),
      std::max<std::size_t>(static_cast<std::size_t>(periodSamples * 2.0),
                            static_cast<std::size_t>(0.045 * kAnalysisRate)));
  std::vector<double> atkHarmonics;
  std::vector<double> susHarmonics;
  evaluateHarmonicBins(prep.fitTarget, 0, atkLen, tf.f0, kAnalysisRate, kFitHarmonics, atkHarmonics);
  evaluateHarmonicBins(prep.fitTarget, sustainStart,
                       std::min<std::size_t>(2048, sustainAvail), tf.f0, kAnalysisRate,
                       kFitHarmonics, susHarmonics);
  auto brightnessOf = [](const std::vector<double>& h) {
    double num = 0.0, den = 0.0;
    for (std::size_t i = 0; i < h.size(); ++i) {
      const double e = h[i] * h[i];
      num += e * static_cast<double>(i + 1);
      den += e;
    }
    return den > 1.0e-12 ? num / den : 1.0;
  };
  const double attackBrightnessRatio = brightnessOf(atkHarmonics) / std::max(0.5, brightnessOf(susHarmonics));
  const bool brightAttack = attackBrightnessRatio > 1.18;
  const SampleTimbreClass effectiveTimbre =
      options.timbreHint != SampleTimbreClass::Auto ? options.timbreHint
                                                    : result.analysis.detectedTimbre;
  const bool isPercussiveMelodic = effectiveTimbre == SampleTimbreClass::PercussiveMelodic;
  const bool isBowedString = effectiveTimbre == SampleTimbreClass::BowedString;
  if (isPercussiveMelodic) {
    evaluator.options.attackWeight = std::max(evaluator.options.attackWeight, 1.10);
  } else if (isBowedString) {
    evaluator.options.envelopeWeight = std::max(evaluator.options.envelopeWeight, 0.90);
  }

  for (const CycleFitCandidate& cf : cycleFit.perAlgorithm) {
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
      result.error = "cancelled";
      return result;
    }
    const int algorithm = cf.algorithm & 7;
    config::FmPatch baseCf = cf.patch;
    baseCf.pitchOffsetCents = prep.detectedPitchOffsetCents;
    config::FmPatch bestPatch = baseCf;
    applyEnvelopeFit(bestPatch, tf.envelopeFeatures, tf.keyCode,
                     isBowedString ? 5 : (isPercussiveMelodic ? 6 : 1), options.fitEnvelope);

    if (options.fitAttackSustain) {
      const std::uint8_t carriers = kAlgorithmCarrierMask[algorithm];
      // Carrier template: hold sustain flat on sustained loops; otherwise follow measured decay.
      const bool flatLoop = source.looped && tf.envelopeFeatures.tailDecayDb < 2.0 &&
                            tf.envelopeFeatures.sustainRatio > 0.72;
      if (flatLoop && options.fitEnvelope) {
        for (int op = 0; op < 4; ++op) {
          if ((carriers & (1u << op)) == 0) continue;
          auto& o = bestPatch.operators[static_cast<std::size_t>(op)];
          o.decayRate = 0;
          o.sustainLevel = 0;
          o.sustainRate = 0;
        }
      }

      // Modulator attack->sustain envelope: start brighter at TL_attack and decay by
      // SL * 3 dB (approx SL * 4 TL steps) to land on the fitted sustain-loop TL.
      if (brightAttack && !isBowedString && options.fitEnvelope) {
        const int drAttack = std::clamp(
            nearestDecayRate(std::max(0.012, tf.envelopeFeatures.decaySeconds *
                                                 (isPercussiveMelodic ? 0.35 : 0.65)),
                             isPercussiveMelodic ? 10 : 4, tf.keyCode),
            isPercussiveMelodic ? 16 : 4, 28);
        for (int op = 0; op < 4; ++op) {
          if ((carriers & (1u << op)) != 0) continue;
          auto& o = bestPatch.operators[static_cast<std::size_t>(op)];
          if (o.totalLevel >= 110) continue;
          const int tlSus = o.totalLevel;
          const int boostSteps =
              std::clamp(static_cast<int>(std::lround((attackBrightnessRatio - 1.0) *
                                                      (isPercussiveMelodic ? 14.0 : 10.0))),
                         2, isPercussiveMelodic ? 22 : 14);
          const int tlAtk = std::max(std::min(tlSus, 10), tlSus - boostSteps);
          const int sl = std::clamp((tlSus - tlAtk + 2) / 4, isPercussiveMelodic ? 6 : 1, 14);
          o.totalLevel = static_cast<std::uint8_t>(tlAtk);
          o.attackRate = 31;
          o.decayRate = static_cast<std::uint8_t>(drAttack);
          o.sustainLevel = static_cast<std::uint8_t>(sl);
          o.sustainRate = 0;
        }
      }

      Score bestScore = evaluator.evaluate(bestPatch);
      // Try alternative envelope templates (bright pluck, fast mod decay, bowed string, mallet snap).
      for (int tmpl : {0, 1, 2, 3, 4, 5, 6}) {
        if (isBowedString && (tmpl == 0 || tmpl == 2 || tmpl == 3 || tmpl == 6)) continue;
        config::FmPatch trial = baseCf;
        applyEnvelopeFit(trial, tf.envelopeFeatures, tf.keyCode, tmpl, options.fitEnvelope);
        const Score s = evaluator.evaluate(trial);
        if (s.total > bestScore.total + 1.0e-6) {
          bestScore = s;
          bestPatch = trial;
        }
      }
      // For percussive melodic hits (timpani, marimba, xylophone, bells), explicitly search
      // a short high-MUL mallet-knock transient on an available modulator so the initial wooden
      // or beater snap pops cleanly before dropping out into the resonant fundamental body.
      if (isPercussiveMelodic && options.fitEnvelope) {
        for (int op = 0; op < 4; ++op) {
          if ((carriers & (1u << op)) != 0) continue;
          const int baseMul = bestPatch.operators[static_cast<std::size_t>(op)].mul;
          for (int snapMul : {baseMul, 2, 3, 4, 5, 7}) {
            for (int snapTl : {14, 22, 30}) {
              for (int snapDr : {18, 22, 26}) {
                config::FmPatch trial = bestPatch;
                auto& o = trial.operators[static_cast<std::size_t>(op)];
                o.mul = static_cast<std::uint8_t>(snapMul & 15);
                o.totalLevel = static_cast<std::uint8_t>(snapTl);
                o.attackRate = 31;
                o.decayRate = static_cast<std::uint8_t>(snapDr);
                o.sustainLevel = 14;
                o.sustainRate = 8;
                const Score s = evaluator.evaluate(trial);
                if (s.total > bestScore.total + 1.0e-6) {
                  bestScore = s;
                  bestPatch = trial;
                }
              }
            }
          }
        }
      }
      // Feedback is part of the cadence, not only the steady-state timbre: it
      // sharpens the attack and shortens the audible decay on algorithms where
      // operator 1 feeds back.  For bowed strings, cap feedback <= 3 so strings
      // stay warm and smooth instead of turning into brassy sawtooth buzz.
      if (options.fitFeedback) {
        const int maxFb = isBowedString ? 3 : 7;
        if (isBowedString && bestPatch.feedback > 3u) {
          bestPatch.feedback = 2u;
          bestScore = evaluator.evaluate(bestPatch);
        }
        for (int fb = 0; fb <= maxFb; ++fb) {
          if (fb == bestPatch.feedback) continue;
          config::FmPatch trial = bestPatch;
          trial.feedback = static_cast<std::uint8_t>(fb);
          const Score s = evaluator.evaluate(trial);
          if (s.total > bestScore.total + 1.0e-6) {
            bestScore = s;
            bestPatch = trial;
          }
        }
      }
      // Coordinate polish on modulator TL/DR/SL and carrier AR/DR/SL.
      for (int op = 0; op < 4; ++op) {
        const bool carrier = (carriers & (1u << op)) != 0u;
        if (!carrier) {
          const int origTl = static_cast<int>(bestPatch.operators[static_cast<std::size_t>(op)].totalLevel);
          const int minTrialTl = std::min(origTl, 12);
          for (int delta : {-12, -6, 6, 12}) {
            config::FmPatch trial = bestPatch;
            auto& o = trial.operators[static_cast<std::size_t>(op)];
            o.totalLevel = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(o.totalLevel) + delta, minTrialTl, 127));
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int dr : {0, 2, 4, 8, 12, 16, 20, 24, 28, 31}) {
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].decayRate = static_cast<std::uint8_t>(dr);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int sl : {0, 2, 4, 7, 10, 12, 15}) {
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].sustainLevel = static_cast<std::uint8_t>(sl);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          // Modulator ADSR: let attack, sustain decay and release try to match
          // the sample's attack/decay cadence too, not just its total level.
          // For bowed strings, avoid instant brassy AR >= 24 on modulators.
          for (int ar : {0, 4, 8, 12, 16, 20, 24, 28, 31}) {
            if (isBowedString && ar >= 24) continue;
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].attackRate =
                static_cast<std::uint8_t>(ar);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int sr : {0, 2, 4, 8, 12, 18, 24, 31}) {
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].sustainRate =
                static_cast<std::uint8_t>(sr);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int rr : {2, 4, 6, 8, 10, 12, 14, 15}) {
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].releaseRate =
                static_cast<std::uint8_t>(rr);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
        } else if (options.fitEnvelope) {
          for (int ar : {0, 4, 8, 12, 16, 20, 24, 28, 31}) {
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].attackRate = static_cast<std::uint8_t>(ar);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int delta : {-2, -1, 1, 2}) {
            config::FmPatch trial = bestPatch;
            auto& o = trial.operators[static_cast<std::size_t>(op)];
            o.sustainLevel = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(o.sustainLevel) + delta, 0, 15));
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int delta : {-5, -2, 2, 5}) {
            config::FmPatch trial = bestPatch;
            auto& o = trial.operators[static_cast<std::size_t>(op)];
            o.decayRate = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(o.decayRate) + delta, 0, 31));
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int delta : {-5, -2, 2, 5}) {
            config::FmPatch trial = bestPatch;
            auto& o = trial.operators[static_cast<std::size_t>(op)];
            o.sustainRate = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(o.sustainRate) + delta, 0, 31));
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
          for (int rr : {2, 4, 6, 8, 10, 12, 14, 15}) {
            config::FmPatch trial = bestPatch;
            trial.operators[static_cast<std::size_t>(op)].releaseRate =
                static_cast<std::uint8_t>(rr);
            const Score s = evaluator.evaluate(trial);
            if (s.total > bestScore.total + 1.0e-6) {
              bestScore = s;
              bestPatch = trial;
            }
          }
        }
        if (options.fitDetune) {
          if (!carrier) {
            for (int dt : {0, 1, 2, 4, 5, 6}) {
              config::FmPatch trial = bestPatch;
              trial.operators[static_cast<std::size_t>(op)].detune = static_cast<std::uint8_t>(dt);
              const Score s = evaluator.evaluate(trial);
              const double margin = (dt == 0) ? 1.0e-6 : 0.004;
              if (s.total > bestScore.total + margin) {
                bestScore = s;
                bestPatch = trial;
              }
            }
          } else {
            for (int dt = 0; dt < 8; ++dt) {
              config::FmPatch trial = bestPatch;
              trial.operators[static_cast<std::size_t>(op)].detune = static_cast<std::uint8_t>(dt);
              const Score s = evaluator.evaluate(trial);
              if (s.total > bestScore.total + 2.0e-4) {
                bestScore = s;
                bestPatch = trial;
              }
            }
          }
        }
      }
      if (options.fitFeedback) {
        for (int fb = 0; fb < 8; ++fb) {
          if (fb == bestPatch.feedback) continue;
          config::FmPatch trial = bestPatch;
          trial.feedback = static_cast<std::uint8_t>(fb);
          const Score s = evaluator.evaluate(trial);
          if (s.total > bestScore.total + 1.0e-6) {
            bestScore = s;
            bestPatch = trial;
          }
        }
      }
      perAlgorithmBest[static_cast<std::size_t>(algorithm)] = {bestScore.total, bestPatch};
      ++done;
      reportProgress("Refining attack and modulator envelopes");
    } else {
      const Score s = evaluator.evaluate(bestPatch);
      perAlgorithmBest[static_cast<std::size_t>(algorithm)] = {s.total, bestPatch};
    }
  }

  // Stage C: Time-based FM morphing & loop capture (optional).
  if (options.fitTimeMorph && prep.fitTarget.size() >= static_cast<std::size_t>(periodSamples * 2.0)) {
    reportProgress("Capturing time-based FM morph frames", true);
    const int stepMs = std::clamp(options.morphStepMs, 15, 200);
    const int maxFrames = std::clamp(options.morphMaxFrames, 2, 64);
    const double totalMs = static_cast<double>(prep.fitTarget.size()) * 1000.0 / kAnalysisRate;
    const double semitones = static_cast<double>(prep.fitKey - prep.sourceRootKey) +
                             static_cast<double>(source.fineTuneCents) / 100.0;
    const double srcStep = (source.sampleRate > 0 ? static_cast<double>(source.sampleRate) / kAnalysisRate : 1.0) *
                           std::pow(2.0, semitones / 12.0);
    for (int algorithm = 0; algorithm < 8; ++algorithm) {
      if ((algorithmMask & (1 << algorithm)) == 0) continue;
      if (perAlgorithmBest[static_cast<std::size_t>(algorithm)].first < 0.0) continue;
      if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
        result.error = "cancelled";
        return result;
      }
      config::FmPatch& patch = perAlgorithmBest[static_cast<std::size_t>(algorithm)].second;
      std::array<std::uint8_t, 4> prevTl{};
      std::array<std::uint8_t, 4> prevMul{};
      for (int op = 0; op < 4; ++op) {
        prevTl[static_cast<std::size_t>(op)] = patch.operators[static_cast<std::size_t>(op)].totalLevel;
        prevMul[static_cast<std::size_t>(op)] = patch.operators[static_cast<std::size_t>(op)].mul;
      }
      std::uint8_t prevFb = patch.feedback;
      std::vector<config::FmMorphKeyframe> rawFrames;
      for (int k = 0; k < maxFrames; ++k) {
        const double offsetMs = static_cast<double>(k * stepMs);
        if (offsetMs >= totalMs - 10.0) break;
        const std::size_t startFrame = static_cast<std::size_t>(
            std::min<double>(static_cast<double>(prep.fitTarget.size() - 1),
                             offsetMs * kAnalysisRate / 1000.0));
        const std::size_t avail = prep.fitTarget.size() - startFrame;
        if (avail < static_cast<std::size_t>(periodSamples)) break;
        const std::vector<double> slice =
            extractFoldedCycle(prep.fitTarget, startFrame,
                               std::min<std::size_t>(avail, static_cast<std::size_t>(periodSamples * 4.0) + 16),
                               periodSamples, 64);
        const config::FmMorphKeyframe kf = fitMorphSlice(
            slice, patch, prevTl, prevMul, prevFb, options.morphAllowMul,
            static_cast<std::uint32_t>(k * stepMs));
        const bool changed = rawFrames.empty() || kf.tl != prevTl || kf.feedback != prevFb ||
                             (kf.hasMulChange && kf.mul != prevMul);
        if (changed) rawFrames.push_back(kf);
        prevTl = kf.tl;
        prevMul = kf.mul;
        prevFb = kf.feedback;
      }
      if (rawFrames.size() >= 2) {
        patch.morphFrames = std::move(rawFrames);
        if (source.looped && source.loopEnd > source.loopStart && srcStep > 0.0) {
          const double lsMs = (static_cast<double>(source.loopStart) / srcStep) * 1000.0 / kAnalysisRate;
          const double leMs = (static_cast<double>(source.loopEnd) / srcStep) * 1000.0 / kAnalysisRate;
          if (leMs > lsMs + stepMs && lsMs < totalMs) {
            patch.morphLoop = true;
            patch.morphLoopStartMs = static_cast<std::uint32_t>(std::max(0.0, lsMs));
            patch.morphLoopEndMs = static_cast<std::uint32_t>(std::min(totalMs, leMs));
          }
        }
        if (!patch.morphLoop && patch.morphFrames.back().offsetMs >= static_cast<std::uint32_t>(stepMs * 2)) {
          patch.morphLoop = source.looped;
          patch.morphLoopStartMs = patch.morphFrames.front().offsetMs;
          patch.morphLoopEndMs = patch.morphFrames.back().offsetMs + static_cast<std::uint32_t>(stepMs);
        }
      }
      ++done;
      reportProgress("Capturing time-based FM morph frames");
    }
  }

  // Final rescore through GenesisRenderer.  This is deliberately a second
  // pass: the compact search model stays fast, while every number the user
  // sees is produced by the engine that will actually play the instrument.
  result.candidates.reserve(static_cast<std::size_t>(algorithms));
  for (int algorithm = 0; algorithm < 8; ++algorithm) {
    if ((algorithmMask & (1 << algorithm)) == 0) continue;
    if (perAlgorithmBest[static_cast<std::size_t>(algorithm)].first < 0.0) continue;
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
      result.error = "cancelled";
      return result;
    }
    SampleToFmCandidate candidate;
    candidate.algorithm = static_cast<std::uint8_t>(algorithm);
    candidate.patch = perAlgorithmBest[static_cast<std::size_t>(algorithm)].second;
    FmBakeOptions bake;
    bake.useSmartLoop = false;
    bake.sampleRate = 44100;
    bake.oversample = 2;
    bake.key = prep.fitKey;
    bake.holdSeconds = std::max(0.05, result.analysis.analysedSeconds);
    bake.tailSeconds = 0.0;
    bake.suggestLoop = false;
    base::Result<FmBakeResult> baked = bakeFmPatchToSample(candidate.patch, bake);
    if (!baked.ok()) {
      result.diagnostics.push_back("algorithm " + std::to_string(algorithm) +
                                   ": renderer refused preview: " + baked.error.detail);
      ++done;
      continue;
    }
    std::vector<float> rendered;
    rendered.reserve(baked.value.pcm.size());
    for (std::int16_t s : baked.value.pcm) rendered.push_back(static_cast<float>(s) / 32768.0f);
    // Guard against carrier MUL != 1 or detune shifts leaving the rendered patch off target pitch.
    {
      double fmConf = 0.0;
      const double fmHz = estimateFundamentalHz(rendered, 44100.0, tf.f0, &fmConf);
      if (fmConf >= 0.55 && fmHz > 30.0 && tf.f0 > 30.0) {
        const long errCents = std::lround(1200.0 * std::log2(tf.f0 / fmHz));
        if (std::abs(errCents) >= 8 && std::abs(errCents) <= 2400) {
          config::FmPatch retuned = candidate.patch;
          retuned.pitchOffsetCents =
              std::clamp(retuned.pitchOffsetCents + static_cast<int>(errCents), -3600, 3600);
          const base::Result<FmBakeResult> rebaked = bakeFmPatchToSample(retuned, bake);
          if (rebaked.ok()) {
            candidate.patch = retuned;
            baked = rebaked;
            rendered.clear();
            rendered.reserve(baked.value.pcm.size());
            for (std::int16_t s : baked.value.pcm) rendered.push_back(static_cast<float>(s) / 32768.0f);
          }
        }
      }
    }
    // Calibrate carrier totalLevel to match the source sample's real un-normalized loudness
    // so quiet samples are not blasted at YM2612 TL=0 when rendered by GenesisRenderer / VGM.
    if (prep.sourceUnnormRms > 1.0e-5) {
      FmBakeOptions unnormBake = bake;
      unnormBake.normalizePeak = false;
      unnormBake.flattenCarrierEnvelope = false;
      unnormBake.matchAdsr = false;
      const base::Result<FmBakeResult> rawBaked = bakeFmPatchToSample(candidate.patch, unnormBake);
      if (rawBaked.ok() && !rawBaked.value.pcm.empty()) {
        double sumSq = 0.0;
        for (std::int16_t s : rawBaked.value.pcm) {
          const double v = static_cast<double>(s) / 32768.0;
          sumSq += v * v;
        }
        const double fmRms = std::sqrt(sumSq / static_cast<double>(rawBaked.value.pcm.size()));
        // GenesisRenderer renders PCM at kMasterScale = 0.5 while FM uses fmScale = 0.5 / 8192.
        const double targetRms = prep.sourceUnnormRms * 0.5;
        if (fmRms > 1.0e-5 && targetRms > 1.0e-5) {
          const double gainDb = 20.0 * std::log10(fmRms / targetRms);
          const std::uint8_t carrierMask = kAlgorithmCarrierMask[candidate.patch.algorithm & 7u];
          int minCarrierTl = 127;
          for (int op = 0; op < 4; ++op) {
            if ((carrierMask & (1u << op)) == 0) continue;
            const int tl = static_cast<int>(candidate.patch.operators[static_cast<std::size_t>(op)].totalLevel);
            minCarrierTl = std::min(minCarrierTl, tl);
          }
          if (minCarrierTl < 127) {
            const int rawDeltaTl = static_cast<int>(std::lround(gainDb / 0.75));
            const int minDelta = -minCarrierTl;
            const int maxDelta = std::max(0, std::min(48, 60 - minCarrierTl));
            const int deltaTl = std::clamp(rawDeltaTl, minDelta, maxDelta);
            if (deltaTl != 0) {
              for (int op = 0; op < 4; ++op) {
                if ((carrierMask & (1u << op)) == 0) continue;
                auto& o = candidate.patch.operators[static_cast<std::size_t>(op)];
                o.totalLevel = static_cast<std::uint8_t>(std::clamp(static_cast<int>(o.totalLevel) + deltaTl, 0, 127));
              }
              for (auto& kf : candidate.patch.morphFrames) {
                for (int op = 0; op < 4; ++op) {
                  if ((carrierMask & (1u << op)) == 0) continue;
                  kf.tl[static_cast<std::size_t>(op)] = static_cast<std::uint8_t>(
                      std::clamp(static_cast<int>(kf.tl[static_cast<std::size_t>(op)]) + deltaTl, 0, 127));
                }
              }
            }
          }
        }
      }
    }
    const Score score = scoreSignals(tf, rendered, options);
    candidate.score = score.total;
    candidate.harmonicScore = score.harmonic;
    candidate.waveformScore = score.waveform;
    candidate.envelopeScore = score.envelope;
    candidate.attackScore = score.attack;
    candidate.residual = score.residual;
    renderCandidatePreview(candidate.patch, prep.fitKey, std::max(0.05, result.analysis.analysedSeconds), &candidate);
    char label[160];
    std::snprintf(label, sizeof label, "Algorithm %d - %d%% match",
                  algorithm, static_cast<int>(std::lround(candidate.score * 100.0)));
    candidate.label = label;
    result.candidates.push_back(std::move(candidate));
    ++done;
    reportProgress("Scoring with the Genesis renderer", true);
  }
  std::stable_sort(result.candidates.begin(), result.candidates.end(),
                   [](const SampleToFmCandidate& a, const SampleToFmCandidate& b) {
                     return a.score > b.score;
                   });
  if (!result.candidates.empty()) result.bestCandidate = 0;
  result.evaluations = evaluator.evaluations;
  result.elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - clockStart).count();
  result.ok = true;
  reportProgress("Done", true);
  return result;
}

SampleToFmDacResult renderFmCandidatePreview(const config::FmPatch& patch, int key, double seconds,
                                             unsigned sampleRate) {
  SampleToFmDacResult out;
  out.destination = SampleToFmDestination::Ym2612Dac;
  out.sampleRate = sampleRate;
  out.rootKey = std::clamp(key, 0, 127);
  SampleToFmCandidate tmp;
  renderCandidatePreview(patch, std::clamp(key, 0, 127), std::max(0.05, seconds), &tmp);
  out.pcm = std::move(tmp.renderedPcm);
  if (out.pcm.empty()) {
    out.error = "the YM2612 renderer produced no preview";
    return out;
  }
  out.looped = false;
  out.loopStart = 0;
  out.loopEnd = static_cast<std::uint32_t>(out.pcm.size());
  std::vector<float> floats;
  floats.reserve(out.pcm.size());
  for (std::int16_t s : out.pcm) floats.push_back(static_cast<float>(s) / 32768.0f);
  out.peak = signalPeak(floats);
  out.rms = signalRms(floats);
  out.encodedBytes = out.pcm.size() * 2u;
  out.summary = "GenesisRenderer preview";
  out.ok = true;
  return out;
}

SampleToFmResult evaluateSampleToFmPatch(const SampleToFmSource& source,
                                         const SampleToFmOptions& options,
                                         const config::FmPatch& patch, int key) {
  SampleToFmResult result;
  result.source = source;
  SampleToFmOptions localOptions = options;
  localOptions.fitKey = std::clamp(key, 0, 127);
  result.options = localOptions;
  result.analysis = analyzeSampleToFm(source, localOptions);
  if (!result.analysis.valid) {
    result.error = result.analysis.error.empty() ? "sample analysis failed" : result.analysis.error;
    return result;
  }
  result.dac = convertSampleToYmDac(source, localOptions);
  PreparedSource prep = prepareSource(source, localOptions);
  if (prep.fitTarget.size() < 64) {
    result.error = "sample is too short for FM evaluation";
    return result;
  }
  const TargetFeatures tf =
      targetFeaturesOf(prep.fitTarget, prep.fitKey, patch.pitchOffsetCents);
  config::FmPatch evaluated = patch;
  evaluated.algorithm &= 7u;
  SampleToFmCandidate candidate;
  candidate.algorithm = evaluated.algorithm;
  candidate.patch = evaluated;
  FmBakeOptions bake;
  bake.useSmartLoop = false;
  bake.sampleRate = 44100;
  bake.oversample = 2;
  bake.key = prep.fitKey;
  bake.holdSeconds = std::max(0.05, result.analysis.analysedSeconds);
  bake.tailSeconds = 0.0;
  bake.suggestLoop = false;
  const base::Result<FmBakeResult> baked = bakeFmPatchToSample(evaluated, bake);
  if (!baked.ok()) {
    result.error = "the YM2612 renderer refused the patch: " + baked.error.detail;
    return result;
  }
  std::vector<float> rendered;
  rendered.reserve(baked.value.pcm.size());
  for (std::int16_t s : baked.value.pcm) rendered.push_back(static_cast<float>(s) / 32768.0f);
  const Score score = scoreSignals(tf, rendered, localOptions);
  candidate.score = score.total;
  candidate.harmonicScore = score.harmonic;
  candidate.waveformScore = score.waveform;
  candidate.envelopeScore = score.envelope;
  candidate.attackScore = score.attack;
  candidate.residual = score.residual;
  renderCandidatePreview(candidate.patch, prep.fitKey, std::max(0.05, result.analysis.analysedSeconds),
                         &candidate);
  char label[160];
  std::snprintf(label, sizeof label, "Edited algorithm %d - %d%% match",
                static_cast<int>(candidate.algorithm),
                static_cast<int>(std::lround(candidate.score * 100.0)));
  candidate.label = label;
  result.candidates.push_back(std::move(candidate));
  result.bestCandidate = 0;
  result.ok = true;
  return result;
}

bool applySampleToFmResultToBank(play::AkaoBank& bank, std::size_t row,
                                 const SampleToFmResult& result, int candidateIndex,
                                 std::string* error) {
  auto fail = [&](const std::string& msg) {
    if (error != nullptr) *error = msg;
    return false;
  };
  if (!result.ok) return fail("cannot apply an invalid conversion result");
  if (row >= bank.articulations.size()) return fail("selected bank row is out of range");
  if (result.options.mode == SampleToFmMode::FmRebuild) {
    if (candidateIndex < 0 || static_cast<std::size_t>(candidateIndex) >= result.candidates.size()) {
      return fail("no FM candidate selected");
    }
    if (row >= bank.genesisPatches.size()) bank.genesisPatches.resize(bank.articulations.size());
    const SampleToFmCandidate& candidate =
        result.candidates[static_cast<std::size_t>(candidateIndex)];
    config::GenesisPatch& voice = bank.genesisPatches[row];
    voice.kind = config::GenesisVoiceKind::Fm;
    voice.hasFm = true;
    voice.fm = candidate.patch;
    voice.psgNoiseControl = 0;
    voice.psgEnvelope = 0;
    if (row < bank.articulationSources.size()) {
      const std::string marker = "8Cetra FM rebuild";
      if (bank.articulationSources[row].find(marker) == std::string::npos) {
        if (!bank.articulationSources[row].empty()) bank.articulationSources[row] += " | ";
        bank.articulationSources[row] += marker;
      }
    }
    return true;
  }
  if (result.options.mode == SampleToFmMode::PsgTone ||
      result.options.mode == SampleToFmMode::PsgNoise) {
    if (!result.psg.ok) return fail("conversion has no PSG data");
    if (row >= bank.genesisPatches.size()) bank.genesisPatches.resize(bank.articulations.size());
    config::GenesisPatch& voice = bank.genesisPatches[row];
    voice = result.psg.patch;
    voice.hasFm = false;
    voice.fm = config::FmPatch{};
    if (row < bank.articulationSources.size()) {
      const std::string marker =
          voice.kind == config::GenesisVoiceKind::PsgNoise ? "8Cetra PSG Noise (2-ch)"
                                                           : "8Cetra PSG Tone";
      if (bank.articulationSources[row].find(marker) == std::string::npos) {
        if (!bank.articulationSources[row].empty()) bank.articulationSources[row] += " | ";
        bank.articulationSources[row] += marker;
      }
    }
    return true;
  }
  if (!result.dac.ok) return fail("conversion has no DAC data");
  if (row >= bank.genesisPatches.size()) bank.genesisPatches.resize(bank.articulations.size());
  if (row >= bank.sourcePcm.size()) bank.sourcePcm.resize(bank.articulations.size());
  play::AkaoBank::SourcePcm& spcm = bank.sourcePcm[row];
  spcm.pcm = result.dac.pcm;
  spcm.sampleRate = result.dac.sampleRate;
  spcm.rootKey = result.dac.rootKey;
  spcm.tuneCents = 0;
  spcm.looped = result.dac.looped;
  spcm.loopStart = result.dac.loopStart;
  spcm.loopEnd = result.dac.loopEnd;
  spcm.volumeEnvelope = {};
  bank.articulations[row].storedRateHz = result.dac.sampleRate;
  bank.articulations[row].unityKey = result.dac.rootKey;
  bank.articulations[row].fineTuneCents = 0;
  config::GenesisPatch& voice = bank.genesisPatches[row];
  voice.hasFm = false;
  voice.fm = config::FmPatch{};
  // Leave sourceChannel unassigned (-1) so GenesisRenderer and exportGenesisVgm
  // spread voices across all 8 RF5C164 channels / the PWM software mixer pool.
  voice.sourceChannel = -1;
  switch (result.dac.destination) {
    case SampleToFmDestination::Ym2612Dac:
      voice.kind = config::GenesisVoiceKind::Dac;
      break;
    case SampleToFmDestination::SegaCdRf5c164:
      voice.kind = config::GenesisVoiceKind::Rf5c164;
      break;
    case SampleToFmDestination::Pwm32x:
      voice.kind = config::GenesisVoiceKind::Pwm;
      break;
  }
  if (row < bank.articulationSources.size()) {
    const std::string marker = std::string("8Cetra ") + sampleToFmDestinationName(result.dac.destination);
    if (bank.articulationSources[row].find(marker) == std::string::npos) {
      if (!bank.articulationSources[row].empty()) bank.articulationSources[row] += " | ";
      bank.articulationSources[row] += marker;
    }
  }
  return true;
}

bool applySampleToFmBatchToBank(play::AkaoBank& bank,
                                std::span<const SampleToFmBatchEntry> entries,
                                std::string* error) {
  if (entries.empty()) {
    if (error != nullptr) *error = "the batch contains no converted rows";
    return false;
  }
  play::AkaoBank updated = bank;
  for (const SampleToFmBatchEntry& entry : entries) {
    SampleToFmResult result;
    result.ok = true;
    result.options.mode = entry.mode;
    int candidate = -1;
    if (entry.mode == SampleToFmMode::FmRebuild) {
      SampleToFmCandidate chosen;
      chosen.patch = entry.fmPatch;
      result.candidates.push_back(chosen);
      result.bestCandidate = 0;
      candidate = 0;
    } else if (entry.mode == SampleToFmMode::PsgTone ||
               entry.mode == SampleToFmMode::PsgNoise) {
      result.psg.ok = true;
      result.psg.patch = entry.psgPatch;
    } else {
      result.dac = entry.dac;
    }
    std::string rowError;
    if (!applySampleToFmResultToBank(updated, entry.bankRow, result, candidate, &rowError)) {
      if (error != nullptr) {
        *error = "bank row " + std::to_string(entry.bankRow + 1) + ": " + rowError;
      }
      return false;
    }
  }
  bank = std::move(updated);
  return true;
}

play::AkaoBank makeSampleToFmAuditionBank(const SampleToFmAuditionRequest& request) {
  play::AkaoBank bank;
  play::AkaoArticulation art;
  const int unity = request.rootKey >= 0 ? request.rootKey : request.key;
  art.unityKey = std::clamp(unity, 0, 127);
  art.fineTuneCents = request.fineTuneCents;
  art.storedRateHz = request.sampleRate > 0 ? request.sampleRate : 44100u;
  art.sourceDirSlot = 0xFFFF;
  art.adsrFields = request.hasAdsr ? request.adsrFields
                                   : std::array<std::uint8_t, 8>{0, 15, 15, 0x7F, 8, 0, 0, 0};
  art.adsr = play::adsrFromFields(art.adsrFields.data());

  config::GenesisPatch voice;
  voice.sourceChannel = 0;
  voice.hasFm = false;
  if (request.kind == SampleToFmAuditionRequest::Kind::FmPatch) {
    voice.kind = config::GenesisVoiceKind::Fm;
    voice.hasFm = true;
    voice.fm = request.fmPatch;
  } else if (request.kind == SampleToFmAuditionRequest::Kind::PsgPatch) {
    voice = request.psgPatch;
    voice.hasFm = false;
    voice.fm = config::FmPatch{};
    voice.sourceChannel = voice.kind == config::GenesisVoiceKind::PsgNoise ? 3 : 0;
  } else {
    // A DAC row goes through GenesisRenderer with the exact PCM frames, preserving the
    // request's rate, root key, fine tune, ADSR and loop instead of relying on the PSX SPU path.
    voice.kind = config::GenesisVoiceKind::Dac;
    play::AkaoBank::SourcePcm source;
    source.pcm = request.pcm;
    source.sampleRate = art.storedRateHz;
    source.rootKey = art.unityKey;
    source.tuneCents = request.fineTuneCents;
    source.looped = request.looped && request.pcm.size() > 1;
    const std::uint32_t end = source.pcm.empty()
                                  ? 0u
                                  : static_cast<std::uint32_t>(source.pcm.size());
    source.loopStart = std::min(request.loopStart, end);
    source.loopEnd = request.loopEnd == 0 ? end : std::min(request.loopEnd, end);
    if (source.loopStart >= source.loopEnd) source.looped = false;
    bank.sourcePcm.push_back(std::move(source));
  }

  bank.articulations.push_back(std::move(art));
  bank.genesisPatches.push_back(std::move(voice));
  bank.programMap.push_back(0);
  return bank;
}

}  // namespace akseq::codec::genesis
