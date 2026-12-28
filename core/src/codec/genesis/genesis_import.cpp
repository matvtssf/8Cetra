#include "akseq/codec/genesis/genesis_import.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/genesis/vgm.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/lfo_forms.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {
namespace {

constexpr double kTicksPerSecond = 240.0;  // ppqn 48 at AKAO tempo period 64500 (BPM 300)
constexpr std::uint16_t kTempoPeriod = 64500;
constexpr double kYmNativeRate = 7670453.0 / 144.0;

std::int32_t clampTick(std::int64_t tick) noexcept {
  if (tick < 0) return 0;
  if (tick > std::numeric_limits<std::int32_t>::max()) return std::numeric_limits<std::int32_t>::max();
  return static_cast<std::int32_t>(tick);
}

double linearPsgGain(std::uint8_t volume) noexcept {
  if (volume >= 15) return 0.0;
  return std::pow(10.0, -2.0 * static_cast<double>(volume) / 20.0);
}

struct DirtyNote {
  std::int32_t tick = 0;
  std::int32_t duration = 1;
  int program = 0;
  double pitch = 69.0;
  // The note retunes the previous note on this track without a new attack
  // (SMPS `smpsNoAttack` / a sustained VGM pitch write). HubNote and the Player
  // call this `slurred`; the model spells it with 0xCC/0xCD events.
  bool slurred = false;
};

struct DirtyControl {
  std::int32_t tick = 0;
  bool pan = false;
  double value = 0.0;  // gain 0..1 for volume, -1..1 for pan
};

struct DirtyVibrato {
  enum class Kind : std::uint8_t { Arm, Depth, Off };
  std::int32_t tick = 0;
  Kind kind = Kind::Off;
  int delayTicks = 0;
  int rateCode = 1;
  int shape = 9;
  int depthCents = 0;
};

struct DirtyTrack {
  std::string name;
  bool percussion = false;
  config::GenesisVoiceKind kind = config::GenesisVoiceKind::Fm;
  int preferredChannel = -1;
  double currentVolume = 1.0;
  double currentPan = 0.0;
  bool volumeSeen = false;
  bool panSeen = false;
  std::vector<DirtyNote> notes;
  std::vector<DirtyControl> controls;
  std::vector<DirtyVibrato> vibratos;
};

struct DirtyRow {
  config::GenesisPatch genesis;
  std::string name;
  std::vector<std::int16_t> pcm;
  std::uint32_t sampleRate = 44100;
  int rootKey = 69;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  bool looped = false;
  bool drum = false;
};

struct Builder {
  double tickScale = kTicksPerSecond / 44100.0;
  std::int32_t totalTick = 0;
  std::int32_t loopStartTick = 0;
  std::int32_t loopEndTick = 0;
  bool loopAvailable = false;
  std::vector<DirtyRow> rows;
  std::vector<DirtyTrack> tracks;
  std::vector<codec::akao::SourcePitchSlide> pitchSlides;
  std::map<std::pair<int, int>, int> trackIndex;  // (kind, source channel)

  std::int32_t tickAt(std::uint64_t sample) const noexcept {
    return clampTick(static_cast<std::int64_t>(std::llround(static_cast<double>(sample) * tickScale)));
  }

  int ensureTrack(config::GenesisVoiceKind kind, int channel, const std::string& name,
                  bool percussion = false) {
    const auto key = std::make_pair(static_cast<int>(kind), channel);
    const auto found = trackIndex.find(key);
    if (found != trackIndex.end()) return found->second;
    DirtyTrack track;
    track.name = name;
    track.kind = kind;
    track.preferredChannel = channel;
    track.percussion = percussion;
    tracks.push_back(std::move(track));
    const int index = static_cast<int>(tracks.size()) - 1;
    trackIndex.emplace(key, index);
    return index;
  }

  int trackFor(config::GenesisVoiceKind kind, int channel) noexcept {
    const auto found = trackIndex.find({static_cast<int>(kind), channel});
    return found == trackIndex.end() ? -1 : found->second;
  }

  void addNote(int track, std::int32_t tick, std::int32_t duration, int program, double pitch,
               bool slurred = false) {
    if (track < 0 || tick < 0) return;
    DirtyNote note;
    note.tick = tick;
    note.duration = std::max(1, duration);
    note.program = program;
    note.pitch = pitch;
    note.slurred = slurred;
    tracks[static_cast<std::size_t>(track)].notes.push_back(note);
  }

  void addPitchSlide(int track, std::int32_t tick, double endPitch) {
    if (track < 0 || tick < 0 || !std::isfinite(endPitch)) return;
    if (!pitchSlides.empty() && pitchSlides.back().track == static_cast<std::uint8_t>(track) &&
        pitchSlides.back().tick == tick) {
      pitchSlides.back().endPitch = endPitch;
      return;
    }
    codec::akao::SourcePitchSlide slide;
    slide.tick = tick;
    slide.durationTicks = 0;
    slide.endPitch = endPitch;
    slide.track = static_cast<std::uint8_t>(std::clamp(track, 0, 255));
    pitchSlides.push_back(slide);
  }

  void addVolume(int track, std::int32_t tick, double gain) {
    if (track < 0) return;
    gain = std::clamp(gain, 0.0, 1.0);
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.volumeSeen || std::abs(t.currentVolume - gain) > 1.0e-4) {
      t.currentVolume = gain;
      t.volumeSeen = true;
      t.controls.push_back({tick, false, gain});
    }
  }

  void addPan(int track, std::int32_t tick, double pan) {
    if (track < 0) return;
    pan = std::clamp(pan, -1.0, 1.0);
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.panSeen || std::abs(t.currentPan - pan) > 1.0e-4) {
      t.currentPan = pan;
      t.panSeen = true;
      t.controls.push_back({tick, true, pan});
    }
  }

  void addVibratoArm(int track, std::int32_t tick, int delayTicks, double rateHz, int shape) {
    if (track < 0) return;
    const play::LfoForm* form = play::lfoForm(static_cast<unsigned>(shape));
    const double loopLength =
        form != nullptr && form->count > 3 ? static_cast<double>(form->count - 3 - form->loopStart) : 16.0;
    const double safeRate = rateHz > 1.0e-6 ? rateHz : 1.0e-6;
    const int code = std::clamp(static_cast<int>(std::lround(243.75 / (safeRate * loopLength))), 1, 255);
    DirtyVibrato vibrato;
    vibrato.tick = tick;
    vibrato.kind = DirtyVibrato::Kind::Arm;
    vibrato.delayTicks = std::clamp(delayTicks, 0, 255);
    vibrato.rateCode = code;
    vibrato.shape = shape;
    tracks[static_cast<std::size_t>(track)].vibratos.push_back(vibrato);
  }

  void addVibratoDepth(int track, std::int32_t tick, double depthCents) {
    if (track < 0) return;
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    const int depth = std::clamp(static_cast<int>(std::lround(depthCents)), 0, 127);
    if (!t.vibratos.empty() && t.vibratos.back().tick == tick) {
      if (t.vibratos.back().kind == DirtyVibrato::Kind::Depth) {
        t.vibratos.back().depthCents = depth;
        return;
      }
      if (t.vibratos.back().kind == DirtyVibrato::Kind::Arm && t.vibratos.size() >= 2 &&
          t.vibratos[t.vibratos.size() - 2].tick == tick &&
          t.vibratos[t.vibratos.size() - 2].kind == DirtyVibrato::Kind::Depth) {
        t.vibratos[t.vibratos.size() - 2].depthCents = depth;
        return;
      }
    }
    if (!t.vibratos.empty() && t.vibratos.back().kind == DirtyVibrato::Kind::Depth &&
        t.vibratos.back().depthCents == depth) {
      return;
    }
    DirtyVibrato vibrato;
    vibrato.tick = tick;
    vibrato.kind = DirtyVibrato::Kind::Depth;
    vibrato.depthCents = depth;
    t.vibratos.push_back(vibrato);
  }

  void addVibratoOff(int track, std::int32_t tick) {
    if (track < 0) return;
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.vibratos.empty() && t.vibratos.back().kind == DirtyVibrato::Kind::Off &&
        t.vibratos.back().tick == tick) {
      return;
    }
    DirtyVibrato vibrato;
    vibrato.tick = tick;
    vibrato.kind = DirtyVibrato::Kind::Off;
    t.vibratos.push_back(vibrato);
  }

  int addFmRow(const config::FmPatch& patch, int sourceChannel) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].genesis.kind == config::GenesisVoiceKind::Fm && rows[i].genesis.hasFm &&
          rows[i].genesis.fm == patch && rows[i].genesis.sourceChannel == sourceChannel) {
        return static_cast<int>(i);
      }
    }
    DirtyRow row;
    row.genesis.kind = config::GenesisVoiceKind::Fm;
    row.genesis.hasFm = true;
    row.genesis.fm = patch;
    row.genesis.sourceChannel = sourceChannel;
    row.name = "FM " + std::to_string(sourceChannel + 1) + " patch " + std::to_string(rows.size() + 1);
    row.rootKey = 69;
    rows.push_back(std::move(row));
    return static_cast<int>(rows.size()) - 1;
  }

  int addPsgRow(config::GenesisVoiceKind kind, std::uint8_t noiseControl, int sourceChannel) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].genesis.kind == kind &&
          rows[i].genesis.sourceChannel == sourceChannel &&
          (kind == config::GenesisVoiceKind::PsgTone ||
           rows[i].genesis.psgNoiseControl == noiseControl)) {
        return static_cast<int>(i);
      }
    }
    DirtyRow row;
    row.genesis.kind = kind;
    row.genesis.psgNoiseControl = noiseControl;
    row.genesis.sourceChannel = sourceChannel;
    row.name = kind == config::GenesisVoiceKind::PsgNoise
                   ? "PSG noise " + std::to_string(noiseControl & 7u)
                   : "PSG tone";
    row.rootKey = 69;
    row.drum = kind == config::GenesisVoiceKind::PsgNoise;
    rows.push_back(std::move(row));
    return static_cast<int>(rows.size()) - 1;
  }

  int addSampleRow(config::GenesisVoiceKind kind, std::vector<std::int16_t> pcm,
                   std::uint32_t sampleRate, int rootKey, std::uint32_t loopStart,
                   std::uint32_t loopEnd, bool looping, int sourceChannel, std::string name,
                   bool drum = false) {
    DirtyRow row;
    row.genesis.kind = kind;
    row.genesis.sourceChannel = sourceChannel;
    row.name = std::move(name);
    row.pcm = std::move(pcm);
    row.sampleRate = sampleRate == 0 ? 44100u : sampleRate;
    row.rootKey = rootKey;
    row.loopStart = loopStart;
    row.loopEnd = loopEnd;
    row.looped = looping;
    row.drum = drum;
    rows.push_back(std::move(row));
    return static_cast<int>(rows.size()) - 1;
  }

  base::Result<driver::ImportedSong> finish(const VgmFile& file,
                                            const GenesisImportOptions& options,
                                            const std::string& sourceFamily,
                                            GenesisImportReport* reportOut);
};

