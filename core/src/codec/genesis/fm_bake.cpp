#include "akseq/codec/genesis/fm_bake.h"

#include "akseq/chip/snes_noise.h"
#include "akseq/chip/ym2612_eg.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/fm_patch.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/play/player.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kYmNativeRate = 7670453.0 / 144.0;
constexpr std::array<std::uint8_t, 8> kNeutralFullAdsrFields{0, 15, 15, 0x7F, 4, 0, 0, 4};

std::uint8_t matchPsxExponentialReleaseShift(double fullScaleReleaseSeconds) noexcept {
  static const std::array<double, 32> kTable = []() {
    std::array<double, 32> out{};
    for (int s = 0; s < 32; ++s) {
      const std::array<std::uint8_t, 8> fields{
          0, 0, 15, 0x7F, static_cast<std::uint8_t>(s), 0, 0, 4};
      out[static_cast<std::size_t>(s)] = play::measurePsxEnvelope(fields, 44100.0).releaseSeconds;
    }
    return out;
  }();
  if (!(fullScaleReleaseSeconds > 0.001)) return 0u;
  if (fullScaleReleaseSeconds >= 30.0) return 31u;
  int bestShift = 4;
  double bestErr = std::numeric_limits<double>::infinity();
  for (int s = 0; s < 32; ++s) {
    const double t = std::max(1.0e-5, kTable[static_cast<std::size_t>(s)]);
    const double err = std::abs(std::log(t / fullScaleReleaseSeconds));
    if (err < bestErr) {
      bestErr = err;
      bestShift = s;
    }
  }
  return static_cast<std::uint8_t>(bestShift);
}

std::uint32_t brrByteSize(std::size_t samples) noexcept {
  if (samples == 0) return 0;
  return static_cast<std::uint32_t>(((samples + 15u) / 16u) * 9u);
}

std::uint32_t spuByteSize(std::size_t samples) noexcept {
  if (samples == 0) return 0;
  return static_cast<std::uint32_t>(((samples + 27u) / 28u) * 16u);
}

void ensureNonZeroAdsr(play::AkaoArticulation& art) noexcept {
  bool anyNonZero = false;
  for (std::uint8_t b : art.adsrFields) {
    if (b != 0) {
      anyNonZero = true;
      break;
    }
  }
  if (!anyNonZero) {
    art.adsrFields = kNeutralFullAdsrFields;
    art.adsr = play::adsrFromFields(art.adsrFields.data());
  }
  if (!art.hasSourceAdsr) {
    art.sourceAdsr1 = 0xFFu;
    art.sourceAdsr2 = 0xE0u;
    art.hasSourceAdsr = true;
  }
}

void fillPsgLfsrNoise(std::vector<std::int16_t>& pcm, int len, bool periodic, std::int16_t amp) {
  std::uint16_t lfsr = 0x8000u;
  if (!periodic) {
    // Advance past the sparse 0x8000 warmup transient so white noise starts balanced (~50/50)
    // instead of sparse pulses that sound like short/periodic noise.
    for (int i = 0; i < 1024; ++i) {
      const std::uint16_t bit = ((lfsr >> 0) ^ (lfsr >> 3)) & 1u;
      lfsr = static_cast<std::uint16_t>((lfsr >> 1) | (bit << 15));
    }
  }
  pcm.resize(static_cast<std::size_t>(len));
  for (int s = 0; s < len; ++s) {
    const std::uint16_t bit = periodic
                                  ? (lfsr & 1u)
                                  : (((lfsr >> 0) ^ (lfsr >> 3)) & 1u);
    lfsr = static_cast<std::uint16_t>((lfsr >> 1) | (bit << 15));
    pcm[static_cast<std::size_t>(s)] = (lfsr & 1u) ? amp : static_cast<std::int16_t>(-amp);
  }
}

void computePsgNoiseRootPitch(unsigned rate, int& rootKeyOut, int& fineCentsOut) {
  // Genesis PSG noise MIDI keys are encoded at shiftHz / 8 (matching genesis_import & genesis_renderer).
  const double noteHz = static_cast<double>(std::max(1u, rate)) / 8.0;
  const double unityFull = 69.0 + 12.0 * std::log2(std::max(1.0, noteHz) / 440.0);
  int unityInt = static_cast<int>(std::lround(unityFull));
  int fineCents = static_cast<int>(std::lround((static_cast<double>(unityInt) - unityFull) * 100.0));
  while (fineCents > 50) { --unityInt; fineCents -= 100; }
  while (fineCents < -50) { ++unityInt; fineCents += 100; }
  rootKeyOut = std::clamp(unityInt, 12, 108);
  fineCentsOut = fineCents;
}

void synthesizePsgPlaceholders(play::AkaoBank& bank) {
  const std::size_t rows = std::min(bank.articulations.size(), bank.genesisPatches.size());
  if (bank.sourcePcm.size() < bank.articulations.size()) {
    bank.sourcePcm.resize(bank.articulations.size());
  }
  for (std::size_t i = 0; i < rows; ++i) {
    auto& voice = bank.genesisPatches[i];
    auto& spcm = bank.sourcePcm[i];
    auto& art = bank.articulations[i];
    ensureNonZeroAdsr(art);
    if (!spcm.pcm.empty()) continue;
    if (voice.kind == config::GenesisVoiceKind::PsgTone) {
      // 32-sample 50% square wave at 32 kHz (1000 Hz -> rootKey 83 = B5, fine -20 c; ceiling ~MIDI 107).
      spcm.pcm.resize(32);
      constexpr std::int16_t kAmp = 14745;  // ~0.45 full scale (matches PSG balance)
      for (std::size_t s = 0; s < 32; ++s) spcm.pcm[s] = (s < 16) ? kAmp : static_cast<std::int16_t>(-kAmp);
      spcm.sampleRate = 32000;
      spcm.rootKey = 83;
      spcm.tuneCents = -20;
      spcm.looped = true;
      spcm.loopStart = 0;
      spcm.loopEnd = 32;
      art.unityKey = 83;
      art.fineTuneCents = -20;
      art.storedRateHz = 32000;
      art.sourceBrrBytes = brrByteSize(32);
    } else if (voice.kind == config::GenesisVoiceKind::PsgNoise) {
      // Deterministic LFSR noise at 16 kHz: 128 samples for periodic metallic, 1024 for long white noise.
      const bool periodic = (voice.psgNoiseControl & 4u) == 0u;
      const int len = periodic ? 128 : 1024;
      constexpr std::int16_t kAmp = 14745;
      fillPsgLfsrNoise(spcm.pcm, len, periodic, kAmp);
      int rootKey = 95;
      int fineCents = 0;
      computePsgNoiseRootPitch(16000u, rootKey, fineCents);
      spcm.sampleRate = 16000;
      spcm.rootKey = rootKey;
      spcm.tuneCents = fineCents;
      spcm.looped = true;
      spcm.loopStart = 0;
      spcm.loopEnd = static_cast<std::uint32_t>(len);
      art.unityKey = rootKey;
      art.fineTuneCents = fineCents;
      art.storedRateHz = 16000;
      art.sourceBrrBytes = brrByteSize(static_cast<std::size_t>(len));
    }
  }
}

// YM2612 detune table matching `genesis_renderer.cpp`.
constexpr std::uint8_t kYmDetune[4][32] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8},
    {1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16},
    {2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22},
};

void splitUnityAndCents(int baseUnity, double referenceRateHz, double effRateHz, int& unityOut,
                        int& centsOut) {
  const double safeRef = referenceRateHz > 0.0 ? referenceRateHz : 44100.0;
  const double safeEff = effRateHz > 0.0 ? effRateHz : safeRef;
  const double unityFull = static_cast<double>(baseUnity) + 12.0 * std::log2(safeRef / safeEff);
  int unityInt = static_cast<int>(std::lround(unityFull));
  int fineCents = static_cast<int>(std::lround((static_cast<double>(unityInt) - unityFull) * 100.0));
  while (fineCents > 50) {
    --unityInt;
    fineCents -= 100;
  }
  while (fineCents < -50) {
    ++unityInt;
    fineCents += 100;
  }
  unityOut = std::clamp(unityInt, 0, 127);
  centsOut = fineCents;
}

double midiToHz(double pitch) noexcept {
  return 440.0 * std::pow(2.0, (pitch - 69.0) / 12.0);
}

std::uint8_t encodeSnesAdsr1(const hub::SdspAdsrParams& p) noexcept {
  return static_cast<std::uint8_t>(0x80u | ((std::clamp(p.dr, 0, 7) & 7) << 4) |
                                   (std::clamp(p.ar, 0, 15) & 15));
}

std::uint8_t encodeSnesAdsr2(const hub::SdspAdsrParams& p) noexcept {
  return static_cast<std::uint8_t>(((std::clamp(p.sl, 0, 7) & 7) << 5) |
                                   (std::clamp(p.sr, 0, 31) & 31));
}

void keyToFnumBlock(double pitch, std::uint16_t& fnumOut, std::uint8_t& blockOut) noexcept {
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
}

// Compute YM2612 operator detune delta frequency in Hz for a given MIDI key.
double operatorDetuneDeltaHz(const config::FmOperator& op, int key) noexcept {
  std::uint16_t fnum = 0;
  std::uint8_t block = 0;
  keyToFnumBlock(static_cast<double>(key), fnum, block);
  const int kc = chip::ym2612::keycode(fnum, block);
  int dt = kYmDetune[op.detune & 3u][kc];
  if ((op.detune & 4u) != 0) dt = -dt;
  const double incDelta = (op.mul != 0 ? static_cast<double>(dt * op.mul)
                                       : static_cast<double>(dt) * 0.5) /
                          1048576.0;
  return incDelta * kYmNativeRate;
}

config::FmPatch stripDetune(config::FmPatch patch) noexcept {
  for (auto& op : patch.operators) {
    op.detune = 0;
  }
  return patch;
}

config::FmPatch flattenCarrierEnvelopes(config::FmPatch patch) noexcept {
  const std::uint8_t mask = fmCarrierMaskForAlgorithm(patch.algorithm);
  for (int i = 0; i < 4; ++i) {
    if ((mask & (1u << i)) == 0) continue;
    auto& op = patch.operators[static_cast<std::size_t>(i)];
    op.decayRate = 0;
    op.sustainRate = 0;
    op.sustainLevel = 0;
    op.releaseRate = 15;
  }
  return patch;
}

// Anti-aliased Hann-windowed sinc FIR downsampler for decimation / 8x oversample collapse.
std::vector<float> downsampleLowpass(const std::vector<float>& in, int factor) {
  if (factor <= 1 || in.empty()) return in;
  constexpr int kHalfTaps = 15;  // 31 taps total
  const double cutoff = 0.44 / static_cast<double>(factor);
  std::array<double, kHalfTaps * 2 + 1> taps{};
  double sum = 0.0;
  for (int i = -kHalfTaps; i <= kHalfTaps; ++i) {
    double sinc = 0.0;
    if (i == 0) {
      sinc = 2.0 * cutoff;
    } else {
      const double x = static_cast<double>(i);
      sinc = std::sin(2.0 * kPi * cutoff * x) / (kPi * x);
    }
    const double win = 0.5 * (1.0 - std::cos(2.0 * kPi * static_cast<double>(i + kHalfTaps) /
                                             static_cast<double>(kHalfTaps * 2)));
    const double v = sinc * win;
    taps[static_cast<std::size_t>(i + kHalfTaps)] = v;
    sum += v;
  }
  if (sum > 0.0) {
    for (double& v : taps) v /= sum;
  }
  const std::size_t outLen = (in.size() + static_cast<std::size_t>(factor) - 1u) /
                             static_cast<std::size_t>(factor);
  std::vector<float> out;
  out.reserve(outLen);
  for (std::size_t oi = 0; oi < outLen; ++oi) {
    const std::ptrdiff_t center = static_cast<std::ptrdiff_t>(oi * static_cast<std::size_t>(factor));
    double acc = 0.0;
    for (int k = -kHalfTaps; k <= kHalfTaps; ++k) {
      const std::ptrdiff_t idx = std::clamp<std::ptrdiff_t>(
          center + k, 0, static_cast<std::ptrdiff_t>(in.size()) - 1);
      acc += static_cast<double>(in[static_cast<std::size_t>(idx)]) *
             taps[static_cast<std::size_t>(k + kHalfTaps)];
    }
    out.push_back(static_cast<float>(acc));
  }
  return out;
}

std::vector<float> renderFmFloatMono(const config::FmPatch& patch,
                                     unsigned outputRate,
                                     int oversample,
                                     int key,
                                     const std::vector<int>& chordIntervals,
                                     double holdSeconds,
                                     double tailSeconds,
                                     double* peakOut = nullptr) {
  const int safeOversample = std::clamp(oversample, 1, 8);
  const int internalFactor = (safeOversample >= 8) ? 2 : 1;
  const int rendererOversample = (safeOversample >= 8) ? 4 : std::min(4, safeOversample);
  const unsigned renderRate = std::clamp<unsigned>(outputRate * static_cast<unsigned>(internalFactor),
                                                   8000u, 192000u);

  const double secondsPerTick = 60.0 / (120.0 * 48.0);  // 48 PPQN at 120 BPM
  const std::int32_t holdTicks = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(holdSeconds / secondsPerTick)));
  const std::int32_t tailTicks = std::max<std::int32_t>(
      0, static_cast<std::int32_t>(std::llround(tailSeconds / secondsPerTick)));
  const std::int32_t totalTicks = holdTicks + tailTicks;

  play::HubSchedule plan;
  plan.sourceDriver = "genesis";
  plan.ticksPerQuarter = 48;
  plan.lengthTicks = totalTicks;
  plan.tempoMap.push_back({.tick = 0, .bpm = 120.0});

  std::vector<int> intervals = chordIntervals;
  if (intervals.empty()) intervals.push_back(0);
  if (intervals.size() > 6) intervals.resize(6);

  for (std::size_t idx = 0; idx < intervals.size(); ++idx) {
    play::ScheduleTrack track;
    track.id = static_cast<int>(idx + 1);
    track.name = "FM bake";
    play::ScheduleNote note;
    note.track = track.id;
    note.startTick = 0;
    note.durationTicks = holdTicks;
    note.pitch = static_cast<double>(std::clamp(key + intervals[idx], 0, 127));
    note.velocity = 1.0;
    note.program = 0;
    track.notes.push_back(note);
    plan.tracks.push_back(std::move(track));
  }

  play::AkaoBank bank;
  play::AkaoArticulation articulation;
  articulation.unityKey = key;
  articulation.storedRateHz = renderRate;
  articulation.sourceDirSlot = 0xFFFF;
  bank.articulations.push_back(articulation);
  bank.articulationNames = {"FM baked"};
  bank.articulationSources = {"YM2612 FM patch bake"};
  bank.programMap = {0};
  config::GenesisPatch voice;
  voice.kind = config::GenesisVoiceKind::Fm;
  voice.hasFm = true;
  voice.fm = patch;
  voice.sourceChannel = 0;
  bank.genesisPatches.push_back(voice);

  play::GenesisRendererConfig config;
  config.sampleRate = renderRate;
  config.oversample = rendererOversample;
  config.targetDriver = "genesis";
  play::GenesisRenderer renderer(config, bank);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) {
    return {};
  }
  const std::uint64_t frames = static_cast<std::uint64_t>(std::max<long long>(
      1, std::llround((static_cast<double>(totalTicks) * secondsPerTick) *
                      static_cast<double>(renderRate))));
  std::vector<float> left(2048);
  std::vector<float> right(2048);
  std::vector<float> mono;
  mono.reserve(static_cast<std::size_t>(frames));
  std::uint64_t at = 0;
  while (at < frames) {
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(left.size(), frames - at));
    renderer.render(left.data(), right.data(), n);
    for (std::size_t i = 0; i < n; ++i) {
      mono.push_back(0.5f * (left[i] + right[i]));
    }
    at += n;
  }
  if (internalFactor > 1) {
    mono = downsampleLowpass(mono, internalFactor);
  }
  double peak = 0.0;
  for (float s : mono) peak = std::max(peak, std::abs(static_cast<double>(s)));
  if (peakOut != nullptr) *peakOut = peak;
  return mono;
}

std::vector<std::int16_t> floatToPcm16(const std::vector<float>& in,
                                       bool normalizePeak,
                                       double* outPeak) {
  double peak = 0.0;
  for (float s : in) peak = std::max(peak, std::abs(static_cast<double>(s)));
  double scale = 1.0;
  if (normalizePeak && peak > 1.0e-5) {
    scale = 0.92 / peak;
  }
  std::vector<std::int16_t> out;
  out.reserve(in.size());
  double finalPeak = 0.0;
  for (float s : in) {
    const double v = static_cast<double>(s) * scale;
    finalPeak = std::max(finalPeak, std::abs(v));
    out.push_back(static_cast<std::int16_t>(
        std::clamp<long long>(std::llround(v * 32767.0), -32768, 32767)));
  }
  if (outPeak != nullptr) *outPeak = normalizePeak ? peak : finalPeak;
  return out;
}

std::size_t findNearestRisingZeroCrossing(const std::vector<float>& pcm,
                                          std::size_t target,
                                          std::size_t radius) noexcept {
  if (pcm.size() < 4) return 0;
  const std::size_t lo = (target > radius) ? (target - radius) : 1u;
  const std::size_t hi = std::min(pcm.size() - 2u, target + radius);
  std::size_t best = std::clamp<std::size_t>(target, 1u, pcm.size() - 2u);
  std::size_t bestDist = std::numeric_limits<std::size_t>::max();
  for (std::size_t i = lo; i <= hi; ++i) {
    if (pcm[i - 1] <= 0.0f && pcm[i] > 0.0f) {
      const std::size_t d = (i > target) ? (i - target) : (target - i);
      if (d < bestDist) {
        bestDist = d;
        best = i;
      }
    }
  }
  return best;
}

double windowCorrelation(const std::vector<float>& pcm,
                         std::size_t startA,
                         std::size_t startB,
                         std::size_t win) noexcept;

double midiToHz(double key) noexcept;

double effectiveCarrierFundamentalHz(const config::FmPatch& patch, int key) noexcept {
  const double baseHz = midiToHz(static_cast<double>(key));
  const std::uint8_t carrierMask = fmCarrierMaskForAlgorithm(static_cast<std::uint8_t>(patch.algorithm & 7u));
  int activeCount = 0;
  int zeroMulCount = 0;
  int mulGcd = 0;
  for (int i = 0; i < 4; ++i) {
    if ((carrierMask & (1u << i)) == 0) continue;
    const auto& op = patch.operators[static_cast<std::size_t>(i)];
    if (op.totalLevel >= 100) continue;
    ++activeCount;
    if (op.mul == 0) {
      ++zeroMulCount;
    } else {
      mulGcd = (mulGcd == 0) ? static_cast<int>(op.mul) : std::gcd(mulGcd, static_cast<int>(op.mul));
    }
  }
  if (activeCount == 0) return baseHz;
  if (zeroMulCount == activeCount) return baseHz * 0.5;
  if (zeroMulCount == 0 && mulGcd > 1) return baseHz * static_cast<double>(mulGcd);
  return baseHz;
}

std::size_t findBestLoopEnd(const std::vector<float>& pcm,
                            std::size_t loopStart,
                            std::size_t expectedEnd,
                            std::size_t searchRadius) noexcept {
  if (pcm.size() <= loopStart + 4u) return pcm.size();
  const std::size_t minEnd = loopStart + 4u;
  const std::size_t lo = std::max(minEnd, expectedEnd > searchRadius ? expectedEnd - searchRadius : minEnd);
  const std::size_t hi = std::min(pcm.size() - 1u, std::max(minEnd, expectedEnd + searchRadius));
  if (lo >= hi) return std::min(pcm.size(), std::max(minEnd, expectedEnd));

  const std::size_t peakEnd = std::min(pcm.size(), hi + 32u);
  double peak = 0.0;
  for (std::size_t i = loopStart; i < peakEnd; ++i) {
    peak = std::max(peak, std::abs(static_cast<double>(pcm[i])));
  }
  const double safePeak = std::max(peak, 1.0e-5);

  const double bVal = static_cast<double>(pcm[loopStart]);
  const double bSlopeFwd = (loopStart + 1u < pcm.size()) ? (static_cast<double>(pcm[loopStart + 1u]) - bVal) : 0.0;
  const double bSlopeBack = (loopStart > 0u) ? (bVal - static_cast<double>(pcm[loopStart - 1u])) : bSlopeFwd;
  const double radDen = static_cast<double>(std::max<std::size_t>(1u, searchRadius));

  std::size_t bestEnd = std::clamp(expectedEnd, lo, hi);
  double bestCost = std::numeric_limits<double>::max();
  for (std::size_t e = lo; e <= hi; ++e) {
    const double eVal = static_cast<double>(pcm[e]);
    const double ampErr = std::abs(eVal - bVal) / safePeak;
    const double eSlope1 = eVal - static_cast<double>(pcm[e - 1u]);
    const double eSlope2 = (e >= 2u) ? (static_cast<double>(pcm[e - 1u]) - static_cast<double>(pcm[e - 2u])) : eSlope1;
    double slopeErr = std::abs(eSlope1 - bSlopeFwd) / safePeak;
    if (loopStart > 0u && e >= 2u) {
      slopeErr = 0.5 * (slopeErr + std::abs(eSlope2 - bSlopeBack) / safePeak);
    }

    const std::size_t loopLen = e - loopStart;
    const std::size_t corrWin = std::clamp<std::size_t>(loopLen / 2u, 8u, 32u);
    double corr = 0.0;
    if (e + corrWin <= pcm.size() && loopStart + corrWin <= pcm.size()) {
      corr = windowCorrelation(pcm, loopStart, e, corrWin);
    } else if (loopStart >= corrWin && e >= corrWin) {
      corr = windowCorrelation(pcm, loopStart - corrWin, e - corrWin, corrWin);
    }

    const double dist = static_cast<double>(e > expectedEnd ? (e - expectedEnd) : (expectedEnd - e)) / radDen;
    const double cost = ampErr + 1.5 * slopeErr + 0.8 * (1.0 - corr) + 0.02 * dist;
    if (cost < bestCost) {
      bestCost = cost;
      bestEnd = e;
    }
  }
  return bestEnd;
}

double windowCorrelation(const std::vector<float>& pcm,
                         std::size_t startA,
                         std::size_t startB,
                         std::size_t win) noexcept {
  if (win < 4u || startA + win > pcm.size() || startB + win > pcm.size()) return 0.0;
  double num = 0.0;
  double denA = 0.0;
  double denB = 0.0;
  for (std::size_t i = 0; i < win; ++i) {
    const double a = static_cast<double>(pcm[startA + i]);
    const double b = static_cast<double>(pcm[startB + i]);
    num += a * b;
    denA += a * a;
    denB += b * b;
  }
  const double den = std::sqrt(denA * denB);
  return den > 1.0e-12 ? (num / den) : 0.0;
}

double windowRms(const std::vector<float>& pcm,
                 std::size_t start,
                 std::size_t win) noexcept {
  if (win == 0u || start >= pcm.size()) return 0.0;
  const std::size_t end = std::min(pcm.size(), start + win);
  const std::size_t count = end - start;
  if (count == 0u) return 0.0;
  double sumSq = 0.0;
  for (std::size_t i = start; i < end; ++i) {
    const double v = static_cast<double>(pcm[i]);
    sumSq += v * v;
  }
  return std::sqrt(sumSq / static_cast<double>(count));
}

double refineFundamentalPeriod(const std::vector<float>& pcm,
                               double expectedPeriod,
                               std::size_t startOffset) noexcept {
  const std::size_t n = pcm.size();
  if (expectedPeriod < 4.0 || startOffset + 64u >= n) return expectedPeriod;
  std::size_t minLag = std::max<std::size_t>(4u, static_cast<std::size_t>(std::floor(expectedPeriod * 0.85)));
  std::size_t maxLag = std::min<std::size_t>(
      (n - startOffset) / 3u,
      static_cast<std::size_t>(std::ceil(expectedPeriod * 1.15)));
  if (maxLag < minLag + 3u && minLag + 3u < (n - startOffset) / 3u) {
    maxLag = minLag + 3u;
  }
  if (maxLag <= minLag) return expectedPeriod;
  const std::size_t win = std::min<std::size_t>(
      static_cast<std::size_t>(std::ceil(expectedPeriod * 3.0)),
      std::min<std::size_t>(512u, (n - startOffset) - maxLag));
  if (win < 16u) return expectedPeriod;

  double bestScore = -2.0;
  double bestLag = expectedPeriod;
  for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
    const double corr = windowCorrelation(pcm, startOffset, startOffset + lag, win);
    const double relDist = std::abs(static_cast<double>(lag) - expectedPeriod) / expectedPeriod;
    const double score = corr - 0.12 * relDist;
    if (score > bestScore) {
      bestScore = score;
      bestLag = static_cast<double>(lag);
    }
  }
  return bestScore > 0.3 ? bestLag : expectedPeriod;
}

void applyLoopCrossfadeFloat(std::vector<float>& pcm,
                             std::size_t loopStart,
                             std::size_t loopEnd,
                             int fadeSamples) noexcept {
  if (fadeSamples <= 0 || loopEnd <= loopStart + 4u || loopEnd > pcm.size()) return;
  const std::size_t loopLen = loopEnd - loopStart;
  if (loopStart == 0u) {
    const std::size_t declick = std::min<std::size_t>({8u, static_cast<std::size_t>(fadeSamples), loopLen / 4u});
    if (declick == 0u) return;
    const double seamDelta = static_cast<double>(pcm[0] - pcm[loopEnd - 1u]);
    for (std::size_t i = 0; i < declick; ++i) {
      const double t = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(i + 1u) / static_cast<double>(declick)));
      pcm[loopEnd - declick + i] = static_cast<float>(static_cast<double>(pcm[loopEnd - declick + i]) + t * seamDelta);
    }
    return;
  }
  const std::size_t maxFade = std::min<std::size_t>({
      static_cast<std::size_t>(fadeSamples),
      loopLen / 4u,
      loopStart,
  });
  if (maxFade == 0u) return;
  for (std::size_t i = 0; i < maxFade; ++i) {
    const double t = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(i + 1u) / static_cast<double>(maxFade + 1u)));
    const std::size_t tailIdx = loopEnd - maxFade + i;
    const std::size_t preIdx = loopStart - maxFade + i;
    pcm[tailIdx] = static_cast<float>((1.0 - t) * static_cast<double>(pcm[tailIdx]) +
                                      t * static_cast<double>(pcm[preIdx]));
  }
}

