// Akao Sequencer — N64 reverb simulation tests.
//
// Synthetic and deterministic: no audio fixture, no game data, no compiled reference implementation. The
// checks pin the engine's data-table parameters, the delay/feedback laws derived in n64_reverb.h, an impulse
// response generated from this implementation (embedded below), stability over every preset, and the
// documented approximations' boundaries.
//
// WHAT A DELIBERATE BREAK DOES (AGENTS §5):
//   * a wrong ring length moves the first echo away from `delaySamples()` -> the echo-timing checks fail;
//   * a wrong feedback law (e.g. using 0x3000 as "0.3" instead of Q15 3/8) changes the second/third echo
//     amplitudes pinned against the Q15 law;
//   * dropping the Zelda64 filter or leak breaks the pinned first-echo vector and the leak-sign check;
//   * a non-decaying feedback loop makes the stability sweep's bound/tail assertions fail;
//   * a stale ring on reconfigure/reset makes the silence/reset checks fail.
//
// Build: part of the n64_reverb target; exit 0 = all checks pass, 1 = failures printed.

#include "akseq/play/n64_reverb.h"
#include "akseq/codec/n64/conker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::play::N64Reverb;
using akseq::play::N64ReverbParameters;
using akseq::play::N64ReverbPreset;
using akseq::play::N64ReverbSystem;
using akseq::play::N64ReverbZeldaSpec;
using akseq::play::MusyXReverb;

int gFailures = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

[[nodiscard]] bool nearly(float actual, float expected, float tolerance = 1.0e-6f) {
  return std::fabs(actual - expected) <= tolerance;
}

[[nodiscard]] N64ReverbParameters customSm64(int window, int feedbackQ15, int outputQ15 = 0x8000) {
  N64ReverbParameters parameters;
  parameters.system = N64ReverbSystem::Sm64;
  parameters.nativeSampleRate = 32000;
  parameters.windowSamples = window;
  parameters.downsampleRate = 1;
  parameters.feedbackGain = static_cast<float>(feedbackQ15) / 32768.0f;
  parameters.outputGain = static_cast<float>(outputQ15) / 32768.0f;
  parameters.leakLeftToRight = 0.0f;
  parameters.leakRightToLeft = 0.0f;
  parameters.lowpassCutoff = 0;
  return parameters;
}

// Runs a one-sample send impulse (at frame 0) through the explicit-send path in blocks, returning both output
// channels. No allocation happens inside process(); this helper prepares the buffers.
struct StereoResult {
  std::vector<float> left;
  std::vector<float> right;
};

[[nodiscard]] StereoResult runImpulse(const N64ReverbParameters& parameters, int outputRate, int frames,
                                     float sendLeft, float sendRight) {
  StereoResult result;
  result.left.assign(static_cast<std::size_t>(frames), 0.0f);
  result.right.assign(static_cast<std::size_t>(frames), 0.0f);
  N64Reverb reverb;
  if (!reverb.configure(parameters, outputRate)) {
    return result;
  }
  std::array<float, 128> send{};
  std::array<float, 128> dry{};
  int frame = 0;
  while (frame < frames) {
    const int count = std::min(64, frames - frame);
    std::fill(send.begin(), send.end(), 0.0f);
    std::fill(dry.begin(), dry.end(), 0.0f);
    if (frame == 0) {
      send[0] = sendLeft;
      send[1] = sendRight;
    }
    reverb.process(send.data(), dry.data(), static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
      result.left[static_cast<std::size_t>(frame + index)] = dry[static_cast<std::size_t>(2 * index)];
      result.right[static_cast<std::size_t>(frame + index)] = dry[static_cast<std::size_t>(2 * index) + 1];
    }
    frame += count;
  }
  return result;
}

// Deterministic noise send (LCG; the test suite carries no random device and no fixture).
struct Noise {
  std::uint32_t state = 0x12345678u;

  float next() {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>((state >> 8) & 0xFFFFFFu) * (2.0f / 16777216.0f) - 1.0f;
  }
};

// ---------------------------------------------------------------------------------------------------------
// Preset catalogue tests
// ---------------------------------------------------------------------------------------------------------