// A pitch change while a key stays on is a SLUR only when the new pitch is then held. SMPS software
// vibrato (e.g. Green Hill's lead late in the loop) writes a new F-number every 16-24 ticks at 240
// ticks/s and keeps moving; a `smpsNoAttack` retune lands on the target pitch and stays there (Green
// Hill's slurred pads hold it for 90 ticks). A sustained new pitch shorter than two 60 Hz updates is
// treated as modulation, not as a new note. The initial pitch still sounds for its own short span
// before the accepted retune; that is exactly the SMPS `note, smpsNoAttack next-note` shape.
constexpr std::int32_t kSlurStableTicks = 32;

void emitSegmentedNote(Builder& builder, int track, std::uint64_t startSample,
                       std::uint64_t endSample, double startPitch, int program,
                       const std::vector<std::pair<std::uint64_t, double>>& pitchChanges,
                       bool keepFastChanges = false, bool pitchChangesAsSlides = false) {
  if (track < 0) return;
  const std::int32_t startTick = builder.tickAt(startSample);
  const std::int32_t endTick = std::max(startTick + 1, builder.tickAt(endSample));
  if (pitchChangesAsSlides) {
    double pitch = startPitch;
    for (const auto& entry : pitchChanges) {
      if (!std::isfinite(entry.second) || !(entry.second > 0.0)) continue;
      const std::int32_t tick = builder.tickAt(entry.first);
      if (tick <= startTick) {
        pitch = entry.second;
        continue;
      }
      if (tick >= endTick) continue;
      builder.addPitchSlide(track, tick, entry.second);
    }
    builder.addNote(track, startTick, std::max(1, endTick - startTick), program, pitch, false);
    return;
  }
  struct Change {
    std::int32_t tick = 0;
    double pitch = 0.0;
  };
  std::vector<Change> changes;
  double firstPitch = startPitch;
  for (const auto& entry : pitchChanges) {
    const double pitch = entry.second;
    if (!std::isfinite(pitch) || !(pitch > 0.0)) continue;
    const std::int32_t tick = builder.tickAt(entry.first);
    if (tick <= startTick) {
      firstPitch = pitch;
      continue;
    }
    if (tick >= endTick) continue;
    if (!changes.empty() && changes.back().tick == tick) {
      changes.back().pitch = pitch;
      continue;
    }
    const double previous = changes.empty() ? firstPitch : changes.back().pitch;
    if (std::abs(1200.0 * std::log2(pitch / previous)) < 1.0) continue;
    changes.push_back({tick, pitch});
  }
  struct Boundary {
    std::int32_t tick = 0;
    double pitch = 0.0;
  };
  std::vector<Boundary> boundaries;
  const std::int32_t minStableTicks = keepFastChanges ? 1 : kSlurStableTicks;
  for (std::size_t i = 0; i < changes.size(); ++i) {
    const std::int32_t nextTick = i + 1 < changes.size() ? changes[i + 1].tick : endTick;
    if (nextTick - changes[i].tick < minStableTicks) continue;
    if (!boundaries.empty() && changes[i].tick <= boundaries.back().tick) continue;
    boundaries.push_back({changes[i].tick, changes[i].pitch});
  }
  std::int32_t segmentStart = startTick;
  double segmentPitch = firstPitch;
  bool slurred = false;
  for (const Boundary& boundary : boundaries) {
    if (boundary.tick <= segmentStart) {
      segmentPitch = boundary.pitch;
      continue;
    }
    builder.addNote(track, segmentStart, boundary.tick - segmentStart, program, segmentPitch, slurred);
    segmentStart = boundary.tick;
    segmentPitch = boundary.pitch;
    slurred = true;
  }
  builder.addNote(track, segmentStart, std::max(1, endTick - segmentStart), program, segmentPitch,
                  slurred);
}

std::uint8_t fmCarrierMask(unsigned algorithm) noexcept {
  static constexpr std::array<std::uint8_t, 8> kCarriers{
      0x08, 0x08, 0x08, 0x08, 0x0A, 0x0E, 0x0E, 0x0F};
  return kCarriers[algorithm & 7u];
}

// A carrier's TL is a channel-gain fact, while a modulator's TL changes timbre. Keep the carriers'
// relative TLs inside the patch (so differing carriers keep their balance) and pull the common
// attenuation into the hub volume lane: 0.75 dB per TL step, exactly the YM2612 register law.
double normalizeFmCarrierLevels(config::FmPatch& patch,
                                const std::array<std::uint8_t, 4>& absoluteTl,
                                std::array<std::uint8_t, 4>& relativeTl) noexcept {
  const std::uint8_t mask = fmCarrierMask(patch.algorithm);
  if (mask == 0) return 1.0;
  std::uint8_t minimum = 127;
  for (std::size_t i = 0; i < 4; ++i) {
    if ((mask & (1u << i)) != 0) minimum = std::min(minimum, absoluteTl[i]);
  }
  for (std::size_t i = 0; i < 4; ++i) {
    if ((mask & (1u << i)) != 0) {
      relativeTl[i] = static_cast<std::uint8_t>(absoluteTl[i] - minimum);
      patch.operators[i].totalLevel = relativeTl[i];
    } else {
      relativeTl[i] = patch.operators[i].totalLevel;
    }
  }
  return std::pow(10.0, -0.75 * static_cast<double>(minimum) / 20.0);
}

double ymPitchFromFrequency(std::uint16_t fnum, unsigned block) noexcept {
  if (fnum == 0 || block > 7) return std::numeric_limits<double>::quiet_NaN();
  const double hz = static_cast<double>(fnum) * kYmNativeRate * std::ldexp(1.0, static_cast<int>(block) - 1) /
                    1048576.0;
  if (!(hz > 0.0)) return std::numeric_limits<double>::quiet_NaN();
  return 69.0 + 12.0 * std::log2(hz / 440.0);
}

double psgPitchForPeriod(std::uint16_t period, double clock) noexcept {
  if (period == 0 || !(clock > 0.0)) return std::numeric_limits<double>::quiet_NaN();
  const double hz = clock / (32.0 * static_cast<double>(period));
  return 69.0 + 12.0 * std::log2(hz / 440.0);
}

struct FmChannel {
  config::FmPatch patch;
  std::array<std::uint8_t, 4> absoluteTl{};
  std::array<std::uint8_t, 4> relativeTl{};
  double carrierGain = 1.0;
  std::uint16_t fnumLow = 0;
  std::uint8_t fnumHigh = 0;
  std::uint8_t keyMask = 0;
  double pan = 0.0;
  bool active = false;
  std::uint64_t startSample = 0;
  double pitch = 69.0;
  unsigned baseFnum = 0;
  unsigned baseBlock = 0;
  int program = -1;
  std::vector<std::pair<std::uint64_t, double>> pitchChanges;
};

struct FmGlobal {
  bool lfoEnabled = false;
  unsigned lfoRate = 0;
};

struct SoftwareLfoState {
  bool active = false;
  int delayTicks = 0;
  int shape = 9;
  double depthFnumPeakToPeak = 0.0;
};

double fnumSwingCents(unsigned fnum, double depthFnumPeakToPeak) {
  if (fnum == 0 || !(depthFnumPeakToPeak > 0.0)) return 0.0;
  double swing = depthFnumPeakToPeak * 0.5;
  double low = static_cast<double>(fnum) - swing;
  if (low < std::max(1.0, static_cast<double>(fnum) * 0.05)) {
    low = std::max(1.0, static_cast<double>(fnum) * 0.05);
  }
  const double high = static_cast<double>(fnum) + swing;
  if (!(high > low)) return 0.0;
  return 1200.0 * std::log2(high / low);
}

