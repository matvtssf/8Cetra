// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64): the canonical-model import.
// See `conker_import.h` for the mapping and the laws it translates.

#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/n64_import.h"
#include "akseq/base/debug_env.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

[[nodiscard]] bool conkerTimingEnabled() {
  static const bool enabled = akseq::base::debugEnvSet("AKSEQ_N64_TIMING");
  return enabled;
}

[[nodiscard]] double conkerMsSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

using codec::akao::Category;
using codec::akao::Event;
using codec::akao::Sequence;
using codec::akao::SourceDriver;
using codec::akao::Track;

// The FF7 driver's tempo divisor (`akao_effect_map.h`: BPM = tempo / 214.998204).
constexpr double kFf7TempoDivisor = 214.998204;
// Full-wet reverb depth on the Player's scale (`chip/psx_reverb.h`).
constexpr int kPsxReverbDepthFullWet = 10240;
// The game's controller numbers (`n_cspctrl.c`'s dispatch table).
constexpr int kCcVolume = 7;
constexpr int kCcPan = 10;
constexpr int kCcPriority = 16;
constexpr int kCcMp3Trigger = 26;
constexpr int kCcMp3Major = 27;
constexpr int kCcNotify = 30;
constexpr int kCcInstrumentMajor = 32;
constexpr int kCcFilterEnable = 33;
constexpr int kCcFilterPitch = 34;
constexpr int kCcFilter11 = 35;
constexpr int kCcSustain = 64;
constexpr int kCcSurround = 65;
constexpr int kCcFxMix = 91;
constexpr int kCcFxBus = 92;

int clampInt(int value, int lo, int hi) { return std::clamp(value, lo, hi); }

// CONKER'S OWN WORDS AND DEFAULTS (`ConkerFamilyProfile`): what every report line said before a sibling game
// read through this import, kept as the profile a null `options.family` means.
const ConkerFamilyProfile kConkerProfile{"Conker's Bad Fur Day", "Conker BFD (N64 compact MIDI)", "Conker",
                                         "Conker BFD compact sequence", 44, 1};

[[nodiscard]] const ConkerFamilyProfile& familyOf(const ConkerImportOptions& options) noexcept {
  return options.family != nullptr ? *options.family : kConkerProfile;
}

// The model's note-length ladder: the AKAO note byte's own duration table. A gate longer than the note's
// byte is the note plus a chain of Ties (the NDS/N64-MML fold, `codec::akao::deltaTimeTable`).
int ladderValue(int index) {
  const std::span<const std::uint16_t> table = codec::akao::deltaTimeTable();
  if (index < 0 || index >= static_cast<int>(table.size())) return 0;
  return static_cast<int>(table[static_cast<std::size_t>(index)]);
}

int ladderIndexFor(int span) {
  const std::span<const std::uint16_t> table = codec::akao::deltaTimeTable();
  int best = -1;
  int bestValue = 0;
  for (int i = 0; i < static_cast<int>(table.size()); ++i) {
    const int value = static_cast<int>(table[static_cast<std::size_t>(i)]);
    if (value <= span && value > bestValue) {
      best = i;
      bestValue = value;
    }
  }
  return best;
}

struct GatePlan {
  int noteIndex = 0;
  int noteTicks = 1;
  std::vector<int> tieIndexes;
  bool shortFall = false;
};

GatePlan planGate(int gateTicks) {
  GatePlan plan;
  const int clamped = std::max(1, gateTicks);
  plan.noteIndex = ladderIndexFor(clamped);
  if (plan.noteIndex < 0) {
    plan.noteIndex = static_cast<int>(codec::akao::deltaTimeTable().size()) - 1;
    plan.noteTicks = ladderValue(plan.noteIndex);
    plan.shortFall = true;
    return plan;
  }
  plan.noteTicks = ladderValue(plan.noteIndex);
  int residual = clamped - plan.noteTicks;
  while (residual >= 3) {
    const int index = ladderIndexFor(residual);
    if (index < 0) break;
    plan.tieIndexes.push_back(index);
    residual -= ladderValue(index);
  }
  plan.shortFall = residual != 0;
  return plan;
}

// THE SOURCE TEMPO MAP, in source ticks. Every track's Tempo events are global to the sequence; the
// player starts on its 488 us/tick default until the first event. `uspt` is microseconds per tick
// (tempo / division), exactly `seqp->uspt`.
struct ConkerTempoSegment {
  int tick = 0;
  double uspt = 488.0;
};

[[nodiscard]] std::vector<ConkerTempoSegment> conkerTempoMap(const ConkerSequence& sequence) {
  struct RawTempo {
    int tick = 0;
    int track = 0;
    int order = 0;
    int tempo = 0;
  };
  std::vector<RawTempo> raw;
  for (const ConkerTrack& track : sequence.tracks) {
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      const ConkerEvent& event = track.events[i];
      if (event.kind != ConkerEventKind::Tempo) continue;
      RawTempo tempo;
      tempo.tick = event.tick;
      tempo.track = track.index;
      tempo.order = static_cast<int>(i);
      tempo.tempo = event.tempoMicrosPerQuarter > 0 ? event.tempoMicrosPerQuarter : 500000;
      raw.push_back(tempo);
    }
  }
  std::stable_sort(raw.begin(), raw.end(), [](const RawTempo& a, const RawTempo& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    if (a.track != b.track) return a.track < b.track;
    return a.order < b.order;
  });
  const double division = sequence.division > 0 ? static_cast<double>(sequence.division) : 480.0;
  std::vector<ConkerTempoSegment> map;
  map.push_back(ConkerTempoSegment{0, 488.0});
  for (const RawTempo& tempo : raw) {
    if (tempo.tick < 0) continue;
    const double uspt = static_cast<double>(tempo.tempo) / division;
    if (tempo.tick == map.back().tick) {
      map.back().uspt = uspt;
    } else if (tempo.tick > map.back().tick) {
      map.push_back(ConkerTempoSegment{tempo.tick, uspt});
    }
  }
  return map;
}

[[nodiscard]] double conkerSecondsAtTick(const std::vector<ConkerTempoSegment>& map, int tick) {
  if (tick <= 0 || map.empty()) return 0.0;
  double seconds = 0.0;
  for (std::size_t i = 0; i < map.size(); ++i) {
    const int start = map[i].tick;
    const int end = i + 1 < map.size() ? map[i + 1].tick : tick;
    if (tick <= start) break;
    const int span = std::min(tick, end) - start;
    if (span > 0) seconds += static_cast<double>(span) * map[i].uspt / 1e6;
    if (tick <= end) break;
  }
  return seconds;
}

// The inverse: the source tick whose song time is `seconds`. Used to turn a stream's duration into the
// note's gate on the model's tick grid.
[[nodiscard]] double conkerTickAtSeconds(const std::vector<ConkerTempoSegment>& map, double seconds) {
  if (seconds <= 0.0 || map.empty()) return 0.0;
  double remaining = seconds;
  for (std::size_t i = 0; i < map.size(); ++i) {
    const int start = map[i].tick;
    const bool last = i + 1 >= map.size();
    const double uspt = map[i].uspt > 0.0 ? map[i].uspt : 488.0;
    if (last) return static_cast<double>(start) + remaining * 1e6 / uspt;
    const int span = map[i + 1].tick - start;
    const double segmentSeconds = static_cast<double>(span) * uspt / 1e6;
    if (remaining < segmentSeconds) {
      return static_cast<double>(start) + remaining * 1e6 / uspt;
    }
    remaining -= segmentSeconds;
  }
  return map.back().tick + remaining * 1e6 / (map.back().uspt > 0.0 ? map.back().uspt : 488.0);
}

// The engine's voice gain is LINEAR in velocity (`n_seqplayer.c`: `(tremelo * velocity * envGain) >> 6`),
// so the model's Expression carries the velocity directly (not the EAL square law).
int bakedExpression(int velocity) {
  return clampInt(std::lround(static_cast<double>(clampInt(velocity, 0, 127))), 0, 127);
}

Event makeControl(int tick, std::uint8_t opcode, Category category, const char* mnemonic,
                  std::initializer_list<int> operands) {
  Event event;
  event.tick = tick;
  event.opcode = opcode;
  event.category = category;
  event.mnemonic = mnemonic;
  event.operandBytes = static_cast<std::uint8_t>(operands.size());
  std::size_t index = 0;
  std::int32_t value = 0;
  for (const int operand : operands) {
    if (index < event.raw.size()) {
      event.raw[index] = static_cast<std::uint8_t>(operand & 0xFF);
      value |= static_cast<std::int32_t>(operand & 0xFF) << (8 * static_cast<int>(index));
    }
    ++index;
  }
  event.operand = value;
  event.signedOperand = (value & 0x80) != 0 ? value - 0x100 : value;
  return event;
}

// One track's mapping state. The engine keeps exactly these per channel (`n_seqplayer.c`'s reset).
struct TrackState {
  // The instrument a channel plays before its first program change is the ENGINE's start (`__initFromBank`):
  // instrument 1 on Conker, the first non-null one on the SDK player.
  TrackState() = default;
  explicit TrackState(const ConkerFamilyProfile& family)
      : programByte(family.defaultInstrument), instrument(family.defaultInstrument) {}
  int instrumentMajor = 0;
  int programByte = 1;
  int instrument = 1;
  int bendRange = 200;   // cents
  int channelVolume = 127;
  int channelPan = 64;
  int bendWhole = 0;     // the model's 0xC0 register as last written
  int bendRaw = 0;       // the model's 0xD8 register as last written
  int lastProgram = -1;  // the model's 0xA1 program as last written
  int lastExpression = -1;
  bool reverbOn = false;
  bool noteSeen = false;
};

// The model program a use resolves to: the bank build's `modelProgram`, or -1 when the bank is not built.
int modelProgramFor(const N64BankBuild* build, int useIndex) {
  if (build == nullptr || useIndex < 0 || static_cast<std::size_t>(useIndex) >= build->modelProgram.size()) {
    return -1;
  }
  return build->modelProgram[static_cast<std::size_t>(useIndex)];
}

}  // namespace

void ConkerImportStats::note(std::string text) { diagnostics.push_back(std::move(text)); }