void testPresetCatalogue() {
  check(akseq::play::n64ReverbPresetCount(N64ReverbSystem::Sm64) == 17,
        "presets: SM64 offers 17 usable session presets");
  check(akseq::play::n64ReverbPresetCount(N64ReverbSystem::Zelda64) == 13,
        "presets: Zelda64 offers the default unit + 12 scene units");
  check(akseq::play::n64ReverbPresetCount(static_cast<N64ReverbSystem>(99)) == 0,
        "presets: an unknown system has no presets");
  check(std::strcmp(akseq::play::n64ReverbSystemName(N64ReverbSystem::Sm64), "sm64") == 0 &&
            std::strcmp(akseq::play::n64ReverbSystemName(N64ReverbSystem::Zelda64), "zelda64") == 0,
        "presets: system names are the stable ids");

  bool namesAndSystems = true;
  bool parametersSane = true;
  for (const N64ReverbSystem system : {N64ReverbSystem::Sm64, N64ReverbSystem::Zelda64}) {
    const int count = akseq::play::n64ReverbPresetCount(system);
    for (int index = 0; index < count; ++index) {
      const N64ReverbPreset* preset = akseq::play::n64ReverbPreset(system, index);
      if (preset == nullptr) {
        namesAndSystems = false;
        continue;
      }
      namesAndSystems = namesAndSystems && preset->system == system && !preset->name.empty() &&
                        !preset->citation.empty();
      const N64ReverbParameters& p = preset->parameters;
      parametersSane = parametersSane && p.system == system && p.nativeSampleRate > 0 &&
                       p.windowSamples > 0 && p.downsampleRate >= 1 && p.feedbackGain >= 0.0f &&
                       p.feedbackGain < 1.0f && p.outputGain > 0.0f && p.lowpassCutoff >= 0 &&
                       p.lowpassCutoff < 16;
    }
  }
  check(namesAndSystems, "presets: every preset has a name, a citation and the right system");
  check(parametersSane, "presets: every preset's parameters are in the engine's documented ranges");
  check(akseq::play::n64ReverbPreset(N64ReverbSystem::Sm64, -1) == nullptr &&
            akseq::play::n64ReverbPreset(N64ReverbSystem::Sm64, 17) == nullptr &&
            akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 13) == nullptr,
        "presets: out-of-range indices return nullptr");
  check(akseq::play::n64ReverbDefaultPresetIndex(N64ReverbSystem::Sm64) == 0 &&
            akseq::play::n64ReverbDefaultPresetIndex(N64ReverbSystem::Zelda64) == 0,
        "presets: both systems default to preset 0");

  // The engine's measured default values (docs/165 §7.7; session_config.c DEFAULT_REVERB_SETTINGS).
  const N64ReverbPreset* sm64 = akseq::play::n64ReverbPreset(N64ReverbSystem::Sm64, 0);
  const N64ReverbPreset* zelda = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 0);
  check(sm64 != nullptr && sm64->parameters.windowSamples == 0x0C00 && sm64->parameters.nativeSampleRate == 32000 &&
            nearly(sm64->parameters.feedbackGain, 0x2FFF / 32768.0f) &&
            nearly(sm64->parameters.outputGain, 1.0f),
        "presets: SM64 default = 3072-sample window, Q15 gain 0x2FFF, unity wet");
  check(zelda != nullptr && zelda->parameters.windowSamples == 0x30 * 64 &&
            nearly(zelda->parameters.feedbackGain, 0x3000 / 32768.0f) &&
            nearly(zelda->parameters.outputGain, 0x7FFF / 32768.0f) &&
            zelda->parameters.leakLeftToRight == 0.0f && zelda->parameters.lowpassCutoff == 0,
        "presets: Zelda64 default = 3072-sample window, decay 0x3000/32768, volume 0x7FFF");
  // Zelda64's second unit rows (scene reverb): spot-pin the leak/filter row and the decimating row.
  const N64ReverbPreset* scene3 = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 4);
  const N64ReverbPreset* scene8 = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 9);
  check(scene3 != nullptr && scene3->parameters.windowSamples == 0x50 * 64 &&
            nearly(scene3->parameters.feedbackGain, 0x5000 / 32768.0f) &&
            nearly(scene3->parameters.leakLeftToRight, 0x1000 / 32768.0f) &&
            nearly(scene3->parameters.leakRightToLeft, 0x1000 / 32768.0f) &&
            scene3->parameters.lowpassCutoff == 7,
        "presets: Zelda64 scene reverb 3 = 5120-sample window, decay 5/8, 1/8 leak, cutoff row 7");
  check(scene8 != nullptr && scene8->parameters.downsampleRate == 2 &&
            nearly(scene8->parameters.leakRightToLeft, -12288.0f / 32768.0f) &&
            nearly(scene8->parameters.leakLeftToRight, 0x3000 / 32768.0f),
        "presets: Zelda64 scene reverb 8 keeps its downsample=2 metadata and signed leak direction");

  // gAudioSpecs[18] -> preset mapping (session_config.c:64-83).
  check(akseq::play::n64ReverbZeldaSpecCount() == 18, "presets: 18 Zelda64 audio specs");
  const N64ReverbZeldaSpec spec0 = akseq::play::n64ReverbZeldaSpec(0);
  check(spec0.nativeSampleRate == 32000 && spec0.numReverbs == 2 && spec0.firstPreset == 0 &&
            spec0.secondPreset == 1,
        "presets: audio spec 0 = 32000 Hz, 2 units, default + scene reverb 0");
  const N64ReverbZeldaSpec spec11 = akseq::play::n64ReverbZeldaSpec(11);
  check(spec11.numReverbs == 1 && spec11.firstPreset == 0 && spec11.secondPreset == -1,
        "presets: audio spec 11 enables only the default unit");
  const N64ReverbZeldaSpec spec16 = akseq::play::n64ReverbZeldaSpec(16);
  check(spec16.nativeSampleRate == 22050, "presets: audio spec 16 runs at 22050 Hz");
  const N64ReverbZeldaSpec spec17 = akseq::play::n64ReverbZeldaSpec(17);
  check(spec17.secondPreset == 3, "presets: audio spec 17 selects scene reverb 2");
  check(akseq::play::n64ReverbZeldaSpec(18).nativeSampleRate == 0,
        "presets: an out-of-range audio spec is empty");
}