void applyLoopCrossfade(std::vector<std::int16_t>& pcm,
                        std::size_t loopStart,
                        std::size_t loopEnd,
                        int fadeSamples) noexcept {
  if (fadeSamples <= 0 || loopEnd <= loopStart + 4u || loopEnd > pcm.size()) return;
  const std::size_t loopLen = loopEnd - loopStart;
  if (loopStart == 0u) {
    const std::size_t declick = std::min<std::size_t>({8u, static_cast<std::size_t>(fadeSamples), loopLen / 4u});
    if (declick == 0u) return;
    const double seamDelta = static_cast<double>(pcm[0] - pcm[loopEnd - 1u]);
    for (std::size_t i = 0; i < declick; ++i) {
      const double t = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(i + 1u) / static_cast<double>(declick)));
      const double v = static_cast<double>(pcm[loopEnd - declick + i]) + t * seamDelta;
      pcm[loopEnd - declick + i] = static_cast<std::int16_t>(std::clamp<long long>(std::llround(v), -32768, 32767));
    }
    return;
  }
  const std::size_t maxFade = std::min<std::size_t>({
      static_cast<std::size_t>(fadeSamples),
      loopLen / 4u,
      loopStart,
  });
  if (maxFade == 0u) return;
  for (std::size_t i = 0; i < maxFade; ++i) {
    const double t = 0.5 * (1.0 - std::cos(kPi * static_cast<double>(i + 1u) / static_cast<double>(maxFade + 1u)));
    const std::size_t tailIdx = loopEnd - maxFade + i;
    const std::size_t preIdx = loopStart - maxFade + i;
    const double blended = (1.0 - t) * static_cast<double>(pcm[tailIdx]) +
                           t * static_cast<double>(pcm[preIdx]);
    pcm[tailIdx] = static_cast<std::int16_t>(std::clamp<long long>(std::llround(blended), -32768, 32767));
  }
}

// Detect a phase-beating period in a detuned FM render using the short-time RMS envelope.
struct PhaseBeatDetection {
  bool found = false;
  double beatHz = 0.0;
  double periodMs = 0.0;
  std::size_t periodHops = 0;
  std::size_t cycleStartHop = 0;
  std::vector<double> rmsEnvelope;
};

PhaseBeatDetection detectPhaseBeat(const std::vector<float>& detunedPcm,
                                   unsigned sampleRate,
                                   double maxPhaseCycleMs) {
  PhaseBeatDetection out;
  const std::size_t hop = std::max<std::size_t>(1u, static_cast<std::size_t>(std::llround(sampleRate * 0.020)));  // 20 ms (50 Hz IT tick)
  if (detunedPcm.size() < hop * 8u) return out;
  const std::size_t numHops = detunedPcm.size() / hop;
  out.rmsEnvelope.resize(numHops, 0.0);
  double maxRms = 0.0;
  for (std::size_t h = 0; h < numHops; ++h) {
    double sumSq = 0.0;
    const std::size_t base = h * hop;
    for (std::size_t i = 0; i < hop; ++i) {
      const double v = static_cast<double>(detunedPcm[base + i]);
      sumSq += v * v;
    }
    const double rms = std::sqrt(sumSq / static_cast<double>(hop));
    out.rmsEnvelope[h] = rms;
    maxRms = std::max(maxRms, rms);
  }
  if (maxRms <= 1.0e-5) return out;
  for (double& v : out.rmsEnvelope) v /= maxRms;

  const std::size_t startHop = std::min<std::size_t>(2u, numHops / 6u);
  const std::size_t maxLag = std::min<std::size_t>(
      numHops / 2u,
      std::max<std::size_t>(4u, static_cast<std::size_t>(std::ceil(maxPhaseCycleMs / 20.0))));
  const std::size_t minLag = 2u;  // 40 ms minimum

  // Subtract mean over analysis slice.
  double mean = 0.0;
  std::size_t count = numHops - startHop;
  for (std::size_t h = startHop; h < numHops; ++h) mean += out.rmsEnvelope[h];
  mean /= static_cast<double>(std::max<std::size_t>(1u, count));

  double var = 0.0;
  for (std::size_t h = startHop; h < numHops; ++h) {
    const double d = out.rmsEnvelope[h] - mean;
    var += d * d;
  }
  // If variance is tiny there is no audible amplitude beating.
  const double stdDev = std::sqrt(var / static_cast<double>(std::max<std::size_t>(1u, count)));
  if (stdDev < 0.04) return out;

  double bestCorr = -1.0;
  std::size_t bestLag = 0;
  for (std::size_t lag = minLag; lag <= maxLag && lag + startHop + 4u < numHops; ++lag) {
    double num = 0.0;
    double denA = 0.0;
    double denB = 0.0;
    for (std::size_t h = startHop; h + lag < numHops; ++h) {
      const double a = out.rmsEnvelope[h] - mean;
      const double b = out.rmsEnvelope[h + lag] - mean;
      num += a * b;
      denA += a * a;
      denB += b * b;
    }
    const double den = std::sqrt(denA * denB);
    if (den <= 1.0e-12) continue;
    const double corr = num / den;
    if (corr > bestCorr) {
      bestCorr = corr;
      bestLag = lag;
    }
  }
  if (bestLag >= minLag && bestCorr >= 0.45) {
    out.found = true;
    out.periodHops = bestLag;
    out.periodMs = static_cast<double>(bestLag) * 20.0;
    out.beatHz = 1000.0 / out.periodMs;
    out.cycleStartHop = startHop;
  }
  return out;
}

// Synthesize an IT-compatible looping volume envelope (up to 24 nodes) from a detuned RMS trace
// (the Sonic 1 Green Hill lead trick: tiny single-cycle wave + looping phase-mimic volume envelope).
config::TrackerEnvelope synthesizePhaseVolumeEnvelope(const PhaseBeatDetection& beat,
                                                    double fallbackPeriodMs) {
  config::TrackerEnvelope env;
  env.enabled = true;
  env.loop = true;

  if (beat.rmsEnvelope.empty()) return env;

  const std::size_t cycleStart = beat.found ? beat.cycleStartHop : std::min<std::size_t>(2u, beat.rmsEnvelope.size() - 1u);
  const std::size_t cycleHops = beat.found
                                    ? std::max<std::size_t>(4u, beat.periodHops)
                                    : std::clamp<std::size_t>(
                                          static_cast<std::size_t>(std::llround(fallbackPeriodMs / 20.0)),
                                          4u, std::max<std::size_t>(4u, beat.rmsEnvelope.size() - cycleStart));
  const std::size_t totalHops = std::min(beat.rmsEnvelope.size(), cycleStart + cycleHops + 1u);

  // Pick attack hops + evenly spaced cycle hops capped at 24 total points.
  std::vector<std::size_t> chosen;
  for (std::size_t h = 0; h < cycleStart; ++h) chosen.push_back(h);
  const std::size_t loopBeginNode = chosen.size();
  const std::size_t maxCycleNodes = (loopBeginNode < 20u) ? (24u - loopBeginNode) : 4u;
  const std::size_t cycleSpan = (totalHops > cycleStart) ? (totalHops - cycleStart) : 1u;
  const std::size_t stepCount = std::min(cycleSpan, maxCycleNodes);
  for (std::size_t k = 0; k < stepCount; ++k) {
    const std::size_t h = cycleStart + (stepCount > 1u ? (k * (cycleSpan - 1u)) / (stepCount - 1u) : 0u);
    if (chosen.empty() || chosen.back() != h) chosen.push_back(h);
  }
  if (chosen.size() < 2u) {
    chosen = {0u, std::min<std::size_t>(1u, beat.rmsEnvelope.size() - 1u)};
  }

  for (std::size_t h : chosen) {
    config::TrackerEnvelopePoint pt;
    pt.tick = static_cast<int>(h);
    pt.value = std::clamp(static_cast<int>(std::lround(beat.rmsEnvelope[h] * 64.0)), 0, 64);
    env.points.push_back(pt);
  }
  // Ensure loop wraps cleanly to the same level.
  if (env.points.size() > loopBeginNode + 1u) {
    env.points.back().value = env.points[loopBeginNode].value;
  }
  env.loopBegin = static_cast<int>(std::min(loopBeginNode, env.points.size() - 1u));
  env.loopEnd = static_cast<int>(env.points.size() - 1u);
  return env;
}

// Build an IT volume envelope approximating the YM2612 / matched hardware ADSR lane.
// Uses a 50 Hz canonical tick base (20 ms/tick; it_write scales to the song's IT tempo)
// and samples exponential dB segments for both DR (initial decay) and SR (held decay).
config::TrackerEnvelope buildAdsrTrackerEnvelope(const hub::HubAdsrLane& lane) {
  config::TrackerEnvelope env;
  env.enabled = true;
  env.loop = false;
  env.sustain = false;

  constexpr double kTickMs = 20.0;  // 50 Hz canonical tick rate
  constexpr int kMaxPoints = 25;    // IT format ceiling
  auto secToTick = [&](double s) {
    return std::clamp(static_cast<int>(std::llround((std::max(0.0, s) * 1000.0) / kTickMs)), 0, 255);
  };
  auto ampToVal = [](double amp) {
    return std::clamp(static_cast<int>(std::lround(std::clamp(amp, 0.0, 1.0) * 64.0)), 0, 64);
  };
  auto pushPoint = [&](int tick, int val) {
    if (static_cast<int>(env.points.size()) >= kMaxPoints) return;
    tick = std::clamp(tick, 0, 255);
    val = std::clamp(val, 0, 64);
    if (!env.points.empty()) {
      if (env.points.back().tick >= 255) return;
      if (tick <= env.points.back().tick) tick = env.points.back().tick + 1;
    }
    env.points.push_back({tick, val});
  };
  auto appendExpDecay = [&](double startAmp, double targetAmp, double totalSec, int segments,
                            bool endAtZero) {
    if (env.points.empty() || segments < 1) return;
    const int startTick = env.points.back().tick;
    const int spanTicks = std::clamp(secToTick(totalSec), 1, std::max(1, 255 - startTick));
    const double safeStart = std::max(0.004, startAmp);
    const double endRatio = endAtZero ? 0.004 : std::clamp(targetAmp / safeStart, 0.004, 1.0);
    for (int s = 1; s <= segments; ++s) {
      const double u = static_cast<double>(s) / static_cast<double>(segments);
      const int tick = startTick + static_cast<int>(std::lround(u * static_cast<double>(spanTicks)));
      const double amp = (endAtZero && s == segments) ? 0.0 : (safeStart * std::pow(endRatio, u));
      pushPoint(tick, ampToVal(amp));
    }
  };

  const int attackTick = std::max(0, secToTick(lane.attackSeconds));
  if (attackTick == 0) {
    pushPoint(0, 64);
  } else {
    pushPoint(0, 0);
    pushPoint(attackTick, 64);
  }

  double currentAmp = 1.0;
  // Initial decay stage (DR -> SL). When SL==15 (sustainLevel ~ 0), decay -48 dB to silence.
  if (lane.sustainLevel < 0.99 && lane.decaySeconds > 0.001) {
    if (lane.sustainLevel <= 0.005) {
      appendExpDecay(1.0, 0.0, lane.decaySeconds * 0.5, 5, true);
      currentAmp = 0.0;
    } else {
      appendExpDecay(1.0, lane.sustainLevel, lane.decaySeconds, 3, false);
      currentAmp = lane.sustainLevel;
    }
  } else {
    currentAmp = std::clamp(lane.sustainLevel, 0.0, 1.0);
  }

  // Sustain / Release stage.
  if (lane.sustainDecaySeconds > 0.001 && currentAmp > 0.01) {
    // YM2612 SR > 0 fades exponentially to silence while the note is held (no frozen sustain node).
    env.sustain = false;
    appendExpDecay(currentAmp, 0.0, lane.sustainDecaySeconds * 0.5, 6, true);
  } else if (currentAmp > 0.005) {
    // SR == 0 holds the sustain level until note-off, then decays via RR.
    env.sustain = true;
    env.sustainBegin = static_cast<int>(env.points.size() - 1u);
    env.sustainEnd = env.sustainBegin;
    appendExpDecay(currentAmp, 0.0, std::max(0.02, lane.releaseSeconds * 0.5), 3, true);
  }
  return env;
}

std::size_t resolveBlockAlignment(const FmBakeOptions& options) noexcept {
  switch (options.blockAlign) {
    case FmBlockAlignTarget::None:
      return 0;
    case FmBlockAlignTarget::SnesBrr16:
      return play::kSnesBrrSamplesPerBlock;
    case FmBlockAlignTarget::PsxSpu28:
      return play::kPsxSamplesPerBlock;
    case FmBlockAlignTarget::Auto:
      if (isSnesDriverId(options.targetDriverId)) return play::kSnesBrrSamplesPerBlock;
      if (isPsxDriverId(options.targetDriverId)) return play::kPsxSamplesPerBlock;
      return 0;
  }
  return 0;
}

void materializeSpuAdpcmSection(play::AkaoBank& bank, std::vector<std::string>& report) {
  constexpr std::uint32_t kSpuDest = 0x1010;
  bank.spuDest = kSpuDest;
  bank.samples.clear();
  bank.collections.clear();
  int encodedRows = 0;
  int silentRows = 0;
  const std::size_t pcmRows = std::min(bank.articulations.size(), bank.sourcePcm.size());
  for (std::size_t i = 0; i < pcmRows; ++i) {
    play::AkaoArticulation& art = bank.articulations[i];
    play::AkaoBank::SourcePcm& row = bank.sourcePcm[i];
    std::vector<std::int16_t> pcm;
    std::size_t loopStart = 0;
    bool looped = false;
    const double sourceRate = row.sampleRate > 0
                                  ? static_cast<double>(row.sampleRate)
                                  : (art.storedRateHz > 0 ? static_cast<double>(art.storedRateHz) : 44100.0);
    double encodedRate = 44100.0;
    const int baseUnity = row.rootKey >= 0 ? row.rootKey : art.unityKey;
    if (!row.pcm.empty()) {
      const bool wantsLoop = row.looped && row.loopEnd > row.loopStart + 1;
      if (wantsLoop) {
        std::size_t end = row.pcm.size();
        if (row.loopEnd > 0) end = std::min<std::size_t>(end, row.loopEnd);
        loopStart = std::min<std::size_t>(row.loopStart, end > 0 ? end - 1 : 0);
        pcm.assign(row.pcm.begin(), row.pcm.begin() + static_cast<std::ptrdiff_t>(end));
        play::HardwareLoopAlignOptions alignOptions;
        alignOptions.sourceRate = sourceRate;
        alignOptions.preferredRate = 44100.0;
        alignOptions.blockSamples = play::kPsxSamplesPerBlock;
        alignOptions.maxCopies = 8;
        const play::HardwareLoopAlignResult aligned =
            play::alignLoopedPcmForHardwareBlock(pcm, loopStart, alignOptions);
        if (!aligned.pcm.empty()) {
          pcm = aligned.pcm;
          loopStart = aligned.loopStart;
          encodedRate = aligned.encodedRateHz > 0.0 ? aligned.encodedRateHz : 44100.0;
          looped = pcm.size() > loopStart + play::kPsxSamplesPerBlock;
        } else {
          looped = false;
        }
      } else {
        pcm = row.pcm;
        if (std::abs(sourceRate - 44100.0) > 0.5) {
          pcm = play::resamplePcm(pcm, sourceRate, 44100.0, -1, false);
        }
      }
    }
    if (!pcm.empty()) {
      const play::AdpcmStream stream =
          play::encodeSpuAdpcm(pcm, looped ? static_cast<std::int64_t>(loopStart) : -1);
      if (!stream.blocks.empty()) {
        art.spuStart = kSpuDest + static_cast<std::uint32_t>(bank.samples.size());
        art.spuLoop = stream.looped ? art.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16u)
                                    : art.spuStart;
        splitUnityAndCents(baseUnity, 44100.0, encodedRate, art.unityKey, art.fineTuneCents);
        art.fineTuneCents += row.tuneCents;
        art.storedRateHz = static_cast<std::uint32_t>(std::lround(encodedRate));
        bank.samples.insert(bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
        ++encodedRows;
        continue;
      }
    }
    const std::vector<std::int16_t> silence(play::kPsxSamplesPerBlock, 0);
    const play::AdpcmStream silent = play::encodeSpuAdpcm(silence, -1);
    art.spuStart = kSpuDest + static_cast<std::uint32_t>(bank.samples.size());
    art.spuLoop = art.spuStart;
    art.storedRateHz = 44100;
    bank.samples.insert(bank.samples.end(), silent.blocks.begin(), silent.blocks.end());
    ++silentRows;
  }
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  report.push_back("FM bank bake: " + std::to_string(encodedRows) +
                   " PCM row(s) encoded as PlayStation SPU-ADPCM, " +
                   std::to_string(bank.samples.size()) + " byte(s)" +
                   (silentRows != 0
                        ? "; " + std::to_string(silentRows) +
                              " row(s) carry no PCM and use a silent placeholder"
                        : std::string()));
}

base::Result<FmBakeResult> bakeFmPatchLegacy(const config::FmPatch& patch,
                                             const FmBakeOptions& options) {
  FmBakeResult result;
  const int key = std::clamp(options.key, 0, 127);
  double peak = 0.0;
  std::vector<float> mono = renderFmFloatMono(
      patch, options.sampleRate, std::clamp(options.oversample, 1, 4), key,
      options.chordIntervals, options.holdSeconds, options.tailSeconds, &peak);
  if (mono.empty()) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue, "FM bake: renderer refused the plan"}};
  }
  result.pcm.reserve(mono.size());
  for (float s : mono) {
    result.pcm.push_back(static_cast<std::int16_t>(
        std::clamp<long long>(std::llround(static_cast<double>(s) * 32767.0), -32768, 32767)));
  }
  result.peak = peak;
  result.sampleRate = options.sampleRate;
  result.rootKey = key;
  if (options.suggestLoop) {
    const double loopEndSeconds =
        options.loopEndSeconds > 0.0 ? options.loopEndSeconds : std::max(0.0, options.holdSeconds - 0.1);
    const double startSeconds = std::clamp(options.loopStartSeconds, 0.0, loopEndSeconds);
    const auto start = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        result.pcm.size(), static_cast<std::uint64_t>(std::llround(startSeconds * options.sampleRate))));
    const auto end = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        result.pcm.size(), static_cast<std::uint64_t>(std::llround(loopEndSeconds * options.sampleRate))));
    result.loopStart = start;
    result.loopEnd = end;
    result.looped = end > start + 16;
  }
  result.brrBytes = brrByteSize(result.pcm.size());
  result.spuBytes = spuByteSize(result.pcm.size());
  return {.value = std::move(result), .error = {}};
}

std::uint32_t estimateItemBytes(const FmInstrumentBakePlan& item,
                                std::string_view targetDriverId) noexcept {
  if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone) {
    const std::size_t n = static_cast<std::size_t>(std::max(16, ((item.psgOptions.loopLengthSamples + 15) / 16) * 16));
    if (isSnesDriverId(targetDriverId)) return (brrByteSize(n) + 15u) & ~15u;
    if (isPsxDriverId(targetDriverId)) return spuByteSize(n);
    return static_cast<std::uint32_t>(n * 2u);
  }
  if (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
    const bool hwNoise = item.psgOptions.useHardwareNoiseGenerator ||
                         item.psgOptions.noiseMode == PsgNoiseConvertMode::HardwareNoiseGenerator;
    const std::size_t n = hwNoise
                              ? 16u
                              : static_cast<std::size_t>(std::max(16, ((item.psgOptions.loopLengthSamples + 15) / 16) * 16));
    if (isSnesDriverId(targetDriverId)) return (brrByteSize(n) + 15u) & ~15u;
    if (isPsxDriverId(targetDriverId)) return spuByteSize(n);
    return static_cast<std::uint32_t>(n * 2u);
  }
  const unsigned effRate = static_cast<unsigned>(std::clamp<int>(
      static_cast<int>(item.options.sampleRate) / std::max(1, item.options.decimationFactor),
      4000, 48000));
  const double freq = midiToHz(static_cast<double>(std::clamp(item.options.key, 0, 127)));
  const double cycleSamples = std::max(8.0, static_cast<double>(effRate) / std::max(20.0, freq));
  const bool trimBefore = item.options.trimStart || item.options.loopMode == FmLoopMode::TrimmedSingleCycle;
  const double extraTailSamples =
      (item.options.loopMode != FmLoopMode::OneShot && !item.options.trimEnd)
          ? (0.25 * static_cast<double>(effRate))
          : 0.0;
  const double startSamplesEst =
      item.options.loopStartSamples >= 0
          ? static_cast<double>(item.options.loopStartSamples)
          : (std::max(0.0, item.options.loopPositionMs) * 0.001 * effRate);
  const double endSamplesEst =
      item.options.loopEndSamples > 0
          ? static_cast<double>(item.options.loopEndSamples)
          : (item.options.loopEndMs > 0.0 ? item.options.loopEndMs * 0.001 * effRate : 0.0);
  double estSamples = 0.0;
  switch (item.options.loopMode) {
    case FmLoopMode::TrimmedSingleCycle:
    case FmLoopMode::ShortLoopWithPhaseEnvelope:
      estSamples = (endSamplesEst > startSamplesEst)
                       ? (endSamplesEst - startSamplesEst)
                       : (cycleSamples * std::max(1, item.options.loopCycles));
      estSamples += extraTailSamples;
      break;
    case FmLoopMode::AttackPlusShortLoop: {
      const double rawEnd = (endSamplesEst > startSamplesEst)
                                ? endSamplesEst
                                : (startSamplesEst + cycleSamples * std::max(1, item.options.loopCycles));
      estSamples = trimBefore ? (rawEnd - startSamplesEst) : rawEnd;
      estSamples += extraTailSamples;
      break;
    }
    case FmLoopMode::PhaseCycleLoop: {
      const double phaseMs = item.analysis.estimatedPhaseCycleMs > 0.0
                                 ? std::min(item.analysis.estimatedPhaseCycleMs, item.options.maxPhaseCycleMs)
                                 : std::min(220.0, item.options.maxPhaseCycleMs);
      const double rawEnd = (endSamplesEst > startSamplesEst)
                                ? endSamplesEst
                                : (startSamplesEst + phaseMs * 0.001 * effRate);
      estSamples = trimBefore ? (rawEnd - startSamplesEst) : rawEnd;
      estSamples += extraTailSamples;
      break;
    }
    case FmLoopMode::OneShot:
      estSamples = (std::max(0.08, item.options.holdSeconds) + std::max(0.0, item.options.tailSeconds)) * effRate;
      break;
  }
  const auto n = static_cast<std::size_t>(std::ceil(std::max(16.0, estSamples)));
  const std::uint32_t splitCount =
      static_cast<std::uint32_t>(std::max<std::size_t>(1u, item.options.multiSampleKeys.size()));
  if (isSnesDriverId(targetDriverId)) {
    const std::uint32_t raw = brrByteSize(n);
    return ((raw + 15u) & ~15u) * splitCount;  // match 16-byte ARAM placement alignment
  }
  if (isPsxDriverId(targetDriverId)) return spuByteSize(n) * splitCount;
  return static_cast<std::uint32_t>(n * 2u) * splitCount;
}

std::uint32_t estimateNonFmBytes(const play::AkaoBank& bank,
                                 std::string_view targetDriverId) noexcept {
  std::uint32_t total = 0;
  const std::size_t rows = bank.articulations.size();
  for (std::size_t i = 0; i < rows; ++i) {
    const bool managedInPlan = i < bank.genesisPatches.size() &&
                               ((bank.genesisPatches[i].kind == config::GenesisVoiceKind::Fm &&
                                 bank.genesisPatches[i].hasFm) ||
                                bank.genesisPatches[i].kind == config::GenesisVoiceKind::PsgTone ||
                                bank.genesisPatches[i].kind == config::GenesisVoiceKind::PsgNoise);
    if (managedInPlan) continue;
    const std::size_t len = i < bank.sourcePcm.size() ? bank.sourcePcm[i].pcm.size() : 0u;
    if (len == 0) continue;
    if (isSnesDriverId(targetDriverId)) total += brrByteSize(len);
    else if (isPsxDriverId(targetDriverId)) total += spuByteSize(len);
    else total += static_cast<std::uint32_t>(len * 2u);
  }
  return total;
}

}  // namespace

std::uint8_t fmCarrierMaskForAlgorithm(std::uint8_t algorithm) noexcept {
  switch (algorithm & 7u) {
    case 0:
    case 1:
    case 2:
    case 3:
      return 0x08u;  // OP4 (S4)
    case 4:
      return 0x0Au;  // OP2 + OP4 (S2, S4)
    case 5:
    case 6:
      return 0x0Eu;  // OP2 + OP3 + OP4
    default:
      return 0x0Fu;  // OP1 + OP2 + OP3 + OP4
  }
}

bool isSnesDriverId(std::string_view targetDriverId) noexcept {
  return targetDriverId == "snes" || targetDriverId == "ff4" || targetDriverId == "ff5" ||
         targetDriverId == "ff6" || targetDriverId == "ct" || targetDriverId == "rd" ||
         targetDriverId == "smw" || targetDriverId == "sd2" || targetDriverId == "sd3" ||
         targetDriverId == "smrpg" || targetDriverId == "lufia1" || targetDriverId == "lufia2" ||
         targetDriverId == "mmx1" || targetDriverId == "mmx2" || targetDriverId == "konami" ||
         targetDriverId == "snesmod" || targetDriverId == "ninspc";
}

bool isPsxDriverId(std::string_view targetDriverId) noexcept {
  return targetDriverId == "ff7" || targetDriverId == "ff8" || targetDriverId == "ff9" ||
         targetDriverId == "pe" || targetDriverId == "psx" || targetDriverId == "ps1" ||
         targetDriverId == "ps2" || targetDriverId == "ffx" || targetDriverId == "smd";
}

bool isAkaoLegatoDriverId(std::string_view targetDriverId) noexcept {
  return targetDriverId == "ff7" || targetDriverId == "ff8" || targetDriverId == "ff9";
}

