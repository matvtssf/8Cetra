#include "akseq/play/genesis_renderer.h"

#include "akseq/chip/ym2612_eg.h"
#include "akseq/config/fm_patch.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/lfo_forms.h"
#include "akseq/play/psg_envelope.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace akseq::play {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kYmNativeRate = 7670453.0 / 144.0;
constexpr int kInternalSlots = 34;
constexpr int kFmFirst = 0;
constexpr int kFmCount = 6;
constexpr int kPsgFirst = 6;
constexpr int kPsgCount = 4;
constexpr int kRf5First = 10;
constexpr int kRf5Count = 8;
constexpr int kPwmFirst = 18;
constexpr int kPwmCount = 16;      // 16 internal PWM software-mixed voices
constexpr int kPwmExposed = 4;     // 4 exposed PWM VU cells (folding 4 voices per cell)

const std::uint8_t kDetune[4][32] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8},
    {1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16},
    {2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22},
};

struct SineTables {
  std::array<std::uint16_t, 256> logsin{};
  std::array<std::uint16_t, 256> exptab{};
  SineTables() {
    for (int i = 0; i < 256; ++i) {
      const double s = std::sin((2.0 * i + 1.0) * kPi / 1024.0);
      logsin[static_cast<std::size_t>(i)] =
          static_cast<std::uint16_t>(std::lround(-std::log2(s) * 256.0));
      exptab[static_cast<std::size_t>(i)] =
          static_cast<std::uint16_t>(std::lround((std::pow(2.0, i / 256.0) - 1.0) * 1024.0));
    }
  }
};

const SineTables& sineTables() {
  static const SineTables tables;
  return tables;
}

constexpr double kLfoHz[8] = {3.82, 5.33, 5.77, 6.11, 6.60, 9.23, 46.11, 69.22};
constexpr double kPmCents[8] = {0.0, 3.4, 6.7, 10.0, 14.0, 20.0, 40.0, 80.0};
constexpr int kAmShift[4] = {8, 3, 1, 0};

double midiToHz(double pitch) noexcept { return 440.0 * std::pow(2.0, (pitch - 69.0) / 12.0); }

std::optional<int> ordinalOfSampleId(const std::string& id) {
  const std::size_t colon = id.rfind(':');
  if (colon == std::string::npos || colon + 1 >= id.size()) return std::nullopt;
  int value = 0;
  for (std::size_t i = colon + 1; i < id.size(); ++i) {
    if (id[i] < '0' || id[i] > '9') return std::nullopt;
    value = value * 10 + (id[i] - '0');
    if (value > 100000) return std::nullopt;
  }
  return value;
}

double lfoWaveform(int shape, double phase) noexcept {
  if (shape == 9) {
    // AKAO triangle starting at zero and rising: 0 -> +1 -> 0 -> -1.
    return phase < 0.25 ? 4.0 * phase : phase < 0.75 ? 2.0 - 4.0 * phase : 4.0 * phase - 4.0;
  }
  if (shape == 1) return phase < 0.5 ? 1.0 : -1.0;
  return std::sin(2.0 * kPi * phase);
}

config::FmPatch defaultFmPatch() noexcept {
  config::FmPatch p;
  p.algorithm = 4;
  p.feedback = 4;
  p.operators[0].mul = 1;
  p.operators[0].attackRate = 31;
  p.operators[0].decayRate = 8;
  p.operators[0].sustainRate = 8;
  p.operators[0].sustainLevel = 3;
  p.operators[0].releaseRate = 8;
  p.operators[1].mul = 2;
  p.operators[1].totalLevel = 16;
  p.operators[1].attackRate = 31;
  p.operators[1].decayRate = 10;
  p.operators[1].sustainRate = 8;
  p.operators[1].sustainLevel = 3;
  p.operators[1].releaseRate = 8;
  p.operators[2].mul = 1;
  p.operators[2].attackRate = 31;
  p.operators[2].decayRate = 8;
  p.operators[2].sustainRate = 8;
  p.operators[2].sustainLevel = 3;
  p.operators[2].releaseRate = 8;
  p.operators[3].mul = 3;
  p.operators[3].totalLevel = 24;
  p.operators[3].attackRate = 31;
  p.operators[3].decayRate = 10;
  p.operators[3].sustainRate = 8;
  p.operators[3].sustainLevel = 3;
  p.operators[3].releaseRate = 8;
  return p;
}

struct OpRuntime {
  double phase = 0.0;
  double increment = 0.0;
  int env = 1023;
  int state = 3;  // 0 attack, 1 decay, 2 sustain, 3 release
  bool key = false;
};

struct FmRuntime {
  config::FmPatch patch{};
  config::FmPatch basePatch{};
  std::size_t morphIndex = 0;
  double morphElapsedMs = 0.0;
  std::array<OpRuntime, 4> op{};
  std::uint16_t fnum = 0;
  std::uint8_t block = 0;
  std::int32_t fbPrev[2] = {0, 0};
  std::int32_t memory = 0;
  std::int32_t prevSample = 0;
  std::int32_t curSample = 0;
  double lfoPhase = 0.0;
  double lfoHz = 0.0;
  double vibratoPhase = 0.0;
  double vibratoHz = 0.0;
  double vibratoDepthCents = 0.0;
  int vibratoShape = 9;
  bool vibratoActive = false;
  int vibratoDelaySteps = 0;
  bool released = false;
};

struct PsgRuntime {
  double phase = 0.0;
  double frequency = 440.0;
  double noiseClock = 0.0;
  // Sega VDP's SN76489: a 16-bit shift register reset to 0x8000 by a noise-control write; white noise
  // feedback taps are 0x0009 (bits 0 and 3), periodic noise rotates through bit 15.
  std::uint16_t lfsr = 0x8000;
  bool noise = false;
  bool periodicNoise = false;
  bool noiseUseTone3 = false;
  double tone3ShiftHz = 0.0;  // >0 when NF=3 noise is explicitly clocked by silent Tone 3
  double gain = 1.0;
  bool envActive = false;
  int envStage = 0;  // 0 attack, 1 decay, 2 sustain, 3 release
  double envGain = 1.0;
  double envAttackInc = 1.0;
  double envDecayMul = 1.0;
  double envSustainLevel = 1.0;
  double envSustainMul = 1.0;
  double envReleaseMul = 1.0;
  double smoothedGain = 0.0;
  bool releasing = false;
  double vibratoPhase = 0.0;
  double vibratoHz = 0.0;
  double vibratoDepthCents = 0.0;
  int vibratoShape = 9;
  bool vibratoActive = false;
  int vibratoDelaySteps = 0;
};

struct SampleRuntime {
  double position = 0.0;
  double step = 1.0;
  int row = -1;
  bool looped = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  double smoothedGain = 0.0;
  bool releasing = false;
  // Optional articulation ADSR for sample rows converted/auditioned from PS1/SNES banks.
  // Inactive (unity 1.0) when the articulation is absent, all-zero, or neutral full-sustain.
  bool envActive = false;
  int envStage = 0;  // 0 attack, 1 decay, 2 sustain, 3 release
  double envGain = 1.0;
  double envAttackInc = 1.0;
  double envDecayMul = 1.0;
  double envSustainLevel = 1.0;
  double envSustainMul = 1.0;
  double envReleaseMul = 1.0;
};

struct SlotNote {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::uint64_t startFrame = 0;
  std::uint64_t endFrame = 0;
  int trackIndex = -1;
  int program = -1;
  int row = -1;
  config::GenesisVoiceKind kind = config::GenesisVoiceKind::Fm;
  config::FmPatch fm{};
  bool hasFm = false;
  std::uint8_t psgNoise = 0;
  int psgPitchOffsetCents = 0;
  double psgNoiseHz = 0.0;
  double psgGain = 1.0;
  bool psgEnvActive = false;
  float psgAttackSec = 0.0f;
  float psgDecaySec = 0.0f;
  float psgSustainLevel = 1.0f;
  float psgSustainDecaySec = 0.0f;
  float psgReleaseSec = 0.05f;
  int rootKey = 60;
  double pitch = 60.0;
  double slideOriginPitch = 60.0;
  double velocity = 1.0;
  bool percussion = false;
  bool slurred = false;  // retune the sounding voice instead of attacking a new one
  std::uint64_t serial = 0;
};

struct SlotRuntime {
  bool active = false;
  bool releasing = false;
  bool kindFm = false;
  SlotNote note{};
  config::FmPatch fmPatch{};
  FmRuntime fm{};
  PsgRuntime psg{};
  SampleRuntime sample{};
  std::size_t slideCursor = 0;
  bool slideActive = false;
  hub::HubPitchSlide currentSlide{};
  double slideStartPitch = 60.0;
  double slideBasePitch = 60.0;
  double slideFactor = 1.0;
  double channelGain = 1.0;
  double leftPan = 1.0;
  double rightPan = 1.0;
};

struct TempoSegment {
  std::int32_t tick = 0;
  double bpm = 120.0;
  double seconds = 0.0;
  std::uint64_t frame = 0;
};

bool isFmKind(config::GenesisVoiceKind kind) noexcept {
  return kind == config::GenesisVoiceKind::Fm || kind == config::GenesisVoiceKind::BakedFm;
}

bool isSampleKind(config::GenesisVoiceKind kind) noexcept {
  return kind == config::GenesisVoiceKind::Rf5c164 || kind == config::GenesisVoiceKind::Pwm ||
         kind == config::GenesisVoiceKind::Dac || kind == config::GenesisVoiceKind::Cda ||
         kind == config::GenesisVoiceKind::Stream;
}

config::GenesisPatch defaultPsgTonePatch() noexcept {
  config::GenesisPatch patch;
  patch.kind = config::GenesisVoiceKind::PsgTone;
  patch.hasFm = false;
  patch.psgGain = 0.7;
  patch.psgEnvActive = false;
  patch.sourceChannel = -1;
  return patch;
}

bool isGenesisSourceDriver(const std::string& id) noexcept {
  return id == "genesis" || id == "segacd" || id == "genesis32x" || id == "segacd32x";
}

}  // namespace

struct GenesisRenderer::Impl {
  GenesisRendererConfig config{};
  AkaoBank bank{};
  HubSchedule schedule{};
  std::vector<std::string> report;
  std::array<std::vector<SlotNote>, kInternalSlots> notes{};
  std::array<std::size_t, kInternalSlots> cursor{};
  std::array<SlotRuntime, kInternalSlots> runtime{};
  std::array<std::uint64_t, kInternalSlots> busyUntil{};
  std::vector<int> exposedSlots;
  std::vector<TempoSegment> tempo;
  std::uint64_t frame = 0;
  double currentTick = 0.0;
  std::uint64_t serial = 1;
  std::uint64_t mutedMask = 0;
  std::int32_t lengthTicks = 0;
  double ymPhase = 0.0;
  int ymEgDiv = 0;
  std::uint32_t egCounter = 0;
  bool suppressStarts = false;
  RendererStatus counters{};
  std::size_t plannedNotes = 0;
  std::size_t plannedNotesWithVoice = 0;
  std::vector<double> trackVolume;
  std::vector<double> trackExpression;
  std::vector<double> trackPan;
  std::vector<std::size_t> controlCursor;
  std::array<int, 64> trackGainOverride;
  std::array<int, 64> trackPanOverride;

  Impl(const GenesisRendererConfig& configIn, const AkaoBank& bankIn)
      : config(configIn), bank(bankIn) {
    trackGainOverride.fill(-1);
    trackPanOverride.fill(-1);
  }