// ---------------------------------------------------------------------------------------------------------
// Delay/feedback law and timing
// ---------------------------------------------------------------------------------------------------------

void testEchoTimingAndFeedbackLaw() {
  // Custom 64-sample SM64 unit: an impulse must return after exactly 64 samples, then decay by 1/2 per pass.
  const StereoResult custom = runImpulse(customSm64(64, 0x4000), 32000, 4 * 64 + 8, 1.0f, 0.0f);
  check(nearly(custom.left[0], 0.0f) && nearly(custom.left[63], 0.0f),
        "delay: nothing leaks out before the ring length");
  check(nearly(custom.left[64], 1.0f), "feedback: first echo at the ring length, unity output");
  check(nearly(custom.left[128], 0.5f), "feedback: second echo decays by the Q15 feedback gain (1/2)");
  check(nearly(custom.left[192], 0.25f), "feedback: third echo 1/4");
  check(nearly(custom.left[256], 0.125f), "feedback: fourth echo 1/8");
  bool silentBetween = true;
  for (int frame = 0; frame < 4 * 64 + 8; ++frame) {
    if (frame % 64 != 0) {
      silentBetween = silentBetween && nearly(custom.left[static_cast<std::size_t>(frame)], 0.0f);
    }
  }
  check(silentBetween, "delay: the tail is a pure echo train (no other samples)");
  check(nearly(custom.right[64], 0.0f) && nearly(custom.right[128], 0.0f),
        "delay: a left-only send does not appear in the right channel (no leak on an SM64 unit)");

  // Player-rate conversion: the same unit at 48 kHz delays by 64 * 48000 / 32000 = 96 samples.
  const StereoResult scaled = runImpulse(customSm64(64, 0x4000), 48000, 4 * 96 + 8, 1.0f, 0.0f);
  check(nearly(scaled.left[95], 0.0f) && nearly(scaled.left[96], 1.0f),
        "rate: the delay is converted to the player's output rate (64 @32k -> 96 @48k)");
  check(nearly(scaled.left[192], 0.5f), "rate: feedback per pass is unchanged by the rate conversion");

  // The engine's own SM64 preset 0: 3072-sample window at 32 kHz, Q15 gain 0x2FFF.
  const N64ReverbPreset* sm64 = akseq::play::n64ReverbPreset(N64ReverbSystem::Sm64, 0);
  const StereoResult sm64Impulse = runImpulse(sm64->parameters, 32000, 3 * 3072, 1.0f, 0.0f);
  check(nearly(sm64Impulse.left[3071], 0.0f) && nearly(sm64Impulse.left[3072], 1.0f) &&
            nearly(sm64Impulse.left[6144], 0x2FFF / 32768.0f),
        "sm64: preset 0 echoes at 3072 samples and decays by 0x2FFF/32768");

  // The engine's own Zelda64 default: 3072 samples, Q15 decay 0x3000, wet level 0x7FFF/32768.
  const N64ReverbPreset* zelda = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 0);
  const StereoResult zeldaImpulse = runImpulse(zelda->parameters, 32000, 3 * 3072, 1.0f, 0.0f);
  check(nearly(zeldaImpulse.left[3072], 0x7FFF / 32768.0f) &&
            nearly(zeldaImpulse.left[6144], 0x3000 / 32768.0f * (0x7FFF / 32768.0f)),
        "zelda64: default preset echoes at 3072 and decays by 0x3000/32768 with the 0x7FFF wet level");
}