std::uint32_t estimateBytesForTarget(const FmBakeResult& baked,
                                     std::string_view targetDriverId) noexcept {
  if (isSnesDriverId(targetDriverId)) return baked.brrBytes;
  if (isPsxDriverId(targetDriverId)) return baked.spuBytes;
  return static_cast<std::uint32_t>(baked.pcm.size() * 2u);
}

FmPatchAnalysis analyzeFmPatchForSample(const config::FmPatch& patch,
                                        int referenceKey,
                                        std::string_view targetDriverId) {
  (void)targetDriverId;
  FmPatchAnalysis info;
  info.algorithm = patch.algorithm & 7u;
  info.carrierMask = fmCarrierMaskForAlgorithm(info.algorithm);
  info.carrierCount = 0;

  int bestTl = 999;
  int domOp = 3;
  std::vector<double> carrierDetuneDeltas;
  std::vector<double> allActiveDetuneDeltas;
  double maxModSettleMs = 0.0;
  bool allCarriersFastDecay = true;

  std::uint16_t fnum = 0;
  std::uint8_t block = 0;
  const int safeKey = std::clamp(referenceKey, 12, 108);
  keyToFnumBlock(static_cast<double>(safeKey), fnum, block);
  const int kc = chip::ym2612::keycode(fnum, block);

  for (int i = 0; i < 4; ++i) {
    const auto& op = patch.operators[static_cast<std::size_t>(i)];
    const bool isCarrier = (info.carrierMask & (1u << i)) != 0;
    const bool active = op.totalLevel < 100;
    const double df = (op.detune != 0) ? operatorDetuneDeltaHz(op, safeKey) : 0.0;

    if (active && op.detune != 0) {
      info.hasDetune = true;
      allActiveDetuneDeltas.push_back(df);
    }

    if (isCarrier) {
      ++info.carrierCount;
      const auto& domCur = patch.operators[static_cast<std::size_t>(domOp)];
      if (op.totalLevel < bestTl ||
          (op.totalLevel == bestTl &&
           (op.releaseRate < domCur.releaseRate ||
            (op.releaseRate == domCur.releaseRate && op.sustainLevel < domCur.sustainLevel)))) {
        bestTl = op.totalLevel;
        domOp = i;
      }
      if (active && op.detune != 0) {
        info.hasCarrierDetune = true;
        carrierDetuneDeltas.push_back(df);
      }
      const double dSec = chip::ym2612::decaySeconds(op.decayRate, op.sustainLevel, kc, op.rateScaling);
      // A carrier only has ultra-fast drum-like decay if it actually drops to near-silence
      // (SL >= 14 with DR >= 20 and dSec in (0, 0.12s), or SR >= 20). SL == 0 holds full volume
      // forever (dSec == 0.0) and is NEVER fast-decaying.
      const bool carrierUltraFastDrop =
          (op.sustainLevel >= 14 && op.decayRate >= 20 && dSec > 0.0 && dSec < 0.12) ||
          (op.sustainRate >= 20);
      if (!carrierUltraFastDrop) {
        allCarriersFastDecay = false;
      }
    } else if (active) {
      const double aSec = chip::ym2612::attackSeconds(op.attackRate, kc, op.rateScaling);
      const double dSec = chip::ym2612::decaySeconds(op.decayRate, op.sustainLevel, kc, op.rateScaling);
      const double settleMs = std::min(350.0, (aSec + std::min(dSec, 0.35)) * 1000.0);
      maxModSettleMs = std::max(maxModSettleMs, settleMs);
      if (op.attackRate < 28 ||
          (op.decayRate > 0 && op.decayRate < 26 && op.sustainLevel >= 2) ||
          op.sustainRate > 0) {
        info.hasTimeVaryingModulation = true;
      }
    }
  }

  info.dominantCarrierOp = domOp;
  info.isPercussive = info.carrierCount > 0 && allCarriersFastDecay;
  // Combine static operator rates with a fast 260 ms rendered-signal envelope & periodicity probe
  // so sustained leads, organs, basses, and tonal plucks default to Short Loop while only genuine
  // short transient drums/hits default to One-Shot.
  if (info.carrierCount > 0) {
    constexpr unsigned kProbeRate = 16000u;
    double probePeak = 0.0;
    const std::vector<float> probe =
        renderFmFloatMono(patch, kProbeRate, 1, safeKey, {}, 0.26, 0.0, &probePeak);
    if (!probe.empty() && probePeak > 1.0e-5) {
      const std::size_t rmsWin = 160u;  // 10 ms
      double earlyPeakRms = 0.0;
      const std::size_t earlyLimit = std::min(probe.size(), static_cast<std::size_t>(1600u));
      for (std::size_t pos = 0; pos + rmsWin <= earlyLimit; pos += rmsWin / 2u) {
        earlyPeakRms = std::max(earlyPeakRms, windowRms(probe, pos, rmsWin));
      }
      const std::size_t tailStart = std::min(probe.size(), static_cast<std::size_t>(2560u));  // 160 ms
      const std::size_t tailEnd = std::min(probe.size(), static_cast<std::size_t>(3840u));    // 240 ms
      const double tailRms = (tailEnd > tailStart) ? windowRms(probe, tailStart, tailEnd - tailStart) : 0.0;
      const double tailRatio = (earlyPeakRms > 1.0e-6) ? (tailRms / earlyPeakRms) : 0.0;

      const double expectedPeriod = static_cast<double>(kProbeRate) / std::max(20.0, midiToHz(static_cast<double>(safeKey)));
      const std::size_t corrStart = std::min(probe.size(), static_cast<std::size_t>(240u));  // 15 ms
      const std::size_t corrWin = std::clamp<std::size_t>(
          static_cast<std::size_t>(std::llround(expectedPeriod * 2.0)), 12u, 256u);
      const std::size_t minLag = std::max<std::size_t>(4u, static_cast<std::size_t>(std::floor(expectedPeriod * 0.45)));
      const std::size_t maxLagRaw = std::max<std::size_t>(minLag + 1u, static_cast<std::size_t>(std::ceil(expectedPeriod * 2.2)));
      double bestCorr = 0.0;
      if (corrStart + minLag + corrWin <= probe.size()) {
        const std::size_t maxLag = std::min(maxLagRaw, probe.size() - corrStart - corrWin);
        for (std::size_t lag = minLag; lag <= maxLag; ++lag) {
          bestCorr = std::max(bestCorr, windowCorrelation(probe, corrStart, corrStart + lag, corrWin));
        }
      }

      if (tailRatio >= 0.08) {
        info.isPercussive = false;
      } else if (tailRatio < 0.025 && (bestCorr < 0.72 || allCarriersFastDecay)) {
        info.isPercussive = true;
      } else {
        info.isPercussive = false;
      }
    }
  }
  info.estimatedModSettleMs = std::clamp(maxModSettleMs > 0.0 ? maxModSettleMs : 60.0, 20.0, 350.0);

  // Estimate beat frequency from carrier-vs-carrier or active detune spread.
  const std::vector<double>& deltas =
      carrierDetuneDeltas.size() >= 2 ? carrierDetuneDeltas : allActiveDetuneDeltas;
  if (deltas.size() >= 2) {
    const auto [minIt, maxIt] = std::minmax_element(deltas.begin(), deltas.end());
    const double spreadHz = std::abs(*maxIt - *minIt);
    if (spreadHz > 0.15) {
      info.estimatedBeatHz = spreadHz;
      info.estimatedPhaseCycleMs = 1000.0 / spreadHz;
    }
  } else if (deltas.size() == 1 && std::abs(deltas[0]) > 0.15) {
    info.estimatedBeatHz = std::abs(deltas[0]);
    info.estimatedPhaseCycleMs = 1000.0 / info.estimatedBeatHz;
  }
  info.oddOrLongDetune = info.hasDetune &&
                         (info.estimatedPhaseCycleMs <= 0.0 || info.estimatedPhaseCycleMs > 500.0);

  // Matched ADSR from dominant carrier operator using actual keyCode and rateScaling (RS).
  const auto& dom = patch.operators[static_cast<std::size_t>(domOp)];
  info.matchedAdsr.attackSeconds = chip::ym2612::attackSeconds(dom.attackRate, kc, dom.rateScaling);
  info.matchedAdsr.exponentialAttack = true;
  info.matchedAdsr.decaySeconds = chip::ym2612::decaySeconds(dom.decayRate, dom.sustainLevel, kc, dom.rateScaling);
  info.matchedAdsr.sustainLevel =
      std::clamp(dom.sustainLevel == 15 ? 0.0 : std::pow(10.0, (-3.0 * dom.sustainLevel) / 20.0), 0.0, 1.0);
  info.matchedAdsr.sustainDecaySeconds =
      dom.sustainRate == 0 ? 0.0
                           : chip::ym2612::sustainSeconds(dom.sustainRate, dom.sustainLevel, kc, dom.rateScaling);
  const double fullYmRelSec = chip::ym2612::releaseSeconds(dom.releaseRate, 0, kc, dom.rateScaling);
  info.matchedAdsr.releaseSeconds = fullYmRelSec;
  info.matchedAdsr.linearRelease = false;
  info.matchedPsxAdsrFields = hub::psxAdsrFromHubEnvelope(info.matchedAdsr);
  info.matchedPsxAdsrFields[4] = matchPsxExponentialReleaseShift(fullYmRelSec);
  info.matchedPsxAdsrFields[7] = 4;  // exponential release matching YM2612 dB-linear RR
  const hub::SdspAdsrParams snesAdsr = hub::sdspAdsrFromHubEnvelope(info.matchedAdsr);
  info.matchedSnesAdsr1 = encodeSnesAdsr1(snesAdsr);
  info.matchedSnesAdsr2 = encodeSnesAdsr2(snesAdsr);
  return info;
}

FmBakeOptions recommendFmBakeOptions(const config::FmPatch& patch,
                                     int referenceKey,
                                     std::string_view targetDriverId,
                                     FmConversionPreset preset) {
  const FmPatchAnalysis analysis = analyzeFmPatchForSample(patch, referenceKey, targetDriverId);
  FmBakeOptions opt;
  opt.useSmartLoop = true;
  opt.key = std::clamp(referenceKey, 24, 96);
  opt.targetDriverId = std::string(targetDriverId);
  opt.matchAdsr = true;
  opt.flattenCarrierEnvelope = true;
  opt.normalizePeak = true;
  opt.decimationFactor = 1;
  opt.loopCrossfadeSamples = 8;

  bool trimStartFallback = false;
  const bool snesTarget = isSnesDriverId(targetDriverId) ||
                          preset == FmConversionPreset::SnesAramSaver ||
                          preset == FmConversionPreset::SnesBalanced;
  switch (preset) {
    case FmConversionPreset::SnesAramSaver:
      opt.sampleRate = (opt.key <= 52) ? 16000u : 22050u;
      opt.oversample = 2;
      opt.loopCycles = 1;
      opt.maxLoopStartMs = 95.0;
      opt.blockAlign = FmBlockAlignTarget::SnesBrr16;
      opt.holdSeconds = analysis.isPercussive ? 0.18 : 0.6;
      opt.tailSeconds = 0.12;
      trimStartFallback = (analysis.estimatedModSettleMs < 40.0);
      break;

    case FmConversionPreset::SnesBalanced:
      opt.sampleRate = 22050u;
      opt.oversample = 2;
      opt.loopCycles = 2;
      opt.maxLoopStartMs = 150.0;
      opt.blockAlign = FmBlockAlignTarget::SnesBrr16;
      opt.holdSeconds = analysis.isPercussive ? 0.25 : 0.8;
      opt.tailSeconds = 0.18;
      trimStartFallback = false;
      break;

    case FmConversionPreset::Ps1SpuQuality:
      opt.sampleRate = 32000u;
      opt.oversample = 2;
      opt.loopCycles = 2;
      opt.maxLoopStartMs = 240.0;
      opt.blockAlign = FmBlockAlignTarget::PsxSpu28;
      opt.holdSeconds = analysis.isPercussive ? 0.35 : 1.0;
      opt.tailSeconds = 0.25;
      trimStartFallback = false;
      break;

    case FmConversionPreset::HighQualityIt:
      opt.sampleRate = 44100u;
      opt.oversample = 4;
      opt.loopCycles = 4;
      opt.maxLoopStartMs = 320.0;
      opt.blockAlign = FmBlockAlignTarget::None;
      opt.holdSeconds = analysis.isPercussive ? 0.50 : 1.4;
      opt.tailSeconds = 0.35;
      trimStartFallback = false;
      break;
  }

  if (analysis.isPercussive) {
    if (snesTarget && opt.sampleRate > 32000u) {
      opt.sampleRate = 32000u;
    }
    const bool longTightSnesDrum =
        (preset == FmConversionPreset::SnesAramSaver) &&
        (analysis.matchedAdsr.decaySeconds > 0.25 || (opt.holdSeconds + opt.tailSeconds) > 0.28);
    if (longTightSnesDrum) {
      opt.drumLoopWithDecayEnvelope = true;
      opt.loopMode = FmLoopMode::AttackPlusShortLoop;
      opt.trimStart = false;
      opt.trimEnd = true;
    } else {
      opt.loopMode = FmLoopMode::OneShot;
    }
  } else if (analysis.hasCarrierDetune ||
             (analysis.hasDetune && analysis.estimatedBeatHz >= 0.4)) {
    const bool preservePhaseCycle =
        (preset == FmConversionPreset::HighQualityIt) ||
        (preset == FmConversionPreset::Ps1SpuQuality) ||
        (preset == FmConversionPreset::SnesBalanced &&
         analysis.estimatedPhaseCycleMs > 0.0 && analysis.estimatedPhaseCycleMs <= 300.0);
    if (preservePhaseCycle) {
      opt.loopMode = FmLoopMode::PhaseCycleLoop;
      opt.detuneMode = FmDetuneMode::RecordPhaseCycle;
      opt.maxPhaseCycleMs = (preset == FmConversionPreset::HighQualityIt)
                                ? 2000.0
                                : (preset == FmConversionPreset::Ps1SpuQuality ? 900.0 : 320.0);
      opt.trimStart = false;
      opt.trimEnd = true;
      const FmAutoLoopResult autoLoop = findAutoFmLoop(patch, opt, FmAutoLoopKind::LongLoop);
      if (autoLoop.found) {
        opt.loopStartSamples = static_cast<std::int32_t>(autoLoop.loopStartSamples);
        opt.loopEndSamples = static_cast<std::int32_t>(autoLoop.loopEndSamples);
        opt.loopPositionMs = autoLoop.loopStartMs;
        opt.loopEndMs = autoLoop.loopEndMs;
        opt.loopCycles = std::clamp(autoLoop.detectedCycles, 1, 16);
      } else {
        opt.loopPositionMs = std::min(160.0, analysis.estimatedModSettleMs);
      }
    } else {
      // Detune phase trick: single/double-cycle loop + volume envelope (IT/SNESMOD)
      // or channel-volume tremolo (native SNES).
      opt.loopMode = FmLoopMode::ShortLoopWithPhaseEnvelope;
      opt.detuneMode = FmDetuneMode::MimicWithVolumeEnvelope;
      opt.loopCycles = (preset == FmConversionPreset::SnesAramSaver) ? 1 : 2;
      opt.trimStart = !analysis.hasTimeVaryingModulation;
      opt.trimEnd = true;
      const FmAutoLoopResult autoLoop = findAutoFmLoop(patch, opt, FmAutoLoopKind::ShortLoop);
      if (autoLoop.found) {
        opt.loopStartSamples = static_cast<std::int32_t>(autoLoop.loopStartSamples);
        opt.loopEndSamples = static_cast<std::int32_t>(autoLoop.loopEndSamples);
        opt.loopPositionMs = autoLoop.loopStartMs;
        opt.loopEndMs = autoLoop.loopEndMs;
        opt.loopCycles = std::clamp(autoLoop.detectedCycles, 1, 2);
      } else {
        opt.loopPositionMs = opt.trimStart ? 0.0 : std::min(opt.maxLoopStartMs > 0.0 ? opt.maxLoopStartMs : 95.0,
                                                            analysis.estimatedModSettleMs);
      }
    }
  } else {
    opt.loopMode = FmLoopMode::AttackPlusShortLoop;
    opt.detuneMode = FmDetuneMode::StripForCleanLoop;
    opt.trimStart = analysis.hasTimeVaryingModulation ? false : trimStartFallback;
    opt.trimEnd = true;
    const FmAutoLoopResult autoLoop = findAutoFmLoop(patch, opt, FmAutoLoopKind::ShortLoop);
    if (autoLoop.found) {
      opt.loopStartSamples = static_cast<std::int32_t>(autoLoop.loopStartSamples);
      opt.loopEndSamples = static_cast<std::int32_t>(autoLoop.loopEndSamples);
      opt.loopPositionMs = autoLoop.loopStartMs;
      opt.loopEndMs = autoLoop.loopEndMs;
      opt.loopCycles = std::clamp(autoLoop.detectedCycles, 1, 16);
    } else {
      const double capMs = opt.maxLoopStartMs > 0.0 ? opt.maxLoopStartMs : 120.0;
      opt.loopPositionMs = opt.trimStart ? 0.0 : std::min(capMs, analysis.estimatedModSettleMs);
    }
  }
  return opt;
}

bool hasUnbakedGenesisFm(const play::AkaoBank& bank) noexcept {
  for (const auto& voice : bank.genesisPatches) {
    if (voice.kind == config::GenesisVoiceKind::Fm && voice.hasFm) return true;
  }
  return false;
}

