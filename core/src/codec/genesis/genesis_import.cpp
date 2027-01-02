#include "akseq/codec/genesis/genesis_import.h"

#include "akseq/chip/ym2612_eg.h"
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

constexpr double kPi = 3.14159265358979323846;
constexpr double kSampleRate = 44100.0;
constexpr double kFreqV1 = 0x43D1;
constexpr double kClockPer8 = 33868800.0 / 8.0;
constexpr double kPeriodUnits = 48.0 * 65536.0 * (kFreqV1 / kClockPer8);
constexpr double kDefaultBpm = 120.0;
constexpr double kYmNativeRate = 7670453.0 / 144.0;
constexpr std::uint64_t kSlurStableSamples = 5880;  // 32/240 s = 133.3 ms

double lfoDelaySeconds(const GenesisSoftwareLfo& event) noexcept {
  if (event.delaySeconds > 0.0) return event.delaySeconds;
  return static_cast<double>(std::max(0, event.delayTicks)) / 240.0;
}

double estimateGenesisBpm(std::vector<double> onsetSeconds) {
  if (onsetSeconds.size() < 8) return kDefaultBpm;
  std::sort(onsetSeconds.begin(), onsetSeconds.end());
  std::vector<double> u;
  u.reserve(onsetSeconds.size());
  for (const double t : onsetSeconds) {
    if (!std::isfinite(t) || t < 0.0) continue;
    if (u.empty() || t - u.back() > 0.015) u.push_back(t);
  }
  if (u.size() < 8 || (u.back() - u.front()) < 1.0) return kDefaultBpm;
  const double n = static_cast<double>(u.size());
  auto scoreAt = [&](double bpm, double& strengthOut) {
    const double beat = 60.0 / bpm;
    double c1 = 0.0, s1 = 0.0;
    double c2 = 0.0, s2 = 0.0;
    double c4 = 0.0, s4 = 0.0;
    for (const double t : u) {
      const double a = 2.0 * kPi * t / beat;
      c1 += std::cos(a);
      s1 += std::sin(a);
      c2 += std::cos(2.0 * a);
      s2 += std::sin(2.0 * a);
      c4 += std::cos(4.0 * a);
      s4 += std::sin(4.0 * a);
    }
    const double r1 = std::hypot(c1, s1) / n;
    const double r2 = std::hypot(c2, s2) / n;
    const double r4 = std::hypot(c4, s4) / n;
    // Steady 16th-note techno/house grooves cancel on r1/r2 while locking near 1.0 on r4.
    strengthOut = r1 + r2 + r4;
    const double d = (bpm - 125.0) / 60.0;
    const double prior = 1.0 - 0.08 * d * d;
    return (0.45 * r1 + 0.35 * r2 + 0.20 * r4) * prior;
  };
  double bestBpm = kDefaultBpm;
  double bestScore = -1.0;
  double bestStrength = 0.0;
  for (int bpmX2 = 150; bpmX2 <= 390; ++bpmX2) {
    const double bpm = static_cast<double>(bpmX2) * 0.5;
    double strength = 0.0;
    const double score = scoreAt(bpm, strength);
    if (score > bestScore) {
      bestScore = score;
      bestBpm = bpm;
      bestStrength = strength;
    }
  }
  const double center = bestBpm;
  const double lo = std::max(75.0, center - 1.0);
  const double hi = std::min(195.0, center + 1.0);
  for (double bpm = lo; bpm <= hi + 1.0e-6; bpm += 0.05) {
    double strength = 0.0;
    const double score = scoreAt(bpm, strength);
    if (score > bestScore) {
      bestScore = score;
      bestBpm = bpm;
      bestStrength = strength;
    }
  }
  if (bestStrength < 0.25) return kDefaultBpm;
  return std::round(bestBpm * 10.0) / 10.0;
}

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
  std::uint64_t startSample = 0;
  std::uint64_t endSample = 1;
  int program = 0;
  double pitch = 69.0;
  // The note retunes the previous note on this track without a new attack
  // (SMPS `smpsNoAttack` / a sustained VGM pitch write). HubNote and the Player
  // call this `slurred`; the model spells it with 0xCC/0xCD events.
  bool slurred = false;
};

struct DirtyControl {
  std::uint64_t sample = 0;
  bool pan = false;
  double value = 0.0;  // gain 0..1 for volume, -1..1 for pan
};

struct DirtyVibrato {
  enum class Kind : std::uint8_t { Arm, Depth, Off };
  std::uint64_t sample = 0;
  Kind kind = Kind::Off;
  double delaySeconds = 0.0;
  int rateCode = 1;
  int shape = 9;
  int depthCents = 0;
};

struct DirtyAdsrRelease {
  std::uint64_t sample = 0;
  std::uint8_t shift = 4;
  bool reset = false;
};

std::uint8_t matchPsxExpReleaseShiftLocal(double fullScaleReleaseSeconds) noexcept {
  // Exact 44.1 kHz PSX SPU exponential release seconds (shift 0..31, step=-8).
  static constexpr std::array<double, 32> kPsxExpRelSec = {
      0.000340, 0.000771, 0.001519, 0.002902, 0.005374, 0.009819, 0.017710, 0.031497,
      0.055034, 0.094195, 0.156984, 0.252426, 0.504853, 1.009705, 2.019410, 4.038821,
      8.077642, 16.155283, 32.310567, 64.621134, 120.000726, 120.000726, 120.000726, 120.000726,
      120.000726, 120.000726, 120.372245, 120.372245, 121.858322, 124.830476, 130.774785, 142.663401,
  };
  if (!(fullScaleReleaseSeconds > 0.001)) return 0u;
  if (fullScaleReleaseSeconds >= 30.0) return 31u;
  int bestShift = 4;
  double bestErr = std::numeric_limits<double>::infinity();
  for (int s = 0; s < 32; ++s) {
    const double err = std::abs(std::log(kPsxExpRelSec[static_cast<std::size_t>(s)] / fullScaleReleaseSeconds));
    if (err < bestErr) {
      bestErr = err;
      bestShift = s;
    }
  }
  return static_cast<std::uint8_t>(bestShift);
}

struct DirtyPitchSlide {
  std::uint64_t sample = 0;
  std::uint64_t noteStartSample = 0;
  std::uint64_t noteEndSample = 1;
  double endPitch = 69.0;
  int track = 0;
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
  std::vector<DirtyAdsrRelease> adsrReleases;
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
  std::uint64_t totalSamples = 0;
  std::uint64_t loopStartSample = 0;
  std::uint64_t loopEndSample = 0;
  bool loopAvailable = false;
  std::vector<DirtyRow> rows;
  std::vector<DirtyTrack> tracks;
  std::vector<DirtyPitchSlide> pitchSlides;
  std::map<std::pair<int, int>, int> trackIndex;  // (kind, source channel)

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

  void addNote(int track, std::uint64_t startSample, std::uint64_t endSample, int program,
               double pitch, bool slurred = false) {
    if (track < 0) return;
    DirtyNote note;
    note.startSample = startSample;
    note.endSample = std::max(startSample + 1, endSample);
    note.program = program;
    note.pitch = pitch;
    note.slurred = slurred;
    tracks[static_cast<std::size_t>(track)].notes.push_back(note);
  }

  void addPitchSlide(int track, std::uint64_t sample, std::uint64_t noteStartSample,
                     std::uint64_t noteEndSample, double endPitch) {
    if (track < 0 || !std::isfinite(endPitch)) return;
    if (!pitchSlides.empty() && pitchSlides.back().track == track &&
        pitchSlides.back().sample == sample) {
      pitchSlides.back().endPitch = endPitch;
      return;
    }
    DirtyPitchSlide slide;
    slide.sample = sample;
    slide.noteStartSample = noteStartSample;
    slide.noteEndSample = std::max(noteStartSample + 1, noteEndSample);
    slide.endPitch = endPitch;
    slide.track = track;
    pitchSlides.push_back(slide);
  }