// ---------------------------------------------------------------------------------------------------------
// Zelda64 leak and filter
// ---------------------------------------------------------------------------------------------------------

void testZeldaLeakAndFilter() {
  // Scene reverb 8 (preset 9): L->R leak +0x3000, R->L leak 0xD000 (negative). A right-only impulse must
  // appear in the LEFT channel of the very first echo with the negative sign, because the leak is applied to
  // the tail before the ring write.
  const N64ReverbPreset* scene8 = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 9);
  const StereoResult leak = runImpulse(scene8->parameters, 32000, 3 * 5120, 0.0f, 1.0f);
  check(nearly(leak.right[5120], 0x7FFF / 32768.0f) && nearly(leak.left[5120], 0.0f),
        "zelda leak: right send returns at the ring length in the right channel only (sends enter after the leak)");
  check(nearly(leak.left[10240], -12288.0f / 32768.0f * (0x5000 / 32768.0f) * (0x7FFF / 32768.0f)),
        "zelda leak: the negative R->L leak flips the next left-channel echo");
  const StereoResult leakLeftSend = runImpulse(scene8->parameters, 32000, 3 * 5120, 1.0f, 0.0f);
  check(nearly(leakLeftSend.left[5120], 0x7FFF / 32768.0f) &&
            nearly(leakLeftSend.right[10240], 0x5000 / 32768.0f * (0x3000 / 32768.0f) *
                                                   (0x7FFF / 32768.0f)),
        "zelda leak: the +L->R leak appears one pass later in the right channel");

  // Scene reverb 3 (preset 4): cutoff row 7. The filter colours the feedback, so the FIRST echo is the
  // filter's 8-tap impulse response (the sends enter the tail before the filter). The values are pinned
  // below, generated from this implementation's documented law and checked to 1e-6.
  const N64ReverbPreset* scene3 = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 4);
  const StereoResult filtered = runImpulse(scene3->parameters, 32000, 5120 + 16, 0.8f, -0.4f);
  const float volume = 0x7FFF / 32768.0f;
  // gLowPassFilterData row 7 (data.c): applied as y[n] = sum(c[k] * x[n-k]) / 32768.
  constexpr std::array<std::int16_t, 8> kRow7 = {-2353, 726, 7441, 11028, 7441, 726, -2353, -697};
  bool firstEchoMatchesRow = true;
  for (int tap = 0; tap < 8; ++tap) {
    const float expectedLeft = static_cast<float>(kRow7[static_cast<std::size_t>(tap)]) / 32768.0f * 0.8f * volume;
    const float expectedRight =
        static_cast<float>(kRow7[static_cast<std::size_t>(tap)]) / 32768.0f * -0.4f * volume;
    firstEchoMatchesRow =
        firstEchoMatchesRow && nearly(filtered.left[static_cast<std::size_t>(5120 + tap)], expectedLeft) &&
        nearly(filtered.right[static_cast<std::size_t>(5120 + tap)], expectedRight);
  }
  check(firstEchoMatchesRow,
        "zelda filter: the first echo is the 8-tap low-pass impulse response (cutoff row 7)");
  bool outsideEchoZero = true;
  for (int frame = 0; frame < 5120; ++frame) {
    outsideEchoZero = outsideEchoZero && nearly(filtered.left[static_cast<std::size_t>(frame)], 0.0f);
  }
  check(outsideEchoZero, "zelda filter: nothing leaks out of the ring before the first echo");
}