Result<ConkerImport> importConkerSequence(const ConkerSequence& sequence, const ConkerBank& bank,
                                          std::span<const std::uint8_t> samples,
                                          const ConkerImportOptions& options) {
  Result<ConkerImport> result;
  ConkerImport& out = result.value;
  const auto fail = [&result](Code code, std::string message) {
    result.error = Error{code, std::move(message), 0};
    return result;
  };
  if (sequence.division <= 0) return fail(Code::CorruptHeader, "the sequence declares no tick division");
  if (sequence.activeTracks == 0) return fail(Code::NoSequence, "the sequence has no active track");
  for (const ConkerTrack& track : sequence.tracks) {
    for (const ConkerEvent& event : track.events) {
      if (event.kind == ConkerEventKind::NoteOn) ++out.stats.sourceNotes;
      if (event.kind == ConkerEventKind::Tempo) ++out.stats.sourceTempos;
      if (event.kind == ConkerEventKind::LoopStart) ++out.stats.sourceLoopPairs;
    }
  }
  out.stats.sourceTracks = sequence.activeTracks;
  out.stats.sourceDivision = sequence.division;
  const ConkerFamilyProfile& family = familyOf(options);
  out.stats.notePoolSize = family.notePoolSize;  // Conker: `maxVoices = 0x2C` (`n_csplayer.c`)
  out.gameName = family.gameName;
  out.versionText = family.versionText;

  // ---- 0. the tick conversion: the corpus's divisions are exact multiples of the model's 48 ----------
  const double tickScale = 48.0 / static_cast<double>(sequence.division);
  const auto toTicks = [&tickScale](int sourceTicks) {
    return static_cast<int>(std::llround(static_cast<double>(sourceTicks) * tickScale));
  };

  // ---- 1. PASS ONE: every (instrument, key, velocity) the song sounds ---------------------------------
  struct UseKey {
    int instrument = 0;
    int key = 0;
    int velocity = 0;
    [[nodiscard]] bool operator<(const UseKey& other) const noexcept {
      return std::tie(instrument, key, velocity) < std::tie(other.instrument, other.key, other.velocity);
    }
  };
  std::map<UseKey, int> useIndexByKey;
  std::vector<ConkerFxTrack> fxTracks(sequence.tracks.size());
  out.fx.tracks.resize(sequence.tracks.size());
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    fxTracks[t].track = static_cast<int>(t);
    out.fx.tracks[t].track = static_cast<int>(t);
  }
  for (const ConkerTrack& track : sequence.tracks) {
    if (track.events.empty()) continue;
    TrackState state(family);
    for (const ConkerEvent& event : track.events) {
      switch (event.kind) {
        case ConkerEventKind::ProgramChange: {
          state.programByte = clampInt(event.data1, 0, 127);
          const int instrument = (state.instrumentMajor << 7) + state.programByte;
          if (instrument >= 0 && static_cast<std::size_t>(instrument) < bank.instruments.size() &&
              bank.instruments[static_cast<std::size_t>(instrument)].present) {
            state.instrument = instrument;
            const ConkerInstrument& record = bank.instruments[static_cast<std::size_t>(instrument)];
            state.bendRange = record.bendRange;
          }
          break;
        }
        case ConkerEventKind::ControlChange:
          if (event.data1 == kCcInstrumentMajor) {
            state.instrumentMajor = clampInt(event.data2, 0, 127);
          }
          break;
        case ConkerEventKind::NoteOn: {
          if (event.data2 == 0) break;
          const UseKey key{state.instrument, event.data1, event.data2};
          if (useIndexByKey.find(key) == useIndexByKey.end()) {
            ConkerImportUse use;
            use.instrument = key.instrument;
            use.key = key.key;
            use.velocity = key.velocity;
            use.sound = conkerLookupSound(bank, key.instrument, key.key, key.velocity);
            useIndexByKey.emplace(key, static_cast<int>(out.uses.size()));
            out.uses.push_back(use);
          }
          break;
        }
        default:
          break;
      }
    }
  }
  out.stats.bankUses = static_cast<int>(out.uses.size());

  // ---- 1b. THE STREAMED MP3 VOICES (bank 0x16) --------------------------------------------------------
  // The trigger pair lives in the sequence; the audio does not. Every triggered resource the caller
  // supplied is decoded once to PCM and appended to a WORKING COPY of the B1 bank as a raw16 wave, so
  // the ordinary bank builder transcodes it and the ordinary model carries a note at the trigger tick.
  ConkerBank streamBank;
  std::vector<std::uint8_t> streamSamples;
  const ConkerBank* activeBank = &bank;
  std::span<const std::uint8_t> activeSamples = samples;
  std::vector<ConkerMp3Trigger> mp3Triggers;
  if (options.importStreamedAudio) mp3Triggers = conkerMp3Triggers(sequence);
  out.stats.mp3Triggers = static_cast<int>(mp3Triggers.size());
  std::map<int, int> voiceUseByResource;
  bool streamBankReady = false;
  if (!mp3Triggers.empty()) {
    std::map<int, const ConkerMp3Blob*> supplied;
    for (const ConkerMp3Blob& blob : options.mp3Streams) {
      if (supplied.find(blob.resource) == supplied.end()) supplied.emplace(blob.resource, &blob);
    }
    std::map<int, ConkerMp3Pcm> decoded;
    std::set<int> attempted;
    for (const ConkerMp3Trigger& trigger : mp3Triggers) {
      ConkerStreamedVoice voice;
      voice.resource = trigger.resource;
      voice.major = trigger.major;
      voice.minor = trigger.minor;
      voice.triggerSourceTick = trigger.sourceTick;
      voice.triggerTick = toTicks(trigger.sourceTick);
      const auto found = supplied.find(trigger.resource);
      if (found == supplied.end()) {
        ++out.stats.mp3StreamsMissing;
        voice.why = "no stream blob for resource " + std::to_string(trigger.resource);
        out.streamedVoices.push_back(std::move(voice));
        continue;
      }
      if (attempted.find(trigger.resource) == attempted.end()) {
        attempted.insert(trigger.resource);
        auto decodedStream = decodeConkerMp3Stream(found->second->bytes);
        if (decodedStream.ok()) {
          decoded.emplace(trigger.resource, std::move(decodedStream.value));
        } else {
          out.stats.note("streamed audio: resource " + std::to_string(trigger.resource) + ": " +
                         base::codeName(decodedStream.error.code) + ": " + decodedStream.error.detail);
        }
      }
      const auto decodedIt = decoded.find(trigger.resource);
      if (decodedIt == decoded.end()) {
        ++out.stats.mp3StreamsFailed;
        voice.why = "resource " + std::to_string(trigger.resource) + " could not be decoded";
        out.streamedVoices.push_back(std::move(voice));
        continue;
      }
      ++out.stats.mp3StreamsResolved;
      if (voiceUseByResource.find(trigger.resource) == voiceUseByResource.end()) {
        if (!streamBankReady) {
          streamBank = bank;
          streamSamples.assign(samples.begin(), samples.end());
          activeBank = &streamBank;
          streamBankReady = true;
        }
        ConkerMp3Pcm& pcm = decodedIt->second;
        const double sourceRate = pcm.sampleRate > 0 ? static_cast<double>(pcm.sampleRate) : 22050.0;
        const double bankRate =
            streamBank.sampleRate > 0 ? static_cast<double>(streamBank.sampleRate) : 22050.0;
        std::vector<std::int16_t> samplePcm = pcm.pcm;
        if (std::fabs(sourceRate - bankRate) > 0.5) {
          samplePcm = play::resamplePcm(pcm.pcm, sourceRate, bankRate, -1, false);
        }
        const int envIndex = static_cast<int>(streamBank.envelopes.size());
        ConkerEnvelope envelope;
        envelope.attackTime = 0;
        envelope.decayTime = -1;      // hold sentinel: the sample plays at its recorded level
        envelope.releaseTime = 1000;  // 1 ms: a retrigger cuts the previous vocal cleanly
        envelope.attackVolume = 127;
        envelope.decayVolume = 127;
        streamBank.envelopes.push_back(envelope);
        const int keyIndex = static_cast<int>(streamBank.keyMaps.size());
        ConkerKeyMap keyMap;
        keyMap.velocityMin = 0;
        keyMap.velocityMax = 127;
        keyMap.keyMin = 0;
        keyMap.keyMax = 127;
        keyMap.keyBase = 60;
        keyMap.detune = 0;
        streamBank.keyMaps.push_back(keyMap);
        if ((streamSamples.size() & 1u) != 0) streamSamples.push_back(0);
        const int waveIndex = static_cast<int>(streamBank.waves.size());
        ConkerWaveTable wave;
        wave.sampleOffset = static_cast<std::uint32_t>(streamSamples.size());
        wave.sampleBytes = static_cast<std::int32_t>(samplePcm.size() * 2u);
        wave.type = 1;  // AL_RAW16_WAVE: big-endian signed 16-bit PCM, no predictor book
        wave.payloadOffset = wave.sampleOffset;
        wave.payloadBytes = wave.sampleBytes;
        streamBank.waves.push_back(wave);
        for (const std::int16_t value : samplePcm) {
          const std::uint16_t bits = static_cast<std::uint16_t>(value);
          streamSamples.push_back(static_cast<std::uint8_t>((bits >> 8) & 0xFF));
          streamSamples.push_back(static_cast<std::uint8_t>(bits & 0xFF));
        }
        const int soundIndex = static_cast<int>(streamBank.sounds.size());
        ConkerSound sound;
        sound.index = soundIndex;
        sound.instrument = -1;
        sound.envelope = envIndex;
        sound.keyMap = keyIndex;
        sound.wave = waveIndex;
        sound.samplePan = 64;
        sound.sampleVolume = 127;
        streamBank.sounds.push_back(sound);
        ConkerImportUse use;
        use.instrument = -1;
        use.key = 60;
        use.velocity = 127;
        use.sound = soundIndex;
        voiceUseByResource.emplace(trigger.resource, static_cast<int>(out.uses.size()));
        out.uses.push_back(use);
        pcm.sampleRate = static_cast<int>(std::lround(bankRate));
        pcm.frames = static_cast<int>(samplePcm.size());
        pcm.pcm = std::move(samplePcm);
        out.stats.mp3PcmSamples += pcm.frames;
      }
      const ConkerMp3Pcm& pcm = decodedIt->second;
      voice.pcmSamples = pcm.frames;
      voice.sampleRate = pcm.sampleRate;
      voice.durationSeconds = pcm.sampleRate > 0 ? static_cast<double>(pcm.frames) / pcm.sampleRate : 0.0;
      out.streamedVoices.push_back(std::move(voice));
    }
  }
  if (streamBankReady) activeSamples = streamSamples;
  out.stats.bankUses = static_cast<int>(out.uses.size());
  out.stats.mp3BankRows = static_cast<int>(voiceUseByResource.size());

  // ---- 2. the bank -----------------------------------------------------------------------------------
  N64BankBuild bankBuild;
  std::vector<ConkerUse> bankUses;
  bankUses.reserve(out.uses.size());
  for (const ConkerImportUse& use : out.uses) {
    ConkerUse row;
    row.instrument = use.instrument;
    row.key = use.key;
    row.velocity = use.velocity;
    row.sound = use.sound;
    bankUses.push_back(row);
  }
  out.stats.bankBuildAttempted = options.buildBank;
  N64BankOptions bankOptions = options.bank;
  if (bankOptions.songLabel.empty()) {
    bankOptions.songLabel = options.songLabel.empty() ? out.gameName : options.songLabel;
  }
  bool bankBuilt = false;
  if (options.buildBank && !bankUses.empty()) {
    const auto bankStart = std::chrono::steady_clock::now();
    auto built = buildConkerBank(*activeBank, activeSamples, bankUses, bankOptions);
    if (conkerTimingEnabled()) {
      std::fprintf(stderr,
                   "conker timing: buildConkerBank %.1f ms for %zu use(s), %zu articulation(s), %d sample(s)\n",
                   conkerMsSince(bankStart), bankUses.size(),
                   built.ok() ? built->bank.articulations.size() : std::size_t{0},
                   built.ok() ? built->samplesTranscoded : 0);
    }
    if (built.ok() && built->usesResolved > 0) {
      bankBuilt = true;
      for (const std::string& line : built->diagnostics) out.stats.note("bank: " + line);
      out.stats.bankUsesResolved = built->usesResolved;
      out.stats.bankUsesUnresolved = built->usesUnresolved;
      out.stats.bankArticulations = static_cast<int>(built->bank.articulations.size());
      out.stats.bankSamples = built->samplesTranscoded;
      out.stats.bankSourceSampleBytes = static_cast<int>(built->sourceSampleBytes);
      out.stats.bankEncodedSampleBytes = static_cast<int>(built->encodedSampleBytes);
      out.stats.bankLoopedSamples = built->loopedSamples;
      out.stats.bankLoopFitSamples = built->loopFitSamples;
      out.stats.bankLoopDropSamples = built->loopDroppedSamples;
      out.stats.bankWorstSnrDb = built->worstSnrDb;
      out.stats.bankWorstSnrCappedAt100 = built->worstSnrCappedAt100;
      out.stats.bankFitsAram = built->fitsAram;
      out.bank = std::move(built->bank);
      out.nativeBank.samples = std::move(built->nativeSamples);
      // THE FAMILY'S MIX HEADROOM travels with the material, so every renderer of this bank is calibrated
      // (see ConkerFamilyProfile::mixHeadroom: GoldenEye 0.12, measured).
      out.nativeBank.mixHeadroom = family.mixHeadroom;
      out.samples = std::move(built->samples);
      out.instrumentRows = std::move(built->rows);
      bankBuild = std::move(*built);
      out.bankLabel = std::string(family.bankName) + " B1 bank: " +
                      std::to_string(out.stats.bankArticulations) +
                      " row(s), " + std::to_string(out.stats.bankSamples) + " sample(s), " +
                      std::to_string(out.stats.bankEncodedSampleBytes) + " encoded bytes";
    } else if (built.ok()) {
      out.stats.note("bank: built but resolved no use; the song will play with no bank");
      out.bankLabel = std::string(family.bankName) + " B1 bank (EMPTY: the bank build resolved no use)";
    } else {
      out.stats.note("bank: " + std::string(base::codeName(built.error.code)) + ": " + built.error.detail);
      out.bankLabel =
          std::string(family.bankName) + " B1 bank (not built: " + built.error.detail + ")";
    }
  } else if (!options.buildBank) {
    out.stats.note("bank: not built (the caller asked for the model only)");
    out.bankLabel = std::string(family.bankName) + " B1 bank (not built: model-only import)";
  } else {
    out.stats.note("bank: the song sounds no note, so no bank was built");
    out.bankLabel = std::string(family.bankName) + " B1 bank (not built: the song sounds no note)";
  }
  out.hasBank = bankBuilt;
  out.stats.bankBuilt = bankBuilt;

  // ---- 3. PASS TWO: the canonical tracks, with OVERLAPPING NOTES SPLIT INTO VOICES --------------------
  //
  // THE USER'S MEASURED COMPLAINT (2026-11-28, on Rock Solid): "some notes seem to be going quiet when they
  // shouldn't, or notes that should overlap are not (some notes in rock solid sound like they play at the
  // same time) ... we need the notes to play at the same time". The source engine is NOT monophonic per
  // channel: every note-on allocates a voice, and note-off matches (key, channel) among voices that are not
  // already releasing (n_seqplayer.c), so two notes of one channel really do sound together. The canonical
  // model is monophonic PER TRACK, so a channel whose notes overlap must become SEVERAL model tracks - one
  // per voice - exactly as the EAL imports flatten layers (n64_import.h's LayerPolicy).
  //
  // THE SPLIT IS GREEDY, EXACT AND MIDI-SAFE. A note goes on the first voice of its channel whose previous
  // note has finished by this note's tick, so a chord's second note opens a second voice. Nothing is moved or
  // shortened, and every voice is monophonic BY CONSTRUCTION - which is also what keeps a MIDI export of the
  // song correct for players that end an overlapped note early (they never overlap inside one track). Only a
  // song that needs more simultaneous voices than the model has tracks has notes clipped, and that is counted
  // and named (`clippedForTrackCap`) rather than dropped.
  //
  // CHANNEL CONTROL EVENTS GO TO EVERY VOICE of their channel: volume, pan, bend, reverb send and the program
  // are CHANNEL state in the source, so every voice of that channel must carry them or the voices drift apart.
  Sequence& model = out.sequence;
  model.ppqn = codec::akao::kPpqn;
  model.driver = SourceDriver::Akao;
  model.reverbType = 0;
  std::uint64_t trackBits = 0;
  // THE SONG LOOP: the first track that states one (the format's loop markers are track-local, but a song
  // loop is what the model can carry; the extra pairs are counted).
  int loopStartTick = -1;
  int loopEndTick = -1;
  for (const ConkerTrack& track : sequence.tracks) {
    int start = -1;
    for (const ConkerEvent& event : track.events) {
      if (event.kind == ConkerEventKind::LoopStart) {
        start = toTicks(event.tick);
      } else if (event.kind == ConkerEventKind::LoopEnd && start >= 0) {
        const int end = toTicks(event.tick);
        if (end > start) {
          loopStartTick = start;
          loopEndTick = end;
        }
        break;
      }
    }
    if (loopStartTick >= 0) break;
  }
  // THE PHASE LOOPS: a sequence's loop markers are track-local phase points (the boss battle selects
  // which one plays). The model can carry ONE song loop, so emitting the first section as a global loop
  // would make every later section - including the streamed vocal triggers - unreachable. When a vocal
  // trigger lands after that first section, play the linear timeline instead and name why.
  if (out.stats.mp3StreamsResolved > 0 && loopStartTick >= 0 && loopEndTick > 0) {
    bool vocalAfterLoop = false;
    for (const ConkerStreamedVoice& voice : out.streamedVoices) {
      if (voice.triggerTick >= loopEndTick) {
        vocalAfterLoop = true;
        break;
      }
    }
    if (vocalAfterLoop) {
      out.stats.note("streamed audio: the source's phase loop " + std::to_string(loopStartTick) + ".." +
                     std::to_string(loopEndTick) + " is not emitted as a single song loop because vocal "
                     "trigger(s) land after it; the linear timeline plays so the vocals are reachable");
      out.stats.mp3PhaseLoopBypassed = true;
      loopStartTick = -1;
      loopEndTick = -1;
    }
  }

  // One note to place: its model tick, its audible end (the gate), and what it plays.
  //
  // THE LADDER FLOOR IS PART OF THE SPAN. The model's shortest note byte is 4 ticks
  // (`akao::deltaTimeTable()` = {192, 96, 48, 24, 12, 6, 3, 32, 16, 8, 4}), so a source gate shorter than
  // 4 model ticks (common: a 16-tick gate at division 384 is 2 model ticks) CANNOT be shortened to fit - the
  // note sounds 4 ticks whatever the source said. The split therefore assigns voices by the length the note
  // will ACTUALLY sound (`plan.noteTicks + its ties`), not by the wanted gate, or a fast run would put two
  // overlapping notes on one track. The overshoot is counted (`shortGates`) and named.
  struct VoiceNote {
    int tick = 0;
    int endTick = 0;
    int rawTick = 0;      // source start tick before model-grid quantization
    int rawDuration = 0;  // source duration before/after FIFO (channel, key) resolution
    int order = 0;        // the source event index, so same-tick ordering survives
    int key = 0;
    int velocity = 0;
    int useIndex = -1;
    int gateTicks = 1;   // the wanted gate, in model ticks
    int sounding = 1;    // what the model will actually sound (>= the ladder floor)
    bool shortGate = false;
    std::vector<int> tieIndexes;
    int noteIndex = 0;   // the ladder index of the note byte
    int noteTicks = 1;
    // THE SOURCE CHANNEL this note came from: the game's note-off matching is per (channel, key), FIFO.
    int channel = 0;
    // THE CHANNEL PAN AT THIS NOTE'S TICK (0..127, 64 = centre). `__vsPan` (seqplayer.c) adds the SOUND's own
    // `samplePan` to it, so a note's pan is `clamp((channelPan - 64) + samplePan, 0, 127)` - which is why a bank
    // full of panned sounds must not play every voice centred.
    int channelPan = 64;
  };
  // One channel control event, already built, with its place in the source order.
  struct PlannedControl {
    int tick = 0;
    int order = 0;
    Event event;
  };
  const int maxTracks = std::max(1, options.maxTracks);
  int clippedForTrackCap = 0;
  int voicesCreated = 0;
  std::vector<Event> orphanTempoEvents;

  for (const ConkerTrack& source : sequence.tracks) {
    if (source.events.empty()) continue;
    std::vector<PlannedControl> controls;
    std::vector<VoiceNote> notes;
    TrackState state(family);
    int sourceOrder = 0;
    int gateEndOfLastNote = -1;
    (void)gateEndOfLastNote;
    // THE FILTER'S OWN MOVE for the current tick (one per channel per tick): opened by the first CC33/CC34/CC35 at
    // that tick and pushed in tick order, which is what the audio replays. The final state alone is not the lane:
    // `Rock Solid` sweeps the cutoff through the song.
    ConkerFilterMove* filterMoveOpen = nullptr;
    int filterMoveTick = -1;
    for (const ConkerEvent& event : source.events) {
      const int tick = toTicks(event.tick);
      ++sourceOrder;
      filterMoveOpen = nullptr;
      if (event.kind == ConkerEventKind::ControlChange) {
        const int cc = event.data1;
        if (cc == kCcFilterEnable || cc == kCcFilterPitch || cc == kCcFilter11) {
          if (tick != filterMoveTick) {
            ConkerFilterMove move;
            move.tick = tick;
            move.channel = source.index;
            const ConkerFxTrack& channelFx = fxTracks[static_cast<std::size_t>(source.index)];
            move.cc33 = channelFx.filterResonance;
            move.cc34 = channelFx.filterCutoff;
            move.cc35 = channelFx.filterSmoothing;
            out.fx.filterTimeline.push_back(move);
            filterMoveTick = tick;
          }
          filterMoveOpen = &out.fx.filterTimeline.back();
        }
      }
      switch (event.kind) {
        case ConkerEventKind::Tempo: {
          const long long period = std::llround(
              (60000000.0 / static_cast<double>(std::max(1, event.tempoMicrosPerQuarter))) *
              kFf7TempoDivisor);
          PlannedControl planned;
          planned.tick = tick;
          planned.order = sourceOrder;
          planned.event = makeControl(tick, 0xE8, Category::Tempo, "Tempo",
                                      {static_cast<int>(period & 0xFF),
                                       static_cast<int>((period >> 8) & 0xFF)});
          controls.push_back(std::move(planned));
          ++out.stats.tempoEvents;
          break;
        }
        case ConkerEventKind::LoopStart:
        case ConkerEventKind::LoopEnd:
        case ConkerEventKind::EndOfTrack:
          break;
        case ConkerEventKind::ProgramChange: {
          state.programByte = clampInt(event.data1, 0, 127);
          const int instrument = (state.instrumentMajor << 7) + state.programByte;
          if (instrument >= 0 && static_cast<std::size_t>(instrument) < activeBank->instruments.size() &&
              activeBank->instruments[static_cast<std::size_t>(instrument)].present) {
            const ConkerInstrument& record = activeBank->instruments[static_cast<std::size_t>(instrument)];
            state.instrument = instrument;
            state.bendRange = record.bendRange;
            fxTracks[static_cast<std::size_t>(source.index)].instrument = instrument;
            // The engine copies the instrument's volume/pan into the channel at the load.
            if (record.volume != state.channelVolume) {
              state.channelVolume = clampInt(record.volume, 0, 127);
              PlannedControl planned;
              planned.tick = tick;
              planned.order = sourceOrder;
              planned.event = makeControl(tick, 0xA3, Category::Control, "Volume", {state.channelVolume});
              controls.push_back(std::move(planned));
              ++out.stats.volumeEvents;
              ++fxTracks[static_cast<std::size_t>(source.index)].volumeSites;
            }
            if (record.pan != state.channelPan) {
              state.channelPan = clampInt(record.pan, 0, 127);
              PlannedControl planned;
              planned.tick = tick;
              planned.order = sourceOrder;
              planned.event = makeControl(tick, 0xAA, Category::Control, "Pan", {state.channelPan});
              controls.push_back(std::move(planned));
              ++out.stats.panEvents;
              ++fxTracks[static_cast<std::size_t>(source.index)].panSites;
            }
          }
          break;
        }
        case ConkerEventKind::ControlChange: {
          ConkerFxTrack& fx = fxTracks[static_cast<std::size_t>(source.index)];
          const auto pushControl = [&](std::uint8_t opcode, Category category, const char* mnemonic,
                                       std::initializer_list<int> operands) {
            PlannedControl planned;
            planned.tick = tick;
            planned.order = sourceOrder;
            planned.event = makeControl(tick, opcode, category, mnemonic, operands);
            controls.push_back(std::move(planned));
          };
          switch (event.data1) {
            case kCcVolume:
              state.channelVolume = clampInt(event.data2, 0, 127);
              pushControl(0xA3, Category::Control, "Volume", {state.channelVolume});
              ++out.stats.volumeEvents;
              ++fx.volumeSites;
              ++out.fx.volumeSites;
              break;
            case kCcPan:
              state.channelPan = clampInt(event.data2, 0, 127);
              pushControl(0xAA, Category::Control, "Pan", {state.channelPan});
              ++out.stats.panEvents;
              ++fx.panSites;
              ++out.fx.panSites;
              break;
            case kCcInstrumentMajor:
              state.instrumentMajor = clampInt(event.data2, 0, 127);
              break;
            case kCcFxMix: {
              const int send = clampInt(event.data2, 0, 127);
              if (!state.reverbOn && send > 0) {
                pushControl(0xC2, Category::Control, "ReverbOn", {});
                state.reverbOn = true;
                ++out.stats.reverbSendEvents;
              }
              const int depth = static_cast<int>(std::lround(
                  static_cast<double>(send) / 127.0 * static_cast<double>(kPsxReverbDepthFullWet)));
              pushControl(0xEA, Category::Control, "ReverbDepth",
                          {depth & 0xFF, (depth >> 8) & 0xFF});
              ++out.stats.reverbSendEvents;
              fx.reverbSend = send;
              ++fx.reverbSites;
              ++out.fx.reverbSites;
              out.fx.reverbDepthMin = std::min(out.fx.reverbDepthMin, send);
              out.fx.reverbDepthMax = std::max(out.fx.reverbDepthMax, send);
              break;
            }
            case kCcSurround:
              fx.surround = clampInt(event.data2, 0, 127) != 0;
              ++fx.surroundSites;
              ++out.fx.surroundSites;
              break;
            case kCcFilterEnable: {
              // CC33's VALUE IS THE RESONANCE AMOUNT (the decompiled `n_drvrNew.c`'s n_alFxInitlpfilter_mono
              // derives Q = max(amount,10)/10 and the coefficient trim from it): 0 switches the filter off,
              // anything else both enables it and sets its resonance.
              const int previousResonance = fx.filterResonance;
              fx.filterResonance = clampInt(event.data2, 0, 127);
              fx.filterEnabled = fx.filterResonance != 0;
              ++out.fx.filterEnableSites;
              ++fx.filterSites;
              // THE EFFECT RACK'S RESONANCE TAB (2026-11-28): the model carries the command as a `0xE2` control
              // event - the vocabulary the tracker filter introduced - so the lane, its editing and its undo are
              // the same machinery IT uses. One point per CHANGE, not per repeat, so the lane stays readable on a
              // song that sweeps it hundreds of times.
              if (fx.filterResonance != previousResonance) {
                pushControl(akseq::codec::akao::kFilterResonanceOpcode, Category::Control, "FilterResonance",
                            {fx.filterResonance});
              }
              // THE AUDIO'S TIMELINE, not just the final state: `Rock Solid` sweeps the filter through the song,
              // so the moves are recorded at their own tick and the renderer replays them.
              if (filterMoveOpen) filterMoveOpen->cc33 = fx.filterResonance;
              break;
            }
            case kCcFilterPitch: {
              const int previousCutoff = fx.filterCutoff;
              fx.filterCutoff = clampInt(event.data2, 0, 127);
              ++out.fx.filterCutoffSites;
              out.fx.cutoffMin = std::min(out.fx.cutoffMin, fx.filterCutoff);
              out.fx.cutoffMax = std::max(out.fx.cutoffMax, fx.filterCutoff);
              if (filterMoveOpen) filterMoveOpen->cc34 = fx.filterCutoff;
              // THE EFFECT RACK'S CUTOFF TAB: a `0xE1` control event per change. Conker's operand is the engine's
              // own KEY-TRACKED offset (CC34 64 = the sounding note), which is what the lane shows and edits.
              if (fx.filterCutoff != previousCutoff) {
                pushControl(akseq::codec::akao::kFilterCutoffOpcode, Category::Control, "FilterCutoff",
                            {fx.filterCutoff});
              }
              break;
            }
            case kCcFilter11:
              fx.filterSmoothing = clampInt(event.data2, 0, 63);
              ++out.fx.filterSmoothingSites;
              if (filterMoveOpen) filterMoveOpen->cc35 = fx.filterSmoothing;
              break;
            case kCcSustain: ++out.fx.sustainSites; break;
            case kCcPriority:
              fx.priority = clampInt(event.data2, 0, 255);
              ++out.fx.prioritySites;
              out.fx.priorityTimeline.push_back(
                  ConkerPriorityMove{static_cast<std::int32_t>(tick), source.index, fx.priority});
              break;
            case kCcFxBus:
              ++out.fx.fxBusSites;
              // THE SONG'S BUS SELECTION (CC92): recorded so the renderer can feed the bus the music actually
              // names instead of both.
              out.fx.fxBusValue = clampInt(event.data2, 0, 1);
              if (out.fx.fxBusValue == 1) ++out.fx.fxBusOnes;
              break;
            case kCcMp3Major:
            case kCcMp3Trigger: ++out.fx.mp3Sites; break;
            case kCcNotify: ++out.fx.notifySites; break;
            default:
              if (event.data1 >= 252) {
                ++out.fx.fadeSites;
              } else {
                ++out.fx.unmappedSites;
              }
              break;
          }
          break;
        }
        case ConkerEventKind::PitchBend: {
          const int raw = (clampInt(event.data2, 0, 127) << 7) | clampInt(event.data1, 0, 127);
          const double cents =
              static_cast<double>(state.bendRange) * static_cast<double>(raw - 8192) / 8192.0;
          const double semitones = cents / 100.0;
          const int whole = clampInt(static_cast<int>(std::lround(semitones)), -127, 127);
          const double residual = semitones - static_cast<double>(whole);
          const int rawTuning = clampInt(static_cast<int>(std::lround(residual * 128.0 / 12.0)), -128, 127);
          if (whole != state.bendWhole) {
            PlannedControl planned;
            planned.tick = tick;
            planned.order = sourceOrder;
            planned.event = makeControl(tick, 0xC0, Category::Control, "Transpose", {whole & 0xFF});
            controls.push_back(std::move(planned));
            state.bendWhole = whole;
            ++out.stats.bendCarryEvents;
          }
          if (rawTuning != state.bendRaw) {
            PlannedControl planned;
            planned.tick = tick;
            planned.order = sourceOrder;
            planned.event = makeControl(tick, 0xD8, Category::Control, "Tuning", {rawTuning & 0xFF});
            controls.push_back(std::move(planned));
            state.bendRaw = rawTuning;
            ++out.stats.bendCarryEvents;
          }
          ++fxTracks[static_cast<std::size_t>(source.index)].bendSites;
          ++out.fx.bendSites;
          break;
        }
        case ConkerEventKind::NoteOn: {
          if (event.data2 == 0) {
            ++out.stats.velocityZeroNotes;
            break;
          }
          const UseKey key{state.instrument, event.data1, event.data2};
          const auto found = useIndexByKey.find(key);
          const int useIndex = found == useIndexByKey.end() ? -1 : found->second;
          ConkerNoteSite site;
          site.track = source.index;
          site.noteOrdinal = static_cast<int>(notes.size());
          site.useIndex = useIndex;
          out.noteSites.push_back(site);
          if (!activeBank->instruments.empty() &&
              (useIndex < 0 || out.uses[static_cast<std::size_t>(useIndex)].sound < 0)) {
            ++out.stats.unresolvedNotes;
            break;
          }
          if (key.key < 0 || key.key > 127) {
            ++out.stats.suppressedNotes;
            break;
          }
          VoiceNote note;
          note.tick = tick;
          note.rawTick = event.tick;
          note.rawDuration = event.durationTicks;
          note.order = sourceOrder;
          note.key = key.key;
          note.velocity = key.velocity;
          note.useIndex = useIndex;
          note.channel = source.index;
          note.channelPan = state.channelPan;
          notes.push_back(note);
          ++out.stats.notes;
          break;
        }
        default:
          break;
      }
    }
    if (notes.empty()) {
      for (const PlannedControl& control : controls) {
        if (control.event.category == Category::Tempo) orphanTempoEvents.push_back(control.event);
      }
      if (options.mergeEmptyTracks) continue;
    }
    // FIFO (channel, key) NOTE-OFF RESOLUTION (`libultra` `csplayer.c` / `seqplayer.c`):
    // `ALCSPlayer` schedules an `AL_CSP_NOTEOFF_EVT` carrying only `(channel, key)` for each note's duration.
    // `__mapVoice` appends new voices to the tail of `vAllocHead` and `__lookupVoice` matches the oldest
    // non-releasing voice from the head (FIFO). When `midicvt` emits overlapping same-key notes paired LIFO
    // (long outer note followed by short inner notes), hardware releases the oldest voice first so every hit
    // keeps its intended length instead of being cut after 10..114 ticks.
    if (notes.size() > 1) {
      std::array<std::vector<std::size_t>, 128> byKey;
      for (std::size_t i = 0; i < notes.size(); ++i) {
        byKey[static_cast<std::size_t>(notes[i].key)].push_back(i);
      }
      for (const std::vector<std::size_t>& indices : byKey) {
        if (indices.size() <= 1) continue;
        std::deque<std::size_t> active;
        std::priority_queue<std::int64_t, std::vector<std::int64_t>, std::greater<std::int64_t>> pendingOffs;
        for (const std::size_t ni : indices) {
          const std::int64_t start = notes[ni].rawTick;
          while (!pendingOffs.empty() && pendingOffs.top() <= start && !active.empty()) {
            const std::int64_t offTick = pendingOffs.top();
            pendingOffs.pop();
            const std::size_t oldest = active.front();
            active.pop_front();
            notes[oldest].rawDuration =
                static_cast<int>(std::max<std::int64_t>(1, offTick - notes[oldest].rawTick));
          }
          active.push_back(ni);
          if (notes[ni].rawDuration > 0) {
            pendingOffs.push(start + static_cast<std::int64_t>(notes[ni].rawDuration));
          }
        }
        while (!pendingOffs.empty() && !active.empty()) {
          const std::int64_t offTick = pendingOffs.top();
          pendingOffs.pop();
          const std::size_t oldest = active.front();
          active.pop_front();
          notes[oldest].rawDuration =
              static_cast<int>(std::max<std::int64_t>(1, offTick - notes[oldest].rawTick));
        }
      }
    }
    for (VoiceNote& note : notes) {
      note.gateTicks = std::max(1, toTicks(note.rawDuration));
      // The gate plan is computed HERE, once: the split must know the sounding length the model will
      // really have, and the build below uses the same plan.
      const GatePlan plan = planGate(note.gateTicks);
      note.noteIndex = plan.noteIndex;
      note.noteTicks = std::max(1, plan.noteTicks);
      note.tieIndexes = plan.tieIndexes;
      note.shortGate = plan.shortFall;
      int sounding = note.noteTicks;
      for (const int tieIndex : plan.tieIndexes) sounding += ladderValue(tieIndex);
      note.sounding = std::max(1, sounding);
      note.endTick = note.tick + note.sounding;
      if (note.shortGate) ++out.stats.shortGates;
    }
    // THE VOICE ASSIGNMENT (the split): first voice of this channel whose previous note has finished.
    struct Voice {
      int endTick = -1;
      std::size_t lastNote = 0;
      bool hasNote = false;
      std::vector<std::size_t> notes;
    };
    std::vector<Voice> voices;
    for (std::size_t i = 0; i < notes.size(); ++i) {
      const VoiceNote& note = notes[i];
      int chosen = -1;
      for (std::size_t v = 0; v < voices.size(); ++v) {
        if (voices[v].endTick <= note.tick) {
          chosen = static_cast<int>(v);
          break;
        }
      }
      if (chosen < 0) {
        if (static_cast<int>(model.tracks.size()) + static_cast<int>(voices.size()) + 1 <= maxTracks) {
          chosen = static_cast<int>(voices.size());
          voices.push_back(Voice{});
        } else {
          // OUT OF TRACKS: reuse this channel's voice that frees earliest and clip ITS previous note's
          // sounding end to this note's start, so the voice stays monophonic (a MIDI export must never carry
          // two overlapping notes in one track). Counted, never silent.
          std::size_t best = 0;
          for (std::size_t v = 1; v < voices.size(); ++v) {
            if (voices[v].endTick < voices[best].endTick) best = v;
          }
          if (voices.empty()) break;
          if (voices[best].hasNote && voices[best].endTick > note.tick) {
            VoiceNote& previous = notes[voices[best].lastNote];
            if (previous.endTick > note.tick) {
              previous.endTick = std::max(previous.tick + 1, note.tick);
              ++clippedForTrackCap;
            }
          }
          chosen = static_cast<int>(best);
        }
      }
      voices[static_cast<std::size_t>(chosen)].endTick = note.endTick;
      voices[static_cast<std::size_t>(chosen)].lastNote = i;
      voices[static_cast<std::size_t>(chosen)].hasNote = true;
      voices[static_cast<std::size_t>(chosen)].notes.push_back(i);
    }
    const int channelEndTick = std::max(toTicks(source.endTick), 0);
    for (Voice& voice : voices) {
      ++voicesCreated;
      Track track;
      track.offset = source.startOffset;
      TrackState voiceState;
      int lastExpression = -1;
      int lastProgram = -1;
      // The voice pan last written on this track: the game's `__vsPan` is per VOICE, so a note whose sound states
      // its own `samplePan` can differ from its neighbour and needs its own Pan event.
      int lastVoicePan = -1;
      std::uint32_t nextNoteOffset = 0;
      std::vector<std::pair<std::uint32_t, int>> velocityByNoteOffset;
      // The events to order: every channel control (with its source order) plus this voice's notes.
      struct Item {
        int tick = 0;
        int order = 0;
        int sub = 0;  // keeps a note's own Expression/ProgramChange before the note at the same order
        Event event;
      };
      std::vector<Item> items;
      items.reserve(controls.size() + voice.notes.size() * 3);
      for (const PlannedControl& control : controls) {
        Item item;
        item.tick = control.tick;
        item.order = control.order;
        item.sub = 0;
        item.event = control.event;
        items.push_back(std::move(item));
      }
      for (const std::size_t noteIndex : voice.notes) {
        const VoiceNote& note = notes[noteIndex];
        int sub = 0;
        if (options.bakeVelocity && note.velocity != lastExpression) {
          const int expression = bakedExpression(note.velocity);
          if (expression != lastExpression) {
            Item item;
            item.tick = note.tick;
            item.order = note.order;
            item.sub = sub++;
            item.event = makeControl(note.tick, 0xA8, Category::Control, "Expression", {expression});
            items.push_back(std::move(item));
            lastExpression = expression;
            ++out.stats.expressionEvents;
          }
        }
        const int program = modelProgramFor(bankBuilt ? &bankBuild : nullptr, note.useIndex);
        if (program >= 0 && program != lastProgram) {
          Item item;
          item.tick = note.tick;
          item.order = note.order;
          item.sub = sub++;
          item.event = makeControl(note.tick, 0xA1, Category::Control, "ProgramChange", {program});
          items.push_back(std::move(item));
          lastProgram = program;
          ++out.stats.programChanges;
        }
        // THE VOICE'S PAN (the game's `__vsPan`): the channel's pan plus the SOUND's own `samplePan`, clamped to
        // the 0..127 pan byte. Emitted as a Pan control at the note's own tick, so the projection's "last point at
        // or before the note" rule gives that note its own value; only a change is written, so a bank whose sounds
        // are all centred costs nothing.
        int voicePan = note.channelPan;
        if (note.useIndex >= 0 && static_cast<std::size_t>(note.useIndex) < out.uses.size()) {
          const int soundIndex = out.uses[static_cast<std::size_t>(note.useIndex)].sound;
          if (soundIndex >= 0 && static_cast<std::size_t>(soundIndex) < activeBank->sounds.size()) {
            voicePan = clampInt(
                (note.channelPan - 64) + activeBank->sounds[static_cast<std::size_t>(soundIndex)].samplePan, 0,
                127);
          }
        }
        if (voicePan != lastVoicePan) {
          Item item;
          item.tick = note.tick;
          item.order = note.order;
          item.sub = sub++;
          item.event = makeControl(note.tick, 0xAA, Category::Control, "Pan", {voicePan});
          items.push_back(std::move(item));
          lastVoicePan = voicePan;
          ++out.stats.voicePanEvents;
        }
        const int pitchClass = ((note.key % 12) + 12) % 12;
        Item noteItem;
        noteItem.tick = note.tick;
        noteItem.order = note.order;
        noteItem.sub = sub++;
        noteItem.event.opcode = static_cast<std::uint8_t>(pitchClass * 11 + clampInt(note.noteIndex, 0, 10));
        noteItem.event.category = Category::Note;
        noteItem.event.mnemonic = "Note";
        noteItem.event.tick = note.tick;
        noteItem.event.key = note.key;
        noteItem.event.duration = std::max(1, note.noteTicks);
        noteItem.event.deltaTime = noteItem.event.duration;
        noteItem.event.offset = nextNoteOffset;
        // THE SOURCE VELOCITY RIDES THE MODEL EVENT (the Player reads its note velocity from the operand), so
        // the hub/export carry the real accent even when the A8 expression bake is on.
        if (note.velocity > 0) noteItem.event.velocity = clampInt(note.velocity, 1, 127);
        items.push_back(std::move(noteItem));
        if (!options.bakeVelocity) velocityByNoteOffset.emplace_back(nextNoteOffset, note.velocity);
        ++nextNoteOffset;
        int tieTick = note.tick + note.noteTicks;
        for (const int tieIndex : note.tieIndexes) {
          Item tie;
          tie.tick = tieTick;
          tie.order = note.order;
          tie.sub = sub++;
          tie.event.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
          tie.event.category = Category::Tie;
          tie.event.mnemonic = "Tie";
          tie.event.tick = tieTick;
          tie.event.key = note.key;
          tie.event.duration = ladderValue(tieIndex);
          tie.event.deltaTime = tie.event.duration;
          items.push_back(std::move(tie));
          ++out.stats.ties;
          tieTick += tie.event.duration;
        }
      }
      std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.order != b.order) return a.order < b.order;
        return a.sub < b.sub;
      });
      // The track's own end: after the last event it carries.
      int endTick = channelEndTick;
      for (const Item& item : items) {
        int span = item.tick + std::max(0, item.event.duration);
        if (item.event.category == Category::Tie) span = item.tick + item.event.duration;
        endTick = std::max(endTick, span);
      }
      track.events.reserve(items.size() + 3);
      for (Item& item : items) track.events.push_back(std::move(item.event));
      track.events.push_back(makeControl(endTick, 0xA0, Category::End, "End", {}));
      track.endTick = endTick;
      track.reachedEnd = true;
      if (loopStartTick >= 0 && loopEndTick > loopStartTick && loopEndTick <= endTick + 1) {
        track.events.push_back(makeControl(loopStartTick, 0xC8, Category::Loop, "LoopStart", {}));
        track.events.push_back(makeControl(loopEndTick, 0xCA, Category::Loop, "LoopAgain", {}));
        track.loops = true;
        ++out.stats.loops;
      }
      std::stable_sort(track.events.begin(), track.events.end(),
                       [](const Event& a, const Event& b) { return a.tick < b.tick; });
      out.stats.emittedEvents += static_cast<int>(track.events.size());
      if (endTick > 0 && model.tracks.size() < 64) trackBits |= 1ull << model.tracks.size();
      const int modelTrackIndex = static_cast<int>(model.tracks.size());
      for (const auto& entry : velocityByNoteOffset) {
        out.velocities.set(static_cast<std::uint8_t>(modelTrackIndex), entry.first,
                           clampInt(entry.second, edit::NoteVelocities::kMin, edit::NoteVelocities::kMax));
      }
      model.tracks.push_back(std::move(track));
      out.fx.modelTrackChannel.push_back(source.index);
    }
  }
  // ---- 3b. THE STREAMED VOCAL TRACK --------------------------------------------------------------
  // One monophonic track: a note at every carried trigger, playing the stream's PCM at key 60 (the
  // sample's own recorded rate). A later trigger cuts the previous clip, exactly as the game's
  // `mp3_play_file` replaces the running stream.
  if (bankBuilt && !out.streamedVoices.empty()) {
    for (ConkerStreamedVoice& voice : out.streamedVoices) {
      const auto useIt = voiceUseByResource.find(voice.resource);
      if (useIt == voiceUseByResource.end()) {
        if (voice.why.empty()) voice.why = "no bank row was built for this stream";
        continue;
      }
      const int useIndex = useIt->second;
      if (useIndex < 0 || static_cast<std::size_t>(useIndex) >= bankBuild.modelProgram.size() ||
          useIndex >= static_cast<int>(out.samples.size())) {
        voice.why = "the bank builder returned no program for this stream";
        continue;
      }
      voice.program = bankBuild.modelProgram[static_cast<std::size_t>(useIndex)];
      voice.articulation = out.samples[static_cast<std::size_t>(useIndex)].modelProgram;
      if (voice.program < 0) {
        voice.why = "the stream's bank row resolved to no program";
        continue;
      }
      voice.why.clear();
      const std::string label = "MP3 " + std::to_string(voice.resource) + " CC27=" +
                                std::to_string(voice.major) + " CC26=" + std::to_string(voice.minor);
      if (voice.articulation >= 0 &&
          static_cast<std::size_t>(voice.articulation) < out.bank.articulationNames.size()) {
        out.bank.articulationNames[static_cast<std::size_t>(voice.articulation)] = label;
      }
      // The grouping entry for a streamed voice is a single-region extra instrument; give it the
      // same name the row carries so the Instruments tab says which MP3 row it is, not "Instrument -1".
      for (akseq::config::BankInstrumentLayout& layout : out.bank.instrumentLayout) {
        if (layout.regions.size() == 1 &&
            layout.regions.front().articulation == voice.articulation) {
          layout.name = label;
        }
      }
      if (voice.articulation >= 0 &&
          static_cast<std::size_t>(voice.articulation) < out.instrumentRows.size()) {
        out.instrumentRows[static_cast<std::size_t>(voice.articulation)].label = label;
      }
      if (useIndex < static_cast<int>(out.samples.size())) {
        out.samples[static_cast<std::size_t>(useIndex)].label = label;
      }
    }
    const std::vector<ConkerTempoSegment> tempoMap = conkerTempoMap(sequence);
    std::vector<std::size_t> carried;
    for (std::size_t i = 0; i < out.streamedVoices.size(); ++i) {
      ConkerStreamedVoice& voice = out.streamedVoices[i];
      if (voice.program < 0) continue;
      voice.triggerSeconds = conkerSecondsAtTick(tempoMap, voice.triggerSourceTick);
      carried.push_back(i);
    }
    // The next carried trigger cuts this clip; if it shares this tick, the later request wins.
    std::vector<int> gateTicksByVoice(out.streamedVoices.size(), 0);
    for (std::size_t order = 0; order < carried.size(); ++order) {
      ConkerStreamedVoice& voice = out.streamedVoices[carried[order]];
      double nextSeconds = -1.0;
      int nextTick = -1;
      if (order + 1 < carried.size()) {
        const ConkerStreamedVoice& next = out.streamedVoices[carried[order + 1]];
        nextSeconds = next.triggerSeconds;
        nextTick = next.triggerTick;
      }
      if (nextTick >= 0 && nextTick <= voice.triggerTick) {
        voice.why = "superseded by a trigger at the same tick";
        continue;
      }
      voice.gateSeconds = voice.durationSeconds;
      double gateEndSeconds = voice.triggerSeconds + voice.durationSeconds;
      if (nextSeconds >= 0.0 && nextSeconds < gateEndSeconds) {
        gateEndSeconds = nextSeconds;
        voice.cutByNextTrigger = true;
        voice.gateSeconds = std::max(0.0, nextSeconds - voice.triggerSeconds);
      }
      int gateEndTick = toTicks(static_cast<int>(
          std::llround(conkerTickAtSeconds(tempoMap, gateEndSeconds))));
      if (nextTick > voice.triggerTick) gateEndTick = std::min(gateEndTick, nextTick);
      gateTicksByVoice[carried[order]] = std::max(1, gateEndTick - voice.triggerTick);
    }
    // ONE MODEL TRACK PER STREAMED STREAM (the user's ask): each MP3 resource becomes its own named
    // track - its program selects its own bank row/sample - so the Track, Sample and Instrument lists
    // show it and IT/MIDI/SF2 exports carry it as an ordinary instrument and notes.
    std::vector<int> resourceOrder;
    std::map<int, std::vector<std::size_t>> notesByResource;
    for (const std::size_t index : carried) {
      if (gateTicksByVoice[index] <= 0) continue;
      const int resource = out.streamedVoices[index].resource;
      if (notesByResource.find(resource) == notesByResource.end()) resourceOrder.push_back(resource);
      notesByResource[resource].push_back(index);
    }
    const int neededTracks = static_cast<int>(resourceOrder.size());
    if (neededTracks > 0 && static_cast<int>(model.tracks.size()) + neededTracks <= maxTracks) {
      for (const int resource : resourceOrder) {
        const int trackIndex = static_cast<int>(model.tracks.size());
        Track vocal;
        vocal.offset = 0;
        std::vector<Event> items;
        int lastProgram = -1;
        int nextNoteOffset = 0;
        int endTick = 0;
        for (const std::size_t voiceIndex : notesByResource[resource]) {
          ConkerStreamedVoice& voice = out.streamedVoices[voiceIndex];
          const int gateTicks = gateTicksByVoice[voiceIndex];
          const GatePlan plan = planGate(gateTicks);
          if (voice.program != lastProgram) {
            items.push_back(makeControl(voice.triggerTick, 0xA1, Category::Control, "ProgramChange",
                                        {voice.program}));
            lastProgram = voice.program;
            ++out.stats.programChanges;
          }
          Event note;
          note.opcode = static_cast<std::uint8_t>(plan.noteIndex);  // key 60's pitch class is 0
          note.category = Category::Note;
          note.mnemonic = "Note";
          note.tick = voice.triggerTick;
          note.key = 60;
          note.duration = std::max(1, plan.noteTicks);
          note.deltaTime = note.duration;
          note.velocity = 127;
          note.offset = nextNoteOffset++;
          items.push_back(note);
          ++out.stats.notes;
          ++out.stats.mp3Notes;
          ++out.stats.mp3ClipsCarried;
          int tieTick = voice.triggerTick + note.duration;
          for (const int tieIndex : plan.tieIndexes) {
            Event tie;
            tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
            tie.category = Category::Tie;
            tie.mnemonic = "Tie";
            tie.tick = tieTick;
            tie.key = 60;
            tie.duration = ladderValue(tieIndex);
            tie.deltaTime = tie.duration;
            items.push_back(tie);
            ++out.stats.ties;
            tieTick += tie.duration;
          }
          endTick = std::max(endTick, tieTick);
          voice.modelTrack = trackIndex;
          voice.carried = true;
        }
        if (!items.empty()) {
          std::stable_sort(items.begin(), items.end(),
                           [](const Event& a, const Event& b) { return a.tick < b.tick; });
          vocal.events = std::move(items);
          vocal.events.push_back(makeControl(endTick, 0xA0, Category::End, "End", {}));
          vocal.endTick = endTick;
          vocal.reachedEnd = true;
          out.stats.emittedEvents += static_cast<int>(vocal.events.size());
          if (endTick > 0 && model.tracks.size() < 64) trackBits |= 1ull << model.tracks.size();
          model.tracks.push_back(std::move(vocal));
          out.fx.modelTrackChannel.push_back(-1);
          ++out.stats.mp3Tracks;
        }
      }
    } else if (neededTracks > 0) {
      out.stats.note("streamed audio: " + std::to_string(neededTracks) +
                     " vocal stream track(s) could not be carried: the model's track ceiling (" +
                     std::to_string(maxTracks) + ") is reached");
      for (const std::size_t index : carried) {
        if (out.streamedVoices[index].why.empty()) {
          out.streamedVoices[index].why = "model track ceiling reached";
        }
      }
    } else if (!carried.empty()) {
      out.stats.note("streamed audio: " + std::to_string(carried.size()) +
                     " trigger(s) superseded by a same-tick trigger");
    }
  }
  if (model.tracks.empty()) {
    // A sequence can hold a track with no notes at all (a jingle that only fires an engine message). The
    // model still has to be well formed, so it gets ONE empty track that ends where the source does: an
    // import that refused here would make a whole title unopenable over a silent song.
    Track empty;
    empty.endTick = toTicks(sequence.lengthTicks);
    empty.reachedEnd = true;
    empty.events.push_back(makeControl(empty.endTick, 0xA0, Category::End, "End", {}));
    trackBits |= 1ull;
    model.tracks.push_back(std::move(empty));
    out.stats.note("model: the source carries no note at all; one empty track was emitted so the model is "
                   "well formed");
  }
  if (!orphanTempoEvents.empty() && !model.tracks.empty()) {
    Track& conductor = model.tracks.front();
    int added = 0;
    for (const Event& tempoEv : orphanTempoEvents) {
      bool duplicate = false;
      for (const Event& existing : conductor.events) {
        if (existing.category == Category::Tempo && existing.tick == tempoEv.tick &&
            existing.operand == tempoEv.operand) {
          duplicate = true;
          break;
        }
      }
      if (!duplicate) {
        conductor.events.push_back(tempoEv);
        conductor.endTick = std::max(conductor.endTick, tempoEv.tick);
        ++out.stats.emittedEvents;
        ++added;
      }
    }
    if (added > 0) {
      std::stable_sort(conductor.events.begin(), conductor.events.end(), [](const Event& a, const Event& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        return (a.category == Category::End) < (b.category == Category::End);
      });
    }
  }
  model.trackBits = trackBits;
  model.noteCount = static_cast<std::size_t>(out.stats.notes);
  out.stats.tracks = static_cast<int>(model.tracks.size());
  out.stats.voicesCreated = voicesCreated;
  out.stats.clippedForTrackCap = clippedForTrackCap;
  out.stats.loopStartTick = loopStartTick;
  out.stats.loopEndTick = loopEndTick;
  // The length at the source's tempo map, from the tempo that is in force at the song's start.
  int tempoMicros = 500000;
  for (const ConkerTrack& track : sequence.tracks) {
    for (const ConkerEvent& event : track.events) {
      if (event.kind == ConkerEventKind::Tempo) {
        tempoMicros = std::max(1, event.tempoMicrosPerQuarter);
        break;
      }
    }
    break;
  }
  int longestTicks = 0;
  for (const Track& track : model.tracks) longestTicks = std::max(longestTicks, track.endTick);
  // THE LENGTH AT THE OPENING TEMPO. `longestTicks` is in the MODEL's grid (48 ticks per quarter, `model.ppqn`);
  // `sequence.division` is the COMPACT stream's own division (384 = 48 x 8). Dividing model ticks by the compact
  // division made every song's stated length EIGHT TIMES TOO SHORT - Intro Eye printed "10.869 s" for a song the
  // plan measures at 86.96 s (the user's "the notation ... is getting cut short" figure when read off this line).
  const double modelPpqn = static_cast<double>(model.ppqn > 0 ? model.ppqn : codec::akao::kPpqn);
  out.stats.sequenceSeconds = static_cast<double>(longestTicks) * static_cast<double>(tempoMicros) / modelPpqn / 1e6;
  model.reverbType = static_cast<std::uint16_t>(out.fx.reverbSites > 0 ? options.targetReverbType : 0);
  // ---- 4. the report ------------------------------------------------------------------------------
  out.fx.tracks = std::move(fxTracks);
  out.stats.note(std::string("source: ") + family.sourceName + ", division " +
                 std::to_string(sequence.division) +
                 " ticks/quarter, " + std::to_string(sequence.activeTracks) + " active track(s), " +
                 std::to_string(out.stats.sourceNotes) + " note-on");
  out.stats.note("timing: " + std::to_string(out.stats.tempoEvents) + " tempo point(s) on the model's 48 "
                 "ticks/quarter grid, " + std::to_string(out.stats.notes) + " note(s), " +
                 std::to_string(out.stats.ties) + " tie(s); " +
                 std::to_string(out.stats.sequenceSeconds).substr(0, 6) + " s at the opening tempo");
  out.stats.note("players: linear velocity -> 0xA8 Expression (" +
                 std::to_string(out.stats.expressionEvents) + " site(s)), " +
                 std::to_string(out.stats.volumeEvents) + " volume and " +
                 std::to_string(out.stats.panEvents) + " pan event(s), " +
                 std::to_string(out.stats.voicePanEvents) + " voice pan(s) from the sounds' own samplePan, " +
                 std::to_string(out.stats.fifoRegatedNotes) + " note(s) re-gated by the game's FIFO note-off match, " +
                 std::to_string(out.stats.bendCarryEvents) + " pitch-register write(s) from " +
                 std::to_string(out.fx.bendSites) + " bend site(s)");
  if (out.fx.reverbSites > 0) {
    out.stats.note("reverb: CC91 carried as 0xC2 ReverbOn + 0xEA ReverbDepth on the '" +
                   std::to_string(options.targetReverbType) + "' preset (send " +
                   std::to_string(out.fx.reverbDepthMin) + ".." + std::to_string(out.fx.reverbDepthMax) +
                   " of 127)");
  }
  if (out.fx.filterEnableSites + out.fx.filterCutoffSites + out.fx.filterSmoothingSites > 0) {
    out.stats.note("filter: the per-voice low-pass has no model home; carried in the import's effect table "
                   "only (CC33 " + std::to_string(out.fx.filterEnableSites) + ", CC34 " +
                   std::to_string(out.fx.filterCutoffSites) + " site(s) spanning cutoff " +
                   std::to_string(out.fx.cutoffMin) + ".." + std::to_string(out.fx.cutoffMax) + " of 127, CC35 " +
                   std::to_string(out.fx.filterSmoothingSites) + ")");
  }
  if (out.fx.surroundSites + out.fx.sustainSites + out.fx.prioritySites + out.fx.fxBusSites +
          out.fx.notifySites + out.fx.fadeSites + out.fx.unmappedSites >
      0) {
    out.stats.note("not carried: surround " + std::to_string(out.fx.surroundSites) + ", sustain " +
                   std::to_string(out.fx.sustainSites) + ", priority " + std::to_string(out.fx.prioritySites) +
                   ", aux-bus " + std::to_string(out.fx.fxBusSites) + ", engine notify " +
                   std::to_string(out.fx.notifySites) +
                   ", fades " + std::to_string(out.fx.fadeSites) + ", unmapped CC " +
                   std::to_string(out.fx.unmappedSites) + " site(s)");
  }
  if (out.stats.mp3Triggers > 0) {
    out.stats.note("streamed audio: " + std::to_string(out.stats.mp3Triggers) + " trigger(s), " +
                   std::to_string(out.stats.mp3StreamsResolved) + " resolved stream(s), " +
                   std::to_string(out.stats.mp3ClipsCarried) + " clip(s) carried on " +
                   std::to_string(out.stats.mp3Tracks) + " vocal track(s), " +
                   std::to_string(out.stats.mp3PcmSamples) + " PCM frame(s); " +
                   std::to_string(out.stats.mp3StreamsMissing) + " missing, " +
                   std::to_string(out.stats.mp3StreamsFailed) + " failed");
  }
  if (out.stats.loopStartTick >= 0) {
    out.stats.note("loop: ticks " + std::to_string(out.stats.loopStartTick) + ".." +
                   std::to_string(out.stats.loopEndTick) + " on " + std::to_string(out.stats.loops) +
                   " track(s) (" + std::to_string(out.stats.sourceLoopPairs) + " source marker(s))");
  } else if (out.stats.mp3PhaseLoopBypassed) {
    out.stats.note("loop: phase loop markers are not emitted as one song loop; the linear timeline plays so "
                   "the streamed vocal triggers stay reachable");
  } else {
    out.stats.note("loop: the sequence states no loop pair");
  }
  if (out.stats.unresolvedNotes > 0) {
    out.stats.note("unresolved: " + std::to_string(out.stats.unresolvedNotes) +
                   " note(s) matched no bank sound and sound nothing (the engine would too)");
  }
  if (out.stats.velocityZeroNotes > 0) {
    out.stats.note("velocity: " + std::to_string(out.stats.velocityZeroNotes) +
                   " note-on(s) with velocity 0 are note-offs in this dialect and emit nothing");
  }
  if (out.stats.programChanges == 0 && out.hasBank) {
    out.stats.note("program: no 0xA1 was emitted (the bank built but no note resolved to a program)");
  }
  return result;
}

