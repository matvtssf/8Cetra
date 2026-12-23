// Akao Sequencer — N64 reverb simulation implementation. The model, its references and its approximations
// are documented in n64_reverb.h; this file holds the preset/parameter tables (decompiled data, cited) and
// the sample loop.

#include "akseq/play/n64_reverb.h"

#include "akseq/codec/n64/banjo.h"
#include "akseq/codec/n64/banjo_tooie.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/dk64.h"
#include "akseq/codec/n64/goldeneye.h"

#include <algorithm>
#include <cmath>

namespace akseq::play {
namespace {

// ---------------------------------------------------------------------------------------------------------
// Parameter tables
// ---------------------------------------------------------------------------------------------------------

constexpr float kQ15 = 1.0f / 32768.0f;

// The engine's low-pass coefficient rows: `gLowPassFilterData` in
// oot/src/audio/internal/data.c (16 rows of 8 Q15 taps, row 0 = identity/delta). Zelda64 presets select a
// row with `lowPassFilterCutoffLeft/Right`; the coefficients are applied as one 8-tap FIR (group delay 3).
constexpr std::int16_t kLowPassRows[16][8] = {
    {0, 0, 0, 32767, 0, 0, 0, 0},
    {3854, 4188, 4398, 4469, 4398, 4188, 3854, 3416},
    {3415, 4314, 4915, 5126, 4915, 4314, 3415, 2351},
    {2636, 4433, 5762, 6252, 5762, 4433, 2636, 849},
    {1334, 4196, 6646, 7609, 6646, 4196, 1334, -802},
    {-265, 3421, 7292, 8944, 7292, 3421, -265, -1863},
    {-1558, 2065, 7146, 9546, 7146, 2065, -1558, -1682},
    {-2353, 726, 7441, 11028, 7441, 726, -2353, -697},
    {-2252, -693, 7121, 11962, 7121, -693, -2252, 668},
    {-1373, -1819, 6299, 12298, 6299, -1819, -1373, 1484},
    {-213, -2740, 5843, 13680, 5843, -2740, -213, 1494},
    {980, -3081, 4883, 14286, 4883, -3081, 980, 590},
    {1769, -2973, 3866, 14981, 3866, -2973, 1769, -568},
    {2023, -2554, 2911, 16397, 2911, -2554, 2023, -1391},
    {1766, -1918, 2016, 19800, 2016, -1918, 1766, -1564},
    {841, -853, 863, 26829, 863, -853, 841, -820},
};

[[nodiscard]] N64ReverbParameters makeParameters(N64ReverbSystem system, int nativeRate, int windowSamples,
                                                 int downsampleRate, int feedbackQ15, int outputQ15,
                                                 int leakRightToLeftQ15, int leakLeftToRightQ15,
                                                 int lowpassCutoff) {
  N64ReverbParameters parameters;
  parameters.system = system;
  parameters.nativeSampleRate = nativeRate;
  parameters.windowSamples = windowSamples;
  parameters.downsampleRate = downsampleRate;
  parameters.feedbackGain = static_cast<float>(feedbackQ15) * kQ15;
  parameters.outputGain = static_cast<float>(outputQ15) * kQ15;
  parameters.leakRightToLeft = static_cast<float>(static_cast<std::int16_t>(leakRightToLeftQ15)) * kQ15;
  parameters.leakLeftToRight = static_cast<float>(static_cast<std::int16_t>(leakLeftToRightQ15)) * kQ15;
  parameters.lowpassCutoff = lowpassCutoff;
  return parameters;
}

[[nodiscard]] N64ReverbPreset makePreset(N64ReverbSystem system, std::string name, std::string citation,
                                         N64ReverbParameters parameters) {
  N64ReverbPreset preset;
  preset.system = system;
  preset.name = std::move(name);
  preset.citation = std::move(citation);
  preset.parameters = parameters;
  return preset;
}

// SM64: gAudioSessionPresets (US layout), sm64/src/audio/data.c. Each row is
// {frequency, maxNotes, reverbDownsampleRate, reverbWindowSize, reverbGain, volume, ...}. The engine runs
// one reverb unit; gain is the Q15 per-pass tail gain applied as `aMix(0x8000 + reverbGain)` on the wet bus
// (synthesis.c:536-537/558), the window is the ring length at that frequency, and the wet tap is added at
// unity (aDMEMMove WET→LEFT). The zero sentinel row (index 17 in the C array) is not offered.
[[nodiscard]] std::vector<N64ReverbPreset> makeSm64Presets() {
  struct Row {
    int rate;
    int window;
    int gainQ15;
  };
  // US `VERSION_US` rows: data.c:63-70 (eight 32000 Hz rows) then data.c:72-80 (nine common rows).
  constexpr Row kRows[] = {
      {32000, 0x0C00, 0x2FFF}, {32000, 0x0A00, 0x47FF}, {32000, 0x1000, 0x2FFF},
      {32000, 0x0E00, 0x3FFF}, {32000, 0x0C00, 0x4FFF}, {32000, 0x0C00, 0x2FFF},
      {32000, 0x0A00, 0x47FF}, {32000, 0x0800, 0x37FF}, {27000, 0x0800, 0x2FFF},
      {27000, 0x0800, 0x3FFF}, {27000, 0x1000, 0x2FFF}, {27000, 0x1000, 0x3FFF},
      {27000, 0x0C00, 0x4FFF}, {32000, 0x0800, 0x2FFF}, {32000, 0x0800, 0x2FFF},
      {32000, 0x0800, 0x2FFF}, {32000, 0x0800, 0x2FFF},
  };
  std::vector<N64ReverbPreset> presets;
  presets.reserve(sizeof(kRows) / sizeof(kRows[0]));
  for (std::size_t index = 0; index < sizeof(kRows) / sizeof(kRows[0]); ++index) {
    const Row& row = kRows[index];
    presets.push_back(makePreset(
        N64ReverbSystem::Sm64, "SM64 session preset " + std::to_string(index),
        "sm64/src/audio/data.c gAudioSessionPresets (US), synthesis.c:505-577",
        makeParameters(N64ReverbSystem::Sm64, row.rate, row.window, 1, row.gainQ15, 0x8000, 0, 0, 0)));
  }
  return presets;
}

// Zelda64: sReverbSettings in oot/src/audio/game/session_config.c. Every row carries the shared default
// first unit (`DEFAULT_REVERB_SETTINGS`: window 0x30*64, decay 0x3000, volume 0x7FFF) plus a scene-specific
// second unit. The 8-tap filter row is `lowPassFilterCutoffLeft/Right`; the cross-feed values are signed
// 16-bit Q15 (row 8's 0xD000 is a *negative* R→L leak). Row 11 has no second unit (only the default), and
// rows 3/12 are present in the engine data but no `gAudioSpecs` row selects them (kept for completeness).
[[nodiscard]] std::vector<N64ReverbPreset> makeZeldaPresets() {
  struct Row {
    int downsampleRate;
    int window64;  // windowSize field; the ring length is *64
    int decayQ15;
    int leakRightToLeftQ15;
    int leakLeftToRightQ15;
    int lowpassCutoff;
  };
  // sReverbSettings[0..12] second units (session_config.c:10-62); index 11 is absent.
  constexpr struct {
    int sourceRow;
    Row row;
  } kSceneRows[] = {
      {0, {1, 0x20, 0x0800, 0x0000, 0x0000, 0}},
      {1, {1, 0x30, 0x1800, 0x0000, 0x0000, 0}},
      {2, {1, 0x38, 0x2800, 0x0000, 0x0000, 0}},
      {3, {1, 0x50, 0x5000, 0x1000, 0x1000, 7}},
      {4, {1, 0x40, 0x5000, 0x1800, 0x1800, 7}},
      {5, {1, 0x40, 0x5C00, 0x2000, 0x2000, 4}},
      {6, {1, 0x30, 0x6000, 0x1000, 0x1000, 10}},
      {7, {1, 0x30, 0x6800, 0x1400, 0x1400, 6}},
      {8, {2, 0x50, 0x5000, 0xD000, 0x3000, 0}},
      {9, {1, 0x20, 0x0000, 0x0000, 0x0000, 0}},
      {10, {1, 0x30, 0x1800, 0x0000, 0x0000, 11}},
      {12, {1, 0x40, 0x5000, 0x0000, 0x0000, 0}},
  };
  std::vector<N64ReverbPreset> presets;
  presets.reserve(1 + sizeof(kSceneRows) / sizeof(kSceneRows[0]));
  presets.push_back(makePreset(
      N64ReverbSystem::Zelda64, "Zelda64 default reverb",
      "oot/src/audio/game/session_config.c DEFAULT_REVERB_SETTINGS + synthesis.c:652-780",
      makeParameters(N64ReverbSystem::Zelda64, 32000, 0x30 * 64, 1, 0x3000, 0x7FFF, 0, 0, 0)));
  for (const auto& scene : kSceneRows) {
    const Row& row = scene.row;
    presets.push_back(makePreset(
        N64ReverbSystem::Zelda64, "Zelda64 scene reverb " + std::to_string(scene.sourceRow),
        "oot/src/audio/game/session_config.c sReverbSettings[" + std::to_string(scene.sourceRow) +
            "] unit 1",
        makeParameters(N64ReverbSystem::Zelda64, 32000, row.window64 * 64, row.downsampleRate, row.decayQ15,
                       0x7FFF, row.leakRightToLeftQ15, row.leakLeftToRightQ15, row.lowpassCutoff)));
  }
  return presets;
}

[[nodiscard]] const std::vector<N64ReverbPreset>& presetsFor(N64ReverbSystem system) {
  static const std::vector<N64ReverbPreset> sm64 = makeSm64Presets();
  static const std::vector<N64ReverbPreset> zelda = makeZeldaPresets();
  static const std::vector<N64ReverbPreset> none;
  if (system == N64ReverbSystem::Sm64) return sm64;
  if (system == N64ReverbSystem::Zelda64) return zelda;
  return none;
}

// gAudioSpecs[18] (session_config.c:64-83): native output rate, numReverbs, and the sReverbSettings row the
// spec points at. Preset 0 is always the shared default first unit; the second preset is that row's second
// unit if the spec enables two reverbs, otherwise -1.
[[nodiscard]] N64ReverbZeldaSpec zeldaSpec(std::size_t index) {
  struct Spec {
    int rate;
    int numReverbs;
    int settingsRow;
  };
  constexpr Spec kSpecs[] = {
      {32000, 2, 0},  {32000, 2, 1},  {32000, 2, 2},  {32000, 2, 4},  {32000, 2, 5},
      {32000, 2, 6},  {32000, 2, 7},  {32000, 2, 8},  {32000, 2, 9},  {32000, 2, 8},
      {32000, 2, 10}, {32000, 1, 11}, {32000, 1, 11}, {32000, 2, 0},  {32000, 2, 8},
      {32000, 2, 0},  {22050, 2, 0},  {32000, 2, 2},
  };
  // Maps an sReverbSettings row to the flat preset list built by makeZeldaPresets().
  constexpr int kRowToPreset[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, -1, 12};
  N64ReverbZeldaSpec result;
  if (index >= sizeof(kSpecs) / sizeof(kSpecs[0])) {
    return result;
  }
  const Spec& spec = kSpecs[index];
  result.nativeSampleRate = spec.rate;
  result.numReverbs = spec.numReverbs;
  result.firstPreset = 0;
  if (spec.numReverbs >= 2 && spec.settingsRow >= 0 &&
      spec.settingsRow < static_cast<int>(sizeof(kRowToPreset) / sizeof(kRowToPreset[0]))) {
    result.secondPreset = kRowToPreset[spec.settingsRow];
  }
  return result;
}

constexpr float kRingClamp = 1.0f;    // the engine's ring stores saturating s16 samples
constexpr float kOutputGuard = 16.0f;  // a float safety guard, not an engine limit
constexpr float kMinFeedback = 0.0f;
constexpr float kMaxFeedback = 0.999f;
constexpr int kMinRate = 8000;
constexpr int kMaxRate = 192000;
constexpr int kMaxWindowSamples = 1 << 20;

[[nodiscard]] bool isKnownSystem(N64ReverbSystem system) noexcept {
  switch (system) {
    case N64ReverbSystem::Sm64:
    case N64ReverbSystem::Zelda64:
    case N64ReverbSystem::Conker:
    case N64ReverbSystem::GoldenEye:
    case N64ReverbSystem::BanjoKazooie:
    case N64ReverbSystem::Dk64:
    case N64ReverbSystem::BanjoTooie:
    case N64ReverbSystem::MusyX:
      return true;
  }
  return false;
}

}  // namespace

const char* n64ReverbSystemName(N64ReverbSystem system) noexcept {
  switch (system) {
    case N64ReverbSystem::Sm64: return "sm64";
    case N64ReverbSystem::Zelda64: return "zelda64";
    case N64ReverbSystem::Conker: return "conker";
    case N64ReverbSystem::GoldenEye: return "goldeneye";
    case N64ReverbSystem::BanjoKazooie: return "banjo-kazooie";
    case N64ReverbSystem::Dk64: return "dk64";
    case N64ReverbSystem::BanjoTooie: return "banjo-tooie";
    case N64ReverbSystem::MusyX: return "musyx";
  }
  return "unknown";
}

bool n64ReverbSystemUsesAuxBus(N64ReverbSystem system) noexcept {
  switch (system) {
    case N64ReverbSystem::Conker:
    case N64ReverbSystem::GoldenEye:
    case N64ReverbSystem::BanjoKazooie:
    case N64ReverbSystem::Dk64:
    case N64ReverbSystem::BanjoTooie:
      return true;
    default:
      return false;
  }
}

const char* n64ReverbSystemDisplayName(N64ReverbSystem system) noexcept {
  switch (system) {
    case N64ReverbSystem::Sm64: return "SM64";
    case N64ReverbSystem::Zelda64: return "Zelda64 (OoT/MM)";
    case N64ReverbSystem::Conker: return "Conker's Bad Fur Day";
    case N64ReverbSystem::GoldenEye: return "GoldenEye 007";
    case N64ReverbSystem::BanjoKazooie: return "Banjo-Kazooie";
    case N64ReverbSystem::Dk64: return "Donkey Kong 64";
    case N64ReverbSystem::BanjoTooie: return "Banjo-Tooie";
    case N64ReverbSystem::MusyX: return "Factor 5 MusyX REE";
  }
  return "Unknown";
}

bool n64AuxBusParametersForSystem(N64ReverbSystem system, codec::n64::ConkerFxParameters* out) {
  if (out == nullptr) return false;
  switch (system) {
    case N64ReverbSystem::Conker: *out = codec::n64::conkerTemplateFxParameters(); return true;
    case N64ReverbSystem::GoldenEye: *out = codec::n64::goldenEyeFxParameters(); return true;
    case N64ReverbSystem::BanjoKazooie: *out = codec::n64::banjoFxParameters(); return true;
    case N64ReverbSystem::Dk64: *out = codec::n64::dk64FxParameters(); return true;
    case N64ReverbSystem::BanjoTooie: *out = codec::n64::banjoTooieFxParameters(); return true;
    default: return false;
  }
}

int n64ReverbPresetCount(N64ReverbSystem system) noexcept {
  if (system == N64ReverbSystem::MusyX) return 1;
  if (!isKnownSystem(system)) {
    return 0;
  }
  return static_cast<int>(presetsFor(system).size());
}

const N64ReverbPreset* n64ReverbPreset(N64ReverbSystem system, int index) noexcept {
  if (system == N64ReverbSystem::MusyX) {
    if (index != 0) return nullptr;
    static const N64ReverbPreset musyx{
        N64ReverbSystem::MusyX, "MusyX REE (song preset)", "pool/proj _SNG: RogueSquadron64Recomp",
        [] {
          N64ReverbParameters p;
          p.system = N64ReverbSystem::MusyX;
          p.nativeSampleRate = 22050;
          p.musyxLengthMs = 160;
          p.musyxDelayMs = 155;
          p.musyxTapGainQ15 = 0x7800;
          p.musyxFirGainQ15 = 0x4100;
          p.musyxFir = {0x051E, 0x0F5C, 0x1999, 0x0800};
          return p;
        }()};
    return &musyx;
  }
  if (!isKnownSystem(system)) {
    return nullptr;
  }
  const std::vector<N64ReverbPreset>& presets = presetsFor(system);
  if (index < 0 || static_cast<std::size_t>(index) >= presets.size()) {
    return nullptr;
  }
  return &presets[static_cast<std::size_t>(index)];
}

int n64ReverbDefaultPresetIndex(N64ReverbSystem system) noexcept {
  return (system == N64ReverbSystem::Sm64 || system == N64ReverbSystem::Zelda64 ||
          system == N64ReverbSystem::MusyX)
             ? 0
             : -1;
}

int n64ReverbZeldaSpecCount() noexcept {
  return 18;
}

N64ReverbZeldaSpec n64ReverbZeldaSpec(int specIndex) noexcept {
  if (specIndex < 0 || specIndex >= n64ReverbZeldaSpecCount()) {
    return N64ReverbZeldaSpec{};
  }
  return zeldaSpec(static_cast<std::size_t>(specIndex));
}

bool N64Reverb::configure(N64ReverbSystem system, int presetIndex, int outputSampleRate) {
  const N64ReverbPreset* preset = n64ReverbPreset(system, presetIndex);
  if (preset == nullptr) {
    return false;
  }
  return configure(preset->parameters, outputSampleRate);
}

bool N64Reverb::configure(const N64ReverbParameters& parameters, int outputSampleRate) {
  parameters_ = parameters;
  outputSampleRate_ = outputSampleRate;
  if (!configureValidated(outputSampleRate)) {
    configured_ = false;
    return false;
  }
  const double scaled = static_cast<double>(parameters_.windowSamples) * outputSampleRate /
                        static_cast<double>(parameters_.nativeSampleRate);
  delaySamples_ = static_cast<int>(std::lround(scaled));
  if (delaySamples_ < 1) {
    delaySamples_ = 1;
  }
  ringLeft_.assign(static_cast<std::size_t>(delaySamples_), 0.0f);
  ringRight_.assign(static_cast<std::size_t>(delaySamples_), 0.0f);
  writePos_ = 0;
  filterHistoryLeft_.fill(0.0f);
  filterHistoryRight_.fill(0.0f);
  filterEnabled_ = parameters_.lowpassCutoff > 0;
  feedbackGain_ = parameters_.feedbackGain;
  configured_ = true;
  return true;
}

bool N64Reverb::configureValidated(int outputSampleRate) {
  const N64ReverbParameters& p = parameters_;
  if (!isKnownSystem(p.system) || n64ReverbSystemUsesAuxBus(p.system)) {
    return false;
  }
  if (outputSampleRate < kMinRate || outputSampleRate > kMaxRate) {
    return false;
  }
  if (p.nativeSampleRate < kMinRate || p.nativeSampleRate > kMaxRate) {
    return false;
  }
  if (p.windowSamples < 1 || p.windowSamples > kMaxWindowSamples) {
    return false;
  }
  if (p.downsampleRate < 1 || p.downsampleRate > 8) {
    return false;
  }
  if (!(p.feedbackGain >= kMinFeedback && p.feedbackGain <= kMaxFeedback)) {
    return false;
  }
  if (!(p.outputGain >= 0.0f && p.outputGain <= 2.0f)) {
    return false;
  }
  if (!(p.leakLeftToRight >= -1.0f && p.leakLeftToRight <= 1.0f) ||
      !(p.leakRightToLeft >= -1.0f && p.leakRightToLeft <= 1.0f)) {
    return false;
  }
  if (p.lowpassCutoff < 0 || p.lowpassCutoff >= 16) {
    return false;
  }
  return true;
}

void N64Reverb::reset() noexcept {
  std::fill(ringLeft_.begin(), ringLeft_.end(), 0.0f);
  std::fill(ringRight_.begin(), ringRight_.end(), 0.0f);
  writePos_ = 0;
  filterHistoryLeft_.fill(0.0f);
  filterHistoryRight_.fill(0.0f);
  feedbackGain_ = parameters_.feedbackGain;
}

float N64Reverb::tailSeconds() const noexcept {
  if (!configured_ || delaySamples_ <= 0) {
    return 0.0f;
  }
  const double passSeconds = static_cast<double>(delaySamples_) / static_cast<double>(outputSampleRate_);
  const double gain = static_cast<double>(feedbackGain_);
  if (gain <= 1e-6) {
    return 0.0f;
  }
  if (gain >= 0.999) {
    return 60.0f;
  }
  const double passes = std::log(0.001) / std::log(gain);  // both negative -> positive pass count
  return static_cast<float>(std::min(60.0, passes * passSeconds));
}

void N64Reverb::setChannelSend(int channel, float send) noexcept {
  if (channel < 0 || channel >= kMaxChannels) {
    return;
  }
  const std::size_t index = static_cast<std::size_t>(channel);
  if (!channelSendSet_[index]) {
    channelSendSet_[index] = true;
    ++channelSendCount_;
  }
  channelSends_[index] = std::clamp(send, 0.0f, 1.0f);
}

float N64Reverb::channelSend(int channel) const noexcept {
  if (channel < 0 || channel >= kMaxChannels) {
    return 0.0f;
  }
  return channelSends_[static_cast<std::size_t>(channel)];
}

float N64Reverb::meanChannelSend() const noexcept {
  if (channelSendCount_ <= 0) {
    return 0.0f;
  }
  float sum = 0.0f;
  for (int channel = 0; channel < kMaxChannels; ++channel) {
    if (channelSendSet_[static_cast<std::size_t>(channel)]) {
      sum += channelSends_[static_cast<std::size_t>(channel)];
    }
  }
  return sum / static_cast<float>(channelSendCount_);
}

void N64Reverb::setMasterSendGain(float gain) noexcept {
  if (std::isfinite(gain) && gain >= 0.0f) {
    masterSendGain_ = std::min(gain, 8.0f);
  }
}

void N64Reverb::setFeedbackGain(float gain) noexcept {
  if (std::isfinite(gain)) {
    feedbackGain_ = std::clamp(gain, kMinFeedback, kMaxFeedback);
  }
}

float N64Reverb::filterSample(float* history, float input) const noexcept {
  // y[n] = sum(c[k] * x[n-k]), i.e. the current input enters at tap 0 and a symmetric 8-tap row therefore
  // has its centre at +3 samples.
  for (int tap = kFilterTaps - 1; tap > 0; --tap) {
    history[tap] = history[tap - 1];
  }
  history[0] = input;
  const std::int16_t* row = kLowPassRows[static_cast<std::size_t>(parameters_.lowpassCutoff)];
  float sum = 0.0f;
  for (int tap = 0; tap < kFilterTaps; ++tap) {
    sum += static_cast<float>(row[tap]) * history[tap] * kQ15;
  }
  return std::clamp(sum, -kRingClamp, kRingClamp);
}

void N64Reverb::processSample(float wetL, float wetR, float dryL, float dryR, float& outL,
                              float& outR) noexcept {
  const std::size_t writeIndex = writePos_;
  const float tapL = ringLeft_[writeIndex];
  const float tapR = ringRight_[writeIndex];

  outL = dryL + tapL * parameters_.outputGain;
  outR = dryR + tapR * parameters_.outputGain;

  float feedbackL = tapL * feedbackGain_;
  float feedbackR = tapR * feedbackGain_;
  if (parameters_.leakLeftToRight != 0.0f || parameters_.leakRightToLeft != 0.0f) {
    // The engine order: scratch the left tail, add the right tail into the left, then the old left into
    // the right (synthesis.c `AudioSynth_LeakReverb`).
    const float oldLeft = feedbackL;
    feedbackL += feedbackR * parameters_.leakRightToLeft;
    feedbackR += oldLeft * parameters_.leakLeftToRight;
  }

  feedbackL += wetL * masterSendGain_;
  feedbackR += wetR * masterSendGain_;

  if (filterEnabled_) {
    feedbackL = filterSample(filterHistoryLeft_.data(), feedbackL);
    feedbackR = filterSample(filterHistoryRight_.data(), feedbackR);
  }

  ringLeft_[writeIndex] = std::clamp(feedbackL, -kRingClamp, kRingClamp);
  ringRight_[writeIndex] = std::clamp(feedbackR, -kRingClamp, kRingClamp);
  writePos_ = (writeIndex + 1) % static_cast<std::size_t>(delaySamples_);
}

void N64Reverb::process(const float* sendInterleaved, float* stereo, std::size_t frames) noexcept {
  if (!configured_ || sendInterleaved == nullptr || stereo == nullptr || frames == 0) {
    return;
  }
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const std::size_t index = 2 * frame;
    float outL = 0.0f;
    float outR = 0.0f;
    processSample(sendInterleaved[index], sendInterleaved[index + 1], stereo[index], stereo[index + 1],
                  outL, outR);
    stereo[index] = std::clamp(outL, -kOutputGuard, kOutputGuard);
    stereo[index + 1] = std::clamp(outR, -kOutputGuard, kOutputGuard);
  }
}