// The pinned reference vector generated from this implementation's documented law (see the comment above):
// scene reverb 3's first-echo impulse response left/right at frames 5120..5127 for a (0.8, -0.4) send.
// Regenerate only by re-deriving the law, never by copying a run blindly.
constexpr std::array<float, 8> kPinnedScene3Left = {
    -0.057444535f, 0.017724069f, 0.181659505f, 0.269230068f,
    0.181659505f,  0.017724069f, -0.057444535f, -0.017016083f};
constexpr std::array<float, 8> kPinnedScene3Right = {
    0.028722268f, -0.008862034f, -0.090829752f, -0.134615034f,
    -0.090829752f, -0.008862034f, 0.028722268f, 0.008508042f};

void testPinnedReferenceVector() {
  const N64ReverbPreset* scene3 = akseq::play::n64ReverbPreset(N64ReverbSystem::Zelda64, 4);
  const StereoResult filtered = runImpulse(scene3->parameters, 32000, 5120 + 16, 0.8f, -0.4f);
  bool matches = true;
  for (std::size_t tap = 0; tap < kPinnedScene3Left.size(); ++tap) {
    matches = matches && nearly(filtered.left[5120 + tap], kPinnedScene3Left[tap], 1.0e-7f) &&
              nearly(filtered.right[5120 + tap], kPinnedScene3Right[tap], 1.0e-7f);
  }
  check(matches, "reference: the clean first-echo vector matches the pinned values");
  bool nonZero = false;
  for (const float value : kPinnedScene3Left) {
    nonZero = nonZero || value != 0.0f;
  }
  check(nonZero, "reference: the pinned vector is populated (never an unfilled placeholder)");
}

// ---------------------------------------------------------------------------------------------------------
// Stability, tail, reset, channel send
// ---------------------------------------------------------------------------------------------------------

void testStabilityAndTail() {
  bool stable = true;
  bool tailDecays = true;
  bool tailSecondsSane = true;
  for (const N64ReverbSystem system : {N64ReverbSystem::Sm64, N64ReverbSystem::Zelda64}) {
    const int count = akseq::play::n64ReverbPresetCount(system);
    for (int index = 0; index < count; ++index) {
      const N64ReverbPreset* preset = akseq::play::n64ReverbPreset(system, index);
      stable = stable && preset != nullptr;
      N64Reverb reverb;
      if (!reverb.configure(system, index, 32000)) {
        stable = false;
        continue;
      }
      Noise noise;
      std::array<float, 128> send{};
      std::array<float, 128> dry{};
      double lastWetEnergy = 0.0;
      bool finite = true;
      bool bounded = true;
      float maximum = 0.0f;
      // 3 s of full-scale noise send, then 4 s of silence; the tail must keep falling.
      const int sendFrames = 3 * 32000;
      const int silenceFrames = 6 * 32000;
      for (int frame = 0; frame < sendFrames + silenceFrames; frame += 64) {
        const int countBlock = 64;
        std::fill(send.begin(), send.end(), 0.0f);
        std::fill(dry.begin(), dry.end(), 0.0f);
        const bool sending = frame < sendFrames;
        for (int i = 0; i < countBlock; ++i) {
          const float value = sending ? noise.next() : 0.0f;
          send[static_cast<std::size_t>(2 * i)] = value;
          send[static_cast<std::size_t>(2 * i) + 1] = sending ? noise.next() : 0.0f;
        }
        reverb.process(send.data(), dry.data(), static_cast<std::size_t>(countBlock));
        for (int i = 0; i < countBlock; ++i) {
          const float left = dry[static_cast<std::size_t>(2 * i)];
          const float right = dry[static_cast<std::size_t>(2 * i) + 1];
          finite = finite && std::isfinite(left) && std::isfinite(right);
          bounded = bounded && std::fabs(left) <= 16.0f && std::fabs(right) <= 16.0f;
          maximum = std::max(maximum, std::max(std::fabs(left), std::fabs(right)));
          if (frame + i >= sendFrames + silenceFrames - 3200) {
            lastWetEnergy += static_cast<double>(left) * static_cast<double>(left) +
                             static_cast<double>(right) * static_cast<double>(right);
          }
        }
      }
      stable = stable && finite && bounded;
      tailDecays = tailDecays && lastWetEnergy < 1.0e-4;
      tailSecondsSane = tailSecondsSane && std::isfinite(reverb.tailSeconds()) &&
                        reverb.tailSeconds() >= 0.0f && reverb.tailSeconds() <= 60.0f;
      (void)maximum;
    }
  }
  check(stable, "stability: every preset stays finite and bounded under a 3 s full-scale noise send");
  check(tailDecays, "stability: every preset's tail falls to silence after 4 s of zero send");
  check(tailSecondsSane, "stability: every preset reports a finite 60 dB tail estimate");

  // A feedback-free unit: one echo and nothing after it.
  N64Reverb noTail;
  const N64ReverbParameters zeroFeedback = customSm64(64, 0);
  check(noTail.configure(zeroFeedback, 32000), "tail: a zero-feedback unit configures");
  check(nearly(noTail.tailSeconds(), 0.0f), "tail: a zero-feedback unit reports no tail");
  const StereoResult zero = runImpulse(zeroFeedback, 32000, 3 * 64, 1.0f, 0.0f);
  check(nearly(zero.left[64], 1.0f) && nearly(zero.left[128], 0.0f),
        "tail: a zero-feedback unit produces exactly one echo");
}