  void buildTempo() {
    tempo.clear();
    std::vector<hub::HubTempoPoint> points = schedule.tempoMap;
    std::stable_sort(points.begin(), points.end(),
                     [](const hub::HubTempoPoint& a, const hub::HubTempoPoint& b) { return a.tick < b.tick; });
    if (points.empty() || points.front().tick > 0) {
      hub::HubTempoPoint initial;
      initial.tick = 0;
      initial.bpm = 120.0;
      points.insert(points.begin(), initial);
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
      if (points[i].bpm <= 0.0) points[i].bpm = 120.0;
      if (i > 0 && points[i].tick == points[i - 1].tick) {
        tempo.back().bpm = points[i].bpm;
        continue;
      }
      TempoSegment segment;
      segment.tick = points[i].tick;
      segment.bpm = points[i].bpm;
      if (!tempo.empty()) {
        const TempoSegment& prev = tempo.back();
        const double secondsPerTick = 60.0 / (prev.bpm * static_cast<double>(std::max(1, schedule.ticksPerQuarter)));
        segment.seconds = prev.seconds + static_cast<double>(segment.tick - prev.tick) * secondsPerTick;
      }
      segment.frame = static_cast<std::uint64_t>(std::max<long long>(
          0, std::llround(segment.seconds * static_cast<double>(config.sampleRate))));
      tempo.push_back(segment);
    }
  }

  double secondsAtTick(std::int32_t tick) const noexcept {
    if (tempo.empty()) return 0.0;
    std::size_t index = 0;
    for (std::size_t i = 1; i < tempo.size(); ++i) {
      if (tempo[i].tick <= tick) index = i;
      else break;
    }
    const TempoSegment& segment = tempo[index];
    const double secondsPerTick =
        60.0 / (segment.bpm * static_cast<double>(std::max(1, schedule.ticksPerQuarter)));
    return segment.seconds + static_cast<double>(std::max(0, tick - segment.tick)) * secondsPerTick;
  }

  double bpmAtTick(std::int32_t tick) const noexcept {
    double bpm = 120.0;
    for (const TempoSegment& segment : tempo) {
      if (segment.tick > tick) break;
      bpm = segment.bpm;
    }
    return bpm;
  }

  std::uint64_t frameAtTick(std::int32_t tick) const noexcept {
    const double seconds = secondsAtTick(tick);
    return static_cast<std::uint64_t>(
        std::max<long long>(0, std::llround(seconds * static_cast<double>(config.sampleRate))));
  }

  std::uint64_t frameAtTickF(double tick) const noexcept {
    if (tempo.empty()) return 0;
    std::size_t index = 0;
    for (std::size_t i = 1; i < tempo.size(); ++i) {
      if (static_cast<double>(tempo[i].tick) <= tick) index = i;
      else break;
    }
    const TempoSegment& segment = tempo[index];
    const double secondsPerTick =
        60.0 / (segment.bpm * static_cast<double>(std::max(1, schedule.ticksPerQuarter)));
    const double seconds = segment.seconds + std::max(0.0, tick - segment.tick) * secondsPerTick;
    return static_cast<std::uint64_t>(
        std::max<long long>(0, std::llround(seconds * static_cast<double>(config.sampleRate))));
  }

  double tickAtFrameF(double absoluteFrame) const noexcept {
    if (tempo.empty()) return 0.0;
    const double seconds = absoluteFrame / static_cast<double>(std::max(1u, config.sampleRate));
    std::size_t index = 0;
    for (std::size_t i = 1; i < tempo.size(); ++i) {
      if (tempo[i].seconds <= seconds) index = i;
      else break;
    }
    const TempoSegment& segment = tempo[index];
    const double secondsPerTick =
        60.0 / (segment.bpm * static_cast<double>(std::max(1, schedule.ticksPerQuarter)));
    return static_cast<double>(segment.tick) + std::max(0.0, seconds - segment.seconds) / secondsPerTick;
  }

  std::int32_t tickAtFrame(std::uint64_t absoluteFrame) const noexcept {
    return static_cast<std::int32_t>(std::floor(tickAtFrameF(static_cast<double>(absoluteFrame))));
  }

  void configureControls() {
    const std::size_t tracks = schedule.tracks.size();
    trackVolume.assign(tracks, 1.0);
    trackExpression.assign(tracks, 1.0);
    trackPan.assign(tracks, 0.0);
    controlCursor.assign(tracks, 0);
  }

  void resetState() noexcept {
    runtime = {};
    cursor = {};
    frame = 0;
    currentTick = 0.0;
    ymPhase = 0.0;
    ymEgDiv = 0;
    egCounter = 0;
    suppressStarts = false;
    counters = {};
    for (std::size_t i = 0; i < trackVolume.size(); ++i) {
      trackVolume[i] = 1.0;
      trackExpression[i] = 1.0;
      trackPan[i] = 0.0;
      controlCursor[i] = 0;
    }
  }

  void syncControls(double tick) {
    for (std::size_t trackIndex = 0; trackIndex < schedule.tracks.size(); ++trackIndex) {
      const ScheduleTrack& track = schedule.tracks[trackIndex];
      std::size_t& cursorValue = controlCursor[trackIndex];
      while (cursorValue < track.controls.size() &&
             static_cast<double>(track.controls[cursorValue].tick) <= tick) {
        const hub::HubControlPoint& point = track.controls[cursorValue++];
        switch (point.param) {
          case hub::HubLevelParam::Volume:
            trackVolume[trackIndex] = std::clamp(point.value, 0.0, 1.0);
            break;
          case hub::HubLevelParam::Expression:
            trackExpression[trackIndex] = std::clamp(point.value, 0.0, 1.0);
            break;
          case hub::HubLevelParam::Pan:
            trackPan[trackIndex] = std::clamp(point.value, -1.0, 1.0);
            break;
          case hub::HubLevelParam::ReverbSend:
            break;
        }
      }
    }
  }

  double effectivePan(int trackIndex) const noexcept {
    if (trackIndex < 0) return 0.0;
    double pan = 0.0;
    if (trackIndex < 64 && trackPanOverride[static_cast<std::size_t>(trackIndex)] >= 0) {
      pan = std::clamp((static_cast<double>(trackPanOverride[static_cast<std::size_t>(trackIndex)]) - 64.0) / 64.0,
                       -1.0, 1.0);
    } else if (static_cast<std::size_t>(trackIndex) < trackPan.size()) {
      pan = trackPan[static_cast<std::size_t>(trackIndex)];
    }
    if (static_cast<std::size_t>(trackIndex) >= schedule.tracks.size()) return pan;
    const ScheduleTrack& track = schedule.tracks[static_cast<std::size_t>(trackIndex)];
    const hub::HubPanLfo* active = nullptr;
    for (const hub::HubPanLfo& point : track.panLfos) {
      if (point.tick > static_cast<std::int32_t>(currentTick)) break;
      active = &point;
    }
    if (active != nullptr && active->rateHz > 0.0 && active->depth > 0.0) {
      const std::uint64_t startFrame = frameAtTick(active->tick);
      const double seconds =
          frame >= startFrame ? static_cast<double>(frame - startFrame) /
                                    static_cast<double>(std::max(1u, config.sampleRate))
                              : 0.0;
      double wave = 0.0;
      const LfoForm* form = lfoForm(static_cast<unsigned>(active->shape));
      if (form != nullptr && form->count > 3 && form->count - 3 > form->loopStart) {
        const double loopLength = static_cast<double>(form->count - 3 - form->loopStart);
        const double phase = std::min(seconds * active->rateHz * loopLength, 4.0e9);
        wave = static_cast<double>(form->value(static_cast<std::uint32_t>(phase))) / 32768.0;
      } else {
        wave = std::sin(2.0 * kPi * active->rateHz * seconds);
      }
      pan += active->depth * wave;
    }
    return std::clamp(pan, -1.0, 1.0);
  }

  double effectiveGain(int trackIndex, double velocity) const noexcept {
    double gain = 1.0;
    if (trackIndex >= 0 && static_cast<std::size_t>(trackIndex) < trackVolume.size()) {
      gain *= trackVolume[static_cast<std::size_t>(trackIndex)] *
              trackExpression[static_cast<std::size_t>(trackIndex)];
    }
    if (trackIndex >= 0 && trackIndex < 64 && trackGainOverride[static_cast<std::size_t>(trackIndex)] >= 0) {
      gain *= static_cast<double>(trackGainOverride[static_cast<std::size_t>(trackIndex)]) / 127.0;
    }
    if (trackIndex >= 0 && trackIndex < 64 &&
        ((mutedMask >> static_cast<unsigned>(trackIndex)) & 1ull) != 0) {
      gain = 0.0;
    }
    return gain * std::clamp(velocity, 0.0, 1.0);
  }

  void updateSlotGains(int slot) noexcept {
    SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
    rt.channelGain = effectiveGain(rt.note.trackIndex, rt.note.velocity);
    const double pan = effectivePan(rt.note.trackIndex);
    if (rt.note.kind == config::GenesisVoiceKind::PsgTone ||
        rt.note.kind == config::GenesisVoiceKind::PsgNoise) {
      // The SN76489 has no pan register.  Both sides carry the voice at centre.
      rt.leftPan = 1.0;
      rt.rightPan = 1.0;
    } else if (isFmKind(rt.note.kind) || rt.note.kind == config::GenesisVoiceKind::Dac) {
      // YM2612 channel panning is a hard L/R enable pair, not a continuous balance.  Only a
      // pan (or panbrello excursion) that reaches 90% commits the voice to one side; a
      // slightly panned instrument stays centre, which is what the hardware can express
      // without the odd one-sided sound the old threshold produced.
      if (pan <= -0.9) {
        rt.leftPan = 1.0;
        rt.rightPan = 0.0;
      } else if (pan >= 0.9) {
        rt.leftPan = 0.0;
        rt.rightPan = 1.0;
      } else {
        rt.leftPan = 1.0;
        rt.rightPan = 1.0;
      }
    } else {
      // RF5C164 (Sega CD) and 32X PWM carry continuous stereo balance.
      rt.leftPan = std::clamp(1.0 - pan, 0.0, 1.0);
      rt.rightPan = std::clamp(1.0 + pan, 0.0, 1.0);
    }
  }

  config::FmPatch resolveFm(int row, int trackIndex) const {
    if (row >= 0 && static_cast<std::size_t>(row) < bank.genesisPatches.size() &&
        bank.genesisPatches[static_cast<std::size_t>(row)].hasFm) {
      return bank.genesisPatches[static_cast<std::size_t>(row)].fm;
    }
    (void)trackIndex;
    return defaultFmPatch();
  }

  const hub::HubVibrato* vibratoAt(int trackIndex, std::int32_t tick) const noexcept {
    if (trackIndex < 0 || static_cast<std::size_t>(trackIndex) >= schedule.tracks.size()) {
      return nullptr;
    }
    const ScheduleTrack& track = schedule.tracks[static_cast<std::size_t>(trackIndex)];
    const hub::HubVibrato* active = nullptr;
    for (const hub::HubVibrato& point : track.vibratos) {
      if (point.tick > tick) break;
      active = &point;
    }
    return active;
  }

  void setFmFrequency(FmRuntime& fm, double pitch) {
    const double hz = midiToHz(pitch);
    const double value = hz * 1048576.0 / kYmNativeRate;
    int block = std::clamp(static_cast<int>(std::floor(pitch / 12.0)) - 1, 0, 7);
    double fnumDouble = value / std::ldexp(1.0, block - 1);
    while (fnumDouble > 2047.0 && block < 7) {
      ++block;
      fnumDouble *= 0.5;
    }
    if (!std::isfinite(fnumDouble)) fnumDouble = 0.0;
    fm.fnum = static_cast<std::uint16_t>(std::clamp(std::lround(fnumDouble), 0L, 2047L));
    fm.block = static_cast<std::uint8_t>(block);
    const int kc = chip::ym2612::keycode(fm.fnum, fm.block);
    for (std::size_t i = 0; i < 4; ++i) {
      const config::FmOperator& patchOp = fm.patch.operators[i];
      int dt = kDetune[patchOp.detune & 3u][kc];
      if ((patchOp.detune & 4u) != 0) dt = -dt;
      const std::int32_t base = (static_cast<std::int32_t>(fm.fnum) << fm.block) >> 1;
      const std::int32_t inc20 = patchOp.mul != 0 ? (base + dt) * patchOp.mul : (base + dt) >> 1;
      fm.op[i].increment = static_cast<double>(inc20) / 1048576.0;
    }
  }