void captureFm(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  std::array<FmChannel, 6> channels{};
  std::array<SoftwareLfoState, 6> softwareLfos{};
  FmGlobal global;
  const double clock = file.header.ym2612Clock != 0 ? static_cast<double>(file.header.ym2612Clock) : 7670453.0;
  auto closeNote = [&](int c, std::uint64_t atSample) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    if (!channel.active) return;
    const config::GenesisVoiceKind kind = config::GenesisVoiceKind::Fm;
    const int track = builder.ensureTrack(
        kind, c, "FM " + std::to_string(c + 1));
    emitSegmentedNote(builder, track, channel.startSample, atSample, channel.pitch, channel.program,
                      channel.pitchChanges, options.captureFastPitchChanges,
                      options.pitchChangesAsSlides);
    channel.active = false;
    channel.pitchChanges.clear();
  };
  auto startNote = [&](int c, std::uint64_t atSample) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    closeNote(c, atSample);
    const unsigned fnum = (static_cast<unsigned>(channel.fnumHigh & 7u) << 8) | channel.fnumLow;
    const unsigned block = (channel.fnumHigh >> 3) & 7u;
    const double pitch = ymPitchFromFrequency(static_cast<std::uint16_t>(fnum), block);
    if (!std::isfinite(pitch)) return;
    config::FmPatch patch = channel.patch;
    channel.carrierGain =
        normalizeFmCarrierLevels(patch, channel.absoluteTl, channel.relativeTl);
    patch.ams = channel.patch.ams;
    patch.pms = channel.patch.pms;
    patch.lfoEnabled = global.lfoEnabled;
    patch.lfoRate = static_cast<std::uint8_t>(global.lfoRate & 7u);
    channel.program = builder.addFmRow(patch, c);
    channel.pitch = pitch;
    channel.baseFnum = fnum;
    channel.baseBlock = block;
    channel.startSample = atSample;
    channel.active = true;
    channel.pitchChanges.clear();
    const int noteTrack = builder.ensureTrack(config::GenesisVoiceKind::Fm, c,
                                              "FM " + std::to_string(c + 1));
    builder.addVolume(noteTrack, builder.tickAt(atSample), channel.carrierGain);
    if (softwareLfos[static_cast<std::size_t>(c)].active) {
      const int track = builder.ensureTrack(config::GenesisVoiceKind::Fm, c,
                                            "FM " + std::to_string(c + 1));
      const double cents = fnumSwingCents(
          channel.baseFnum, softwareLfos[static_cast<std::size_t>(c)].depthFnumPeakToPeak);
      if (cents > 0.01) builder.addVibratoDepth(track, builder.tickAt(atSample), cents);
    }
  };
  auto notePitchWrite = [&](int c, std::uint64_t atSample) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    if (!channel.active) return;
    if (softwareLfos[static_cast<std::size_t>(c)].active) return;
    const unsigned fnum =
        (static_cast<unsigned>(channel.fnumHigh & 7u) << 8) | channel.fnumLow;
    const unsigned block = (channel.fnumHigh >> 3) & 7u;
    const double pitch = ymPitchFromFrequency(static_cast<std::uint16_t>(fnum), block);
    if (!std::isfinite(pitch)) return;
    if (!channel.pitchChanges.empty() && channel.pitchChanges.back().first == atSample) {
      // The F-number and block are written as separate register writes at the
      // same VGM sample; only their combined value is a pitch.
      channel.pitchChanges.back().second = pitch;
      return;
    }
    const double previous =
        channel.pitchChanges.empty() ? channel.pitch : channel.pitchChanges.back().second;
    if (std::abs(1200.0 * std::log2(pitch / previous)) < 1.0) return;
    channel.pitchChanges.emplace_back(atSample, pitch);
  };

  std::vector<GenesisSoftwareLfo> lfos = options.softwareLfos;
  std::stable_sort(lfos.begin(), lfos.end(),
                   [](const GenesisSoftwareLfo& a, const GenesisSoftwareLfo& b) {
                     return a.sample < b.sample;
                   });
  std::size_t nextLfo = 0;
  auto applyLfosThrough = [&](std::uint64_t sample) {
    while (nextLfo < lfos.size() && lfos[nextLfo].sample <= sample) {
      const GenesisSoftwareLfo& event = lfos[nextLfo++];
      if (event.psg) continue;
      if (event.channel < 0 || event.channel >= 6) continue;
      const int c = event.channel;
      SoftwareLfoState& state = softwareLfos[static_cast<std::size_t>(c)];
      FmChannel& channel = channels[static_cast<std::size_t>(c)];
      const int track = builder.ensureTrack(config::GenesisVoiceKind::Fm, c,
                                            "FM " + std::to_string(c + 1));
      const std::int32_t tick = builder.tickAt(event.sample);
      if (event.action == GenesisSoftwareLfo::Action::Arm) {
        state.active = true;
        state.delayTicks = event.delayTicks;
        state.shape = event.shape;
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        builder.addVibratoArm(track, tick, event.delayTicks, event.rateHz, event.shape);
        if (channel.active) {
          const double cents = fnumSwingCents(channel.baseFnum, state.depthFnumPeakToPeak);
          if (cents > 0.01) builder.addVibratoDepth(track, tick, cents);
        }
      } else if (event.action == GenesisSoftwareLfo::Action::Depth) {
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        if (channel.active) {
          builder.addVibratoDepth(track, tick,
                                  fnumSwingCents(channel.baseFnum, state.depthFnumPeakToPeak));
        }
      } else {
        state.active = false;
        builder.addVibratoOff(track, tick);
      }
    }
  };

  for (const VgmWrite& write : file.writes) {
    if (write.kind != VgmWriteKind::Ym2612) continue;
    applyLfosThrough(write.sample);
    const std::uint8_t port = write.port & 1u;
    const std::uint8_t reg = write.reg;
    const std::uint8_t value = static_cast<std::uint8_t>(write.value & 0xFFu);
    if (reg == 0x22) {
      global.lfoEnabled = (value & 8u) != 0;
      global.lfoRate = value & 7u;
      continue;
    }
    if (reg == 0x28) {
      int c = static_cast<int>(value & 3u);
      if ((value & 4u) != 0) c += 3;
      if (c < 0 || c >= 6) continue;
      FmChannel& channel = channels[static_cast<std::size_t>(c)];
      const std::uint8_t oldMask = channel.keyMask;
      const std::uint8_t newMask = static_cast<std::uint8_t>((value >> 4) & 0x0Fu);
      channel.keyMask = newMask;
      if (oldMask == 0 && newMask != 0) startNote(c, write.sample);
      else if (oldMask != 0 && newMask == 0) closeNote(c, write.sample);
      continue;
    }
    if (reg >= 0xA0) {
      const int c = static_cast<int>(reg & 3u) + (port != 0 ? 3 : 0);
      if (c >= 6) continue;
      if (reg >= 0xA0 && reg <= 0xA2) {
        channels[static_cast<std::size_t>(c)].fnumLow = value;
        notePitchWrite(c, write.sample);
      } else if (reg >= 0xA4 && reg <= 0xA6) {
        channels[static_cast<std::size_t>(c)].fnumHigh = value & 0x3Fu;
        notePitchWrite(c, write.sample);
      } else if (reg >= 0xB0 && reg <= 0xB2) {
        config::FmPatch& patch = channels[static_cast<std::size_t>(c)].patch;
        patch.feedback = static_cast<std::uint8_t>((value >> 3) & 7u);
        patch.algorithm = static_cast<std::uint8_t>(value & 7u);
        FmChannel& channel = channels[static_cast<std::size_t>(c)];
        channel.carrierGain =
            normalizeFmCarrierLevels(channel.patch, channel.absoluteTl, channel.relativeTl);
        if (channel.active) {
          const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
          builder.addVolume(track, builder.tickAt(write.sample), channel.carrierGain);
        }
      } else if (reg >= 0xB4 && reg <= 0xB6) {
        FmChannel& channel = channels[static_cast<std::size_t>(c)];
        channel.patch.ams = static_cast<std::uint8_t>((value >> 4) & 3u);
        channel.patch.pms = static_cast<std::uint8_t>(value & 7u);
        const bool left = (value & 0x80u) != 0;
        const bool right = (value & 0x40u) != 0;
        channel.pan = left && right ? 0.0 : left ? -1.0 : right ? 1.0 : 0.0;
        if (channel.active) {
          const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
          if (track >= 0) builder.addPan(track, builder.tickAt(write.sample), channel.pan);
        }
      }
      (void)clock;
      continue;
    }
    if (reg < 0x30 || reg > 0x9F) continue;
    const int c = static_cast<int>(reg & 3u) + (port != 0 ? 3 : 0);
    if (c >= 6) continue;
    const unsigned slot = (reg >> 2) & 3u;
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    static constexpr std::array<unsigned, 4> kSlotToLogical{{0, 2, 1, 3}};
    const unsigned logical = kSlotToLogical[slot & 3u];
    config::FmOperator& op = channel.patch.operators[logical];
    switch (reg & 0xF0u) {
      case 0x30:
        op.detune = static_cast<std::uint8_t>((value >> 4) & 7u);
        op.mul = static_cast<std::uint8_t>(value & 15u);
        break;
      case 0x40:
        op.totalLevel = static_cast<std::uint8_t>(value & 0x7Fu);
        channel.absoluteTl[logical] = op.totalLevel;
        channel.carrierGain =
            normalizeFmCarrierLevels(channel.patch, channel.absoluteTl, channel.relativeTl);
        if (channel.active) {
          const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
          builder.addVolume(track, builder.tickAt(write.sample), channel.carrierGain);
        }
        break;
      case 0x50:
        op.rateScaling = static_cast<std::uint8_t>(value >> 6);
        op.attackRate = static_cast<std::uint8_t>(value & 31u);
        break;
      case 0x60:
        op.amplitudeModulation = (value & 0x80u) != 0;
        op.decayRate = static_cast<std::uint8_t>(value & 31u);
        break;
      case 0x70:
        op.sustainRate = static_cast<std::uint8_t>(value & 31u);
        break;
      case 0x80:
        op.sustainLevel = static_cast<std::uint8_t>(value >> 4);
        op.releaseRate = static_cast<std::uint8_t>(value & 15u);
        break;
      case 0x90:
        op.ssgEg = static_cast<std::uint8_t>(value & 15u);
        break;
      default:
        break;
    }
  }
  applyLfosThrough(file.header.totalSamples);
  const std::uint64_t end = std::max<std::uint64_t>(file.header.totalSamples, 1);
  for (int c = 0; c < 6; ++c) closeNote(c, end);

  for (int c = 0; c < 6; ++c) {
    const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
    if (track >= 0 && !builder.tracks[static_cast<std::size_t>(track)].notes.empty()) {
      builder.addPan(track, 0, channels[static_cast<std::size_t>(c)].pan);
    }
  }
}