void N64Reverb::processInPlace(float* stereo, std::size_t frames) noexcept {
  if (!configured_ || stereo == nullptr || frames == 0) {
    return;
  }
  const float sendGain = meanChannelSend() * masterSendGain_;
  if (sendGain <= 0.0f) {
    return;
  }
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const std::size_t index = 2 * frame;
    const float dryL = stereo[index];
    const float dryR = stereo[index + 1];
    float outL = 0.0f;
    float outR = 0.0f;
    processSample(dryL * sendGain, dryR * sendGain, dryL, dryR, outL, outR);
    stereo[index] = std::clamp(outL, -kOutputGuard, kOutputGuard);
    stereo[index + 1] = std::clamp(outR, -kOutputGuard, kOutputGuard);
  }
}

void N64Reverb::processInPlace(std::int16_t* stereo, std::size_t frames) noexcept {
  if (!configured_ || stereo == nullptr || frames == 0) {
    return;
  }
  const float sendGain = meanChannelSend() * masterSendGain_;
  if (sendGain <= 0.0f) {
    return;
  }
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const std::size_t index = 2 * frame;
    const float dryL = static_cast<float>(stereo[index]) * (1.0f / 32768.0f);
    const float dryR = static_cast<float>(stereo[index + 1]) * (1.0f / 32768.0f);
    float outL = 0.0f;
    float outR = 0.0f;
    processSample(dryL * sendGain, dryR * sendGain, dryL, dryR, outL, outR);
    const float clampedL = std::clamp(outL, -1.0f, 1.0f);
    const float clampedR = std::clamp(outR, -1.0f, 1.0f);
    stereo[index] = static_cast<std::int16_t>(std::lround(clampedL * 32767.0f));
    stereo[index + 1] = static_cast<std::int16_t>(std::lround(clampedR * 32767.0f));
  }
}