  void startFm(SlotRuntime& rt) {
    rt.fm.patch = rt.fmPatch;
    rt.fm.basePatch = rt.fmPatch;
    rt.fm.morphIndex = 0;
    rt.fm.morphElapsedMs = 0.0;
    rt.fm.released = false;
    rt.fm.fbPrev[0] = rt.fm.fbPrev[1] = 0;
    rt.fm.memory = 0;
    rt.fm.prevSample = 0;
    rt.fm.curSample = 0;
    rt.fm.lfoPhase = 0.0;
    rt.fm.lfoHz = rt.fm.patch.lfoEnabled ? kLfoHz[rt.fm.patch.lfoRate & 7u] : 0.0;
    rt.fm.vibratoPhase = 0.0;
    rt.fm.vibratoHz = 0.0;
    rt.fm.vibratoDepthCents = 0.0;
    rt.fm.vibratoShape = 9;
    rt.fm.vibratoActive = false;
    rt.fm.vibratoDelaySteps = 0;
    {
      const hub::HubVibrato* active = vibratoAt(rt.note.trackIndex, rt.note.startTick);
      if (active != nullptr && active->rateHz > 0.0 && active->depthCents > 0.0) {
        rt.fm.vibratoActive = true;
        rt.fm.vibratoHz = active->rateHz;
        rt.fm.vibratoDepthCents = active->depthCents;
        rt.fm.vibratoShape = active->shape;
        const int delayTicks = std::max(0, active->delayTicks);
        const std::uint64_t startFrame = frameAtTick(rt.note.startTick);
        const std::uint64_t delayedFrame = frameAtTick(rt.note.startTick + delayTicks);
        const std::uint64_t delayFrames = delayedFrame > startFrame ? delayedFrame - startFrame : 0;
        const double delayNative = static_cast<double>(delayFrames) * kYmNativeRate /
                                   static_cast<double>(std::max(1u, config.sampleRate));
        rt.fm.vibratoDelaySteps = static_cast<int>(std::min<double>(delayNative, 1000000000.0));
      }
    }
    setFmFrequency(rt.fm, rt.note.pitch + static_cast<double>(rt.fm.patch.pitchOffsetCents) / 100.0);
    const int kc = chip::ym2612::keycode(rt.fm.fnum, rt.fm.block);
    for (std::size_t i = 0; i < 4; ++i) {
      const config::FmOperator& patchOp = rt.fm.patch.operators[i];
      const int arScaled = chip::ym2612::effectiveRate(patchOp.attackRate, kc, patchOp.rateScaling);
      rt.fm.op[i].phase = 0.0;
      if (patchOp.attackRate != 0 && arScaled >= 62) {
        rt.fm.op[i].env = 0;
        rt.fm.op[i].state = patchOp.sustainLevel == 0 ? 2 : 1;
      } else {
        rt.fm.op[i].env = 1023;
        rt.fm.op[i].state = 0;
      }
      rt.fm.op[i].key = true;
    }
  }

  void resetSlides(SlotRuntime& rt, const SlotNote& note) {
    rt.slideCursor = 0;
    rt.slideActive = false;
    rt.slideStartPitch = note.slideOriginPitch;
    rt.slideBasePitch = note.slideOriginPitch;
    rt.slideFactor = 1.0;
    if (note.trackIndex < 0 ||
        static_cast<std::size_t>(note.trackIndex) >= schedule.tracks.size()) {
      return;
    }
    const std::vector<hub::HubPitchSlide>& slides =
        schedule.tracks[static_cast<std::size_t>(note.trackIndex)].slides;
    while (rt.slideCursor < slides.size() && slides[rt.slideCursor].tick < note.startTick) {
      ++rt.slideCursor;
    }
  }

  void syncSlides(SlotRuntime& rt, double tickNow) {
    if (rt.note.trackIndex < 0 ||
        static_cast<std::size_t>(rt.note.trackIndex) >= schedule.tracks.size()) {
      return;
    }
    const std::vector<hub::HubPitchSlide>& slides =
        schedule.tracks[static_cast<std::size_t>(rt.note.trackIndex)].slides;
    if (rt.slideActive &&
        tickNow >= static_cast<double>(rt.currentSlide.tick +
                                      std::max<std::int32_t>(1, rt.currentSlide.durationTicks))) {
      rt.slideBasePitch = rt.currentSlide.endPitch;
      rt.slideActive = false;
    }
    while (rt.slideCursor < slides.size() &&
           slides[rt.slideCursor].tick < rt.note.endTick &&
           static_cast<double>(slides[rt.slideCursor].tick) <= tickNow) {
      const hub::HubPitchSlide& slide = slides[rt.slideCursor++];
      if (slide.durationTicks <= 0 ||
          tickNow >= static_cast<double>(slide.tick + slide.durationTicks)) {
        rt.slideBasePitch = slide.endPitch;
        rt.slideActive = false;
        continue;
      }
      double base = rt.slideBasePitch;
      if (rt.slideActive) {
        const double span =
            static_cast<double>(std::max<std::int32_t>(1, rt.currentSlide.durationTicks));
        const double frac = std::clamp(
            (tickNow - static_cast<double>(rt.currentSlide.tick)) / span, 0.0, 1.0);
        base = rt.slideStartPitch +
               (rt.currentSlide.endPitch - rt.slideStartPitch) * frac;
      }
      rt.slideStartPitch = base;
      rt.currentSlide = slide;
      rt.slideActive = true;
    }
    double pitch = rt.slideBasePitch;
    if (rt.slideActive) {
      const double span =
          static_cast<double>(std::max<std::int32_t>(1, rt.currentSlide.durationTicks));
      const double frac = std::clamp(
          (tickNow - static_cast<double>(rt.currentSlide.tick)) / span, 0.0, 1.0);
      pitch = rt.slideStartPitch +
              (rt.currentSlide.endPitch - rt.slideStartPitch) * frac;
    }
    rt.slideFactor = std::pow(2.0, (pitch - rt.note.slideOriginPitch) / 12.0);
  }

  void releaseRuntime(SlotRuntime& rt) noexcept {
    if (!rt.active) return;
    rt.releasing = true;
    if (isFmKind(rt.note.kind)) {
      rt.fm.released = true;
      for (std::size_t i = 0; i < 4; ++i) {
        rt.fm.op[i].key = false;
        rt.fm.op[i].state = 3;
      }
    } else if (rt.note.kind == config::GenesisVoiceKind::PsgTone ||
               rt.note.kind == config::GenesisVoiceKind::PsgNoise) {
      rt.psg.releasing = true;
      rt.psg.envStage = 3;
    } else {
      rt.sample.releasing = true;
      rt.sample.envStage = 3;
    }
  }

  void startSlot(int slot, const SlotNote& note) {
    SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
    if (rt.active) ++counters.notesStolen;
    rt = SlotRuntime{};
    rt.active = true;
    rt.releasing = false;
    rt.note = note;
    resetSlides(rt, note);
    rt.note.serial = serial++;
    rt.fmPatch = note.fm;
    if (isFmKind(note.kind)) {
      startFm(rt);
      rt.kindFm = true;
    } else if (note.kind == config::GenesisVoiceKind::PsgTone ||
               note.kind == config::GenesisVoiceKind::PsgNoise) {
      const double effectivePsgPitch =
          note.kind == config::GenesisVoiceKind::PsgTone
              ? (note.pitch + static_cast<double>(note.psgPitchOffsetCents) / 100.0)
              : note.pitch;
      rt.psg.frequency = midiToHz(effectivePsgPitch);
      rt.psg.phase = 0.0;
      rt.psg.noise = note.kind == config::GenesisVoiceKind::PsgNoise;
      rt.psg.periodicNoise = (note.psgNoise & 4u) == 0u;  // SN76489 bit 2 = white noise
      rt.psg.noiseUseTone3 = rt.psg.noise && ((note.psgNoise & 3u) == 3u);
      rt.psg.tone3ShiftHz = 0.0;
      if (rt.psg.noiseUseTone3 && note.psgNoiseHz > 0.0) {
        const double pitchedHz =
            note.percussion
                ? note.psgNoiseHz
                : note.psgNoiseHz *
                      std::pow(2.0, (note.pitch - static_cast<double>(note.rootKey)) / 12.0);
        constexpr double kPsgClock = 3579545.0;
        const int period = std::clamp(
            static_cast<int>(std::lround(kPsgClock / (32.0 * std::clamp(pitchedHz, 109.3, 111860.0)))),
            1, 1023);
        rt.psg.tone3ShiftHz = kPsgClock / (16.0 * static_cast<double>(period));
        // Silence PSG Tone channel 3 (slot index 2) while it clocks the noise shift register.
        SlotRuntime& tone3 = runtime[static_cast<std::size_t>(kPsgFirst + 2)];
        if (tone3.active && tone3.note.kind == config::GenesisVoiceKind::PsgTone) {
          tone3.active = false;
        }
      }
      rt.psg.gain = std::clamp(note.psgGain, 0.0, 2.0);
      rt.psg.envActive = note.psgEnvActive;
      rt.psg.envStage = 0;
      rt.psg.envGain = 1.0;
      if (note.psgEnvActive) {
        const double sr = static_cast<double>(std::max(1u, config.sampleRate));
        rt.psg.envSustainLevel = std::clamp(static_cast<double>(note.psgSustainLevel), 0.0, 1.0);
        if (note.psgAttackSec > 0.002f) {
          rt.psg.envStage = 0;
          rt.psg.envGain = 0.0;
          rt.psg.envAttackInc = 1.0 / std::max(1.0, static_cast<double>(note.psgAttackSec) * sr);
        } else if (rt.psg.envSustainLevel < 0.99 && note.psgDecaySec > 0.002f) {
          rt.psg.envStage = 1;
          rt.psg.envGain = 1.0;
          rt.psg.envAttackInc = 1.0;
        } else {
          rt.psg.envStage = 2;
          rt.psg.envGain = rt.psg.envSustainLevel < 0.99 ? rt.psg.envSustainLevel : 1.0;
          rt.psg.envAttackInc = 1.0;
        }
        rt.psg.envDecayMul =
            note.psgDecaySec > 0.0005f
                ? std::exp(-6.907755 / (static_cast<double>(note.psgDecaySec) * sr))
                : 0.0;
        rt.psg.envSustainMul =
            note.psgSustainDecaySec > 0.001f
                ? std::exp(-6.907755 / (static_cast<double>(note.psgSustainDecaySec) * sr))
                : 1.0;
        const double relSec = std::max(0.005, static_cast<double>(note.psgReleaseSec));
        rt.psg.envReleaseMul = std::exp(-6.907755 / (relSec * sr));
      }
      rt.psg.noiseClock = 0.0;
      rt.psg.lfsr = 0x8000;
      rt.psg.smoothedGain = 0.0;
      rt.psg.releasing = false;
      rt.psg.vibratoPhase = 0.0;
      rt.psg.vibratoHz = 0.0;
      rt.psg.vibratoDepthCents = 0.0;
      rt.psg.vibratoShape = 9;
      rt.psg.vibratoActive = false;
      rt.psg.vibratoDelaySteps = 0;
      if (const hub::HubVibrato* active = vibratoAt(note.trackIndex, note.startTick);
          active != nullptr && active->rateHz > 0.0 && active->depthCents > 0.0) {
        rt.psg.vibratoActive = true;
        rt.psg.vibratoHz = active->rateHz;
        rt.psg.vibratoDepthCents = active->depthCents;
        rt.psg.vibratoShape = active->shape;
        const int delayTicks = std::max(0, active->delayTicks);
        const std::uint64_t startFrame = frameAtTick(note.startTick);
        const std::uint64_t delayedFrame = frameAtTick(note.startTick + delayTicks);
        rt.psg.vibratoDelaySteps = static_cast<int>(
            std::min<std::uint64_t>(delayedFrame > startFrame ? delayedFrame - startFrame : 0,
                                    1000000000u));
      }
    } else {
      rt.sample.row = note.row;
      rt.sample.position = 0.0;
      rt.sample.releasing = false;
      rt.sample.smoothedGain = 0.0;
      if (note.row < 0 || static_cast<std::size_t>(note.row) >= bank.sourcePcm.size() ||
          bank.sourcePcm[static_cast<std::size_t>(note.row)].pcm.empty()) {
        rt.active = false;
        ++counters.missingSamples;
        return;
      }
      const AkaoBank::SourcePcm& pcm = bank.sourcePcm[static_cast<std::size_t>(note.row)];
      const double root = static_cast<double>(pcm.rootKey >= 0 ? pcm.rootKey : 60);
      const double sourceRate = pcm.sampleRate != 0 ? static_cast<double>(pcm.sampleRate) : 44100.0;
      rt.sample.step = sourceRate / static_cast<double>(config.sampleRate) *
                       std::pow(2.0, (note.pitch - root + static_cast<double>(pcm.tuneCents) / 100.0) / 12.0);
      rt.sample.looped = pcm.looped;
      rt.sample.loopStart = pcm.loopStart;
      rt.sample.loopEnd = pcm.loopEnd == 0 ? static_cast<std::uint32_t>(pcm.pcm.size()) : pcm.loopEnd;
      if (rt.sample.loopEnd > pcm.pcm.size()) rt.sample.loopEnd = static_cast<std::uint32_t>(pcm.pcm.size());
      if (rt.sample.loopStart >= rt.sample.loopEnd) rt.sample.looped = false;
      // Optional ADSR for converted/auditioned sample rows; leave neutral/empty rows bit-identical.
      if (note.row >= 0 && static_cast<std::size_t>(note.row) < bank.articulations.size()) {
        const AkaoArticulation& art = bank.articulations[static_cast<std::size_t>(note.row)];
        bool anyAdsr = false;
        for (std::uint8_t b : art.adsrFields) {
          if (b != 0) {
            anyAdsr = true;
            break;
          }
        }
        if (anyAdsr) {
          const double sr = static_cast<double>(std::max(1u, config.sampleRate));
          const PsxEnvelopeTimes env = measurePsxEnvelope(art.adsr, sr);
          const bool hasShape =
              !env.attackHolds &&
              (env.attackSeconds > 0.002 || env.sustainLevel < 0.99 ||
               env.sustainDecaySeconds > 0.001);
          if (hasShape) {
            rt.sample.envActive = true;
            rt.sample.envSustainLevel = std::clamp(env.sustainLevel, 0.0, 1.0);
            if (env.attackSeconds > 0.002) {
              rt.sample.envStage = 0;
              rt.sample.envGain = 0.0;
              rt.sample.envAttackInc = 1.0 / std::max(1.0, env.attackSeconds * sr);
            } else if (rt.sample.envSustainLevel < 0.99 && env.decaySeconds > 0.002) {
              rt.sample.envStage = 1;
              rt.sample.envGain = 1.0;
              rt.sample.envAttackInc = 1.0;
            } else {
              rt.sample.envStage = 2;
              rt.sample.envGain = rt.sample.envSustainLevel < 0.99 ? rt.sample.envSustainLevel : 1.0;
              rt.sample.envAttackInc = 1.0;
            }
            rt.sample.envDecayMul =
                env.decaySeconds > 0.0005 ? std::exp(-6.907755 / (env.decaySeconds * sr)) : 0.0;
            rt.sample.envSustainMul =
                env.sustainDecaySeconds > 0.001 ? std::exp(-6.907755 / (env.sustainDecaySeconds * sr)) : 1.0;
            const double relSec = env.releaseHolds ? 0.05 : std::max(0.005, env.releaseSeconds);
            rt.sample.envReleaseMul = std::exp(-6.907755 / (relSec * sr));
          }
        }
      }
    }
    updateSlotGains(slot);
    ++counters.notesStarted;
  }

