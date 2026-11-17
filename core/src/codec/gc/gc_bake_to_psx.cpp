// Akao Sequencer — GameCube JAudio OUTPUT-side PS1 bake (implementation). Contract: gc_bake_to_psx.h.

#include "akseq/codec/gc/gc_bake_to_psx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace akseq::codec::gc {
namespace {

// The transparent envelope the IT import uses (it_bank.cpp `noEnvelopeAdsrFields`, measured on the S-DSP
// law): instant attack, full sustain, shortest release. GC envelope material is `[?]`, so this is used and
// REPORTED rather than guessed per instrument.
constexpr std::array<std::uint8_t, 8> kTransparentAdsr{1, 15, 15, 127, 0, 4, 0, 4};

}  // namespace

Result<GcPsxBakeResult> bakeGsBankToPsxAdpcm(const GcAudioArchive& archive, const GcBank& source,
                                          const GcWaveArchiveLoader& loadArchive,
                                          const GcPsxBakeOptions& options) {
  GcPsxBakeResult out;
  out.bank.id = static_cast<std::uint16_t>(source.id);
  out.bank.spuDest = options.spuDest;
  out.report.push_back("the PS1 fallback bake cannot carry the JAS envelope: a transparent envelope (instant "
                       "attack, full sustain, shortest release) is applied to every baked sample; the GC DSP "
                       "engine reads the import's hub ADSR lane instead (docs/194 §194.11)");
  std::size_t multiRegion = 0;
  std::size_t percussionSkipped = 0;
  std::map<std::string, std::span<const std::uint8_t>, std::less<>> archiveCache;
  int maxProgram = -1;
  for (const GcInstrument& instrument : source.instruments) {
    ++out.stats.instrumentsSeen;
    maxProgram = std::max(maxProgram, instrument.program);
  }
  if (maxProgram < 0) {
    return {.error = {.code = Code::NoSequence, .detail = "bank " + std::to_string(source.id) +
                                                            " has no instrument slots", .offset = 0}};
  }
  std::vector<std::int32_t> programMap(static_cast<std::size_t>(maxProgram) + 1, -1);
  for (const GcInstrument& instrument : source.instruments) {
    if (instrument.percussion) {
      ++percussionSkipped;
      continue;
    }
    if (instrument.keyRegions.empty()) {
      ++out.stats.instrumentsSkipped;
      continue;
    }
    const GcKeyRegion& region = instrument.keyRegions.front();
    if (region.velocities.empty()) {
      ++out.stats.instrumentsSkipped;
      continue;
    }
    if (instrument.keyRegions.size() > 1 || region.velocities.size() > 1) {
      ++multiRegion;
    }
    const GcVelocityRegion& velocity = region.velocities.front();
    // THE BANK'S WAVE BANK, not the velocity region's local wsysId: JAudio's own docs give TP wave
    // bank 0 = sound effects, 1 = music, and every TP region carries wsysId 0. Using the region field
    // here built the PS1 fallback bank from Z2SeWave samples for a music bank (docs/194).
    const GcWave* wave = resolveWave(archive, source.waveBankId, velocity.waveId);
    if (wave == nullptr) {
      ++out.stats.wavesMissing;
      continue;
    }
    std::span<const std::uint8_t> archiveBytes;
    const auto cached = archiveCache.find(wave->archive);
    if (cached != archiveCache.end()) {
      archiveBytes = cached->second;
    } else {
      archiveBytes = loadArchive(wave->archive);
      archiveCache.emplace(wave->archive, archiveBytes);
    }
    if (archiveBytes.empty()) {
      ++out.stats.wavesMissing;
      continue;
    }
    auto pcmResult = decodeWave(*wave, archiveBytes);
    if (!pcmResult.ok()) {
      ++out.stats.instrumentsSkipped;
      out.report.push_back("sample for program " + std::to_string(instrument.program) + " was not mapped: " +
                           pcmResult.error.detail);
      continue;
    }
    std::vector<std::int16_t> pcm = std::move(pcmResult.value);
    std::int64_t loopStart = wave->loops ? static_cast<std::int64_t>(std::min(wave->loopStart, wave->sampleCount))
                                         : -1;
    if (loopStart >= static_cast<std::int64_t>(pcm.size())) loopStart = -1;
    const bool looped = loopStart >= 0;
    if (looped) ++out.stats.samplesLooped;
    if (options.targetRate > 0.0 && wave->sampleRate > 0.0F &&
        std::abs(static_cast<double>(wave->sampleRate) - options.targetRate) > 0.5) {
      const double ratio = options.targetRate / static_cast<double>(wave->sampleRate);
      const std::int64_t resampledLoop =
          looped ? static_cast<std::int64_t>(static_cast<double>(loopStart) * ratio) : -1;
      pcm = play::resamplePcm(pcm, static_cast<double>(wave->sampleRate), options.targetRate, resampledLoop,
                              looped);
      loopStart = resampledLoop;
      ++out.stats.samplesResampled;
    }
    const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, looped ? loopStart : -1);
    if (stream.blocks.empty()) {
      ++out.stats.instrumentsSkipped;
      continue;
    }
    play::AkaoArticulation articulation;
    articulation.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
    articulation.spuLoop = stream.looped
                               ? articulation.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16)
                               : articulation.spuStart;
    articulation.adsrFields = kTransparentAdsr;
    articulation.adsr = play::adsrFromFields(kTransparentAdsr.data());
    articulation.unityKey = static_cast<int>(wave->baseKey);
    articulation.fineTuneCents = 0;
    articulation.storedRateHz = static_cast<std::uint32_t>(options.targetRate);
    out.bank.samples.insert(out.bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
    const auto articulationIndex = static_cast<std::int32_t>(out.bank.articulations.size());
    out.bank.articulations.push_back(articulation);
    out.bank.articulationNames.push_back("GC program " + std::to_string(instrument.program));
    programMap[static_cast<std::size_t>(instrument.program)] = articulationIndex;
    out.stats.encodedBytes += stream.blocks.size();
    ++out.stats.articulations;
  }
  out.bank.sampleSize = static_cast<std::uint32_t>(out.bank.samples.size());
  if (out.bank.articulations.empty()) {
    return {.error = {.code = Code::NoSequence,
                      .detail = "bank " + std::to_string(source.id) + " has no mappable sample",
                      .offset = 0}};
  }
  out.report.push_back("mapped " + std::to_string(out.stats.articulations) + " of " +
                       std::to_string(out.stats.instrumentsSeen) + " instrument slots to " +
                       std::to_string(out.stats.encodedBytes) + " encoded PSX-ADPCM bytes");
  if (out.stats.samplesResampled != 0) {
    out.report.push_back(std::to_string(out.stats.samplesResampled) +
                         " samples were resampled to 44100 Hz (their GC wave rate differed)");
  }
  if (multiRegion != 0) {
    out.report.push_back(std::to_string(multiRegion) +
                         " instruments have more than one key/velocity region; only the first region is "
                         "projected in this increment");
  }
  if (percussionSkipped != 0) {
    out.report.push_back(std::to_string(percussionSkipped) +
                         " percussion instrument(s) have no PS1 fallback articulation (the GC DSP engine "
                         "plays their Perc/Pmap drum keys; this line is about the fallback bank only)");
  }
  if (out.stats.wavesMissing != 0) {
    out.report.push_back(std::to_string(out.stats.wavesMissing) +
                         " instrument regions referenced a wave that does not resolve in the wave systems");
  }
  if (!archive.notProjected.empty()) {
    out.report.insert(out.report.end(), archive.notProjected.begin(), archive.notProjected.end());
  }
  return {.value = std::move(out)};
}