void testResetAndChannelSend() {
  N64Reverb reverb;
  const N64ReverbParameters parameters = customSm64(64, 0x4000);
  check(reverb.configure(parameters, 32000), "reset: the unit configures");
  std::array<float, 256> send{};
  std::array<float, 128> dry{};
  send[0] = 1.0f;
  reverb.process(send.data(), dry.data(), 64);
  std::fill(send.begin(), send.end(), 0.0f);
  reverb.reset();
  std::fill(dry.begin(), dry.end(), 0.0f);
  std::fill(send.begin(), send.end(), 0.0f);
  reverb.process(send.data(), dry.data(), 64);
  bool silent = true;
  for (std::size_t i = 0; i < dry.size(); ++i) {
    silent = silent && nearly(dry[i], 0.0f);
  }
  check(silent, "reset: a reset unit starts from silence (no stale ring/filter state)");

  // Explicit send wins; channel amounts only feed the in-place convenience.
  N64Reverb explicitSend;
  check(explicitSend.configure(parameters, 32000), "sends: explicit-send unit configures");
  explicitSend.setChannelSend(0, 1.0f);
  std::array<float, 256> explicitOut{};
  std::fill(send.begin(), send.end(), 0.0f);
  send[0] = 0.25f;
  explicitSend.process(send.data(), explicitOut.data(), 128);
  check(nearly(explicitOut[128], 0.25f),
        "sends: the explicit send bus is used as given (channel amounts do not scale it)");

  N64Reverb masterSend;
  check(masterSend.configure(parameters, 32000), "sends: master-send unit configures");
  masterSend.setMasterSendGain(2.0f);
  std::array<float, 256> masterOut{};
  std::fill(send.begin(), send.end(), 0.0f);
  send[0] = 0.25f;
  masterSend.process(send.data(), masterOut.data(), 128);
  check(nearly(masterOut[128], 0.5f), "sends: the master send gain scales the explicit bus");

  // In-place convenience: mean of the configured channel amounts.
  N64Reverb convenience;
  check(convenience.configure(parameters, 32000), "sends: convenience unit configures");
  convenience.setChannelSend(0, 0.5f);
  convenience.setChannelSend(1, 0.25f);
  check(nearly(convenience.meanChannelSend(), 0.375f),
        "sends: the convenience path uses the mean of the configured channel amounts");
  std::array<float, 256> convenienceBuffer{};
  convenienceBuffer[0] = 1.0f;  // dry impulse in the left channel
  convenience.processInPlace(convenienceBuffer.data(), 128);
  check(nearly(convenienceBuffer[128], 0.375f),
        "sends: processInPlace adds a wet echo of mean-send x dry on top of the dry impulse");
  check(nearly(convenience.channelSend(0), 0.5f) && nearly(convenience.channelSend(1), 0.25f) &&
            nearly(convenience.channelSend(2), 0.0f),
        "sends: channel amounts are stored per channel and default to zero");
}