  // A slur retunes the voice that is already sounding. It is deliberately not startSlot(): the
  // YM2612 envelope/phase/LFO state, the PSG divider phase, and the track gain all carry over; only
  // the pitch and the note's end move. The importer emits these notes for SMPS hold/slur spans and
  // for sustained VGM pitch changes, so an SMPS slur no longer becomes a fresh attack.
  bool canSlurInto(const SlotRuntime& rt, const SlotNote& note) const noexcept {
    if (!rt.active || rt.releasing) return false;
    if (rt.note.trackIndex != note.trackIndex || rt.note.program != note.program) return false;
    if (isFmKind(rt.note.kind) && isFmKind(note.kind)) return true;
    return (note.kind == config::GenesisVoiceKind::PsgTone ||
            note.kind == config::GenesisVoiceKind::PsgNoise) &&
           rt.note.kind == note.kind;
  }

  void retuneSlot(int slot, const SlotNote& note) {
    SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
    rt.note.endFrame = note.endFrame;
    rt.note.endTick = note.endTick;
    rt.note.pitch = note.pitch;
    rt.note.slideOriginPitch = note.slideOriginPitch;
    resetSlides(rt, note);
    if (isFmKind(note.kind)) {
      setFmFrequency(rt.fm, note.pitch + static_cast<double>(rt.fm.patch.pitchOffsetCents) / 100.0);
    } else {
      rt.psg.frequency = midiToHz(note.pitch);
    }
  }

  void stepEnvelopes() {
    ++egCounter;
    for (SlotRuntime& rt : runtime) {
      if (!rt.active || !rt.kindFm) continue;
      const int kc = chip::ym2612::keycode(rt.fm.fnum, rt.fm.block);
      bool allSilent = true;
      for (std::size_t i = 0; i < 4; ++i) {
        const config::FmOperator& patchOp = rt.fm.patch.operators[i];
        OpRuntime& op = rt.fm.op[i];
        const int sl = patchOp.sustainLevel == 15 ? 0x3E0 : static_cast<int>(patchOp.sustainLevel) << 5;
        if (op.state == 1 && op.env >= sl) {
          op.state = 2;
        }
        int rate = 0;
        switch (op.state) {
          case 0: rate = patchOp.attackRate; break;
          case 1: rate = patchOp.decayRate; break;
          case 2: rate = patchOp.sustainRate; break;
          default: rate = patchOp.releaseRate * 2 + 1; break;
        }
        const int scaled = rate != 0
                               ? std::min(63, rate * 2 + (kc >> (3 - std::min(3, static_cast<int>(patchOp.rateScaling)))))
                               : 0;
        const int shift = chip::ym2612::egShift(scaled);
        if (shift > 0 && (egCounter & ((1u << shift) - 1u)) != 0) {
          if (op.env < 1010) allSilent = false;
          continue;
        }
        const int inc =
            chip::ym2612::kEgInc[chip::ym2612::egRow(scaled)][(egCounter >> shift) & 7u];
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
        if (op.env < 1010) allSilent = false;
      }
      if (rt.fm.released && allSilent) {
        rt.active = false;
        ++counters.notesEnded;
      }
    }
  }

  static int opOutput(const OpRuntime& op, const config::FmOperator& patchOp, int modIndex,
                      int amOffset) noexcept {
    if (op.env >= 1023 && patchOp.totalLevel >= 127) return 0;
    int level = op.env + (static_cast<int>(patchOp.totalLevel) << 3) +
                (patchOp.amplitudeModulation ? amOffset : 0);
    if (level > 0x3FF) level = 0x3FF;
    std::uint32_t phaseIndex = static_cast<std::uint32_t>(op.phase * 1024.0) & 0x3FFu;
    if (phaseIndex < 0x400u) {
      phaseIndex = (phaseIndex + static_cast<std::uint32_t>(modIndex)) & 0x3FFu;
    }
    std::uint32_t q = phaseIndex & 0xFFu;
    if ((phaseIndex & 0x100u) != 0) q ^= 0xFFu;
    const SineTables& tables = sineTables();
    const std::uint32_t l = static_cast<std::uint32_t>(tables.logsin[q]) +
                            (static_cast<std::uint32_t>(level) << 2);
    if ((l >> 8) >= 13u) return 0;
    int out = static_cast<int>(((static_cast<std::uint32_t>(tables.exptab[(l & 0xFFu) ^ 0xFFu]) | 0x400u) << 2) >>
                               (l >> 8));
    if ((phaseIndex & 0x200u) != 0) out = -out;
    return out;
  }

