#include "akseq/codec/genesis/genesis_export.h"

#include "akseq/play/lfo_forms.h"

#include "akseq/config/fm_patch.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr double kYmClock = 7670454.0;
constexpr double kYmNativeRate = kYmClock / 144.0;
constexpr double kPsgClock = 3579545.0;

struct TempoConverter {
  int ppqn = 48;
  std::vector<hub::HubTempoPoint> points;

  double secondsAt(std::int32_t tick) const noexcept {
    if (points.empty()) return static_cast<double>(tick) * 0.5 / std::max(1, ppqn);
    std::size_t index = 0;
    for (std::size_t i = 1; i < points.size(); ++i) {
      if (points[i].tick <= tick) index = i;
      else break;
    }
    double seconds = 0.0;
    std::int32_t previousTick = 0;
    double previousBpm = 120.0;
    for (std::size_t i = 0; i <= index; ++i) {
      const hub::HubTempoPoint& point = points[i];
      if (i == 0) {
        previousTick = point.tick;
        previousBpm = point.bpm > 0.0 ? point.bpm : 120.0;
        continue;
      }
      seconds += static_cast<double>(point.tick - previousTick) * 60.0 / (previousBpm * ppqn);
      previousTick = point.tick;
      previousBpm = point.bpm > 0.0 ? point.bpm : 120.0;
    }
    if (index == 0) {
      const double startBpm = points[0].bpm > 0.0 ? points[0].bpm : 120.0;
      seconds += static_cast<double>(tick - points[0].tick) * 60.0 / (startBpm * ppqn);
    } else {
      seconds += static_cast<double>(tick - previousTick) * 60.0 / (previousBpm * ppqn);
    }
    return seconds;
  }

  std::uint64_t sampleAt(std::int32_t tick) const noexcept {
    return static_cast<std::uint64_t>(
        std::max<long long>(0, std::llround(secondsAt(tick) * 44100.0)));
  }
};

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

void ymPitch(double pitch, std::uint16_t& fnum, std::uint8_t& block) noexcept {
  const double hz = midiToHz(pitch);
  const double value = hz * 1048576.0 / kYmNativeRate;
  int blockValue = value > 0.0 ? static_cast<int>(std::floor(std::log2(value))) - 8 : 0;
  blockValue = std::clamp(blockValue, 0, 7);
  const double fn = value / std::ldexp(1.0, blockValue - 1);
  fnum = static_cast<std::uint16_t>(
      std::clamp(std::lround(std::isfinite(fn) ? fn : 0.0), 0L, 2047L));
  block = static_cast<std::uint8_t>(blockValue);
}

config::FmPatch defaultFmPatch() noexcept {
  config::FmPatch p;
  p.algorithm = 4;
  p.feedback = 4;
  for (std::size_t i = 0; i < 4; ++i) {
    p.operators[i].mul = i == 1 || i == 3 ? 2 : 1;
    p.operators[i].totalLevel = i == 1 ? 16 : i == 3 ? 24 : 0;
    p.operators[i].attackRate = 31;
    p.operators[i].decayRate = 8;
    p.operators[i].sustainRate = 8;
    p.operators[i].sustainLevel = 3;
    p.operators[i].releaseRate = 8;
  }
  return p;
}

struct TrackControl {
  std::vector<hub::HubControlPoint> points;
};

struct GainState {
  double volume = 1.0;
  double expression = 1.0;
  double pan = 0.0;
};

GainState gainAt(const TrackControl& control, std::int32_t tick) noexcept {
  GainState state;
  for (const hub::HubControlPoint& point : control.points) {
    if (point.tick > tick) break;
    if (point.param == hub::HubLevelParam::Volume) state.volume = std::clamp(point.value, 0.0, 1.0);
    else if (point.param == hub::HubLevelParam::Expression) state.expression = std::clamp(point.value, 0.0, 1.0);
    else if (point.param == hub::HubLevelParam::Pan) state.pan = std::clamp(point.value, -1.0, 1.0);
  }
  return state;
}

int psgAttenuation(double gain) noexcept {
  if (!(gain > 0.0001)) return 15;
  if (gain >= 1.0) return 0;
  const double db = -20.0 * std::log10(gain);
  return std::clamp(static_cast<int>(std::lround(db / 2.0)), 0, 15);
}

bool instrumentEnvelopeHasShape(const hub::HubAdsrLane& lane) noexcept {
  return lane.decaySeconds > 0.001 || lane.sustainLevel < 0.99 ||
         lane.sustainDecaySeconds > 0.001 || lane.attackSeconds > 0.005 ||
         lane.releaseSeconds > 0.02;
}

bool isGenesisSourceDriver(const std::string& id) noexcept {
  return id == "genesis" || id == "segacd" || id == "genesis32x" || id == "segacd32x";
}

// YM2612 channel pan is a hard L/R enable pair.  Keep a slightly panned instrument
// centred; commit to one side only when the pan or panbrello excursion reaches 90%.
std::uint8_t fmStereoBitsForPan(double pan) noexcept {
  if (pan <= -0.9) return 0x80u;  // left only
  if (pan >= 0.9) return 0x40u;   // right only
  return 0xC0u;                   // both channels (centre)
}

struct OutNote {
  std::size_t trackIndex = 0;
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::uint64_t startSample = 0;
  std::uint64_t endSample = 0;
  double pitch = 60.0;
  double velocity = 1.0;
  int program = -1;
  int row = -1;
  config::GenesisVoiceKind kind = config::GenesisVoiceKind::Fm;
  config::FmPatch fm{};
  bool hasFm = false;
  std::uint8_t noiseControl = 0;
  int psgPitchOffsetCents = 0;
  double psgNoiseHz = 0.0;
  double psgGain = 1.0;
  bool psgEnvActive = false;
  float psgAttackSec = 0.0f;
  float psgDecaySec = 0.0f;
  float psgSustainLevel = 1.0f;
  float psgSustainDecaySec = 0.0f;
  float psgReleaseSec = 0.05f;
  bool percussion = false;
  int rootKey = 60;
  int voice = -1;
  std::size_t serial = 0;
};

struct TimedCommand {
  std::uint64_t sample = 0;
  int order = 0;
  std::size_t serial = 0;
  std::vector<std::uint8_t> bytes;
};

class VgmBody {
 public:
  void addDataBlock(std::uint8_t type, std::vector<std::uint8_t> payload) {
    dataBlocks_.push_back({type, std::move(payload)});
  }
  void add(std::uint64_t sample, int order, std::vector<std::uint8_t> bytes) {
    commands_.push_back({sample, order, serial_++, std::move(bytes)});
  }
  void addYm(std::uint64_t sample, int order, std::uint8_t port, std::uint8_t reg, std::uint8_t value) {
    add(sample, order, {static_cast<std::uint8_t>(0x52u + (port & 1u)), reg, value});
  }
  void addPsg(std::uint64_t sample, int order, std::uint8_t value) {
    add(sample, order, {0x50u, value});
  }
  [[nodiscard]] std::vector<std::uint8_t> encode(std::uint64_t totalSamples,
                                                std::uint64_t loopStartSample, bool looped,
                                                std::uint32_t& loopFileOffset,
                                                std::vector<std::string>& diagnostics) {
    if (loopStartSample > totalSamples) loopStartSample = 0;
    if (looped) add(loopStartSample, -1000, {});
    std::stable_sort(commands_.begin(), commands_.end(), [](const TimedCommand& a, const TimedCommand& b) {
      if (a.sample != b.sample) return a.sample < b.sample;
      if (a.order != b.order) return a.order < b.order;
      return a.serial < b.serial;
    });
    std::vector<std::uint8_t> body;
    for (const auto& block : dataBlocks_) {
      // 0x67 0x66 tt size32 payload.  The size excludes this 7-byte
      // header and includes any type-specific prefix (none for PCM type 2).
      body.push_back(0x67);
      body.push_back(0x66);
      body.push_back(block.first);
      const std::uint32_t size = static_cast<std::uint32_t>(block.second.size());
      body.push_back(static_cast<std::uint8_t>(size & 0xFFu));
      body.push_back(static_cast<std::uint8_t>((size >> 8) & 0xFFu));
      body.push_back(static_cast<std::uint8_t>((size >> 16) & 0xFFu));
      body.push_back(static_cast<std::uint8_t>((size >> 24) & 0xFFu));
      body.insert(body.end(), block.second.begin(), block.second.end());
    }
    std::uint64_t cursor = 0;
    std::uint64_t loopBody = std::numeric_limits<std::uint64_t>::max();
    auto waitTo = [&](std::uint64_t target) {
      while (cursor < target) {
        const std::uint64_t remaining = target - cursor;
        const std::uint32_t chunk = static_cast<std::uint32_t>(std::min<std::uint64_t>(remaining, 65535u));
        body.push_back(0x61);
        body.push_back(static_cast<std::uint8_t>(chunk & 0xFFu));
        body.push_back(static_cast<std::uint8_t>((chunk >> 8) & 0xFFu));
        cursor += chunk;
      }
    };
    for (const TimedCommand& command : commands_) {
      waitTo(command.sample);
      if (command.order == -1000 && loopBody == std::numeric_limits<std::uint64_t>::max()) {
        loopBody = body.size();
      }
      body.insert(body.end(), command.bytes.begin(), command.bytes.end());
    }
    waitTo(totalSamples);
    body.push_back(0x66);
    if (looped && loopBody == std::numeric_limits<std::uint64_t>::max()) {
      diagnostics.push_back("VGM export: loop start was not reached; loop marker omitted");
      looped = false;
    }
    loopFileOffset = looped ? static_cast<std::uint32_t>(0x100u + loopBody) : 0;
    return body;
  }

 private:
  std::vector<std::pair<std::uint8_t, std::vector<std::uint8_t>>> dataBlocks_;
  std::vector<TimedCommand> commands_;
  std::size_t serial_ = 0;
};

void emitPatch(VgmBody& body, std::uint64_t sample, int channel, const config::FmPatch& patch,
               std::uint8_t stereo) {
  static constexpr std::array<unsigned, 4> kSlotToLogical{{0, 2, 1, 3}};
  const std::uint8_t port = static_cast<std::uint8_t>(channel / 3);
  const std::uint8_t local = static_cast<std::uint8_t>(channel % 3);
  body.addYm(sample, 0, 0, 0x22,
             static_cast<std::uint8_t>((patch.lfoEnabled ? 0x08u : 0u) | (patch.lfoRate & 7u)));
  for (unsigned slot = 0; slot < 4; ++slot) {
    const config::FmOperator& op = patch.operators[kSlotToLogical[slot]];
    const std::uint8_t base = static_cast<std::uint8_t>((slot << 2) | local);
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x30 + base),
               static_cast<std::uint8_t>((op.detune << 4) | (op.mul & 15u)));
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x40 + base),
               static_cast<std::uint8_t>(op.totalLevel & 0x7Fu));
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x50 + base),
               static_cast<std::uint8_t>((op.rateScaling << 6) | (op.attackRate & 31u)));
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x60 + base),
               static_cast<std::uint8_t>((op.amplitudeModulation ? 0x80u : 0u) | (op.decayRate & 31u)));
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x70 + base),
               static_cast<std::uint8_t>(op.sustainRate & 31u));
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x80 + base),
               static_cast<std::uint8_t>((op.sustainLevel << 4) | (op.releaseRate & 15u)));
    body.addYm(sample, 0, port, static_cast<std::uint8_t>(0x90 + base),
               static_cast<std::uint8_t>(op.ssgEg & 15u));
  }
  body.addYm(sample, 0, port, static_cast<std::uint8_t>(0xB0 + local),
             static_cast<std::uint8_t>(((patch.feedback & 7u) << 3) | (patch.algorithm & 7u)));
  body.addYm(sample, 0, port, static_cast<std::uint8_t>(0xB4 + local),
             static_cast<std::uint8_t>(stereo | ((patch.ams & 3u) << 4) | (patch.pms & 7u)));
  std::uint16_t fnum = 0;
  std::uint8_t block = 0;
  // The frequency is filled in by the caller after ymPitch; this helper is
  // deliberately split in emitPatchAndNote below.
  (void)fnum;
  (void)block;
}