base::Result<FmBakeResult> bakeFmPatchToSample(const config::FmPatch& patch,
                                               const FmBakeOptions& options) {
  if (options.sampleRate < 4000 || options.sampleRate > 192000) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "FM bake: sample rate must be between 4000 and 192000 Hz"}};
  }
  if (!(options.holdSeconds > 0.01) || !(options.tailSeconds >= 0.0)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "FM bake: holdSeconds must be positive and tailSeconds non-negative"}};
  }
  if (!options.useSmartLoop) {
    return bakeFmPatchLegacy(patch, options);
  }

  FmBakeResult result;
  const int key = std::clamp(options.key, 0, 127);
  const int decimation = std::clamp(options.decimationFactor, 1, 4);
  unsigned effRate = std::clamp<unsigned>(options.sampleRate / static_cast<unsigned>(decimation),
                                          4000u, 48000u);
  const int oversample = std::clamp(options.oversample, 1, 8);
  const bool isChord = options.chordIntervals.size() > 1;
  const bool wantsLoop = options.loopMode != FmLoopMode::OneShot || options.drumLoopWithDecayEnvelope;
  const bool wantsPhaseEnv = options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope ||
                             options.detuneMode == FmDetuneMode::MimicWithVolumeEnvelope;
  // Strictly tie phase-cycle recording to the loop mode so detuneMode never hijacks AttackPlusShortLoop.
  const bool wantsPhaseRecord = options.loopMode == FmLoopMode::PhaseCycleLoop;

  const FmPatchAnalysis analysis = analyzeFmPatchForSample(patch, key, options.targetDriverId);
  if (analysis.isPercussive && isSnesDriverId(options.targetDriverId) && effRate > 32000u) {
    effRate = 32000u;
    result.notes.push_back("SNES drum sample rate capped at 32000 Hz");
  }
  const unsigned preDecimRate = effRate * static_cast<unsigned>(decimation);
  result.rootKey = key;
  result.sampleRate = effRate;
  result.detectedBeatHz = analysis.estimatedBeatHz;
  result.detectedBeatPeriodMs = analysis.estimatedPhaseCycleMs;

  if (options.matchAdsr) {
    result.hasMatchedAdsr = true;
    if (wantsLoop && !options.drumLoopWithDecayEnvelope && options.flattenCarrierEnvelope) {
      result.matchedPsxAdsrFields = analysis.matchedPsxAdsrFields;
      result.matchedSnesAdsr1 = analysis.matchedSnesAdsr1;
      result.matchedSnesAdsr2 = analysis.matchedSnesAdsr2;
    } else {
      // One-shot or unflattened FM render already bakes the YM2612 attack/decay/sustain into the PCM;
      // keep only the matched release rate so playback never double-decays the voice.
      result.matchedPsxAdsrFields = kNeutralFullAdsrFields;
      result.matchedPsxAdsrFields[4] = analysis.matchedPsxAdsrFields[4];
      result.matchedPsxAdsrFields[7] = 4;
      result.matchedSnesAdsr1 = 0xFFu;
      result.matchedSnesAdsr2 = 0xE0u;
    }
  }

  // Decide the render patch (carrier flatten + detune stripping).
  config::FmPatch renderPatch = patch;
  const bool stripDt = (options.detuneMode == FmDetuneMode::StripForCleanLoop ||
                        options.detuneMode == FmDetuneMode::MimicWithVolumeEnvelope ||
                        options.loopMode == FmLoopMode::TrimmedSingleCycle ||
                        options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope) &&
                       !wantsPhaseRecord;
  if (stripDt) {
    renderPatch = stripDetune(renderPatch);
  }
  if (wantsLoop && !options.drumLoopWithDecayEnvelope && options.matchAdsr && options.flattenCarrierEnvelope) {
    renderPatch = flattenCarrierEnvelopes(renderPatch);
  }

  // Decide how long we need to render.
  const double fundHz = effectiveCarrierFundamentalHz(renderPatch, key);
  const double periodSec = 1.0 / std::max(20.0, fundHz);
  const int cycles = std::clamp(options.loopCycles, 1, 16);
  const bool effectiveTrimStart = options.trimStart ||
                                  options.loopMode == FmLoopMode::TrimmedSingleCycle;
  const bool hasExplicitStart = options.loopStartSamples >= 0;
  const bool hasExplicitEnd = options.loopEndSamples > 0 || options.loopEndMs > 0.0;
  const double leadSec =
      hasExplicitStart
          ? (static_cast<double>(options.loopStartSamples) / static_cast<double>(effRate))
          : ((options.loopMode == FmLoopMode::TrimmedSingleCycle ||
              (options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope && effectiveTrimStart))
                 ? 0.0
                 : std::max(0.0, options.loopPositionMs * 0.001));
  const double explicitLoopEndSec =
      options.loopEndSamples > 0
          ? (static_cast<double>(options.loopEndSamples) / static_cast<double>(effRate))
          : (options.loopEndMs > 0.0 ? (options.loopEndMs * 0.001) : 0.0);
  const double untrimmedExtraSec = (wantsLoop && !options.trimEnd) ? 0.25 : 0.0;
  double holdSec = options.holdSeconds;
  double tailSec = options.tailSeconds;

  if (options.drumLoopWithDecayEnvelope) {
    holdSec = std::max(0.35, options.holdSeconds);
    tailSec = std::max(0.15, options.tailSeconds);
  } else if (wantsLoop) {
    const double baseSpanSec = std::max(leadSec, explicitLoopEndSec);
    if (wantsPhaseRecord) {
      const double targetPhaseSec = std::clamp(
          (analysis.estimatedPhaseCycleMs > 0.0 ? analysis.estimatedPhaseCycleMs : 350.0) * 0.001,
          0.12, std::max(0.15, options.maxPhaseCycleMs * 0.001));
      holdSec = std::max(baseSpanSec + targetPhaseSec + 0.12,
                         leadSec + periodSec * static_cast<double>(cycles + 6) + 0.12) +
                untrimmedExtraSec;
      tailSec = 0.02;
    } else if (isChord) {
      holdSec = std::max(baseSpanSec + 0.45, 0.65) + untrimmedExtraSec;
      tailSec = 0.02;
    } else {
      holdSec = std::max(baseSpanSec + periodSec * static_cast<double>(cycles + 6) + 0.12, 0.25) +
                untrimmedExtraSec;
      tailSec = 0.02;
    }
  } else {
    holdSec = std::max(0.04, options.holdSeconds);
    tailSec = std::max(0.0, options.tailSeconds);
  }

  double rawPeak = 0.0;
  std::vector<float> mono = renderFmFloatMono(renderPatch, preDecimRate, oversample, key,
                                              options.chordIntervals, holdSec, tailSec, &rawPeak);
  if (mono.empty()) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue, "FM bake: renderer refused the plan"}};
  }
  if (decimation > 1) {
    mono = downsampleLowpass(mono, decimation);
    result.notes.push_back("Decimated " + std::to_string(decimation) + "x to " +
                           std::to_string(effRate) + " Hz (anti-aliased FIR)");
  }

  const double periodSamples = static_cast<double>(effRate) * periodSec;
  const std::size_t explicitSnapRad =
      std::max<std::size_t>(2u, std::min<std::size_t>(24u, static_cast<std::size_t>(std::llround(periodSamples * 0.25))));
  std::size_t loopStart = 0;
  std::size_t loopEnd = mono.size();
  bool looped = false;
  std::uint32_t untrimmedTotal = static_cast<std::uint32_t>(mono.size());
  std::uint32_t untrimmedStart = 0;
  std::uint32_t untrimmedEnd = untrimmedTotal;

  auto resolveRequestedStart = [&]() -> std::size_t {
    if (hasExplicitStart) {
      const std::size_t raw = static_cast<std::size_t>(options.loopStartSamples);
      return std::min(raw, mono.size() > 8u ? mono.size() - 8u : 0u);
    }
    const std::size_t rawStart = static_cast<std::size_t>(std::llround(leadSec * effRate));
    return std::min(rawStart, mono.size() > 32u ? mono.size() - 32u : 0u);
  };

  auto resolveExplicitEnd = [&](std::size_t startIdx, bool relativeIfMsOnly) -> std::size_t {
    if (options.loopEndSamples > 0) {
      const std::size_t rawEnd = static_cast<std::size_t>(options.loopEndSamples);
      const std::size_t clamped = std::max<std::size_t>(
          startIdx + 4u, std::min<std::size_t>(mono.size() - 1u, rawEnd));
      return findBestLoopEnd(mono, startIdx, clamped, explicitSnapRad);
    }
    if (relativeIfMsOnly) {
      const std::size_t wantLen = std::max<std::size_t>(
          4u, static_cast<std::size_t>(std::llround(options.loopEndMs * 0.001 * effRate)));
      return findBestLoopEnd(mono, startIdx, startIdx + wantLen, explicitSnapRad);
    }
    const std::size_t targetEnd = std::max<std::size_t>(
        startIdx + 4u,
        std::min<std::size_t>(mono.size() - 1u,
                              static_cast<std::size_t>(std::llround(options.loopEndMs * 0.001 * effRate))));
    return findBestLoopEnd(mono, startIdx, targetEnd, explicitSnapRad);
  };

  const bool hasExactSampleBounds =
      (options.loopStartSamples >= 0 && options.loopEndSamples > options.loopStartSamples);
  auto applyExactSampleBounds = [&]() {
    const std::size_t reqStart = static_cast<std::size_t>(options.loopStartSamples);
    const std::size_t reqEnd = static_cast<std::size_t>(options.loopEndSamples);
    const std::size_t reqSpan = std::max<std::size_t>(4u, reqEnd - reqStart);
    loopStart = std::min(reqStart, mono.size() > reqSpan + 1u ? mono.size() - reqSpan - 1u : 0u);
    loopEnd = std::min(mono.size() - 1u, loopStart + reqSpan);
    looped = loopEnd > loopStart + 3u;
  };

  if (options.drumLoopWithDecayEnvelope) {
    // Tight-RAM drum trick: capture a decaying volume envelope from the full unflattened hit,
    // then loop a short body segment [25..95 ms] and trim the ringout tail.
    const std::size_t hop = std::max<std::size_t>(1u, static_cast<std::size_t>(std::llround(effRate * 0.020)));
    const std::size_t numHops = mono.size() / hop;
    std::vector<double> drumRms;
    drumRms.reserve(numHops);
    double maxRms = 0.0;
    for (std::size_t h = 0; h < numHops; ++h) {
      const double r = windowRms(mono, h * hop, hop);
      drumRms.push_back(r);
      maxRms = std::max(maxRms, r);
    }
    config::TrackerEnvelope env;
    env.enabled = true;
    env.loop = false;
    env.sustain = false;
    std::size_t decay10Hop = numHops;
    if (maxRms > 1.0e-5 && !drumRms.empty()) {
      for (double& r : drumRms) r /= maxRms;
      for (std::size_t h = 0; h < drumRms.size(); ++h) {
        if (h > 0 && drumRms[h] < 0.10) {
          decay10Hop = h;
          break;
        }
      }
      const std::size_t endHop = std::min(drumRms.size(), std::max<std::size_t>(4u, decay10Hop + 4u));
      const std::size_t maxNodes = 24u;
      const std::size_t count = std::min(endHop, maxNodes);
      for (std::size_t k = 0; k < count; ++k) {
        const std::size_t h = (count > 1u) ? (k * (endHop - 1u)) / (count - 1u) : 0u;
        const int tick = static_cast<int>(h);
        const int val = (k + 1u == count)
                            ? 0
                            : std::clamp(static_cast<int>(std::lround(drumRms[h] * 64.0)), 0, 64);
        if (env.points.empty() || tick > env.points.back().tick) {
          env.points.push_back({tick, val});
        }
      }
      if (env.points.size() == 1u) env.points.push_back({std::max(1, env.points.back().tick + 1), 0});
      env.points.back().value = 0;
    } else {
      env.points = {{0, 64}, {12, 0}};
    }
    result.volumeEnvelope = std::move(env);
    result.drumDecayEnvelopeSynthesized = true;
    const double decaySec = std::clamp(static_cast<double>(std::max<std::size_t>(2u, decay10Hop)) * 0.020, 0.06, 2.0);
    hub::HubAdsrLane drumLane = analysis.matchedAdsr;
    drumLane.decaySeconds = decaySec;
    drumLane.sustainLevel = 0.0;
    drumLane.releaseSeconds = std::min(decaySec, 0.35);
    result.hasMatchedAdsr = true;
    result.matchedPsxAdsrFields = hub::psxAdsrFromHubEnvelope(drumLane);
    const hub::SdspAdsrParams snesAdsr = hub::sdspAdsrFromHubEnvelope(drumLane);
    result.matchedSnesAdsr1 = encodeSnesAdsr1(snesAdsr);
    result.matchedSnesAdsr2 = encodeSnesAdsr2(snesAdsr);

    const std::size_t winLo = std::min<std::size_t>(mono.size() / 3u, static_cast<std::size_t>(std::llround(0.025 * effRate)));
    const std::size_t winHi = std::min<std::size_t>(mono.size() > 64u ? mono.size() - 64u : winLo,
                                                    static_cast<std::size_t>(std::llround(0.095 * effRate)));
    double bestDrumCorr = -2.0;
    std::size_t bestStart = winLo;
    std::size_t bestEnd = std::min(mono.size() - 1u, winLo + 64u);
    const std::size_t stepStart = std::max<std::size_t>(4u, (winHi > winLo ? (winHi - winLo) / 16u : 4u));
    const std::size_t maxLen = std::min<std::size_t>(256u, mono.size() > winLo + 32u ? mono.size() - winLo - 32u : 64u);
    for (std::size_t s = winLo; s < winHi; s += stepStart) {
      const std::size_t zStart = findNearestRisingZeroCrossing(mono, s, 24u);
      for (std::size_t len = 32u; len <= maxLen; len += 16u) {
        if (zStart + len + 16u >= mono.size()) break;
        const std::size_t e = findBestLoopEnd(mono, zStart, zStart + len, 12u);
        if (e <= zStart + 24u || e >= mono.size()) continue;
        const std::size_t cw = std::min<std::size_t>({e - zStart, 64u, mono.size() - e});
        const double corr = windowCorrelation(mono, zStart, e, cw);
        if (corr > bestDrumCorr) {
          bestDrumCorr = corr;
          bestStart = zStart;
          bestEnd = e;
        }
      }
    }
    loopStart = bestStart;
    loopEnd = std::max(loopStart + 16u, std::min(mono.size() - 1u, bestEnd));
    looped = true;
    untrimmedTotal = static_cast<std::uint32_t>(mono.size());
    untrimmedStart = static_cast<std::uint32_t>(loopStart);
    untrimmedEnd = static_cast<std::uint32_t>(loopEnd);
    result.notes.push_back("Tight-RAM drum loop + ringout decay envelope (" +
                           std::to_string(loopStart) + ".." + std::to_string(loopEnd) +
                           " smp, decay " + std::to_string(static_cast<int>(std::lround(decaySec * 1000.0))) + " ms)");
  } else if (options.loopMode == FmLoopMode::OneShot) {
    // Trim trailing silence below -60 dB.
    double maxAbs = 0.0;
    for (float s : mono) maxAbs = std::max(maxAbs, std::abs(static_cast<double>(s)));
    const float thresh = static_cast<float>(maxAbs * 0.001);
    std::size_t endIdx = mono.size();
    while (endIdx > 32u && std::abs(mono[endIdx - 1u]) < thresh) {
      --endIdx;
    }
    mono.resize(endIdx);
    const std::size_t block = resolveBlockAlignment(options);
    if (block > 1u) {
      const std::size_t padded = ((mono.size() + block - 1u) / block) * block;
      mono.resize(padded, 0.0f);
    }
    looped = false;
    loopStart = 0;
    loopEnd = mono.size();
    untrimmedTotal = static_cast<std::uint32_t>(mono.size());
    untrimmedStart = 0;
    untrimmedEnd = untrimmedTotal;
  } else if (options.loopMode == FmLoopMode::TrimmedSingleCycle ||
             options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope) {
    if (hasExactSampleBounds) {
      applyExactSampleBounds();
    } else {
      std::size_t startTarget = 0;
      if (hasExplicitStart || options.loopPositionMs > 0.0) {
        startTarget = resolveRequestedStart();
      } else {
        startTarget = std::min<std::size_t>(
            mono.size() / 3u, static_cast<std::size_t>(std::llround(periodSamples * 2.0)));
      }
      loopStart = findNearestRisingZeroCrossing(
          mono, startTarget, static_cast<std::size_t>(std::ceil(periodSamples)));
      if (hasExplicitEnd) {
        loopEnd = resolveExplicitEnd(loopStart, true);
      } else {
        const std::size_t wantLen = std::max<std::size_t>(
            4u, static_cast<std::size_t>(std::llround(periodSamples * static_cast<double>(cycles))));
        const std::size_t searchRad = std::max<std::size_t>(
            2u, static_cast<std::size_t>(std::llround(periodSamples * 0.15)));
        loopEnd = findBestLoopEnd(mono, loopStart, loopStart + wantLen, searchRad);
      }
      looped = loopEnd > loopStart + 3u;
    }
  } else if (wantsPhaseRecord) {
    if (hasExactSampleBounds) {
      applyExactSampleBounds();
    } else {
      const double maxMs = std::max(50.0, options.maxPhaseCycleMs);
      loopStart = findNearestRisingZeroCrossing(
          mono, resolveRequestedStart(), static_cast<std::size_t>(std::ceil(periodSamples)));
      if (hasExplicitEnd) {
        loopEnd = resolveExplicitEnd(loopStart, false);
      } else if (analysis.estimatedPhaseCycleMs > maxMs) {
        result.notes.push_back("Detune phase cycle (~" +
                               std::to_string(static_cast<int>(std::lround(analysis.estimatedPhaseCycleMs))) +
                               " ms) exceeded ceiling (" + std::to_string(static_cast<int>(std::lround(maxMs))) +
                               " ms); clamped to short loop");
        const std::size_t wantLen = std::max<std::size_t>(
            4u, static_cast<std::size_t>(std::llround(periodSamples * static_cast<double>(cycles))));
        loopEnd = findBestLoopEnd(mono, loopStart, loopStart + wantLen,
                                  std::max<std::size_t>(2u, static_cast<std::size_t>(std::llround(periodSamples * 0.15))));
      } else {
        const double targetMs = (analysis.estimatedPhaseCycleMs > 0.0)
                                    ? std::min(analysis.estimatedPhaseCycleMs, maxMs)
                                    : std::min(220.0, maxMs);
        const std::size_t maxSamples = static_cast<std::size_t>(std::llround(maxMs * 0.001 * effRate));
        const std::size_t wantEnd = std::min(mono.size() - 1u,
                                             loopStart + std::min(maxSamples,
                                                                  static_cast<std::size_t>(std::llround(targetMs * 0.001 * effRate))));
        // Snap to nearest whole fundamental period for pitch-locked seamless beating loop.
        const double approxPeriods = std::max(1.0, std::round(static_cast<double>(wantEnd - loopStart) / std::max(1.0, periodSamples)));
        const std::size_t snappedEnd = std::min(mono.size() - 1u,
                                                loopStart + static_cast<std::size_t>(std::llround(approxPeriods * periodSamples)));
        const std::size_t rad = std::max<std::size_t>(4u, static_cast<std::size_t>(std::llround(periodSamples * 0.35)));
        loopEnd = findBestLoopEnd(mono, loopStart, snappedEnd, rad);
      }
      looped = loopEnd > loopStart + 3u;
    }
  } else {
    // AttackPlusShortLoop / Short Loop (single note or chord).
    if (hasExactSampleBounds) {
      applyExactSampleBounds();
    } else {
      loopStart = findNearestRisingZeroCrossing(
          mono, resolveRequestedStart(), static_cast<std::size_t>(std::ceil(periodSamples)));
      if (hasExplicitEnd) {
        loopEnd = resolveExplicitEnd(loopStart, false);
      } else {
        std::size_t wantLen = std::max<std::size_t>(
            4u, static_cast<std::size_t>(std::llround(periodSamples * static_cast<double>(cycles))));
        if (isChord) {
          // Measure multi-note beating period over the available tail window.
          std::vector<std::int16_t> probePcm = floatToPcm16(
              std::vector<float>(mono.begin() + static_cast<std::ptrdiff_t>(loopStart), mono.end()),
              true, nullptr);
          const std::size_t chordPeriod = play::measureLoopPeriodSource(
              probePcm, std::max<std::size_t>(16u, static_cast<std::size_t>(std::llround(periodSamples))), 0.45);
          if (chordPeriod > 16u) {
            wantLen = chordPeriod;
            result.notes.push_back("Chord loop period detected: " + std::to_string(chordPeriod) + " samples");
          } else {
            wantLen = std::min<std::size_t>(probePcm.size(), static_cast<std::size_t>(std::llround(0.28 * effRate)));
            result.notes.push_back("Chord loop fallback window: " + std::to_string(wantLen) + " samples (crossfaded)");
          }
        }
        const std::size_t rad = std::max<std::size_t>(2u, static_cast<std::size_t>(std::llround(periodSamples * 0.15)));
        loopEnd = findBestLoopEnd(mono, loopStart, loopStart + wantLen, rad);
      }
      looped = loopEnd > loopStart + 3u;
    }
  }

  // Record untrimmed coordinates before applying Trim Before / Trim After.
  if (options.loopMode != FmLoopMode::OneShot) {
    untrimmedTotal = static_cast<std::uint32_t>(mono.size());
    untrimmedStart = static_cast<std::uint32_t>(loopStart);
    untrimmedEnd = static_cast<std::uint32_t>(loopEnd);
  }
  if (looped) {
    if (options.trimEnd && loopEnd < mono.size()) {
      mono.resize(loopEnd);
    }
    const int xfade = isChord ? std::max(16, options.loopCrossfadeSamples)
                              : (options.drumLoopWithDecayEnvelope ? std::max(12, options.loopCrossfadeSamples)
                                                                   : options.loopCrossfadeSamples);
    // Crossfade BEFORE trimming pre-loop audio so loopStart > 0 retains real lead-in samples.
    applyLoopCrossfadeFloat(mono, loopStart, loopEnd, xfade);
    if (effectiveTrimStart && loopStart > 0u && loopStart < loopEnd) {
      mono.erase(mono.begin(), mono.begin() + static_cast<std::ptrdiff_t>(loopStart));
      loopEnd -= loopStart;
      loopStart = 0u;
    }
  }

  double peakOut = 0.0;
  std::vector<std::int16_t> pcm16 = floatToPcm16(mono, options.normalizePeak, &peakOut);

  // Optional hardware block alignment (16 for SNES BRR, 28 for PSX SPU-ADPCM).
  const std::size_t blockSamples = resolveBlockAlignment(options);
  if (looped && !options.trimEnd && loopEnd < pcm16.size()) {
    result.notes.push_back("Post-loop tail kept untrimmed");
  } else if (looped && blockSamples > 1u && pcm16.size() > loopStart + 4u) {
    const std::size_t loopBody = pcm16.size() - loopStart;
    const bool isShortLoopMode = (options.loopMode == FmLoopMode::TrimmedSingleCycle ||
                                  options.loopMode == FmLoopMode::AttackPlusShortLoop ||
                                  options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope);
    play::HardwareLoopAlignOptions alignOpts;
    alignOpts.sourceRate = static_cast<double>(effRate);
    alignOpts.preferredRate = static_cast<double>(effRate);
    alignOpts.blockSamples = blockSamples;
    const bool capSnesDrum32k = isSnesDriverId(options.targetDriverId) &&
                                (analysis.isPercussive || options.drumLoopWithDecayEnvelope);
    if (capSnesDrum32k && effRate > 0u) {
      alignOpts.maxRateRatio = std::min(alignOpts.maxRateRatio, 32000.0 / static_cast<double>(effRate));
    }
    alignOpts.maxCopies = (isShortLoopMode && loopStart > 0u && loopBody <= blockSamples * 4u)
                              ? 1u
                              : (isShortLoopMode ? 2u : 4u);
    alignOpts.allowMoveLoopStart = (loopStart == 0u);
    const play::HardwareLoopAlignResult aligned =
        play::alignLoopedPcmForHardwareBlock(pcm16, loopStart, alignOpts);
    if (!aligned.pcm.empty() &&
        aligned.loopStart % blockSamples == 0u &&
        aligned.pcm.size() % blockSamples == 0u &&
        (!capSnesDrum32k || aligned.encodedRateHz <= 32000.0)) {
      pcm16 = aligned.pcm;
      loopStart = aligned.loopStart;
      loopEnd = pcm16.size();
      if (aligned.encodedRateHz > 0.0) {
        result.sampleRate = static_cast<unsigned>(std::lround(aligned.encodedRateHz));
        // aligned.encodedRateHz already reflects the exact resampled rate of aligned.pcm;
        // applying fineTuneCents on top would double-compensate and shift pitch.
        result.fineTuneCents = 0;
      }
      result.notes.push_back("Aligned to " + std::to_string(blockSamples) +
                             "-sample hardware block grid (" + std::to_string(aligned.copies) + " copies)");
    } else {
      // Hard pad to block boundary if exact-grid solver exceeded copy limit.
      if (loopStart % blockSamples != 0u) {
        const std::size_t targetStart = ((loopStart + blockSamples - 1u) / blockSamples) * blockSamples;
        const std::size_t padLead = targetStart - loopStart;
        std::vector<std::int16_t> prefix(padLead, 0);
        if (loopStart > 0u) {
          for (std::size_t i = 0; i < padLead; ++i) {
            prefix[i] = pcm16[std::min(i, pcm16.size() - 1u)];
          }
        }
        pcm16.insert(pcm16.begin(), prefix.begin(), prefix.end());
        loopStart = targetStart;
      }
      const std::size_t bodyLen = (pcm16.size() > loopStart) ? (pcm16.size() - loopStart) : 0u;
      if (bodyLen > 0u && (bodyLen % blockSamples) != 0u) {
        std::size_t newBody = ((bodyLen + blockSamples - 1u) / blockSamples) * blockSamples;
        if (capSnesDrum32k && bodyLen >= blockSamples &&
            (static_cast<double>(effRate) * static_cast<double>(newBody) / static_cast<double>(bodyLen)) > 32000.0) {
          newBody = (bodyLen / blockSamples) * blockSamples;
        }
        const std::size_t oldEnd = pcm16.size();
        std::vector<std::int16_t> resampledBody = play::resamplePcm(
            std::span<const std::int16_t>(pcm16.data() + loopStart, bodyLen),
            static_cast<double>(bodyLen), static_cast<double>(newBody), -1, false);
        if (resampledBody.size() >= newBody) {
          pcm16.resize(loopStart + newBody);
          std::copy_n(resampledBody.begin(), newBody, pcm16.begin() + static_cast<std::ptrdiff_t>(loopStart));
          const double rateRatio = static_cast<double>(newBody) / static_cast<double>(bodyLen);
          result.sampleRate = static_cast<unsigned>(std::lround(static_cast<double>(effRate) * rateRatio));
          result.fineTuneCents = 0;
        } else {
          pcm16.resize(oldEnd + (newBody - bodyLen), pcm16.back());
        }
      }
      loopEnd = pcm16.size();
      result.notes.push_back("Resampled loop body to " + std::to_string(blockSamples) + "-sample block grid");
    }
  }

  // Synthesize phase-beating mimic volume envelope (Sonic 1 Green Hill technique) or matched ADSR curve.
  if (options.drumLoopWithDecayEnvelope) {
    // Already populated above from the unflattened drum hit.
  } else if (wantsPhaseEnv && looped) {
    config::FmPatch refPatch = patch;
    if (options.flattenCarrierEnvelope) refPatch = flattenCarrierEnvelopes(refPatch);
    const double refDur = std::clamp(
        (analysis.estimatedPhaseCycleMs > 0.0 ? analysis.estimatedPhaseCycleMs * 2.5 : 800.0) * 0.001,
        0.5, 1.5);
    const std::vector<float> detunedRef = renderFmFloatMono(
        refPatch, 16000u, 1, key, options.chordIntervals, refDur, 0.0);
    const PhaseBeatDetection beat = detectPhaseBeat(detunedRef, 16000u, std::max(400.0, options.maxPhaseCycleMs));
    if (beat.found) {
      result.detectedBeatHz = beat.beatHz;
      result.detectedBeatPeriodMs = beat.periodMs;
    }
    if (!beat.rmsEnvelope.empty()) {
      double minRms = 1.0;
      double maxRms = 0.0;
      const std::size_t sHop = std::min(beat.cycleStartHop, beat.rmsEnvelope.size() - 1u);
      const std::size_t eHop = beat.found
                                   ? std::min(beat.rmsEnvelope.size(), sHop + std::max<std::size_t>(4u, beat.periodHops))
                                   : beat.rmsEnvelope.size();
      for (std::size_t h = sHop; h < eHop; ++h) {
        minRms = std::min(minRms, beat.rmsEnvelope[h]);
        maxRms = std::max(maxRms, beat.rmsEnvelope[h]);
      }
      result.phaseTremoloDepth = (maxRms > 1.0e-5) ? std::clamp((maxRms - minRms) / maxRms, 0.0, 1.0) : 0.0;
      result.volumeEnvelope = synthesizePhaseVolumeEnvelope(
          beat, analysis.estimatedPhaseCycleMs > 0.0 ? analysis.estimatedPhaseCycleMs : 320.0);
      result.phaseEnvelopeSynthesized = result.volumeEnvelope.enabled && result.volumeEnvelope.points.size() >= 2u;
      if (result.phaseEnvelopeSynthesized) {
        const bool nativeSnesTremolo = isSnesDriverId(options.targetDriverId) &&
                                       options.targetDriverId != "snesmod";
        result.notes.push_back(
            std::string(nativeSnesTremolo ? "SNES channel-volume tremolo (0xB8) phase mimic ("
                                          : "SNESMOD/IT looping phase volume envelope (") +
            std::to_string(result.volumeEnvelope.points.size()) + " nodes, loop " +
            std::to_string(result.volumeEnvelope.loopBegin) + ".." +
            std::to_string(result.volumeEnvelope.loopEnd) + ")");
      }
    }
  } else if (options.matchAdsr) {
    result.volumeEnvelope = buildAdsrTrackerEnvelope(analysis.matchedAdsr);
  }

  result.pcm = std::move(pcm16);
  result.peak = peakOut;
  result.loopStart = static_cast<std::uint32_t>(loopStart);
  result.loopEnd = static_cast<std::uint32_t>(looped ? loopEnd : result.pcm.size());
  result.untrimmedLoopStart = untrimmedStart;
  result.untrimmedLoopEnd = untrimmedEnd;
  result.untrimmedTotalSamples = untrimmedTotal;
  result.looped = looped && result.loopEnd > result.loopStart;
  result.brrBytes = brrByteSize(result.pcm.size());
  result.spuBytes = spuByteSize(result.pcm.size());
  return {.value = std::move(result), .error = {}};
}

