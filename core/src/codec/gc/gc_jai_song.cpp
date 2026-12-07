// Akao Sequencer — JAI v1 bank/sequence -> hub song. See gc_jai_song.h.
#include "akseq/codec/gc/gc_jai_song.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <unordered_map>

namespace akseq::codec::gc {
namespace {

std::string sampleId(const JaiWaveInfo& wave) {
  return "jai:" + std::to_string(wave.wsysId) + ":" + wave.awFile + "#" + std::to_string(wave.awId) + "." +
         std::to_string(wave.waveId);
}

// The native-sample cache key. Two wave systems can hold different waves with the same (wsys id, aw id, wave id)
// in the early-JAI containers (all their systems share one id), so the system ordinal is part of the key.
struct WaveKey {
  std::uint32_t systemIndex = 0;
  std::uint32_t wsysId = 0;
  std::uint16_t awId = 0;
  std::uint16_t waveId = 0;
  bool operator<(const WaveKey& other) const {
    if (systemIndex != other.systemIndex) return systemIndex < other.systemIndex;
    if (wsysId != other.wsysId) return wsysId < other.wsysId;
    if (awId != other.awId) return awId < other.awId;
    return waveId < other.waveId;
  }
};

double clampLevel(double value) { return std::clamp(value, 0.0, 1.0); }

}  // namespace

Result<JaiSong> buildJaiSong(const JaiAaf& aaf, const JaiSequence& sequence, const JaiAwProvider& awProvider) {
  // REFUSE DATA THAT IS NOT A SEQUENCE (2026-11-21). A file that never sets tempo/timebase is not a JAS sequence:
  // every real cue writes both with 0xFD/0xFE from its root track. Without this guard a mis-extracted or
  // non-sequence file parses into a handful of accidental notes over an enormous tick range, and the editor built
  // a song that reported hundreds of measures and loop points that never ended - the user's "a bunch of loop points
  // on screen, this song is playing up to like 345 measures which is odd". The same guard rejects a cue whose
  // length is implausible even at a valid tempo, which is what a desynchronised walk produces.
  if (sequence.tempo == 0 || sequence.timebase == 0) {
    return {.error = {.code = Code::UnsupportedValue,
                      .detail = "this is not a JAS sequence (no tempo/timebase in its root track); the file is "
                                "probably mis-extracted, truncated or not a sequence at all"}};
  }
  const double seconds =
      static_cast<double>(sequence.lengthTicks) * 60.0 / (static_cast<double>(sequence.tempo) * static_cast<double>(sequence.timebase));
  if (seconds > 3600.0) {
    return {.error = {.code = Code::UnsupportedValue,
                      .detail = "this sequence runs for " + std::to_string(static_cast<long long>(seconds)) +
                                " seconds at its own tempo, which no cue does; the descriptor walk is probably "
                                "desynchronised"}};
  }
  JaiSong song;
  std::unordered_map<std::uint32_t, const JaiBank*> banks;
  // A SEQUENCE NAMES A BANK BY THE IBNK HEADER ID (its wave-system id), not the AAF record id: the reference
  // keys its bank map from the IBNK header field. Keying by the record id read the wrong bank for most ids
  // (e.g. d_wind bank 61 -> wsys 232 instead of wsys 61), which is the wrong-sample report.
  for (const auto& bank : aaf.banks) banks[bank.wsysId] = &bank;
  // A bank's velocity region names the WAVE-SYSTEM id (the bank's own wsys id) and a wave index within that
  // system; the WSYS C-DF ids are LOCAL to each `.aw` group, so the bank index is built from the wave order
  // across the system's groups. THIS POSITIONAL INDEX IS ONLY CORRECT WHILE a system's C-DF order equals its entry
  // order, which is why the early-JAI path below does not use it.
  std::map<std::pair<std::uint32_t, std::uint32_t>, const JaiWaveInfo*> waves;
  std::map<std::pair<std::uint32_t, std::uint32_t>, const JaiWaveInfo*> wavesById;
  std::map<std::uint32_t, std::uint32_t> waveCounts;
  std::set<std::uint32_t> systemIds;
  for (const auto& wave : aaf.waves) {
    waves[{wave.wsysId, waveCounts[wave.wsysId]++}] = &wave;
    wavesById.emplace(std::make_pair(wave.wsysId, static_cast<std::uint32_t>(wave.waveId)), &wave);
    systemIds.insert(wave.wsysId);
  }
  // THE EARLY JAI CONTAINER: A BANK'S SAMPLES COME FROM THE WAVE SYSTEM ITS AAF RECORD ID NAMES
  // (2026-11-19, docs/194 §194.18). The user, after the first sample fix: "the samples were all like 'unh unh yeah
  // yeah yeah yeah yeah!'" — the music banks were reading the SOUND-EFFECT/VOICE archive. Measured on Super Mario
  // Sunshine's msound.aaf:
  //   * the container holds THREE wave systems in AAF order — w1stLoad_0.aw (5 waves), w2ndLoad_0.aw (1,034 waves:
  //     sound effects and character voices), wScene_0..21.aw (641 waves: the instruments);
  //   * every bank's velocity region names (aw id 0, wave id), and that wave id is a TABLE KEY, not a list
  //     position: the engine's JASWSParser fills `setWaveInfo(index, low_half_of_C-DF, info)` and
  //     JASBasicWaveBank's `getWaveHandle(id)` indexes `mWaveTable[id]`, sized from the largest id in the container;
  //   * the banks' AAF record ids are 0, 1 and 2 — the game's own wave-bank numbering (`MSound::loadGroupWave`
  //     and `MSound::loadWave` use wave bank 2 for the scene/BGM groups, whose global group 0x10 is
  //     wScene_16.aw). Bank 0's 138 wave ids are covered by wScene_0.aw EXACTLY (138/138, and by no other single
  //     group), bank 3's five ids are exactly w1stLoad's 0..4, and the SE banks' ids run to 1031 (only w2ndLoad's
  //     space). The instrument bank cannot be resolved from the SE archive — that is what played the voices.
  // So when the container offers exactly ONE wave-system id, a bank's wave numbers are looked up in the wave system
  // its AAF record id selects (0 -> first system, 1 -> second, 2 -> third), keyed by wave id. Inside a multi-group
  // system (the scene banks) the FIRST group that owns an id wins, so the base instrument group stays authoritative
  // and later groups only fill ids it lacks. A container with several wave-system ids (Wind Waker, Twilight
  // Princess) keeps the positional path untouched.
  struct WaveSystem {
    // BY WAVE ID: the pre-2026-11 rule, kept as the fallback. It is LOSSY when one system holds several `aw`
    // groups whose wave ids overlap (every Galaxy-generation container numbers each group from 0), because the
    // first group wins every id and the later groups become unreachable.
    std::map<std::uint16_t, const JaiWaveInfo*> byWaveId;
    // BY (AW, WAVE): what a wave region actually names. Measured 2026-11-19 on Luigi's Mansion, whose ONE wave
    // system holds LuiSec0_0.aw, LuiSec1_0.aw, LuiSec2_0.aw and LuiSe2_0.aw: bank 6 names `aw 2 wave 101`, id 101
    // exists only in that group, and the id-only map made every one of the song's instruments unresolvable
    // ("0 sample(s), 6124 missing wave(s)") even though the archive holds all 1030 waves.
    std::map<std::uint32_t, const JaiWaveInfo*> byAwWave;
    std::size_t waveCount = 0;
    std::string groupSummary;
  };
  std::map<std::uint32_t, WaveSystem> waveSystems;
  for (const auto& wave : aaf.waves) {
    WaveSystem& system = waveSystems[wave.systemIndex];
    ++system.waveCount;
    const auto id = static_cast<std::uint16_t>(wave.waveId);
    if (system.byWaveId.find(id) == system.byWaveId.end()) system.byWaveId[id] = &wave;
    const std::uint32_t awWaveKey = (static_cast<std::uint32_t>(wave.awId & 0xFFFF) << 16) | id;
    if (system.byAwWave.find(awWaveKey) == system.byAwWave.end()) system.byAwWave[awWaveKey] = &wave;
    if (system.groupSummary.find(wave.awFile) == std::string::npos) {
      if (!system.groupSummary.empty()) system.groupSummary += ", ";
      system.groupSummary += wave.awFile;
    }
  }
  const bool earlyJai = systemIds.size() == 1;
  std::map<std::uint16_t, std::uint32_t> bankWaveSystem;  // bank id -> chosen wave system (early JAI only)
  const auto waveSystemForBank = [&](std::uint16_t bankId, const JaiBank& bank) -> std::uint32_t {
    const auto known = bankWaveSystem.find(bankId);
    if (known != bankWaveSystem.end()) return known->second;
    // THE BANK'S OWN WAVE BANK, from its AAF record id; when that id names no system, the system that covers most
    // of the bank's wave ids.
    std::uint32_t chosen = 0xFFFFFFFFu;
    if (waveSystems.find(bank.aafId) != waveSystems.end()) chosen = bank.aafId;
    std::size_t covered = 0;
    std::size_t addressed = 0;
    for (const auto& instrument : bank.instruments) {
      for (const auto& region : instrument.regions) {
        for (const auto& velocity : region.keys) {
          ++addressed;
          const WaveSystem& scoring = waveSystems[chosen == 0xFFFFFFFFu ? 0 : chosen];
          const std::uint32_t scoringKey =
              (static_cast<std::uint32_t>(velocity.awId & 0xFFFF) << 16) |
              static_cast<std::uint16_t>(velocity.waveId);
          covered += (scoring.byAwWave.count(scoringKey) != 0 ||
                      scoring.byWaveId.count(static_cast<std::uint16_t>(velocity.waveId)) != 0)
                         ? 1
                         : 0;
        }
      }
    }
    if (chosen == 0xFFFFFFFFu) {
      std::size_t best = 0;
      for (const auto& [index, system] : waveSystems) {
        std::size_t hits = 0;
        for (const auto& instrument : bank.instruments) {
          for (const auto& region : instrument.regions) {
            for (const auto& velocity : region.keys) {
              hits += system.byWaveId.count(static_cast<std::uint16_t>(velocity.waveId)) != 0 ? 1 : 0;
            }
          }
        }
        if (hits > best) {
          best = hits;
          chosen = index;
          covered = hits;
        }
      }
    }
    if (chosen == 0xFFFFFFFFu) chosen = waveSystems.empty() ? 0 : waveSystems.begin()->first;
    bankWaveSystem[bankId] = chosen;
    const WaveSystem& system = waveSystems[chosen];
    song.report.push_back("bank " + std::to_string(bankId) + " (record id " + std::to_string(bank.aafId) +
                          "): samples from wave system " + std::to_string(chosen) + " \"" + system.groupSummary +
                          "\" (" + std::to_string(system.waveCount) + " wave(s)); " + std::to_string(covered) + "/" +
                          std::to_string(addressed) + " wave ids land there");
    return chosen;
  };
  // Resolve one velocity region's wave. Positional for a multi-system container (its banks carry a usable
  // wave-system id); by wave id inside the bank's own wave system for the early-JAI container.
  const auto resolveWave = [&](std::uint16_t bankId, const JaiBank& bank,
                               const JaiVelocityRegion& velocity) -> const JaiWaveInfo* {
    // THE REGION NAMES ITS WAVE SYSTEM (2026-11-19, Luigi's Mansion). A JAI v1 wave region carries `aw` and `wave`, and
    // in every early-JAI container measured so far the `aw` value IS the wave system's id: Super Mario Sunshine's scene
    // `aw` files and Luigi's Mansion's `LuiSec0_0.aw`/`LuiSec1_0.aw`/`LuiSec2_0.aw`/`LuiSe2_0.aw` (system ids 0, 1, 2
    // and 8), and EACH SYSTEM NUMBERS ITS WAVES FROM 0, so ids collide across systems.
    //
    // LM's banks say `wsysId = 6`, which is not a system at all, and the old lookup was `(bank.wsysId, waveId)` - so
    // `bank 6 program 50 names aw 2 wave 101` failed for every region and the song imported with 0 samples, 0
    // instruments and 6,124 missing waves while the archive held all 1,030. The order below resolves by the pair the
    // region itself names first, then the bank's own system, then the bank's chosen system by wave id alone (the
    // pre-2026-11 rule, kept so a container whose regions all say `aw 0` still resolves as it did).
    const std::uint16_t waveId = static_cast<std::uint16_t>(velocity.waveId);
    if (earlyJai) {
      const WaveSystem& system = waveSystems[waveSystemForBank(bankId, bank)];
      const std::uint32_t awWaveKey = (static_cast<std::uint32_t>(velocity.awId & 0xFFFF) << 16) | waveId;
      if (const auto exact = system.byAwWave.find(awWaveKey); exact != system.byAwWave.end()) return exact->second;
      if (const auto legacy = system.byWaveId.find(waveId); legacy != system.byWaveId.end()) return legacy->second;
      return nullptr;
    }
    // Match by C-DF WaveID first (the engine's JASWSParser keys mWaveTable by the low 16 bits of each C-DF
    // entry, not by list position; in Luigi's Mansion WSYS 1/2 have 100% non-identity C-DF order).
    if (const auto namedById = wavesById.find({static_cast<std::uint32_t>(velocity.awId), waveId});
        namedById != wavesById.end()) {
      return namedById->second;
    }
    if (const auto ownById = wavesById.find({static_cast<std::uint32_t>(bank.wsysId), waveId});
        ownById != wavesById.end()) {
      return ownById->second;
    }
    if (const auto named = waves.find({static_cast<std::uint32_t>(velocity.awId), waveId}); named != waves.end()) {
      return named->second;
    }
    if (const auto own = waves.find({static_cast<std::uint32_t>(bank.wsysId), waveId}); own != waves.end()) {
      return own->second;
    }
    return nullptr;
  };

  // Decoded wave cache: key -> native sample index in the material.
  std::map<WaveKey, std::size_t> nativeIndex;
  std::map<std::string, std::vector<std::uint8_t>> awCache;
  std::map<std::uint32_t, std::size_t> instrumentIndex;  // (aafId << 8 | program) -> schedule instrument index
  std::size_t missingWaves = 0;
  std::size_t missingInstruments = 0;
  // THE ADSR LANES (2026-11-19, docs/194 §194.18): each instrument's volume oscillator is fitted once, and a lane is
  // emitted at every program change that names it - the same projection the v2 import makes. The user's "notes stop
  // instantly" was the absence of exactly this: no instrument carried an envelope into the hub.
  std::map<std::string, GcAdsr> instrumentEnvelopes;
  std::size_t instrumentsWithoutEnvelope = 0;
  std::size_t envelopeLanes = 0;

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
        const JaiWaveInfo* const resolved = resolveWave(bankId, bank, velocity);
        if (resolved == nullptr) {
          ++missingWaves;
          song.report.push_back("bank " + std::to_string(bankId) + " program " + std::to_string(program) +
                                " names aw " + std::to_string(velocity.awId) + " wave " +
                                std::to_string(velocity.waveId) + ", which its wave system lacks");
          continue;
        }
        const JaiWaveInfo& wave = *resolved;
        const WaveKey waveKey{wave.systemIndex, wave.wsysId, static_cast<std::uint16_t>(wave.awId),
                              static_cast<std::uint16_t>(wave.waveId)};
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
        // THE PERCUSSION KEY'S OWN SCALARS (2026-11-19, docs/194 §194.19). A PER2 key carries a volume at +0x00 and
        // a PITCH MULTIPLIER at +0x04 (frequency ratios: 0.707 = six semitones down, 1.26 = four up; measured on
        // bank 0's drum programs 228-230). The projection used only the velocity region's scalars, so every drum
        // whose key states a tuning played at the wave's own root - the user's "the timpani sounds lower than
        // normal" (t_boss.com) and the yoshi-mix kit's high drums (k_dolpic.com). The ratios compose.
        double regionVolume = static_cast<double>(velocity.volume > 0.0F ? velocity.volume : 1.0F);
        // THE VELOCITY REGION'S PITCH IS A FREQUENCY RATIO AND MUST NOT BE CLAMPED TO ONE OCTAVE (2026-11-21). This
        // guard used to accept the value only inside [0.5, 2.0] and silently substitute 1.0 outside it. Wind Waker's
        // drum programs state their tuning well beyond that: bank 0 program 13 (the snare on sea.bms's track 0) is
        // 3.563595 / 3.174802 - a little over two octaves UP - and program 14 (the timpani, track 13) is 0.125, three
        // octaves DOWN. Dropping them made the snare play about twenty semitones flat and the timpani about thirty-six
        // sharp, exactly the owner's "the snare is playing very low pitched, the timpani is playing very high pitched,
        // likely a couple of octaves below and a couple of octaves above". The engine applies the ratio as-is
        // (`basePitch = map->_0C * ...`, docs/194 §194.25), so only a nonsense value is rejected here.
        const auto ratioOf = [](float value) -> double {
          return (std::isfinite(value) && value > 0.0F) ? static_cast<double>(value) : 1.0;
        };
        double regionPitch = ratioOf(velocity.pitch);
        if (!source.percussion) {
          if (source.volume > 0.0F) regionVolume *= static_cast<double>(source.volume);
          regionPitch *= ratioOf(source.pitch);
        } else {
          if (region.volume > 0.0F) regionVolume *= static_cast<double>(region.volume);
          regionPitch *= ratioOf(region.pitch);
        }
        hubRegion.volume = clampLevel(regionVolume);
        hubRegion.pitchRatio = regionPitch;
        instrument.regions.push_back(std::move(hubRegion));
        if (source.percussion) {
          akseq::hub::HubDrumRecord drum;
          drum.key = region.maxKey;
          drum.sample = instrument.regions.back().sample;
          drum.relUnityKey = wave.baseKey;
          drum.volume = static_cast<int>(std::lround(clampLevel(regionVolume) * 100.0F));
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
    instrumentEnvelopes[instrument.id] = source.envelope;
    if (!source.envelope.valid) ++instrumentsWithoutEnvelope;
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
  if (!sequence.tempoMap.empty()) {
    std::vector<JaiSeqTempo> sorted = sequence.tempoMap;
    std::stable_sort(sorted.begin(), sorted.end(),
                     [](const JaiSeqTempo& a, const JaiSeqTempo& b) { return a.tick < b.tick; });
    for (const JaiSeqTempo& point : sorted) {
      if (point.bpm == 0) continue;
      const std::int32_t tick = static_cast<std::int32_t>(point.tick);
      if (!song.score.timing.tempoMap.empty() && song.score.timing.tempoMap.back().tick == tick) {
        song.score.timing.tempoMap.back().bpm = static_cast<double>(point.bpm);
      } else {
        song.score.timing.tempoMap.push_back({.tick = tick, .bpm = static_cast<double>(point.bpm)});
      }
    }
  }
  if (song.score.timing.tempoMap.empty()) {
    song.score.timing.tempoMap.push_back({.tick = 0, .bpm = tempo});
  } else if (song.score.timing.tempoMap.front().tick > 0) {
    song.score.timing.tempoMap.insert(song.score.timing.tempoMap.begin(),
                                      {.tick = 0, .bpm = song.score.timing.tempoMap.front().bpm});
  }
  song.score.timing.meterMap.push_back({.tick = 0, .numerator = 4, .denominator = 4});
  std::int32_t lengthTicks = 0;
  std::size_t notes = 0;
  // PERCUSSION DIAGNOSTICS (2026-11-21): the drum path is chosen per note by the program in force, and a JAS kit
  // plays NOTHING for a key its PER2 table does not carry - unlike the melodic path, which clamps a key outside every
  // region to the nearest one. Counting both here keeps a wrong-sounding kit explainable.
  std::size_t drumNotes = 0;
  std::size_t drumTracks = 0;
  std::size_t drumKeysNotInKit = 0;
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
      const double normVel = std::clamp(static_cast<double>(note.velocity) / 127.0, 0.0, 1.0);
      out.velocity = normVel * normVel;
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
    song.report.push_back("track " + std::to_string(source.id) + ": bank " + std::to_string(source.bank) +
                          " program " + std::to_string(source.program) + ", " + std::to_string(source.notes.size()) +
                          " note(s), " + (percussion ? "percussion" : "melodic"));
    if (percussion) ++drumTracks;
    for (const hub::HubProgramChange& change : track.programs) {
      const auto envelope = instrumentEnvelopes.find(change.instrumentId);
      if (envelope == instrumentEnvelopes.end() || !envelope->second.valid) continue;
      hub::HubAdsrLane lane;
      lane.tick = change.tick;
      lane.attackSeconds = envelope->second.attackSeconds;
      lane.decaySeconds = envelope->second.decaySeconds;
      lane.sustainLevel = envelope->second.sustainLevel;
      // The four-point fit is tighter than the oscillator tail by ear (gc_import.cpp measured the same on TP).
      lane.releaseSeconds = envelope->second.releaseSeconds * 2.0;
      track.envelopes.push_back(lane);
      ++envelopeLanes;
    }
    // THE PERFORMANCE LANES (2026-11-19, docs/194 §194.18). The `writeTimeParam` commands carry the engine's own
    // timed-parameter indices (gc_jai_seq.h): 0 volume, 1 PITCH, 2 fxmix (FX send), 3 pan, 4 dolby, 9/10 osc1
    // vibrato depth/rate. Volume/pan/fx become level lanes; a pitch write becomes a hub slide whose absolute
    // endPitch is the note's pitch plus the engine's bend: semitones = value * 4 * bendSense, where the value is
    // the normalized pitch (s16 / 32768) and bendSense is register 7 (default 12) - exactly
    // `Player::pitchToCent(pitch, getBendSense())`'s `pitch * 4 * bendSense`. The engine resolves a slide against
    // the latest note at or before its tick, so this projection uses the same rule to build the endPitch.
    double bendSense = 12.0;
    double currentPitchBendSemitones = 0.0;
    std::size_t pitchSlides = 0;
    std::size_t vibratoWrites = 0;
    std::vector<std::pair<std::uint32_t, std::uint16_t>> bendSenseWrites;
    for (const JaiSeqRegisterWrite& write : source.registers) {
      if (write.reg == 7) bendSenseWrites.emplace_back(write.tick, write.value);
    }
    std::stable_sort(bendSenseWrites.begin(), bendSenseWrites.end());
    std::size_t nextBendWrite = 0;
    for (const auto& control : source.controls) {
      while (nextBendWrite < bendSenseWrites.size() && bendSenseWrites[nextBendWrite].first <= control.tick) {
        bendSense = static_cast<double>(bendSenseWrites[nextBendWrite].second);
        ++nextBendWrite;
      }
      const std::int32_t tick = static_cast<std::int32_t>(control.tick);
      const int fade = static_cast<int>(control.durationTicks);
      if (control.param == 0) {
        track.controls.push_back({.tick = tick,
                                  .param = akseq::hub::HubLevelParam::Volume,
                                  .value = clampLevel(static_cast<double>(control.value)),
                                  .fadeTicks = fade});
      } else if (control.param == 2) {
        track.controls.push_back({.tick = tick,
                                  .param = akseq::hub::HubLevelParam::ReverbSend,
                                  .value = clampLevel(static_cast<double>(control.value)),
                                  .fadeTicks = fade});
      } else if (control.param == 3) {
        track.controls.push_back({.tick = tick,
                                  .param = akseq::hub::HubLevelParam::Pan,
                                  .value = std::clamp(static_cast<double>(control.value) * 2.0 - 1.0, -1.0, 1.0),
                                  .fadeTicks = fade});
      } else if (control.param == 1) {
        // Anchor pre-note bends to the track's earliest note rather than MIDI 60 so a tick-0 bend setup on a
        // later-entering track does not fabricate a persistent detune; skip redundant initial zero bends.
        const double semitones = static_cast<double>(control.value) * 4.0 * bendSense;
        bool hasPrecedingNote = false;
        std::int32_t bestTick = -1;
        std::int32_t earliestTick = track.notes.empty() ? 0 : track.notes.front().startTick;
        double fromPitch = track.notes.empty() ? 60.0 : track.notes.front().pitch;
        for (const hub::HubNote& note : track.notes) {
          if (!hasPrecedingNote && note.startTick < earliestTick) {
            earliestTick = note.startTick;
            fromPitch = note.pitch;
          }
          if (note.startTick <= tick && note.startTick >= bestTick) {
            bestTick = note.startTick;
            fromPitch = note.pitch;
            hasPrecedingNote = true;
          }
        }
        if (!hasPrecedingNote && std::abs(semitones) <= 1e-6 &&
            std::abs(currentPitchBendSemitones) <= 1e-6) {
          currentPitchBendSemitones = semitones;
          continue;
        }
        currentPitchBendSemitones = semitones;
        hub::HubPitchSlide slide;
        slide.tick = tick;
        slide.durationTicks = static_cast<std::int32_t>(std::max<std::uint32_t>(1, control.durationTicks));
        slide.endPitch = fromPitch + semitones;
        track.slides.push_back(slide);
        ++pitchSlides;
      } else if (control.param == 9 || control.param == 10) {
        ++vibratoWrites;
      }
    }
    if (pitchSlides != 0) {
      song.report.push_back("track " + std::to_string(source.id) + ": " + std::to_string(pitchSlides) +
                            " pitch ramp(s) projected as hub slides (semitones = value * 4 * bend sense)");
    }
    if (vibratoWrites != 0) {
      song.report.push_back("track " + std::to_string(source.id) + ": " + std::to_string(vibratoWrites) +
                            " osc1 vibrato timing write(s) (the level unit is unmeasured; carried, not sounded)");
    }
    track.endTick = static_cast<std::int32_t>(source.endTick);
    lengthTicks = std::max(lengthTicks, track.endTick);
    song.score.tracks.push_back(std::move(track));
  }
  song.score.timing.lengthTicks = lengthTicks;
  song.schedule = play::scheduleFromHub(song.score);

  // THE DISPLAY MODEL (the JAS2 import's display/fallback pattern): the editor draws the canonical AKAO model,
  // and a JAI song has no AKAO-shaped source stream, so synthesize the events from the hub tracks. Playback
  // never reads this; it exists so the arrangement/piano-roll rows and the tempo/meter readouts have true data.
  song.displaySequence.ppqn = timebase;
  if (!song.score.tracks.empty()) {
    const std::size_t bits = std::min<std::size_t>(song.score.tracks.size(), 63);
    song.displaySequence.trackBits = (1ull << bits) - 1;
  }
  song.displaySequence.length = 0;
  for (const auto& hubTrack : song.score.tracks) {
    akseq::codec::akao::Track track;
    track.offset = static_cast<std::uint32_t>(hubTrack.id);
    track.endTick = hubTrack.endTick;
    if (hubTrack.voiceKind == "percussion") track.voiceKind = akseq::codec::akao::VoiceKind::Percussion;
    std::vector<akseq::codec::akao::Event> events;
    for (const auto& change : hubTrack.programs) {
      akseq::codec::akao::Event event;
      event.opcode = 0xA1;
      event.category = akseq::codec::akao::Category::Control;
      event.mnemonic = "ProgramChange";
      event.tick = change.tick;
      event.operand = change.program;
      event.raw[0] = static_cast<std::uint8_t>(std::clamp(change.program, 0, 255));
      event.raw[1] = event.raw[0];
      events.push_back(event);
    }
    for (const auto& note : hubTrack.notes) {
      akseq::codec::akao::Event event;
      event.opcode = 0x80;
      event.category = akseq::codec::akao::Category::Note;
      event.mnemonic = "Note";
      event.tick = note.startTick;
      event.deltaTime = note.durationTicks;
      event.duration = note.durationTicks;
      event.key = std::clamp(static_cast<int>(std::lround(note.pitch)), 0, 127);
      event.operand = event.key;
      events.push_back(event);
    }
    std::stable_sort(events.begin(), events.end(),
                     [](const akseq::codec::akao::Event& left, const akseq::codec::akao::Event& right) {
                       if (left.tick != right.tick) return left.tick < right.tick;
                       return left.opcode == 0xA1 && right.opcode != 0xA1;
                     });
    for (auto& event : events) {
      event.offset = static_cast<std::uint32_t>(track.events.size());
      track.events.push_back(event);
    }
    song.displaySequence.tracks.push_back(std::move(track));
  }
  if (!song.displaySequence.tracks.empty()) {
    akseq::codec::akao::Event meter;
    meter.opcode = 0xFD;
    meter.category = akseq::codec::akao::Category::Control;
    meter.mnemonic = "TimeSignature";
    meter.tick = 0;
    meter.raw[0] = static_cast<std::uint8_t>(timebase);
    meter.raw[1] = 4;
    meter.operand = meter.raw[0];
    song.displaySequence.tracks.front().events.push_back(meter);
    akseq::codec::akao::Track& host = song.displaySequence.tracks.front();
    for (const auto& point : song.score.timing.tempoMap) {
      if (point.bpm <= 0.0) continue;
      constexpr double kFreqV1 = 0x43D1;
      constexpr double kClockPer8 = 33868800.0 / 8.0;
      const double periodValue =
          65536.0 * static_cast<double>(timebase) * (kFreqV1 / kClockPer8) * point.bpm / 60.0;
      if (periodValue < 1.0) continue;
      const auto period = static_cast<std::uint16_t>(std::min(65535.0, periodValue) + 0.5);
      if (period == 0) continue;
      akseq::codec::akao::Event tempoEvent;
      tempoEvent.opcode = 0xE8;
      tempoEvent.category = akseq::codec::akao::Category::Tempo;
      tempoEvent.mnemonic = "Tempo";
      tempoEvent.tick = point.tick;
      tempoEvent.raw[0] = static_cast<std::uint8_t>(period & 0xFF);
      tempoEvent.raw[1] = static_cast<std::uint8_t>(period >> 8);
      tempoEvent.operand = period;
      host.events.push_back(tempoEvent);
    }
  }
  if (envelopeLanes != 0) {
    song.report.push_back("JAS instrument envelope(s): " + std::to_string(envelopeLanes) +
                          " ADSR lane point(s) fitted from the volume oscillator (release x2, the measured " "tight four-point fit; docs/194 §194.18)");
  }
  if (instrumentsWithoutEnvelope != 0 && envelopeLanes == 0) {
    song.report.push_back(std::to_string(instrumentsWithoutEnvelope) +
                          " instrument(s) state no volume oscillator; the engine default ADSR shapes those notes");
  }
  // THE INSTRUMENT-INTERNAL LFO QUESTION (2026-11-19): the user hears an LFO on t_select.com's chord. Measured:
  // all 590 instruments across the 13 banks carry ZERO non-volume oscillators, so no instrument carries a vibrato
  // table; the LFO is the sequencer's alternating pitch ramps (track 6: 49 writes of +-1000, one tick apart),
  // which the slides above reproduce. The self-oscillator (osc1 depth/rate) writes are carried and named.
  {
    std::size_t modulated = 0;
    std::size_t other = 0;
    for (const JaiBank& bank : aaf.banks) {
      for (const JaiInstrument& instrument : bank.instruments) {
        other += static_cast<std::size_t>(instrument.otherOscillators);
        modulated += static_cast<std::size_t>(instrument.modulatedOscillators);
      }
    }
    if (other == 0) {
      song.report.push_back("no instrument carries a non-volume oscillator (the banks state no vibrato table; "
                            "the sequenced pitch ramps are the LFO)");
    } else {
      song.report.push_back(std::to_string(other) + " non-volume oscillator(s) on used instruments, " +
                            std::to_string(modulated) + " with a real curve (carried, not sounded)");
    }
  }
  song.report.push_back("display model: " + std::to_string(song.displaySequence.tracks.size()) +
                        " canonical track(s) synthesized from the JAI notes (playback reads the hub)");
  if (drumNotes > 0) {
    song.report.push_back("percussion: " + std::to_string(drumNotes) + " note(s) on " + std::to_string(drumTracks) +
                          " track(s), " + std::to_string(drumKeysNotInKit) +
                          " note(s) on a key its kit does not carry (JAS plays nothing there; the melodic clamp does "
                          "not apply)");
  }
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