void emitPatchAndNote(VgmBody& body, std::uint64_t sample, int channel, const config::FmPatch& patch,
                      double pitch, std::uint8_t stereo, bool noteOn) {
  emitPatch(body, sample, channel, patch, stereo);
  const std::uint8_t port = static_cast<std::uint8_t>(channel / 3);
  const std::uint8_t local = static_cast<std::uint8_t>(channel % 3);
  std::uint16_t fnum = 0;
  std::uint8_t block = 0;
  ymPitch(pitch + static_cast<double>(patch.pitchOffsetCents) / 100.0, fnum, block);
  body.addYm(sample, 1, port, static_cast<std::uint8_t>(0xA0 + local),
             static_cast<std::uint8_t>(fnum & 0xFFu));
  body.addYm(sample, 1, port, static_cast<std::uint8_t>(0xA4 + local),
             static_cast<std::uint8_t>(((block & 7u) << 3) | ((fnum >> 8) & 7u)));
  const std::uint8_t keyBase = static_cast<std::uint8_t>((channel >= 3 ? 0x04u : 0u) | (channel % 3));
  body.addYm(sample, 2, 0, 0x28, noteOn ? static_cast<std::uint8_t>(0xF0u | keyBase) : keyBase);
}

void emitPsgTone(VgmBody& body, std::uint64_t sample, int channel, std::uint16_t period,
                 int order = 0) {
  period = std::clamp<std::uint16_t>(period, 1, 1023);
  const std::uint8_t base = static_cast<std::uint8_t>(0x80u | ((channel & 3) << 5));
  body.addPsg(sample, order, static_cast<std::uint8_t>(base | (period & 0x0Fu)));
  body.addPsg(sample, order, static_cast<std::uint8_t>((period >> 4) & 0x3Fu));
}

void emitPsgVolume(VgmBody& body, std::uint64_t sample, int channel, int attenuation,
                   int order = 0) {
  const std::uint8_t base = static_cast<std::uint8_t>(0x80u | ((channel & 3) << 5) | 0x10u);
  body.addPsg(sample, order, static_cast<std::uint8_t>(base | (attenuation & 15)));
}

}  // namespace