bool MusyXReverb::configure(const N64ReverbParameters& parameters, int outputSampleRate) {
  reset();
  if (parameters.system != N64ReverbSystem::MusyX || outputSampleRate < 8000 ||
      outputSampleRate > 192000 || parameters.musyxDelayMs <= 0 ||
      parameters.musyxLengthMs < parameters.musyxDelayMs) {
    return false;
  }
  const double rate = static_cast<double>(outputSampleRate);
  const int bufferSamples =
      static_cast<int>(std::floor(rate * parameters.musyxLengthMs / 1000.0 / 192.0)) * 192 + 192;
  int delay = (static_cast<int>(std::floor(rate * parameters.musyxDelayMs / 1000.0)) + 3) & ~3;
  if (bufferSamples <= 0 || delay <= 0) return false;
  delay %= bufferSamples;
  if (delay <= 0) delay += bufferSamples;
  parameters_ = parameters;
  outputSampleRate_ = outputSampleRate;
  delaySamples_ = delay;
  ring_.assign(static_cast<std::size_t>(bufferSamples), 0.0f);
  writePos_ = 0;
  history_.fill(0.0f);
  for (std::size_t i = 0; i < fir_.size(); ++i) {
    fir_[i] = static_cast<double>(parameters.musyxFir[i]) *
              static_cast<double>(parameters.musyxFirGainQ15) / (32768.0 * 32768.0);
  }
  tapGain_ = static_cast<double>(parameters.musyxTapGainQ15) / 32768.0;
  configured_ = true;
  return true;
}