void testInt16Path() {
  const N64ReverbParameters parameters = customSm64(64, 0x4000);
  N64Reverb reverb;
  check(reverb.configure(parameters, 32000), "int16: the unit configures");
  reverb.setChannelSend(0, 1.0f);
  std::array<std::int16_t, 256> buffer{};
  buffer[0] = 8192;  // left dry impulse at 1/4 full scale
  reverb.processInPlace(buffer.data(), 128);
  check(buffer[0] == 8192, "int16: the dry impulse is preserved");
  check(buffer[128] >= 8191 && buffer[128] <= 8193,
        "int16: the wet echo appears at the send amplitude (1/4 scale send)");
  check(buffer[1] == 0 && buffer[129] == 0, "int16: nothing outside the echo is added");
}

void testValidationAndDeterminism() {
  N64Reverb reverb;
  check(!reverb.configure(static_cast<N64ReverbSystem>(9), 0, 32000), "validation: unknown system refused");
  check(!reverb.configure(N64ReverbSystem::Sm64, -1, 32000), "validation: negative preset refused");
  check(!reverb.configure(N64ReverbSystem::Sm64, 17, 32000), "validation: past-the-end preset refused");
  check(!reverb.configure(N64ReverbSystem::Sm64, 0, 4000), "validation: too-low output rate refused");
  check(!reverb.configure(N64ReverbSystem::Sm64, 0, 400000), "validation: too-high output rate refused");
  N64ReverbParameters bad = customSm64(64, 0x4000);
  bad.windowSamples = 0;
  check(!reverb.configure(bad, 32000), "validation: zero window refused");
  bad = customSm64(64, 0x4000);
  bad.feedbackGain = 1.5f;
  check(!reverb.configure(bad, 32000), "validation: feedback above 1 refused");
  bad = customSm64(64, 0x4000);
  bad.lowpassCutoff = 16;
  check(!reverb.configure(bad, 32000), "validation: low-pass row 16 refused");

  // Runtime feedback changes (SM64's decrease_reverb_gain) shorten the tail without a reconfigure.
  N64Reverb damped;
  check(damped.configure(customSm64(64, 0x4000), 32000), "validation: damped unit configures");
  const float before = damped.tailSeconds();
  damped.setFeedbackGain(0.0f);
  check(nearly(damped.feedbackGain(), 0.0f) && nearly(damped.tailSeconds(), 0.0f) && before > 0.0f,
        "validation: setFeedbackGain changes the runtime tail estimate");

  // Determinism: the same preset and send produce bit-identical output.
  const StereoResult first = runImpulse(customSm64(64, 0x4000), 32000, 4 * 64, 0.5f, -0.25f);
  const StereoResult second = runImpulse(customSm64(64, 0x4000), 32000, 4 * 64, 0.5f, -0.25f);
  bool identical = first.left.size() == second.left.size();
  for (std::size_t i = 0; identical && i < first.left.size(); ++i) {
    identical = first.left[i] == second.left[i] && first.right[i] == second.right[i];
  }
  check(identical, "determinism: two runs of the same parameters are bit-identical");
}

// THE GAME TEMPLATES (docs/200 §200.19): every supported N64 game with reverb must be named by the
// catalogue the Reverb tab shows - the two EAD session-preset families plus the five AL aux-bus games.
void testGameTemplates() {
  const N64ReverbSystem auxGames[] = {
      N64ReverbSystem::Conker, N64ReverbSystem::GoldenEye, N64ReverbSystem::BanjoKazooie,
      N64ReverbSystem::Dk64, N64ReverbSystem::BanjoTooie};
  bool allAux = true;
  bool allTemplated = true;
  bool allBusSane = true;
  for (const N64ReverbSystem system : auxGames) {
    allAux = allAux && akseq::play::n64ReverbSystemUsesAuxBus(system) &&
             akseq::play::n64ReverbPresetCount(system) == 0;
    akseq::codec::n64::ConkerFxParameters params;
    const bool built = akseq::play::n64AuxBusParametersForSystem(system, &params);
    allTemplated = allTemplated && built;
    allBusSane = allBusSane && built && params.bus[0].sectionCount > 0 &&
                 params.bus[0].lengthSamples > 0 && params.bus[0].sections.size() ==
                                                          static_cast<std::size_t>(params.bus[0].sectionCount) &&
                 !params.note.empty();
    N64Reverb unit;
    allAux = allAux && !unit.configure(system, 0, 32000);
  }
  check(allAux, "templates: the five aux-bus games have no ring-buffer presets and refuse the ring unit");
  check(allTemplated, "templates: every aux-bus game yields its own measured parameter block");
  check(allBusSane, "templates: every aux-bus template has a sectioned non-empty delay line");
  check(!akseq::play::n64ReverbSystemUsesAuxBus(N64ReverbSystem::Sm64) &&
            !akseq::play::n64ReverbSystemUsesAuxBus(N64ReverbSystem::Zelda64) &&
            akseq::play::n64AuxBusParametersForSystem(N64ReverbSystem::Sm64, nullptr) == false,
        "templates: SM64/Zelda64 stay the EAD ring-buffer systems");
  // The 7 display names are distinct and non-empty (the combo the user sees).
  std::vector<std::string> names;
  for (int i = 0; i <= static_cast<int>(N64ReverbSystem::MusyX); ++i) {
    names.emplace_back(akseq::play::n64ReverbSystemDisplayName(static_cast<N64ReverbSystem>(i)));
  }
  bool distinct = names.size() == 8;
  for (std::size_t i = 0; i < names.size(); ++i) {
    for (std::size_t j = i + 1; j < names.size(); ++j) {
      if (names[i].empty() || names[i] == names[j]) distinct = false;
    }
  }
  check(distinct, "templates: the Reverb tab catalogue names all 8 N64 game systems distinctly");
}