Result<ConkerImport> importConkerSequence(std::span<const std::uint8_t> sequenceBytes,
                                          const ConkerBank& bank, std::span<const std::uint8_t> samples,
                                          const ConkerImportOptions& options) {
  auto decoded = decodeConkerSequence(sequenceBytes);
  if (!decoded.ok()) {
    Result<ConkerImport> refused;
    refused.error = decoded.error;
    return refused;
  }
  return importConkerSequence(*decoded, bank, samples, options);
}

Result<ConkerImport> importConkerSequenceSet(const N64SetImage& set, const ConkerImportOptions& options) {
  const auto importStart = std::chrono::steady_clock::now();
  const auto failSet = [](Code code, std::string message) {
    Result<ConkerImport> result;
    result.error = Error{code, std::move(message), 0};
    return result;
  };
  const auto control = set.blob(N64BlobKind::ConkerControl, 0);
  // A PLAIN bank file is ONE blob (the SDK's own `instruments.ctl`): it is its own external data.
  const bool plain = options.bankPointers == ConkerBankPointers::PlainOffsets ||
                     options.bankPointers == ConkerBankPointers::PlainOffsetsDirect ||
                     options.bankPointers == ConkerBankPointers::PlainOffsetsAtBase ||
                     options.bankPointers == ConkerBankPointers::BanjoTooieFlat;
  const auto external = plain ? control : set.blob(N64BlobKind::Soundfont, 0);
  const auto samples = set.blob(N64BlobKind::SampleBank, 0);
  const bool hasBankBlobs = !control.empty() && !external.empty() && !samples.empty();
  const int sequenceCount = static_cast<int>(set.blobCount(N64BlobKind::Sequence));
  if (sequenceCount <= 0) {
    return failSet(Code::NoSequence, "the set image carries no Sequence blob");
  }
  if (options.sequenceIndex < 0 || options.sequenceIndex >= sequenceCount) {
    return failSet(Code::UnsupportedValue,
                   "sequence index " + std::to_string(options.sequenceIndex) + " is outside the set's " +
                       std::to_string(sequenceCount) + " Sequence blob(s)");
  }
  const auto sequenceBytes = set.blob(N64BlobKind::Sequence, options.sequenceIndex);
  if (sequenceBytes.empty()) {
    return failSet(Code::TooSmall,
                   "Sequence blob " + std::to_string(options.sequenceIndex) + " is empty");
  }
  // THE SONG THE ENGINE PLAYS (`options.expandLoops`): every counted loop expanded and every pattern loop
  // unrolled to the song loop, with the facts kept for the report.
  ConkerLoopFacts loopFacts;
  Result<ConkerSequence> sequence = decodeConkerSequence(sequenceBytes, 100000, options.sequenceLayout);
  if (options.expandLoops) {
    sequence = expandConkerLoops(sequenceBytes, &loopFacts, options.sequenceLayout);
  }
  if (!sequence.ok()) {
    Result<ConkerImport> refused;
    refused.error = Error{
        sequence.error.code,
        "Sequence blob " + std::to_string(options.sequenceIndex) + ": " + sequence.error.detail,
        sequence.error.offset};
    return refused;
  }
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: sequence decode/expand %.1f ms\n", conkerMsSince(importStart));
  }
  ConkerBank emptyBank;
  std::optional<ConkerBank> parsedBank;
  if (hasBankBlobs) {
    const auto bankStart = std::chrono::steady_clock::now();
    auto bank = parseConkerBank(control, external, samples, options.bankPointers);
    if (!bank.ok()) {
      Result<ConkerImport> refused;
      refused.error = Error{bank.error.code,
                            "the set's B1 bank could not be parsed: " + bank.error.detail,
                            bank.error.offset};
      return refused;
    }
    if (conkerTimingEnabled()) {
      std::fprintf(stderr, "conker timing: parseConkerBank %.1f ms\n", conkerMsSince(bankStart));
    }
    parsedBank = std::move(*bank);
  }
  // THE STREAMED VOICES the generation step carried in `ConkerMp3` blobs: each payload is a 4-byte
  // resource id plus the original bank-0x16 stream. Spans point into the set image, which outlives
  // this call.
  std::vector<ConkerMp3Blob> mp3Blobs;
  {
    int mp3Index = 0;
    for (const N64SetBlob& blob : set.blobs) {
      if (blob.kind != N64BlobKind::ConkerMp3) continue;
      const auto payload = set.blob(N64BlobKind::ConkerMp3, mp3Index++);
      auto parsedBlob = parseConkerMp3Blob(payload);
      if (!parsedBlob.ok()) {
        return failSet(Code::CorruptHeader, "the set's ConkerMp3 blob " + std::to_string(mp3Index - 1) +
                                                " is malformed: " + parsedBlob.error.detail);
      }
      mp3Blobs.push_back(parsedBlob.value);
    }
  }
  ConkerImportOptions importOptions = options;
  if (!hasBankBlobs) importOptions.buildBank = false;
  if (importOptions.mp3Streams.empty()) {
    importOptions.mp3Streams = std::span<const ConkerMp3Blob>(mp3Blobs);
  }
  auto imported = importConkerSequence(
      *sequence, hasBankBlobs ? *parsedBank : emptyBank,
      hasBankBlobs ? samples : std::span<const std::uint8_t>{}, importOptions);
  if (!imported.ok()) return imported;
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: importConkerSequenceSet total %.1f ms\n",
                 conkerMsSince(importStart));
  }
  if (!hasBankBlobs) {
    imported->stats.note("bank: not built (standalone USF/set carries no ConkerControl/SampleBank payload)");
    imported->bankLabel = std::string(familyOf(options).bankName) + " bank (absent in standalone USF)";
  }
  imported->loopFacts = std::move(loopFacts);
  for (const std::string& line : imported->loopFacts.diagnostics) imported->stats.note(line);
  imported->gameName = set.sourceName.empty() ? familyOf(options).gameName : set.sourceName;
  std::string sequenceName;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind == N64BlobKind::Sequence && blob.name.size() > 0) {
      // blobs are in table order; find the index-th Sequence blob's name
    }
  }
  std::size_t seen = 0;
  for (const N64SetBlob& blob : set.blobs) {
    if (blob.kind != N64BlobKind::Sequence) continue;
    if (seen++ != static_cast<std::size_t>(options.sequenceIndex)) continue;
    sequenceName = blob.name;
    break;
  }
  if (!sequenceName.empty()) {
    imported->stats.note("sequence: blob " + std::to_string(options.sequenceIndex) + " '" + sequenceName + "' (" +
                         std::to_string(sequenceBytes.size()) + " byte(s))");
  }
  imported->stats.bankUses = imported->stats.bankUses;  // kept for the report
  return imported;
}