struct PsgChannel {
  std::uint16_t period = 0;
  std::uint8_t volume = 15;
  std::uint8_t noise = 0;
  bool active = false;
  std::uint64_t startSample = 0;
  std::uint16_t activePeriod = 0;
  std::uint8_t activeNoise = 0;
  double pitch = 69.0;
  int program = -1;
  std::vector<std::pair<std::uint64_t, double>> pitchChanges;
};

double periodSwingCents(unsigned period, double depthPeakToPeak) {
  if (period == 0 || !(depthPeakToPeak > 0.0)) return 0.0;
  const double swing = depthPeakToPeak * 0.5;
  const double low = std::max(1.0, static_cast<double>(period) - swing);
  const double high = static_cast<double>(period) + swing;
  if (!(high > low)) return 0.0;
  return 1200.0 * std::log2(high / low);
}

void capturePsg(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  if (!file.header.hasSn76489()) return;
  const double clock = file.header.sn76489Clock != 0 ? static_cast<double>(file.header.sn76489Clock)
                                                     : 3579545.0;
  std::array<PsgChannel, 4> channels{};
  std::array<SoftwareLfoState, 4> softwareLfos{};
  std::uint8_t latch = 0;
  auto trackFor = [&](int c) {
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    return builder.ensureTrack(kind, c, c == 3 ? "PSG noise" : "PSG " + std::to_string(c + 1),
                               c == 3);
  };
  auto pitchOf = [&](const PsgChannel& channel, int c) {
    if (c == 3) {
      // SN76489 noise shift clock.  The PSG's input clock is divided by 16,
      // the noise counter counts 2*(0x10 << NF) of those ticks, so NF 0..2
      // shift at clock/(512 << NF).  NF=3 follows tone-3's counter:
      // clock/(32*period), with period 0 read as 0x400 like the tone.
      const unsigned nf = channel.noise & 3u;
      if (nf == 3) {
        // Sega VDP PSG: a zero tone-3 period is the chip's MAXIMUM rate (the Sonic 2 driver writes
        // C0 00 before E7 for its hi-hat). Treating 0 as 0x400 made that noise a 109 Hz rumble.
        const unsigned period = channels[2].period != 0 ? channels[2].period : 1u;
        const double shiftHz = clock / (32.0 * static_cast<double>(period));
        // Every noise mode is stored at one eighth of the shift clock (the renderer multiplies its phase
        // by 8). NF3's maximum rate (111.86 kHz at period 0/1) then lands at 13.98 kHz; the AKAO key clamps
        // that to 127 (12.54 kHz), still giving 100.3 kHz in the renderer — above any output sample rate.
        return 69.0 + 12.0 * std::log2((shiftHz / 8.0) / 440.0);
      }
      const double shiftHz = clock / (512.0 * static_cast<double>(1u << nf));
      // The renderer advances the coarse NF 0..2 noise phase at 8x the note
      // frequency, so store the pitch that yields the true shift rate.  NF=3
      // uses the rate directly (its tone period can be far below MIDI 0 / 8).
      return 69.0 + 12.0 * std::log2((shiftHz / 8.0) / 440.0);
    }
    return psgPitchForPeriod(channel.period, clock);
  };
  auto closeNote = [&](int c, std::uint64_t atSample) {
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    if (!channel.active) return;
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    const int track = builder.ensureTrack(kind, c, c == 3 ? "PSG noise" : "PSG " + std::to_string(c + 1),
                                          c == 3);
    emitSegmentedNote(builder, track, channel.startSample, atSample, channel.pitch, channel.program,
                      channel.pitchChanges, options.captureFastPitchChanges,
                      options.pitchChangesAsSlides);
    channel.active = false;
    channel.pitchChanges.clear();
  };
  auto startNote = [&](int c, std::uint64_t atSample) {
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    closeNote(c, atSample);
    const double pitch = pitchOf(channel, c);
    if (!std::isfinite(pitch)) return;
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    const int row = builder.addPsgRow(kind, c == 3 ? channel.noise : 0, c);
    channel.program = row;
    channel.pitch = pitch;
    channel.activePeriod = channel.period;
    channel.startSample = atSample;
    channel.active = true;
    channel.pitchChanges.clear();
    if (c < 3 && softwareLfos[static_cast<std::size_t>(c)].active) {
      builder.addVibratoDepth(trackFor(c), builder.tickAt(atSample),
                              periodSwingCents(channel.activePeriod,
                                               softwareLfos[static_cast<std::size_t>(c)]
                                                   .depthFnumPeakToPeak));
    }
  };
  auto recordPitch = [&](PsgChannel& channel, std::uint64_t atSample, double pitch) {
    if (!channel.active || !std::isfinite(pitch) || !(pitch > 0.0)) return;
    const int c = static_cast<int>(&channel - channels.data());
    if (c >= 0 && c < 3 && softwareLfos[static_cast<std::size_t>(c)].active) return;
    if (!channel.pitchChanges.empty() && channel.pitchChanges.back().first == atSample) {
      channel.pitchChanges.back().second = pitch;
      return;
    }
    const double previous =
        channel.pitchChanges.empty() ? channel.pitch : channel.pitchChanges.back().second;
    if (std::abs(1200.0 * std::log2(pitch / previous)) < 1.0) return;
    channel.pitchChanges.emplace_back(atSample, pitch);
  };
  auto applyVolume = [&](int c, std::uint64_t atSample) {
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    const int track = builder.ensureTrack(kind, c, c == 3 ? "PSG noise" : "PSG " + std::to_string(c + 1),
                                          c == 3);
    builder.addVolume(track, builder.tickAt(atSample), linearPsgGain(channel.volume));
  };

  std::vector<GenesisSoftwareLfo> lfos;
  for (const GenesisSoftwareLfo& event : options.softwareLfos) {
    if (event.psg && event.channel >= 0 && event.channel < 4) lfos.push_back(event);
  }
  std::stable_sort(lfos.begin(), lfos.end(),
                   [](const GenesisSoftwareLfo& a, const GenesisSoftwareLfo& b) {
                     return a.sample < b.sample;
                   });
  std::size_t nextLfo = 0;
  auto applyLfosThrough = [&](std::uint64_t sample) {
    while (nextLfo < lfos.size() && lfos[nextLfo].sample <= sample) {
      const GenesisSoftwareLfo& event = lfos[nextLfo++];
      const int c = event.channel;
      SoftwareLfoState& state = softwareLfos[static_cast<std::size_t>(c)];
      PsgChannel& channel = channels[static_cast<std::size_t>(c)];
      const int track = trackFor(c);
      const std::int32_t tick = builder.tickAt(event.sample);
      if (event.action == GenesisSoftwareLfo::Action::Arm) {
        state.active = true;
        state.delayTicks = event.delayTicks;
        state.shape = event.shape;
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        builder.addVibratoArm(track, tick, event.delayTicks, event.rateHz, event.shape);
        if (channel.active) {
          builder.addVibratoDepth(track, tick,
                                  periodSwingCents(channel.activePeriod, state.depthFnumPeakToPeak));
        }
      } else if (event.action == GenesisSoftwareLfo::Action::Depth) {
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        if (channel.active) {
          builder.addVibratoDepth(track, tick,
                                  periodSwingCents(channel.activePeriod, state.depthFnumPeakToPeak));
        }
      } else {
        state.active = false;
        builder.addVibratoOff(track, tick);
      }
    }
  };

  for (const VgmWrite& write : file.writes) {
    if (write.kind != VgmWriteKind::Sn76489) continue;
    applyLfosThrough(write.sample);
    const std::uint8_t value = static_cast<std::uint8_t>(write.value & 0xFFu);
    const bool latched = (value & 0x80u) != 0;
    if (latched) latch = static_cast<std::uint8_t>((value >> 4) & 7u);
    // SN76489 latch: bits 6-5 select one of four channels; bit 4 is 0 for
    // tone/noise frequency (or noise control) and 1 for volume; bits 3-0 are
    // the low data nibble.  A byte with bit 7 clear continues that latched
    // register: bits 5-0 are the high six frequency bits.  The previous
    // decoder treated latch 0..3 as tones/noise and 4..7 as volumes, which is
    // not the SN76489 register map (volume writes became period writes and
    // noise control became volume).
    const int channelIndex = (latch >> 1) & 3;
    const bool isVolume = (latch & 1u) != 0;
    if (channelIndex < 3) {
      PsgChannel& channel = channels[static_cast<std::size_t>(channelIndex)];
      if (!isVolume) {
        const std::uint16_t oldPeriod = channel.period;
        if (latched) {
          channel.period =
              static_cast<std::uint16_t>((channel.period & 0x3F0u) | (value & 0x0Fu));
        } else {
          channel.period =
              static_cast<std::uint16_t>((channel.period & 0x00Fu) |
                                         ((static_cast<unsigned>(value) & 0x3Fu) << 4));
        }
        if (channel.period != oldPeriod && channel.volume < 15 && channel.active) {
          recordPitch(channel, write.sample, pitchOf(channel, channelIndex));
        }
        if (channelIndex == 2 && channels[3].volume < 15 && channels[3].active &&
            (channels[3].noise & 3u) == 3u) {
          recordPitch(channels[3], write.sample, pitchOf(channels[3], 3));
        }
      } else {
        const std::uint8_t oldVolume = channel.volume;
        channel.volume = static_cast<std::uint8_t>(value & 0x0Fu);
        applyVolume(channelIndex, write.sample);
        if (oldVolume >= 15 && channel.volume < 15) startNote(channelIndex, write.sample);
        else if (oldVolume < 15 && channel.volume >= 15) closeNote(channelIndex, write.sample);
      }
    } else {
      PsgChannel& channel = channels[3];
      if (!isVolume) {
        const std::uint8_t noise = static_cast<std::uint8_t>(value & 0x07u);
        if (channel.noise != noise) {
          channel.noise = noise;
          if (channel.volume < 15 && channel.active) {
            recordPitch(channel, write.sample, pitchOf(channel, 3));
          }
        }
      } else {
        const std::uint8_t oldVolume = channel.volume;
        channel.volume = static_cast<std::uint8_t>(value & 0x0Fu);
        applyVolume(3, write.sample);
        if (oldVolume >= 15 && channel.volume < 15) startNote(3, write.sample);
        else if (oldVolume < 15 && channel.volume >= 15) closeNote(3, write.sample);
      }
    }
  }
  applyLfosThrough(file.header.totalSamples);
  const std::uint64_t end = std::max<std::uint64_t>(file.header.totalSamples, 1);
  for (int c = 0; c < 4; ++c) closeNote(c, end);
}