  std::int32_t fmSample(SlotRuntime& rt, int& amOffset) noexcept {
    FmRuntime& fm = rt.fm;
    if (!fm.basePatch.morphFrames.empty()) {
      fm.morphElapsedMs += 1000.0 / kYmNativeRate;
      double tMs = fm.morphElapsedMs;
      if (fm.basePatch.morphLoop && fm.basePatch.morphLoopEndMs > fm.basePatch.morphLoopStartMs) {
        const double loopStart = static_cast<double>(fm.basePatch.morphLoopStartMs);
        const double loopLen = static_cast<double>(fm.basePatch.morphLoopEndMs - fm.basePatch.morphLoopStartMs);
        if (tMs >= loopStart + loopLen) {
          tMs = loopStart + std::fmod(tMs - loopStart, loopLen);
        }
      }
      const auto& frames = fm.basePatch.morphFrames;
      std::size_t idx = 0;
      for (std::size_t i = 0; i < frames.size(); ++i) {
        if (static_cast<double>(frames[i].offsetMs) <= tMs) idx = i;
        else break;
      }
      if (idx != fm.morphIndex) {
        fm.morphIndex = idx;
        const config::FmMorphKeyframe& kf = frames[idx];
        bool mulChanged = false;
        for (std::size_t i = 0; i < 4; ++i) {
          fm.patch.operators[i].totalLevel = kf.tl[i] & 0x7Fu;
          if (kf.hasMulChange && fm.patch.operators[i].mul != (kf.mul[i] & 0x0Fu)) {
            fm.patch.operators[i].mul = kf.mul[i] & 0x0Fu;
            mulChanged = true;
          }
        }
        fm.patch.feedback = kf.feedback & 7u;
        if (mulChanged) {
          // Recompute phase increments without resetting operator phase or envelopes.
          const int kc = chip::ym2612::keycode(fm.fnum, fm.block);
          for (std::size_t i = 0; i < 4; ++i) {
            const config::FmOperator& patchOp = fm.patch.operators[i];
            int dt = kDetune[patchOp.detune & 3u][kc];
            if ((patchOp.detune & 4u) != 0) dt = -dt;
            const std::int32_t base = (static_cast<std::int32_t>(fm.fnum) << fm.block) >> 1;
            const std::int32_t inc20 = patchOp.mul != 0 ? (base + dt) * patchOp.mul : (base + dt) >> 1;
            fm.op[i].increment = static_cast<double>(inc20) / 1048576.0;
          }
        }
      }
    }
    if (fm.lfoHz > 0.0) {
      fm.lfoPhase += fm.lfoHz / kYmNativeRate;
      if (fm.lfoPhase >= 1.0) fm.lfoPhase -= std::floor(fm.lfoPhase);
    }
    const double tri = 1.0 - 4.0 * std::abs(fm.lfoPhase - 0.5);  // -1..+1
    const double tri01 = 0.5 + 0.5 * tri;
    amOffset = fm.patch.ams == 0 ? 0 : (static_cast<int>(tri01 * 127.0) >> kAmShift[fm.patch.ams & 3u]);
    const double hardwarePmFactor =
        (fm.patch.lfoEnabled && fm.patch.pms != 0)
            ? std::pow(2.0, kPmCents[fm.patch.pms & 7u] * tri / 1200.0)
            : 1.0;
    double vibratoFactor = 1.0;
    if (fm.vibratoActive) {
      if (fm.vibratoDelaySteps > 0) {
        --fm.vibratoDelaySteps;
      } else {
        double wave = 0.0;
        if (fm.vibratoShape == 9) {
          // AKAO triangle starting at zero and rising: 0 -> +1 -> 0 -> -1.
          const double p = fm.vibratoPhase;
          wave = p < 0.25 ? 4.0 * p : p < 0.75 ? 2.0 - 4.0 * p : 4.0 * p - 4.0;
        } else if (fm.vibratoShape == 1) {
          wave = fm.vibratoPhase < 0.5 ? 1.0 : -1.0;
        } else {
          wave = std::sin(2.0 * kPi * fm.vibratoPhase);
        }
        vibratoFactor = std::pow(2.0, (fm.vibratoDepthCents * 0.5 * wave) / 1200.0);
        fm.vibratoPhase += fm.vibratoHz / kYmNativeRate;
        if (fm.vibratoPhase >= 1.0) fm.vibratoPhase -= std::floor(fm.vibratoPhase);
      }
    }
    const double pmFactor = hardwarePmFactor * vibratoFactor;
    const double pitchFactor = pmFactor * rt.slideFactor;
    for (OpRuntime& op : fm.op) {
      op.phase += op.increment * pitchFactor;
      if (op.phase >= 1.0) op.phase -= std::floor(op.phase);
    }
    std::int32_t feedback = 0;
    if (fm.patch.feedback != 0) {
      feedback = (fm.fbPrev[0] + fm.fbPrev[1]) >> (10 - fm.patch.feedback);
    }
    auto out = [&](int opIndex, std::int32_t mod) {
      return opOutput(fm.op[static_cast<std::size_t>(opIndex)], fm.patch.operators[static_cast<std::size_t>(opIndex)],
                      mod, amOffset);
    };
    const std::int32_t o1 = out(0, feedback);
    fm.fbPrev[0] = fm.fbPrev[1];
    fm.fbPrev[1] = o1;
    std::int32_t o2 = 0;
    std::int32_t o3 = 0;
    std::int32_t o4 = 0;
    std::int32_t acc = 0;
    switch (fm.patch.algorithm & 7u) {
      case 0:
        o2 = out(1, o1 >> 1);
        o3 = out(2, fm.memory >> 1);
        o4 = out(3, o3 >> 1);
        fm.memory = o2;
        acc = o4;
        break;
      case 1:
        o2 = out(1, 0);
        o3 = out(2, fm.memory >> 1);
        o4 = out(3, o3 >> 1);
        fm.memory = o1 + o2;
        acc = o4;
        break;
      case 2:
        o2 = out(1, 0);
        o3 = out(2, fm.memory >> 1);
        o4 = out(3, (o1 + o3) >> 1);
        fm.memory = o2;
        acc = o4;
        break;
      case 3:
        o2 = out(1, o1 >> 1);
        o3 = out(2, 0);
        o4 = out(3, (fm.memory + o3) >> 1);
        fm.memory = o2;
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
        o3 = out(2, fm.memory >> 1);
        o4 = out(3, o1 >> 1);
        fm.memory = o1;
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
    return acc;
  }

  static double polyBlep(double t, double dt) noexcept {
    if (dt <= 0.0) return 0.0;
    if (t < dt) {
      t /= dt;
      return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
      t = (t - 1.0) / dt;
      return t * t + t + t + 1.0;
    }
    return 0.0;
  }

  double psgSample(SlotRuntime& rt) noexcept {
    PsgRuntime& psg = rt.psg;
    double frequency = psg.frequency * rt.slideFactor;
    if (psg.vibratoActive) {
      if (psg.vibratoDelaySteps > 0) {
        --psg.vibratoDelaySteps;
      } else {
        const double wave = lfoWaveform(psg.vibratoShape, psg.vibratoPhase);
        frequency *= std::pow(2.0, (psg.vibratoDepthCents * 0.5 * wave) / 1200.0);
        psg.vibratoPhase += psg.vibratoHz / static_cast<double>(config.sampleRate);
        if (psg.vibratoPhase >= 1.0) psg.vibratoPhase -= std::floor(psg.vibratoPhase);
      }
    }
    const double dt = frequency / static_cast<double>(config.sampleRate);
    if (!psg.noise) {
      psg.phase += dt;
      if (psg.phase >= 1.0) psg.phase -= std::floor(psg.phase);
      double value = psg.phase < 0.5 ? 1.0 : -1.0;
      value += polyBlep(psg.phase, dt);
      double second = psg.phase + 0.5;
      if (second >= 1.0) second -= 1.0;
      value -= polyBlep(second, dt);
      return value;
    }
    // Every noise mode (NF 0..2 and NF=3 following tone 3) is stored at one eighth of its true shift
    // clock, so the AKAO 7-bit key stays in a normal MIDI range; this phase scale restores the real rate.
    // Sample-to-FM 2-channel PSG Noise supplies an explicit Tone 3 clock via `tone3ShiftHz`.
    const double noiseScale = 8.0;
    const double shiftHz =
        psg.tone3ShiftHz > 0.0 ? (psg.tone3ShiftHz * rt.slideFactor) : (frequency * noiseScale);
    psg.phase += psg.tone3ShiftHz > 0.0 ? (shiftHz / static_cast<double>(config.sampleRate))
                                        : (dt * noiseScale);
    if (psg.phase >= 1.0) {
      psg.phase -= std::floor(psg.phase);
      // The shift register is 16 bits. A periodic-noise write rotates it (one pulse every 16 shifts, so
      // shift-rate/16); white noise feeds back the Sega VDP taps 0x0009 (bit 0 xor bit 3). The old code
      // toggled bit 0 every shift for periodic noise, making it a square at shift-rate/2: three octaves
      // (8x) too high on the periodic modes.
      const unsigned feedback =
          psg.periodicNoise
              ? (psg.lfsr & 1u)
              : ((psg.lfsr & 1u) ^ ((psg.lfsr >> 3) & 1u));
      psg.lfsr = static_cast<std::uint16_t>((psg.lfsr >> 1) | ((feedback & 1u) << 15));
    }
    // A white-noise LFSR shifting faster than the output sample rate spreads its power above Nyquist. The
    // real chip's analog/anti-alias path keeps only sampleRate/shiftHz of that power, so its RMS is lower
    // by sqrt(sampleRate/shiftHz). Our state-per-sample renderer otherwise holds the fastest NF3 hi-hat
    // (Sonic 2's tone-3 period 0) at full-scale white noise, which made it a few dB too loud beside tones.
    const double bandLimit =
        shiftHz > static_cast<double>(config.sampleRate)
            ? std::sqrt(static_cast<double>(config.sampleRate) / shiftHz)
            : 1.0;
    return ((psg.lfsr & 1u) != 0 ? 1.0 : -1.0) * bandLimit;
  }

  static double readSample(const std::vector<std::int16_t>& pcm, int index) noexcept {
    if (pcm.empty()) return 0.0;
    if (index < 0) index = 0;
    if (static_cast<std::size_t>(index) >= pcm.size()) index = static_cast<int>(pcm.size()) - 1;
    return static_cast<double>(pcm[static_cast<std::size_t>(index)]) / 32768.0;
  }

  double sampleVoice(SlotRuntime& rt) noexcept {
    SampleRuntime& sample = rt.sample;
    if (sample.row < 0 || static_cast<std::size_t>(sample.row) >= bank.sourcePcm.size()) return 0.0;
    const auto& pcm = bank.sourcePcm[static_cast<std::size_t>(sample.row)].pcm;
    if (pcm.empty()) return 0.0;
    const int index = static_cast<int>(std::floor(sample.position));
    const double fraction = sample.position - static_cast<double>(index);
    const double p0 = readSample(pcm, index - 1);
    const double p1 = readSample(pcm, index);
    const double p2 = readSample(pcm, index + 1);
    const double p3 = readSample(pcm, index + 2);
    const double a0 = -0.5 * p0 + 1.5 * p1 - 1.5 * p2 + 0.5 * p3;
    const double a1 = p0 - 2.5 * p1 + 2.0 * p2 - 0.5 * p3;
    const double a2 = -0.5 * p0 + 0.5 * p2;
    const double a3 = p1;
    const double result = ((a0 * fraction + a1) * fraction + a2) * fraction + a3;
    sample.position += sample.step * rt.slideFactor;
    if (sample.looped && sample.loopEnd > sample.loopStart) {
      const double loopLength = static_cast<double>(sample.loopEnd - sample.loopStart);
      if (sample.position >= static_cast<double>(sample.loopEnd)) {
        sample.position = static_cast<double>(sample.loopStart) +
                          std::fmod(sample.position - static_cast<double>(sample.loopStart), loopLength);
      }
    } else if (sample.position >= static_cast<double>(pcm.size())) {
      rt.active = false;
      ++counters.notesEnded;
    }
    return result;
  }

  void render(float* left, float* right, std::size_t frames) noexcept {
    if (left == nullptr || right == nullptr) return;
    if (frames == 0) return;
    constexpr double kMasterScale = 0.5;
    const double fmScale = kMasterScale / 8192.0;
    // PicoDrive's SN76496 outputs unipolar 0..4608 (AC peak +-2304) against the YM2612's +-8191 full scale.
    // On a bipolar [-1, +1] wave, one PSG channel at volume 0 is 2304/8192 = 0.28125 of a full-scale FM voice.
    const double psgBox = 2304.0 / 8192.0;
    const double psgScale = kMasterScale * psgBox;
    const double ymStep = kYmNativeRate / static_cast<double>(std::max(1u, config.sampleRate));
    const double smoothOneMs = 1.0 - std::exp(-1.0 / (0.001 * static_cast<double>(std::max(1u, config.sampleRate))));

    for (std::size_t frameOffset = 0; frameOffset < frames; ++frameOffset) {
      const double tickNow = tickAtFrameF(static_cast<double>(frame));
      currentTick = tickNow;
      syncControls(tickNow);
      for (int slot = 0; slot < kInternalSlots; ++slot) {
        SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
        if (rt.active && !rt.releasing && frame >= rt.note.endFrame) {
          // A slurred continuation starts at this exact frame: retune the voice in the start loop
          // below instead of releasing it here. Otherwise the release would cut the voice the slur
          // is supposed to bend.
          bool slurPending = false;
          if (!suppressStarts) {
            const auto& slotNotes = notes[static_cast<std::size_t>(slot)];
            const std::size_t next = cursor[static_cast<std::size_t>(slot)];
            if (next < slotNotes.size()) {
              const SlotNote& pending = slotNotes[next];
              slurPending = pending.slurred && pending.startFrame <= frame && canSlurInto(rt, pending);
            }
          }
          if (!slurPending) releaseRuntime(rt);
        }
        updateSlotGains(slot);
      }
      if (!suppressStarts) {
        for (int slot = 0; slot < kInternalSlots; ++slot) {
          auto& slotNotes = notes[static_cast<std::size_t>(slot)];
          std::size_t& index = cursor[static_cast<std::size_t>(slot)];
          while (index < slotNotes.size() && slotNotes[index].startFrame <= frame) {
            SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
            if (slotNotes[index].slurred && canSlurInto(rt, slotNotes[index])) {
              retuneSlot(slot, slotNotes[index]);
            } else {
              startSlot(slot, slotNotes[index]);
            }
            ++index;
          }
        }
      }
      for (int slot = 0; slot < kInternalSlots; ++slot) {
        SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
        if (!rt.active) continue;
        syncSlides(rt, tickNow);
      }
      ymPhase += ymStep;
      while (ymPhase >= 1.0) {
        ymPhase -= 1.0;
        if (++ymEgDiv >= 3) {
          ymEgDiv = 0;
          stepEnvelopes();
        }
        for (int slot = 0; slot < kInternalSlots; ++slot) {
          SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
          if (!rt.active || !rt.kindFm) continue;
          rt.fm.prevSample = rt.fm.curSample;
          int dummyAm = 0;
          rt.fm.curSample = fmSample(rt, dummyAm);
        }
      }

      double sumLeft = 0.0;
      double sumRight = 0.0;
      for (int slot = 0; slot < kInternalSlots; ++slot) {
        SlotRuntime& rt = runtime[static_cast<std::size_t>(slot)];
        if (!rt.active) continue;
        if (rt.kindFm) {
          const double mono = static_cast<double>(rt.fm.prevSample) +
                              (static_cast<double>(rt.fm.curSample) -
                               static_cast<double>(rt.fm.prevSample)) *
                                  ymPhase;
          const double value = std::clamp(mono * rt.channelGain, -8192.0, 8191.0) * fmScale;
          sumLeft += value * rt.leftPan;
          sumRight += value * rt.rightPan;
          continue;
        }
        if (rt.note.kind == config::GenesisVoiceKind::PsgTone ||
            rt.note.kind == config::GenesisVoiceKind::PsgNoise) {
          const double wave = psgSample(rt);
          double envGain = 1.0;
          if (rt.psg.envActive) {
            switch (rt.psg.envStage) {
              case 0:
                rt.psg.envGain += rt.psg.envAttackInc;
                if (rt.psg.envGain >= 1.0) {
                  rt.psg.envGain = 1.0;
                  rt.psg.envStage = rt.psg.envSustainLevel < 0.99 ? 1 : 2;
                }
                break;
              case 1:
                rt.psg.envGain =
                    rt.psg.envSustainLevel +
                    (rt.psg.envGain - rt.psg.envSustainLevel) * rt.psg.envDecayMul;
                if (rt.psg.envGain <= rt.psg.envSustainLevel + 1.0e-4) {
                  rt.psg.envGain = rt.psg.envSustainLevel;
                  rt.psg.envStage = 2;
                }
                break;
              case 2:
                rt.psg.envGain *= rt.psg.envSustainMul;
                break;
              default:
                rt.psg.envGain *= rt.psg.envReleaseMul;
                if (rt.psg.envGain < 1.0e-4) {
                  rt.psg.envGain = 0.0;
                  rt.active = false;
                  ++counters.notesEnded;
                }
                break;
            }
            envGain = rt.psg.envGain;
            const double target = (rt.psg.releasing && rt.psg.envGain <= 1.0e-4) ? 0.0 : 1.0;
            rt.psg.smoothedGain += (target - rt.psg.smoothedGain) * smoothOneMs;
          } else {
            const double target = rt.psg.releasing ? 0.0 : 1.0;
            rt.psg.smoothedGain += (target - rt.psg.smoothedGain) * smoothOneMs;
            if (rt.psg.releasing && rt.psg.smoothedGain < 1.0e-4) {
              rt.active = false;
              ++counters.notesEnded;
            }
          }
          const double value = wave * psgScale * envGain * rt.psg.gain * rt.psg.smoothedGain * rt.channelGain;
          sumLeft += value * rt.leftPan;
          sumRight += value * rt.rightPan;
          continue;
        }
        const double wave = sampleVoice(rt);
        double envGain = 1.0;
        if (rt.sample.envActive) {
          switch (rt.sample.envStage) {
            case 0:
              rt.sample.envGain += rt.sample.envAttackInc;
              if (rt.sample.envGain >= 1.0) {
                rt.sample.envGain = 1.0;
                rt.sample.envStage = rt.sample.envSustainLevel < 0.99 ? 1 : 2;
              }
              break;
            case 1:
              rt.sample.envGain =
                  rt.sample.envSustainLevel +
                  (rt.sample.envGain - rt.sample.envSustainLevel) * rt.sample.envDecayMul;
              if (rt.sample.envGain <= rt.sample.envSustainLevel + 1.0e-4) {
                rt.sample.envGain = rt.sample.envSustainLevel;
                rt.sample.envStage = 2;
              }
              break;
            case 2:
              rt.sample.envGain *= rt.sample.envSustainMul;
              break;
            default:
              rt.sample.envGain *= rt.sample.envReleaseMul;
              if (rt.sample.envGain < 1.0e-4) {
                rt.sample.envGain = 0.0;
                rt.active = false;
                ++counters.notesEnded;
              }
              break;
          }
          envGain = rt.sample.envGain;
          // While envActive is handling the release tail, keep smoothedGain open.
          const double target = (rt.sample.releasing && rt.sample.envGain <= 1.0e-4) ? 0.0 : 1.0;
          rt.sample.smoothedGain += (target - rt.sample.smoothedGain) * smoothOneMs;
        } else {
          const double target = rt.sample.releasing ? 0.0 : 1.0;
          rt.sample.smoothedGain += (target - rt.sample.smoothedGain) * smoothOneMs;
          if (rt.sample.releasing && rt.sample.smoothedGain < 1.0e-4) {
            rt.active = false;
            ++counters.notesEnded;
          }
        }
        const double value = wave * kMasterScale * envGain * rt.sample.smoothedGain * rt.channelGain;
        sumLeft += value * rt.leftPan;
        sumRight += value * rt.rightPan;
      }
      left[frameOffset] = static_cast<float>(std::clamp(sumLeft, -1.0, 1.0));
      right[frameOffset] = static_cast<float>(std::clamp(sumRight, -1.0, 1.0));
      ++frame;
    }
    std::size_t active = 0;
    for (const SlotRuntime& rt : runtime) active += rt.active ? 1u : 0u;
    counters.activeVoices = active;
  }
};

GenesisRenderer::GenesisRenderer(const GenesisRendererConfig& config, const AkaoBank& bank)
    : config_(config), bank_(bank) {
  config_.sampleRate = std::max(1u, config_.sampleRate);
  config_.oversample = std::clamp(config_.oversample, 1, 4);
  impl_ = std::make_unique<Impl>(config_, bank_);
}

GenesisRenderer::~GenesisRenderer() = default;

bool GenesisRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  if (error != nullptr) error->clear();
  std::string validation;
  if (!validateHubSchedule(schedule, &validation)) {
    if (error != nullptr) *error = validation;
    return false;
  }
  schedule_ = schedule;
  impl_->schedule = schedule;
  impl_->buildTempo();
  impl_->configureControls();
  rebuildNoteSchedule();
  impl_->resetState();
  impl_->report.clear();
  impl_->report.push_back("genesis engine: " + std::to_string(impl_->plannedNotesWithVoice) + "/" +
                          std::to_string(impl_->plannedNotes) +
               " note(s) voiced; FM 6, PSG 4, RF5C164 8, PWM 4 cells; oversample " +
                          std::to_string(impl_->config.oversample));
  report_ = impl_->report;
  plannedNotes_ = impl_->plannedNotes;
  plannedNotesWithVoice_ = impl_->plannedNotesWithVoice;
  return true;
}