Result<ConkerImport> importConkerSequenceSet(std::span<const std::uint8_t> setImageBytes,
                                             const ConkerImportOptions& options) {
  auto parsed = parseSetImage(setImageBytes);
  if (!parsed.ok()) {
    Result<ConkerImport> refused;
    refused.error = parsed.error;
    return refused;
  }
  return importConkerSequenceSet(*parsed, options);
}

Result<ConkerImport> importConkerSound(const ConkerBank& bank, std::span<const std::uint8_t> samples,
                                       const ConkerSoundImportOptions& options) {
  const auto failSound = [](Code code, std::string message) {
    Result<ConkerImport> result;
    result.error = Error{code, std::move(message), 0};
    return result;
  };
  if (options.sound < 0 || static_cast<std::size_t>(options.sound) >= bank.sounds.size()) {
    return failSound(Code::UnsupportedValue,
                     "sound index " + std::to_string(options.sound) + " is outside the bank's " +
                         std::to_string(bank.sounds.size()) + " sound(s)");
  }
  const ConkerSound& sound = bank.sounds[static_cast<std::size_t>(options.sound)];
  const ConkerKeyMap* keyMap =
      sound.keyMap >= 0 && static_cast<std::size_t>(sound.keyMap) < bank.keyMaps.size()
          ? &bank.keyMaps[static_cast<std::size_t>(sound.keyMap)]
          : nullptr;
  // THE NOTE: the caller's family law when it states one (`options.noteKey`, the SFX engine's rate), else the
  // sequence player's keyBase.
  const int key = options.noteKey >= 0 ? std::clamp(options.noteKey, 0, 127)
                                      : (keyMap != nullptr ? std::clamp(keyMap->keyBase, 0, 127) : 60);
  const int velocity = std::clamp(options.velocity, 1, 127);
  // The bank first: the model's 0xA1 operand is the build's own program number.
  std::vector<ConkerUse> uses;
  ConkerUse use;
  use.instrument = 0;
  use.key = key;
  use.velocity = velocity;
  use.sound = options.sound;
  uses.push_back(use);
  N64BankBuild build;
  if (options.buildBank) {
    N64BankOptions bankOptions = options.bank;
    if (bankOptions.songLabel.empty()) bankOptions.songLabel = "Conker sound " + std::to_string(options.sound);
    auto built = buildConkerBank(bank, samples, uses, bankOptions);
    if (!built.ok()) {
      return failSound(built.error.code, "Conker sound " + std::to_string(options.sound) + ": " +
                                             built.error.detail);
    }
    build = std::move(*built);
  }
  // The document: one track - tempo, the sound's 0xA1 program, the note, the end.
  ConkerImport out;
  out.gameName = "Conker's Bad Fur Day";
  out.versionText = "Conker BFD (N64 compact MIDI)";
  out.stats.sourceTracks = 1;
  out.stats.sourceNotes = 1;
  out.stats.sourceTempos = 1;
  out.stats.sourceDivision = 384;
  out.stats.notePoolSize = 44;
  out.stats.bankUses = 1;
  out.stats.bankBuildAttempted = options.buildBank;
  out.stats.bankBuilt = options.buildBank && build.usesResolved > 0;
  out.hasBank = out.stats.bankBuilt;
  if (out.hasBank) {
    for (const std::string& line : build.diagnostics) out.stats.note("bank: " + line);
    out.stats.bankUsesResolved = build.usesResolved;
    out.stats.bankUsesUnresolved = build.usesUnresolved;
    out.stats.bankArticulations = static_cast<int>(build.bank.articulations.size());
    out.stats.bankSamples = build.samplesTranscoded;
    out.stats.bankSourceSampleBytes = static_cast<int>(build.sourceSampleBytes);
    out.stats.bankEncodedSampleBytes = static_cast<int>(build.encodedSampleBytes);
    out.stats.bankLoopedSamples = build.loopedSamples;
    out.stats.bankFitsAram = build.fitsAram;
    out.bank = std::move(build.bank);
    out.nativeBank.samples = std::move(build.nativeSamples);
    out.samples = std::move(build.samples);
    out.instrumentRows = std::move(build.rows);
    out.bankLabel = "Conker B1 bank: 1 row, " + std::to_string(out.stats.bankEncodedSampleBytes) +
                    " encoded bytes";
  } else {
    out.stats.note("bank: not built for this sound");
    out.bankLabel = "Conker B1 bank (not built)";
  }
  const int program = out.stats.bankBuilt ? build.modelProgram.empty() ? -1 : build.modelProgram.front() : -1;
  Sequence& model = out.sequence;
  model.ppqn = codec::akao::kPpqn;
  model.driver = SourceDriver::Akao;
  model.reverbType = 0;
  Track track;
  const long long period =
      std::llround((60000000.0 / 500000.0) * kFf7TempoDivisor);  // 120 BPM, the documented default
  track.events.push_back(makeControl(0, 0xE8, Category::Tempo, "Tempo",
                                     {static_cast<int>(period & 0xFF),
                                      static_cast<int>((period >> 8) & 0xFF)}));
  if (program >= 0) {
    track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", {program}));
    out.stats.programChanges = 1;
  }
  // THE SOUND'S OWN WET FRACTION, when the family carries one (`snd.c`'s fxmix parameter): the same pair a
  // song's CC91 becomes, so the effect runs through the game's aux bus exactly as the music does.
  if (options.reverbSend > 0) {
    const int send = std::clamp(options.reverbSend, 0, 127);
    const int depth = static_cast<int>(std::lround(static_cast<double>(send) / 127.0 *
                                                   static_cast<double>(kPsxReverbDepthFullWet)));
    track.events.push_back(makeControl(0, 0xC2, Category::Control, "ReverbOn", {}));
    track.events.push_back(
        makeControl(0, 0xEA, Category::Control, "ReverbDepth", {depth & 0xFF, (depth >> 8) & 0xFF}));
    out.stats.reverbSendEvents += 2;
    out.fx.reverbSites += 1;
    out.fx.reverbDepthMin = send;
    out.fx.reverbDepthMax = send;
  }
  const int gateTicks = std::max(1, options.gateTicks);
  const GatePlan plan = planGate(gateTicks);
  const int pitchClass = ((key % 12) + 12) % 12;
  Event note;
  note.tick = 0;
  note.opcode = static_cast<std::uint8_t>(pitchClass * 11 + clampInt(plan.noteIndex, 0, 10));
  note.category = Category::Note;
  note.mnemonic = "Note";
  note.key = key;
  note.duration = std::max(plan.noteTicks, 1);
  note.deltaTime = note.duration;
  track.events.push_back(note);
  ++out.stats.notes;
  int tieTick = note.tick + note.duration;
  for (const int tieIndex : plan.tieIndexes) {
    Event tie;
    tie.tick = tieTick;
    tie.opcode = static_cast<std::uint8_t>(0x84 + clampInt(tieIndex, 0, 10));
    tie.category = Category::Tie;
    tie.mnemonic = "Tie";
    tie.key = key;
    tie.duration = ladderValue(tieIndex);
    tie.deltaTime = tie.duration;
    track.events.push_back(tie);
    ++out.stats.ties;
    tieTick += tie.duration;
  }
  track.events.push_back(makeControl(gateTicks, 0xA0, Category::End, "End", {}));
  track.endTick = gateTicks;
  track.reachedEnd = true;
  out.stats.emittedEvents = static_cast<int>(track.events.size());
  out.stats.tracks = 1;
  model.tracks.push_back(std::move(track));
  model.trackBits = 1ull;
  model.noteCount = 1;
  out.stats.tempoEvents = 1;
  // The same grid law as a song's length: model ticks over the MODEL's ticks per quarter.
  out.stats.sequenceSeconds = static_cast<double>(gateTicks) * 500000.0 /
                              static_cast<double>(model.ppqn > 0 ? model.ppqn : codec::akao::kPpqn) / 1e6;
  out.stats.note("sound: bank record " + std::to_string(options.sound) + ", wave " +
                 std::to_string(sound.wave) + ", key " + std::to_string(key) +
                 (options.noteKey >= 0 ? " (the family's effect-engine pitch: the note that reproduces the"
                                         " engine's rate)"
                                       : " (the sound's keyBase: it plays at its recorded rate)") +
                 ", velocity " + std::to_string(velocity) + ", gate " + std::to_string(gateTicks) + " tick(s)" +
                 (options.reverbSend > 0 ? ", send " + std::to_string(options.reverbSend) + "/127" : ""));
  out.stats.note("instrument 0 carries no usable key map (the records' key_map is degenerate), which is why "
                 "this route selects the sound by index - the engine's own selection");
  return Result<ConkerImport>{std::move(out), Error{}};
}