std::uint64_t endSample(const VgmFile& file) noexcept;

void captureDac(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  if (!options.includeDacStreams) return;
  struct Point {
    std::uint64_t sample = 0;
    std::uint8_t value = 0;
  };
  std::vector<Point> points;
  for (const VgmWrite& write : file.writes) {
    if (write.kind == VgmWriteKind::Ym2612 && write.port == 0 && write.reg == 0x2A) {
      points.push_back({write.sample, static_cast<std::uint8_t>(write.value & 0xFFu)});
    }
  }
  const int track = builder.ensureTrack(config::GenesisVoiceKind::Dac, 5, "DAC", true);
  int clipIndex = 0;
  std::size_t first = 0;
  while (first < points.size()) {
    std::size_t last = first + 1;
    while (last < points.size()) {
      const std::uint64_t previous = points[last - 1].sample;
      const std::uint64_t next = points[last].sample;
      const std::uint64_t gap = next >= previous ? next - previous : 0;
      if (gap > 64) break;
      ++last;
    }
    const std::size_t count = last - first;
    if (count >= 4) {
      const std::uint64_t elapsedSamples =
          points[last - 1].sample >= points[first].sample ? points[last - 1].sample - points[first].sample : 0;
      const double step = count > 1 ? static_cast<double>(elapsedSamples) / static_cast<double>(count - 1) : 1.0;
      const double rate = std::clamp(44100.0 / std::max(1.0, step), 1000.0, 96000.0);
      std::vector<std::int16_t> pcm;
      pcm.reserve(count);
      for (std::size_t i = first; i < last; ++i) {
        pcm.push_back(static_cast<std::int16_t>((static_cast<int>(points[i].value) - 128) * 256));
      }
      const std::string name = "DAC " + std::to_string(++clipIndex);
      const int row = builder.addSampleRow(config::GenesisVoiceKind::Dac, std::move(pcm),
                                           static_cast<std::uint32_t>(std::lround(rate)), 69, 0, 0, false, 5,
                                           name, true);
      const std::int32_t startTick = builder.tickAt(points[first].sample);
      const std::int32_t duration = std::max(
          1, static_cast<int>(std::llround(static_cast<double>(count) / rate * kTicksPerSecond)));
      builder.addNote(track, startTick, duration, row, 69.0);
    }
    first = last;
  }
}

void captureRf5c164(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  if (!options.includeRf5c164 || !file.header.hasRf5c164()) return;
  std::array<std::uint8_t, 65536> ram{};
  std::array<std::uint8_t, 8> volume{};
  std::array<std::uint8_t, 8> pan{};
  std::array<std::uint16_t, 8> step{};
  std::array<std::uint16_t, 8> loop{};
  std::array<std::uint16_t, 8> startAddress{};
  std::array<bool, 8> enabled{};
  int currentChannel = 0;
  bool masterEnabled = false;
  std::uint32_t ramBankBase = 0;
  const double chipRate = file.header.rf5c164Clock != 0
                              ? static_cast<double>(file.header.rf5c164Clock) / 384.0
                              : 32552.0833333333;

  struct Active {
    bool active = false;
    std::uint64_t startSample = 0;
    int row = -1;
    double pitch = 69.0;
  };
  std::array<Active, 8> active{};
  std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, bool, std::uint64_t>, int> rowCache;
  auto trackFor = [&](int channel) {
    return builder.ensureTrack(config::GenesisVoiceKind::Rf5c164, channel,
                               "RF5C164 " + std::to_string(channel + 1));
  };
  auto closeChannel = [&](int channel, std::uint64_t atSample) {
    Active& state = active[static_cast<std::size_t>(channel)];
    if (!state.active) return;
    const std::int32_t start = builder.tickAt(state.startSample);
    const std::int32_t end = std::max(start + 1, builder.tickAt(atSample));
    builder.addNote(trackFor(channel), start, end - start, state.row, state.pitch);
    state.active = false;
  };
  auto startChannel = [&](int channel, std::uint64_t atSample) {
    closeChannel(channel, atSample);
    const int c = channel;
    if (step[static_cast<std::size_t>(c)] == 0) return;
    const std::uint32_t s = startAddress[static_cast<std::size_t>(c)];
    if (s >= ram.size()) return;
    std::uint32_t e = s;
    while (e < ram.size() && ram[e] != 0xFF) ++e;
    if (e <= s) return;
    std::uint32_t l = loop[static_cast<std::size_t>(c)];
    const bool looped = l >= s && l < e && ram[l] != 0xFF;
    if (!looped) l = 0;
    std::vector<std::int16_t> pcm;
    pcm.reserve(e - s);
    std::uint64_t hash = 1469598103934665603ull;
    for (std::uint32_t address = s; address < e; ++address) {
      const std::uint8_t byte = ram[address];
      const int magnitude = static_cast<int>(byte & 0x7Fu) * 256;
      const int value = (byte & 0x80u) != 0 ? magnitude : -magnitude;
      pcm.push_back(static_cast<std::int16_t>(value));
      hash ^= byte;
      hash *= 1099511628211ull;
    }
    const auto key = std::make_tuple(s, e, l, looped, hash);
    int row = -1;
    const auto found = rowCache.find(key);
    if (found != rowCache.end()) {
      row = found->second;
    } else {
      row = builder.addSampleRow(
          config::GenesisVoiceKind::Rf5c164, std::move(pcm),
          static_cast<std::uint32_t>(std::lround(chipRate)), 69, l > s ? l - s : 0,
          looped ? e - s : static_cast<std::uint32_t>(e - s), looped, c,
          "RF5C164 " + std::to_string(c + 1) + " clip " + std::to_string(rowCache.size() + 1));
      rowCache.emplace(key, row);
    }
    const double pitch = 69.0 + 12.0 *
                                    std::log2(static_cast<double>(step[static_cast<std::size_t>(c)]) / 2048.0);
    Active& state = active[static_cast<std::size_t>(c)];
    state.active = true;
    state.startSample = atSample;
    state.row = row;
    state.pitch = pitch;
  };
  auto syncAudible = [&](int channel, std::uint64_t atSample) {
    const bool should = enabled[static_cast<std::size_t>(channel)] && masterEnabled;
    Active& state = active[static_cast<std::size_t>(channel)];
    if (should && !state.active) startChannel(channel, atSample);
    else if (!should && state.active) closeChannel(channel, atSample);
  };
  auto applyGain = [&](int channel, std::uint64_t atSample) {
    const int track = trackFor(channel);
    builder.addVolume(track, builder.tickAt(atSample),
                      static_cast<double>(volume[static_cast<std::size_t>(channel)]) / 255.0);
    const int p = pan[static_cast<std::size_t>(channel)];
    builder.addPan(track, builder.tickAt(atSample),
                   std::clamp((static_cast<double>(p >> 4) - static_cast<double>(p & 0x0F)) / 15.0, -1.0, 1.0));
  };

  for (const VgmWrite& write : file.writes) {
    if (write.kind == VgmWriteKind::Rf5c164Memory) {
      for (std::size_t i = 0; i < write.bytes.size(); ++i) {
        ram[(static_cast<std::size_t>(ramBankBase) + static_cast<std::size_t>(write.address) + i) & 0xFFFFu] =
            write.bytes[i];
      }
      continue;
    }
    if (write.kind != VgmWriteKind::Rf5c164Register) continue;
    const std::uint8_t reg = write.reg;
    const std::uint8_t value = static_cast<std::uint8_t>(write.value & 0xFFu);
    if (reg == 0x07) {
      if ((value & 0x40u) != 0) currentChannel = value & 7u;
      else ramBankBase = static_cast<std::uint32_t>(value & 0x0Fu) << 12;
      const bool wasMaster = masterEnabled;
      masterEnabled = (value & 0x80u) != 0;
      if (wasMaster != masterEnabled) {
        for (int c = 0; c < 8; ++c) syncAudible(c, write.sample);
      }
      continue;
    }
    if (reg == 0x08) {
      const std::uint8_t writable = static_cast<std::uint8_t>(value ^ 0xFFu);
      for (int c = 0; c < 8; ++c) {
        const bool oldEnabled = enabled[static_cast<std::size_t>(c)];
        enabled[static_cast<std::size_t>(c)] = (writable & (1u << c)) != 0;
        if (oldEnabled != enabled[static_cast<std::size_t>(c)]) syncAudible(c, write.sample);
      }
      continue;
    }
    const int c = currentChannel;
    if (c < 0 || c >= 8) continue;
    switch (reg) {
      case 0x00:
        volume[static_cast<std::size_t>(c)] = value;
        applyGain(c, write.sample);
        break;
      case 0x01:
        pan[static_cast<std::size_t>(c)] = value;
        applyGain(c, write.sample);
        break;
      case 0x02:
        step[static_cast<std::size_t>(c)] = static_cast<std::uint16_t>((step[static_cast<std::size_t>(c)] & 0xFF00u) | value);
        break;
      case 0x03:
        step[static_cast<std::size_t>(c)] = static_cast<std::uint16_t>((step[static_cast<std::size_t>(c)] & 0x00FFu) | (value << 8));
        break;
      case 0x04:
        loop[static_cast<std::size_t>(c)] = static_cast<std::uint16_t>((loop[static_cast<std::size_t>(c)] & 0xFF00u) | value);
        break;
      case 0x05:
        loop[static_cast<std::size_t>(c)] = static_cast<std::uint16_t>((loop[static_cast<std::size_t>(c)] & 0x00FFu) | (value << 8));
        break;
      case 0x06:
        startAddress[static_cast<std::size_t>(c)] = static_cast<std::uint16_t>(value << 8);
        // A driver often enables a channel first and only loads its sample RAM
        // later; the start-address write after that load is its trigger.
        syncAudible(c, write.sample);
        break;
      default:
        break;
    }
  }
  const std::uint64_t end = endSample(file);
  for (int c = 0; c < 8; ++c) closeChannel(c, end);
}