FmAutoLoopResult findAutoFmLoop(const config::FmPatch& patch,
                                const FmBakeOptions& currentOptions,
                                FmAutoLoopKind kind) {
  FmAutoLoopResult out;
  const int key = std::clamp(currentOptions.key, 0, 127);
  const int decimation = std::clamp(currentOptions.decimationFactor, 1, 4);
  const unsigned effRate = std::clamp<unsigned>(
      currentOptions.sampleRate / static_cast<unsigned>(decimation), 4000u, 48000u);
  const unsigned preDecimRate = effRate * static_cast<unsigned>(decimation);
  const int oversample = std::clamp(currentOptions.oversample, 1, 8);
  const FmPatchAnalysis analysis = analyzeFmPatchForSample(patch, key, currentOptions.targetDriverId);

  config::FmPatch renderPatch = patch;
  if (kind == FmAutoLoopKind::ShortLoop && currentOptions.detuneMode != FmDetuneMode::KeepRaw) {
    renderPatch = stripDetune(renderPatch);
  }
  if (currentOptions.matchAdsr && currentOptions.flattenCarrierEnvelope) {
    renderPatch = flattenCarrierEnvelopes(renderPatch);
  }

  const double maxLongMsClamp = std::clamp(currentOptions.maxPhaseCycleMs, 150.0, 2500.0);
  const double renderSec =
      (kind == FmAutoLoopKind::ShortLoop)
          ? std::max(0.65, analysis.estimatedModSettleMs * 0.001 + 0.30)
          : std::clamp(maxLongMsClamp * 0.002 + 0.60, 1.40, 4.50);
  double rawPeak = 0.0;
  std::vector<float> mono = renderFmFloatMono(
      renderPatch, preDecimRate, oversample, key, currentOptions.chordIntervals, renderSec, 0.02, &rawPeak);
  if (decimation > 1) {
    mono = downsampleLowpass(mono, decimation);
  }
  if (mono.size() < 64u || rawPeak < 1.0e-5) {
    out.summary = "Auto-loop failed: rendered signal is silent or too short";
    return out;
  }

  const double fundHz = effectiveCarrierFundamentalHz(renderPatch, key);
  const double expectedPeriod = static_cast<double>(effRate) / std::max(20.0, fundHz);
  const std::size_t settleOffset = std::min<std::size_t>(
      mono.size() / 4u,
      static_cast<std::size_t>(std::llround(std::max(0.020, analysis.estimatedModSettleMs * 0.0005) * effRate)));
  const double refinedPeriod = refineFundamentalPeriod(mono, expectedPeriod, settleOffset);
  const double safePeak = std::max(rawPeak, 1.0e-5);

  if (kind == FmAutoLoopKind::ShortLoop) {
    const double capMs = currentOptions.maxLoopStartMs;
    std::size_t minStart = std::min<std::size_t>(
        mono.size() / 4u,
        static_cast<std::size_t>(std::llround(std::max(0.015, analysis.estimatedModSettleMs * 0.0005) * effRate)));
    if (capMs > 0.0 && capMs <= 160.0) {
      const std::size_t cappedMin = static_cast<std::size_t>(std::llround(capMs * 0.35 * 0.001 * effRate));
      minStart = std::min(minStart, std::max<std::size_t>(static_cast<std::size_t>(std::llround(0.012 * effRate)), cappedMin));
    }
    std::size_t maxStart = std::min<std::size_t>(
        mono.size() > 64u ? mono.size() - 64u : minStart,
        std::max<std::size_t>(minStart + static_cast<std::size_t>(std::llround(refinedPeriod * 4.0)),
                              static_cast<std::size_t>(std::llround(0.35 * effRate))));
    if (capMs > 0.0) {
      const std::size_t capSamples = static_cast<std::size_t>(std::llround(capMs * 0.001 * effRate));
      maxStart = std::min(maxStart, std::max(minStart + 1u, capSamples));
    }
    std::vector<std::size_t> starts;
    for (std::size_t i = std::max<std::size_t>(1u, minStart); i < maxStart; ++i) {
      if (mono[i - 1u] <= 0.0f && mono[i] > 0.0f) starts.push_back(i);
    }
    if (starts.empty()) {
      starts.push_back(findNearestRisingZeroCrossing(
          mono, minStart, static_cast<std::size_t>(std::ceil(refinedPeriod))));
    }
    // Thin candidate list to ~32 evenly spaced zero crossings.
    std::vector<std::size_t> chosenStarts;
    constexpr std::size_t kMaxStarts = 32u;
    if (starts.size() <= kMaxStarts) {
      chosenStarts = std::move(starts);
    } else {
      chosenStarts.reserve(kMaxStarts);
      for (std::size_t k = 0; k < kMaxStarts; ++k) {
        const std::size_t idx = (k * (starts.size() - 1u)) / (kMaxStarts - 1u);
        chosenStarts.push_back(starts[idx]);
      }
    }

    const std::size_t rmsWin = std::max<std::size_t>(8u, static_cast<std::size_t>(std::llround(refinedPeriod)));
    double peakRms = 0.0;
    for (std::size_t s : chosenStarts) {
      peakRms = std::max(peakRms, windowRms(mono, s, rmsWin));
    }

    const std::size_t snapRad = std::max<std::size_t>(
        2u, std::min<std::size_t>(24u, static_cast<std::size_t>(std::llround(refinedPeriod * 0.25))));
    double bestScore = -1e9;
    std::size_t bestStart = 0;
    std::size_t bestEnd = 0;
    int bestCycles = 1;
    double bestCorr = 0.0;
    double bestSeam = 0.0;

    for (std::size_t s : chosenStarts) {
      const double startRms = windowRms(mono, s, rmsWin);
      if (peakRms > 1.0e-5 && startRms < peakRms * 0.10) continue;
      for (int c = 1; c <= 4; ++c) {
        const std::size_t wantLen = std::max<std::size_t>(
            8u, static_cast<std::size_t>(std::llround(refinedPeriod * static_cast<double>(c))));
        if (s + wantLen + 4u >= mono.size()) continue;
        const std::size_t e = findBestLoopEnd(mono, s, s + wantLen, snapRad);
        if (e <= s + 7u || e >= mono.size()) continue;
        const std::size_t loopLen = e - s;
        const std::size_t corrWin = std::min<std::size_t>({
            loopLen,
            static_cast<std::size_t>(std::llround(refinedPeriod * 2.0)),
            128u,
            mono.size() - e,
        });
        const double corr = windowCorrelation(mono, s, e, corrWin);
        const double endRms = windowRms(mono, e, rmsWin);
        const double midRms = windowRms(mono, s + loopLen / 2u, rmsWin);
        const double rmsDiff =
            std::abs(endRms - startRms) / std::max({startRms, endRms, 1.0e-5}) +
            0.5 * std::abs(midRms - startRms) / std::max({startRms, midRms, 1.0e-5});
        const double ampErr = std::abs(static_cast<double>(mono[e] - mono[s])) / safePeak;
        const double slopeA = (s > 0u) ? static_cast<double>(mono[s] - mono[s - 1u]) : 0.0;
        const double slopeB = static_cast<double>(mono[e] - mono[e - 1u]);
        const double slopeErr = std::abs(slopeB - slopeA) / safePeak;
        const double seamErr = ampErr + slopeErr;
        const double earlyFrac =
            static_cast<double>(s > minStart ? (s - minStart) : 0u) /
            static_cast<double>(std::max<std::size_t>(1u, maxStart > minStart ? (maxStart - minStart) : 1u));
        const double earlyWeight = (currentOptions.maxLoopStartMs > 0.0 && currentOptions.maxLoopStartMs <= 160.0) ? 0.08 : 0.03;
        const double score = 0.65 * corr - 0.30 * rmsDiff - 0.25 * seamErr - 0.02 * static_cast<double>(c - 1) - earlyWeight * earlyFrac;
        if (score > bestScore) {
          bestScore = score;
          bestStart = s;
          bestEnd = e;
          bestCycles = c;
          bestCorr = corr;
          bestSeam = seamErr;
        }
      }
    }

    if (bestEnd > bestStart + 7u) {
      out.found = true;
      out.loopStartSamples = static_cast<std::uint32_t>(bestStart);
      out.loopEndSamples = static_cast<std::uint32_t>(bestEnd);
      out.loopStartMs = (static_cast<double>(bestStart) / static_cast<double>(effRate)) * 1000.0;
      out.loopEndMs = (static_cast<double>(bestEnd) / static_cast<double>(effRate)) * 1000.0;
      out.detectedCycles = bestCycles;
      out.correlation = bestCorr;
      out.seamScore = bestSeam;
      out.summary = "Auto Short Loop: " +
                    std::to_string(out.loopStartSamples) + ".." +
                    std::to_string(out.loopEndSamples) + " smp (" +
                    std::to_string(bestCycles) + " cyc, corr " +
                    std::to_string(static_cast<int>(std::lround(bestCorr * 100.0))) + "%)";
      return out;
    }
    out.summary = "Auto Short Loop: no clean settled cycle found";
    return out;
  }

  // LongLoop: search multi-period / phase-beating loops on the unstripped render.
  const std::size_t minStart = std::min<std::size_t>(
      mono.size() / 4u, static_cast<std::size_t>(std::llround(0.025 * effRate)));
  const std::size_t maxStart = std::min<std::size_t>(
      mono.size() / 4u, static_cast<std::size_t>(std::llround(0.250 * effRate)));
  std::vector<std::size_t> allStarts;
  for (std::size_t i = std::max<std::size_t>(1u, minStart); i < maxStart; ++i) {
    if (mono[i - 1u] <= 0.0f && mono[i] > 0.0f) allStarts.push_back(i);
  }
  if (allStarts.empty()) {
    allStarts.push_back(findNearestRisingZeroCrossing(
        mono, minStart, static_cast<std::size_t>(std::ceil(refinedPeriod))));
  }
  std::vector<std::size_t> chosenStarts;
  constexpr std::size_t kMaxLongStarts = 16u;
  if (allStarts.size() <= kMaxLongStarts) {
    chosenStarts = std::move(allStarts);
  } else {
    chosenStarts.reserve(kMaxLongStarts);
    for (std::size_t k = 0; k < kMaxLongStarts; ++k) {
      const std::size_t idx = (k * (allStarts.size() - 1u)) / (kMaxLongStarts - 1u);
      chosenStarts.push_back(allStarts[idx]);
    }
  }

  const std::size_t minLagSamples = std::max<std::size_t>(
      static_cast<std::size_t>(std::llround(0.050 * effRate)),
      static_cast<std::size_t>(std::llround(6.0 * refinedPeriod)));
  const double maxLongMs = std::clamp(currentOptions.maxPhaseCycleMs, 150.0, 2500.0);
  const std::size_t maxLagCap = static_cast<std::size_t>(std::llround(maxLongMs * 0.001 * effRate));
  const std::size_t rmsWin = std::max<std::size_t>(16u, static_cast<std::size_t>(std::llround(0.018 * effRate)));
  const std::size_t snapRad = std::max<std::size_t>(
      4u, std::min<std::size_t>(32u, static_cast<std::size_t>(std::llround(refinedPeriod * 0.35))));

  double peakRms = 0.0;
  for (std::size_t s : chosenStarts) peakRms = std::max(peakRms, windowRms(mono, s, rmsWin));

  double bestScore = -1e9;
  std::size_t bestStart = 0;
  std::size_t bestEnd = 0;
  int bestCycles = 1;
  double bestCorr = 0.0;
  double bestSeam = 0.0;

  const int minPeriodCount = std::max(6, static_cast<int>(std::ceil(static_cast<double>(minLagSamples) / std::max(4.0, refinedPeriod))));
  for (std::size_t s : chosenStarts) {
    const double sRms = windowRms(mono, s, rmsWin);
    if (peakRms > 1.0e-5 && sRms < peakRms * 0.10) continue;
    const std::size_t avail = (mono.size() > s + 64u) ? (mono.size() - s - 64u) : 0u;
    const std::size_t maxLag = std::min(avail, maxLagCap);
    if (maxLag <= minLagSamples) continue;

    for (int p = minPeriodCount; ; ++p) {
      const std::size_t lag = static_cast<std::size_t>(std::llround(static_cast<double>(p) * refinedPeriod));
      if (lag > maxLag) break;
      const std::size_t e = findBestLoopEnd(mono, s, s + lag, snapRad);
      if (e <= s + minLagSamples / 2u || e >= mono.size()) continue;
      const std::size_t loopLen = e - s;
      const std::size_t corrWin = std::min<std::size_t>({loopLen / 2u, 256u, mono.size() - e});
      if (corrWin < 16u) continue;

      const double corr = windowCorrelation(mono, s, e, corrWin);
      const double eRms = windowRms(mono, e, rmsWin);
      const double rmsDen = std::max(sRms, std::max(eRms, 1.0e-5));
      const double rmsDiff = std::abs(eRms - sRms) / rmsDen;
      const double sEnvSlope = windowRms(mono, s + rmsWin, rmsWin) -
                               windowRms(mono, s > rmsWin ? (s - rmsWin) : 0u, rmsWin);
      const double eEnvSlope = windowRms(mono, e + rmsWin, rmsWin) -
                               windowRms(mono, e > rmsWin ? (e - rmsWin) : 0u, rmsWin);
      const double slopeEnvDiff = std::abs(eEnvSlope - sEnvSlope) / rmsDen;
      const double ampErr = std::abs(static_cast<double>(mono[e] - mono[s])) / safePeak;
      const double slopeA = (s > 0u) ? static_cast<double>(mono[s] - mono[s - 1u]) : 0.0;
      const double slopeB = static_cast<double>(mono[e] - mono[e - 1u]);
      const double slopeErr = std::abs(slopeB - slopeA) / safePeak;
      const double seamErr = ampErr + slopeErr;
      // Mild preference for the earliest strong full phase cycle.
      const double lenPenalty = 0.04 * (static_cast<double>(loopLen) / static_cast<double>(std::max<std::size_t>(1u, maxLagCap)));
      const double score = 0.60 * corr - 0.25 * rmsDiff - 0.15 * slopeEnvDiff - 0.15 * seamErr - lenPenalty;
      if (score > bestScore) {
        bestScore = score;
        bestStart = s;
        bestEnd = e;
        bestCycles = std::clamp(p, 1, 16);
        bestCorr = corr;
        bestSeam = seamErr;
      }
    }
  }

  if (bestEnd > bestStart + 16u) {
    out.found = true;
    out.loopStartSamples = static_cast<std::uint32_t>(bestStart);
    out.loopEndSamples = static_cast<std::uint32_t>(bestEnd);
    out.loopStartMs = (static_cast<double>(bestStart) / static_cast<double>(effRate)) * 1000.0;
    out.loopEndMs = (static_cast<double>(bestEnd) / static_cast<double>(effRate)) * 1000.0;
    out.detectedCycles = bestCycles;
    out.correlation = bestCorr;
    out.seamScore = bestSeam;
    out.summary = "Auto Long Loop: " +
                  std::to_string(out.loopStartSamples) + ".." +
                  std::to_string(out.loopEndSamples) + " smp (" +
                  std::to_string(out.loopEndSamples - out.loopStartSamples) +
                  " smp body, corr " +
                  std::to_string(static_cast<int>(std::lround(bestCorr * 100.0))) + "%)";
    return out;
  }
  out.summary = "Auto Long Loop: no clean phase loop found within " +
                std::to_string(static_cast<int>(std::lround(maxLongMs))) + " ms";
  return out;
}

PsgBakeOptions recommendPsgBakeOptions(GenesisInstrumentSourceKind kind,
                                       std::uint8_t psgNoiseControl,
                                       std::string_view targetDriverId,
                                       FmConversionPreset preset) {
  PsgBakeOptions opt;
  opt.psgNoiseControl = psgNoiseControl;
  opt.targetDriverId = std::string(targetDriverId);
  opt.matchAdsr = true;
  opt.gainPercent = 55;
  if (kind == GenesisInstrumentSourceKind::PsgTone) {
    opt.toneWaveform = PsgToneWaveform::Square50;
    opt.sampleRate = 16000u;
    opt.loopLengthSamples = 32;
  } else {
    opt.periodicNoise = ((psgNoiseControl & 4u) == 0u);
    opt.sampleRate = 16000u;
    if (opt.periodicNoise) {
      opt.loopLengthSamples = (preset == FmConversionPreset::SnesAramSaver) ? 128 : 256;
    } else if (preset == FmConversionPreset::SnesAramSaver) {
      opt.loopLengthSamples = 1024;
    } else if (preset == FmConversionPreset::SnesBalanced) {
      opt.loopLengthSamples = 2048;
    } else {
      opt.loopLengthSamples = 4096;
    }
    opt.noiseMode = PsgNoiseConvertMode::SampledLoopedNoise;
    opt.useHardwareNoiseGenerator = false;
    const unsigned nf = psgNoiseControl & 3u;
    opt.hardwareNoiseClock = nf == 0u ? 26 : (nf == 1u ? 24 : (nf == 2u ? 22 : 20));
  }
  return opt;
}

FmBakeResult bakePsgVoiceToSample(GenesisInstrumentSourceKind kind,
                                  const PsgBakeOptions& options) {
  FmBakeResult out;
  const unsigned rate = std::clamp<unsigned>(options.sampleRate, 4000u, 48000u);
  const int alignedLen = std::max(16, ((std::clamp(options.loopLengthSamples, 16, 16384) + 15) / 16) * 16);
  const double ampScale = std::clamp(options.gainPercent, 5, 100) * 0.01;
  const auto amp = static_cast<std::int16_t>(std::lround(ampScale * 26800.0));

  auto fillWaveform = [&](std::vector<std::int16_t>& pcm, int len, PsgToneWaveform wf) {
    int cycles = std::clamp(options.cyclesPerLoop, 1, 8);
    if (len / cycles < 4) cycles = 1;
    pcm.resize(static_cast<std::size_t>(len));
    for (int s = 0; s < len; ++s) {
      const double phase = std::fmod(
          (static_cast<double>(s) * static_cast<double>(cycles)) / static_cast<double>(len), 1.0);
      double v = 0.0;
      switch (wf) {
        case PsgToneWaveform::Square50:
          v = phase < 0.5 ? 1.0 : -1.0;
          break;
        case PsgToneWaveform::Pulse25:
          v = phase < 0.25 ? 1.0 : -1.0;
          break;
        case PsgToneWaveform::Pulse12:
          v = phase < 0.125 ? 1.0 : -1.0;
          break;
        case PsgToneWaveform::Triangle:
          v = (phase < 0.5) ? (phase * 4.0 - 1.0) : (3.0 - phase * 4.0);
          break;
      }
      pcm[static_cast<std::size_t>(s)] = static_cast<std::int16_t>(std::lround(v * static_cast<double>(amp)));
    }
    const double hz = (static_cast<double>(rate) * static_cast<double>(cycles)) / static_cast<double>(len);
    const double unityFull = 69.0 + 12.0 * std::log2(std::max(1.0, hz) / 440.0);
    int unityInt = static_cast<int>(std::lround(unityFull));
    int fineCents = static_cast<int>(std::lround((static_cast<double>(unityInt) - unityFull) * 100.0));
    while (fineCents > 50) { --unityInt; fineCents -= 100; }
    while (fineCents < -50) { ++unityInt; fineCents += 100; }
    out.rootKey = std::clamp(unityInt, 12, 115);
    out.fineTuneCents = fineCents;
  };

  out.sampleRate = rate;
  out.hasMatchedAdsr = options.matchAdsr;
  out.matchedPsxAdsrFields = kNeutralFullAdsrFields;
  out.matchedSnesAdsr1 = 0xFFu;
  out.matchedSnesAdsr2 = 0xE0u;

  const bool hwNoise = (kind == GenesisInstrumentSourceKind::PsgNoise) &&
                       (options.useHardwareNoiseGenerator ||
                        options.noiseMode == PsgNoiseConvertMode::HardwareNoiseGenerator);
  if (hwNoise) {
    const std::uint8_t nck = static_cast<std::uint8_t>(std::clamp(options.hardwareNoiseClock, 0, 31));
    out.pcm.assign(16u, 0);
    out.rootKey = 69;
    out.fineTuneCents = 0;
    out.looped = true;
    out.loopStart = 0;
    out.loopEnd = 16;
    out.usesHardwareNoise = true;
    out.hardwareNoiseClockNck = nck;
    const double snesHz = chip::snesNoiseRateHz(nck);
    const std::uint32_t psxClk = chip::psxNoiseClockForSnesNck(nck);
    const double psxHz = chip::psxNoiseRateHz(psxClk);
    out.notes.push_back("Target HW Noise enabled: NCK " + std::to_string(nck) +
                        " (~" + std::to_string(static_cast<int>(std::lround(snesHz))) +
                        " Hz SNES / clk " + std::to_string(psxClk) +
                        " ~" + std::to_string(static_cast<int>(std::lround(psxHz))) + " Hz PS1)");
  } else if (kind == GenesisInstrumentSourceKind::PsgTone ||
             options.noiseMode == PsgNoiseConvertMode::ToneSample) {
    fillWaveform(out.pcm, alignedLen, options.toneWaveform);
    out.looped = true;
    out.loopStart = 0;
    out.loopEnd = static_cast<std::uint32_t>(alignedLen);
    if (kind == GenesisInstrumentSourceKind::PsgNoise) {
      out.notes.push_back("PSG Noise converted to looped tone sample (Sonic album style, " +
                          std::to_string(alignedLen) + " smp)");
    } else {
      out.notes.push_back("PSG Tone single-cycle sample (" + std::to_string(alignedLen) + " smp)");
    }
  } else {
    // Sampled / looped LFSR noise (SN76489-style 15-bit white or periodic metallic).
    fillPsgLfsrNoise(out.pcm, alignedLen, options.periodicNoise, amp);
    computePsgNoiseRootPitch(rate, out.rootKey, out.fineTuneCents);
    out.looped = true;
    out.loopStart = 0;
    out.loopEnd = static_cast<std::uint32_t>(alignedLen);
    out.notes.push_back(std::string(options.periodicNoise ? "Periodic metallic" : "White LFSR") +
                        " looped noise (" + std::to_string(alignedLen) + " smp)");
  }

  out.untrimmedLoopStart = out.loopStart;
  out.untrimmedLoopEnd = out.loopEnd;
  out.untrimmedTotalSamples = static_cast<std::uint32_t>(out.pcm.size());
  double peak = 0.0;
  for (std::int16_t s : out.pcm) peak = std::max(peak, std::abs(static_cast<double>(s)) / 32768.0);
  out.peak = peak;
  out.brrBytes = brrByteSize(out.pcm.size());
  out.spuBytes = spuByteSize(out.pcm.size());
  return out;
}

int applyPsgNoiseGeneratorToSequence(codec::akao::Sequence& seq,
                                     const play::AkaoBank& bank,
                                     const GenesisBankBakePlan& plan) {
  std::map<std::size_t, std::uint8_t> hwNoiseRows;
  for (const auto& item : plan.items) {
    if (item.sourceKind != GenesisInstrumentSourceKind::PsgNoise) continue;
    const bool enabled = item.psgOptions.useHardwareNoiseGenerator ||
                         item.psgOptions.noiseMode == PsgNoiseConvertMode::HardwareNoiseGenerator;
    if (!enabled) continue;
    const auto nck = static_cast<std::uint8_t>(std::clamp(item.psgOptions.hardwareNoiseClock, 0, 31));
    hwNoiseRows[item.rowIndex] = nck;
    for (std::size_t dup : item.duplicateRowIndices) {
      hwNoiseRows[dup] = nck;
    }
  }
  if (hwNoiseRows.empty()) return 0;

  const bool snesTarget = isSnesDriverId(plan.targetDriverId);
  int inserted = 0;
  for (auto& track : seq.tracks) {
    std::vector<codec::akao::Event> rebuilt;
    rebuilt.reserve(track.events.size() + 8u);
    bool noiseActive = false;
    for (std::size_t idx = 0; idx < track.events.size(); ++idx) {
      const auto& ev = track.events[idx];
      rebuilt.push_back(ev);
      if (ev.category != codec::akao::Category::Control || ev.opcode != 0xA1) continue;
      const std::size_t row = bank.articulationForProgram(ev.operand);
      const auto it = hwNoiseRows.find(row);
      const bool nextIsNoise = (it != hwNoiseRows.end());
      if (nextIsNoise) {
        const std::uint8_t nck = it->second;
        const std::uint8_t clockOp = snesTarget
                                         ? chip::modelNoiseClockOperandForSnesNck(nck)
                                         : static_cast<std::uint8_t>(chip::psxNoiseClockForSnesNck(nck));
        const bool alreadyHasClock = (idx + 1u < track.events.size() && track.events[idx + 1u].opcode == 0xAC);
        if (!alreadyHasClock) {
          codec::akao::Event clk;
          clk.offset = ev.offset;
          clk.tick = ev.tick;
          clk.category = codec::akao::Category::Control;
          clk.opcode = 0xAC;
          clk.operandBytes = 1;
          clk.operand = clockOp;
          clk.raw[0] = clockOp;
          clk.mnemonic = "NoiseClock";
          rebuilt.push_back(clk);
          ++inserted;
        }
        const bool alreadyHasOn = (idx + 1u < track.events.size() && track.events[idx + 1u].opcode == 0xC4);
        if (!noiseActive && !alreadyHasOn) {
          codec::akao::Event on;
          on.offset = ev.offset;
          on.tick = ev.tick;
          on.category = codec::akao::Category::Control;
          on.opcode = 0xC4;
          on.operandBytes = 0;
          on.mnemonic = "NoiseOn";
          rebuilt.push_back(on);
          ++inserted;
        }
        noiseActive = true;
      } else if (noiseActive) {
        const bool alreadyHasOff = (idx + 1u < track.events.size() && track.events[idx + 1u].opcode == 0xC5);
        if (!alreadyHasOff) {
          codec::akao::Event off;
          off.offset = ev.offset;
          off.tick = ev.tick;
          off.category = codec::akao::Category::Control;
          off.opcode = 0xC5;
          off.operandBytes = 0;
          off.mnemonic = "NoiseOff";
          rebuilt.push_back(off);
          ++inserted;
        }
        noiseActive = false;
      }
    }
    track.events = std::move(rebuilt);
  }
  return inserted;
}