std::string conkerFxReport(const ConkerFxUsage& usage, const ConkerFxParameters* reverb) {
  std::ostringstream out;
  out << "Conker effects: " << usage.tracks.size() << " track(s)\n";
  out << "  carried: volume " << usage.volumeSites << " site(s), pan " << usage.panSites
      << ", pitch bend " << usage.bendSites << ", reverb send " << usage.reverbSites << " (CC91 "
      << usage.reverbDepthMin << ".." << usage.reverbDepthMax << " of 127)\n";
  out << "  per-voice low-pass: enable " << usage.filterEnableSites << " site(s) (CC33), cutoff "
      << usage.filterCutoffSites << " (CC34 " << usage.cutoffMin << ".." << usage.cutoffMax
      << " of 127, 64 = centre), smoothing " << usage.filterSmoothingSites << " (CC35)\n";
  out << "  routing: surround " << usage.surroundSites << " site(s) (CC65), aux bus " << usage.fxBusSites
      << " (CC92)\n";
  out << "  counted only: sustain " << usage.sustainSites << ", priority " << usage.prioritySites
      << ", MP3 trigger " << usage.mp3Sites << ", engine notify " << usage.notifySites << ", fades "
      << usage.fadeSites << ", unmapped CC " << usage.unmappedSites << "\n";
  if (reverb != nullptr) {
    for (int bus = 0; bus < 2; ++bus) {
      const ConkerFxBus& channels = reverb->bus[bus];
      out << "  reverb bus " << bus << ": " << channels.sectionCount << " section(s) on a "
          << channels.lengthSamples << "-sample delay line\n";
      for (std::size_t i = 0; i < channels.sections.size(); ++i) {
        const ConkerFxSection& section = channels.sections[i];
        out << "    section " << i << ": " << section.inputSamples << " -> " << section.outputSamples
            << ", feedback " << section.feedback << "/16384, feed-forward " << section.feedforward
            << "/16384, gain " << section.gain << "/16384";
        if (section.chorusRate != 0) {
          out << ", chorus rate " << section.chorusRate << " depth " << section.chorusGain;
        }
        if (section.lowpassCutoff != 0) out << ", low-pass " << section.lowpassCutoff << "/32768";
        out << "\n";
      }
    }
  } else {
    out << "  reverb unit: not supplied (the caller has no ROM to read the game's parameters from)\n";
  }
  for (const ConkerFxTrack& track : usage.tracks) {
    if (track.volumeSites == 0 && track.panSites == 0 && track.bendSites == 0 &&
        track.reverbSites == 0 && track.filterSites == 0 && track.surroundSites == 0) {
      continue;
    }
    out << "  track " << track.track << " (instrument " << track.instrument << "): volume "
        << track.volume << ", pan " << track.pan << ", reverb send " << track.reverbSend << ", filter "
        << (track.filterEnabled ? "on" : "off") << " at cutoff " << track.filterCutoff;
    if (track.filterEnabled) out << " (resonance " << track.filterResonance << ", smoothing " << track.filterSmoothing << ")";
    if (track.surround) out << ", surround";
    out << "\n";
  }
  return out.str();
}