void capturePwm(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  if (!options.includePwm || !file.header.hasPwm() || file.banks[3].size() < 64) return;
  const auto& bank = file.banks[3];
  const std::size_t frames = bank.size() / 4;
  if (frames < 16) return;
  const double totalSeconds = static_cast<double>(file.header.totalSamples) / 44100.0;
  double rate = totalSeconds > 0.0 ? static_cast<double>(frames) / totalSeconds : 22050.0;
  if (!(rate >= 4000.0 && rate <= 96000.0)) rate = 22050.0;
  // The PWM data block holds 2-byte DAC-stream commands: 12-bit unsigned PWM
  // duty values with the high byte's top nibble ignored.  VGMPlay centres them
  // on (cycle/2 + 1) from the cycle register (PWM command port 1, written by
  // 0xB2) and scales around that midpoint.  The importer previously treated
  // the whole 16-bit word as a signed sample, which left the drums at a small
  // positive DC level (~1..1022) instead of a centred waveform.
  std::vector<std::pair<std::uint64_t, int>> cycleChanges;
  for (const VgmWrite& write : file.writes) {
    if (write.kind == VgmWriteKind::PwmRegister && write.port == 1 && write.value > 0) {
      cycleChanges.emplace_back(write.sample, static_cast<int>(write.value & 0x0FFFu));
    }
  }
  std::sort(cycleChanges.begin(), cycleChanges.end());
  std::size_t cycleIndex = 0;
  int cycle = cycleChanges.empty() ? 1024 : cycleChanges.front().second;
  std::vector<std::int16_t> left;
  std::vector<std::int16_t> right;
  left.reserve(frames);
  right.reserve(frames);
  const std::uint64_t totalSamples = file.header.totalSamples != 0 ? file.header.totalSamples
                                                                    : static_cast<std::uint64_t>(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    const std::uint64_t atSample = static_cast<std::uint64_t>(
        static_cast<long double>(i) * static_cast<long double>(totalSamples) /
        static_cast<long double>(frames));
    while (cycleIndex + 1 < cycleChanges.size() && cycleChanges[cycleIndex + 1].first <= atSample) {
      ++cycleIndex;
      cycle = cycleChanges[cycleIndex].second;
    }
    const double offset = static_cast<double>((cycle >> 1) + 1);
    // Keep the reconstructed PWM drums at a normal mix level: a full-scale
    // 12-bit swing here would drive the sum into the output clamp constantly
    // alongside FM+PSG.  One quarter of full scale leaves headroom.
    const double scale = 32767.0 / (std::max(1.0, offset) * 4.0);
    const std::uint8_t* p = bank.data() + i * 4;
    const int leftRaw = static_cast<int>(p[0]) | ((static_cast<int>(p[1]) & 0x0F) << 8);
    const int rightRaw = static_cast<int>(p[2]) | ((static_cast<int>(p[3]) & 0x0F) << 8);
    left.push_back(static_cast<std::int16_t>(std::clamp<long>(
        std::lround((static_cast<double>(leftRaw) - offset) * scale), -32768, 32767)));
    right.push_back(static_cast<std::int16_t>(std::clamp<long>(
        std::lround((static_cast<double>(rightRaw) - offset) * scale), -32768, 32767)));
  }
  const int leftTrack = builder.ensureTrack(config::GenesisVoiceKind::Pwm, 0, "32X PWM L");
  const int rightTrack = builder.ensureTrack(config::GenesisVoiceKind::Pwm, 1, "32X PWM R");
  builder.addPan(leftTrack, 0, -1.0);
  builder.addPan(rightTrack, 0, 1.0);
  const int leftRow = builder.addSampleRow(config::GenesisVoiceKind::Pwm, std::move(left),
                                           static_cast<std::uint32_t>(std::lround(rate)), 69, 0, 0, false, 0,
                                           "32X PWM L");
  const int rightRow = builder.addSampleRow(config::GenesisVoiceKind::Pwm, std::move(right),
                                            static_cast<std::uint32_t>(std::lround(rate)), 69, 0, 0, false, 1,
                                            "32X PWM R");
  const int duration = std::max(1, static_cast<int>(std::llround(frames / rate * kTicksPerSecond)));
  builder.addNote(leftTrack, 0, duration, leftRow, 69.0);
  builder.addNote(rightTrack, 0, duration, rightRow, 69.0);
}

std::uint64_t endSample(const VgmFile& file) noexcept {
  return file.header.totalSamples != 0 ? file.header.totalSamples : 1;
}

}  // namespace