GenesisBankBakePlan buildDefaultFmBakePlan(const play::AkaoBank& bank,
                                           const codec::akao::Sequence* seq,
                                           std::string_view targetDriverId,
                                           FmConversionPreset preset,
                                           FmBakeProgressCallback progress) {
  GenesisBankBakePlan plan;
  plan.targetDriverId = std::string(targetDriverId);
  plan.enableAkaoLegatoMode = isAkaoLegatoDriverId(targetDriverId);
  if (targetDriverId == "ct") {
    plan.ramBudgetBytes = 29696u;  // ~29 KiB (safely inside CT's 32,767 B $4700..$C8FF free ARAM)
  } else if (targetDriverId == "ff4" || targetDriverId == "ff5" ||
             targetDriverId == "ff6" || targetDriverId == "rd") {
    plan.ramBudgetBytes = 31744u;  // ~31 KiB safe budget inside V1/V3/V4 base snapshots
  } else if (isSnesDriverId(targetDriverId)) {
    plan.ramBudgetBytes = 49152u;  // 48 KiB safe BRR budget inside 64 KiB ARAM
  } else if (isPsxDriverId(targetDriverId)) {
    plan.ramBudgetBytes = 491520u;  // 480 KiB SPU RAM
  } else {
    plan.ramBudgetBytes = 0u;  // unlimited (IT / host)
  }

  // Gather played MIDI keys (including upward/downward pitch slide endpoints) per bank row.
  std::map<std::size_t, std::vector<int>> pitchesByRow;
  if (seq != nullptr) {
    std::vector<std::vector<std::pair<std::int32_t, std::size_t>>> progTimeline(seq->tracks.size());
    for (std::size_t t = 0; t < seq->tracks.size(); ++t) {
      int currentProg = 0;
      int lastNoteKey = -1;
      for (const auto& ev : seq->tracks[t].events) {
        if (ev.category == codec::akao::Category::Control && ev.opcode == 0xA1) {
          currentProg = ev.operand;
          const std::size_t row = bank.articulationForProgram(currentProg);
          if (row < bank.articulations.size()) {
            progTimeline[t].emplace_back(ev.tick, row);
          }
        } else if (ev.category == codec::akao::Category::Note && ev.key >= 0 && ev.key <= 127) {
          lastNoteKey = ev.key;
          const std::size_t row = bank.articulationForProgram(currentProg);
          if (row < bank.articulations.size()) {
            pitchesByRow[row].push_back(ev.key);
          }
        } else if (ev.category == codec::akao::Category::Control && ev.opcode == 0xA4 &&
                   lastNoteKey >= 0) {
          const int delta = static_cast<int>(static_cast<std::int8_t>(ev.raw[1]));
          const int slideEnd = std::clamp(lastNoteKey + delta, 0, 127);
          const std::size_t row = bank.articulationForProgram(currentProg);
          if (row < bank.articulations.size()) {
            pitchesByRow[row].push_back(slideEnd);
          }
        }
      }
    }
    for (const auto& slide : seq->sourcePitchSlides) {
      if (slide.track >= seq->tracks.size() || !std::isfinite(slide.endPitch)) continue;
      const auto& tl = progTimeline[slide.track];
      std::size_t row = bank.articulationForProgram(0);
      for (const auto& [tick, r] : tl) {
        if (tick <= slide.tick) row = r;
        else break;
      }
      if (row < bank.articulations.size()) {
        pitchesByRow[row].push_back(std::clamp(static_cast<int>(std::lround(slide.endPitch)), 0, 127));
      }
    }
  }

  const std::size_t rows = std::min(bank.articulations.size(), bank.genesisPatches.size());
  std::vector<std::vector<int>> groupPitches;
  int psgToneGroupIdx = -1;
  std::map<std::uint8_t, int> psgNoiseGroupByCtrl;

  for (std::size_t i = 0; i < rows; ++i) {
    const config::GenesisPatch& voice = bank.genesisPatches[i];
    if (voice.kind == config::GenesisVoiceKind::Fm && voice.hasFm) {
      int matchIdx = -1;
      for (std::size_t k = 0; k < plan.items.size(); ++k) {
        if (plan.items[k].sourceKind == GenesisInstrumentSourceKind::Fm &&
            bank.genesisPatches[plan.items[k].rowIndex].fm == voice.fm) {
          matchIdx = static_cast<int>(k);
          break;
        }
      }
      if (matchIdx >= 0) {
        plan.items[static_cast<std::size_t>(matchIdx)].duplicateRowIndices.push_back(i);
        const auto pit = pitchesByRow.find(i);
        if (pit != pitchesByRow.end()) {
          auto& gp = groupPitches[static_cast<std::size_t>(matchIdx)];
          gp.insert(gp.end(), pit->second.begin(), pit->second.end());
        }
        continue;
      }

      FmInstrumentBakePlan item;
      item.rowIndex = i;
      item.sourceKind = GenesisInstrumentSourceKind::Fm;
      item.name = (i < bank.articulationNames.size() && !bank.articulationNames[i].empty())
                      ? bank.articulationNames[i]
                      : ("FM " + std::to_string(i + 1));
      item.suggestedRootKey = std::clamp(bank.articulations[i].unityKey, 36, 84);
      plan.items.push_back(std::move(item));
      const auto pit = pitchesByRow.find(i);
      groupPitches.push_back(pit != pitchesByRow.end() ? pit->second : std::vector<int>{});
    } else if (voice.kind == config::GenesisVoiceKind::PsgTone) {
      if (psgToneGroupIdx >= 0) {
        plan.items[static_cast<std::size_t>(psgToneGroupIdx)].duplicateRowIndices.push_back(i);
        const auto pit = pitchesByRow.find(i);
        if (pit != pitchesByRow.end()) {
          auto& gp = groupPitches[static_cast<std::size_t>(psgToneGroupIdx)];
          gp.insert(gp.end(), pit->second.begin(), pit->second.end());
        }
        continue;
      }
      psgToneGroupIdx = static_cast<int>(plan.items.size());
      FmInstrumentBakePlan item;
      item.rowIndex = i;
      item.sourceKind = GenesisInstrumentSourceKind::PsgTone;
      item.name = (i < bank.articulationNames.size() && !bank.articulationNames[i].empty())
                      ? bank.articulationNames[i]
                      : ("PSG Tone " + std::to_string(i + 1));
      item.suggestedRootKey = 71;
      item.psgOptions = recommendPsgBakeOptions(item.sourceKind, voice.psgNoiseControl,
                                                targetDriverId, preset);
      plan.items.push_back(std::move(item));
      const auto pit = pitchesByRow.find(i);
      groupPitches.push_back(pit != pitchesByRow.end() ? pit->second : std::vector<int>{});
    } else if (voice.kind == config::GenesisVoiceKind::PsgNoise) {
      const auto found = psgNoiseGroupByCtrl.find(voice.psgNoiseControl);
      if (found != psgNoiseGroupByCtrl.end()) {
        plan.items[static_cast<std::size_t>(found->second)].duplicateRowIndices.push_back(i);
        const auto pit = pitchesByRow.find(i);
        if (pit != pitchesByRow.end()) {
          auto& gp = groupPitches[static_cast<std::size_t>(found->second)];
          gp.insert(gp.end(), pit->second.begin(), pit->second.end());
        }
        continue;
      }
      psgNoiseGroupByCtrl[voice.psgNoiseControl] = static_cast<int>(plan.items.size());
      FmInstrumentBakePlan item;
      item.rowIndex = i;
      item.sourceKind = GenesisInstrumentSourceKind::PsgNoise;
      item.name = (i < bank.articulationNames.size() && !bank.articulationNames[i].empty())
                      ? bank.articulationNames[i]
                      : ("PSG Noise " + std::to_string(i + 1));
      item.suggestedRootKey = 69;
      item.psgOptions = recommendPsgBakeOptions(item.sourceKind, voice.psgNoiseControl,
                                                targetDriverId, preset);
      plan.items.push_back(std::move(item));
      const auto pit = pitchesByRow.find(i);
      groupPitches.push_back(pit != pitchesByRow.end() ? pit->second : std::vector<int>{});
    }
  }

  // Analyze & recommend options for each unique FM group using the merged pitch range.
  const int progressTotal = std::max(1, static_cast<int>(plan.items.size()));
  if (progress) progress(0, progressTotal, "Analyzing FM instruments...");
  for (std::size_t k = 0; k < plan.items.size(); ++k) {
    auto& item = plan.items[k];
    if (progress) progress(static_cast<int>(k), progressTotal, item.name);
    if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone) {
      if (k < groupPitches.size() && !groupPitches[k].empty()) {
        std::vector<int> sorted = groupPitches[k];
        std::sort(sorted.begin(), sorted.end());
        item.minPlayedKey = std::clamp(sorted.front(), 0, 127);
        item.maxPlayedKey = std::clamp(sorted.back(), 0, 127);
        item.psgOptions.autoHighOctaveSplit = false;
        item.psgOptions.cyclesPerLoop = 1;
        if (item.maxPlayedKey <= 91) {
          item.psgOptions.sampleRate = 16000u;
          item.psgOptions.loopLengthSamples = 32;
          item.suggestedRootKey = 71;
        } else if (item.maxPlayedKey <= 103) {
          item.psgOptions.sampleRate = 32000u;
          item.psgOptions.loopLengthSamples = 32;
          item.suggestedRootKey = 83;
        } else if (item.maxPlayedKey <= 115) {
          if (item.minPlayedKey >= 60) {
            item.psgOptions.sampleRate = 32000u;
            item.psgOptions.loopLengthSamples = 16;
            item.suggestedRootKey = 95;
          } else {
            item.psgOptions.sampleRate = 32000u;
            item.psgOptions.loopLengthSamples = 32;
            item.psgOptions.autoHighOctaveSplit = true;
            item.suggestedRootKey = 83;
          }
        } else {
          if (item.minPlayedKey >= 72) {
            item.psgOptions.sampleRate = 32000u;
            item.psgOptions.loopLengthSamples = 16;
            item.psgOptions.cyclesPerLoop = 2;
            item.suggestedRootKey = 107;
          } else {
            item.psgOptions.sampleRate = 32000u;
            item.psgOptions.loopLengthSamples = 32;
            item.psgOptions.autoHighOctaveSplit = true;
            item.suggestedRootKey = 83;
          }
        }
      }
      continue;
    }
    if (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
      if (k < groupPitches.size() && !groupPitches[k].empty()) {
        std::vector<int> sorted = groupPitches[k];
        std::sort(sorted.begin(), sorted.end());
        item.minPlayedKey = std::clamp(sorted.front(), 0, 127);
        item.maxPlayedKey = std::clamp(sorted.back(), 0, 127);
        item.suggestedRootKey = std::clamp(sorted[sorted.size() / 2u], 36, 115);
        if (item.maxPlayedKey > 115 &&
            !item.psgOptions.useHardwareNoiseGenerator &&
            item.psgOptions.noiseMode == PsgNoiseConvertMode::SampledLoopedNoise) {
          item.psgOptions.sampleRate = 32000u;
          item.suggestedRootKey = 107;
        }
      }
      continue;
    }
    if (item.sourceKind != GenesisInstrumentSourceKind::Fm) continue;
    int rootKey = bank.articulations[item.rowIndex].unityKey;
    int minKey = rootKey;
    int maxKey = rootKey;
    if (k < groupPitches.size() && !groupPitches[k].empty()) {
      std::vector<int> sorted = groupPitches[k];
      std::sort(sorted.begin(), sorted.end());
      minKey = sorted.front();
      maxKey = sorted.back();
      rootKey = sorted[sorted.size() / 2u];
    }
    item.minPlayedKey = std::clamp(minKey, 12, 108);
    item.maxPlayedKey = std::clamp(maxKey, 12, 108);
    const auto& fmPatch = bank.genesisPatches[item.rowIndex].fm;
    const FmPatchAnalysis preAnalysis = analyzeFmPatchForSample(fmPatch, std::clamp(rootKey, 24, 96), targetDriverId);
    const bool snesTarget = isSnesDriverId(targetDriverId);
    if (!preAnalysis.isPercussive && k < groupPitches.size() && !groupPitches[k].empty()) {
      // Sample melodic instruments at an upper-range pitch (p85): higher notes transposed down sound cleaner.
      std::vector<int> sorted = groupPitches[k];
      std::sort(sorted.begin(), sorted.end());
      const std::size_t p85Idx = std::min(sorted.size() - 1u, (sorted.size() * 85u) / 100u);
      const int p85 = sorted[p85Idx];
      if (maxKey >= 48) {
        rootKey = std::clamp(p85, 48, snesTarget ? 84 : 88);
      } else {
        rootKey = std::clamp(maxKey, 24, 84);
      }
    }
    item.suggestedRootKey = std::clamp(rootKey, 24, snesTarget ? 84 : 88);
    item.analysis = analyzeFmPatchForSample(fmPatch, item.suggestedRootKey, targetDriverId);
    item.options = recommendFmBakeOptions(fmPatch, item.suggestedRootKey, targetDriverId, preset);
    const unsigned effRate = std::clamp<unsigned>(
        item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
        4000u, 48000u);
    const double loopEstSamples =
        (item.options.loopEndSamples > item.options.loopStartSamples && item.options.loopStartSamples >= 0)
            ? static_cast<double>(item.options.loopEndSamples - item.options.loopStartSamples)
            : ((static_cast<double>(effRate) / std::max(20.0, midiToHz(static_cast<double>(item.options.key)))) *
               std::max(1, item.options.loopCycles));
    const bool isUltraShortLoop =
        item.options.loopMode != FmLoopMode::OneShot &&
        (item.options.trimStart || item.options.loopMode == FmLoopMode::TrimmedSingleCycle ||
         (item.options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope && item.options.trimStart)) &&
        loopEstSamples <= 160.0;
    item.options.multiSampleKeys = recommendMultiSampleKeys(
        item.minPlayedKey, item.maxPlayedKey, snesTarget, isUltraShortLoop, item.analysis.isPercussive, preset);
  }
  if (seq != nullptr) {
    plan.chordGroups = analyzeGenesisSequenceChords(*seq, bank, targetDriverId, preset);
  }
  if (plan.ramBudgetBytes > 0u) {
    autoFitFmBakePlanToBudget(bank, plan);
  }
  if (progress) progress(progressTotal, progressTotal, "Done");
  return plan;
}

std::vector<int> recommendMultiSampleKeys(int minPlayedKey, int maxPlayedKey,
                                          bool isSnes, bool isUltraShortLoop,
                                          bool isPercussive, FmConversionPreset preset) {
  (void)preset;
  if (isPercussive) return {};
  const int lo = std::clamp(minPlayedKey, 12, 108);
  const int hi = std::clamp(maxPlayedKey, lo, 108);
  const int span = hi - lo;
  if (span < 18) return {};
  // SNES rule: multisamples ONLY for very very short single/double-cycle loop samples.
  if (isSnes && !isUltraShortLoop) return {};
  const int zones = (span >= 30) ? 3 : 2;
  const int maxAnchor = isSnes ? 84 : 88;
  std::vector<int> keys;
  keys.reserve(static_cast<std::size_t>(zones));
  for (int z = 0; z < zones; ++z) {
    const int zLo = lo + (span * z) / zones;
    const int zHi = lo + (span * (z + 1)) / zones;
    const int anchor = std::clamp(zLo + static_cast<int>(std::lround(static_cast<double>(zHi - zLo) * 0.85)),
                                  36, maxAnchor);
    if (keys.empty() || keys.back() < anchor) keys.push_back(anchor);
  }
  return keys.size() >= 2u ? keys : std::vector<int>{};
}

std::vector<SequenceChordGroup> analyzeGenesisSequenceChords(
    const codec::akao::Sequence& seq,
    const play::AkaoBank& bank,
    std::string_view targetDriverId,
    FmConversionPreset preset) {
  struct NoteSpan {
    std::size_t track = 0;
    std::int32_t tick = 0;
    std::int32_t endTick = 0;
    int key = 60;
    std::size_t row = 0;
    GenesisInstrumentSourceKind kind = GenesisInstrumentSourceKind::Fm;
  };
  std::vector<std::vector<NoteSpan>> notesByTrack(seq.tracks.size());
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    int curProg = 0;
    for (const auto& ev : seq.tracks[t].events) {
      if (ev.category == codec::akao::Category::Control && ev.opcode == 0xA1) {
        curProg = ev.operand;
      } else if (ev.category == codec::akao::Category::Note && ev.key >= 0 && ev.key <= 127) {
        const std::size_t row = bank.articulationForProgram(curProg);
        if (row >= bank.genesisPatches.size()) continue;
        const auto k = bank.genesisPatches[row].kind;
        if (k != config::GenesisVoiceKind::PsgTone && k != config::GenesisVoiceKind::Fm) continue;
        const auto gKind = (k == config::GenesisVoiceKind::PsgTone)
                               ? GenesisInstrumentSourceKind::PsgTone
                               : GenesisInstrumentSourceKind::Fm;
        const std::int32_t dur = std::max<std::int32_t>(1, ev.duration > 0 ? ev.duration : 12);
        notesByTrack[t].push_back({t, ev.tick, ev.tick + dur, ev.key, row, gKind});
      }
    }
  }

  // Group tracks by shared PSG tone or identical dominant FM row index.
  struct GroupKey {
    GenesisInstrumentSourceKind kind;
    std::size_t row;
    bool operator<(const GroupKey& o) const {
      if (kind != o.kind) return static_cast<int>(kind) < static_cast<int>(o.kind);
      return row < o.row;
    }
  };
  std::map<GroupKey, std::vector<std::size_t>> grouped;
  for (std::size_t t = 0; t < notesByTrack.size(); ++t) {
    if (notesByTrack[t].empty()) continue;
    std::map<std::size_t, int> rowCounts;
    for (const auto& n : notesByTrack[t]) ++rowCounts[n.row];
    std::size_t domRow = notesByTrack[t].front().row;
    int bestCnt = 0;
    for (const auto& [r, cnt] : rowCounts) {
      if (cnt > bestCnt) {
        bestCnt = cnt;
        domRow = r;
      }
    }
    const auto gKind = notesByTrack[t].front().kind;
    grouped[{gKind, gKind == GenesisInstrumentSourceKind::PsgTone ? 0u : domRow}].push_back(t);
  }

  std::vector<SequenceChordGroup> out;
  const bool autoEnable = (isSnesDriverId(targetDriverId) && seq.tracks.size() > 8u) ||
                          (preset == FmConversionPreset::SnesAramSaver && seq.tracks.size() > 6u);
  const bool arpFriendly = (targetDriverId == "it" || targetDriverId == "snesmod");

  for (const auto& [gk, tracks] : grouped) {
    if (tracks.size() < 2u) continue;
    std::size_t primary = tracks.front();
    for (std::size_t t : tracks) {
      if (notesByTrack[t].size() > notesByTrack[primary].size()) primary = t;
    }
    std::vector<std::size_t> secondaries;
    for (std::size_t t : tracks) {
      if (t != primary) secondaries.push_back(t);
    }

    int echoOverlapCount = 0;
    int harmonicCount = 0;
    std::map<std::vector<int>, int> intervalCounts;

    for (const auto& pn : notesByTrack[primary]) {
      std::vector<int> chordKeys = {pn.key};
      bool matchedEcho = false;
      for (std::size_t st : secondaries) {
        for (const auto& sn : notesByTrack[st]) {
          const std::int32_t dt = sn.tick - pn.tick;
          const int dk = std::abs(sn.key - pn.key);
          const bool overlaps = (sn.tick < pn.endTick && sn.endTick > pn.tick);
          if (overlaps && ((dt > 0 && dt <= 24 && dk <= 1) || (std::abs(dt) <= 6 && dk == 0))) {
            matchedEcho = true;
          } else if (std::abs(dt) <= 6 && dk >= 1 && dk <= 24) {
            if (std::find(chordKeys.begin(), chordKeys.end(), sn.key) == chordKeys.end()) {
              chordKeys.push_back(sn.key);
            }
          }
        }
      }
      if (matchedEcho) ++echoOverlapCount;
      if (chordKeys.size() >= 2u) {
        std::sort(chordKeys.begin(), chordKeys.end());
        std::vector<int> ivs;
        ivs.reserve(chordKeys.size());
        for (int k : chordKeys) ivs.push_back(k - chordKeys.front());
        ++intervalCounts[ivs];
        ++harmonicCount;
      }
    }

    if (echoOverlapCount < 3 && harmonicCount < 3) continue;

    SequenceChordGroup group;
    group.enabled = autoEnable;
    group.primaryTrack = primary;
    group.mergedTracks = std::move(secondaries);
    group.sourceKind = gk.kind;
    group.sourceRowIndex = (gk.kind == GenesisInstrumentSourceKind::PsgTone)
                               ? notesByTrack[primary].front().row
                               : gk.row;
    group.overlappingNoteCount = harmonicCount;
    group.echoOverlapCount = echoOverlapCount;

    if (echoOverlapCount >= 3 && echoOverlapCount >= harmonicCount) {
      group.strategy = SequenceChordStrategy::ChorusOverlapSample;
      group.summary = std::string(gk.kind == GenesisInstrumentSourceKind::PsgTone ? "PSG" : "FM") +
                      " ch " + std::to_string(primary + 1u) + ": " +
                      std::to_string(echoOverlapCount) + " echo/unison overlap(s) -> detuned chorus sample";
    } else {
      std::vector<std::pair<std::vector<int>, int>> ranked(intervalCounts.begin(), intervalCounts.end());
      std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) return a.second > b.second;
        return a.first < b.first;
      });
      int covered = 0;
      std::vector<std::vector<int>> common;
      for (const auto& [ivs, cnt] : ranked) {
        if (cnt >= 2 || ranked.size() <= 4u) {
          if (common.size() < 4u) {
            common.push_back(ivs);
            covered += cnt;
          }
        }
      }
      const double covFrac = harmonicCount > 0 ? static_cast<double>(covered) / static_cast<double>(harmonicCount) : 0.0;
      if (ranked.size() <= 4u && covFrac >= 0.70) {
        group.strategy = SequenceChordStrategy::SampledCommonIntervals;
        group.intervalSets = std::move(common);
        group.summary = std::string(gk.kind == GenesisInstrumentSourceKind::PsgTone ? "PSG" : "FM") +
                        " ch " + std::to_string(primary + 1u) + ": " +
                        std::to_string(group.intervalSets.size()) + " common chord interval(s) (" +
                        std::to_string(harmonicCount) + " hit(s)) -> sample exact intervals";
      } else if (arpFriendly) {
        group.strategy = SequenceChordStrategy::ItArpeggioEffect;
        group.summary = std::string(gk.kind == GenesisInstrumentSourceKind::PsgTone ? "PSG" : "FM") +
                        " ch " + std::to_string(primary + 1u) + ": " +
                        std::to_string(ranked.size()) + " distinct chord shape(s) -> IT Arpeggio (Jxy)";
      } else {
        group.strategy = SequenceChordStrategy::SampledCommonIntervals;
        for (std::size_t r = 0; r < std::min<std::size_t>(4u, ranked.size()); ++r) {
          group.intervalSets.push_back(ranked[r].first);
        }
        group.summary = std::string(gk.kind == GenesisInstrumentSourceKind::PsgTone ? "PSG" : "FM") +
                        " ch " + std::to_string(primary + 1u) + ": top " +
                        std::to_string(group.intervalSets.size()) + " chord interval(s) sampled";
      }
    }
    out.push_back(std::move(group));
  }
  return out;
}

std::uint32_t autoFitFmBakePlanToBudget(const play::AkaoBank& bank,
                                        GenesisBankBakePlan& plan) {
  auto totalEstimate = [&]() -> std::uint32_t {
    std::uint32_t total = estimateNonFmBytes(bank, plan.targetDriverId);
    for (const auto& item : plan.items) {
      total += estimateItemBytes(item, plan.targetDriverId);
    }
    return total;
  };
  std::uint32_t current = totalEstimate();
  if (plan.ramBudgetBytes == 0u || current <= plan.ramBudgetBytes || plan.items.empty()) {
    return current;
  }

  static constexpr std::array<unsigned, 6> kRateLadder = {32000u, 22050u, 16000u, 12000u, 11025u, 8000u};
  for (int iter = 0; iter < 64 && current > plan.ramBudgetBytes; ++iter) {
    std::size_t bestIdx = 0;
    std::uint32_t bestBytes = 0;
    for (std::size_t i = 0; i < plan.items.size(); ++i) {
      const std::uint32_t b = estimateItemBytes(plan.items[i], plan.targetDriverId);
      if (b > bestBytes) {
        bestBytes = b;
        bestIdx = i;
      }
    }
    auto& item = plan.items[bestIdx];
    bool changed = false;

    if (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
      if (!item.psgOptions.periodicNoise) {
        if (item.psgOptions.loopLengthSamples > 2048) {
          item.psgOptions.loopLengthSamples = 2048;
          changed = true;
        } else if (item.psgOptions.loopLengthSamples > 1024) {
          item.psgOptions.loopLengthSamples = 1024;
          changed = true;
        } else if (item.psgOptions.loopLengthSamples > 512) {
          item.psgOptions.loopLengthSamples = 512;
          changed = true;
        }
      } else if (item.psgOptions.loopLengthSamples > 64) {
        item.psgOptions.loopLengthSamples = item.psgOptions.loopLengthSamples > 128 ? 128 : 64;
        changed = true;
      }
    } else if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone) {
      if (item.psgOptions.loopLengthSamples > 32) {
        item.psgOptions.loopLengthSamples = 32;
        changed = true;
      }
    } else {
      auto& opt = item.options;
      if (opt.multiSampleKeys.size() >= 2u) {
        opt.multiSampleKeys.clear();
        changed = true;
      } else if (opt.loopMode == FmLoopMode::PhaseCycleLoop) {
        if (item.analysis.hasCarrierDetune) {
          opt.loopMode = FmLoopMode::ShortLoopWithPhaseEnvelope;
          opt.detuneMode = FmDetuneMode::MimicWithVolumeEnvelope;
        } else {
          opt.loopMode = FmLoopMode::AttackPlusShortLoop;
          opt.detuneMode = FmDetuneMode::StripForCleanLoop;
        }
        opt.loopPositionMs = std::min(opt.loopPositionMs, 80.0);
        opt.loopEndMs = 0.0;
        opt.loopStartSamples = -1;
        opt.loopEndSamples = 0;
        changed = true;
      } else if (opt.loopMode == FmLoopMode::AttackPlusShortLoop && !opt.drumLoopWithDecayEnvelope && opt.loopPositionMs > 15.0) {
        opt.loopPositionMs *= 0.6;
        opt.loopEndMs = 0.0;
        opt.loopStartSamples = -1;
        opt.loopEndSamples = 0;
        if (opt.loopPositionMs < 20.0) {
          opt.loopPositionMs = 0.0;
          opt.trimStart = true;
        }
        changed = true;
      } else if (opt.loopCycles > 1) {
        opt.loopCycles = 1;
        opt.loopEndMs = 0.0;
        opt.loopEndSamples = 0;
        changed = true;
      } else if (opt.loopMode == FmLoopMode::OneShot && isSnesDriverId(plan.targetDriverId) &&
                 !opt.drumLoopWithDecayEnvelope && opt.sampleRate > 22050u) {
        opt.sampleRate = 22050u;
        opt.decimationFactor = 1;
        changed = true;
      } else if (opt.loopMode == FmLoopMode::OneShot && isSnesDriverId(plan.targetDriverId) &&
                 !opt.drumLoopWithDecayEnvelope) {
        opt.drumLoopWithDecayEnvelope = true;
        opt.loopMode = FmLoopMode::AttackPlusShortLoop;
        opt.trimStart = false;
        opt.trimEnd = true;
        changed = true;
      } else if (opt.loopMode == FmLoopMode::OneShot && opt.holdSeconds > 0.08) {
        opt.holdSeconds *= 0.7;
        opt.tailSeconds *= 0.7;
        changed = true;
      } else {
        const unsigned effRate = opt.sampleRate / static_cast<unsigned>(std::max(1, opt.decimationFactor));
        for (unsigned nextRate : kRateLadder) {
          if (nextRate < effRate) {
            opt.sampleRate = nextRate;
            opt.decimationFactor = 1;
            opt.loopEndMs = 0.0;
            opt.loopStartSamples = -1;
            opt.loopEndSamples = 0;
            changed = true;
            break;
          }
        }
      }
    }
    if (!changed) break;
    current = totalEstimate();
  }
  return current;
}

base::Result<GenesisBankBakeResult> bakeGenesisBankForSampledTarget(
    const play::AkaoBank& source, const GenesisBankBakeOptions& options) {
  GenesisBankBakeResult result;
  result.bank = source;
  if (result.bank.sourcePcm.size() < result.bank.articulations.size()) {
    result.bank.sourcePcm.resize(result.bank.articulations.size());
  }
  const std::size_t rows = std::min(result.bank.articulations.size(),
                                    result.bank.genesisPatches.size());
  for (std::size_t i = 0; i < rows; ++i) {
    const config::GenesisPatch& voice = result.bank.genesisPatches[i];
    if (voice.kind != config::GenesisVoiceKind::Fm || !voice.hasFm) continue;
    if (i < result.bank.sourcePcm.size() && !result.bank.sourcePcm[i].pcm.empty()) {
      ++result.alreadySampledRows;
      continue;
    }
    FmBakeOptions bakeOptions;
    bakeOptions.sampleRate = options.sampleRate;
    bakeOptions.oversample = options.oversample;
    bakeOptions.holdSeconds = options.holdSeconds;
    bakeOptions.tailSeconds = options.tailSeconds;
    bakeOptions.suggestLoop = true;
    const int unity = result.bank.articulations[i].unityKey;
    bakeOptions.key = unity >= 0 && unity <= 127 ? unity : 60;
    auto baked = bakeFmPatchToSample(voice.fm, bakeOptions);
    if (!baked.ok()) {
      ++result.skippedFmRows;
      result.report.push_back("FM bank bake: row " + std::to_string(i) + " skipped (" +
                              baked.error.detail + ")");
      continue;
    }
    result.totalBrrBytes += baked.value.brrBytes;
    result.totalSpuBytes += baked.value.spuBytes;
    // Peak-normalize legacy baked FM PCM to 0.92 full scale so playback isn't quiet.
    if (!baked.value.pcm.empty()) {
      int maxAbs = 0;
      for (std::int16_t s : baked.value.pcm) {
        maxAbs = std::max(maxAbs, std::abs(static_cast<int>(s)));
      }
      if (maxAbs > 16) {
        const double gain = (0.92 * 32767.0) / static_cast<double>(maxAbs);
        for (std::int16_t& s : baked.value.pcm) {
          s = static_cast<std::int16_t>(
              std::clamp<long long>(std::llround(static_cast<double>(s) * gain), -32768, 32767));
        }
      }
    }
    const FmPatchAnalysis legacyInfo = analyzeFmPatchForSample(voice.fm, baked.value.rootKey);
    auto& art = result.bank.articulations[i];
    art.adsrFields = legacyInfo.matchedPsxAdsrFields;
    art.adsr = play::adsrFromFields(art.adsrFields.data());
    art.sourceAdsr1 = legacyInfo.matchedSnesAdsr1;
    art.sourceAdsr2 = legacyInfo.matchedSnesAdsr2;
    art.hasSourceAdsr = true;
    art.sourceBrrBytes = baked.value.brrBytes;
    ensureNonZeroAdsr(art);
    play::AkaoBank::SourcePcm sourcePcm;
    sourcePcm.pcm = std::move(baked.value.pcm);
    sourcePcm.sampleRate = baked.value.sampleRate;
    sourcePcm.rootKey = baked.value.rootKey;
    sourcePcm.looped = baked.value.looped;
    sourcePcm.loopStart = baked.value.loopStart;
    sourcePcm.loopEnd = baked.value.loopEnd;
    result.bank.sourcePcm[i] = std::move(sourcePcm);
    result.bank.genesisPatches[i].kind = config::GenesisVoiceKind::Dac;
    result.bank.genesisPatches[i].hasFm = false;
    result.bank.genesisPatches[i].fm = {};
    result.bank.genesisPatches[i].sourceChannel = -1;
    ++result.bakedFmRows;
  }
  synthesizePsgPlaceholders(result.bank);
  result.report.push_back("FM bank bake: " + std::to_string(result.bakedFmRows) +
                          " FM row(s) rendered to PCM for a sampled target" +
                          (result.skippedFmRows != 0
                               ? ", " + std::to_string(result.skippedFmRows) + " failed"
                               : std::string()));
  if (result.bank.samples.empty()) {
    materializeSpuAdpcmSection(result.bank, result.report);
  }
  return {.value = std::move(result), .error = {}};
}