void MusyXReverb::reset() noexcept {
  std::fill(ring_.begin(), ring_.end(), 0.0f);
  writePos_ = 0;
  history_.fill(0.0f);
}

void MusyXReverb::process(const float* auxInterleaved, float* stereoInterleaved,
                          std::size_t frames) noexcept {
  if (!configured_ || auxInterleaved == nullptr || stereoInterleaved == nullptr || frames == 0 ||
      ring_.empty()) {
    return;
  }
  const std::size_t size = ring_.size();
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const std::size_t readPos = (writePos_ + size - static_cast<std::size_t>(delaySamples_)) % size;
    const double delayed = static_cast<double>(ring_[readPos]) * tapGain_;
    // The manual's FIR forms its echo/diffusion from the delayed tap; it is scaled by the FIR
    // feedback gain and added to the new voice aux input stored at the ring write position.
    const double firOut = fir_[0] * history_[0] + fir_[1] * history_[1] +
                          fir_[2] * history_[2] + fir_[3] * history_[3];
    history_[0] = history_[1];
    history_[1] = history_[2];
    history_[2] = history_[3];
    history_[3] = static_cast<float>(delayed);
    const double input = 0.5 * (static_cast<double>(auxInterleaved[frame * 2]) +
                                static_cast<double>(auxInterleaved[frame * 2 + 1]));
    ring_[writePos_] = static_cast<float>(std::clamp(input + firOut, -8.0, 8.0));
    writePos_ = (writePos_ + 1) % size;
    stereoInterleaved[frame * 2] += static_cast<float>(delayed);
    stereoInterleaved[frame * 2 + 1] += static_cast<float>(delayed);
  }
}

}  // namespace akseq::play