void GenesisRenderer::updateBankLive(const AkaoBank& updatedBank) {
  const std::uint64_t savedFrame = impl_->frame;
  const std::uint64_t savedMuted = impl_->mutedMask;
  const auto savedCounters = impl_->counters;
  const double savedYmPhase = impl_->ymPhase;
  const int savedYmEgDiv = impl_->ymEgDiv;
  const std::uint32_t savedEgCounter = impl_->egCounter;
  const std::array<SlotRuntime, kInternalSlots> savedRuntime = impl_->runtime;

  bank_ = updatedBank;
  impl_->bank = updatedBank;
  rebuildNoteSchedule();

  impl_->frame = savedFrame;
  impl_->mutedMask = savedMuted;
  impl_->counters = savedCounters;
  impl_->ymPhase = savedYmPhase;
  impl_->ymEgDiv = savedYmEgDiv;
  impl_->egCounter = savedEgCounter;
  impl_->runtime = savedRuntime;

  // Fast-forward every slot cursor to the first note at or after the current playhead.
  for (int slot = 0; slot < kInternalSlots; ++slot) {
    const auto& slotNotes = impl_->notes[static_cast<std::size_t>(slot)];
    std::size_t idx = 0;
    while (idx < slotNotes.size() && slotNotes[idx].startFrame < savedFrame) ++idx;
    impl_->cursor[static_cast<std::size_t>(slot)] = idx;
  }

  // Hot-swap currently sounding voices in-place (preserving phase & envelope) when their
  // bank row's patch changed, or gracefully release if the row switched chip kind.
  for (int slot = 0; slot < kInternalSlots; ++slot) {
    SlotRuntime& rt = impl_->runtime[static_cast<std::size_t>(slot)];
    if (!rt.active) continue;
    const int row = rt.note.row;
    const bool hasPatch =
        row >= 0 && static_cast<std::size_t>(row) < impl_->bank.genesisPatches.size();
    const config::GenesisPatch* patch =
        hasPatch ? &impl_->bank.genesisPatches[static_cast<std::size_t>(row)] : nullptr;
    if (rt.kindFm) {
      if (patch != nullptr && patch->kind == config::GenesisVoiceKind::Fm && patch->hasFm) {
        rt.fmPatch = patch->fm;
        rt.fm.basePatch = patch->fm;
        rt.fm.patch = patch->fm;
        rt.note.fm = patch->fm;
        impl_->setFmFrequency(rt.fm, rt.note.pitch +
                                         static_cast<double>(rt.fm.patch.pitchOffsetCents) / 100.0);
      } else if (patch != nullptr && patch->kind != config::GenesisVoiceKind::Fm) {
        impl_->releaseRuntime(rt);
      }
    } else if (rt.note.kind == config::GenesisVoiceKind::PsgTone ||
               rt.note.kind == config::GenesisVoiceKind::PsgNoise) {
      if (patch != nullptr && patch->kind == rt.note.kind) {
        rt.psg.gain = std::clamp(patch->psgGain, 0.0, 2.0);
        if (rt.note.kind == config::GenesisVoiceKind::PsgTone) {
          rt.note.psgPitchOffsetCents = patch->psgPitchOffsetCents;
          rt.psg.frequency =
              midiToHz(rt.note.pitch + static_cast<double>(patch->psgPitchOffsetCents) / 100.0);
        }
      } else if (patch != nullptr && patch->kind != rt.note.kind) {
        impl_->releaseRuntime(rt);
      }
    } else if (patch != nullptr && patch->kind != rt.note.kind) {
      impl_->releaseRuntime(rt);
    }
  }

  plannedNotes_ = impl_->plannedNotes;
  plannedNotesWithVoice_ = impl_->plannedNotesWithVoice;
}