Result<GcPsxBakeResult> bakeGcSelectedInstruments(const GcAudioArchive& archive,
                                                const std::vector<GcInstrumentRequest>& requests,
                                                const GcWaveArchiveLoader& loadArchive,
                                                const GcPsxBakeOptions& options) {
  GcPsxBakeResult out;
  out.bank.spuDest = options.spuDest;
  out.report.push_back("the PS1 fallback bake cannot carry the JAS envelope: a transparent envelope (instant "
                       "attack, full sustain, shortest release) is applied to every baked sample; the GC DSP "
                       "engine reads the import's hub ADSR lane instead (docs/194 §194.11)");
  std::map<std::string, std::span<const std::uint8_t>, std::less<>> archiveCache;
  std::vector<std::int32_t> programMap;
  std::set<int> banksUsed;
  std::size_t mappedSlots = 0;
  std::size_t multiRegion = 0;
  std::size_t percussionSkipped = 0;
  std::size_t drumKeysMapped = 0;
  std::size_t wavesMissing = 0;
  std::size_t resampled = 0;
  std::size_t looped = 0;
  for (std::size_t slot = 0; slot < requests.size(); ++slot) {
    const GcInstrumentRequest& request = requests[slot];
    const GcBank* source = nullptr;
    for (const GcBank& candidate : archive.banks) {
      if (candidate.id == request.bankId) {
        source = &candidate;
        break;
      }
    }
    if (source == nullptr) {
      out.report.push_back("instrument slot " + std::to_string(slot) + " (bank " +
                           std::to_string(request.bankId) + " program " + std::to_string(request.program) +
                           ") is not in the archive: the slot stays silent");
      continue;
    }
    const GcInstrument* instrument = nullptr;
    for (const GcInstrument& candidate : source->instruments) {
      if (candidate.program == request.program) {
        instrument = &candidate;
        break;
      }
    }
    if (instrument == nullptr) {
      out.report.push_back("instrument slot " + std::to_string(slot) + " (bank " +
                           std::to_string(request.bankId) + " program " + std::to_string(request.program) +
                           ") has no instrument row: the slot stays silent");
      continue;
    }
    if (instrument->percussion) {
      // THE DRUM KEYS ARE THE INSTRUMENT (gc_audio_archive.h): a v2 percussion slot answers one wave per
      // key, and the old skip turned every kit into silent placeholder rows — the user's TP shop04 export
      // had a silent drum track and two 28-sample placeholder rows where its kit pieces should be. Bake
      // each key's wave as its own articulation, published the way the N64 and CT banks publish kits:
      // programMap[kPercussionProgramBase + key], with the row carrying percussionIndex/pan. The slot
      // itself resolves to the first key's articulation so the display row and the SF2's kit zone name a
      // real wave instead of the placeholder.
      bool firstKeyMapped = false;
      for (const GcPercussionKey& drumKey : instrument->drumKeys) {
        if (drumKey.key < 0) continue;
        const GcWave* wave = resolveWave(archive, source->waveBankId, drumKey.waveId);
        if (wave == nullptr) {
          ++wavesMissing;
          continue;
        }
        std::span<const std::uint8_t> archiveBytes;
        const auto cached = archiveCache.find(wave->archive);
        if (cached != archiveCache.end()) {
          archiveBytes = cached->second;
        } else {
          archiveBytes = loadArchive(wave->archive);
          archiveCache.emplace(wave->archive, archiveBytes);
        }
        if (archiveBytes.empty()) {
          ++wavesMissing;
          continue;
        }
        auto pcmResult = decodeWave(*wave, archiveBytes);
        if (!pcmResult.ok()) {
          out.report.push_back("drum sample for key " + std::to_string(drumKey.key) + " of slot " +
                               std::to_string(slot) + " was not mapped: " + pcmResult.error.detail);
          continue;
        }
        std::vector<std::int16_t> pcm = std::move(pcmResult.value);
        std::int64_t loopStart =
            wave->loops ? static_cast<std::int64_t>(std::min(wave->loopStart, wave->sampleCount)) : -1;
        if (loopStart >= static_cast<std::int64_t>(pcm.size())) loopStart = -1;
        const bool loopedSample = loopStart >= 0;
        if (loopedSample) ++looped;
        if (options.targetRate > 0.0 && wave->sampleRate > 0.0F &&
            std::abs(static_cast<double>(wave->sampleRate) - options.targetRate) > 0.5) {
          const double ratio = options.targetRate / static_cast<double>(wave->sampleRate);
          const std::int64_t resampledLoop =
              loopedSample ? static_cast<std::int64_t>(static_cast<double>(loopStart) * ratio) : -1;
          pcm = play::resamplePcm(pcm, static_cast<double>(wave->sampleRate), options.targetRate, resampledLoop,
                                  loopedSample);
          loopStart = resampledLoop;
          ++resampled;
        }
        const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, loopedSample ? loopStart : -1);
        if (stream.blocks.empty()) continue;
        play::AkaoArticulation articulation;
        articulation.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
        articulation.spuLoop = stream.looped
                                   ? articulation.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16)
                                   : articulation.spuStart;
        articulation.adsrFields = kTransparentAdsr;
        articulation.adsr = play::adsrFromFields(kTransparentAdsr.data());
        articulation.unityKey = static_cast<int>(wave->baseKey);
        articulation.drumUnityKey = articulation.unityKey;
        articulation.fineTuneCents = 0;
        articulation.storedRateHz = static_cast<std::uint32_t>(options.targetRate);
        articulation.percussionIndex = static_cast<std::int16_t>(drumKey.key);
        // The Pmap pan is normalised to -1..1 with 64 at centre in the hub (gc_audio_archive.h); the row
        // carries the driver-shadow spelling the Player reads (0..127, as the N64 bank writes it).
        articulation.percussionPan = static_cast<std::int16_t>(
            std::clamp(static_cast<int>(std::lround((drumKey.pan + 1.0) * 0.5 * 127.0)), 0, 127));
        out.bank.samples.insert(out.bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
        const auto articulationIndex = static_cast<std::int32_t>(out.bank.articulations.size());
        out.bank.articulations.push_back(articulation);
        // THE HUB'S OWN SAMPLE SPELLING (`archive#waveId`): the SF2 kit zones resolve a drum record's
        // sample to its articulation by this name, because the hub names its samples the same way.
        out.bank.articulationNames.push_back(wave->archive + "#" + std::to_string(wave->waveId));
        if (drumKey.key < 64) {
          // The percussion program region is 64..127 (kPercussionProgramBase + key, 64 keys); a JAudio
          // Perc table can key beyond that, and those keys are still baked for the SF2 - they just have
          // no Player program.
          const std::size_t percussionProgram =
              static_cast<std::size_t>(play::AkaoBank::kPercussionProgramBase) +
              static_cast<std::size_t>(drumKey.key);
          if (programMap.size() <= percussionProgram) programMap.resize(percussionProgram + 1, -1);
          programMap[percussionProgram] = articulationIndex;
        }
        ++drumKeysMapped;
        if (!firstKeyMapped) {
          if (programMap.size() <= slot) programMap.resize(slot + 1, -1);
          programMap[slot] = articulationIndex;
          banksUsed.insert(request.bankId);
          ++mappedSlots;
          firstKeyMapped = true;
        }
      }
      if (!firstKeyMapped) ++percussionSkipped;
      continue;
    }
    if (instrument->keyRegions.empty()) {
      out.report.push_back("instrument slot " + std::to_string(slot) + " has no key region: the slot stays "
                           "silent");
      continue;
    }
    const GcKeyRegion& region = instrument->keyRegions.front();
    if (region.velocities.empty()) {
      out.report.push_back("instrument slot " + std::to_string(slot) + " has no velocity region: the slot stays "
                           "silent");
      continue;
    }
    if (instrument->keyRegions.size() > 1 || region.velocities.size() > 1) ++multiRegion;
    const GcVelocityRegion& velocity = region.velocities.front();
    // THE BANK'S WAVE BANK: JAudio's own docs give TP wave bank 0 = sound effects, 1 = music, and every TP region
    // carries wsysId 0. The bank, not the region field, selects the sample archives.
    const GcWave* wave = resolveWave(archive, source->waveBankId, velocity.waveId);
    if (wave == nullptr) {
      ++wavesMissing;
      continue;
    }
    std::span<const std::uint8_t> archiveBytes;
    const auto cached = archiveCache.find(wave->archive);
    if (cached != archiveCache.end()) {
      archiveBytes = cached->second;
    } else {
      archiveBytes = loadArchive(wave->archive);
      archiveCache.emplace(wave->archive, archiveBytes);
    }
    if (archiveBytes.empty()) {
      ++wavesMissing;
      continue;
    }
    auto pcmResult = decodeWave(*wave, archiveBytes);
    if (!pcmResult.ok()) {
      out.report.push_back("sample for slot " + std::to_string(slot) + " was not mapped: " +
                           pcmResult.error.detail);
      continue;
    }
    std::vector<std::int16_t> pcm = std::move(pcmResult.value);
    std::int64_t loopStart =
        wave->loops ? static_cast<std::int64_t>(std::min(wave->loopStart, wave->sampleCount)) : -1;
    if (loopStart >= static_cast<std::int64_t>(pcm.size())) loopStart = -1;
    const bool loopedSample = loopStart >= 0;
    if (loopedSample) ++looped;
    if (options.targetRate > 0.0 && wave->sampleRate > 0.0F &&
        std::abs(static_cast<double>(wave->sampleRate) - options.targetRate) > 0.5) {
      const double ratio = options.targetRate / static_cast<double>(wave->sampleRate);
      const std::int64_t resampledLoop =
          loopedSample ? static_cast<std::int64_t>(static_cast<double>(loopStart) * ratio) : -1;
      pcm = play::resamplePcm(pcm, static_cast<double>(wave->sampleRate), options.targetRate, resampledLoop,
                              loopedSample);
      loopStart = resampledLoop;
      ++resampled;
    }
    const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, loopedSample ? loopStart : -1);
    if (stream.blocks.empty()) continue;
    play::AkaoArticulation articulation;
    articulation.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
    articulation.spuLoop = stream.looped
                               ? articulation.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16)
                               : articulation.spuStart;
    articulation.adsrFields = kTransparentAdsr;
    articulation.adsr = play::adsrFromFields(kTransparentAdsr.data());
    articulation.unityKey = static_cast<int>(wave->baseKey);
    articulation.fineTuneCents = 0;
    articulation.storedRateHz = static_cast<std::uint32_t>(options.targetRate);
    out.bank.samples.insert(out.bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
    const auto articulationIndex = static_cast<std::int32_t>(out.bank.articulations.size());
    out.bank.articulations.push_back(articulation);
    out.bank.articulationNames.push_back("GC bank " + std::to_string(request.bankId) + " program " +
                                         std::to_string(request.program));
    if (programMap.size() <= slot) programMap.resize(slot + 1, -1);
    programMap[slot] = articulationIndex;
    banksUsed.insert(request.bankId);
    ++mappedSlots;
  }
  out.bank.sampleSize = static_cast<std::uint32_t>(out.bank.samples.size());
  // NAMED PLACEHOLDERS FOR UNMAPPED REQUESTS (2026-11-14): a drum kit is one articulation per key in the GC
  // engine, which the PS1 bake cannot express; without a row here the display rewrite sent its 0xA1 slot to
  // program 0 and the track row named an unrelated instrument. The fallback is a 16-byte silent sample.
  std::size_t placeholders = 0;
  for (std::size_t slot = 0; slot < requests.size(); ++slot) {
    if (programMap.size() > slot && programMap[slot] >= 0) continue;
    play::AkaoArticulation articulation;
    articulation.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
    articulation.spuLoop = articulation.spuStart;
    articulation.adsrFields = kTransparentAdsr;
    articulation.adsr = play::adsrFromFields(kTransparentAdsr.data());
    articulation.unityKey = 60;
    articulation.storedRateHz = static_cast<std::uint32_t>(options.targetRate);
    out.bank.samples.insert(out.bank.samples.end(), 16, 0);  // one silent SPU block
    const auto index = static_cast<std::int32_t>(out.bank.articulations.size());
    out.bank.articulations.push_back(articulation);
    out.bank.articulationNames.push_back("GC bank " + std::to_string(requests[slot].bankId) + " program " +
                                         std::to_string(requests[slot].program) + " (silent fallback)");
    if (programMap.size() <= slot) programMap.resize(slot + 1, -1);
    programMap[slot] = index;
    ++placeholders;
  }
  if (placeholders != 0) {
    out.report.push_back(std::to_string(placeholders) +
                         " unmapped slot(s) got a silent fallback articulation so the track row names the real "
                         "bank/program (the GC DSP engine still sounds them)");
  }
  out.bank.programMap = std::move(programMap);
  if (out.bank.articulations.empty()) {
    return {.error = {.code = Code::NoSequence,
                      .detail = "no requested GameCube instrument produced a mappable sample", .offset = 0}};
  }
  out.bank.id = static_cast<std::uint16_t>(requests.front().bankId);
  out.stats.articulations = out.bank.articulations.size();
  out.stats.instrumentsSeen = requests.size();
  out.stats.encodedBytes = out.bank.samples.size();
  out.report.push_back("selected bake: mapped " + std::to_string(mappedSlots) + " of " +
                       std::to_string(requests.size()) + " instrument slot(s) from " +
                       std::to_string(banksUsed.size()) + " bank(s) to " +
                       std::to_string(out.bank.samples.size()) + " encoded PSX-ADPCM bytes");
  if (resampled != 0) {
    out.report.push_back(std::to_string(resampled) +
                         " sample(s) were resampled to " + std::to_string(static_cast<int>(options.targetRate)) +
                         " Hz (their GC wave rate differed)");
  }
  if (multiRegion != 0) {
    out.report.push_back(std::to_string(multiRegion) +
                         " instrument(s) have more than one key/velocity region; only the first region is "
                         "projected in this increment");
  }
  if (drumKeysMapped != 0) {
    out.report.push_back(std::to_string(drumKeysMapped) +
                         " percussion key(s) baked as their own articulation(s) at program " +
                         std::to_string(play::AkaoBank::kPercussionProgramBase) +
                         "+key — the kit rows the SF2 drum bank and the MIDI channel-10 export name");
  }
  if (percussionSkipped != 0) {
    out.report.push_back(std::to_string(percussionSkipped) +
                         " percussion slot(s) kept the silent fallback (an empty key map or no resolvable "
                         "wave; the GC DSP engine plays their Perc/Pmap drum keys regardless)");
  }
  if (wavesMissing != 0) {
    out.report.push_back(std::to_string(wavesMissing) +
                         " instrument region(s) referenced a wave that does not resolve in the wave systems");
  }
  return {.value = std::move(out)};
}

}  // namespace akseq::codec::gc
