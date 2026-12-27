#include "akseq/codec/genesis/genesis_import.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/genesis/vgm.h"
#include "akseq/config/instrument_model.h"
#include "akseq/play/akao_bank.h"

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
};

struct DirtyControl {
  std::int32_t tick = 0;
  bool pan = false;
  double value = 0.0;  // gain 0..1 for volume, -1..1 for pan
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

  void addNote(int track, std::int32_t tick, std::int32_t duration, int program, double pitch) {
    if (track < 0 || tick < 0) return;
    DirtyNote note;
    note.tick = tick;
    note.duration = std::max(1, duration);
    note.program = program;
    note.pitch = pitch;
    tracks[static_cast<std::size_t>(track)].notes.push_back(note);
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

  int addFmRow(const config::FmPatch& patch, int sourceChannel) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (rows[i].genesis.kind == config::GenesisVoiceKind::Fm && rows[i].genesis.hasFm &&
          rows[i].genesis.fm == patch) {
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

config::FmOperator& logicalOperator(config::FmPatch& patch, unsigned registerSlot) noexcept {
  // YM2612 register slot order is S1, S3, S2, S4; the stored patch is S1..S4.
  static constexpr std::array<unsigned, 4> kSlotToLogical{{0, 2, 1, 3}};
  return patch.operators[kSlotToLogical[registerSlot & 3u]];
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
  std::uint16_t fnumLow = 0;
  std::uint8_t fnumHigh = 0;
  std::uint8_t keyMask = 0;
  double pan = 0.0;
  bool active = false;
  std::uint64_t startSample = 0;
  double pitch = 69.0;
  int program = -1;
};

struct FmGlobal {
  bool lfoEnabled = false;
  unsigned lfoRate = 0;
};

void captureFm(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  (void)options;
  std::array<FmChannel, 6> channels{};
  FmGlobal global;
  const double clock = file.header.ym2612Clock != 0 ? static_cast<double>(file.header.ym2612Clock) : 7670453.0;
  auto closeNote = [&](int c, std::uint64_t atSample) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    if (!channel.active) return;
    const std::int32_t start = builder.tickAt(channel.startSample);
    const std::int32_t end = std::max(start + 1, builder.tickAt(atSample));
    const config::GenesisVoiceKind kind = config::GenesisVoiceKind::Fm;
    const int track = builder.ensureTrack(
        kind, c, "FM " + std::to_string(c + 1));
    builder.addNote(track, start, end - start, channel.program, channel.pitch);
    channel.active = false;
  };
  auto startNote = [&](int c, std::uint64_t atSample) {
    FmChannel& channel = channels[static_cast<std::size_t>(c)];
    closeNote(c, atSample);
    const unsigned fnum = (static_cast<unsigned>(channel.fnumHigh & 7u) << 8) | channel.fnumLow;
    const unsigned block = (channel.fnumHigh >> 3) & 7u;
    const double pitch = ymPitchFromFrequency(static_cast<std::uint16_t>(fnum), block);
    if (!std::isfinite(pitch)) return;
    config::FmPatch patch = channel.patch;
    patch.ams = channel.patch.ams;
    patch.pms = channel.patch.pms;
    patch.lfoEnabled = global.lfoEnabled;
    patch.lfoRate = static_cast<std::uint8_t>(global.lfoRate & 7u);
    channel.program = builder.addFmRow(patch, c);
    channel.pitch = pitch;
    channel.startSample = atSample;
    channel.active = true;
  };

  for (const VgmWrite& write : file.writes) {
    if (write.kind != VgmWriteKind::Ym2612) continue;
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
      } else if (reg >= 0xA4 && reg <= 0xA6) {
        channels[static_cast<std::size_t>(c)].fnumHigh = value & 0x3Fu;
      } else if (reg >= 0xB0 && reg <= 0xB2) {
        config::FmPatch& patch = channels[static_cast<std::size_t>(c)].patch;
        patch.feedback = static_cast<std::uint8_t>((value >> 3) & 7u);
        patch.algorithm = static_cast<std::uint8_t>(value & 7u);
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
    config::FmOperator& op = logicalOperator(channels[static_cast<std::size_t>(c)].patch, slot);
    switch (reg & 0xF0u) {
      case 0x30:
        op.detune = static_cast<std::uint8_t>((value >> 4) & 7u);
        op.mul = static_cast<std::uint8_t>(value & 15u);
        break;
      case 0x40:
        op.totalLevel = static_cast<std::uint8_t>(value & 0x7Fu);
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
};

void capturePsg(const VgmFile& file, const GenesisImportOptions& options, Builder& builder) {
  (void)options;
  if (!file.header.hasSn76489()) return;
  const double clock = file.header.sn76489Clock != 0 ? static_cast<double>(file.header.sn76489Clock)
                                                     : 3579545.0;
  std::array<PsgChannel, 4> channels{};
  std::uint8_t latch = 0;
  auto pitchOf = [&](const PsgChannel& channel, int c) {
    if (c == 3) {
      // The noise channel has no frequency word.  Its control's low two bits
      // select a coarse rate; the engine reads the exact control from the row.
      static constexpr double kNoisePitch[4] = {84.0, 72.0, 60.0, 48.0};
      return kNoisePitch[channel.noise & 3u];
    }
    return psgPitchForPeriod(channel.period, clock);
  };
  auto closeNote = [&](int c, std::uint64_t atSample) {
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    if (!channel.active) return;
    const std::int32_t start = builder.tickAt(channel.startSample);
    const std::int32_t end = std::max(start + 1, builder.tickAt(atSample));
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    const int track = builder.ensureTrack(kind, c, c == 3 ? "PSG noise" : "PSG " + std::to_string(c + 1),
                                          c == 3);
    builder.addNote(track, start, end - start, channel.program, channel.pitch);
    channel.active = false;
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
    channel.startSample = atSample;
    channel.active = true;
  };
  auto applyVolume = [&](int c, std::uint64_t atSample) {
    PsgChannel& channel = channels[static_cast<std::size_t>(c)];
    const config::GenesisVoiceKind kind = c == 3 ? config::GenesisVoiceKind::PsgNoise
                                                 : config::GenesisVoiceKind::PsgTone;
    const int track = builder.ensureTrack(kind, c, c == 3 ? "PSG noise" : "PSG " + std::to_string(c + 1),
                                          c == 3);
    builder.addVolume(track, builder.tickAt(atSample), linearPsgGain(channel.volume));
  };

  for (const VgmWrite& write : file.writes) {
    if (write.kind != VgmWriteKind::Sn76489) continue;
    const std::uint8_t value = static_cast<std::uint8_t>(write.value & 0xFFu);
    std::uint8_t data = value & 0x0Fu;
    bool latched = (value & 0x80u) != 0;
    if (latched) latch = static_cast<std::uint8_t>((value >> 4) & 7u);
    if (latch < 3) {
      const int c = latch;
      PsgChannel& channel = channels[static_cast<std::size_t>(c)];
      const std::uint16_t oldPeriod = channel.period;
      if ((latch & 1u) == 0) channel.period = static_cast<std::uint16_t>((channel.period & 0x3F0u) | data);
      else channel.period = static_cast<std::uint16_t>((channel.period & 0x00Fu) | (data << 4));
      if (channel.period != oldPeriod && channel.volume < 15 && channel.active) {
        const std::int32_t sinceStart = builder.tickAt(write.sample) - builder.tickAt(channel.startSample);
        if (sinceStart >= 1) startNote(c, write.sample);
        else channel.pitch = pitchOf(channel, c);
      }
    } else if (latch == 3) {
      PsgChannel& channel = channels[3];
      if (channel.noise != data) {
        channel.noise = data;
        if (channel.volume < 15 && channel.active) startNote(3, write.sample);
      }
    } else {
      const int c = latch - 4;
      if (c < 0 || c >= 4) continue;
      PsgChannel& channel = channels[static_cast<std::size_t>(c)];
      const std::uint8_t oldVolume = channel.volume;
      channel.volume = data;
      applyVolume(c, write.sample);
      if (oldVolume >= 15 && channel.volume < 15) startNote(c, write.sample);
      else if (oldVolume < 15 && channel.volume >= 15) closeNote(c, write.sample);
    }
  }
  const std::uint64_t end = std::max<std::uint64_t>(file.header.totalSamples, 1);
  for (int c = 0; c < 4; ++c) closeNote(c, end);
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
  sequence.length = static_cast<std::uint32_t>(totalTick + 16);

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
    if (trackIndexValue == 0) {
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
  // Additional chip families are appended by their own capture functions below.
  // (RF5C164, PWM sample stream and YM2612 DAC clips live in sibling helpers.)
  return builder.finish(file, options, "genesis", report);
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

}  // namespace akseq::codec::genesis