void GenesisRenderer::rebuildNoteSchedule() {
  const HubSchedule& schedule = schedule_;
  impl_->notes = {};
  impl_->cursor = {};
  impl_->runtime = {};
  impl_->busyUntil = {};
  impl_->plannedNotes = 0;
  impl_->plannedNotesWithVoice = 0;

  const std::string& target = impl_->config.targetDriver;
  if (target == "segacd32x") {
    impl_->exposedSlots.clear();
    for (int i = 0; i < 18; ++i) impl_->exposedSlots.push_back(i);
    for (int i = 0; i < kPwmExposed; ++i) impl_->exposedSlots.push_back(kPwmFirst + i);
  } else if (target == "genesis32x" || target.find("32x") != std::string::npos) {
    impl_->exposedSlots.clear();
    for (int i = 0; i < 10; ++i) impl_->exposedSlots.push_back(i);
    for (int i = 0; i < kPwmExposed; ++i) impl_->exposedSlots.push_back(kPwmFirst + i);
  } else if (target == "segacd") {
    impl_->exposedSlots.resize(18);
    for (int i = 0; i < 18; ++i) impl_->exposedSlots[static_cast<std::size_t>(i)] = i;
  } else {
    impl_->exposedSlots.resize(10);
    for (int i = 0; i < 10; ++i) impl_->exposedSlots[static_cast<std::size_t>(i)] = i;
  }

  std::map<int, int> trackById;
  for (std::size_t t = 0; t < schedule.tracks.size(); ++t) {
    trackById[static_cast<int>(schedule.tracks[t].id)] = static_cast<int>(t);
  }
  impl_->lengthTicks = schedule.lengthTicks;
  std::uint64_t serial = 1;
  // A slurred note must continue the SAME hardware voice its track was using. Remember the slot each
  // hub track last landed on; a non-slurred note is allocated normally below.
  std::map<int, int> lastSlotByTrack;
  // Which tracks actually take the YM2612 melodic pool, in track order.  The
  // automatic overflow rule counts FM TRACKS (not raw track numbers), so a
  // drum/square track before them does not consume an FM ordinal.
  std::map<int, int> fmTrackOrdinal;
  int fmTrackCount = 0;
  const int ticksPerQuarter = std::max(1, schedule.ticksPerQuarter);
  (void)ticksPerQuarter;
  for (std::size_t trackLoop = 0; trackLoop < schedule.tracks.size(); ++trackLoop) {
    const ScheduleTrack& track = schedule.tracks[trackLoop];
    for (const ScheduleNote& note : track.notes) {
      impl_->plannedNotes++;
      const int sourceTrack = trackById.count(note.track) != 0 ? trackById[note.track]
                                                              : static_cast<int>(trackLoop);
      int row = -1;
      double effectivePitch = note.pitch;
      double regionVolume = 1.0;
      const hub::HubInstrument* matchedInstrument = nullptr;
      const hub::HubRegion* matchedRegion = nullptr;
      if (!note.instrumentId.empty()) {
        const int key = static_cast<int>(std::lround(note.pitch));
        for (const hub::HubInstrument& instrument : schedule.instruments) {
          if (instrument.id != note.instrumentId) continue;
          matchedInstrument = &instrument;
          for (const hub::HubRegion& region : instrument.regions) {
            if (key < region.lowKey || key > region.highKey) continue;
            matchedRegion = &region;
            if (const std::optional<int> ordinal = ordinalOfSampleId(region.sample);
                ordinal.has_value() && *ordinal >= 0 &&
                static_cast<std::size_t>(*ordinal) < impl_->bank.articulations.size()) {
              row = *ordinal;
            }
            break;
          }
          break;
        }
        if (row < 0 && matchedInstrument != nullptr && !matchedInstrument->regions.empty()) {
          const auto& regions = matchedInstrument->regions;
          const hub::HubRegion& nearest = key < regions.front().lowKey ? regions.front() : regions.back();
          matchedRegion = &nearest;
          if (const std::optional<int> ordinal = ordinalOfSampleId(nearest.sample);
              ordinal.has_value() && *ordinal >= 0 &&
              static_cast<std::size_t>(*ordinal) < impl_->bank.articulations.size()) {
            row = *ordinal;
          }
        }
        if (row < 0 &&
            (note.instrumentId.rfind("psx:art:", 0) == 0 ||
             note.instrumentId.rfind("snes:row:", 0) == 0)) {
          if (const std::optional<int> ordinal = ordinalOfSampleId(note.instrumentId);
              ordinal.has_value() && *ordinal >= 0 &&
              static_cast<std::size_t>(*ordinal) < impl_->bank.articulations.size()) {
            row = *ordinal;
          }
        }
      }
      if (row < 0 && note.program >= 0) {
        row = static_cast<int>(impl_->bank.articulationForProgram(note.program));
      }
      const bool keyMappedDrum =
          (note.percussion ||
           (matchedInstrument != nullptr && matchedInstrument->kind == hub::HubInstrument::Kind::Drum)) &&
          ((matchedInstrument != nullptr &&
            (matchedInstrument->gmBank >= 0 || matchedInstrument->regions.size() > 1)) ||
           (matchedRegion != nullptr &&
            (matchedRegion->lowKey > 0 || matchedRegion->highKey < 127 ||
             matchedRegion->pitchRatio != 1.0)));
      if (matchedRegion != nullptr) {
        regionVolume = std::clamp(matchedRegion->volume, 0.0, 2.0);
      }
      if (keyMappedDrum && row >= 0) {
        int sampleRoot = -1;
        if (matchedRegion != nullptr) {
          for (const hub::HubSample& sample : schedule.samples) {
            if (sample.id == matchedRegion->sample) {
              sampleRoot = sample.rootKey;
              break;
            }
          }
        }
        if (sampleRoot < 0 && static_cast<std::size_t>(row) < impl_->bank.articulations.size()) {
          sampleRoot = impl_->bank.articulations[static_cast<std::size_t>(row)].unityKey;
        }
        if (sampleRoot >= 0) effectivePitch = static_cast<double>(sampleRoot);
      }
      if (matchedRegion != nullptr && matchedRegion->pitchRatio != 1.0) {
        effectivePitch += 12.0 * std::log2(std::clamp(matchedRegion->pitchRatio, 1.0 / 64.0, 64.0));
      }
      config::GenesisPatch patch;
      bool hasPatch = row >= 0 && static_cast<std::size_t>(row) < impl_->bank.genesisPatches.size();
      if (hasPatch) {
        patch = impl_->bank.genesisPatches[static_cast<std::size_t>(row)];
        if (patch.kind == config::GenesisVoiceKind::Fm && !patch.hasFm) hasPatch = false;
      }

      SlotNote slotNote;
      slotNote.startTick = note.startTick;
      slotNote.endTick = std::max(note.startTick + 1, note.startTick + note.durationTicks);
      slotNote.trackIndex = sourceTrack;
      slotNote.program = note.program;
      slotNote.row = row;
      slotNote.pitch = effectivePitch;
      slotNote.slideOriginPitch = note.pitch;
      slotNote.velocity = std::clamp(note.velocity * regionVolume, 0.0, 1.0);
      slotNote.percussion = note.percussion || track.percussion;
      slotNote.slurred = note.slurred;
      slotNote.serial = serial++;
      if (hasPatch) {
        slotNote.kind = patch.kind;
        slotNote.fm = patch.fm;
        slotNote.hasFm = patch.hasFm;
        slotNote.psgNoise = patch.psgNoiseControl;
        slotNote.psgPitchOffsetCents = patch.psgPitchOffsetCents;
        slotNote.psgNoiseHz = patch.psgNoiseHz;
        slotNote.psgGain = patch.psgGain;
        slotNote.psgEnvActive = patch.psgEnvActive;
        slotNote.psgAttackSec = patch.psgAttackSec;
        slotNote.psgDecaySec = patch.psgDecaySec;
        slotNote.psgSustainLevel = patch.psgSustainLevel;
        slotNote.psgSustainDecaySec = patch.psgSustainDecaySec;
        slotNote.psgReleaseSec = patch.psgReleaseSec;
      } else {
        // Check whether an explicit per-track PSG route applies even if the row has no patch.
        const bool hasActiveTrackRoute =
            sourceTrack >= 0 &&
            static_cast<std::size_t>(sourceTrack) < impl_->bank.genesisTrackRoutes.size() &&
            impl_->bank.genesisTrackRoutes[static_cast<std::size_t>(sourceTrack)].active &&
            (impl_->bank.genesisTrackRoutes[static_cast<std::size_t>(sourceTrack)].kind ==
                 config::GenesisVoiceKind::PsgTone ||
             impl_->bank.genesisTrackRoutes[static_cast<std::size_t>(sourceTrack)].kind ==
                 config::GenesisVoiceKind::PsgNoise);
        if (!impl_->config.allowPlaceholderFallback && !hasActiveTrackRoute) {
          continue;
        }
        // A non-Genesis hub score can still be auditioned/exported through
        // this target.  The first six tracks play a default YM voice, the
        // next four a PSG tone; later tracks share the FM pool with stealing.
        slotNote.kind = sourceTrack >= 6 && sourceTrack < 10 ? config::GenesisVoiceKind::PsgTone
                                                             : config::GenesisVoiceKind::Fm;
        slotNote.fm = defaultFmPatch();
        slotNote.hasFm = true;
      }
      // An explicit per-track route wins over the row's own patch kind.  A forced PSG
      // track carries its own converted patch, so sharing a bank row with an FM track
      // never forces the other track onto the same chip.
      bool routed = false;
      if (sourceTrack >= 0 &&
          static_cast<std::size_t>(sourceTrack) < impl_->bank.genesisTrackRoutes.size()) {
        const AkaoBank::GenesisTrackRoute& route =
            impl_->bank.genesisTrackRoutes[static_cast<std::size_t>(sourceTrack)];
        if (route.active) {
          routed = true;
          if (route.kind == config::GenesisVoiceKind::Fm ||
              route.kind == config::GenesisVoiceKind::BakedFm) {
            slotNote.kind = config::GenesisVoiceKind::Fm;
            slotNote.hasFm = true;
            if (!hasPatch || !patch.hasFm) slotNote.fm = defaultFmPatch();
          } else if (route.kind == config::GenesisVoiceKind::PsgTone ||
                     route.kind == config::GenesisVoiceKind::PsgNoise) {
            slotNote.kind = route.kind;
            slotNote.hasFm = false;
            const config::GenesisPatch& gp = route.psgPatch;
            slotNote.psgNoise = gp.psgNoiseControl;
            slotNote.psgPitchOffsetCents = gp.psgPitchOffsetCents;
            slotNote.psgNoiseHz = gp.psgNoiseHz;
            slotNote.psgGain = gp.psgGain;
            slotNote.psgEnvActive = gp.psgEnvActive;
            slotNote.psgAttackSec = gp.psgAttackSec;
            slotNote.psgDecaySec = gp.psgDecaySec;
            slotNote.psgSustainLevel = gp.psgSustainLevel;
            slotNote.psgSustainDecaySec = gp.psgSustainDecaySec;
            slotNote.psgReleaseSec = gp.psgReleaseSec;
            patch.sourceChannel = gp.sourceChannel;
          }
        }
      }
      if (!routed && !isGenesisSourceDriver(schedule.sourceDriver) && !track.percussion &&
          slotNote.kind == config::GenesisVoiceKind::Fm) {
        // Automatic 8->6 overflow handling: the six YM2612 melodic slots belong to the
        // first six tracks that actually present an FM note.  Overflow melodic tracks use
        // the SN76489's three tone channels instead of stealing and truncating notes.
        // The user can still choose FM or PSG explicitly per track in the workbench.
        auto ordinal = fmTrackOrdinal.find(sourceTrack);
        if (ordinal == fmTrackOrdinal.end()) {
          ordinal = fmTrackOrdinal.emplace(sourceTrack, fmTrackCount++).first;
        }
        if (ordinal->second >= 6 && ordinal->second <= 8) {
          const config::GenesisPatch fallback = defaultPsgTonePatch();
          slotNote.kind = config::GenesisVoiceKind::PsgTone;
          slotNote.hasFm = false;
          slotNote.psgNoise = fallback.psgNoiseControl;
          slotNote.psgPitchOffsetCents = fallback.psgPitchOffsetCents;
          slotNote.psgNoiseHz = fallback.psgNoiseHz;
          slotNote.psgGain = fallback.psgGain;
          slotNote.psgEnvActive = fallback.psgEnvActive;
          patch.sourceChannel = fallback.sourceChannel;
        }
      }
      if (slotNote.kind == config::GenesisVoiceKind::PsgTone ||
          slotNote.kind == config::GenesisVoiceKind::PsgNoise) {
        // THE SAMPLE'S AMPLITUDE CONTOUR AND THE INSTRUMENT ADSR BOTH SHAPE THE PSG.
        // The converted patch carries the sample-fitted envelope; the track's hub lane
        // adds the instrument ADSR on top of it.  Combining (rather than replacing) keeps
        // a decaying timpani sample decaying even when the instrument ADSR sustains.
        const hub::HubAdsrLane* lane = nullptr;
        for (const hub::HubAdsrLane& candidate : track.envelopes) {
          if (candidate.tick > note.startTick) break;
          lane = &candidate;
        }
        if (lane != nullptr && instrumentEnvelopeHasShape(*lane)) {
          PsgEnvelopeShape sampleShape;
          sampleShape.active = slotNote.psgEnvActive;
          sampleShape.attackSec = slotNote.psgAttackSec;
          sampleShape.decaySec = slotNote.psgDecaySec;
          sampleShape.sustainLevel = slotNote.psgSustainLevel;
          sampleShape.sustainDecaySec = slotNote.psgSustainDecaySec;
          sampleShape.releaseSec = slotNote.psgReleaseSec;
          const PsgEnvelopeShape combined = combinePsgEnvelope(sampleShape, *lane);
          slotNote.psgEnvActive = combined.active;
          slotNote.psgAttackSec = combined.attackSec;
          slotNote.psgDecaySec = combined.decaySec;
          slotNote.psgSustainLevel = combined.sustainLevel;
          slotNote.psgSustainDecaySec = combined.sustainDecaySec;
          slotNote.psgReleaseSec = combined.releaseSec;
        }
      }
      // Decide the internal pool and a preferred slot.
      int poolFirst = kFmFirst;
      int poolCount = kFmCount;
      int preferred = 0;
      bool sampleAvailable = true;
      if (slotNote.kind == config::GenesisVoiceKind::Fm ||
          slotNote.kind == config::GenesisVoiceKind::BakedFm) {
        poolFirst = kFmFirst;
        poolCount = kFmCount;
        preferred = hasPatch && patch.sourceChannel >= 0 ? patch.sourceChannel : sourceTrack;
        preferred = std::clamp(preferred, 0, kFmCount - 1);
        if (slotNote.kind == config::GenesisVoiceKind::BakedFm && row >= 0 &&
            static_cast<std::size_t>(row) < impl_->bank.sourcePcm.size() &&
            !impl_->bank.sourcePcm[static_cast<std::size_t>(row)].pcm.empty()) {
          // A baked FM row is a sample for other targets, but on this target the
          // original patch is preferable.  If there is no patch, fall through
          // to PCM below.
          if (!slotNote.hasFm) slotNote.kind = config::GenesisVoiceKind::Dac;
        }
      } else if (slotNote.kind == config::GenesisVoiceKind::PsgTone ||
                 slotNote.kind == config::GenesisVoiceKind::PsgNoise) {
        if (row >= 0 && static_cast<std::size_t>(row) < impl_->bank.articulations.size()) {
          slotNote.rootKey = impl_->bank.articulations[static_cast<std::size_t>(row)].unityKey;
        }
        bool hasTone3Noise = false;
        for (const config::GenesisPatch& gp : impl_->bank.genesisPatches) {
          if (gp.kind == config::GenesisVoiceKind::PsgNoise &&
              (gp.psgNoiseControl & 3u) == 3u && gp.psgNoiseHz > 0.0) {
            hasTone3Noise = true;
            break;
          }
        }
        if (!hasTone3Noise) {
          for (const AkaoBank::GenesisTrackRoute& route : impl_->bank.genesisTrackRoutes) {
            if (!route.active || route.psgPatch.kind != config::GenesisVoiceKind::PsgNoise) continue;
            if ((route.psgPatch.psgNoiseControl & 3u) == 3u && route.psgPatch.psgNoiseHz > 0.0) {
              hasTone3Noise = true;
              break;
            }
          }
        }
        if (slotNote.kind == config::GenesisVoiceKind::PsgNoise) {
          poolFirst = kPsgFirst + 3;
          poolCount = 1;
          preferred = 0;
        } else {
          poolFirst = kPsgFirst;
          // Reserve PSG Tone channel 3 (index 2) whenever 2-channel Tone-3-clocked noise is in the bank.
          poolCount = hasTone3Noise ? 2 : 3;
          preferred = hasPatch && patch.sourceChannel >= 0 ? patch.sourceChannel : (sourceTrack - 6);
          preferred = std::clamp(preferred, 0, poolCount - 1);
        }
      } else if (slotNote.kind == config::GenesisVoiceKind::Rf5c164) {
        poolFirst = kRf5First;
        poolCount = kRf5Count;
        preferred = hasPatch && patch.sourceChannel >= 0 ? patch.sourceChannel : 0;
        preferred = std::clamp(preferred, 0, kRf5Count - 1);
        sampleAvailable = row >= 0 && static_cast<std::size_t>(row) < impl_->bank.sourcePcm.size() &&
                          !impl_->bank.sourcePcm[static_cast<std::size_t>(row)].pcm.empty();
      } else if (slotNote.kind == config::GenesisVoiceKind::Pwm ||
                 slotNote.kind == config::GenesisVoiceKind::Cda ||
                 slotNote.kind == config::GenesisVoiceKind::Stream) {
        // CDA and streamed sidecars share the hidden streaming slots: they
        // are audio tracks, not 32X PWM voices on a Sega CD session.  On the
        // 32X target those same slots are the four exposed PWM voices.
        poolFirst = kPwmFirst;
        poolCount = kPwmCount;
        preferred = hasPatch && patch.sourceChannel >= 0 ? patch.sourceChannel : 0;
        preferred = std::clamp(preferred, 0, kPwmCount - 1);
        sampleAvailable = row >= 0 && static_cast<std::size_t>(row) < impl_->bank.sourcePcm.size() &&
                          !impl_->bank.sourcePcm[static_cast<std::size_t>(row)].pcm.empty();
      } else if (slotNote.kind == config::GenesisVoiceKind::Dac) {
        // The YM2612's sixth channel is the DAC channel.  Its samples use the
        // FM pool's last slot so the VU strip still shows six FM cells.
        poolFirst = kFmFirst;
        poolCount = kFmCount;
        preferred = 5;
        sampleAvailable = row >= 0 && static_cast<std::size_t>(row) < impl_->bank.sourcePcm.size() &&
                          !impl_->bank.sourcePcm[static_cast<std::size_t>(row)].pcm.empty();
      } else {
        poolFirst = kFmFirst;
        poolCount = kFmCount;
        preferred = 0;
      }

      if (!sampleAvailable) {
        // Rows whose kind is sample-based but without PCM cannot be voiced;
        // skip them rather than making a loud default FM tone.
        if (isSampleKind(slotNote.kind)) {
          ++impl_->counters.missingSamples;
          continue;
        }
      }
      slotNote.startFrame = impl_->frameAtTick(slotNote.startTick);
      slotNote.endFrame = impl_->frameAtTick(slotNote.endTick);
      if (slotNote.endFrame <= slotNote.startFrame) slotNote.endFrame = slotNote.startFrame + 1;
      impl_->lengthTicks = std::max(impl_->lengthTicks, slotNote.endTick);

      int chosen = -1;
      if (slotNote.slurred) {
        const auto previous = lastSlotByTrack.find(sourceTrack);
        if (previous != lastSlotByTrack.end()) {
          const int candidate = previous->second;
          if (candidate >= poolFirst && candidate < poolFirst + poolCount) chosen = candidate;
        }
      }
      if (chosen < 0) {
        for (int offset = 0; offset < poolCount; ++offset) {
          const int candidate = poolFirst + ((preferred + offset) % poolCount);
          if (impl_->busyUntil[static_cast<std::size_t>(candidate)] <= slotNote.startFrame) {
            chosen = candidate;
            break;
          }
        }
      }
      if (chosen < 0) {
        std::uint64_t earliest = std::numeric_limits<std::uint64_t>::max();
        for (int offset = 0; offset < poolCount; ++offset) {
          const int candidate = poolFirst + offset;
          if (impl_->busyUntil[static_cast<std::size_t>(candidate)] < earliest) {
            earliest = impl_->busyUntil[static_cast<std::size_t>(candidate)];
            chosen = candidate;
          }
        }
      }
      impl_->busyUntil[static_cast<std::size_t>(chosen)] =
          std::max(impl_->busyUntil[static_cast<std::size_t>(chosen)], slotNote.endFrame);
      impl_->notes[static_cast<std::size_t>(chosen)].push_back(slotNote);
      lastSlotByTrack[sourceTrack] = chosen;
      impl_->plannedNotesWithVoice++;
    }
  }
  for (auto& slotNotes : impl_->notes) {
    std::stable_sort(slotNotes.begin(), slotNotes.end(),
                     [](const SlotNote& a, const SlotNote& b) {
                       if (a.startFrame != b.startFrame) return a.startFrame < b.startFrame;
                       return a.serial < b.serial;
                     });
    for (std::size_t i = 1; i < slotNotes.size(); ++i) {
      if (slotNotes[i].startFrame < slotNotes[i - 1].endFrame) {
        slotNotes[i - 1].endFrame = slotNotes[i].startFrame;
      }
    }
  }
  impl_->lengthTicks = std::max(impl_->lengthTicks, 1);
}