base::Result<GenesisBankBakeResult> bakeGenesisBankWithPlan(
    const play::AkaoBank& source, const GenesisBankBakePlan& plan,
    config::InstrumentModel* outModel,
    FmBakeProgressCallback progress) {
  GenesisBankBakeResult result;
  result.bank = source;
  if (result.bank.sourcePcm.size() < result.bank.articulations.size()) {
    result.bank.sourcePcm.resize(result.bank.articulations.size());
  }

  int totalUnits = 1;  // +1 for SPU ADPCM materialization
  totalUnits += static_cast<int>(plan.items.size());
  for (const FmInstrumentBakePlan& it : plan.items) {
    if (it.sourceKind == GenesisInstrumentSourceKind::Fm &&
        it.options.multiSampleKeys.size() >= 2u) {
      totalUnits += static_cast<int>(it.options.multiSampleKeys.size() - 1u);
    }
  }
  for (const auto& cg : plan.chordGroups) {
    if (!cg.enabled) continue;
    if (cg.strategy == SequenceChordStrategy::SampledCommonIntervals) {
      totalUnits += static_cast<int>(cg.intervalSets.size());
    } else if (cg.strategy == SequenceChordStrategy::ChorusOverlapSample) {
      ++totalUnits;
    }
  }
  int doneUnits = 0;
  const auto reportProgress = [&](std::string_view label) {
    if (progress) progress(std::min(doneUnits, totalUnits), totalUnits, label);
  };
  reportProgress("Baking FM instruments...");

  for (const FmInstrumentBakePlan& item : plan.items) {
    reportProgress(item.name);
    const auto advanceItem = [&]() { ++doneUnits; };
    const std::size_t i = item.rowIndex;
    if (i >= result.bank.articulations.size() || i >= result.bank.genesisPatches.size()) {
      advanceItem();
      continue;
    }
    const config::GenesisPatch& voice = result.bank.genesisPatches[i];

    if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
        item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
      if (voice.kind != config::GenesisVoiceKind::PsgTone &&
          voice.kind != config::GenesisVoiceKind::PsgNoise) {
        advanceItem();
        continue;
      }
      PsgBakeOptions psgOpt = item.psgOptions;
      if (psgOpt.targetDriverId.empty()) psgOpt.targetDriverId = plan.targetDriverId;
      FmBakeResult psgBaked = bakePsgVoiceToSample(item.sourceKind, psgOpt);
      result.totalBrrBytes += psgBaked.brrBytes;
      result.totalSpuBytes += psgBaked.spuBytes;
      play::AkaoArticulation& art = result.bank.articulations[i];
      art.unityKey = psgBaked.rootKey;
      art.fineTuneCents = psgBaked.fineTuneCents;
      art.storedRateHz = psgBaked.sampleRate;
      art.sourceBrrBytes = psgBaked.brrBytes;
      ensureNonZeroAdsr(art);
      play::AkaoBank::SourcePcm sourcePcm;
      sourcePcm.pcm = std::move(psgBaked.pcm);
      sourcePcm.sampleRate = psgBaked.sampleRate;
      sourcePcm.rootKey = psgBaked.rootKey;
      sourcePcm.tuneCents = psgBaked.fineTuneCents;
      sourcePcm.looped = psgBaked.looped;
      sourcePcm.loopStart = psgBaked.loopStart;
      sourcePcm.loopEnd = psgBaked.loopEnd;
      result.bank.sourcePcm[i] = sourcePcm;
      result.bank.genesisPatches[i].kind = config::GenesisVoiceKind::Dac;
      result.bank.genesisPatches[i].hasFm = false;
      result.bank.genesisPatches[i].sourceChannel = -1;
      for (std::size_t dup : item.duplicateRowIndices) {
        if (dup >= result.bank.articulations.size() || dup >= result.bank.genesisPatches.size()) continue;
        play::AkaoArticulation& dupArt = result.bank.articulations[dup];
        dupArt.unityKey = art.unityKey;
        dupArt.fineTuneCents = art.fineTuneCents;
        dupArt.storedRateHz = art.storedRateHz;
        dupArt.sourceBrrBytes = art.sourceBrrBytes;
        dupArt.adsrFields = art.adsrFields;
        dupArt.adsr = art.adsr;
        dupArt.sourceAdsr1 = art.sourceAdsr1;
        dupArt.sourceAdsr2 = art.sourceAdsr2;
        dupArt.hasSourceAdsr = art.hasSourceAdsr;
        result.bank.sourcePcm[dup] = sourcePcm;
        result.bank.genesisPatches[dup].kind = config::GenesisVoiceKind::Dac;
        result.bank.genesisPatches[dup].hasFm = false;
        result.bank.genesisPatches[dup].sourceChannel = -1;
      }
      if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone &&
          psgBaked.rootKey < 107 &&
          (psgOpt.autoHighOctaveSplit || item.maxPlayedKey > psgBaked.rootKey + 20) &&
          result.bank.articulations.size() < 256u) {
        PsgBakeOptions highOpt = psgOpt;
        highOpt.sampleRate = 32000u;
        highOpt.loopLengthSamples = 16;
        highOpt.cyclesPerLoop = 2;
        highOpt.autoHighOctaveSplit = false;
        FmBakeResult highBaked = bakePsgVoiceToSample(GenesisInstrumentSourceKind::PsgTone, highOpt);
        result.totalBrrBytes += highBaked.brrBytes;
        result.totalSpuBytes += highBaked.spuBytes;
        play::AkaoArticulation highArt = art;
        highArt.unityKey = highBaked.rootKey;
        highArt.fineTuneCents = highBaked.fineTuneCents;
        highArt.storedRateHz = highBaked.sampleRate;
        highArt.sourceBrrBytes = highBaked.brrBytes;
        ensureNonZeroAdsr(highArt);
        play::AkaoBank::SourcePcm highPcm;
        highPcm.pcm = std::move(highBaked.pcm);
        highPcm.sampleRate = highBaked.sampleRate;
        highPcm.rootKey = highBaked.rootKey;
        highPcm.tuneCents = highBaked.fineTuneCents;
        highPcm.looped = highBaked.looped;
        highPcm.loopStart = highBaked.loopStart;
        highPcm.loopEnd = highBaked.loopEnd;
        const std::size_t newRow = result.bank.articulations.size();
        result.bank.articulations.push_back(highArt);
        result.bank.sourcePcm.push_back(std::move(highPcm));
        config::GenesisPatch extraPatch;
        extraPatch.kind = config::GenesisVoiceKind::Dac;
        extraPatch.hasFm = false;
        extraPatch.sourceChannel = -1;
        result.bank.genesisPatches.push_back(extraPatch);
        if (result.bank.articulationNames.size() < newRow) {
          result.bank.articulationNames.resize(newRow);
        }
        result.bank.articulationNames.push_back(item.name + " (High)");
        if (!result.bank.programMap.empty() && newRow < 256u) {
          if (result.bank.programMap.size() <= newRow) {
            result.bank.programMap.resize(newRow + 1u, -1);
          }
          result.bank.programMap[newRow] = static_cast<std::int32_t>(newRow);
        }
        const int splitKey = std::clamp(psgBaked.rootKey + 18, 60, 105);
        config::BankRegionLayout lowReg;
        lowReg.articulation = static_cast<int>(i);
        lowReg.keyLow = 0;
        lowReg.keyHigh = splitKey;
        lowReg.pan = 64;
        config::BankRegionLayout highReg;
        highReg.articulation = static_cast<int>(newRow);
        highReg.keyLow = splitKey + 1;
        highReg.keyHigh = 127;
        highReg.pan = 64;
        std::vector<config::BankRegionLayout> regions{lowReg, highReg};
        result.multiSampleSplits[i] = regions;
        for (std::size_t dup : item.duplicateRowIndices) {
          result.multiSampleSplits[dup] = regions;
        }
        config::BankInstrumentLayout layout;
        layout.name = item.name;
        layout.regions = regions;
        result.bank.instrumentLayout.push_back(std::move(layout));
        if (outModel != nullptr) {
          for (auto& inst : outModel->instruments) {
            const bool matches = (std::find(inst.samples.begin(), inst.samples.end(), static_cast<int>(i)) !=
                                  inst.samples.end()) ||
                                 (inst.program == static_cast<int>(i) && inst.samples.empty());
            if (!matches) continue;
            inst.regions.clear();
            inst.samples.clear();
            for (const auto& reg : regions) {
              config::InstrumentRegion ir;
              ir.sample = reg.articulation;
              ir.lowKey = reg.keyLow;
              ir.highKey = reg.keyHigh;
              inst.regions.push_back(ir);
              inst.samples.push_back(reg.articulation);
            }
          }
        }
      }
      advanceItem();
      continue;
    }

    if (voice.kind != config::GenesisVoiceKind::Fm || !voice.hasFm) {
      advanceItem();
      continue;
    }

    // Copy the source FM patch by value: line below clears result.bank.genesisPatches[i].fm and
    // appendExtraRow() may reallocate result.bank.genesisPatches, which previously left `voice`
    // zeroed or dangling when baking multisample splits (@57, @65, etc.).
    const config::FmPatch sourceFm =
        (i < source.genesisPatches.size() && source.genesisPatches[i].hasFm)
            ? source.genesisPatches[i].fm
            : voice.fm;

    FmBakeOptions bakeOptions = item.options;
    bakeOptions.useSmartLoop = true;
    if (bakeOptions.targetDriverId.empty()) bakeOptions.targetDriverId = plan.targetDriverId;

    auto baked = bakeFmPatchToSample(sourceFm, bakeOptions);
    if (!baked.ok()) {
      ++result.skippedFmRows;
      result.report.push_back("FM plan bake: row " + std::to_string(i) + " skipped (" +
                              baked.error.detail + ")");
      advanceItem();
      continue;
    }

    result.totalBrrBytes += baked.value.brrBytes;
    result.totalSpuBytes += baked.value.spuBytes;

    play::AkaoArticulation& art = result.bank.articulations[i];
    art.unityKey = baked.value.rootKey;
    art.fineTuneCents = baked.value.fineTuneCents;
    art.storedRateHz = baked.value.sampleRate;
    art.sourceBrrBytes = baked.value.brrBytes;
    if (baked.value.hasMatchedAdsr) {
      art.adsrFields = baked.value.matchedPsxAdsrFields;
      art.adsr = play::adsrFromFields(art.adsrFields.data());
      art.sourceAdsr1 = baked.value.matchedSnesAdsr1;
      art.sourceAdsr2 = baked.value.matchedSnesAdsr2;
      art.hasSourceAdsr = true;
    }
    ensureNonZeroAdsr(art);

    if (baked.value.volumeEnvelope.enabled && !baked.value.volumeEnvelope.points.empty()) {
      result.volumeEnvelopes[i] = baked.value.volumeEnvelope;
      if (outModel != nullptr) {
        for (auto& inst : outModel->instruments) {
          const bool matches = (std::find(inst.samples.begin(), inst.samples.end(), static_cast<int>(i)) !=
                                inst.samples.end()) ||
                               (inst.program == static_cast<int>(i) && inst.samples.empty());
          if (!matches) continue;
          inst.envelopes.present = true;
          inst.envelopes.get(config::TrackerEnvelopeKind::Volume) = baked.value.volumeEnvelope;
        }
      }
    }

    play::AkaoBank::SourcePcm sourcePcm;
    sourcePcm.pcm = std::move(baked.value.pcm);
    sourcePcm.sampleRate = baked.value.sampleRate;
    sourcePcm.rootKey = baked.value.rootKey;
    sourcePcm.tuneCents = baked.value.fineTuneCents;
    sourcePcm.looped = baked.value.looped;
    sourcePcm.loopStart = baked.value.loopStart;
    sourcePcm.loopEnd = baked.value.loopEnd;
    if (baked.value.volumeEnvelope.enabled && !baked.value.volumeEnvelope.points.empty()) {
      sourcePcm.volumeEnvelope = baked.value.volumeEnvelope;
    }
    result.bank.sourcePcm[i] = sourcePcm;

    result.bank.genesisPatches[i].kind = config::GenesisVoiceKind::BakedFm;
    result.bank.genesisPatches[i].hasFm = false;
    result.bank.genesisPatches[i].fm = {};
    result.bank.genesisPatches[i].sourceChannel = -1;
    ++result.bakedFmRows;

    if (baked.value.phaseEnvelopeSynthesized &&
        isSnesDriverId(plan.targetDriverId) &&
        plan.targetDriverId != "snesmod") {
      const double beatHz = baked.value.detectedBeatHz > 0.0 ? baked.value.detectedBeatHz : 3.0;
      const double depth = baked.value.phaseTremoloDepth > 0.0 ? baked.value.phaseTremoloDepth : 0.35;
      result.snesPhaseTremoloHz[i] = beatHz;
      result.snesPhaseTremoloDepth[i] = depth;
      for (std::size_t dup : item.duplicateRowIndices) {
        result.snesPhaseTremoloHz[dup] = beatHz;
        result.snesPhaseTremoloDepth[dup] = depth;
      }
    }

    auto appendExtraRow = [&](const play::AkaoArticulation& extraArt,
                              const play::AkaoBank::SourcePcm& extraPcm,
                              const std::string& extraName) -> std::size_t {
      const std::size_t newRow = result.bank.articulations.size();
      result.bank.articulations.push_back(extraArt);
      result.bank.sourcePcm.push_back(extraPcm);
      config::GenesisPatch extraPatch;
      extraPatch.kind = config::GenesisVoiceKind::BakedFm;
      extraPatch.hasFm = false;
      extraPatch.sourceChannel = -1;
      result.bank.genesisPatches.push_back(extraPatch);
      if (result.bank.articulationNames.size() < newRow) {
        result.bank.articulationNames.resize(newRow);
      }
      result.bank.articulationNames.push_back(extraName);
      if (!result.bank.programMap.empty() && newRow < 256u) {
        if (result.bank.programMap.size() <= newRow) {
          result.bank.programMap.resize(newRow + 1u, -1);
        }
        result.bank.programMap[newRow] = static_cast<std::int32_t>(newRow);
      }
      return newRow;
    };

    // Multi-sample splits: reuse row i for the anchor closest to bakeOptions.key; bake all other
    // anchors fresh from immutable `sourceFm` with per-key auto-looping and matched ADSR.
    std::vector<int> splitKeys = item.options.multiSampleKeys;
    std::sort(splitKeys.begin(), splitKeys.end());
    splitKeys.erase(std::unique(splitKeys.begin(), splitKeys.end()), splitKeys.end());
    if (splitKeys.size() >= 2u) {
      std::size_t primarySplitIdx = 0u;
      int bestKeyDist = std::abs(splitKeys[0] - bakeOptions.key);
      for (std::size_t sIdx = 1u; sIdx < splitKeys.size(); ++sIdx) {
        const int d = std::abs(splitKeys[sIdx] - bakeOptions.key);
        if (d < bestKeyDist) {
          bestKeyDist = d;
          primarySplitIdx = sIdx;
        }
      }
      std::vector<std::size_t> splitRows(splitKeys.size(), i);
      for (std::size_t sIdx = 0u; sIdx < splitKeys.size(); ++sIdx) {
        if (sIdx == primarySplitIdx) {
          splitRows[sIdx] = i;
          continue;
        }
        const std::string splitLabel = item.name + " @" + std::to_string(splitKeys[sIdx]);
        reportProgress(splitLabel);
        FmBakeOptions splitOpt = bakeOptions;
        splitOpt.key = splitKeys[sIdx];
        splitOpt.multiSampleKeys.clear();
        splitOpt.loopStartSamples = -1;
        splitOpt.loopEndSamples = 0;
        splitOpt.loopEndMs = 0.0;
        if (splitOpt.loopMode != FmLoopMode::OneShot) {
          const FmAutoLoopKind loopKind = (splitOpt.loopMode == FmLoopMode::PhaseCycleLoop)
                                              ? FmAutoLoopKind::LongLoop
                                              : FmAutoLoopKind::ShortLoop;
          const FmAutoLoopResult sl = findAutoFmLoop(sourceFm, splitOpt, loopKind);
          if (sl.found) {
            splitOpt.loopStartSamples = static_cast<std::int32_t>(sl.loopStartSamples);
            splitOpt.loopEndSamples = static_cast<std::int32_t>(sl.loopEndSamples);
            splitOpt.loopPositionMs = sl.loopStartMs;
            splitOpt.loopEndMs = sl.loopEndMs;
            if (splitOpt.loopMode != FmLoopMode::PhaseCycleLoop) {
              splitOpt.loopCycles = std::clamp(sl.detectedCycles, 1, 16);
            }
          }
        }
        auto sb = bakeFmPatchToSample(sourceFm, splitOpt);
        ++doneUnits;
        if (!sb.ok()) continue;
        result.totalBrrBytes += sb.value.brrBytes;
        result.totalSpuBytes += sb.value.spuBytes;
        play::AkaoArticulation sArt = art;
        sArt.unityKey = sb.value.rootKey;
        sArt.fineTuneCents = sb.value.fineTuneCents;
        sArt.storedRateHz = sb.value.sampleRate;
        sArt.sourceBrrBytes = sb.value.brrBytes;
        if (sb.value.hasMatchedAdsr) {
          sArt.adsrFields = sb.value.matchedPsxAdsrFields;
          sArt.adsr = play::adsrFromFields(sArt.adsrFields.data());
          sArt.sourceAdsr1 = sb.value.matchedSnesAdsr1;
          sArt.sourceAdsr2 = sb.value.matchedSnesAdsr2;
          sArt.hasSourceAdsr = true;
        }
        ensureNonZeroAdsr(sArt);
        play::AkaoBank::SourcePcm sPcm;
        sPcm.pcm = std::move(sb.value.pcm);
        sPcm.sampleRate = sb.value.sampleRate;
        sPcm.rootKey = sb.value.rootKey;
        sPcm.tuneCents = sb.value.fineTuneCents;
        sPcm.looped = sb.value.looped;
        sPcm.loopStart = sb.value.loopStart;
        sPcm.loopEnd = sb.value.loopEnd;
        if (sb.value.volumeEnvelope.enabled && !sb.value.volumeEnvelope.points.empty()) {
          sPcm.volumeEnvelope = sb.value.volumeEnvelope;
        } else if (baked.value.volumeEnvelope.enabled && !baked.value.volumeEnvelope.points.empty()) {
          sPcm.volumeEnvelope = baked.value.volumeEnvelope;
        }
        const std::size_t newRow = appendExtraRow(sArt, sPcm, item.name + " @" + std::to_string(splitKeys[sIdx]));
        splitRows[sIdx] = newRow;
        ++result.bakedFmRows;
      }
      if (splitRows.size() >= 2u) {
        std::vector<config::BankRegionLayout> regions;
        for (std::size_t r = 0; r < splitRows.size(); ++r) {
          const int lo = (r == 0u) ? 0 : ((splitKeys[r - 1u] + splitKeys[r]) / 2 + 1);
          const int hi = (r + 1u == splitRows.size()) ? 127 : ((splitKeys[r] + splitKeys[r + 1u]) / 2);
          config::BankRegionLayout reg;
          reg.articulation = static_cast<int>(splitRows[r]);
          reg.keyLow = lo;
          reg.keyHigh = hi;
          reg.pan = 64;
          regions.push_back(reg);
        }
        result.multiSampleSplits[i] = regions;
        for (std::size_t dup : item.duplicateRowIndices) {
          result.multiSampleSplits[dup] = regions;
        }
        config::BankInstrumentLayout layout;
        layout.name = item.name;
        layout.regions = regions;
        result.bank.instrumentLayout.push_back(std::move(layout));
        if (outModel != nullptr) {
          for (auto& inst : outModel->instruments) {
            const bool matches = (std::find(inst.samples.begin(), inst.samples.end(), static_cast<int>(i)) !=
                                  inst.samples.end()) ||
                                 (inst.program == static_cast<int>(i) && inst.samples.empty());
            if (!matches) continue;
            inst.regions.clear();
            inst.samples.clear();
            for (const auto& reg : regions) {
              config::InstrumentRegion ir;
              ir.sample = reg.articulation;
              ir.lowKey = reg.keyLow;
              ir.highKey = reg.keyHigh;
              inst.regions.push_back(ir);
              inst.samples.push_back(reg.articulation);
            }
          }
        }
      }
    }

    for (std::size_t dup : item.duplicateRowIndices) {
      if (dup >= result.bank.articulations.size() || dup >= result.bank.genesisPatches.size()) continue;
      play::AkaoArticulation& dupArt = result.bank.articulations[dup];
      dupArt.unityKey = art.unityKey;
      dupArt.fineTuneCents = art.fineTuneCents;
      dupArt.storedRateHz = art.storedRateHz;
      dupArt.sourceBrrBytes = art.sourceBrrBytes;
      dupArt.adsrFields = art.adsrFields;
      dupArt.adsr = art.adsr;
      dupArt.sourceAdsr1 = art.sourceAdsr1;
      dupArt.sourceAdsr2 = art.sourceAdsr2;
      dupArt.hasSourceAdsr = art.hasSourceAdsr;
      result.bank.sourcePcm[dup] = sourcePcm;
      if (sourcePcm.volumeEnvelope.enabled && !sourcePcm.volumeEnvelope.points.empty()) {
        result.volumeEnvelopes[dup] = sourcePcm.volumeEnvelope;
        if (outModel != nullptr) {
          for (auto& inst : outModel->instruments) {
            const bool matches = (std::find(inst.samples.begin(), inst.samples.end(), static_cast<int>(dup)) !=
                                  inst.samples.end()) ||
                                 (inst.program == static_cast<int>(dup) && inst.samples.empty());
            if (!matches) continue;
            inst.envelopes.present = true;
            inst.envelopes.get(config::TrackerEnvelopeKind::Volume) = sourcePcm.volumeEnvelope;
          }
        }
      }
      result.bank.genesisPatches[dup].kind = config::GenesisVoiceKind::BakedFm;
      result.bank.genesisPatches[dup].hasFm = false;
      result.bank.genesisPatches[dup].fm = {};
      result.bank.genesisPatches[dup].sourceChannel = -1;
      ++result.bakedFmRows;
    }
    advanceItem();
  }

  // Cap any non-FM DAC row on SNES whose sample rate exceeds 32 kHz (preserving pitch).
  if (isSnesDriverId(plan.targetDriverId)) {
    for (std::size_t r = 0; r < result.bank.sourcePcm.size() && r < result.bank.articulations.size(); ++r) {
      auto& spcm = result.bank.sourcePcm[r];
      if (spcm.pcm.empty() || spcm.sampleRate <= 32000u) continue;
      const double ratio = 32000.0 / static_cast<double>(spcm.sampleRate);
      auto resampled = play::resamplePcm(spcm.pcm, static_cast<double>(spcm.sampleRate), 32000.0, -1, false);
      if (resampled.size() >= 16u) {
        spcm.pcm = std::move(resampled);
        spcm.sampleRate = 32000u;
        spcm.loopStart = static_cast<std::uint32_t>(std::lround(spcm.loopStart * ratio));
        spcm.loopEnd = spcm.looped
                           ? std::min<std::uint32_t>(static_cast<std::uint32_t>(spcm.pcm.size()),
                                                     std::max<std::uint32_t>(spcm.loopStart + 1u,
                                                                             static_cast<std::uint32_t>(std::lround(spcm.loopEnd * ratio))))
                           : static_cast<std::uint32_t>(spcm.pcm.size());
        result.bank.articulations[r].storedRateHz = 32000u;
        result.bank.articulations[r].sourceBrrBytes = brrByteSize(spcm.pcm.size());
      }
    }
  }

  // Bake enabled sequence chord & chorus-overlap helper samples.
  auto bakePsgMulti = [](const std::vector<int>& intervals, bool chorus, unsigned rate, int len,
                         int rootKey) -> play::AkaoBank::SourcePcm {
    play::AkaoBank::SourcePcm out;
    out.sampleRate = rate;
    out.rootKey = std::clamp(rootKey, 48, 108);
    out.looped = true;
    out.loopStart = 0;
    out.loopEnd = static_cast<std::uint32_t>(len);
    out.pcm.resize(static_cast<std::size_t>(len));
    const double baseHz = midiToHz(static_cast<double>(out.rootKey));
    std::vector<double> freqs;
    if (chorus) {
      freqs.push_back(baseHz * std::pow(2.0, -8.0 / 1200.0));
      freqs.push_back(baseHz * std::pow(2.0, 8.0 / 1200.0));
    } else {
      for (int iv : intervals) freqs.push_back(baseHz * std::pow(2.0, static_cast<double>(iv) / 12.0));
    }
    double maxAbs = 0.0;
    std::vector<double> buf(static_cast<std::size_t>(len), 0.0);
    for (int s = 0; s < len; ++s) {
      const double t = static_cast<double>(s) / static_cast<double>(rate);
      double v = 0.0;
      for (double f : freqs) {
        const double ph = std::fmod(t * f, 1.0);
        v += (ph < 0.5) ? 1.0 : -1.0;
      }
      buf[static_cast<std::size_t>(s)] = v / static_cast<double>(std::max<std::size_t>(1u, freqs.size()));
      maxAbs = std::max(maxAbs, std::abs(buf[static_cast<std::size_t>(s)]));
    }
    const double scale = maxAbs > 1.0e-5 ? (0.85 * 32767.0 / maxAbs) : 0.0;
    for (int s = 0; s < len; ++s) {
      out.pcm[static_cast<std::size_t>(s)] =
          static_cast<std::int16_t>(std::clamp<long long>(std::llround(buf[static_cast<std::size_t>(s)] * scale), -32768, 32767));
    }
    return out;
  };
  auto appendHelperRow = [&](const play::AkaoArticulation& hArt,
                             const play::AkaoBank::SourcePcm& hPcm,
                             const std::string& hName) -> std::size_t {
    const std::size_t newRow = result.bank.articulations.size();
    result.bank.articulations.push_back(hArt);
    result.bank.sourcePcm.push_back(hPcm);
    config::GenesisPatch p;
    p.kind = config::GenesisVoiceKind::Dac;
    p.hasFm = false;
    p.sourceChannel = -1;
    result.bank.genesisPatches.push_back(p);
    if (result.bank.articulationNames.size() < newRow) result.bank.articulationNames.resize(newRow);
    result.bank.articulationNames.push_back(hName);
    if (!result.bank.programMap.empty() && newRow < 256u) {
      if (result.bank.programMap.size() <= newRow) result.bank.programMap.resize(newRow + 1u, -1);
      result.bank.programMap[newRow] = static_cast<std::int32_t>(newRow);
    }
    return newRow;
  };

  auto psgChordRootForRow = [&](std::size_t row) -> int {
    int maxKey = 0;
    for (const auto& it : plan.items) {
      bool match = (it.rowIndex == row);
      if (!match) {
        match = (std::find(it.duplicateRowIndices.begin(), it.duplicateRowIndices.end(), row) !=
                 it.duplicateRowIndices.end());
      }
      if (match) {
        maxKey = std::max(maxKey, it.maxPlayedKey);
        break;
      }
    }
    return std::clamp(maxKey > 0 ? std::max(72, maxKey - 12) : 72, 60, 96);
  };

  for (std::size_t gIdx = 0; gIdx < plan.chordGroups.size(); ++gIdx) {
    const auto& group = plan.chordGroups[gIdx];
    if (!group.enabled) continue;
    const std::size_t srcRow = group.sourceRowIndex;
    if (srcRow >= source.genesisPatches.size() || srcRow >= result.bank.articulations.size()) continue;
    const auto& srcPatch = source.genesisPatches[srcRow];
    if (group.strategy == SequenceChordStrategy::SampledCommonIntervals) {
      for (const auto& ivs : group.intervalSets) {
        const std::string chordLabel = "Chord " + std::to_string(gIdx + 1u);
        reportProgress(chordLabel);
        if (ivs.size() < 2u) {
          ++doneUnits;
          continue;
        }
        play::AkaoArticulation hArt = result.bank.articulations[srcRow];
        play::AkaoBank::SourcePcm hPcm;
        if (group.sourceKind == GenesisInstrumentSourceKind::PsgTone) {
          hPcm = bakePsgMulti(ivs, false, 16000u, 256, psgChordRootForRow(srcRow));
          hArt.unityKey = hPcm.rootKey;
          hArt.fineTuneCents = 0;
          hArt.storedRateHz = hPcm.sampleRate;
          hArt.sourceBrrBytes = brrByteSize(hPcm.pcm.size());
        } else if (srcPatch.hasFm) {
          FmBakeOptions cOpt;
          cOpt.useSmartLoop = true;
          cOpt.key = 60;
          cOpt.sampleRate = isSnesDriverId(plan.targetDriverId) ? 16000u : 22050u;
          cOpt.chordIntervals = ivs;
          cOpt.loopMode = FmLoopMode::AttackPlusShortLoop;
          cOpt.targetDriverId = plan.targetDriverId;
          auto cb = bakeFmPatchToSample(srcPatch.fm, cOpt);
          if (!cb.ok()) continue;
          hPcm.pcm = std::move(cb.value.pcm);
          hPcm.sampleRate = cb.value.sampleRate;
          hPcm.rootKey = cb.value.rootKey;
          hPcm.tuneCents = cb.value.fineTuneCents;
          hPcm.looped = cb.value.looped;
          hPcm.loopStart = cb.value.loopStart;
          hPcm.loopEnd = cb.value.loopEnd;
          hArt.unityKey = hPcm.rootKey;
          hArt.fineTuneCents = hPcm.tuneCents;
          hArt.storedRateHz = hPcm.sampleRate;
          hArt.sourceBrrBytes = cb.value.brrBytes;
        } else {
          continue;
        }
        ensureNonZeroAdsr(hArt);
        const std::size_t newRow = appendHelperRow(hArt, hPcm, "Chord " + std::to_string(gIdx + 1u));
        result.bakedChordSamples.push_back({gIdx, ivs, newRow});
        ++doneUnits;
      }
    } else if (group.strategy == SequenceChordStrategy::ChorusOverlapSample) {
      const std::string chorusLabel = "Chorus " + std::to_string(gIdx + 1u);
      reportProgress(chorusLabel);
      play::AkaoArticulation hArt = result.bank.articulations[srcRow];
      play::AkaoBank::SourcePcm hPcm;
      if (group.sourceKind == GenesisInstrumentSourceKind::PsgTone) {
        hPcm = bakePsgMulti({0}, true, 16000u, 512, psgChordRootForRow(srcRow));
        hArt.unityKey = hPcm.rootKey;
        hArt.fineTuneCents = 0;
        hArt.storedRateHz = hPcm.sampleRate;
        hArt.sourceBrrBytes = brrByteSize(hPcm.pcm.size());
      } else if (srcPatch.hasFm) {
        config::FmPatch chPatch = srcPatch.fm;
        // Slight carrier detune for a short chorused overlap sample.
        const std::uint8_t cm = fmCarrierMaskForAlgorithm(chPatch.algorithm);
        for (int op = 0; op < 4; ++op) {
          if ((cm & (1u << op)) != 0) chPatch.operators[static_cast<std::size_t>(op)].detune = 2;
        }
        FmBakeOptions cOpt;
        cOpt.useSmartLoop = true;
        cOpt.key = 60;
        cOpt.sampleRate = isSnesDriverId(plan.targetDriverId) ? 16000u : 22050u;
        cOpt.loopMode = FmLoopMode::PhaseCycleLoop;
        cOpt.detuneMode = FmDetuneMode::KeepRaw;
        cOpt.maxPhaseCycleMs = 120.0;
        cOpt.targetDriverId = plan.targetDriverId;
        auto cb = bakeFmPatchToSample(chPatch, cOpt);
        if (!cb.ok()) continue;
        hPcm.pcm = std::move(cb.value.pcm);
        hPcm.sampleRate = cb.value.sampleRate;
        hPcm.rootKey = cb.value.rootKey;
        hPcm.tuneCents = cb.value.fineTuneCents;
        hPcm.looped = cb.value.looped;
        hPcm.loopStart = cb.value.loopStart;
        hPcm.loopEnd = cb.value.loopEnd;
        hArt.unityKey = hPcm.rootKey;
        hArt.fineTuneCents = hPcm.tuneCents;
        hArt.storedRateHz = hPcm.sampleRate;
        hArt.sourceBrrBytes = cb.value.brrBytes;
      } else {
        continue;
      }
      ensureNonZeroAdsr(hArt);
      const std::size_t newRow = appendHelperRow(hArt, hPcm, "Chorus " + std::to_string(gIdx + 1u));
      result.bakedChorusRows[gIdx] = newRow;
      ++doneUnits;
    }
  }

  synthesizePsgPlaceholders(result.bank);
  result.report.push_back("FM plan bake: " + std::to_string(result.bakedFmRows) +
                          " FM row(s) baked (" + std::to_string(result.totalBrrBytes) +
                          " B BRR, " + std::to_string(result.totalSpuBytes) + " B SPU)" +
                          (result.skippedFmRows != 0
                               ? ", " + std::to_string(result.skippedFmRows) + " failed"
                               : std::string()));
  reportProgress("Encoding SPU ADPCM bank...");
  materializeSpuAdpcmSection(result.bank, result.report);
  doneUnits = totalUnits;
  reportProgress("Done");
  return {.value = std::move(result), .error = {}};
}