base::Result<GenesisExportResult> exportGenesisVgm(const play::HubSchedule& plan, const play::AkaoBank& bank,
                                                    const config::InstrumentModel* model,
                                                    const GenesisExportOptions& options) {
  (void)options;
  GenesisExportResult result;
  TempoConverter tempo;
  tempo.ppqn = std::max(1, plan.ticksPerQuarter);
  tempo.points = plan.tempoMap;
  std::stable_sort(tempo.points.begin(), tempo.points.end(),
                   [](const hub::HubTempoPoint& a, const hub::HubTempoPoint& b) { return a.tick < b.tick; });
  if (tempo.points.empty() || tempo.points.front().tick > 0) {
    hub::HubTempoPoint initial;
    initial.tick = 0;
    initial.bpm = 120.0;
    tempo.points.insert(tempo.points.begin(), initial);
  }

  std::vector<TrackControl> controls(plan.tracks.size());
  for (std::size_t t = 0; t < plan.tracks.size(); ++t) {
    controls[t].points = plan.tracks[t].controls;
    std::stable_sort(controls[t].points.begin(), controls[t].points.end(),
                     [](const hub::HubControlPoint& a, const hub::HubControlPoint& b) { return a.tick < b.tick; });
  }

  // Pan at a VGM sample position, including the track's pan-LFO (panbrello).  The base
  // pan is the value in force at the note onset; the LFO starts at its lane point.
  const auto panAtSample = [&](std::size_t trackIndex, std::uint64_t sample, double basePan) {
    double pan = basePan;
    if (trackIndex >= plan.tracks.size()) return std::clamp(pan, -1.0, 1.0);
    const hub::HubPanLfo* active = nullptr;
    for (const hub::HubPanLfo& point : plan.tracks[trackIndex].panLfos) {
      if (tempo.sampleAt(point.tick) > sample) break;
      active = &point;
    }
    if (active != nullptr && active->rateHz > 0.0 && active->depth > 0.0) {
      const std::uint64_t start = tempo.sampleAt(active->tick);
      const double seconds =
          sample >= start ? static_cast<double>(sample - start) / 44100.0 : 0.0;
      double wave = 0.0;
      const play::LfoForm* form = play::lfoForm(static_cast<unsigned>(active->shape));
      if (form != nullptr && form->count > 3 && form->count - 3 > form->loopStart) {
        const double loopLength = static_cast<double>(form->count - 3 - form->loopStart);
        const double phase = std::min(seconds * active->rateHz * loopLength, 4.0e9);
        wave = static_cast<double>(form->value(static_cast<std::uint32_t>(phase))) / 32768.0;
      } else {
        wave = std::sin(2.0 * 3.14159265358979323846 * active->rateHz * seconds);
      }
      pan += active->depth * wave;
    }
    return std::clamp(pan, -1.0, 1.0);
  };

  std::vector<OutNote> notes;
  std::vector<std::string> skippedKinds;
  std::map<int, int> fmTrackOrdinal;
  int fmTrackCount = 0;
  for (std::size_t trackIndex = 0; trackIndex < plan.tracks.size(); ++trackIndex) {
    const play::ScheduleTrack& track = plan.tracks[trackIndex];
    for (const play::ScheduleNote& note : track.notes) {
      result.fmNotes += 0;
      OutNote out;
      out.trackIndex = trackIndex;
      out.startTick = note.startTick;
      out.endTick = std::max(note.startTick + 1, note.startTick + note.durationTicks);
      int row = -1;
      double effectivePitch = note.pitch;
      double regionVolume = 1.0;
      const hub::HubInstrument* matchedInstrument = nullptr;
      const hub::HubRegion* matchedRegion = nullptr;
      if (!note.instrumentId.empty()) {
        const int key = static_cast<int>(std::lround(note.pitch));
        for (const hub::HubInstrument& instrument : plan.instruments) {
          if (instrument.id != note.instrumentId) continue;
          matchedInstrument = &instrument;
          for (const hub::HubRegion& region : instrument.regions) {
            if (key < region.lowKey || key > region.highKey) continue;
            matchedRegion = &region;
            if (const std::optional<int> ordinal = ordinalOfSampleId(region.sample);
                ordinal.has_value() && *ordinal >= 0 &&
                static_cast<std::size_t>(*ordinal) < bank.articulations.size()) {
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
              static_cast<std::size_t>(*ordinal) < bank.articulations.size()) {
            row = *ordinal;
          }
        }
        if (row < 0 &&
            (note.instrumentId.rfind("psx:art:", 0) == 0 ||
             note.instrumentId.rfind("snes:row:", 0) == 0)) {
          if (const std::optional<int> ordinal = ordinalOfSampleId(note.instrumentId);
              ordinal.has_value() && *ordinal >= 0 &&
              static_cast<std::size_t>(*ordinal) < bank.articulations.size()) {
            row = *ordinal;
          }
        }
      }
      if (row < 0 && note.program >= 0) {
        row = static_cast<int>(bank.articulationForProgram(note.program));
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
          for (const hub::HubSample& sample : plan.samples) {
            if (sample.id == matchedRegion->sample) {
              sampleRoot = sample.rootKey;
              break;
            }
          }
        }
        if (sampleRoot < 0 && static_cast<std::size_t>(row) < bank.articulations.size()) {
          sampleRoot = bank.articulations[static_cast<std::size_t>(row)].unityKey;
        }
        if (sampleRoot >= 0) effectivePitch = static_cast<double>(sampleRoot);
      }
      if (matchedRegion != nullptr && matchedRegion->pitchRatio != 1.0) {
        effectivePitch += 12.0 * std::log2(std::clamp(matchedRegion->pitchRatio, 1.0 / 64.0, 64.0));
      }
      out.pitch = effectivePitch;
      out.velocity = std::clamp(note.velocity * regionVolume, 0.0, 1.0);
      out.percussion = note.percussion || track.percussion;
      out.program = note.program;
      out.row = row;
      if (row >= 0 && static_cast<std::size_t>(row) < bank.articulations.size()) {
        out.rootKey = bank.articulations[static_cast<std::size_t>(row)].unityKey;
      }
      bool hasPatch = out.row >= 0 && static_cast<std::size_t>(out.row) < bank.genesisPatches.size();
      config::GenesisPatch patch;
      if (hasPatch) {
        patch = bank.genesisPatches[static_cast<std::size_t>(out.row)];
        if (patch.kind == config::GenesisVoiceKind::Fm && !patch.hasFm) hasPatch = false;
      }
      if (hasPatch) {
        out.kind = patch.kind;
        out.fm = patch.fm;
        out.hasFm = patch.hasFm;
        out.noiseControl = patch.psgNoiseControl;
        out.psgPitchOffsetCents = patch.psgPitchOffsetCents;
        out.psgNoiseHz = patch.psgNoiseHz;
        out.psgGain = patch.psgGain;
        out.psgEnvActive = patch.psgEnvActive;
        out.psgAttackSec = patch.psgAttackSec;
        out.psgDecaySec = patch.psgDecaySec;
        out.psgSustainLevel = patch.psgSustainLevel;
        out.psgSustainDecaySec = patch.psgSustainDecaySec;
        out.psgReleaseSec = patch.psgReleaseSec;
      } else {
        out.kind = trackIndex >= 6 && trackIndex < 10 ? config::GenesisVoiceKind::PsgTone
                                                      : config::GenesisVoiceKind::Fm;
        out.fm = defaultFmPatch();
        out.hasFm = true;
      }
      if (model != nullptr) {
        for (const config::Instrument& instrument : model->instruments) {
          if (instrument.program == note.program && instrument.hasFm) {
            out.fm = instrument.fmPatch;
            out.hasFm = true;
            out.kind = config::GenesisVoiceKind::Fm;
            break;
          }
        }
      }
      // Explicit per-track routing (the workbench's "push this track to PSG") wins
      // over the row's own converted patch kind.  Auto mode leaves the row in charge,
      // except that a converted non-Genesis song routes its overflow melodic tracks
      // onto the three PSG tone channels instead of truncating notes in the 6-voice
      // YM2612 melodic pool.
      bool routed = false;
      if (trackIndex < bank.genesisTrackRoutes.size()) {
        const play::AkaoBank::GenesisTrackRoute& route = bank.genesisTrackRoutes[trackIndex];
        if (route.active) {
          routed = true;
          if (route.kind == config::GenesisVoiceKind::Fm ||
              route.kind == config::GenesisVoiceKind::BakedFm) {
            out.kind = config::GenesisVoiceKind::Fm;
            if (!out.hasFm) {
              out.fm = defaultFmPatch();
              out.hasFm = true;
            }
          } else if (route.kind == config::GenesisVoiceKind::PsgTone ||
                     route.kind == config::GenesisVoiceKind::PsgNoise) {
            const config::GenesisPatch& gp = route.psgPatch;
            out.kind = route.kind;
            out.hasFm = false;
            out.noiseControl = gp.psgNoiseControl;
            out.psgPitchOffsetCents = gp.psgPitchOffsetCents;
            out.psgNoiseHz = gp.psgNoiseHz;
            out.psgGain = gp.psgGain;
            out.psgEnvActive = gp.psgEnvActive;
            out.psgAttackSec = gp.psgAttackSec;
            out.psgDecaySec = gp.psgDecaySec;
            out.psgSustainLevel = gp.psgSustainLevel;
            out.psgSustainDecaySec = gp.psgSustainDecaySec;
            out.psgReleaseSec = gp.psgReleaseSec;
          }
        }
      }
      if (!routed && !isGenesisSourceDriver(plan.sourceDriver) && !out.percussion &&
          out.kind == config::GenesisVoiceKind::Fm) {
        auto ordinal = fmTrackOrdinal.find(static_cast<int>(trackIndex));
        if (ordinal == fmTrackOrdinal.end()) {
          ordinal = fmTrackOrdinal.emplace(static_cast<int>(trackIndex), fmTrackCount++).first;
        }
        if (ordinal->second >= 6 && ordinal->second <= 8) {
          out.kind = config::GenesisVoiceKind::PsgTone;
          out.hasFm = false;
          out.noiseControl = 0;
          out.psgPitchOffsetCents = 0;
          out.psgNoiseHz = 0.0;
          out.psgGain = 0.7;
          out.psgEnvActive = false;
        }
      }
      if (out.kind == config::GenesisVoiceKind::PsgTone ||
          out.kind == config::GenesisVoiceKind::PsgNoise) {
        const play::ScheduleTrack& sourceTrack = plan.tracks[trackIndex];
        const hub::HubAdsrLane* lane = nullptr;
        for (const hub::HubAdsrLane& candidate : sourceTrack.envelopes) {
          if (candidate.tick > note.startTick) break;
          lane = &candidate;
        }
        if (lane != nullptr && instrumentEnvelopeHasShape(*lane)) {
          out.psgEnvActive = true;
          out.psgAttackSec = static_cast<float>(std::clamp(lane->attackSeconds, 0.0, 0.5));
          out.psgDecaySec = static_cast<float>(std::clamp(lane->decaySeconds, 0.005, 1.5));
          out.psgSustainLevel =
              static_cast<float>(std::clamp(lane->sustainLevel, 0.02, 1.0));
          out.psgSustainDecaySec =
              static_cast<float>(std::clamp(lane->sustainDecaySeconds, 0.0, 4.0));
          out.psgReleaseSec =
              static_cast<float>(std::clamp(lane->releaseSeconds, 0.008, 2.0));
        }
      }
      if (out.kind != config::GenesisVoiceKind::Fm &&
          out.kind != config::GenesisVoiceKind::PsgTone &&
          out.kind != config::GenesisVoiceKind::PsgNoise &&
          out.kind != config::GenesisVoiceKind::Rf5c164 &&
          out.kind != config::GenesisVoiceKind::Pwm &&
          out.kind != config::GenesisVoiceKind::Dac) {
        const std::string kindName = std::to_string(static_cast<unsigned>(out.kind));
        if (std::find(skippedKinds.begin(), skippedKinds.end(), kindName) == skippedKinds.end()) {
          skippedKinds.push_back(kindName);
        }
        result.skippedNotes++;
        continue;
      }
      out.startSample = tempo.sampleAt(out.startTick);
      out.endSample = std::max(out.startSample + 1, tempo.sampleAt(out.endTick));
      out.serial = notes.size();
      notes.push_back(out);
    }
  }
  if (!skippedKinds.empty()) {
    result.diagnostics.push_back("VGM export: skipped sample-only chips (voice kinds " +
                                 std::to_string(skippedKinds.size()) +
                                 "); the VGM writer currently encodes YM2612 FM/DAC, SN76489, RF5C164 and 32X PWM voices");
  }
  std::stable_sort(notes.begin(), notes.end(), [](const OutNote& a, const OutNote& b) {
    if (a.startSample != b.startSample) return a.startSample < b.startSample;
    return a.serial < b.serial;
  });

  // Pre-compute pitched YM2612 DAC active intervals so FM allocation avoids channel 5
  // (FM6) while the shared DAC is sounding whenever channels 0..4 are free.
  std::vector<std::pair<std::uint64_t, std::uint64_t>> dacIntervals;
  for (const OutNote& note : notes) {
    if (note.kind != config::GenesisVoiceKind::Dac) continue;
    if (note.row < 0 || static_cast<std::size_t>(note.row) >= bank.sourcePcm.size()) continue;
    const auto& pcm = bank.sourcePcm[static_cast<std::size_t>(note.row)];
    if (pcm.pcm.empty()) continue;
    const double rate = pcm.sampleRate > 0 ? static_cast<double>(pcm.sampleRate) : 44100.0;
    const double root = static_cast<double>(pcm.rootKey >= 0 ? pcm.rootKey : 60);
    const double pitchRatio =
        std::pow(2.0, (note.pitch - root + static_cast<double>(pcm.tuneCents) / 100.0) / 12.0);
    const double effectiveRate = std::max(1000.0, rate * pitchRatio);
    const std::uint64_t clipSamples =
        static_cast<std::uint64_t>(std::max(1.0, std::ceil(static_cast<double>(pcm.pcm.size()) * 44100.0 / effectiveRate)));
    const std::uint64_t end = pcm.looped ? note.endSample : std::max(note.endSample, note.startSample + clipSamples);
    dacIntervals.emplace_back(note.startSample, end);
  }
  const auto overlapsDac = [&](std::uint64_t start, std::uint64_t end) noexcept {
    for (const auto& iv : dacIntervals) {
      if (start < iv.second && iv.first < end) return true;
    }
    return false;
  };

  // Pre-compute intervals where SN76489 Noise uses rate=3 (clocked silently by Tone 3),
  // so melodic PSG Tone notes avoid channel 2 and never clobber the noise clock.
  std::vector<std::pair<std::uint64_t, std::uint64_t>> psgTone3NoiseIntervals;
  for (const OutNote& note : notes) {
    if (note.kind == config::GenesisVoiceKind::PsgNoise && (note.noiseControl & 3u) == 3u) {
      psgTone3NoiseIntervals.emplace_back(note.startSample, note.endSample);
    }
  }
  const auto overlapsTone3Noise = [&](std::uint64_t start, std::uint64_t end) noexcept {
    for (const auto& iv : psgTone3NoiseIntervals) {
      if (start < iv.second && iv.first < end) return true;
    }
    return false;
  };

  // Allocate physical channels by note interval, keeping a track's preferred
  // source channel whenever it is free.
  std::array<std::int64_t, 6> fmEnd{{-1, -1, -1, -1, -1, -1}};
  std::array<std::int64_t, 4> psgEnd{{-1, -1, -1, -1}};
  std::array<int, 6> fmOwner{{-1, -1, -1, -1, -1, -1}};
  std::array<int, 4> psgOwner{{-1, -1, -1, -1}};
  std::vector<std::size_t> noteIndex;  // not needed beyond allocation
  for (std::size_t i = 0; i < notes.size(); ++i) {
    OutNote& note = notes[i];
    const bool fm = note.kind == config::GenesisVoiceKind::Fm;
    if (fm) {
      const bool avoidCh6 = overlapsDac(note.startSample, note.endSample);
      const int poolCount = avoidCh6 ? 5 : 6;
      int preferred = (note.row >= 0 && static_cast<std::size_t>(note.row) < bank.genesisPatches.size())
                          ? bank.genesisPatches[static_cast<std::size_t>(note.row)].sourceChannel
                          : static_cast<int>(note.trackIndex);
      if (preferred < 0) preferred = static_cast<int>(note.trackIndex);
      preferred = std::clamp(preferred, 0, poolCount - 1);
      int chosen = -1;
      for (int offset = 0; offset < poolCount; ++offset) {
        const int candidate = (preferred + offset) % poolCount;
        if (fmEnd[static_cast<std::size_t>(candidate)] <= static_cast<std::int64_t>(note.startSample)) {
          chosen = candidate;
          break;
        }
      }
      if (chosen < 0) {
        chosen = 0;
        for (int c = 1; c < poolCount; ++c) {
          if (fmEnd[static_cast<std::size_t>(c)] < fmEnd[static_cast<std::size_t>(chosen)]) chosen = c;
        }
        const int owner = fmOwner[static_cast<std::size_t>(chosen)];
        if (owner >= 0) {
          notes[static_cast<std::size_t>(owner)].endSample = note.startSample;
        }
      }
      note.voice = chosen;
      fmOwner[static_cast<std::size_t>(chosen)] = static_cast<int>(i);
      fmEnd[static_cast<std::size_t>(chosen)] = static_cast<std::int64_t>(note.endSample);
    } else if (note.kind == config::GenesisVoiceKind::PsgTone ||
               note.kind == config::GenesisVoiceKind::PsgNoise) {
      int chosen = -1;
      if (note.kind == config::GenesisVoiceKind::PsgNoise) {
        chosen = 3;
        const int owner = psgOwner[3];
        if (owner >= 0 && psgEnd[3] > static_cast<std::int64_t>(note.startSample)) {
          notes[static_cast<std::size_t>(owner)].endSample = note.startSample;
        }
      } else {
        const int poolCount = overlapsTone3Noise(note.startSample, note.endSample) ? 2 : 3;
        int preferred = static_cast<int>(note.trackIndex) - 6;
        if (note.row >= 0 && static_cast<std::size_t>(note.row) < bank.genesisPatches.size() &&
            bank.genesisPatches[static_cast<std::size_t>(note.row)].sourceChannel >= 0) {
          preferred = bank.genesisPatches[static_cast<std::size_t>(note.row)].sourceChannel;
        }
        preferred = std::clamp(preferred, 0, poolCount - 1);
        for (int offset = 0; offset < poolCount; ++offset) {
          const int candidate = (preferred + offset) % poolCount;
          if (psgEnd[static_cast<std::size_t>(candidate)] <= static_cast<std::int64_t>(note.startSample)) {
            chosen = candidate;
            break;
          }
        }
        if (chosen < 0) {
          chosen = 0;
          for (int c = 1; c < poolCount; ++c) {
            if (psgEnd[static_cast<std::size_t>(c)] < psgEnd[static_cast<std::size_t>(chosen)]) chosen = c;
          }
          const int owner = psgOwner[static_cast<std::size_t>(chosen)];
          if (owner >= 0) notes[static_cast<std::size_t>(owner)].endSample = note.startSample;
        }
      }
      note.voice = chosen;
      psgOwner[static_cast<std::size_t>(chosen)] = static_cast<int>(i);
      psgEnd[static_cast<std::size_t>(chosen)] = static_cast<std::int64_t>(note.endSample);
    }
  }
  // RF5C164 registers: eight fixed channels.  Their allocation is separate
  // from the FM and PSG pools because this chip has its own voice table.
  {
    std::array<std::int64_t, 8> rfEnd;
    std::array<int, 8> rfOwner;
    rfEnd.fill(-1);
    rfOwner.fill(-1);
    for (std::size_t i = 0; i < notes.size(); ++i) {
      OutNote& note = notes[i];
      if (note.kind != config::GenesisVoiceKind::Rf5c164) continue;
      int preferred = note.row >= 0 && static_cast<std::size_t>(note.row) < bank.genesisPatches.size()
                          ? bank.genesisPatches[static_cast<std::size_t>(note.row)].sourceChannel
                          : 0;
      preferred = std::clamp(preferred, 0, 7);
      int chosen = -1;
      for (int offset = 0; offset < 8; ++offset) {
        const int candidate = (preferred + offset) % 8;
        if (rfEnd[static_cast<std::size_t>(candidate)] <= static_cast<std::int64_t>(note.startSample)) {
          chosen = candidate;
          break;
        }
      }
      if (chosen < 0) {
        chosen = 0;
        for (int c = 1; c < 8; ++c) {
          if (rfEnd[static_cast<std::size_t>(c)] < rfEnd[static_cast<std::size_t>(chosen)]) chosen = c;
        }
        const int owner = rfOwner[static_cast<std::size_t>(chosen)];
        if (owner >= 0) notes[static_cast<std::size_t>(owner)].endSample = note.startSample;
      }
      note.voice = chosen;
      rfOwner[static_cast<std::size_t>(chosen)] = static_cast<int>(i);
      rfEnd[static_cast<std::size_t>(chosen)] = static_cast<std::int64_t>(note.endSample);
    }
  }
  // 32X PWM: left/right half of the stereo stream.  Source channels 0 and 1
  // are the two stereo halves; a note is one long stream covering the tune.
  {
    std::array<std::int64_t, 2> pwmEnd{{-1, -1}};
    std::array<int, 2> pwmOwner{{-1, -1}};
    for (std::size_t i = 0; i < notes.size(); ++i) {
      OutNote& note = notes[i];
      if (note.kind != config::GenesisVoiceKind::Pwm) continue;
      int preferred = note.row >= 0 && static_cast<std::size_t>(note.row) < bank.genesisPatches.size()
                          ? bank.genesisPatches[static_cast<std::size_t>(note.row)].sourceChannel
                          : 0;
      preferred = std::clamp(preferred, 0, 1);
      int chosen = -1;
      if (pwmEnd[static_cast<std::size_t>(preferred)] <= static_cast<std::int64_t>(note.startSample)) {
        chosen = preferred;
      } else {
        chosen = pwmEnd[0] <= pwmEnd[1] ? 0 : 1;
        const int owner = pwmOwner[static_cast<std::size_t>(chosen)];
        if (owner >= 0) notes[static_cast<std::size_t>(owner)].endSample = note.startSample;
      }
      note.voice = chosen;
      pwmOwner[static_cast<std::size_t>(chosen)] = static_cast<int>(i);
      pwmEnd[static_cast<std::size_t>(chosen)] = static_cast<std::int64_t>(note.endSample);
    }
  }

  // RF5C164 PCM image & optional dynamic 64 KiB RAM paging.
  // Every distinct source sample is encoded into sign-magnitude bytes at a
  // 256-byte-aligned offset in one VGM ROM data block (type 0x02), terminating
  // at `loopEnd` when looped (so loopEnd is never overrun).  If the total bank
  // exceeds 64 KiB, a 256-page RAM manager streams samples on demand via 0x68
  // RAM writes right before each note-on, evicting inactive pages first.
  constexpr double kRf5cClock = 12500000.0;
  constexpr double kRf5cRate = kRf5cClock / 384.0;
  struct RfRomSample {
    std::uint32_t romOffset = 0;
    std::uint32_t byteLen = 0;    // includes 0xFF terminator
    std::uint32_t pages = 0;      // ceil(byteLen / 256)
    std::uint32_t loopOffset = 0; // relative byte offset of loop start (or byteLen-1 for one-shot)
    std::int32_t residentPage = -1;
  };
  std::vector<std::uint8_t> rfRomBlock;
  std::vector<RfRomSample> rfSamples(bank.sourcePcm.size());
  std::vector<bool> rfUsed(bank.sourcePcm.size(), false);
  bool hasRf5c = false;
  std::size_t rfSkipped = 0;
  for (OutNote& note : notes) {
    if (note.kind != config::GenesisVoiceKind::Rf5c164) continue;
    if (note.row < 0 || static_cast<std::size_t>(note.row) >= bank.sourcePcm.size()) {
      note.voice = -1;
      ++rfSkipped;
      continue;
    }
    const std::size_t row = static_cast<std::size_t>(note.row);
    if (!rfUsed[row]) {
      const play::AkaoBank::SourcePcm& pcm = bank.sourcePcm[row];
      if (pcm.pcm.empty()) {
        note.voice = -1;
        ++rfSkipped;
        continue;
      }
      const std::size_t effectiveLen =
          (pcm.looped && pcm.loopEnd > pcm.loopStart)
              ? std::min<std::size_t>(pcm.loopEnd, pcm.pcm.size())
              : pcm.pcm.size();
      const std::size_t cappedLen = std::min<std::size_t>(effectiveLen, 65534u);
      const std::uint32_t aligned =
          static_cast<std::uint32_t>((rfRomBlock.size() + 255u) & ~255u);
      rfRomBlock.resize(aligned + cappedLen + 1u, 0xFFu);
      for (std::size_t i = 0; i < cappedLen; ++i) {
        const int value = pcm.pcm[i];
        int magnitude = std::abs(value) >> 8;
        magnitude = std::min(magnitude, value >= 0 ? 126 : 127);
        rfRomBlock[aligned + i] = static_cast<std::uint8_t>(value >= 0 ? (0x80 | magnitude) : magnitude);
      }
      rfRomBlock[aligned + cappedLen] = 0xFFu;
      const std::uint32_t totalBytes = static_cast<std::uint32_t>(cappedLen + 1u);
      const std::uint32_t pages = (totalBytes + 255u) / 256u;
      const std::uint32_t loopFrame =
          pcm.looped ? std::min<std::uint32_t>(pcm.loopStart, static_cast<std::uint32_t>(cappedLen))
                     : static_cast<std::uint32_t>(cappedLen);
      rfSamples[row] = {aligned, totalBytes, pages, loopFrame, -1};
      rfUsed[row] = true;
    }
    hasRf5c = true;
  }
  const bool rfDynamicPaging = hasRf5c && rfRomBlock.size() > 65536u;
  if (hasRf5c && !rfDynamicPaging) {
    // Pad static <=64 KiB image to 64 KiB for exact single-shot bank 0 upload.
    rfRomBlock.resize(65536u, 0xFFu);
    for (std::size_t row = 0; row < rfSamples.size(); ++row) {
      if (rfUsed[row]) rfSamples[row].residentPage = static_cast<std::int32_t>(rfSamples[row].romOffset >> 8);
    }
  }
  // 256-page (64 KiB) RAM tracker for dynamic paging.
  std::array<int, 256> rfPageOwner;
  rfPageOwner.fill(-1);
  std::array<int, 8> rfChannelRow;
  std::array<std::uint64_t, 8> rfChannelEnd;
  rfChannelRow.fill(-1);
  rfChannelEnd.fill(0);
  int rfDynamicLoads = 0;

  if (rfSkipped != 0) {
    result.diagnostics.push_back("VGM export: " + std::to_string(rfSkipped) +
                                 " RF5C164 note(s) had no sample data");
  }

  struct RfGate {
    std::uint64_t sample = 0;
    int channel = 0;
    bool start = false;
    std::size_t serial = 0;
  };
  std::vector<RfGate> rfGates;
  VgmBody body;
  if (hasRf5c) {
    body.addDataBlock(0x02, rfRomBlock);
    if (!rfDynamicPaging) {
      body.add(0, -3000, std::vector<std::uint8_t>{0xB1, 0x07, 0x00});
      body.add(0, -2990, std::vector<std::uint8_t>{0x68, 0x66, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                   0x00, 0x00, 0x01});
      body.add(0, -2980, std::vector<std::uint8_t>{0xB1, 0x07, 0x80});
      body.add(0, -2970, std::vector<std::uint8_t>{0xB1, 0x08, 0xFF});
    } else {
      body.add(0, -2980, std::vector<std::uint8_t>{0xB1, 0x07, 0x80});
      body.add(0, -2970, std::vector<std::uint8_t>{0xB1, 0x08, 0xFF});
    }
  }

  // Compute preliminary song end & loop window BEFORE offline 32X PWM mixing.
  std::uint64_t preTotalSamples = tempo.sampleAt(std::max<std::int32_t>(plan.lengthTicks, 1));
  for (const OutNote& note : notes) preTotalSamples = std::max(preTotalSamples, note.endSample + 1);
  const bool preLooped = plan.loop.kind != hub::HubLoopKind::None && plan.loop.endTick > plan.loop.startTick;
  const std::uint64_t preLoopStartSample = preLooped ? tempo.sampleAt(plan.loop.startTick) : 0;
  if (preLooped) preTotalSamples = std::max(preTotalSamples, tempo.sampleAt(plan.loop.endTick));

  // 32X PWM stereo software downmixer: mix ALL PWM-assigned notes offline at
  // 22,020 Hz honoring pitch (rootKey + tuneCents), loops, track volume/expr/pan,
  // note velocity, and articulation ADSR envelopes into one stereo 12-bit PWM stream.
  constexpr double kPwmClock = 23011361.0;
  constexpr int kPwmCycle = 1047;  // Chaotix cycle register value (0xB2 port 1 = 0x417)
  constexpr double kPwmRate = 22020.0;
  bool hasPwm = false;
  std::vector<std::uint8_t> pwmBlock;
  int pwmMixedNotes = 0;
  {
    std::vector<const OutNote*> pwmNotes;
    for (const OutNote& note : notes) {
      if (note.kind != config::GenesisVoiceKind::Pwm) continue;
      if (note.row < 0 || static_cast<std::size_t>(note.row) >= bank.sourcePcm.size() ||
          bank.sourcePcm[static_cast<std::size_t>(note.row)].pcm.empty()) {
        ++result.skippedNotes;
        continue;
      }
      pwmNotes.push_back(&note);
    }
    if (!pwmNotes.empty()) {
      const std::size_t totalFrames = static_cast<std::size_t>(
          std::max<std::uint64_t>(1, static_cast<std::uint64_t>(
                                         std::ceil(static_cast<double>(preTotalSamples) * kPwmRate / 44100.0))));
      std::vector<float> mixL(totalFrames, 0.0f);
      std::vector<float> mixR(totalFrames, 0.0f);
      for (const OutNote* notePtr : pwmNotes) {
        const OutNote& note = *notePtr;
        const play::AkaoBank::SourcePcm& pcm = bank.sourcePcm[static_cast<std::size_t>(note.row)];
        const GainState gain = gainAt(controls[note.trackIndex], note.startTick);
        const double effective = gain.volume * gain.expression * note.velocity;
        if (effective <= 0.0001) continue;
        const double pan = std::clamp(gain.pan, -1.0, 1.0);
        const double gL = effective * std::clamp(1.0 - pan, 0.0, 1.0);
        const double gR = effective * std::clamp(1.0 + pan, 0.0, 1.0);
        const double srcRate = pcm.sampleRate > 0 ? static_cast<double>(pcm.sampleRate) : kPwmRate;
        const double root = static_cast<double>(pcm.rootKey >= 0 ? pcm.rootKey : 60);
        const double step = (srcRate / kPwmRate) *
                            std::pow(2.0, (note.pitch - root + static_cast<double>(pcm.tuneCents) / 100.0) / 12.0);
        const bool looped = pcm.looped && pcm.pcm.size() > 1;
        const std::uint32_t loopEnd =
            pcm.loopEnd == 0 ? static_cast<std::uint32_t>(pcm.pcm.size())
                             : std::min<std::uint32_t>(pcm.loopEnd, static_cast<std::uint32_t>(pcm.pcm.size()));
        const std::uint32_t loopStart = std::min(pcm.loopStart, loopEnd > 0 ? loopEnd - 1 : 0);
        const bool validLoop = looped && loopEnd > loopStart;
        const double loopLen = validLoop ? static_cast<double>(loopEnd - loopStart) : 0.0;

        // Articulation ADSR (optional; inactive on neutral/all-zero envelopes).
        bool envActive = false;
        int envStage = 0;
        double envGain = 1.0;
        double atkInc = 1.0, decMul = 1.0, susLvl = 1.0, susMul = 1.0, relMul = 0.0;
        std::size_t relFrames = static_cast<std::size_t>(std::lround(0.015 * kPwmRate));
        if (note.row >= 0 && static_cast<std::size_t>(note.row) < bank.articulations.size()) {
          const auto& art = bank.articulations[static_cast<std::size_t>(note.row)];
          bool anyAdsr = false;
          for (std::uint8_t b : art.adsrFields) if (b != 0) { anyAdsr = true; break; }
          if (anyAdsr) {
            const play::PsxEnvelopeTimes env = play::measurePsxEnvelope(art.adsr, kPwmRate);
            envActive = !env.attackHolds &&
                        (env.attackSeconds > 0.002 || env.sustainLevel < 0.99 ||
                         env.sustainDecaySeconds > 0.001);
            if (envActive) {
              susLvl = std::clamp(env.sustainLevel, 0.0, 1.0);
              if (env.attackSeconds > 0.002) {
                envStage = 0;
                envGain = 0.0;
                atkInc = 1.0 / std::max(1.0, env.attackSeconds * kPwmRate);
              } else if (susLvl < 0.99 && env.decaySeconds > 0.002) {
                envStage = 1;
                envGain = 1.0;
              } else {
                envStage = 2;
                envGain = susLvl < 0.99 ? susLvl : 1.0;
              }
              decMul = env.decaySeconds > 0.0005 ? std::exp(-6.907755 / (env.decaySeconds * kPwmRate)) : 0.0;
              susMul = env.sustainDecaySeconds > 0.001 ? std::exp(-6.907755 / (env.sustainDecaySeconds * kPwmRate)) : 1.0;
              const double relSec = env.releaseHolds ? 0.05 : std::max(0.005, env.releaseSeconds);
              relMul = std::exp(-6.907755 / (relSec * kPwmRate));
              relFrames = static_cast<std::size_t>(std::min<double>(kPwmRate * 2.0, std::ceil(relSec * kPwmRate)));
            }
          }
        }
        if (!envActive) relMul = std::exp(-6.907755 / std::max(1.0, static_cast<double>(relFrames)));

        const std::size_t fStart = std::min(totalFrames, static_cast<std::size_t>(
            std::llround(static_cast<double>(note.startSample) * kPwmRate / 44100.0)));
        const std::size_t fNoteEnd = std::min(totalFrames, static_cast<std::size_t>(
            std::llround(static_cast<double>(note.endSample) * kPwmRate / 44100.0)));
        const std::size_t fLimit = std::min(totalFrames, fNoteEnd + relFrames);
        double pos = 0.0;
        for (std::size_t f = fStart; f < fLimit; ++f) {
          if (pos >= static_cast<double>(pcm.pcm.size())) break;
          const std::size_t i0 = static_cast<std::size_t>(pos);
          const std::size_t i1 = std::min(pcm.pcm.size() - 1, i0 + 1);
          const double frac = pos - static_cast<double>(i0);
          const double sample =
              (static_cast<double>(pcm.pcm[i0]) * (1.0 - frac) +
               static_cast<double>(pcm.pcm[i1]) * frac) /
              32768.0;
          if (f >= fNoteEnd) envStage = 3;
          if (envActive) {
            switch (envStage) {
              case 0:
                envGain += atkInc;
                if (envGain >= 1.0) { envGain = 1.0; envStage = susLvl < 0.99 ? 1 : 2; }
                break;
              case 1:
                envGain = susLvl + (envGain - susLvl) * decMul;
                if (envGain <= susLvl + 1.0e-4) { envGain = susLvl; envStage = 2; }
                break;
              case 2:
                envGain *= susMul;
                break;
              default:
                envGain *= relMul;
                break;
            }
          } else if (f >= fNoteEnd) {
            envGain *= relMul;
          }
          if (f >= fNoteEnd && envGain < 1.0e-4) break;
          const double v = sample * envGain * 0.55;
          mixL[f] += static_cast<float>(v * gL);
          mixR[f] += static_cast<float>(v * gR);
          pos += step;
          if (validLoop && pos >= static_cast<double>(loopEnd)) {
            pos = static_cast<double>(loopStart) + std::fmod(pos - static_cast<double>(loopStart), loopLen);
          }
        }
        ++pwmMixedNotes;
      }
      if (pwmMixedNotes > 0) {
        pwmBlock.resize(totalFrames * 4u);
        const double offset = static_cast<double>((kPwmCycle >> 1) + 1);
        const auto toDuty = [offset](float s) -> std::uint16_t {
          // Gentle soft-clip above linear range so heavy polyphony stays clean.
          const double shaped = std::abs(s) > 0.85f ? std::tanh(static_cast<double>(s)) : static_cast<double>(s);
          const double val = offset + shaped * (static_cast<double>(kPwmCycle) * 0.48);
          return static_cast<std::uint16_t>(std::clamp<long>(std::lround(val), 0, kPwmCycle) & 0x0FFFL);
        };
        for (std::size_t i = 0; i < totalFrames; ++i) {
          const std::uint16_t l = toDuty(mixL[i]);
          const std::uint16_t r = toDuty(mixR[i]);
          pwmBlock[i * 4 + 0] = static_cast<std::uint8_t>(l & 0xFFu);
          pwmBlock[i * 4 + 1] = static_cast<std::uint8_t>((l >> 8) & 0x0Fu);
          pwmBlock[i * 4 + 2] = static_cast<std::uint8_t>(r & 0xFFu);
          pwmBlock[i * 4 + 3] = static_cast<std::uint8_t>((r >> 8) & 0x0Fu);
        }
        hasPwm = true;
      }
    }
  }
  if (hasPwm) {
    body.addDataBlock(0x03, pwmBlock);
    body.add(0, -4005, std::vector<std::uint8_t>{0xB2, 0x01, 0x00});
    body.add(0, -4004, std::vector<std::uint8_t>{0xB2, 0x14, 0x17});
    body.add(0, -4000, std::vector<std::uint8_t>{0x90, 0x00, 0x11, 0x00, 0x02});
    body.add(0, -3999, std::vector<std::uint8_t>{0x91, 0x00, 0x03, 0x02, 0x00});
    body.add(0, -3998, std::vector<std::uint8_t>{0x90, 0x01, 0x11, 0x00, 0x03});
    body.add(0, -3997, std::vector<std::uint8_t>{0x91, 0x01, 0x03, 0x02, 0x01});
    const std::uint32_t rate = static_cast<std::uint32_t>(std::lround(kPwmRate));
    for (int stream = 0; stream < 2; ++stream) {
      body.add(0, -3990 + stream,
               std::vector<std::uint8_t>{0x92, static_cast<std::uint8_t>(stream),
                                        static_cast<std::uint8_t>(rate & 0xFFu),
                                        static_cast<std::uint8_t>((rate >> 8) & 0xFFu),
                                        static_cast<std::uint8_t>((rate >> 16) & 0xFFu),
                                        static_cast<std::uint8_t>((rate >> 24) & 0xFFu)});
    }
    for (int stream = 0; stream < 2; ++stream) {
      body.add(0, -3980 + stream,
               std::vector<std::uint8_t>{0x93, static_cast<std::uint8_t>(stream), 0x00, 0x00, 0x00,
                                         0x00, 0x03, 0x00, 0x00, 0x00, 0x00});
    }
    // Loop re-arm: restart both PWM streams at the exact loop-point byte offset.
    if (preLooped && preLoopStartSample > 0) {
      const std::uint32_t loopFrame = static_cast<std::uint32_t>(
          std::llround(static_cast<double>(preLoopStartSample) * kPwmRate / 44100.0));
      const std::uint32_t loopByte = std::min<std::uint32_t>(
          loopFrame * 4u, static_cast<std::uint32_t>(pwmBlock.size() > 4 ? pwmBlock.size() - 4 : 0));
      for (int stream = 0; stream < 2; ++stream) {
        body.add(preLoopStartSample, -150 + stream,
                 std::vector<std::uint8_t>{0x93, static_cast<std::uint8_t>(stream),
                                           static_cast<std::uint8_t>(loopByte & 0xFFu),
                                           static_cast<std::uint8_t>((loopByte >> 8) & 0xFFu),
                                           static_cast<std::uint8_t>((loopByte >> 16) & 0xFFu),
                                           static_cast<std::uint8_t>((loopByte >> 24) & 0xFFu),
                                           0x03, 0x00, 0x00, 0x00, 0x00});
      }
    }
  }
  std::size_t rfGateSerial = 0;
  int rfBadStep = 0;
  std::uint64_t dacMaxSample = 0;
  std::vector<const OutNote*> dacNotesList;
  std::array<std::vector<std::uint64_t>, 4> psgStartTimes{};
  for (const OutNote& n : notes) {
    if ((n.kind == config::GenesisVoiceKind::PsgTone || n.kind == config::GenesisVoiceKind::PsgNoise) &&
        n.voice >= 0 && n.voice < 4) {
      psgStartTimes[static_cast<std::size_t>(n.voice)].push_back(n.startSample);
    }
  }
  for (const OutNote& note : notes) {
    if (note.kind == config::GenesisVoiceKind::Fm) {
      const GainState gain = gainAt(controls[note.trackIndex], note.startTick);
      const double effective = gain.volume * gain.expression * note.velocity;
      std::uint8_t extraTl = 0;
      if (effective > 0.0001) {
        extraTl = static_cast<std::uint8_t>(
            std::clamp(static_cast<int>(std::lround(-20.0 * std::log10(effective) / 0.75)), 0, 127));
      } else {
        extraTl = 127;
      }
      config::FmPatch patch = note.fm;
      if (extraTl > 0) {
        static constexpr std::array<unsigned, 8> kCarrierMasks{{0x8, 0x8, 0x8, 0x8, 0xA, 0xE, 0xE, 0xF}};
        const unsigned mask = kCarrierMasks[patch.algorithm & 7u];
        for (unsigned op = 0; op < 4; ++op) {
          if ((mask & (1u << op)) == 0) continue;
          patch.operators[op].totalLevel =
              static_cast<std::uint8_t>(std::min<int>(127, patch.operators[op].totalLevel + extraTl));
        }
      }
      if (effective > 0.0001) {
        const double panStart = panAtSample(note.trackIndex, note.startSample, gain.pan);
        const std::uint8_t stereoStart = fmStereoBitsForPan(panStart);
        emitPatchAndNote(body, note.startSample, note.voice, patch, note.pitch, stereoStart, true);
        if (note.trackIndex < plan.tracks.size() &&
            !plan.tracks[note.trackIndex].panLfos.empty()) {
          const std::uint8_t port = static_cast<std::uint8_t>(note.voice / 3);
          const std::uint8_t local = static_cast<std::uint8_t>(note.voice % 3);
          const std::uint8_t lfoBits = static_cast<std::uint8_t>(
              ((note.fm.ams & 3u) << 4) | (note.fm.pms & 7u));
          std::uint8_t lastStereo = stereoStart;
          for (std::uint64_t at = note.startSample + 735; at < note.endSample; at += 735) {
            const std::uint8_t bits =
                fmStereoBitsForPan(panAtSample(note.trackIndex, at, gain.pan));
            if (bits != lastStereo) {
              body.addYm(at, 1, port, static_cast<std::uint8_t>(0xB4 + local),
                         static_cast<std::uint8_t>(bits | lfoBits));
              lastStereo = bits;
            }
          }
        }
        if (!patch.morphFrames.empty()) {
          static constexpr std::array<unsigned, 4> kSlotToLogical{{0, 2, 1, 3}};
          static constexpr std::array<unsigned, 8> kCarrierMasks{{0x8, 0x8, 0x8, 0x8, 0xA, 0xE, 0xE, 0xF}};
          const unsigned carrierMask = kCarrierMasks[patch.algorithm & 7u];
          const std::uint8_t port = static_cast<std::uint8_t>(note.voice / 3);
          const std::uint8_t local = static_cast<std::uint8_t>(note.voice % 3);
          const double noteMs = static_cast<double>(note.endSample - note.startSample) * 1000.0 / 44100.0;
          std::array<std::uint8_t, 4> lastTl{};
          std::array<std::uint8_t, 4> lastMul{};
          for (unsigned i = 0; i < 4; ++i) {
            lastTl[i] = patch.operators[i].totalLevel;
            lastMul[i] = patch.operators[i].mul;
          }
          std::uint8_t lastFb = patch.feedback;
          const auto emitKf = [&](const config::FmMorphKeyframe& kf, double atMs) {
            const std::uint64_t atSample =
                note.startSample + static_cast<std::uint64_t>(std::llround(atMs * 44.1));
            if (atSample >= note.endSample) return;
            for (unsigned slot = 0; slot < 4; ++slot) {
              const unsigned logical = kSlotToLogical[slot];
              const std::uint8_t base = static_cast<std::uint8_t>((slot << 2) | local);
              const bool isCar = (carrierMask & (1u << logical)) != 0u;
              const std::uint8_t tl = static_cast<std::uint8_t>(
                  std::min<int>(127, static_cast<int>(kf.tl[logical] & 0x7Fu) + (isCar ? extraTl : 0)));
              if (tl != lastTl[logical]) {
                body.addYm(atSample, 1, port, static_cast<std::uint8_t>(0x40 + base), tl);
                lastTl[logical] = tl;
              }
              if (kf.hasMulChange) {
                const std::uint8_t mul = kf.mul[logical] & 0x0Fu;
                if (mul != lastMul[logical]) {
                  const std::uint8_t dt = patch.operators[logical].detune & 7u;
                  body.addYm(atSample, 1, port, static_cast<std::uint8_t>(0x30 + base),
                             static_cast<std::uint8_t>((dt << 4) | mul));
                  lastMul[logical] = mul;
                }
              }
            }
            const std::uint8_t fb = kf.feedback & 7u;
            if (fb != lastFb) {
              body.addYm(atSample, 1, port, static_cast<std::uint8_t>(0xB0 + local),
                         static_cast<std::uint8_t>((fb << 3) | (patch.algorithm & 7u)));
              lastFb = fb;
            }
          };
          for (const auto& kf : patch.morphFrames) {
            if (static_cast<double>(kf.offsetMs) >= noteMs) break;
            emitKf(kf, static_cast<double>(kf.offsetMs));
          }
          if (patch.morphLoop && patch.morphLoopEndMs > patch.morphLoopStartMs) {
            const double loopStart = static_cast<double>(patch.morphLoopStartMs);
            const double loopLen = static_cast<double>(patch.morphLoopEndMs - patch.morphLoopStartMs);
            int guard = 0;
            for (double baseMs = loopStart + loopLen; baseMs < noteMs && guard < 256;
                 baseMs += loopLen, ++guard) {
              for (const auto& kf : patch.morphFrames) {
                const double kfMs = static_cast<double>(kf.offsetMs);
                if (kfMs < loopStart || kfMs >= loopStart + loopLen) continue;
                const double atMs = baseMs + (kfMs - loopStart);
                if (atMs >= noteMs) break;
                emitKf(kf, atMs);
              }
            }
          }
        }
        body.addYm(note.endSample, 1, 0, 0x28,
                   static_cast<std::uint8_t>(((note.voice >= 3) ? 0x04u : 0u) | (note.voice % 3)));
        ++result.fmNotes;
      }
    } else if (note.kind == config::GenesisVoiceKind::PsgTone ||
               note.kind == config::GenesisVoiceKind::PsgNoise) {
      const GainState gain = gainAt(controls[note.trackIndex], note.startTick);
      const double effective =
          std::clamp(gain.volume * gain.expression * note.velocity * note.psgGain, 0.0, 2.0);
      if (effective <= 0.0001) continue;
      if (note.kind == config::GenesisVoiceKind::PsgNoise) {
        // 2-channel PSG Noise: when rate=3, silently program Tone channel 3 (ch 2)
        // as the programmable noise clock divider and mute Tone 3 (attenuation 15).
        if ((note.noiseControl & 3u) == 3u) {
          const double tone3Hz =
              note.psgNoiseHz > 0.0
                  ? (note.percussion
                         ? note.psgNoiseHz
                         : note.psgNoiseHz *
                               std::pow(2.0, (note.pitch - static_cast<double>(note.rootKey)) / 12.0))
                  : (midiToHz(note.pitch) * 4.0);
          const int period = std::clamp(
              static_cast<int>(std::lround(kPsgClock / (32.0 * std::clamp(tone3Hz, 109.3, 111860.0)))),
              1, 1023);
          emitPsgTone(body, note.startSample, 2, static_cast<std::uint16_t>(period), -2);
          emitPsgVolume(body, note.startSample, 2, 15, -1);
        }
        body.addPsg(note.startSample, 0,
                    static_cast<std::uint8_t>(0xE0u | (note.noiseControl & 7u)));
      } else {
        const double hz =
            midiToHz(note.pitch + static_cast<double>(note.psgPitchOffsetCents) / 100.0);
        const int period = std::clamp(static_cast<int>(std::lround(kPsgClock / (32.0 * hz))), 1, 1023);
        emitPsgTone(body, note.startSample, note.voice, static_cast<std::uint16_t>(period));
      }
      bool psgEnvOn = note.psgEnvActive;
      float psgAtk = note.psgAttackSec;
      float psgDec = note.psgDecaySec;
      float psgSus = note.psgSustainLevel;
      float psgSusDec = note.psgSustainDecaySec;
      float psgRel = note.psgReleaseSec;
      if (note.trackIndex < plan.tracks.size()) {
        const hub::HubAdsrLane* lane = nullptr;
        for (const hub::HubAdsrLane& candidate : plan.tracks[note.trackIndex].envelopes) {
          if (candidate.tick > note.startTick) break;
          lane = &candidate;
        }
        if (lane != nullptr && instrumentEnvelopeHasShape(*lane)) {
          psgEnvOn = true;
          psgAtk = static_cast<float>(std::clamp(lane->attackSeconds, 0.0, 0.5));
          psgDec = static_cast<float>(std::clamp(lane->decaySeconds, 0.005, 1.5));
          psgSus = static_cast<float>(std::clamp(lane->sustainLevel, 0.02, 1.0));
          psgSusDec =
              static_cast<float>(std::clamp(lane->sustainDecaySeconds, 0.0, 4.0));
          psgRel = static_cast<float>(std::clamp(lane->releaseSeconds, 0.008, 2.0));
        }
      }
      if (psgEnvOn && note.voice >= 0 && note.voice < 4) {
        constexpr std::uint64_t kTickSamples = 735;  // 60 Hz envelope stepping at 44.1 kHz
        const double dtSec = static_cast<double>(kTickSamples) / 44100.0;
        const auto& starts = psgStartTimes[static_cast<std::size_t>(note.voice)];
        const auto nextIt = std::upper_bound(starts.begin(), starts.end(), note.startSample);
        const std::uint64_t nextLimit =
            nextIt != starts.end() ? *nextIt : std::numeric_limits<std::uint64_t>::max();
        const std::uint64_t relSamples = static_cast<std::uint64_t>(
            std::min<double>(44100.0 * 2.0, std::ceil(std::max(0.01, static_cast<double>(psgRel)) * 44100.0)));
        const std::uint64_t endLimit = std::min(nextLimit, note.endSample + relSamples);
        const double susLvl = std::clamp(static_cast<double>(psgSus), 0.0, 1.0);
        int stage = 0;
        double envGain = 1.0;
        double atkInc = 1.0;
        if (psgAtk > 0.002f) {
          stage = 0;
          envGain = 0.0;
          atkInc = dtSec / std::max(0.002, static_cast<double>(psgAtk));
        } else if (susLvl < 0.99 && psgDec > 0.002f) {
          stage = 1;
          envGain = 1.0;
        } else {
          stage = 2;
          envGain = susLvl < 0.99 ? susLvl : 1.0;
        }
        const double decMul = psgDec > 0.0005f
                                  ? std::exp(-6.907755 * dtSec / static_cast<double>(psgDec))
                                  : 0.0;
        const double susMul = psgSusDec > 0.001f
                                  ? std::exp(-6.907755 * dtSec / static_cast<double>(psgSusDec))
                                  : 1.0;
        const double relMul = std::exp(-6.907755 * dtSec /
                                       std::max(0.005, static_cast<double>(psgRel)));
        int lastAtten = -1;
        for (std::uint64_t t = note.startSample; t < endLimit; t += kTickSamples) {
          if (t >= note.endSample) stage = 3;
          const int atten = psgAttenuation(effective * envGain);
          if (atten != lastAtten) {
            emitPsgVolume(body, t, note.voice, atten);
            lastAtten = atten;
          }
          if (stage == 3 && atten >= 15) break;
          switch (stage) {
            case 0:
              envGain += atkInc;
              if (envGain >= 1.0) { envGain = 1.0; stage = susLvl < 0.99 ? 1 : 2; }
              break;
            case 1:
              envGain = susLvl + (envGain - susLvl) * decMul;
              if (envGain <= susLvl + 1.0e-3) { envGain = susLvl; stage = 2; }
              break;
            case 2:
              envGain *= susMul;
              break;
            default:
              envGain *= relMul;
              break;
          }
        }
        if (lastAtten != 15 && endLimit <= nextLimit) {
          emitPsgVolume(body, endLimit, note.voice, 15);
        }
      } else {
        emitPsgVolume(body, note.startSample, note.voice, psgAttenuation(effective));
        emitPsgVolume(body, note.endSample, note.voice, 15);
      }
      ++result.psgNotes;
    } else if (note.kind == config::GenesisVoiceKind::Rf5c164) {
      if (note.voice < 0 || note.row < 0 ||
          static_cast<std::size_t>(note.row) >= bank.sourcePcm.size() ||
          !rfUsed[static_cast<std::size_t>(note.row)]) {
        continue;
      }
      const std::size_t row = static_cast<std::size_t>(note.row);
      const int channel = std::clamp(note.voice, 0, 7);
      const play::AkaoBank::SourcePcm& pcm = bank.sourcePcm[row];
      const int rootKey = pcm.rootKey >= 0 ? pcm.rootKey : 69;
      const double sourceRatio = pcm.sampleRate > 0 ? static_cast<double>(pcm.sampleRate) / kRf5cRate : 1.0;
      const double stepValue =
          2048.0 * sourceRatio *
          std::pow(2.0, (note.pitch - static_cast<double>(rootKey) + static_cast<double>(pcm.tuneCents) / 100.0) / 12.0);
      if (!std::isfinite(stepValue) || stepValue < 1.0 || stepValue > 65535.0) {
        ++rfBadStep;
        continue;
      }
      const GainState gain = gainAt(controls[note.trackIndex], note.startTick);
      const double effective = gain.volume * gain.expression * note.velocity;
      if (effective <= 0.0001) continue;

      RfRomSample& sampleInfo = rfSamples[row];
      if (rfDynamicPaging && sampleInfo.residentPage < 0) {
        // Find a contiguous run of `sampleInfo.pages` preferring pages whose owner is inactive.
        const int need = static_cast<int>(std::min<std::uint32_t>(sampleInfo.pages, 256u));
        int bestStart = 0;
        int bestActive = 1000;
        for (int start = 0; start <= 256 - need; ++start) {
          int activeCount = 0;
          for (int p = start; p < start + need; ++p) {
            const int owner = rfPageOwner[static_cast<std::size_t>(p)];
            if (owner < 0) continue;
            for (int c = 0; c < 8; ++c) {
              if (rfChannelRow[static_cast<std::size_t>(c)] == owner &&
                  rfChannelEnd[static_cast<std::size_t>(c)] > note.startSample) {
                ++activeCount;
                break;
              }
            }
          }
          if (activeCount < bestActive) {
            bestActive = activeCount;
            bestStart = start;
            if (activeCount == 0) break;
          }
        }
        // Evict previous residents overlapping [bestStart, bestStart + need).
        for (int p = bestStart; p < bestStart + need; ++p) {
          const int owner = rfPageOwner[static_cast<std::size_t>(p)];
          if (owner >= 0 && owner < static_cast<int>(rfSamples.size())) {
            rfSamples[static_cast<std::size_t>(owner)].residentPage = -1;
          }
        }
        sampleInfo.residentPage = bestStart;
        for (int p = bestStart; p < bestStart + need; ++p) {
          rfPageOwner[static_cast<std::size_t>(p)] = static_cast<int>(row);
        }
        const std::uint32_t srcOff = sampleInfo.romOffset;
        const std::uint32_t dstOff = static_cast<std::uint32_t>(bestStart) << 8;
        const std::uint32_t len = sampleInfo.byteLen;
        body.add(note.startSample, -26, std::vector<std::uint8_t>{0xB1, 0x07, 0x80});
        body.add(note.startSample, -25,
                 std::vector<std::uint8_t>{0x68, 0x66, 0x02,
                                           static_cast<std::uint8_t>(srcOff & 0xFFu),
                                           static_cast<std::uint8_t>((srcOff >> 8) & 0xFFu),
                                           static_cast<std::uint8_t>((srcOff >> 16) & 0xFFu),
                                           static_cast<std::uint8_t>(dstOff & 0xFFu),
                                           static_cast<std::uint8_t>((dstOff >> 8) & 0xFFu),
                                           static_cast<std::uint8_t>((dstOff >> 16) & 0xFFu),
                                           static_cast<std::uint8_t>(len & 0xFFu),
                                           static_cast<std::uint8_t>((len >> 8) & 0xFFu),
                                           static_cast<std::uint8_t>((len >> 16) & 0xFFu)});
        ++rfDynamicLoads;
      }
      const std::uint32_t address = static_cast<std::uint32_t>(sampleInfo.residentPage) << 8;
      const std::uint16_t loopAddress = static_cast<std::uint16_t>(address + sampleInfo.loopOffset);
      rfChannelRow[static_cast<std::size_t>(channel)] = static_cast<int>(row);
      rfChannelEnd[static_cast<std::size_t>(channel)] = note.endSample;

      const std::uint16_t step = static_cast<std::uint16_t>(std::lround(stepValue));
      const double pan = std::clamp(gain.pan, -1.0, 1.0);
      const int left = pan <= 0.0 ? 15 : static_cast<int>(std::lround(15.0 * (1.0 - pan)));
      const int right = pan >= 0.0 ? 15 : static_cast<int>(std::lround(15.0 * (1.0 + pan)));
      const std::uint8_t panel = static_cast<std::uint8_t>((left << 4) | (right & 15));
      const std::uint8_t volume =
          static_cast<std::uint8_t>(std::clamp<int>(static_cast<int>(std::lround(effective * 255.0)), 0, 255));
      const auto rfWrite = [&body, &note](std::uint8_t reg, std::uint8_t value) {
        body.add(note.startSample, 0, {0xB1, reg, value});
      };
      rfWrite(0x07, static_cast<std::uint8_t>(0xC0u | static_cast<unsigned>(channel)));
      rfWrite(0x04, static_cast<std::uint8_t>(loopAddress & 0xFFu));
      rfWrite(0x05, static_cast<std::uint8_t>((loopAddress >> 8) & 0xFFu));
      rfWrite(0x06, static_cast<std::uint8_t>((address >> 8) & 0xFFu));
      rfWrite(0x02, static_cast<std::uint8_t>(step & 0xFFu));
      rfWrite(0x03, static_cast<std::uint8_t>((step >> 8) & 0xFFu));
      rfWrite(0x00, volume);
      rfWrite(0x01, panel);
      rfGates.push_back({note.startSample, channel, true, rfGateSerial++});
      rfGates.push_back({note.endSample, channel, false, rfGateSerial++});
      ++result.rf5c164Notes;
    } else if (note.kind == config::GenesisVoiceKind::Pwm) {
      if (hasPwm) ++result.pwmNotes;
    } else if (note.kind == config::GenesisVoiceKind::Dac) {
      const int row = note.row;
      if (row < 0 || static_cast<std::size_t>(row) >= bank.sourcePcm.size() ||
          bank.sourcePcm[static_cast<std::size_t>(row)].pcm.empty()) {
        ++result.skippedNotes;
        result.diagnostics.push_back("VGM export: a YM2612 DAC note had no source PCM and was skipped");
        continue;
      }
      dacNotesList.push_back(&note);
      ++result.dacNotes;
    }
  }
  // Multi-pitch YM2612 DAC: record one pitch-shifted clip per distinct (row, quarter-semitone pitch),
  // then mix overlapping DAC hits cleanly inside each merged 0x2B interval and emit 0x2A writes.
  if (!dacNotesList.empty()) {
    struct RecordedDacClip {
      std::vector<float> samples;
      bool looped = false;
      std::size_t loopStart = 0;
      std::size_t loopEnd = 0;
    };
    double maxSrcRate = 8000.0;
    std::set<int> distinctRows;
    std::set<std::pair<int, int>> distinctRowPitches;
    bool hasOverlap = false;
    for (std::size_t i = 0; i < dacNotesList.size(); ++i) {
      const OutNote& n = *dacNotesList[i];
      const auto& pcm = bank.sourcePcm[static_cast<std::size_t>(n.row)];
      maxSrcRate = std::max(maxSrcRate, pcm.sampleRate > 0 ? static_cast<double>(pcm.sampleRate) : 44100.0);
      distinctRows.insert(n.row);
      const double root = static_cast<double>(pcm.rootKey >= 0 ? pcm.rootKey : 60);
      const int qKey = static_cast<int>(
          std::lround((n.pitch - root + static_cast<double>(pcm.tuneCents) / 100.0) * 4.0));
      distinctRowPitches.insert({n.row, qKey});
      if (i > 0 && n.startSample < dacIntervals[i - 1].second) hasOverlap = true;
    }
    const bool singleUnityNoOverlap =
        distinctRows.size() == 1 && distinctRowPitches.size() == 1 &&
        distinctRowPitches.begin()->second == 0 && !hasOverlap;
    const double dacStreamRate =
        singleUnityNoOverlap ? std::clamp(maxSrcRate, 8000.0, 44100.0)
                             : std::clamp(maxSrcRate, 11025.0, 22050.0);

    std::map<std::pair<int, int>, RecordedDacClip> pitchedDacBank;
    for (const OutNote* notePtr : dacNotesList) {
      const OutNote& note = *notePtr;
      const play::AkaoBank::SourcePcm& pcm = bank.sourcePcm[static_cast<std::size_t>(note.row)];
      const double root = static_cast<double>(pcm.rootKey >= 0 ? pcm.rootKey : 60);
      const double semitones = note.pitch - root + static_cast<double>(pcm.tuneCents) / 100.0;
      const int qKey = static_cast<int>(std::lround(semitones * 4.0));
      const std::pair<int, int> bankKey{note.row, qKey};
      if (pitchedDacBank.count(bankKey) != 0) continue;
      const double srcRate = pcm.sampleRate > 0 ? static_cast<double>(pcm.sampleRate) : 44100.0;
      const double step = (srcRate / dacStreamRate) * std::pow(2.0, semitones / 12.0);
      const std::size_t srcLen =
          (pcm.looped && pcm.loopEnd > pcm.loopStart)
              ? std::min<std::size_t>(pcm.loopEnd, pcm.pcm.size())
              : pcm.pcm.size();
      const std::size_t outLen = std::clamp<std::size_t>(
          static_cast<std::size_t>(std::max(1.0, std::ceil(static_cast<double>(srcLen) / std::max(1.0e-4, step)))),
          1u, static_cast<std::size_t>(dacStreamRate * 4.0));
      RecordedDacClip clip;
      clip.samples.resize(outLen);
      for (std::size_t i = 0; i < outLen; ++i) {
        const double pos = static_cast<double>(i) * step;
        const std::size_t i0 = std::min(srcLen - 1, static_cast<std::size_t>(pos));
        const std::size_t i1 = std::min(srcLen - 1, i0 + 1);
        const double frac = pos - static_cast<double>(i0);
        clip.samples[i] = static_cast<float>(
            (static_cast<double>(pcm.pcm[i0]) * (1.0 - frac) +
             static_cast<double>(pcm.pcm[i1]) * frac) /
            32768.0);
      }
      if (pcm.looped && pcm.loopStart < srcLen) {
        clip.looped = true;
        clip.loopStart = std::min(outLen - 1,
                                  static_cast<std::size_t>(std::llround(static_cast<double>(pcm.loopStart) / std::max(1.0e-4, step))));
        clip.loopEnd = outLen;
        if (clip.loopStart >= clip.loopEnd) clip.looped = false;
      }
      pitchedDacBank.emplace(bankKey, std::move(clip));
    }
    result.dacPitchedSamples = pitchedDacBank.size();
    if (pitchedDacBank.size() > distinctRows.size()) {
      result.diagnostics.push_back(
          "VGM export: recorded " + std::to_string(pitchedDacBank.size()) +
          " pitched YM2612 DAC sample(s) across " + std::to_string(distinctRows.size()) +
          " bank row(s)");
    }

    // Build merged intervals covering every pitched DAC hit so 0x2B stays on cleanly.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> merged;
    if (!dacIntervals.empty()) {
      std::sort(dacIntervals.begin(), dacIntervals.end());
      for (const auto& iv : dacIntervals) {
        if (merged.empty() || iv.first > merged.back().second) merged.push_back(iv);
        else merged.back().second = std::max(merged.back().second, iv.second);
      }
    }
    for (const auto& iv : merged) {
      const std::uint64_t spanSamples = iv.second > iv.first ? (iv.second - iv.first) : 1;
      const std::size_t mixFrames = std::max<std::size_t>(
          1u, static_cast<std::size_t>(std::ceil(static_cast<double>(spanSamples) * dacStreamRate / 44100.0)));
      std::vector<float> mix(mixFrames, 0.0f);
      for (const OutNote* notePtr : dacNotesList) {
        const OutNote& note = *notePtr;
        if (note.startSample >= iv.second || note.endSample < iv.first) continue;
        const play::AkaoBank::SourcePcm& pcm = bank.sourcePcm[static_cast<std::size_t>(note.row)];
        const double root = static_cast<double>(pcm.rootKey >= 0 ? pcm.rootKey : 60);
        const int qKey = static_cast<int>(
            std::lround((note.pitch - root + static_cast<double>(pcm.tuneCents) / 100.0) * 4.0));
        const auto clipIt = pitchedDacBank.find({note.row, qKey});
        if (clipIt == pitchedDacBank.end() || clipIt->second.samples.empty()) continue;
        const RecordedDacClip& clip = clipIt->second;
        const GainState gain = gainAt(controls[note.trackIndex], note.startTick);
        const double effective =
            singleUnityNoOverlap ? 1.0 : std::clamp(gain.volume * gain.expression * note.velocity, 0.0, 2.0);
        if (effective <= 0.0001) continue;
        const std::size_t fStart = note.startSample > iv.first
                                       ? static_cast<std::size_t>(std::llround(
                                             static_cast<double>(note.startSample - iv.first) * dacStreamRate / 44100.0))
                                       : 0u;
        const std::size_t fNoteEnd = note.endSample > iv.first
                                         ? std::min(mixFrames, static_cast<std::size_t>(std::llround(
                                                                   static_cast<double>(note.endSample - iv.first) * dacStreamRate / 44100.0)))
                                         : 0u;
        const std::size_t playLen = clip.looped
                                        ? (fNoteEnd > fStart ? (fNoteEnd - fStart) : 0u)
                                        : std::min(clip.samples.size(), mixFrames - std::min(mixFrames, fStart));
        const std::size_t loopLen = (clip.looped && clip.loopEnd > clip.loopStart)
                                        ? (clip.loopEnd - clip.loopStart)
                                        : 0u;
        for (std::size_t k = 0; k < playLen; ++k) {
          const std::size_t dst = fStart + k;
          if (dst >= mixFrames) break;
          std::size_t src = k;
          if (clip.looped && src >= clip.loopEnd && loopLen > 0) {
            src = clip.loopStart + ((src - clip.loopStart) % loopLen);
          } else if (src >= clip.samples.size()) {
            break;
          }
          mix[dst] += static_cast<float>(clip.samples[src] * effective);
        }
      }
      body.addYm(iv.first, -20, 0, 0x2B, 0x80);
      std::uint64_t clipEnd = iv.first + 1;
      for (std::size_t f = 0; f < mixFrames; ++f) {
        double s = static_cast<double>(mix[f]);
        if (std::abs(s) > 0.92) s = std::tanh(s);
        const int value = std::clamp(static_cast<int>(std::lround(s * 127.0)) + 128, 0, 255);
        const std::uint64_t at = iv.first + static_cast<std::uint64_t>(
            std::llround(static_cast<double>(f) * 44100.0 / dacStreamRate));
        body.addYm(at, 4000 + static_cast<int>(f & 0x0FFFFFFF), 0, 0x2A,
                   static_cast<std::uint8_t>(value));
        clipEnd = std::max(clipEnd, at + 1);
      }
      body.addYm(std::max(iv.second, clipEnd), 4001, 0, 0x2B, 0x00);
      dacMaxSample = std::max(dacMaxSample, std::max(iv.second, clipEnd) + 1);
    }
  }
  if (rfDynamicLoads > 0) {
    result.diagnostics.push_back("VGM export: RF5C164 bank exceeded 64 KiB (" +
                                 std::to_string(rfRomBlock.size()) + " B); emitted " +
                                 std::to_string(rfDynamicLoads) + " dynamic RAM load(s)");
  }
  if (rfBadStep != 0) {
    result.diagnostics.push_back("VGM export: " + std::to_string(rfBadStep) +
                                 " RF5C164 note(s) were outside the chip's 16-bit step range");
  }
  // The chip-enable register is an active-low mask for ALL eight channels, so
  // each gate writes the whole mask.  A stop at the same sample as a start is
  // emitted first (order -5 vs the start's mask write at order 2).
  if (!rfGates.empty()) {
    std::sort(rfGates.begin(), rfGates.end(), [](const RfGate& a, const RfGate& b) {
      if (a.sample != b.sample) return a.sample < b.sample;
      if (a.start != b.start) return !a.start;
      return a.serial < b.serial;
    });
    std::uint8_t enabledMask = 0xFFu;
    for (const RfGate& gate : rfGates) {
      const std::uint8_t bit = static_cast<std::uint8_t>(1u << gate.channel);
      if (gate.start) enabledMask &= static_cast<std::uint8_t>(~bit);
      else enabledMask |= bit;
      body.add(gate.sample, gate.start ? 2 : -5, {0xB1, 0x08, enabledMask});
    }
  }

  std::uint64_t totalSamples = tempo.sampleAt(std::max<std::int32_t>(plan.lengthTicks, 1));
  for (const OutNote& note : notes) totalSamples = std::max(totalSamples, note.endSample + 1);
  totalSamples = std::max(totalSamples, dacMaxSample);
  bool looped = plan.loop.kind != hub::HubLoopKind::None && plan.loop.endTick > plan.loop.startTick;
  std::uint64_t loopStartSample = 0;
  std::uint64_t loopSamples = 0;
  if (looped) {
    loopStartSample = tempo.sampleAt(plan.loop.startTick);
    const std::uint64_t loopEndSample = tempo.sampleAt(plan.loop.endTick);
    totalSamples = std::max(totalSamples, loopEndSample);
    if (loopStartSample >= totalSamples) looped = false;
    else loopSamples = totalSamples - loopStartSample;
  }
  std::uint32_t loopFileOffset = 0;
  std::vector<std::uint8_t> bodyBytes = body.encode(totalSamples, loopStartSample, looped, loopFileOffset,
                                                    result.diagnostics);
  std::vector<std::uint8_t> output(0x100, 0);
  const auto putLe16 = [&output](std::size_t at, std::uint16_t value) {
    output[at] = static_cast<std::uint8_t>(value & 0xFFu);
    output[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  };
  const auto putLe32 = [&output](std::size_t at, std::uint32_t value) {
    output[at] = static_cast<std::uint8_t>(value & 0xFFu);
    output[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    output[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    output[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
  };
  output[0] = 'V'; output[1] = 'g'; output[2] = 'm'; output[3] = ' ';
  putLe32(0x08, 0x171);
  putLe32(0x0C, static_cast<std::uint32_t>(kPsgClock));
  putLe32(0x18, static_cast<std::uint32_t>(std::min<std::uint64_t>(totalSamples, 0xFFFFFFFFu)));
  if (looped) putLe32(0x1C, loopFileOffset - 0x1Cu);
  putLe32(0x20, static_cast<std::uint32_t>(std::min<std::uint64_t>(looped ? loopSamples : 0, 0xFFFFFFFFu)));
  putLe32(0x24, 60);
  putLe16(0x28, 9);
  output[0x2A] = 16;
  output[0x2B] = 0;
  putLe32(0x2C, static_cast<std::uint32_t>(kYmClock));
  putLe32(0x34, 0xCC);
  if (hasRf5c) putLe32(0x6C, static_cast<std::uint32_t>(kRf5cClock));
  if (hasPwm) putLe32(0x70, static_cast<std::uint32_t>(kPwmClock));
  output.insert(output.end(), bodyBytes.begin(), bodyBytes.end());
  putLe32(0x04, static_cast<std::uint32_t>(output.size() - 4));
  result.bytes = std::move(output);
  return {.value = std::move(result), .error = {}};
}

}  // namespace akseq::codec::genesis