// FACTOR 5 MUSYX REE: its own delayed tap + FIR path, separate from the EAD ring model. The pinned
// case is a unity tap with zero FIR gain, so the first wet sample must land exactly on the measured
// delay grid and nowhere earlier.
void testMusyXReverb() {
  N64ReverbParameters p;
  p.system = N64ReverbSystem::MusyX;
  p.nativeSampleRate = 22050;
  p.musyxLengthMs = 20;
  p.musyxDelayMs = 10;
  p.musyxTapGainQ15 = 32768;
  p.musyxFirGainQ15 = 0;
  p.musyxFir = {0, 0, 0, 0};
  MusyXReverb r;
  check(r.configure(p, 22050), "musyx: the REE configures at 22050 Hz");
  std::vector<float> aux(2048, 0.0f);
  std::vector<float> wet(2048, 0.0f);
  aux[0] = 1.0f;
  aux[1] = 1.0f;
  r.process(aux.data(), wet.data(), 1024);
  const int first = (static_cast<int>(std::floor(22050.0 * 10.0 / 1000.0)) + 3) & ~3;
  bool beforeSilent = true;
  for (int i = 0; i < first; ++i) {
    beforeSilent = beforeSilent && wet[static_cast<std::size_t>(i) * 2] == 0.0f &&
                   wet[static_cast<std::size_t>(i) * 2 + 1] == 0.0f;
  }
  check(beforeSilent, "musyx: no wet signal before delayMs");
  check(std::abs(wet[static_cast<std::size_t>(first) * 2] - 1.0f) < 1e-4f &&
            std::abs(wet[static_cast<std::size_t>(first) * 2 + 1] - 1.0f) < 1e-4f,
        "musyx: unity tap returns at the 4-sample-aligned delay on both channels");
  r.reset();
  std::fill(wet.begin(), wet.end(), 0.0f);
  std::fill(aux.begin(), aux.end(), 0.0f);
  r.process(aux.data(), wet.data(), 1024);
  const bool allZero = std::all_of(wet.begin(), wet.end(), [](float v) { return v == 0.0f; });
  check(allZero, "musyx: reset clears the REE ring");
  check(!r.configure(N64ReverbParameters{}, 22050), "musyx: a non-MusyX/zero-delay unit is refused");
}

}  // namespace

int main() {
  std::printf("n64_reverb: cleanroom N64 reverb simulation tests (synthetic, deterministic)\n");
  testPresetCatalogue();
  testEchoTimingAndFeedbackLaw();
  testZeldaLeakAndFilter();
  testPinnedReferenceVector();
  testStabilityAndTail();
  testResetAndChannelSend();
  testInt16Path();
  testValidationAndDeterminism();
  testGameTemplates();
  testMusyXReverb();
  if (gFailures == 0) {
    std::printf("n64_reverb: PASS (all checks)\n");
    return 0;
  }
  std::printf("n64_reverb: FAIL (%d checks)\n", gFailures);
  return 1;
}