int applyFmBakePlanToSequence(codec::akao::Sequence& seq,
                              const play::AkaoBank& sourceBank,
                              const GenesisBankBakePlan& plan,
                              const GenesisBankBakeResult& baked) {
  int edits = applyPsgNoiseGeneratorToSequence(seq, sourceBank, plan);

  if (plan.enableAkaoLegatoMode) {
    for (auto& track : seq.tracks) {
      bool hasNote = false;
      bool hasLegato = false;
      for (const auto& ev : track.events) {
        if (ev.category == codec::akao::Category::Note) hasNote = true;
        if (ev.opcode == 0xD0) hasLegato = true;
      }
      if (!hasNote || hasLegato) continue;
      std::size_t insertAt = 0;
      while (insertAt < track.events.size() &&
             track.events[insertAt].tick == 0 &&
             (track.events[insertAt].category == codec::akao::Category::Tempo ||
              track.events[insertAt].category == codec::akao::Category::Meter)) {
        ++insertAt;
      }
      codec::akao::Event legato;
      legato.tick = 0;
      legato.category = codec::akao::Category::Control;
      legato.opcode = 0xD0;
      legato.operandBytes = 0;
      legato.operand = 0;
      legato.mnemonic = "LegatoOn";
      track.events.insert(track.events.begin() + static_cast<std::ptrdiff_t>(insertAt), legato);
      ++edits;
    }
  }

  auto programForRow = [&](std::size_t row) -> std::uint8_t {
    for (std::size_t p = 0; p < baked.bank.programMap.size() && p < 256u; ++p) {
      if (baked.bank.programMap[p] == static_cast<std::int32_t>(row)) {
        return static_cast<std::uint8_t>(p);
      }
    }
    return static_cast<std::uint8_t>(std::min<std::size_t>(255u, row));
  };

  auto makePc = [&](std::int32_t tick, std::uint32_t offset, std::uint8_t prog) {
    codec::akao::Event e;
    e.offset = offset;
    e.tick = tick;
    e.category = codec::akao::Category::Control;
    e.opcode = 0xA1;
    e.operandBytes = 1;
    e.operand = prog;
    e.raw[0] = prog;
    e.mnemonic = "ProgramChange";
    return e;
  };

  auto closestTremoloRate = [](double targetHz) -> std::uint8_t {
    int bestCode = 8;
    double bestErr = 1e9;
    for (int code = 1; code < 256; ++code) {
      const double hz = play::lfoRateHzForCode(code, 0);
      const double err = std::abs(hz - targetHz);
      if (err < bestErr) {
        bestErr = err;
        bestCode = code;
      }
    }
    return static_cast<std::uint8_t>(bestCode);
  };

  // 1. Enabled sequence chord / arpeggio / chorus-overlap automations (run before key-split
  //    switching so restoring `baseProg` after a chord/chorus hit never clobbers a high-octave split).
  for (std::size_t gIdx = 0; gIdx < plan.chordGroups.size(); ++gIdx) {
    const auto& group = plan.chordGroups[gIdx];
    if (!group.enabled || group.strategy == SequenceChordStrategy::None) continue;
    if (group.primaryTrack >= seq.tracks.size()) continue;
    auto& primary = seq.tracks[group.primaryTrack];
    const std::uint8_t baseProg = programForRow(group.sourceRowIndex);

    if (group.strategy == SequenceChordStrategy::ChorusOverlapSample) {
      const auto chIt = baked.bakedChorusRows.find(gIdx);
      if (chIt == baked.bakedChorusRows.end()) continue;
      const std::uint8_t chorusProg = programForRow(chIt->second);
      std::set<std::pair<std::size_t, std::size_t>> dropEvents;
      std::vector<std::size_t> chorusNotes;
      for (std::size_t pi = 0; pi < primary.events.size(); ++pi) {
        const auto& pn = primary.events[pi];
        if (pn.category != codec::akao::Category::Note || pn.key < 0) continue;
        const std::int32_t pEnd = pn.tick + std::max<std::int32_t>(1, pn.duration);
        bool hit = false;
        for (std::size_t mt : group.mergedTracks) {
          if (mt >= seq.tracks.size()) continue;
          const auto& sec = seq.tracks[mt];
          for (std::size_t si = 0; si < sec.events.size(); ++si) {
            const auto& sn = sec.events[si];
            if (sn.category != codec::akao::Category::Note || sn.key < 0) continue;
            const std::int32_t sEnd = sn.tick + std::max<std::int32_t>(1, sn.duration);
            const std::int32_t dt = sn.tick - pn.tick;
            const int dk = std::abs(sn.key - pn.key);
            if (sn.tick < pEnd && sEnd > pn.tick &&
                ((dt > 0 && dt <= 24 && dk <= 1) || (std::abs(dt) <= 6 && dk == 0))) {
              dropEvents.insert({mt, si});
              hit = true;
            }
          }
        }
        if (hit) chorusNotes.push_back(pi);
      }
      if (!chorusNotes.empty()) {
        std::set<std::size_t> chorusSet(chorusNotes.begin(), chorusNotes.end());
        std::vector<codec::akao::Event> rebuilt;
        bool onChorus = false;
        for (std::size_t pi = 0; pi < primary.events.size(); ++pi) {
          const auto& ev = primary.events[pi];
          if (ev.category == codec::akao::Category::Note && ev.key >= 0) {
            const bool wantChorus = chorusSet.count(pi) != 0;
            if (wantChorus && !onChorus) {
              rebuilt.push_back(makePc(ev.tick, ev.offset, chorusProg));
              onChorus = true;
              ++edits;
            } else if (!wantChorus && onChorus) {
              rebuilt.push_back(makePc(ev.tick, ev.offset, baseProg));
              onChorus = false;
              ++edits;
            }
          }
          rebuilt.push_back(ev);
        }
        primary.events = std::move(rebuilt);
        for (std::size_t mt : group.mergedTracks) {
          if (mt >= seq.tracks.size()) continue;
          std::vector<codec::akao::Event> filtered;
          for (std::size_t si = 0; si < seq.tracks[mt].events.size(); ++si) {
            if (dropEvents.count({mt, si}) == 0) filtered.push_back(seq.tracks[mt].events[si]);
            else ++edits;
          }
          seq.tracks[mt].events = std::move(filtered);
        }
      }
    } else if (group.strategy == SequenceChordStrategy::SampledCommonIntervals) {
      std::map<std::vector<int>, std::size_t> ivToRow;
      for (const auto& cs : baked.bakedChordSamples) {
        if (cs.groupIndex == gIdx) ivToRow[cs.intervals] = cs.bakedRow;
      }
      if (ivToRow.empty()) continue;
      std::set<std::pair<std::size_t, std::size_t>> dropEvents;
      std::map<std::size_t, std::pair<int, std::uint8_t>> noteOverride;  // pi -> {rootKey, prog}
      for (std::size_t pi = 0; pi < primary.events.size(); ++pi) {
        const auto& pn = primary.events[pi];
        if (pn.category != codec::akao::Category::Note || pn.key < 0) continue;
        std::vector<int> keys = {pn.key};
        std::vector<std::pair<std::size_t, std::size_t>> matchedSec;
        for (std::size_t mt : group.mergedTracks) {
          if (mt >= seq.tracks.size()) continue;
          const auto& sec = seq.tracks[mt];
          for (std::size_t si = 0; si < sec.events.size(); ++si) {
            const auto& sn = sec.events[si];
            if (sn.category != codec::akao::Category::Note || sn.key < 0) continue;
            if (std::abs(sn.tick - pn.tick) <= 6) {
              const int dk = std::abs(sn.key - pn.key);
              if (dk >= 1 && dk <= 24) {
                if (std::find(keys.begin(), keys.end(), sn.key) == keys.end()) keys.push_back(sn.key);
                matchedSec.push_back({mt, si});
              }
            }
          }
        }
        if (keys.size() < 2u) continue;
        std::sort(keys.begin(), keys.end());
        std::vector<int> ivs;
        for (int k : keys) ivs.push_back(k - keys.front());
        const auto rowIt = ivToRow.find(ivs);
        if (rowIt == ivToRow.end()) continue;
        noteOverride[pi] = {keys.front(), programForRow(rowIt->second)};
        for (const auto& p : matchedSec) dropEvents.insert(p);
      }
      if (!noteOverride.empty()) {
        std::vector<codec::akao::Event> rebuilt;
        std::uint8_t curProg = baseProg;
        for (std::size_t pi = 0; pi < primary.events.size(); ++pi) {
          auto ev = primary.events[pi];
          if (ev.category == codec::akao::Category::Note && ev.key >= 0) {
            const auto ovIt = noteOverride.find(pi);
            if (ovIt != noteOverride.end()) {
              if (curProg != ovIt->second.second) {
                rebuilt.push_back(makePc(ev.tick, ev.offset, ovIt->second.second));
                curProg = ovIt->second.second;
                ++edits;
              }
              ev.key = ovIt->second.first;
            } else if (curProg != baseProg) {
              rebuilt.push_back(makePc(ev.tick, ev.offset, baseProg));
              curProg = baseProg;
              ++edits;
            }
          }
          rebuilt.push_back(ev);
        }
        primary.events = std::move(rebuilt);
        for (std::size_t mt : group.mergedTracks) {
          if (mt >= seq.tracks.size()) continue;
          std::vector<codec::akao::Event> filtered;
          for (std::size_t si = 0; si < seq.tracks[mt].events.size(); ++si) {
            if (dropEvents.count({mt, si}) == 0) filtered.push_back(seq.tracks[mt].events[si]);
            else ++edits;
          }
          seq.tracks[mt].events = std::move(filtered);
        }
      }
    } else if (group.strategy == SequenceChordStrategy::ItArpeggioEffect) {
      std::set<std::pair<std::size_t, std::size_t>> dropEvents;
      std::vector<codec::akao::Event> rebuilt;
      for (std::size_t pi = 0; pi < primary.events.size(); ++pi) {
        auto ev = primary.events[pi];
        if (ev.category == codec::akao::Category::Note && ev.key >= 0) {
          std::vector<int> keys = {ev.key};
          std::vector<std::pair<std::size_t, std::size_t>> matchedSec;
          for (std::size_t mt : group.mergedTracks) {
            if (mt >= seq.tracks.size()) continue;
            const auto& sec = seq.tracks[mt];
            for (std::size_t si = 0; si < sec.events.size(); ++si) {
              const auto& sn = sec.events[si];
              if (sn.category != codec::akao::Category::Note || sn.key < 0) continue;
              if (std::abs(sn.tick - ev.tick) <= 6) {
                const int dk = std::abs(sn.key - ev.key);
                if (dk >= 1 && dk <= 24) {
                  if (std::find(keys.begin(), keys.end(), sn.key) == keys.end()) keys.push_back(sn.key);
                  matchedSec.push_back({mt, si});
                }
              }
            }
          }
          if (keys.size() >= 2u) {
            std::sort(keys.begin(), keys.end());
            const int d1 = std::clamp(keys[1] - keys[0], 0, 15);
            const int d2 = keys.size() >= 3u ? std::clamp(keys[2] - keys[0], 0, 15) : 0;
            const std::uint8_t param = static_cast<std::uint8_t>((d1 << 4) | d2);
            ev.key = keys[0];
            codec::akao::Event arpOn;
            arpOn.offset = ev.offset;
            arpOn.tick = ev.tick;
            arpOn.category = codec::akao::Category::Control;
            arpOn.opcode = codec::akao::kArpeggioOpcode;
            arpOn.operandBytes = 1;
            arpOn.operand = param;
            arpOn.raw[0] = param;
            arpOn.mnemonic = "Arpeggio";
            rebuilt.push_back(arpOn);
            rebuilt.push_back(ev);
            codec::akao::Event arpOff = arpOn;
            arpOff.tick = ev.tick + std::max<std::int32_t>(1, ev.duration);
            arpOff.operand = 0;
            arpOff.raw[0] = 0;
            rebuilt.push_back(arpOff);
            for (const auto& p : matchedSec) dropEvents.insert(p);
            edits += 2;
            continue;
          }
        }
        rebuilt.push_back(ev);
      }
      primary.events = std::move(rebuilt);
      for (std::size_t mt : group.mergedTracks) {
        if (mt >= seq.tracks.size()) continue;
        std::vector<codec::akao::Event> filtered;
        for (std::size_t si = 0; si < seq.tracks[mt].events.size(); ++si) {
          if (dropEvents.count({mt, si}) == 0) filtered.push_back(seq.tracks[mt].events[si]);
          else ++edits;
        }
        seq.tracks[mt].events = std::move(filtered);
      }
    }
  }

  // 2. Multi-sample key-split switches & 3. Native SNES phase tremolo (0xB8/0xB9/0xBA).
  if (!baked.multiSampleSplits.empty() || !baked.snesPhaseTremoloHz.empty()) {
    for (std::size_t trackIdx = 0; trackIdx < seq.tracks.size(); ++trackIdx) {
      auto& track = seq.tracks[trackIdx];
      std::vector<codec::akao::Event> rebuilt;
      rebuilt.reserve(track.events.size() + 16u);
      std::size_t activeBaseRow = 0;
      std::size_t emittedRow = static_cast<std::size_t>(-1);
      bool tremoloOn = false;
      for (std::size_t evIdx = 0; evIdx < track.events.size(); ++evIdx) {
        const auto& ev = track.events[evIdx];
        if (ev.category == codec::akao::Category::Control && ev.opcode == 0xA1) {
          activeBaseRow = baked.bank.articulationForProgram(ev.operand);
          emittedRow = activeBaseRow;
          rebuilt.push_back(ev);
          const auto tIt = baked.snesPhaseTremoloHz.find(activeBaseRow);
          if (tIt != baked.snesPhaseTremoloHz.end()) {
            const std::uint8_t rateCode = closestTremoloRate(tIt->second);
            const auto dIt = baked.snesPhaseTremoloDepth.find(activeBaseRow);
            const double dFrac = (dIt != baked.snesPhaseTremoloDepth.end()) ? dIt->second : 0.35;
            const std::uint8_t depthByte = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(dFrac * 127.0)), 8, 127));
            codec::akao::Event tr;
            tr.offset = ev.offset;
            tr.tick = ev.tick;
            tr.category = codec::akao::Category::Control;
            tr.opcode = 0xB8;
            tr.operandBytes = 3;
            tr.raw = {0, rateCode, 0};
            tr.operand = rateCode;
            tr.mnemonic = "Tremolo";
            rebuilt.push_back(tr);
            codec::akao::Event td;
            td.offset = ev.offset;
            td.tick = ev.tick;
            td.category = codec::akao::Category::Control;
            td.opcode = 0xB9;
            td.operandBytes = 1;
            td.raw = {depthByte, 0, 0};
            td.operand = depthByte;
            td.mnemonic = "TremoloDepth";
            rebuilt.push_back(td);
            tremoloOn = true;
            edits += 2;
          } else if (tremoloOn) {
            codec::akao::Event off;
            off.offset = ev.offset;
            off.tick = ev.tick;
            off.category = codec::akao::Category::Control;
            off.opcode = 0xBA;
            off.operandBytes = 0;
            off.mnemonic = "TremoloOff";
            rebuilt.push_back(off);
            tremoloOn = false;
            ++edits;
          }
          continue;
        }
        if (ev.category == codec::akao::Category::Note && ev.key >= 0 && ev.key <= 127) {
          const auto spIt = baked.multiSampleSplits.find(activeBaseRow);
          if (spIt != baked.multiSampleSplits.end()) {
            int effectiveKey = ev.key;
            int peakSlideKey = ev.key;
            for (std::size_t nextIdx = evIdx + 1u; nextIdx < track.events.size(); ++nextIdx) {
              const auto& nextEv = track.events[nextIdx];
              if (nextEv.category == codec::akao::Category::Note ||
                  nextEv.category == codec::akao::Category::Rest) {
                break;
              }
              if (nextEv.category == codec::akao::Category::Control && nextEv.opcode == 0xA4) {
                const int delta = static_cast<int>(static_cast<std::int8_t>(nextEv.raw[1]));
                peakSlideKey = std::max(peakSlideKey, std::clamp(ev.key + delta, 0, 127));
              }
            }
            const std::int32_t noteEnd = ev.tick + std::max<std::int32_t>(1, ev.duration);
            for (const auto& slide : seq.sourcePitchSlides) {
              if (slide.track != trackIdx || !std::isfinite(slide.endPitch)) continue;
              if (slide.tick >= ev.tick && slide.tick <= noteEnd) {
                peakSlideKey = std::max(
                    peakSlideKey, std::clamp(static_cast<int>(std::lround(slide.endPitch)), 0, 127));
              }
            }
            if (peakSlideKey > ev.key && !spIt->second.empty()) {
              const int highArtIdx = spIt->second.back().articulation;
              const int highRootKey =
                  (highArtIdx >= 0 &&
                   static_cast<std::size_t>(highArtIdx) < baked.bank.articulations.size())
                      ? baked.bank.articulations[static_cast<std::size_t>(highArtIdx)].unityKey
                      : 107;
              if (ev.key >= highRootKey - 48) {
                effectiveKey = peakSlideKey;
              }
            }
            std::size_t targetRow = activeBaseRow;
            for (const auto& reg : spIt->second) {
              if (effectiveKey >= reg.keyLow && effectiveKey <= reg.keyHigh && reg.articulation >= 0) {
                targetRow = static_cast<std::size_t>(reg.articulation);
                break;
              }
            }
            if (targetRow != emittedRow) {
              rebuilt.push_back(makePc(ev.tick, ev.offset, programForRow(targetRow)));
              emittedRow = targetRow;
              ++edits;
            }
          }
        }
        rebuilt.push_back(ev);
      }
      track.events = std::move(rebuilt);
    }
  }
  return edits;
}

}  // namespace akseq::codec::genesis