base::Result<driver::ImportedSong> Builder::finish(const VgmFile& file,
                                                   const GenesisImportOptions& options,
                                                   const std::string& sourceFamily,
                                                   GenesisImportReport* reportOut) {
  (void)options;
  // Drop empty tracks: an all-quiet FM channel is not a song part.
  std::vector<int> oldToNewTrack(tracks.size(), -1);
  {
    int kept = 0;
    for (std::size_t i = 0; i < tracks.size(); ++i) {
      if (!tracks[i].notes.empty()) oldToNewTrack[i] = kept++;
    }
  }
  tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                              [](const DirtyTrack& t) { return t.notes.empty(); }),
               tracks.end());
  if (tracks.empty()) {
    return {.value = {},
            .error = {base::Code::NoSequence,
                      "the VGM has no playable YM2612 FM or SN76489 PSG notes"}};
  }
  std::int32_t maxTick = 0;
  for (const DirtyTrack& t : tracks) {
    for (const DirtyNote& note : t.notes) maxTick = std::max(maxTick, note.tick + note.duration);
  }
  totalTick = std::max(totalTick, maxTick);
  const std::int32_t maxAllowed = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(options.maxSeconds * kTicksPerSecond)));
  if (options.maxSeconds > 0.0) {
    totalTick = std::min(totalTick, maxAllowed);
    if (loopStartTick >= totalTick) loopAvailable = false;
    if (loopAvailable) loopEndTick = std::min(loopEndTick, totalTick);
  }

  codec::akao::Sequence sequence;
  sequence.driver = codec::akao::SourceDriver::Akao;
  sequence.ppqn = 48;
  sequence.id = 0x4D44;  // "MD" as a harmless display id
  // The imported model has no source byte image: `length` is the AKAO byte length (0x10 + size), not the
  // song's tick duration. Leaving it 0 marks the model image-less so an export lays it out with
  // `layoutImageLessSequence` before encoding (the old tick-count value made PSF export skip the layout
  // and fail with "size field (0) implies a length of 16, but the sequence records 21958").

  struct Item {
    std::int32_t tick = 0;
    int order = 0;
    std::size_t sequenceOrder = 0;
    codec::akao::Event event;
  };
  std::size_t seqOrder = 0;
  for (std::size_t trackIndexValue = 0; trackIndexValue < tracks.size(); ++trackIndexValue) {
    DirtyTrack& source = tracks[trackIndexValue];
    std::sort(source.notes.begin(), source.notes.end(),
              [](const DirtyNote& a, const DirtyNote& b) { return a.tick < b.tick; });
    std::sort(source.controls.begin(), source.controls.end(),
              [](const DirtyControl& a, const DirtyControl& b) { return a.tick < b.tick; });
    std::stable_sort(source.vibratos.begin(), source.vibratos.end(),
                     [](const DirtyVibrato& a, const DirtyVibrato& b) { return a.tick < b.tick; });
    std::vector<Item> items;
    auto push = [&](std::int32_t tick, int order, codec::akao::Event event) {
      Item item;
      item.tick = tick;
      item.order = order;
      item.sequenceOrder = seqOrder++;
      item.event = event;
      items.push_back(std::move(item));
    };
    int previousProgram = -1;
    for (const DirtyNote& note : source.notes) {
      if (note.tick >= totalTick) continue;
      const std::int32_t duration = std::clamp(note.duration, 1, totalTick - note.tick);
      const int key = std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
      if (note.slurred) {
        codec::akao::Event on;
        on.tick = note.tick;
        on.opcode = 0xCC;
        on.category = codec::akao::Category::Control;
        on.mnemonic = "SlurOn";
        push(note.tick, 0, on);
      }
      if (note.program != previousProgram) {
        codec::akao::Event pc;
        pc.tick = note.tick;
        pc.opcode = 0xA1;
        pc.category = codec::akao::Category::Control;
        pc.mnemonic = "ProgramChange";
        pc.operandBytes = 1;
        pc.raw = {static_cast<std::uint8_t>(note.program & 0xFF), 0, 0};
        pc.operand = note.program;
        pc.raw[0] = static_cast<std::uint8_t>(note.program);
        push(note.tick, 1, pc);
        previousProgram = note.program;
      }
      codec::akao::Event ev;
      ev.tick = note.tick;
      ev.opcode = 0x80;
      ev.category = codec::akao::Category::Note;
      ev.mnemonic = "Note";
      ev.key = key;
      ev.duration = duration;
      ev.deltaTime = duration;
      push(note.tick, 2, ev);
      if (note.slurred) {
        codec::akao::Event off;
        off.tick = note.tick + duration;
        off.opcode = 0xCD;
        off.category = codec::akao::Category::Control;
        off.mnemonic = "SlurOff";
        push(off.tick, 0, off);
      }
    }
    for (const DirtyControl& control : source.controls) {
      if (control.tick >= totalTick) continue;
      codec::akao::Event ev;
      ev.tick = control.tick;
      ev.category = codec::akao::Category::Control;
      ev.operandBytes = 1;
      if (control.pan) {
        ev.opcode = 0xAA;
        ev.mnemonic = "Pan";
        const int raw = std::clamp(static_cast<int>(std::lround((control.value + 1.0) * 63.5)), 0, 127);
        ev.raw = {static_cast<std::uint8_t>(raw), 0, 0};
        ev.operand = raw;
      } else {
        ev.opcode = 0xA3;
        ev.mnemonic = "Volume";
        const int raw = std::clamp(static_cast<int>(std::lround(control.value * 127.0)), 0, 127);
        ev.raw = {static_cast<std::uint8_t>(raw), 0, 0};
        ev.operand = raw;
      }
      push(control.tick, 0, ev);
    }
    for (const DirtyVibrato& vibrato : source.vibratos) {
      if (vibrato.tick >= totalTick) continue;
      codec::akao::Event ev;
      ev.tick = vibrato.tick;
      ev.category = codec::akao::Category::Control;
      if (vibrato.kind == DirtyVibrato::Kind::Arm) {
        ev.opcode = 0xB4;
        ev.mnemonic = "Vibrato";
        ev.operandBytes = 3;
        ev.raw = {static_cast<std::uint8_t>(vibrato.delayTicks & 0xFF),
                  static_cast<std::uint8_t>(vibrato.rateCode & 0xFF),
                  static_cast<std::uint8_t>(vibrato.shape & 0xFF)};
      } else if (vibrato.kind == DirtyVibrato::Kind::Depth) {
        ev.opcode = 0xB5;
        ev.mnemonic = "VibratoDepth";
        ev.operandBytes = 1;
        ev.raw = {static_cast<std::uint8_t>(vibrato.depthCents & 0xFF), 0, 0};
      } else {
        ev.opcode = 0xB6;
        ev.mnemonic = "VibratoOff";
        ev.operandBytes = 0;
      }
      push(vibrato.tick, 0, ev);
    }
    if (trackIndexValue == 0) {
      // Genesis SMPS / SMPS-PCM sequences have no meter command.  State the
      // driver's default 4/4 explicitly so the notation ruler, Tempo/meter
      // tab and the AKAO initial-state block all carry a meter (the same
      // convention the GC/N64/SFC importers use).
      codec::akao::Event meter;
      meter.tick = 0;
      meter.opcode = 0xFD;
      meter.category = codec::akao::Category::Meter;
      meter.mnemonic = "TimeSignature";
      meter.operandBytes = 2;
      meter.raw = {48, 4, 0};
      meter.operand = 48 | (4 << 8);
      push(0, -4, meter);
      codec::akao::Event measure;
      measure.tick = 0;
      measure.opcode = 0xFE;
      measure.category = codec::akao::Category::Meter;
      measure.mnemonic = "Measure";
      measure.operandBytes = 2;
      measure.raw = {1, 0, 0};
      measure.operand = 1;
      push(0, -3, measure);
      codec::akao::Event tempo;
      tempo.tick = 0;
      tempo.opcode = 0xE8;
      tempo.category = codec::akao::Category::Tempo;
      tempo.mnemonic = "Tempo";
      tempo.operandBytes = 2;
      tempo.raw = {static_cast<std::uint8_t>(kTempoPeriod & 0xFF),
                   static_cast<std::uint8_t>((kTempoPeriod >> 8) & 0xFF), 0};
      tempo.operand = kTempoPeriod;
      push(0, -2, tempo);
      if (loopAvailable && loopEndTick > loopStartTick) {
        codec::akao::Event start;
        start.tick = std::clamp(loopStartTick, 0, std::max(0, totalTick - 1));
        start.opcode = 0xC8;
        start.category = codec::akao::Category::Loop;
        start.mnemonic = "LoopStart";
        push(start.tick, -1, start);
        codec::akao::Event close = start;
        close.tick = std::clamp(loopEndTick, start.tick + 1, totalTick);
        close.opcode = 0xCA;
        close.mnemonic = "LoopAgain";
        push(close.tick, -1, close);
      }
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      if (a.order != b.order) return a.order < b.order;
      return a.sequenceOrder < b.sequenceOrder;
    });
    codec::akao::Track track;
    track.voiceKind = source.percussion ? codec::akao::VoiceKind::Percussion
                                        : codec::akao::VoiceKind::Melodic;
    track.endTick = totalTick;
    for (Item& item : items) track.events.push_back(std::move(item.event));
    if (track.events.empty() || track.events.back().tick < track.endTick) {
      codec::akao::Event end;
      end.tick = track.endTick;
      end.opcode = 0xCE;
      end.category = codec::akao::Category::End;
      end.mnemonic = "End";
      track.events.push_back(end);
    }
    sequence.tracks.push_back(std::move(track));
  }
  if (sequence.tracks.empty() || sequence.tracks[0].events.empty()) {
    return {.value = {},
            .error = {base::Code::NoSequence, "the VGM has no events after the time clamp"}};
  }
  sequence.noteCount = 0;
  for (const codec::akao::Track& track : sequence.tracks) {
    for (const codec::akao::Event& event : track.events) {
      if (event.category == codec::akao::Category::Note) ++sequence.noteCount;
    }
  }

  play::AkaoBank bank;
  bank.programMap.resize(rows.size());
  bank.articulationNames.resize(rows.size());
  bank.articulationSources.resize(rows.size());
  bank.genesisPatches.resize(rows.size());
  bank.sourcePcm.resize(rows.size());
  config::InstrumentModel model;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    DirtyRow& row = rows[i];
    const std::uint32_t sampleRate = row.pcm.empty() ? 44100u : row.sampleRate;
    play::AkaoArticulation articulation;
    articulation.unityKey = row.rootKey;
    articulation.storedRateHz = sampleRate;
    articulation.sourceDirSlot = 0xFFFF;
    bank.articulations.push_back(articulation);
    bank.articulationNames[i] = row.name;
    bank.articulationSources[i] = sourceFamily + " VGM";
    bank.genesisPatches[i] = row.genesis;
    bank.programMap[i] = static_cast<std::int32_t>(i);
    if (!row.pcm.empty()) {
      play::AkaoBank::SourcePcm pcm;
      pcm.pcm = row.pcm;
      pcm.loopStart = row.loopStart;
      pcm.loopEnd = row.loopEnd == 0 ? static_cast<std::uint32_t>(row.pcm.size()) : row.loopEnd;
      pcm.looped = row.looped;
      pcm.sampleRate = row.sampleRate;
      pcm.rootKey = row.rootKey;
      bank.sourcePcm[i] = std::move(pcm);
    }

    config::Sample sample;
    sample.id = static_cast<int>(i);
    sample.name = row.name;
    sample.source = sourceFamily + " VGM";
    sample.unityKey = row.rootKey;
    model.samples.push_back(sample);
    config::Instrument instrument;
    instrument.program = static_cast<int>(i);
    instrument.name = row.name;
    instrument.source = sourceFamily + " VGM";
    instrument.kind = row.drum ? config::InstrumentKind::Drum : config::InstrumentKind::Melodic;
    instrument.samples.push_back(static_cast<int>(i));
    instrument.hasFm = row.genesis.hasFm;
    instrument.fmPatch = row.genesis.fm;
    model.instruments.push_back(std::move(instrument));
  }
  for (codec::akao::SourcePitchSlide& slide : pitchSlides) {
    if (slide.track >= oldToNewTrack.size()) continue;
    const int mapped = oldToNewTrack[slide.track];
    if (mapped < 0) continue;
    slide.track = static_cast<std::uint8_t>(mapped);
    sequence.sourcePitchSlides.push_back(slide);
  }

  driver::ImportedSong song;
  song.sequence = std::move(sequence);
  song.bank = std::move(bank);
  song.bankLabel = "Genesis " + sourceFamily + " voice bank";
  song.sourceDriverId = sourceFamily;
  song.versionText = "VGM 1." + std::to_string(file.header.version & 0xFFu);
  song.instrumentModel = std::move(model);
  song.report.clear();
  for (const std::string& line : file.diagnostics) song.report.push_back(line);
  song.report.push_back("genesis: imported " + std::to_string(sequence.tracks.size()) +
                        " track(s) as " + sourceFamily);
  if (reportOut != nullptr) {
    reportOut->fmTracks = 0;
    reportOut->fmPatches = 0;
    reportOut->psgTracks = 0;
    reportOut->dacClips = 0;
    reportOut->rf5c164Tracks = 0;
    reportOut->rf5c164Clips = 0;
    reportOut->pwmTracks = 0;
    reportOut->notes = 0;
    reportOut->loopStartTick = loopStartTick;
    reportOut->loopEndTick = loopEndTick;
    reportOut->looped = loopAvailable;
    reportOut->sourceFamily = sourceFamily;
    for (const DirtyTrack& track : tracks) {
      reportOut->notes += static_cast<int>(track.notes.size());
      if (track.kind == config::GenesisVoiceKind::Fm) ++reportOut->fmTracks;
      else if (track.kind == config::GenesisVoiceKind::PsgTone ||
               track.kind == config::GenesisVoiceKind::PsgNoise) ++reportOut->psgTracks;
      else if (track.kind == config::GenesisVoiceKind::Pwm) ++reportOut->pwmTracks;
      else if (track.kind == config::GenesisVoiceKind::Rf5c164) ++reportOut->rf5c164Tracks;
      else if (track.kind == config::GenesisVoiceKind::Dac) ++reportOut->dacClips;
    }
    for (const DirtyRow& row : rows) {
      if (row.genesis.kind == config::GenesisVoiceKind::Fm) ++reportOut->fmPatches;
      if (row.genesis.kind == config::GenesisVoiceKind::Rf5c164) ++reportOut->rf5c164Clips;
    }
  }
  return {.value = std::move(song), .error = {}};
}