void GenesisRenderer::reset() noexcept { impl_->resetState(); }

void GenesisRenderer::releaseAll() noexcept {
  impl_->suppressStarts = true;
  for (SlotRuntime& rt : impl_->runtime) {
    if (rt.active) impl_->releaseRuntime(rt);
  }
}

void GenesisRenderer::setMutedTracks(std::uint64_t mask) noexcept { impl_->mutedMask = mask; }

void GenesisRenderer::setTrackGain(int track, int gain) noexcept {
  if (track < 0 || track >= 64) return;
  impl_->trackGainOverride[static_cast<std::size_t>(track)] = gain < 0 ? -1 : std::clamp(gain, 0, 127);
}

void GenesisRenderer::setTrackPan(int track, int pan) noexcept {
  if (track < 0 || track >= 64) return;
  impl_->trackPanOverride[static_cast<std::size_t>(track)] = pan < 0 ? -1 : std::clamp(pan, 0, 127);
}

void GenesisRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  impl_->render(left, right, frames);
}

std::uint64_t GenesisRenderer::frameAtTick(std::int32_t tick) const noexcept {
  return impl_->frameAtTick(tick);
}

std::int32_t GenesisRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return impl_->tickAtFrame(frame);
}

double GenesisRenderer::tickAtFrameF(double frame) const noexcept { return impl_->tickAtFrameF(frame); }

double GenesisRenderer::secondsAtTick(std::int32_t tick) const noexcept {
  return impl_->secondsAtTick(tick);
}

double GenesisRenderer::bpmAtTick(std::int32_t tick) const noexcept { return impl_->bpmAtTick(tick); }

std::int32_t GenesisRenderer::lengthTicks() const noexcept { return impl_->lengthTicks; }

std::size_t GenesisRenderer::soundingVoiceCount() const noexcept {
  std::size_t count = 0;
  for (const int slot : impl_->exposedSlots) {
    if (impl_->runtime[static_cast<std::size_t>(slot)].active) ++count;
  }
  return count;
}

std::size_t GenesisRenderer::voiceCapacity() const noexcept { return impl_->exposedSlots.size(); }

SdspVoiceView GenesisRenderer::voiceView(std::size_t slot) const noexcept {
  SdspVoiceView view;
  if (slot >= impl_->exposedSlots.size()) return view;
  const int internal = impl_->exposedSlots[slot];
  if (internal >= kPwmFirst) {
    const int lane = (internal - kPwmFirst) % kPwmExposed;
    double bestEnv = 0.0;
    for (int p = lane; p < kPwmCount; p += kPwmExposed) {
      const SlotRuntime& prt = impl_->runtime[static_cast<std::size_t>(kPwmFirst + p)];
      if (!prt.active) continue;
      view.active = true;
      view.track = prt.note.trackIndex;
      const double g = prt.sample.envActive ? prt.sample.envGain : prt.sample.smoothedGain;
      bestEnv = std::max(bestEnv, std::clamp(g, 0.0, 1.0));
    }
    view.envelope = bestEnv;
    return view;
  }
  const SlotRuntime& rt = impl_->runtime[static_cast<std::size_t>(internal)];
  if (!rt.active) return view;
  view.active = true;
  view.track = rt.note.trackIndex;
  if (rt.kindFm) {
    double level = 0.0;
    for (std::size_t i = 0; i < 4; ++i) {
      // The carriers are the same set the algorithm graph sums at its output.
      static constexpr std::uint8_t kCarriers[8] = {0x8, 0x8, 0x8, 0x8, 0xA, 0xE, 0xE, 0xF};
      if ((kCarriers[rt.fm.patch.algorithm & 7u] & (1u << i)) == 0) continue;
      level = std::max(level, 1.0 - static_cast<double>(rt.fm.op[i].env) / 1023.0);
    }
    view.envelope = std::clamp(level, 0.0, 1.0);
  } else if (rt.note.kind == config::GenesisVoiceKind::PsgTone ||
             rt.note.kind == config::GenesisVoiceKind::PsgNoise) {
    view.envelope = std::clamp(rt.psg.smoothedGain, 0.0, 1.0);
  } else {
    const double g = rt.sample.envActive ? rt.sample.envGain : rt.sample.smoothedGain;
    view.envelope = std::clamp(g, 0.0, 1.0);
  }
  return view;
}

RendererStatus GenesisRenderer::status() const noexcept {
  std::size_t active = 0;
  for (const SlotRuntime& rt : impl_->runtime) active += rt.active ? 1u : 0u;
  RendererStatus status = impl_->counters;
  status.activeVoices = active;
  return status;
}

}  // namespace akseq::play