void fillN64ImportFromConker(N64Import& out, ConkerImport&& in) {
  out.sequence = std::move(in.sequence);
  out.bank = std::move(in.bank);
  out.nativeBank = std::move(in.nativeBank);
  out.samples = std::move(in.samples);
  out.instrumentRows = std::move(in.instrumentRows);
  out.velocities = std::move(in.velocities);
  out.abi = MmlAbiId::Conker;
  out.bankLabel = std::move(in.bankLabel);
  out.versionText = std::move(in.versionText);
  out.gameName = std::move(in.gameName);
  out.hasBank = in.hasBank;
  out.notePoolSize = in.stats.notePoolSize;
  out.programArtIds.assign(out.bank.articulations.size(), -1);
  for (std::size_t i = 0; i < in.samples.size(); ++i) {
    const int art = in.samples[i].modelProgram;
    if (art >= 0 && static_cast<std::size_t>(art) < out.programArtIds.size()) {
      out.programArtIds[static_cast<std::size_t>(art)] = static_cast<int>(i);
    }
  }
  out.stats.keptTracks = in.stats.tracks;
  out.stats.notes = in.stats.notes;
  out.stats.ties = in.stats.ties;
  out.stats.emittedEvents = in.stats.emittedEvents;
  out.stats.tempoEvents = in.stats.tempoEvents;
  out.stats.volumeEvents = in.stats.volumeEvents;
  out.stats.expressionEvents = in.stats.expressionEvents;
  out.stats.panEvents = in.stats.panEvents;
  out.stats.reverbSendEvents = in.stats.reverbSendEvents;
  out.stats.programChanges = in.stats.programChanges;
  out.stats.pitchBendEvents = in.fx.bendSites;
  out.stats.bendCarryEvents = in.stats.bendCarryEvents;
  out.stats.priorityEvents = in.fx.prioritySites;
  out.stats.filterEvents =
      in.fx.filterEnableSites + in.fx.filterCutoffSites + in.fx.filterSmoothingSites;
  out.stats.unmappedEvents = in.fx.unmappedSites;
  out.stats.loops = in.stats.loops;
  out.stats.sequenceSeconds = in.stats.sequenceSeconds;
  out.stats.bankBuildAttempted = in.stats.bankBuildAttempted;
  out.stats.bankBuilt = in.hasBank;
  out.stats.bankRecords = 1;  // one B1 bank file
  out.stats.bankUses = in.stats.bankUses;
  out.stats.bankUsesResolved = in.stats.bankUsesResolved;
  out.stats.bankUsesUnresolved = in.stats.bankUsesUnresolved;
  out.stats.bankArticulations = in.stats.bankArticulations;
  out.stats.bankSamples = in.stats.bankSamples;
  out.stats.bankSourceSampleBytes = in.stats.bankSourceSampleBytes;
  out.stats.bankEncodedSampleBytes = in.stats.bankEncodedSampleBytes;
  out.stats.bankLoopedSamples = in.stats.bankLoopedSamples;
  out.stats.bankLoopFitSamples = in.stats.bankLoopFitSamples;
  out.stats.bankLoopDroppedSamples = in.stats.bankLoopDropSamples;
  out.stats.bankWorstSnrDb = in.stats.bankWorstSnrDb;
  out.stats.bankWorstSnrCappedAt100 = in.stats.bankWorstSnrCappedAt100;
  out.stats.bankFitsAram = in.stats.bankFitsAram;
  for (const std::string& line : in.stats.diagnostics) out.stats.note(line);
}

}  // namespace akseq::codec::n64