base::Result<driver::ImportedSong> importGenesisVgmFile(
    const VgmFile& file, const GenesisImportOptions& options, GenesisImportReport* report) {
  Builder builder;
  const std::uint64_t end = endSample(file);
  builder.totalTick = builder.tickAt(end);
  if (file.header.loopOffset != 0 && file.header.loopSamples > 0 && file.header.totalSamples > 0) {
    const std::uint64_t loopEnd = std::min<std::uint64_t>(file.header.totalSamples, end);
    const std::uint64_t loopStart =
        loopEnd > file.header.loopSamples ? loopEnd - file.header.loopSamples : 0;
    builder.loopStartTick = builder.tickAt(loopStart);
    builder.loopEndTick = builder.tickAt(loopEnd);
    builder.loopAvailable = builder.loopEndTick > builder.loopStartTick;
  }
  captureFm(file, options, builder);
  capturePsg(file, options, builder);
  captureDac(file, options, builder);
  captureRf5c164(file, options, builder);
  capturePwm(file, options, builder);
  std::string sourceFamily = "genesis";
  if (file.header.hasPwm() || !file.banks[3].empty()) sourceFamily = "genesis32x";
  if (file.header.hasRf5c164() || !file.banks[2].empty()) sourceFamily = "segacd";
  return builder.finish(file, options, sourceFamily, report);
}

base::Result<driver::ImportedSong> importGenesisVgm(
    std::span<const std::uint8_t> bytes, const GenesisImportOptions& options,
    GenesisImportReport* report) {
  std::string error;
  auto parsed = parseVgm(bytes, &error);
  if (!parsed.has_value()) {
    return {.value = {}, .error = {base::Code::CorruptHeader, "VGM: " + error}};
  }
  return importGenesisVgmFile(*parsed, options, report);
}

base::Result<driver::ImportedSong> importGenesisPerformance(
    const VgmFile* baseFile, const GenesisImportOptions& options,
    config::GenesisVoiceKind sampledKind, std::vector<GenesisPerformanceSample> samples,
    std::vector<GenesisPerformanceNote> notes, std::vector<GenesisPerformanceControl> controls,
    GenesisImportReport* report) {
  Builder builder;
  VgmFile empty;
  const VgmFile& base = baseFile != nullptr ? *baseFile : empty;
  if (baseFile != nullptr) {
    builder.totalTick = builder.tickAt(endSample(*baseFile));
    if (base.header.loopOffset != 0 && base.header.loopSamples > 0 && base.header.totalSamples > 0) {
      const std::uint64_t loopEnd = std::min<std::uint64_t>(base.header.totalSamples, endSample(*baseFile));
      const std::uint64_t loopStart =
          loopEnd > base.header.loopSamples ? loopEnd - base.header.loopSamples : 0;
      builder.loopStartTick = builder.tickAt(loopStart);
      builder.loopEndTick = builder.tickAt(loopEnd);
      builder.loopAvailable = builder.loopEndTick > builder.loopStartTick;
    }
    captureFm(base, options, builder);
    capturePsg(base, options, builder);
    captureDac(base, options, builder);
    captureRf5c164(base, options, builder);
    capturePwm(base, options, builder);
  }
  const int programBase = static_cast<int>(builder.rows.size());
  for (const GenesisPerformanceSample& sample : samples) {
    builder.addSampleRow(sampledKind, sample.pcm, sample.sampleRate, sample.rootKey,
                         sample.loopStart, sample.loopEnd, sample.looping, 0,
                         sample.name, sample.drum);
  }
  const char* kindName = sampledKind == config::GenesisVoiceKind::Dac
                             ? "DAC"
                             : sampledKind == config::GenesisVoiceKind::Pwm ? "32X PWM" : "RF5C164";
  for (int channel = 0; channel < 16; ++channel) {
    builder.ensureTrack(sampledKind, channel, std::string(kindName) + " " + std::to_string(channel + 1),
                        sampledKind == config::GenesisVoiceKind::Dac);
  }
  for (const GenesisPerformanceControl& control : controls) {
    if (control.channel < 0 || control.channel >= 16) continue;
    const int track = builder.trackFor(sampledKind, control.channel);
    if (control.pan) builder.addPan(track, builder.tickAt(control.sample), control.value);
    else builder.addVolume(track, builder.tickAt(control.sample), control.value);
  }
  std::uint64_t endSample = 0;
  for (GenesisPerformanceNote& note : notes) {
    if (note.channel < 0 || note.channel >= 16) continue;
    endSample = std::max(endSample, note.endSample);
    const int track =
        builder.ensureTrack(sampledKind, note.channel,
                            std::string(kindName) + " " + std::to_string(note.channel + 1),
                            sampledKind == config::GenesisVoiceKind::Dac);
    const std::int32_t start = builder.tickAt(note.startSample);
    const std::int32_t end = std::max(start + 1, builder.tickAt(note.endSample));
    builder.addNote(track, start, end - start, programBase + note.program, note.pitch);
  }
  builder.totalTick = std::max(builder.totalTick, builder.tickAt(endSample));
  VgmFile file;
  file.header.version = 0x171;
  std::string sourceFamily = "genesis";
  if (sampledKind == config::GenesisVoiceKind::Rf5c164 || base.header.hasRf5c164()) {
    sourceFamily = "segacd";
  } else if (sampledKind == config::GenesisVoiceKind::Pwm || base.header.hasPwm()) {
    sourceFamily = "genesis32x";
  }
  auto imported = builder.finish(file, options, sourceFamily, report);
  if (imported.ok()) {
    imported.value.versionText = "Genesis original driver";
  }
  return imported;
}

}  // namespace akseq::codec::genesis
