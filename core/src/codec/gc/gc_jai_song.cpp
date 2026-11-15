// Akao Sequencer — JAI v1 bank/sequence -> hub song. See gc_jai_song.h.
#include "akseq/codec/gc/gc_jai_song.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <unordered_map>

namespace akseq::codec::gc {
namespace {

std::string sampleId(const JaiWaveInfo& wave) {
  return "jai:" + std::to_string(wave.wsysId) + ":" + wave.awFile + "#" + std::to_string(wave.awId) + "." +
         std::to_string(wave.waveId);
}

struct WaveKey {
  std::uint32_t wsysId = 0;
  std::uint16_t awId = 0;
  std::uint16_t waveId = 0;
  bool operator<(const WaveKey& other) const {
    if (wsysId != other.wsysId) return wsysId < other.wsysId;
    if (awId != other.awId) return awId < other.awId;
    return waveId < other.waveId;
  }
};

float clampLevel(float value) { return std::clamp(value, 0.0F, 1.0F); }

}  // namespace

Result<JaiSong> buildJaiSong(const JaiAaf& aaf, const JaiSequence& sequence, const JaiAwProvider& awProvider) {
  JaiSong song;
  std::unordered_map<std::uint32_t, const JaiBank*> banks;
  for (const auto& bank : aaf.banks) banks[bank.aafId] = &bank;
  // A bank's velocity region names the WAVE-SYSTEM id (the bank's own wsys id) and a wave index within that
  // system; the WSYS C-DF ids are LOCAL to each `.aw` group, so the bank index is built from the wave order
  // across the system's groups.
  std::map<std::pair<std::uint32_t, std::uint32_t>, const JaiWaveInfo*> waves;
  std::map<std::uint32_t, std::uint32_t> waveCounts;
  for (const auto& wave : aaf.waves) waves[{wave.wsysId, waveCounts[wave.wsysId]++}] = &wave;

  // Decoded wave cache: key -> native sample index in the material.
  std::map<WaveKey, std::size_t> nativeIndex;
  std::map<std::string, std::vector<std::uint8_t>> awCache;
  std::map<std::uint32_t, std::size_t> instrumentIndex;  // (aafId << 8 | program) -> schedule instrument index
  std::size_t missingWaves = 0;
  std::size_t missingInstruments = 0;

  const auto resolveInstrument = [&](std::uint16_t bankId, std::uint16_t program) -> std::string {
    const std::uint32_t key = (static_cast<std::uint32_t>(bankId) << 8) | program;
    const auto known = instrumentIndex.find(key);
    if (known != instrumentIndex.end()) return song.score.instruments[known->second].id;
    const auto bankIt = banks.find(bankId);
    if (bankIt == banks.end()) {
      ++missingInstruments;
      song.report.push_back("bank " + std::to_string(bankId) + " is not in the init container");
      return {};
    }
    const JaiBank& bank = *bankIt->second;
    if (program >= kJaiInstrumentCount || !bank.instruments[program].present) {
      ++missingInstruments;
      song.report.push_back("bank " + std::to_string(bankId) + " has no instrument " + std::to_string(program));
      return {};
    }
    const JaiInstrument& source = bank.instruments[program];
    akseq::hub::HubInstrument instrument;
    instrument.id = "jai:" + std::to_string(bankId) + ":program" + std::to_string(program);
    instrument.name = "JAI bank " + std::to_string(bankId) + " program " + std::to_string(program);
    instrument.kind = source.percussion ? akseq::hub::HubInstrument::Kind::Drum
                                        : akseq::hub::HubInstrument::Kind::Melodic;
    int previousMaxKey = -1;
    for (const auto& region : source.regions) {
      if (region.keys.empty()) continue;
      for (const auto& velocity : region.keys) {
        const auto waveIt = waves.find({bank.wsysId, velocity.waveId});
        if (waveIt == waves.end()) {
          ++missingWaves;
          song.report.push_back("bank " + std::to_string(bankId) + " program " + std::to_string(program) +
                                " names aw " + std::to_string(velocity.awId) + " wave " +
                                std::to_string(velocity.waveId) + ", which its wave system lacks");
          continue;
        }
        const JaiWaveInfo& wave = *waveIt->second;
        const WaveKey waveKey{wave.wsysId, wave.awId, wave.waveId};
        auto native = nativeIndex.find(waveKey);
        if (native == nativeIndex.end()) {
          auto cached = awCache.find(wave.awFile);
          if (cached == awCache.end()) {
            auto bytes = awProvider(wave.awFile);
            if (!bytes.ok()) {
              ++missingWaves;
              song.report.push_back("cannot read " + wave.awFile + ": " + bytes.error.detail);
              continue;
            }
            cached = awCache.emplace(wave.awFile, std::vector<std::uint8_t>(bytes.value.begin(), bytes.value.end()))
                         .first;
          }
          auto pcm = decodeJaiWave(wave, cached->second);
          if (!pcm.ok()) {
            ++missingWaves;
            song.report.push_back("cannot decode " + wave.awFile + ": " + pcm.error.detail);
            continue;
          }
          play::GcNativeSample sample;
          sample.id = sampleId(wave);
          sample.pcm = std::move(pcm.value);
          sample.looped = wave.looped;
          sample.loopStart = wave.loopStart;
          sample.loopEnd = wave.loopEnd;
          sample.sampleRate = static_cast<std::uint32_t>(wave.sampleRate > 0 ? wave.sampleRate : 32000.0F);
          sample.rootKey = wave.baseKey;
          native = nativeIndex.emplace(waveKey, song.material.samples.size()).first;
          song.material.samples.push_back(std::move(sample));

          akseq::hub::HubSample hubSample;
          hubSample.id = sampleId(wave);
          hubSample.name = wave.awFile;
          hubSample.encoding = "pcm_s16";
          hubSample.sampleRate = static_cast<std::uint32_t>(wave.sampleRate > 0 ? wave.sampleRate : 32000.0F);
          hubSample.rootKey = wave.baseKey;
          hubSample.loop.start = wave.loopStart;
          hubSample.loop.end = wave.loopEnd;
          hubSample.loop.repeat = wave.looped;
          song.score.samples.push_back(std::move(hubSample));
        }
        akseq::hub::HubRegion hubRegion;
        hubRegion.lowKey = source.percussion ? region.maxKey : previousMaxKey + 1;
        hubRegion.highKey = region.maxKey;
        hubRegion.sample = song.material.samples[native->second].id;
        hubRegion.volume = clampLevel(velocity.volume > 0.0F ? velocity.volume : 1.0F);
        hubRegion.pitchRatio =
            (velocity.pitch >= 0.5F && velocity.pitch <= 2.0F) ? velocity.pitch : 1.0F;
        instrument.regions.push_back(std::move(hubRegion));
        if (source.percussion) {
          akseq::hub::HubDrumRecord drum;
          drum.key = region.maxKey;
          drum.sample = instrument.regions.back().sample;
          drum.relUnityKey = wave.baseKey;
          drum.volume = static_cast<int>(std::lround(clampLevel(velocity.volume) * 100.0F));
          instrument.drumRecords.push_back(std::move(drum));
        }
        break;
      }
      if (!source.percussion) previousMaxKey = region.maxKey;
    }
    if (instrument.regions.empty()) {
      ++missingInstruments;
      song.report.push_back("bank " + std::to_string(bankId) + " program " + std::to_string(program) +
                            " resolved no region");
      return {};
    }
    instrumentIndex.emplace(key, song.score.instruments.size());
    song.score.instruments.push_back(std::move(instrument));
    return song.score.instruments[instrumentIndex[key]].id;
  };

  // Resolve every note's instrument first (this builds the material/instruments), then the tracks.
  for (const auto& track : sequence.tracks) {
    for (const auto& note : track.notes) resolveInstrument(note.bank, note.program);
  }

  const std::int32_t timebase = sequence.timebase != 0 ? sequence.timebase : 48;
  const double tempo = sequence.tempo != 0 ? sequence.tempo : 120.0;
  song.score.provenance.sourceDriver = "gc";
  song.score.provenance.sourceName = "JAI v1";
  song.score.timing.ticksPerQuarter = timebase;
  song.score.timing.tempoMap.push_back({.tick = 0, .bpm = tempo});
  song.score.timing.meterMap.push_back({.tick = 0, .numerator = 4, .denominator = 4});
  std::int32_t lengthTicks = 0;
  std::size_t notes = 0;
  for (const auto& source : sequence.tracks) {
    if (source.notes.empty()) continue;
    akseq::hub::HubTrack track;
    track.id = source.id;
    track.name = "JAI track " + std::to_string(source.id);
    std::string currentInstrument;
    bool percussion = false;
    for (const auto& note : source.notes) {
      akseq::hub::HubNote out;
      out.startTick = static_cast<std::int32_t>(note.startTick);
      out.durationTicks = static_cast<std::int32_t>(std::max<std::uint32_t>(1, note.durationTicks));
      out.pitch = note.pitch;
      out.velocity = static_cast<double>(note.velocity) / 127.0;
      const std::string instrumentId = resolveInstrument(note.bank, note.program);
      if (instrumentId != currentInstrument) {
        track.programs.push_back({.tick = out.startTick, .program = note.program, .instrumentId = instrumentId});
        currentInstrument = instrumentId;
      }
      const auto bankIt = banks.find(note.bank);
      if (bankIt != banks.end() && note.program < kJaiInstrumentCount &&
          bankIt->second->instruments[note.program].percussion) {
        percussion = true;
      }
      lengthTicks = std::max(lengthTicks, out.startTick + out.durationTicks);
      track.notes.push_back(std::move(out));
      ++notes;
    }
    track.voiceKind = percussion ? "percussion" : "melodic";
    for (const auto& control : source.controls) {
      if (control.type == 0) {
        track.controls.push_back({.tick = static_cast<std::int32_t>(control.tick),
                                  .param = akseq::hub::HubLevelParam::Volume,
                                  .value = clampLevel(control.value),
                                  .fadeTicks = static_cast<int>(control.durationTicks)});
      } else if (control.type == 2) {
        track.controls.push_back({.tick = static_cast<std::int32_t>(control.tick),
                                  .param = akseq::hub::HubLevelParam::ReverbSend,
                                  .value = clampLevel(control.value),
                                  .fadeTicks = static_cast<int>(control.durationTicks)});
      } else if (control.type == 3) {
        track.controls.push_back({.tick = static_cast<std::int32_t>(control.tick),
                                  .param = akseq::hub::HubLevelParam::Pan,
                                  .value = std::clamp(control.value * 2.0F - 1.0F, -1.0F, 1.0F),
                                  .fadeTicks = static_cast<int>(control.durationTicks)});
      }
    }
    track.endTick = static_cast<std::int32_t>(source.endTick);
    lengthTicks = std::max(lengthTicks, track.endTick);
    song.score.tracks.push_back(std::move(track));
  }
  song.score.timing.lengthTicks = lengthTicks;
  song.schedule = play::scheduleFromHub(song.score);
  song.report.push_back("JAI song: tempo " + std::to_string(sequence.tempo) + ", timebase " +
                        std::to_string(sequence.timebase) + ", " + std::to_string(song.score.tracks.size()) +
                        " track(s), " + std::to_string(notes) + " note(s), " +
                        std::to_string(song.material.samples.size()) + " sample(s), " +
                        std::to_string(song.score.instruments.size()) + " instrument(s), " +
                        std::to_string(missingWaves) + " missing wave(s), " +
                        std::to_string(missingInstruments) + " missing instrument(s)");
  return {.value = std::move(song)};
}

}  // namespace akseq::codec::gc