  void addVolume(int track, std::uint64_t sample, double gain) {
    if (track < 0) return;
    gain = std::clamp(gain, 0.0, 1.0);
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.volumeSeen || std::abs(t.currentVolume - gain) > 1.0e-4) {
      t.currentVolume = gain;
      t.volumeSeen = true;
      t.controls.push_back({sample, false, gain});
    }
  }

  void addPan(int track, std::uint64_t sample, double pan) {
    if (track < 0) return;
    pan = std::clamp(pan, -1.0, 1.0);
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.panSeen || std::abs(t.currentPan - pan) > 1.0e-4) {
      t.currentPan = pan;
      t.panSeen = true;
      t.controls.push_back({sample, true, pan});
    }
  }

  void addVibratoArm(int track, std::uint64_t sample, double delaySeconds, double rateHz,
                     int shape) {
    if (track < 0) return;
    const play::LfoForm* form = play::lfoForm(static_cast<unsigned>(shape));
    const double loopLength =
        form != nullptr && form->count > 3 ? static_cast<double>(form->count - 3 - form->loopStart) : 16.0;
    const double safeRate = rateHz > 1.0e-6 ? rateHz : 1.0e-6;
    const int code = std::clamp(static_cast<int>(std::lround(243.75 / (safeRate * loopLength))), 1, 255);
    DirtyVibrato vibrato;
    vibrato.sample = sample;
    vibrato.kind = DirtyVibrato::Kind::Arm;
    vibrato.delaySeconds = std::max(0.0, delaySeconds);
    vibrato.rateCode = code;
    vibrato.shape = shape;
    tracks[static_cast<std::size_t>(track)].vibratos.push_back(vibrato);
  }

  void addVibratoDepth(int track, std::uint64_t sample, double depthCents) {
    if (track < 0) return;
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    const int depth = std::clamp(static_cast<int>(std::lround(depthCents)), 0, 127);
    if (!t.vibratos.empty() && t.vibratos.back().sample == sample) {
      if (t.vibratos.back().kind == DirtyVibrato::Kind::Depth) {
        t.vibratos.back().depthCents = depth;
        return;
      }
      if (t.vibratos.back().kind == DirtyVibrato::Kind::Arm && t.vibratos.size() >= 2 &&
          t.vibratos[t.vibratos.size() - 2].sample == sample &&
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
    vibrato.sample = sample;
    vibrato.kind = DirtyVibrato::Kind::Depth;
    vibrato.depthCents = depth;
    t.vibratos.push_back(vibrato);
  }

  void addVibratoOff(int track, std::uint64_t sample) {
    if (track < 0) return;
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.vibratos.empty() && t.vibratos.back().kind == DirtyVibrato::Kind::Off &&
        t.vibratos.back().sample == sample) {
      return;
    }
    DirtyVibrato vibrato;
    vibrato.sample = sample;
    vibrato.kind = DirtyVibrato::Kind::Off;
    t.vibratos.push_back(vibrato);
  }

  void addAdsrRelease(int track, std::uint64_t sample, std::uint8_t psxShift) {
    if (track < 0) return;
    DirtyTrack& t = tracks[static_cast<std::size_t>(track)];
    if (!t.adsrReleases.empty() && !t.adsrReleases.back().reset &&
        t.adsrReleases.back().sample == sample && t.adsrReleases.back().shift == psxShift) {
      return;
    }
    t.adsrReleases.push_back({sample, psxShift, false});
  }

  void addAdsrReset(int track, std::uint64_t sample) {
    if (track < 0) return;
    tracks[static_cast<std::size_t>(track)].adsrReleases.push_back({sample, 0u, true});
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
// vibrato (e.g. Green Hill's lead late in the loop) writes a new F-number every ~67-100 ms and keeps
// moving; a `smpsNoAttack` retune lands on the target pitch and stays there. A sustained new pitch
// shorter than kSlurStableSamples (133.3 ms, ~8 NTSC frames) is treated as modulation, not as a new
// note. The initial pitch still sounds for its own short span before the accepted retune.
void emitSegmentedNote(Builder& builder, int track, std::uint64_t startSample,
                       std::uint64_t endSample, double startPitch, int program,
                       const std::vector<std::pair<std::uint64_t, double>>& pitchChanges,
                       bool keepFastChanges = false, bool pitchChangesAsSlides = false) {
  if (track < 0) return;
  const std::uint64_t safeEnd = std::max(startSample + 1, endSample);
  if (pitchChangesAsSlides) {
    double pitch = startPitch;
    for (const auto& entry : pitchChanges) {
      if (!std::isfinite(entry.second) || !(entry.second > 0.0)) continue;
      if (entry.first <= startSample) {
        pitch = entry.second;
        continue;
      }
      if (entry.first >= safeEnd) continue;
      builder.addPitchSlide(track, entry.first, startSample, safeEnd, entry.second);
    }
    builder.addNote(track, startSample, safeEnd, program, pitch, false);
    return;
  }
  struct Change {
    std::uint64_t sample = 0;
    double pitch = 0.0;
  };
  std::vector<Change> changes;
  double firstPitch = startPitch;
  for (const auto& entry : pitchChanges) {
    const double pitch = entry.second;
    if (!std::isfinite(pitch) || !(pitch > 0.0)) continue;
    if (entry.first <= startSample) {
      firstPitch = pitch;
      continue;
    }
    if (entry.first >= safeEnd) continue;
    if (!changes.empty() && changes.back().sample == entry.first) {
      changes.back().pitch = pitch;
      continue;
    }
    const double previous = changes.empty() ? firstPitch : changes.back().pitch;
    if (std::abs(pitch - previous) * 100.0 < 1.0) continue;
    changes.push_back({entry.first, pitch});
  }
  struct Boundary {
    std::uint64_t sample = 0;
    double pitch = 0.0;
  };
  std::vector<Boundary> boundaries;
  const std::uint64_t minStableSamples = keepFastChanges ? 1ull : kSlurStableSamples;
  for (std::size_t i = 0; i < changes.size(); ++i) {
    const std::uint64_t nextSample = i + 1 < changes.size() ? changes[i + 1].sample : safeEnd;
    if (nextSample - changes[i].sample < minStableSamples) continue;
    if (!boundaries.empty() && changes[i].sample <= boundaries.back().sample) continue;
    boundaries.push_back({changes[i].sample, changes[i].pitch});
  }
  struct Segment {
    std::uint64_t start = 0;
    std::uint64_t end = 1;
    double pitch = 69.0;
    bool slurred = false;
  };
  std::vector<Segment> segments;
  std::uint64_t segmentStart = startSample;
  double segmentPitch = firstPitch;
  bool slurred = false;
  for (const Boundary& boundary : boundaries) {
    if (boundary.sample <= segmentStart) {
      segmentPitch = boundary.pitch;
      continue;
    }
    segments.push_back({segmentStart, boundary.sample, segmentPitch, slurred});
    segmentStart = boundary.sample;
    segmentPitch = boundary.pitch;
    slurred = true;
  }
  segments.push_back({segmentStart, std::max(segmentStart + 1, safeEnd), segmentPitch, slurred});
  for (const Segment& segment : segments) {
    builder.addNote(track, segment.start, segment.end, program, segment.pitch, segment.slurred);
  }
  // Fast pitch writes (MUCOM/SMPS modulation that does not hold for a full
  // slur) used to be discarded entirely.  Keep the existing note segmentation
  // for the slow retunes, but carry every rejected intermediate pitch value as
  // a slide inside the note that contained it.  The VGM capture has only the
  // register stream, so this is the only way its vibrato/bend trajectory can
  // reach the hub.
  for (const Change& change : changes) {
    if (change.sample <= startSample || change.sample >= safeEnd) continue;
    bool isBoundary = false;
    for (const Boundary& boundary : boundaries) {
      if (boundary.sample == change.sample) {
        isBoundary = true;
        break;
      }
    }
    if (isBoundary) continue;
    for (const Segment& segment : segments) {
      if (change.sample >= segment.start && change.sample < segment.end) {
        builder.addPitchSlide(track, change.sample, segment.start, segment.end, change.pitch);
        break;
      }
    }
  }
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
      patch.operators[i].totalLevel = absoluteTl[i];
      relativeTl[i] = absoluteTl[i];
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
  bool panMuted = false;
  bool patchChangedWhileActive = false;
  bool active = false;
  std::uint64_t startSample = 0;
  double pitch = 69.0;
  unsigned baseFnum = 0;
  unsigned baseBlock = 0;
  int program = -1;
  bool vibratoActiveOnNote = false;
  bool releaseOverridden = false;
  double vibratoHalfSwingSemitones = 0.0;
  double basePitchForVibrato = 69.0;
  std::vector<std::pair<std::uint64_t, double>> pitchChanges;
};

struct FmGlobal {
  bool lfoEnabled = false;
  unsigned lfoRate = 0;
};

struct SoftwareLfoState {
  bool active = false;
  bool armedOnTrack = false;
  double delaySeconds = 0.0;
  double rateHz = 0.0;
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
  auto applyNoteVibrato = [&](int c, std::uint64_t atSample, bool forceRearm) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    SoftwareLfoState& state = softwareLfos[static_cast<std::size_t>(c)];
    const int track = builder.ensureTrack(config::GenesisVoiceKind::Fm, c,
                                          "FM " + std::to_string(c + 1));
    const double cents = state.active
                             ? fnumSwingCents(channel.baseFnum, state.depthFnumPeakToPeak)
                             : 0.0;
    if (state.active && cents > 0.01 && cents <= 120.0) {
      if (!state.armedOnTrack || forceRearm) {
        builder.addVibratoArm(track, atSample, state.delaySeconds, state.rateHz, state.shape);
        state.armedOnTrack = true;
      }
      builder.addVibratoDepth(track, atSample, cents);
      channel.vibratoActiveOnNote = true;
      channel.vibratoHalfSwingSemitones = (cents * 0.5) / 100.0;
      channel.basePitchForVibrato = channel.pitch;
    } else {
      if (channel.vibratoActiveOnNote || state.armedOnTrack) {
        builder.addVibratoOff(track, atSample);
        state.armedOnTrack = false;
      }
      channel.vibratoActiveOnNote = false;
      channel.vibratoHalfSwingSemitones = 0.0;
    }
  };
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
    channel.patchChangedWhileActive = false;
    channel.vibratoActiveOnNote = false;
    channel.vibratoHalfSwingSemitones = 0.0;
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
    channel.patchChangedWhileActive = false;
    channel.vibratoActiveOnNote = false;
    channel.vibratoHalfSwingSemitones = 0.0;
    channel.basePitchForVibrato = pitch;
    channel.pitchChanges.clear();
    const int noteTrack = builder.ensureTrack(config::GenesisVoiceKind::Fm, c,
                                              "FM " + std::to_string(c + 1));
    builder.addVolume(noteTrack, atSample, channel.panMuted ? 0.0 : channel.carrierGain);
    builder.addPan(noteTrack, atSample, channel.pan);
    if (channel.releaseOverridden) {
      builder.addAdsrReset(noteTrack, atSample);
      channel.releaseOverridden = false;
    }
    if (softwareLfos[static_cast<std::size_t>(c)].active ||
        softwareLfos[static_cast<std::size_t>(c)].armedOnTrack) {
      applyNoteVibrato(c, atSample, false);
    }
  };
  auto notePitchWrite = [&](int c, std::uint64_t atSample) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    if (!channel.active) return;
    const unsigned fnum =
        (static_cast<unsigned>(channel.fnumHigh & 7u) << 8) | channel.fnumLow;
    const unsigned block = (channel.fnumHigh >> 3) & 7u;
    const double pitch = ymPitchFromFrequency(static_cast<std::uint16_t>(fnum), block);
    if (!std::isfinite(pitch)) return;
    if (channel.vibratoActiveOnNote) {
      if (std::abs(pitch - channel.basePitchForVibrato) <=
          channel.vibratoHalfSwingSemitones + 0.25) {
        return;
      }
      channel.basePitchForVibrato = pitch;
    }
    if (!channel.pitchChanges.empty() && channel.pitchChanges.back().first == atSample) {
      // The F-number and block are written as separate register writes at the
      // same VGM sample; only their combined value is a pitch.
      channel.pitchChanges.back().second = pitch;
      return;
    }
    const double previous =
        channel.pitchChanges.empty() ? channel.pitch : channel.pitchChanges.back().second;
    if (std::abs(pitch - previous) * 100.0 < 1.0) return;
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
      if (event.action == GenesisSoftwareLfo::Action::Arm) {
        state.active = true;
        state.delaySeconds = lfoDelaySeconds(event);
        state.rateHz = event.rateHz;
        state.shape = event.shape;
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        if (channel.active) {
          applyNoteVibrato(c, event.sample, true);
        }
      } else if (event.action == GenesisSoftwareLfo::Action::Depth) {
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        if (channel.active) {
          applyNoteVibrato(c, event.sample, false);
        }
      } else {
        state.active = false;
        channel.vibratoActiveOnNote = false;
        channel.vibratoHalfSwingSemitones = 0.0;
        if (state.armedOnTrack) {
          builder.addVibratoOff(track, event.sample);
          state.armedOnTrack = false;
        }
      }
    }
  };

  for (std::size_t wi = 0; wi < file.writes.size(); ++wi) {
    const VgmWrite& write = file.writes[wi];
    if (write.kind != VgmWriteKind::Ym2612) continue;
    applyLfosThrough(write.sample);
    const std::uint8_t port = write.port & 1u;
    const std::uint8_t reg = write.reg;
    const std::uint8_t value = static_cast<std::uint8_t>(write.value & 0xFFu);
    if (port == 0 && reg == 0x22) {
      global.lfoEnabled = (value & 8u) != 0;
      global.lfoRate = value & 7u;
      continue;
    }
    if (port == 0 && reg == 0x28) {
      int c = static_cast<int>(value & 3u);
      if ((value & 4u) != 0) c += 3;
      if (c < 0 || c >= 6) continue;
      FmChannel& channel = channels[static_cast<std::size_t>(c)];
      const std::uint8_t oldMask = channel.keyMask;
      const std::uint8_t newMask = static_cast<std::uint8_t>((value >> 4) & 0x0Fu);
      channel.keyMask = newMask;
      if (oldMask == 0 && newMask != 0) startNote(c, write.sample);
      else if (oldMask != 0 && newMask == 0) closeNote(c, write.sample);
      else if (oldMask != 0 && newMask != 0 && channel.patchChangedWhileActive) {
        startNote(c, write.sample);
      }
      continue;
    }
    if (reg >= 0xA0) {
      const int c = static_cast<int>(reg & 3u) + (port != 0 ? 3 : 0);
      if (c >= 6) continue;
      if (reg >= 0xA0 && reg <= 0xA2) {
        channels[static_cast<std::size_t>(c)].fnumLow = value;
        notePitchWrite(c, write.sample);
      } else if (reg >= 0xA4 && reg <= 0xA6) {
        // 0xA4..0xA6 is latched on YM2612 until 0xA0..0xA2 is written; do not emit a torn frequency.
        channels[static_cast<std::size_t>(c)].fnumHigh = value & 0x3Fu;
      } else if (reg >= 0xB0 && reg <= 0xB2) {
        FmChannel& channel = channels[static_cast<std::size_t>(c)];
        config::FmPatch& patch = channel.patch;
        const std::uint8_t newFeedback = static_cast<std::uint8_t>((value >> 3) & 7u);
        const std::uint8_t newAlgorithm = static_cast<std::uint8_t>(value & 7u);
        if (channel.active &&
            (patch.feedback != newFeedback || patch.algorithm != newAlgorithm)) {
          channel.patchChangedWhileActive = true;
        }
        patch.feedback = newFeedback;
        patch.algorithm = newAlgorithm;
        channel.carrierGain =
            normalizeFmCarrierLevels(channel.patch, channel.absoluteTl, channel.relativeTl);
        if (channel.active) {
          const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
          builder.addVolume(track, write.sample, channel.panMuted ? 0.0 : channel.carrierGain);
        }
      } else if (reg >= 0xB4 && reg <= 0xB6) {
        FmChannel& channel = channels[static_cast<std::size_t>(c)];
        channel.patch.ams = static_cast<std::uint8_t>((value >> 4) & 3u);
        channel.patch.pms = static_cast<std::uint8_t>(value & 7u);
        const bool left = (value & 0x80u) != 0;
        const bool right = (value & 0x40u) != 0;
        channel.panMuted = !left && !right;
        if (left || right) {
          channel.pan = left && right ? 0.0 : left ? -1.0 : 1.0;
        }
        if (channel.active) {
          // Many Genesis drivers (e.g. SoR2 / Mucom-MD) write 0xB4..0xB6 stereo pan ~10-15 samples
          // BEFORE 0x28 KEYOFF/KEYON for the next note. Skip emitting pan onto the dying note when
          // a key-on/off transition for this same channel occurs within 64 samples; startNote will
          // emit the updated pan cleanly at the next note's exact onset.
          bool imminentKeyTransition = false;
          for (std::size_t look = wi + 1; look < file.writes.size(); ++look) {
            const VgmWrite& next = file.writes[look];
            if (next.sample > write.sample + 64u) break;
            if (next.kind == VgmWriteKind::Ym2612 && (next.port & 1u) == 0 && next.reg == 0x28) {
              const std::uint8_t nv = static_cast<std::uint8_t>(next.value & 0xFFu);
              int nc = static_cast<int>(nv & 3u);
              if ((nv & 4u) != 0) nc += 3;
              if (nc == c) {
                const std::uint8_t nextMask = static_cast<std::uint8_t>((nv >> 4) & 0x0Fu);
                if (nextMask != channel.keyMask) {
                  imminentKeyTransition = true;
                  break;
                }
              }
            }
          }
          if (!imminentKeyTransition) {
            const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
            if (track >= 0) {
              builder.addPan(track, write.sample, channel.pan);
              builder.addVolume(track, write.sample, channel.panMuted ? 0.0 : channel.carrierGain);
            }
          }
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
      case 0x30: {
        const std::uint8_t newDetune = static_cast<std::uint8_t>((value >> 4) & 7u);
        const std::uint8_t newMul = static_cast<std::uint8_t>(value & 15u);
        if (channel.active && (op.detune != newDetune || op.mul != newMul)) {
          channel.patchChangedWhileActive = true;
        }
        op.detune = newDetune;
        op.mul = newMul;
        break;
      }
      case 0x40: {
        const std::uint8_t newTl = static_cast<std::uint8_t>(value & 0x7Fu);
        if (channel.active && channel.absoluteTl[logical] != newTl &&
            (fmCarrierMask(channel.patch.algorithm) & (1u << logical)) == 0) {
          channel.patchChangedWhileActive = true;
        }
        op.totalLevel = newTl;
        channel.absoluteTl[logical] = op.totalLevel;
        if ((fmCarrierMask(channel.patch.algorithm) & (1u << logical)) != 0) {
          channel.carrierGain =
              normalizeFmCarrierLevels(channel.patch, channel.absoluteTl, channel.relativeTl);
          if (channel.active) {
            const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
            builder.addVolume(track, write.sample, channel.panMuted ? 0.0 : channel.carrierGain);
          }
        }
        break;
      }
      case 0x50: {
        const std::uint8_t newRs = static_cast<std::uint8_t>(value >> 6);
        const std::uint8_t newAr = static_cast<std::uint8_t>(value & 31u);
        if (channel.active && (op.rateScaling != newRs || op.attackRate != newAr)) {
          channel.patchChangedWhileActive = true;
        }
        op.rateScaling = newRs;
        op.attackRate = newAr;
        break;
      }
      case 0x60: {
        const bool newAm = (value & 0x80u) != 0;
        const std::uint8_t newDr = static_cast<std::uint8_t>(value & 31u);
        if (channel.active && (op.amplitudeModulation != newAm || op.decayRate != newDr)) {
          channel.patchChangedWhileActive = true;
        }
        op.amplitudeModulation = newAm;
        op.decayRate = newDr;
        break;
      }
      case 0x70: {
        const std::uint8_t newSr = static_cast<std::uint8_t>(value & 31u);
        if (channel.active && op.sustainRate != newSr) {
          channel.patchChangedWhileActive = true;
        }
        op.sustainRate = newSr;
        break;
      }
      case 0x80: {
        const std::uint8_t newSl = static_cast<std::uint8_t>(value >> 4);
        const std::uint8_t newRr = static_cast<std::uint8_t>(value & 15u);
        const bool rrChanged = op.releaseRate != newRr;
        if (channel.active && (op.sustainLevel != newSl || rrChanged)) {
          channel.patchChangedWhileActive = true;
        }
        op.sustainLevel = newSl;
        op.releaseRate = newRr;
        if (channel.active && rrChanged &&
            (fmCarrierMask(channel.patch.algorithm) & (1u << logical)) != 0) {
          const int kc = chip::ym2612::keycode(static_cast<std::uint16_t>(channel.baseFnum),
                                               static_cast<std::uint8_t>(channel.baseBlock));
          const double fullRelSec = chip::ym2612::releaseSeconds(newRr, 0, kc, op.rateScaling);
          const std::uint8_t psxShift = matchPsxExpReleaseShiftLocal(fullRelSec);
          const int track = builder.trackFor(config::GenesisVoiceKind::Fm, c);
          if (track >= 0) {
            builder.addAdsrRelease(track, write.sample, psxShift);
            channel.releaseOverridden = true;
          }
        }
        break;
      }
      case 0x90: {
        const std::uint8_t newSsg = static_cast<std::uint8_t>(value & 15u);
        if (channel.active && op.ssgEg != newSsg) {
          channel.patchChangedWhileActive = true;
        }
        op.ssgEg = newSsg;
        break;
      }
      default:
        break;
    }
  }
  applyLfosThrough(file.header.totalSamples);
  const std::uint64_t end = std::max<std::uint64_t>(file.header.totalSamples, 1);
  for (int c = 0; c < 6; ++c) closeNote(c, end);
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
  bool vibratoActiveOnNote = false;
  double vibratoHalfSwingSemitones = 0.0;
  double basePitchForVibrato = 69.0;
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
  auto applyNoteVibrato = [&](int c, std::uint64_t atSample, bool forceRearm) {
    if (c < 0 || c >= 3) return;
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    SoftwareLfoState& state = softwareLfos[static_cast<std::size_t>(c)];
    const int track = trackFor(c);
    const double cents = state.active
                             ? periodSwingCents(channel.activePeriod, state.depthFnumPeakToPeak)
                             : 0.0;
    if (state.active && cents > 0.01 && cents <= 120.0) {
      if (!state.armedOnTrack || forceRearm) {
        builder.addVibratoArm(track, atSample, state.delaySeconds, state.rateHz, state.shape);
        state.armedOnTrack = true;
      }
      builder.addVibratoDepth(track, atSample, cents);
      channel.vibratoActiveOnNote = true;
      channel.vibratoHalfSwingSemitones = (cents * 0.5) / 100.0;
      channel.basePitchForVibrato = channel.pitch;
    } else {
      if (channel.vibratoActiveOnNote || state.armedOnTrack) {
        builder.addVibratoOff(track, atSample);
        state.armedOnTrack = false;
      }
      channel.vibratoActiveOnNote = false;
      channel.vibratoHalfSwingSemitones = 0.0;
    }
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
    channel.vibratoActiveOnNote = false;
    channel.vibratoHalfSwingSemitones = 0.0;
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
    channel.vibratoActiveOnNote = false;
    channel.vibratoHalfSwingSemitones = 0.0;
    channel.basePitchForVibrato = pitch;
    channel.pitchChanges.clear();
    if (c < 3 && (softwareLfos[static_cast<std::size_t>(c)].active ||
                  softwareLfos[static_cast<std::size_t>(c)].armedOnTrack)) {
      applyNoteVibrato(c, atSample, false);
    }
  };
  auto recordPitch = [&](PsgChannel& channel, std::uint64_t atSample, double pitch) {
    if (!channel.active || !std::isfinite(pitch) || !(pitch > 0.0)) return;
    const int c = static_cast<int>(&channel - channels.data());
    if (c >= 0 && c < 3 && channel.vibratoActiveOnNote) {
      if (std::abs(pitch - channel.basePitchForVibrato) <=
          channel.vibratoHalfSwingSemitones + 0.25) {
        return;
      }
      channel.basePitchForVibrato = pitch;
    }
    if (atSample == channel.startSample && channel.pitchChanges.empty()) {
      channel.pitch = pitch;
      channel.activePeriod = channel.period;
      channel.basePitchForVibrato = pitch;
      return;
    }
    if (!channel.pitchChanges.empty() && channel.pitchChanges.back().first == atSample) {
      channel.pitchChanges.back().second = pitch;
      return;
    }
    const double previous =
        channel.pitchChanges.empty() ? channel.pitch : channel.pitchChanges.back().second;
    if (std::abs(pitch - previous) * 100.0 < 1.0) return;
    channel.pitchChanges.emplace_back(atSample, pitch);
  };
  auto applyVolume = [&](int c, std::uint64_t atSample) {
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    const int track = builder.ensureTrack(kind, c, c == 3 ? "PSG noise" : "PSG " + std::to_string(c + 1),
                                          c == 3);
    builder.addVolume(track, atSample, linearPsgGain(channel.volume));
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
      if (event.action == GenesisSoftwareLfo::Action::Arm) {
        state.active = true;
        state.delaySeconds = lfoDelaySeconds(event);
        state.rateHz = event.rateHz;
        state.shape = event.shape;
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        if (channel.active) {
          applyNoteVibrato(c, event.sample, true);
        }
      } else if (event.action == GenesisSoftwareLfo::Action::Depth) {
        state.depthFnumPeakToPeak = event.depthFnumPeakToPeak;
        if (channel.active) {
          applyNoteVibrato(c, event.sample, false);
        }
      } else {
        state.active = false;
        channel.vibratoActiveOnNote = false;
        channel.vibratoHalfSwingSemitones = 0.0;
        if (state.armedOnTrack) {
          builder.addVibratoOff(track, event.sample);
          state.armedOnTrack = false;
        }
      }
    }
  };

  std::vector<bool> consumedWrite(file.writes.size(), false);
  for (std::size_t wi = 0; wi < file.writes.size(); ++wi) {
    if (consumedWrite[wi]) continue;
    const VgmWrite& write = file.writes[wi];
    if (write.kind != VgmWriteKind::Sn76489) continue;
    std::uint64_t writeSample = write.sample;
    applyLfosThrough(writeSample);
    const std::uint8_t value = static_cast<std::uint8_t>(write.value & 0xFFu);
    const bool latched = (value & 0x80u) != 0;
    if (latched) latch = static_cast<std::uint8_t>((value >> 4) & 7u);
    // SN76489 latch: bits 6-5 select one of four channels; bit 4 is 0 for
    // tone/noise frequency (or noise control) and 1 for volume; bits 3-0 are
    // the low data nibble.  A byte with bit 7 clear continues that latched
    // register: bits 5-0 are the high six frequency bits.
    const int channelIndex = (latch >> 1) & 3;
    const bool isVolume = (latch & 1u) != 0;
    if (channelIndex < 3) {
      PsgChannel& channel = channels[static_cast<std::size_t>(channelIndex)];
      if (!isVolume) {
        const std::uint16_t oldPeriod = channel.period;
        if (latched) {
          channel.period =
              static_cast<std::uint16_t>((channel.period & 0x3F0u) | (value & 0x0Fu));
          // Coalesce matching high-6-bit data byte so half-written 10-bit periods never spike pitch.
          for (std::size_t ni = wi + 1; ni < file.writes.size(); ++ni) {
            const VgmWrite& nw = file.writes[ni];
            if (nw.sample > write.sample + 64u) break;
            if (nw.kind != VgmWriteKind::Sn76489) continue;
            const std::uint8_t nv = static_cast<std::uint8_t>(nw.value & 0xFFu);
            if ((nv & 0x80u) == 0) {
              channel.period =
                  static_cast<std::uint16_t>((channel.period & 0x00Fu) |
                                             ((static_cast<unsigned>(nv) & 0x3Fu) << 4));
              writeSample = nw.sample;
              consumedWrite[ni] = true;
            }
            break;
          }
        } else {
          channel.period =
              static_cast<std::uint16_t>((channel.period & 0x00Fu) |
                                         ((static_cast<unsigned>(value) & 0x3Fu) << 4));
        }
        if (channel.volume < 15 && !channel.active && channel.period != 0) {
          startNote(channelIndex, writeSample);
        } else if (channel.period != oldPeriod && channel.volume < 15 && channel.active) {
          const double newPitch = pitchOf(channel, channelIndex);
          const double prevPitch =
              channel.pitchChanges.empty() ? channel.pitch : channel.pitchChanges.back().second;
          if (!options.captureFastPitchChanges && !options.pitchChangesAsSlides &&
              std::isfinite(newPitch) && std::isfinite(prevPitch) &&
              writeSample > channel.startSample + 48u &&
              std::abs(newPitch - prevPitch) >= 0.85) {
            startNote(channelIndex, writeSample);
          } else {
            recordPitch(channel, writeSample, newPitch);
          }
        }
        if (channelIndex == 2 && channels[3].volume < 15 && channels[3].active &&
            (channels[3].noise & 3u) == 3u) {
          recordPitch(channels[3], writeSample, pitchOf(channels[3], 3));
        }
      } else {
        const std::uint8_t oldVolume = channel.volume;
        channel.volume = static_cast<std::uint8_t>(value & 0x0Fu);
        applyVolume(channelIndex, writeSample);
        if (oldVolume >= 15 && channel.volume < 15) startNote(channelIndex, writeSample);
        else if (oldVolume < 15 && channel.volume >= 15) closeNote(channelIndex, writeSample);
        else if (oldVolume < 15 && channel.volume < 15 && channel.volume + 2 <= oldVolume &&
                 channel.period != 0) {
          startNote(channelIndex, writeSample);
        }
      }
    } else {
      PsgChannel& channel = channels[3];
      if (!isVolume) {
        const std::uint8_t noise = static_cast<std::uint8_t>(value & 0x07u);
        if (channel.noise != noise) {
          const bool modeChanged = ((channel.noise ^ noise) & 4u) != 0;
          channel.noise = noise;
          if (channel.volume < 15 && channel.active) {
            if (modeChanged) startNote(3, writeSample);
            else recordPitch(channel, writeSample, pitchOf(channel, 3));
          }
        }
      } else {
        const std::uint8_t oldVolume = channel.volume;
        channel.volume = static_cast<std::uint8_t>(value & 0x0Fu);
        applyVolume(3, writeSample);
        if (oldVolume >= 15 && channel.volume < 15) startNote(3, writeSample);
        else if (oldVolume < 15 && channel.volume >= 15) closeNote(3, writeSample);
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
  std::map<std::uint64_t, std::vector<int>> dacRowByHash;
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
    const std::uint64_t startSample = points[first].sample;
    const std::uint64_t endSample = points[last - 1].sample;
    if (endSample >= startSample) {
      // Rebuild the DAC's actual 44.1 kHz output: each 0x2A write holds its
      // value until the next write.  A contiguous VGM DAC stream can contain
      // several different drum samples at different native rates (Sonic's
      // Kick is ~8201 Hz and its Snare ~23784 Hz with no gap between them).
      // Averaging the write spacing into one sample row played both at the
      // mean rate, which warped their pitch and length.  Keeping the stream on
      // the VGM's own 44.1 kHz sample grid reproduces every write timing
      // exactly, regardless of how many native rates it mixes.
      const std::size_t frames = static_cast<std::size_t>(endSample - startSample + 1);
      std::vector<std::int16_t> pcm(frames);
      std::size_t point = first;
      std::uint8_t value = points[first].value;
      for (std::size_t i = 0; i < frames; ++i) {
        const std::uint64_t at = startSample + static_cast<std::uint64_t>(i);
        while (point < last && points[point].sample <= at) {
          value = points[point].value;
          ++point;
        }
        pcm[i] = static_cast<std::int16_t>((static_cast<int>(value) - 128) * 256);
      }
      // Deduplicate identical DAC bursts so repeated VGM drum hits share one bank row and MIDI drum key.
      std::uint64_t hash = 14695981039346656037ULL;
      for (const std::int16_t s : pcm) {
        hash ^= static_cast<std::uint16_t>(s);
        hash *= 1099511628211ULL;
      }
      int row = -1;
      auto& bucket = dacRowByHash[hash];
      for (const int existing : bucket) {
        if (existing >= 0 && static_cast<std::size_t>(existing) < builder.rows.size() &&
            builder.rows[static_cast<std::size_t>(existing)].pcm == pcm) {
          row = existing;
          break;
        }
      }
      if (row < 0) {
        const std::string name = "DAC " + std::to_string(++clipIndex);
        row = builder.addSampleRow(config::GenesisVoiceKind::Dac, std::move(pcm), 44100u,
                                   69, 0, 0, false, 5, name, true);
        bucket.push_back(row);
      }
      builder.addNote(track, startSample, startSample + frames, row, 69.0);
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
    std::uint32_t address = 0;
    double pitch = 69.0;
    std::uint32_t rowSampleRate = 32552;
    std::vector<std::int16_t> pcm;
  };
  std::array<Active, 8> active{};
  std::map<std::tuple<std::size_t, std::uint64_t, std::uint32_t>, int> rowCache;
  int clipCounter = 0;
  auto trackFor = [&](int channel) {
    return builder.ensureTrack(config::GenesisVoiceKind::Rf5c164, channel,
                               "RF5C164 " + std::to_string(channel + 1));
  };
  std::uint64_t chipTick = 0;
  auto stepChip = [&]() {
    for (int channel = 0; channel < 8; ++channel) {
      Active& state = active[static_cast<std::size_t>(channel)];
      if (!state.active) continue;
      std::uint8_t byte = ram[(state.address >> 11) & 0xFFFFu];
      if (byte == 0xFF) {
        state.address = static_cast<std::uint32_t>(loop[static_cast<std::size_t>(channel)]) << 11;
        byte = ram[(state.address >> 11) & 0xFFFFu];
      }
      if (byte == 0xFF) {
        state.pcm.push_back(0);
      } else {
        const int magnitude = static_cast<int>(byte & 0x7Fu) * 256;
        state.pcm.push_back(static_cast<std::int16_t>((byte & 0x80u) != 0 ? magnitude : -magnitude));
      }
      state.address += step[static_cast<std::size_t>(channel)];
    }
  };
  auto advanceTo = [&](std::uint64_t sample) {
    const std::uint64_t target = static_cast<std::uint64_t>(
        std::floor(static_cast<long double>(sample) * chipRate / 44100.0L));
    while (chipTick < target) {
      stepChip();
      ++chipTick;
    }
  };
  auto pcmHash = [](const std::vector<std::int16_t>& pcm) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    for (const std::int16_t value : pcm) {
      const std::uint16_t bits = static_cast<std::uint16_t>(value);
      hash ^= static_cast<std::uint8_t>(bits & 0xFFu);
      hash *= 1099511628211ull;
      hash ^= static_cast<std::uint8_t>(bits >> 8);
      hash *= 1099511628211ull;
    }
    return hash;
  };
  auto closeChannel = [&](int channel, std::uint64_t atSample) {
    Active& state = active[static_cast<std::size_t>(channel)];
    if (!state.active) return;
    const std::uint64_t start = state.startSample;
    const std::uint64_t end = std::max(start + 1, atSample);
    if (state.pcm.empty()) state.pcm.push_back(0);
    const std::uint64_t hash = pcmHash(state.pcm);
    int row = -1;
    const auto key = std::make_tuple(state.pcm.size(), hash, state.rowSampleRate);
    const auto found = rowCache.find(key);
    if (found != rowCache.end()) {
      row = found->second;
    } else {
      std::vector<std::int16_t> pcm = state.pcm;
      row = builder.addSampleRow(
          config::GenesisVoiceKind::Rf5c164, std::move(pcm),
          state.rowSampleRate, 69, 0, 0, false, channel,
          "RF5C164 " + std::to_string(channel + 1) + " clip " + std::to_string(++clipCounter));
      rowCache.emplace(key, row);
    }
    builder.addNote(trackFor(channel), start, end, row, state.pitch);
    state.active = false;
    state.pcm.clear();
  };
  auto startChannel = [&](int channel, std::uint64_t atSample) {
    closeChannel(channel, atSample);
    const int c = channel;
    Active& state = active[static_cast<std::size_t>(c)];
    state.active = true;
    state.startSample = atSample;
    state.address = static_cast<std::uint32_t>(startAddress[static_cast<std::size_t>(c)]) << 11;
    const unsigned startStep = step[static_cast<std::size_t>(c)];
    state.pitch = startStep > 0
                      ? 69.0 + 12.0 * std::log2(static_cast<double>(startStep) / 2048.0)
                      : 69.0;
    const double ratio = std::pow(2.0, (state.pitch - 69.0) / 12.0);
    state.rowSampleRate = static_cast<std::uint32_t>(std::clamp<long>(
        std::lround(chipRate / std::max(0.0001, ratio)), 1000, 400000));
    state.pcm.clear();
    state.pcm.reserve(1024);
  };
  auto syncAudible = [&](int channel, std::uint64_t atSample) {
    const bool should = enabled[static_cast<std::size_t>(channel)] && masterEnabled;
    Active& state = active[static_cast<std::size_t>(channel)];
    if (should && !state.active) startChannel(channel, atSample);
    else if (!should && state.active) closeChannel(channel, atSample);
  };
  auto applyGain = [&](int channel, std::uint64_t atSample) {
    const int track = trackFor(channel);
    builder.addVolume(track, atSample,
                      static_cast<double>(volume[static_cast<std::size_t>(channel)]) / 255.0);
    const int p = pan[static_cast<std::size_t>(channel)];
    builder.addPan(track, atSample,
                   std::clamp((static_cast<double>(p >> 4) - static_cast<double>(p & 0x0F)) / 15.0, -1.0, 1.0));
  };

  for (const VgmWrite& write : file.writes) {
    if (write.kind != VgmWriteKind::Rf5c164Memory &&
        write.kind != VgmWriteKind::Rf5c164Register) {
      continue;
    }
    advanceTo(write.sample);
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
        // Hardware reloads the current address only while the channel is off;
        // syncAudible below handles the enabled/master transition, and this
        // call keeps the old "enabled already, waiting for start" trigger.
        if (!active[static_cast<std::size_t>(c)].active) {
          active[static_cast<std::size_t>(c)].address =
              static_cast<std::uint32_t>(startAddress[static_cast<std::size_t>(c)]) << 11;
        }
        syncAudible(c, write.sample);
        break;
      default:
        break;
    }
  }
  const std::uint64_t end = endSample(file);
  advanceTo(end);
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
  const std::uint64_t durationSamples = static_cast<std::uint64_t>(
      std::max<long long>(1, std::llround(frames / rate * kSampleRate)));
  builder.addNote(leftTrack, 0, durationSamples, leftRow, 69.0);
  builder.addNote(rightTrack, 0, durationSamples, rightRow, 69.0);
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
  std::uint64_t maxSample = 0;
  for (const DirtyTrack& t : tracks) {
    for (const DirtyNote& note : t.notes) maxSample = std::max(maxSample, note.endSample);
  }
  totalSamples = std::max(totalSamples, maxSample);
  if (options.maxSeconds > 0.0) {
    const std::uint64_t maxAllowedSamples = static_cast<std::uint64_t>(
        std::max<long long>(1, std::llround(options.maxSeconds * kSampleRate)));
    totalSamples = std::min(totalSamples, maxAllowedSamples);
    if (loopStartSample >= totalSamples) loopAvailable = false;
    if (loopAvailable) loopEndSample = std::min(loopEndSample, totalSamples);
  }

  std::vector<double> onsets;
  for (const DirtyTrack& t : tracks) {
    for (const DirtyNote& note : t.notes) {
      if (note.startSample < totalSamples && !note.slurred) {
        onsets.push_back(static_cast<double>(note.startSample) / kSampleRate);
      }
    }
  }
  const double requestedBpm = options.tempoBpm > 0.0
                                  ? std::clamp(options.tempoBpm, 30.0, 299.0)
                                  : estimateGenesisBpm(onsets);
  const std::uint16_t tempoPeriod = static_cast<std::uint16_t>(
      std::clamp<long long>(std::llround(requestedBpm * kPeriodUnits / 60.0), 1, 65535));
  const double actualBpm = static_cast<double>(tempoPeriod) * 60.0 / kPeriodUnits;
  const double ticksPerSecond = actualBpm * 48.0 / 60.0;
  const double tickScale = ticksPerSecond / kSampleRate;
  const auto tickAt = [tickScale](std::uint64_t sample) noexcept {
    return clampTick(static_cast<std::int64_t>(std::llround(static_cast<double>(sample) * tickScale)));
  };
  const std::int32_t totalTick = std::max<std::int32_t>(1, tickAt(totalSamples));
  const std::int32_t loopStartTick = loopAvailable ? tickAt(loopStartSample) : 0;
  const std::int32_t loopEndTick =
      loopAvailable ? std::min(totalTick, tickAt(loopEndSample)) : 0;
  const bool loopValid = loopAvailable && loopEndTick > loopStartTick;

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
              [](const DirtyNote& a, const DirtyNote& b) { return a.startSample < b.startSample; });
    std::sort(source.controls.begin(), source.controls.end(),
              [](const DirtyControl& a, const DirtyControl& b) { return a.sample < b.sample; });
    std::stable_sort(source.vibratos.begin(), source.vibratos.end(),
                     [](const DirtyVibrato& a, const DirtyVibrato& b) { return a.sample < b.sample; });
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
    int previousTuning = 0;
    for (const DirtyNote& note : source.notes) {
      const std::int32_t noteTick = tickAt(note.startSample);
      if (noteTick >= totalTick) continue;
      const std::int32_t endTick = std::max(noteTick + 1, tickAt(note.endSample));
      const std::int32_t duration = std::clamp(endTick - noteTick, 1, totalTick - noteTick);
      const int key = std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
      const int tuning = std::clamp(
          static_cast<int>(std::lround((note.pitch - static_cast<double>(key)) * 128.0 / 12.0)),
          -128, 127);
      if (note.slurred) {
        codec::akao::Event on;
        on.tick = noteTick;
        on.opcode = 0xCC;
        on.category = codec::akao::Category::Control;
        on.mnemonic = "SlurOn";
        push(noteTick, 0, on);
      }
      if (note.program != previousProgram) {
        codec::akao::Event pc;
        pc.tick = noteTick;
        pc.opcode = 0xA1;
        pc.category = codec::akao::Category::Control;
        pc.mnemonic = "ProgramChange";
        pc.operandBytes = 1;
        pc.raw = {static_cast<std::uint8_t>(note.program & 0xFF), 0, 0};
        pc.operand = note.program;
        pc.raw[0] = static_cast<std::uint8_t>(note.program);
        push(noteTick, 1, pc);
        previousProgram = note.program;
      }
      if (tuning != previousTuning) {
        codec::akao::Event tune;
        tune.tick = noteTick;
        tune.opcode = 0xD8;
        tune.category = codec::akao::Category::Control;
        tune.mnemonic = "Tuning";
        tune.operandBytes = 1;
        tune.raw = {static_cast<std::uint8_t>(static_cast<std::int8_t>(tuning)), 0, 0};
        tune.operand = static_cast<std::uint8_t>(static_cast<std::int8_t>(tuning));
        push(noteTick, 1, tune);
        previousTuning = tuning;
      }
      codec::akao::Event ev;
      ev.tick = noteTick;
      ev.opcode = 0x80;
      ev.category = codec::akao::Category::Note;
      ev.mnemonic = "Note";
      ev.key = key;
      ev.duration = duration;
      ev.deltaTime = duration;
      push(noteTick, 2, ev);
      if (note.slurred) {
        codec::akao::Event off;
        off.tick = noteTick + duration;
        off.opcode = 0xCD;
        off.category = codec::akao::Category::Control;
        off.mnemonic = "SlurOff";
        push(off.tick, 0, off);
      }
    }
    {
      // Coalesce same-tick Volume/Pan writes (keep last) and drop unchanged state writes.
      std::vector<std::pair<std::int32_t, int>> volPoints;
      std::vector<std::pair<std::int32_t, int>> panPoints;
      for (const DirtyControl& control : source.controls) {
        const std::int32_t controlTick = tickAt(control.sample);
        if (controlTick >= totalTick) continue;
        if (control.pan) {
          const int raw = std::clamp(static_cast<int>(std::lround((control.value + 1.0) * 63.5)), 0, 127);
          if (!panPoints.empty() && panPoints.back().first == controlTick) {
            panPoints.back().second = raw;
          } else {
            panPoints.emplace_back(controlTick, raw);
          }
        } else {
          const int raw = std::clamp(static_cast<int>(std::lround(control.value * 127.0)), 0, 127);
          if (!volPoints.empty() && volPoints.back().first == controlTick) {
            volPoints.back().second = raw;
          } else {
            volPoints.emplace_back(controlTick, raw);
          }
        }
      }
      int previousVolume = -1;
      for (const auto& [controlTick, raw] : volPoints) {
        if (raw == previousVolume) continue;
        previousVolume = raw;
        codec::akao::Event ev;
        ev.tick = controlTick;
        ev.category = codec::akao::Category::Control;
        ev.operandBytes = 1;
        ev.opcode = 0xA3;
        ev.mnemonic = "Volume";
        ev.raw = {static_cast<std::uint8_t>(raw), 0, 0};
        ev.operand = raw;
        push(controlTick, 0, ev);
      }
      int previousPan = -1;
      for (const auto& [controlTick, raw] : panPoints) {
        if (raw == previousPan) continue;
        previousPan = raw;
        codec::akao::Event ev;
        ev.tick = controlTick;
        ev.category = codec::akao::Category::Control;
        ev.operandBytes = 1;
        ev.opcode = 0xAA;
        ev.mnemonic = "Pan";
        ev.raw = {static_cast<std::uint8_t>(raw), 0, 0};
        ev.operand = raw;
        push(controlTick, 0, ev);
      }
    }
    for (const DirtyVibrato& vibrato : source.vibratos) {
      const std::int32_t vibratoTick = tickAt(vibrato.sample);
      if (vibratoTick >= totalTick) continue;
      codec::akao::Event ev;
      ev.tick = vibratoTick;
      ev.category = codec::akao::Category::Control;
      if (vibrato.kind == DirtyVibrato::Kind::Arm) {
        const int delayTicks =
            std::clamp(static_cast<int>(std::lround(vibrato.delaySeconds * ticksPerSecond)), 0, 255);
        ev.opcode = 0xB4;
        ev.mnemonic = "Vibrato";
        ev.operandBytes = 3;
        ev.raw = {static_cast<std::uint8_t>(delayTicks & 0xFF),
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
      push(vibratoTick, 0, ev);
    }
    for (const DirtyAdsrRelease& rel : source.adsrReleases) {
      const std::int32_t relTick = tickAt(rel.sample);
      if (relTick >= totalTick) continue;
      if (rel.reset) {
        codec::akao::Event rst;
        rst.tick = relTick;
        rst.category = codec::akao::Category::Control;
        rst.opcode = 0xB3;
        rst.mnemonic = "AdsrReset";
        rst.operandBytes = 0;
        push(relTick, 1, rst);
      } else {
        codec::akao::Event mode;
        mode.tick = relTick;
        mode.category = codec::akao::Category::Control;
        mode.opcode = 0xBF;
        mode.mnemonic = "AdsrReleaseMode";
        mode.operandBytes = 1;
        mode.raw = {4, 0, 0};
        mode.operand = 4;
        push(relTick, 0, mode);
        codec::akao::Event rate;
        rate.tick = relTick;
        rate.category = codec::akao::Category::Control;
        rate.opcode = 0xB2;
        rate.mnemonic = "AdsrReleaseRate";
        rate.operandBytes = 1;
        rate.raw = {rel.shift, 0, 0};
        rate.operand = rel.shift;
        push(relTick, 0, rate);
      }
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
      tempo.raw = {static_cast<std::uint8_t>(tempoPeriod & 0xFF),
                   static_cast<std::uint8_t>((tempoPeriod >> 8) & 0xFF), 0};
      tempo.operand = tempoPeriod;
      push(0, -2, tempo);
      if (loopValid) {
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
      end.opcode = 0xA0;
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
    // Full-sustain neutral envelope (sustainLevel = 15, sustainRate = 0x7F hold) so sampled playback
    // never collapses to -24 dB on all-zero ADSR defaults.
    articulation.adsrFields = {0, 15, 15, 0x7F, 8, 0, 0, 0};
    articulation.adsr = play::adsrFromFields(articulation.adsrFields.data());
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
  for (const DirtyPitchSlide& slide : pitchSlides) {
    if (slide.track < 0 || static_cast<std::size_t>(slide.track) >= oldToNewTrack.size()) continue;
    const int mapped = oldToNewTrack[static_cast<std::size_t>(slide.track)];
    if (mapped < 0) continue;
    const std::int32_t noteStartTick = tickAt(slide.noteStartSample);
    const std::int32_t noteEndTick = std::max(noteStartTick + 1, tickAt(slide.noteEndSample));
    std::int32_t slideTick = tickAt(slide.sample);
    if (slideTick <= noteStartTick && noteStartTick + 1 < noteEndTick) {
      slideTick = noteStartTick + 1;
    }
    if (slideTick >= noteEndTick || slideTick >= totalTick) continue;
    codec::akao::SourcePitchSlide out;
    out.tick = slideTick;
    out.durationTicks = 0;
    out.endPitch = slide.endPitch;
    out.track = static_cast<std::uint8_t>(std::clamp(mapped, 0, 255));
    sequence.sourcePitchSlides.push_back(out);
  }
  std::stable_sort(sequence.sourcePitchSlides.begin(), sequence.sourcePitchSlides.end(),
                   [](const codec::akao::SourcePitchSlide& a,
                      const codec::akao::SourcePitchSlide& b) {
                     if (a.track != b.track) return a.track < b.track;
                     return a.tick < b.tick;
                   });
  {
    std::vector<codec::akao::SourcePitchSlide> coalesced;
    coalesced.reserve(sequence.sourcePitchSlides.size());
    for (const auto& s : sequence.sourcePitchSlides) {
      if (!coalesced.empty() && coalesced.back().track == s.track &&
          coalesced.back().tick == s.tick) {
        coalesced.back().endPitch = s.endPitch;
      } else {
        coalesced.push_back(s);
      }
    }
    sequence.sourcePitchSlides = std::move(coalesced);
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
  song.report.push_back("genesis: imported " + std::to_string(song.sequence.tracks.size()) +
                        " track(s) as " + sourceFamily + " at " +
                        std::to_string(actualBpm) + " BPM");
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
    reportOut->looped = loopValid;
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
  builder.totalSamples = end;
  if (file.header.loopOffset != 0 && file.header.loopSamples > 0 && file.header.totalSamples > 0) {
    const std::uint64_t loopEnd = std::min<std::uint64_t>(file.header.totalSamples, end);
    const std::uint64_t loopStart =
        loopEnd > file.header.loopSamples ? loopEnd - file.header.loopSamples : 0;
    builder.loopStartSample = loopStart;
    builder.loopEndSample = loopEnd;
    builder.loopAvailable = builder.loopEndSample > builder.loopStartSample;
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
    builder.totalSamples = endSample(*baseFile);
    if (base.header.loopOffset != 0 && base.header.loopSamples > 0 && base.header.totalSamples > 0) {
      const std::uint64_t loopEnd = std::min<std::uint64_t>(base.header.totalSamples, endSample(*baseFile));
      const std::uint64_t loopStart =
          loopEnd > base.header.loopSamples ? loopEnd - base.header.loopSamples : 0;
      builder.loopStartSample = loopStart;
      builder.loopEndSample = loopEnd;
      builder.loopAvailable = builder.loopEndSample > builder.loopStartSample;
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
    if (control.pan) builder.addPan(track, control.sample, control.value);
    else builder.addVolume(track, control.sample, control.value);
  }
  std::uint64_t endSample = 0;
  for (GenesisPerformanceNote& note : notes) {
    if (note.channel < 0 || note.channel >= 16) continue;
    endSample = std::max(endSample, note.endSample);
    const int track =
        builder.ensureTrack(sampledKind, note.channel,
                            std::string(kindName) + " " + std::to_string(note.channel + 1),
                            sampledKind == config::GenesisVoiceKind::Dac);
    builder.addNote(track, note.startSample, std::max(note.startSample + 1, note.endSample),
                    programBase + note.program, note.pitch);
  }
  builder.totalSamples = std::max(builder.totalSamples, endSample);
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
