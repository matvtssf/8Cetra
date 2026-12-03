// Akao Sequencer — GameCube JAudio OUTPUT-side PS1 bake (implementation). Contract: gc_bake_to_psx.h.

#include "akseq/codec/gc/gc_bake_to_psx.h"

#include "akseq/hub/envelope_matrix.h"
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

void splitUnityAndCents(int baseUnity, double referenceRateHz, double effRateHz, int& unityOut,
                        int& centsOut) {
  const double safeRef = referenceRateHz > 0.0 ? referenceRateHz : 44100.0;
  const double safeEff = effRateHz > 0.0 ? effRateHz : safeRef;
  const double unityFull = static_cast<double>(baseUnity) + 12.0 * std::log2(safeRef / safeEff);
  int unityInt = static_cast<int>(std::lround(unityFull));
  int fineCents = static_cast<int>(std::lround((static_cast<double>(unityInt) - unityFull) * 100.0));
  while (fineCents > 50) {
    --unityInt;
    fineCents -= 100;
  }
  while (fineCents < -50) {
    ++unityInt;
    fineCents += 100;
  }
  unityOut = std::clamp(unityInt, 0, 127);
  centsOut = fineCents;
}

double alignOrResampleWaveForPsx(std::vector<std::int16_t>& pcm, std::int64_t& loopStart, bool looped,
                                 double srcRate, double preferredRate, bool& didResample,
                                 bool& adjustedRate) {
  didResample = false;
  adjustedRate = false;
  const double safeSrc = srcRate > 0.0 ? srcRate : (preferredRate > 0.0 ? preferredRate : 44100.0);
  const double safePref = preferredRate > 0.0 ? preferredRate : safeSrc;
  if (looped && loopStart >= 0 && pcm.size() > static_cast<std::size_t>(loopStart) + 1) {
    const std::size_t origSize = pcm.size();
    play::HardwareLoopAlignOptions alignOpts;
    alignOpts.sourceRate = safeSrc;
    alignOpts.preferredRate = safePref;
    alignOpts.blockSamples = play::kPsxSamplesPerBlock;
    alignOpts.maxCopies = 8;
    const play::HardwareLoopAlignResult aligned =
        play::alignLoopedPcmForHardwareBlock(pcm, static_cast<std::size_t>(loopStart), alignOpts);
    if (!aligned.pcm.empty()) {
      pcm = aligned.pcm;
      loopStart = static_cast<std::int64_t>(aligned.loopStart);
      const double encodedRate = aligned.encodedRateHz > 0.0 ? aligned.encodedRateHz : safePref;
      didResample = (std::abs(safeSrc - encodedRate) > 0.5) || (pcm.size() != origSize);
      adjustedRate = std::abs(encodedRate - safePref) > 0.01;
      return encodedRate;
    }
  }
  if (safePref > 0.0 && safeSrc > 0.0 && std::abs(safeSrc - safePref) > 0.5) {
    pcm = play::resamplePcm(pcm, safeSrc, safePref, -1, false);
    didResample = true;
  }
  return safePref;
}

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
    const double srcRate =
        wave->sampleRate > 0.0F ? static_cast<double>(wave->sampleRate) : options.targetRate;
    const double prefRate = options.targetRate > 0.0 ? options.targetRate : srcRate;
    bool didResample = false;
    bool adjustedRate = false;
    const double encodedRate =
        alignOrResampleWaveForPsx(pcm, loopStart, looped, srcRate, prefRate, didResample, adjustedRate);
    if (didResample) ++out.stats.samplesResampled;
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
    if (adjustedRate) {
      splitUnityAndCents(static_cast<int>(wave->baseKey), prefRate, encodedRate,
                         articulation.unityKey, articulation.fineTuneCents);
    } else {
      articulation.unityKey = static_cast<int>(wave->baseKey);
      articulation.fineTuneCents = 0;
    }
    articulation.storedRateHz = static_cast<std::uint32_t>(std::lround(encodedRate));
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
  std::size_t velocityRegionsCollapsed = 0;
  std::size_t percussionSkipped = 0;
  std::size_t drumKeysMapped = 0;
  std::size_t wavesMissing = 0;
  std::size_t instrumentGainsApplied = 0;  // melodic samples scaled by the JAS Inst volume
  std::size_t drumGainsApplied = 0;   // kit pieces scaled by their Perc/Pmap volume
  std::size_t drumGainsClamped = 0;   // records asking for more than unity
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
        // A KIT PIECE IS A ONE-SHOT (2026-12-01, docs/233 §233.6). JAS percussion carries no volume oscillator - its
        // Perc/Pmap record has a volume scalar and nothing else - so a percussion note is ended by its SAMPLE, not by
        // an envelope. The bake used to keep the wave's own loop flag, so a looping drum wave reached a target with no
        // envelope and rang for ever: measured on Twilight Princess `shop04.bms`, 612 of 876 notes are percussion, and
        // the module carried 2.4x the source's energy with those loops audible. A one-shot ends where the wave does,
        // which is what the engine does with it.
        loopStart = -1;
        const bool loopedSample = loopStart >= 0;
        // THE PERC RECORD'S VOLUME SCALAR (Pmap +0x04), which every kit piece carries and this bake used to DROP:
        // the sample was encoded at full scale whatever the record said, so a percussion track played much louder
        // than the source (docs/233 §233.6: 612 of 876 notes on Twilight Princess `shop04.bms` are percussion, and
        // the module carried 2.4x the source's energy). The scalar is linear gain; a value above unity is clamped to
        // it and counted, because the encoded wave has no headroom to spend.
        {
          const double gain = static_cast<double>(drumKey.volume) *
                              std::clamp(static_cast<double>(instrument->volume), 0.0, 1.0);
          if (gain > 1.0 + 1e-6) ++drumGainsClamped;
          const double applied = std::clamp(gain, 0.0, 1.0);
          if (applied < 0.999) {
            for (std::int16_t& sample : pcm) {
              sample = static_cast<std::int16_t>(std::lround(static_cast<double>(sample) * applied));
            }
            ++drumGainsApplied;
          }
        }
        if (loopedSample) ++looped;
        const double srcRate =
            wave->sampleRate > 0.0F ? static_cast<double>(wave->sampleRate) : options.targetRate;
        const double prefRate = options.targetRate > 0.0 ? options.targetRate : srcRate;
        bool didResample = false;
        bool adjustedRate = false;
        const double encodedRate = alignOrResampleWaveForPsx(
            pcm, loopStart, loopedSample, srcRate, prefRate, didResample, adjustedRate);
        if (didResample) ++resampled;
        const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, loopedSample ? loopStart : -1);
        if (stream.blocks.empty()) continue;
        play::AkaoArticulation articulation;
        articulation.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
        articulation.spuLoop = stream.looped
                                   ? articulation.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16)
                                   : articulation.spuStart;
        articulation.adsrFields = kTransparentAdsr;
        articulation.adsr = play::adsrFromFields(kTransparentAdsr.data());
        if (adjustedRate) {
          splitUnityAndCents(static_cast<int>(wave->baseKey), prefRate, encodedRate,
                             articulation.unityKey, articulation.fineTuneCents);
        } else {
          articulation.unityKey = static_cast<int>(wave->baseKey);
          articulation.fineTuneCents = 0;
        }
        articulation.drumUnityKey = articulation.unityKey;
        articulation.storedRateHz = static_cast<std::uint32_t>(std::lround(encodedRate));
        articulation.percussionIndex = static_cast<std::int16_t>(drumKey.key);
        articulation.ungatedOneShot = !loopedSample;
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
    if (instrument->keyRegions.size() > 1 || instrument->keyRegions.front().velocities.size() > 1) {
      ++multiRegion;
    }
    if (instrument->keyRegions.front().velocities.empty()) {
      out.report.push_back("instrument slot " + std::to_string(slot) + " has no velocity region: the slot stays "
                           "silent");
      continue;
    }
    // EVERY KEY REGION IS BAKED, NOT JUST THE FIRST (2026-12-01). This is the source of the owner's "none of
    // the samples used in Twilight Princess's music are exporting correctly": a JAudio instrument is a CHAIN
    // of key regions (the hub's instruments carry them, `HubInstrument::regions`), and this bake kept only
    // `keyRegions.front()` — so the Fallback bank had one sample per program, the writer had no key map to
    // build, and every key of a key-split instrument played the same wave transposed. The regions are now
    // published through `instrumentLayout` (config/instrument_layout.h), which is the description every
    // consumer of a bank's grouping reads, so an IT/SF2/MIDI export can carry the splits.
    //
    // A VELOCITY SPLIT INSIDE ONE KEY REGION is still collapsed to its first entry: IT's instrument keyboard
    // table has no velocity dimension. That is counted and named below, never silent.
    config::BankInstrumentLayout layout;
    layout.name = "GC bank " + std::to_string(request.bankId) + " program " + std::to_string(request.program);
    layout.drum = false;
    std::int32_t representative = -1;
    int previousBaseKey = -1;
    for (const GcKeyRegion& keyRegion : instrument->keyRegions) {
      if (keyRegion.velocities.empty()) {
        ++wavesMissing;
        continue;
      }
      // THE REGION'S KEY RANGE. JAudio's `Inst` record carries a chain of key regions ordered by `baseKey`,
      // which is the ROOT of that region's wave AND its upper key bound: region i covers
      // (baseKey[i-1], baseKey[i]], the first spans from key 0, and the last reaches 127
      // (gc_hub_material.cpp states the same law; the hub's regions are built from it).
      const int baseKey = static_cast<int>(keyRegion.baseKey);
      const int lowKey = previousBaseKey < 0 ? 0 : previousBaseKey + 1;
      const int highKey = std::clamp(std::max(lowKey, baseKey), 0, 127);
      previousBaseKey = std::max(previousBaseKey, baseKey);
      if (keyRegion.velocities.size() > 1) ++velocityRegionsCollapsed;
      const GcVelocityRegion& velocityRegion = keyRegion.velocities.front();
      // THE BANK'S WAVE BANK: JAudio's own docs give TP wave bank 0 = sound effects, 1 = music, and every TP
      // region carries wsysId 0. The bank, not the region field, selects the sample archives.
      const GcWave* regionWave = resolveWave(archive, source->waveBankId, velocityRegion.waveId);
      if (regionWave == nullptr) {
        ++wavesMissing;
        continue;
      }
      std::span<const std::uint8_t> regionArchiveBytes;
      const auto cachedRegion = archiveCache.find(regionWave->archive);
      if (cachedRegion != archiveCache.end()) {
        regionArchiveBytes = cachedRegion->second;
      } else {
        regionArchiveBytes = loadArchive(regionWave->archive);
        archiveCache.emplace(regionWave->archive, regionArchiveBytes);
      }
      if (regionArchiveBytes.empty()) {
        ++wavesMissing;
        continue;
      }
      auto pcmResult = decodeWave(*regionWave, regionArchiveBytes);
      if (!pcmResult.ok()) {
        out.report.push_back("sample for slot " + std::to_string(slot) + " was not mapped: " +
                             pcmResult.error.detail);
        continue;
      }
      std::vector<std::int16_t> pcm = std::move(pcmResult.value);
      // THE INSTRUMENT'S OWN VOLUME SCALAR (the JAS Inst record), which NEITHER the hub projection NOR this bake ever
      // applied. The engine plays `instrumentVolume x velocityRegionVolume x channelVolume`, so ignoring it made every
      // GameCube instrument play at full scale: measured on Twilight Princess `shop04.bms`, the exported module carries
      // 2.4x the source's energy with the notes already 1:1 (docs/233 §233.5-233.6). This bake has no per-articulation
      // volume field, so the scalar is folded into the PCM once, at encode time.
      {
        const double instrumentGain = std::clamp(static_cast<double>(instrument->volume), 0.0, 1.0);
        if (instrumentGain < 0.999) {
          for (std::int16_t& sample : pcm) {
            sample = static_cast<std::int16_t>(std::lround(static_cast<double>(sample) * instrumentGain));
          }
          ++instrumentGainsApplied;
        }
      }
      std::int64_t loopStart =
          regionWave->loops ? static_cast<std::int64_t>(std::min(regionWave->loopStart, regionWave->sampleCount))
                            : -1;
      if (loopStart >= static_cast<std::int64_t>(pcm.size())) loopStart = -1;
      const bool loopedSample = loopStart >= 0;
      if (loopedSample) ++looped;
      const double srcRate =
          regionWave->sampleRate > 0.0F ? static_cast<double>(regionWave->sampleRate) : options.targetRate;
      const double prefRate = options.targetRate > 0.0 ? options.targetRate : srcRate;
      bool didResample = false;
      bool adjustedRate = false;
      const double encodedRate = alignOrResampleWaveForPsx(
          pcm, loopStart, loopedSample, srcRate, prefRate, didResample, adjustedRate);
      if (didResample) ++resampled;
      const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, loopedSample ? loopStart : -1);
      if (stream.blocks.empty()) continue;
      play::AkaoArticulation articulation;
      articulation.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
      articulation.spuLoop = stream.looped
                                 ? articulation.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16)
                                 : articulation.spuStart;
      articulation.adsrFields = kTransparentAdsr;
      articulation.adsr = play::adsrFromFields(kTransparentAdsr.data());
      if (adjustedRate) {
        splitUnityAndCents(static_cast<int>(regionWave->baseKey), prefRate, encodedRate,
                           articulation.unityKey, articulation.fineTuneCents);
      } else {
        articulation.unityKey = static_cast<int>(regionWave->baseKey);
        articulation.fineTuneCents = 0;
      }
      articulation.storedRateHz = static_cast<std::uint32_t>(std::lround(encodedRate));
      out.bank.samples.insert(out.bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
      const auto articulationIndex = static_cast<std::int32_t>(out.bank.articulations.size());
      out.bank.articulations.push_back(articulation);
      out.bank.articulationNames.push_back(lowKey == highKey
                                               ? (layout.name + " key " + std::to_string(lowKey))
                                               : (layout.name + " keys " + std::to_string(lowKey) + "-" +
                                                  std::to_string(highKey)));
      config::BankRegionLayout regionLayout;
      regionLayout.articulation = articulationIndex;
      regionLayout.keyLow = lowKey;
      regionLayout.keyHigh = highKey;
      regionLayout.pan = 64;
      layout.regions.push_back(regionLayout);
      // THE SLOT'S REPRESENTATIVE: the region that covers the model's middle C (72), else the first baked.
      if (representative < 0) representative = articulationIndex;
      if (72 >= regionLayout.keyLow && 72 <= regionLayout.keyHigh) representative = articulationIndex;
    }
    if (representative < 0) {
      ++wavesMissing;
      continue;
    }
    if (programMap.size() <= slot) programMap.resize(slot + 1, -1);
    programMap[slot] = representative;
    // THE BANK PROGRAM SELECTS IT TOO (2026-12-01). A GC document addresses its instruments by SLOT (the
    // import's `instrumentSlots`, and `gc_import` writes those numbers into 0xA1), while a HUB instrument's
    // id names the SOURCE bank program (`gc:<bank>:program190`) and an export realized from the hub carries
    // THAT number. This bake published only the slot spelling, so a realized export's 0xA1 operands resolved
    // to nothing: measured on Twilight Princess `shop04.bms`, the writer was handed programs 0 / 7 / 120 /
    // 190 while the map knew 0 / 1 / 2 / 3, so no program selected the bank's grouping and every instrument
    // fell back to one sample across the keyboard. Both spellings are published; where they collide they name
    // the same instrument (slot 0 IS program 0 in a bank whose slots are its first programs).
    if (request.program >= 0) {
      const auto programAt = static_cast<std::size_t>(request.program);
      if (programMap.size() <= programAt) programMap.resize(programAt + 1, -1);
      if (programMap[programAt] < 0) programMap[programAt] = representative;
    }
    if (layout.regions.size() > 1) {
      if (out.bank.instrumentLayout.size() <= slot) out.bank.instrumentLayout.resize(slot + 1);
      out.bank.instrumentLayout[slot] = std::move(layout);
    }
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
                         " instrument(s) carry more than one key region: every region is baked and published "
                         "through the bank's instrument grouping, so a key-split instrument exports as a real "
                         "key map (an earlier round baked only the first region and every key played one sample)");
  }
  if (velocityRegionsCollapsed != 0) {
    out.report.push_back(std::to_string(velocityRegionsCollapsed) +
                         " key region(s) carry more than one VELOCITY split; only the first is baked, because a "
                         "tracker instrument's keyboard table has no velocity dimension (named, not silent)");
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
  if (instrumentGainsApplied != 0) {
    out.report.push_back(std::to_string(instrumentGainsApplied) +
                         " melodic sample(s) were encoded at their instrument's OWN JAS volume, a scalar neither this "
                         "bake nor the hub projection ever applied (every instrument therefore played at full scale)");
  }
  if (drumGainsApplied != 0) {
    out.report.push_back(std::to_string(drumGainsApplied) +
                         " kit piece(s) were encoded at their OWN Perc/Pmap volume (the record's scalar, which this "
                         "bake used to drop and every piece therefore played at full scale)");
  }
  if (drumGainsClamped != 0) {
    out.report.push_back(std::to_string(drumGainsClamped) +
                         " kit piece(s) ask for a volume above unity and were clamped to it (the encoded wave has no "
                         "headroom to spend)");
  }
  return {.value = std::move(out)};
}

Result<GcPsxBakeResult> bakeHubMaterialToAkaoBank(
    const hub::HubScore& score, const play::GcNativeMaterial& material,
    const std::map<int, std::array<std::uint8_t, 8>>& programAdsrFields,
    const GcPsxBakeOptions& options) {
  std::map<std::string, const play::GcNativeSample*> sampleById;
  for (const play::GcNativeSample& s : material.samples) {
    if (!s.id.empty() && !s.pcm.empty()) sampleById.emplace(s.id, &s);
  }
  if (sampleById.empty()) {
    return {.error = {.code = Code::NoSequence, .detail = "material carries no decoded PCM sample", .offset = 0}};
  }

  std::map<std::string, const hub::HubInstrument*> instrumentById;
  std::map<int, const hub::HubInstrument*> instrumentByProgram;
  for (const hub::HubInstrument& inst : score.instruments) {
    if (!inst.id.empty()) instrumentById.emplace(inst.id, &inst);
    // Extract trailing integer program number if present (e.g. "wii:0:program12" or "jai:bank0:prog3").
    std::size_t endDigits = inst.id.size();
    while (endDigits > 0 && std::isdigit(static_cast<unsigned char>(inst.id[endDigits - 1]))) {
      --endDigits;
    }
    if (endDigits < inst.id.size()) {
      const int parsed = std::atoi(inst.id.c_str() + endDigits);
      instrumentByProgram.try_emplace(parsed, &inst);
    }
  }

  // Collect programs used by tracks + median played pitch per program + percussion usage.
  struct ProgramUsage {
    int program = 0;
    std::string instrumentId;
    bool percussion = false;
    std::vector<int> pitches;
  };
  std::map<int, ProgramUsage> usages;
  for (const hub::HubTrack& track : score.tracks) {
    const bool trackPerc = track.voiceKind == "percussion";
    if (track.programs.empty() && !track.notes.empty()) {
      ProgramUsage& u = usages[0];
      u.program = 0;
      u.percussion = u.percussion || trackPerc;
      for (const hub::HubNote& n : track.notes) {
        u.pitches.push_back(std::clamp(static_cast<int>(std::lround(n.pitch)), 0, 127));
      }
      continue;
    }
    std::size_t progIdx = 0;
    for (const hub::HubProgramChange& pc : track.programs) {
      if (pc.program < 0) continue;
      ProgramUsage& u = usages[pc.program];
      u.program = pc.program;
      if (u.instrumentId.empty() && !pc.instrumentId.empty()) u.instrumentId = pc.instrumentId;
      if (trackPerc) u.percussion = true;
    }
    for (const hub::HubNote& n : track.notes) {
      while (progIdx + 1 < track.programs.size() && track.programs[progIdx + 1].tick <= n.startTick) {
        ++progIdx;
      }
      const int prog = progIdx < track.programs.size() && track.programs[progIdx].program >= 0
                           ? track.programs[progIdx].program
                           : 0;
      ProgramUsage& u = usages[prog];
      u.program = prog;
      if (trackPerc) u.percussion = true;
      u.pitches.push_back(std::clamp(static_cast<int>(std::lround(n.pitch)), 0, 127));
    }
  }
  if (!options.pcmOnlyForUsedPrograms) {
    // Ensure every score instrument with a numeric program suffix is represented too so target-library browsing
    // exposes the full instrument palette when room allows.
    for (const auto& [prog, inst] : instrumentByProgram) {
      if (prog < 0 || prog > 127) continue;
      auto& u = usages[prog];
      u.program = prog;
      if (u.instrumentId.empty()) u.instrumentId = inst->id;
      if (inst->kind == hub::HubInstrument::Kind::Drum) u.percussion = true;
    }
  }

  std::map<int, std::array<std::uint8_t, 8>> scoreAdsrByProgram;
  for (const hub::HubTrack& track : score.tracks) {
    for (const hub::HubAdsrLane& lane : track.envelopes) {
      int activeProg = -1;
      for (const hub::HubProgramChange& pc : track.programs) {
        if (pc.tick <= lane.tick && pc.program >= 0) {
          activeProg = pc.program;
        }
      }
      if (activeProg < 0 && !track.programs.empty() && track.programs.front().program >= 0) {
        activeProg = track.programs.front().program;
      }
      if (activeProg >= 0) {
        scoreAdsrByProgram.try_emplace(activeProg, hub::psxAdsrFromHubEnvelope(lane));
      }
    }
  }

  auto buildAtMaxRate = [&](double maxRateHz) -> Result<GcPsxBakeResult> {
    GcPsxBakeResult out;
    out.bank.spuDest = options.spuDest;
    std::map<std::string, std::int32_t> encodedArtCache;
    std::vector<std::int32_t> programMap;
    std::map<int, config::BankInstrumentLayout> layoutsByProg;
    bool anyMultiRegion = false;

    auto ensureEncodedArt = [&](const play::GcNativeSample& src, const std::array<std::uint8_t, 8>& adsr,
                                double pitchRatio, double regionVolume, int forcedUnityKey,
                                std::int16_t percIndex, std::int16_t percPan,
                                const std::string& label) -> std::int32_t {
      const double safeRatio = pitchRatio > 0.0 ? std::clamp(pitchRatio, 1.0 / 64.0, 64.0) : 1.0;
      const double safeVol = std::clamp(regionVolume, 0.0, 1.0);
      const double srcRate = src.sampleRate > 0 ? static_cast<double>(src.sampleRate) : 32000.0;
      const double cap = maxRateHz > 0.0 ? maxRateHz : 32000.0;
      const double storedRate = std::min(srcRate, cap);
      const std::int64_t ratioMilli = static_cast<std::int64_t>(std::lround(safeRatio * 1000.0));
      const std::int64_t volMilli = static_cast<std::int64_t>(std::lround(safeVol * 1000.0));
      const int baseUnity = forcedUnityKey >= 0 ? forcedUnityKey : src.rootKey;
      char cacheKeyBuf[256];
      std::snprintf(cacheKeyBuf, sizeof(cacheKeyBuf), "%s|%d|%lld|%lld|%d|%d|%d|%02x%02x%02x%02x%02x%02x%02x%02x",
                    src.id.c_str(), baseUnity, static_cast<long long>(ratioMilli),
                    static_cast<long long>(volMilli), static_cast<int>(percIndex),
                    static_cast<int>(percPan),
                    static_cast<int>(std::lround(storedRate)), adsr[0], adsr[1], adsr[2], adsr[3],
                    adsr[4], adsr[5], adsr[6], adsr[7]);
      if (const auto cached = encodedArtCache.find(cacheKeyBuf); cached != encodedArtCache.end()) {
        return cached->second;
      }

      std::vector<std::int16_t> pcm;
      std::int64_t loopStart = -1;
      bool looped = src.looped && src.loopEnd > src.loopStart && src.pcm.size() > 1;
      if (looped) {
        const std::size_t endSamples = std::min(src.loopEnd, src.pcm.size());
        pcm.assign(src.pcm.begin(), src.pcm.begin() + static_cast<std::ptrdiff_t>(endSamples));
        loopStart = static_cast<std::int64_t>(std::min(src.loopStart, pcm.size() - 1));
      } else {
        pcm = src.pcm;
      }
      if (safeVol < 0.999) {
        for (std::int16_t& sample : pcm) {
          sample = static_cast<std::int16_t>(std::lround(static_cast<double>(sample) * safeVol));
        }
      }
      if (options.pcmOnlyForUsedPrograms) {
        const double effRate = srcRate * safeRatio;
        int unityInt = baseUnity;
        int fineCents = 0;
        splitUnityAndCents(baseUnity, 44100.0, effRate, unityInt, fineCents);

        play::AkaoArticulation art;
        art.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
        art.spuLoop = art.spuStart;
        art.adsrFields = adsr;
        art.adsr = play::adsrFromFields(adsr.data());
        art.unityKey = unityInt;
        art.fineTuneCents = fineCents;
        art.storedRateHz = static_cast<std::uint32_t>(std::lround(srcRate));
        if (percIndex >= 0) {
          art.percussionIndex = percIndex;
          art.drumUnityKey = baseUnity;
          art.percussionPan = percPan;
          art.ungatedOneShot = !looped;
        }

        std::array<std::uint8_t, 16> stub{};
        stub[1] = 0x01;  // END flag on one silent SPU block
        out.bank.samples.insert(out.bank.samples.end(), stub.begin(), stub.end());
        const auto artIndex = static_cast<std::int32_t>(out.bank.articulations.size());
        out.bank.articulations.push_back(art);
        out.bank.articulationNames.push_back(label.empty() ? src.id : label);
        out.bank.sourcePcm.resize(out.bank.articulations.size());
        play::AkaoBank::SourcePcm& row = out.bank.sourcePcm.back();
        row.pcm = std::move(pcm);
        row.looped = looped && loopStart >= 0 && static_cast<std::size_t>(loopStart) + 1 < row.pcm.size();
        row.loopStart = row.looped ? static_cast<std::uint32_t>(loopStart) : 0u;
        row.loopEnd = row.looped ? static_cast<std::uint32_t>(row.pcm.size()) : 0u;
        row.sampleRate = static_cast<std::uint32_t>(std::lround(effRate));
        row.rootKey = baseUnity;
        row.tuneCents = 0;
        out.stats.encodedBytes += stub.size();
        if (row.looped) ++out.stats.samplesLooped;
        ++out.stats.articulations;
        encodedArtCache.emplace(cacheKeyBuf, artIndex);
        return artIndex;
      }
      bool didResample = false;
      bool adjustedRate = false;
      const double alignedRate = alignOrResampleWaveForPsx(
          pcm, loopStart, looped, srcRate, storedRate, didResample, adjustedRate);
      if (didResample) ++out.stats.samplesResampled;
      const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, looped ? loopStart : -1);
      if (stream.blocks.empty()) return -1;

      const double effRate = alignedRate * safeRatio;
      int unityInt = baseUnity;
      int fineCents = 0;
      splitUnityAndCents(baseUnity, 44100.0, effRate, unityInt, fineCents);

      play::AkaoArticulation art;
      art.spuStart = options.spuDest + static_cast<std::uint32_t>(out.bank.samples.size());
      art.spuLoop = stream.looped ? art.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16)
                                  : art.spuStart;
      art.adsrFields = adsr;
      art.adsr = play::adsrFromFields(adsr.data());
      art.unityKey = unityInt;
      art.fineTuneCents = fineCents;
      art.storedRateHz = static_cast<std::uint32_t>(std::lround(alignedRate));
      if (percIndex >= 0) {
        art.percussionIndex = percIndex;
        // `unityInt` and `fineCents` already fold `12 * log2(44100 / effRate)`, so playing at model key
        // `baseUnity` (IT note `baseUnity - 12`) sounds `effRate`. Storing `unityInt` here instead would play
        // every non-44.1 kHz drum at 44100 Hz.
        art.drumUnityKey = baseUnity;
        art.percussionPan = percPan;
        art.ungatedOneShot = !looped;
      }

      out.bank.samples.insert(out.bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
      const auto artIndex = static_cast<std::int32_t>(out.bank.articulations.size());
      out.bank.articulations.push_back(art);
      out.bank.articulationNames.push_back(label.empty() ? src.id : label);
      out.stats.encodedBytes += stream.blocks.size();
      if (stream.looped) ++out.stats.samplesLooped;
      ++out.stats.articulations;
      encodedArtCache.emplace(cacheKeyBuf, artIndex);
      return artIndex;
    };

    for (const auto& [prog, usage] : usages) {
      ++out.stats.instrumentsSeen;
      const hub::HubInstrument* inst = nullptr;
      if (!usage.instrumentId.empty()) {
        if (const auto it = instrumentById.find(usage.instrumentId); it != instrumentById.end()) {
          inst = it->second;
        }
      }
      if (inst == nullptr) {
        if (const auto it = instrumentByProgram.find(prog); it != instrumentByProgram.end()) inst = it->second;
      }
      if (inst == nullptr && !score.instruments.empty() && prog >= 0 &&
          static_cast<std::size_t>(prog) < score.instruments.size()) {
        inst = &score.instruments[static_cast<std::size_t>(prog)];
      }
      if (inst == nullptr) {
        ++out.stats.instrumentsSkipped;
        continue;
      }

      std::array<std::uint8_t, 8> adsr = kTransparentAdsr;
      if (const auto adsrIt = programAdsrFields.find(prog); adsrIt != programAdsrFields.end()) {
        adsr = adsrIt->second;
      } else if (const auto scoreIt = scoreAdsrByProgram.find(prog);
                 scoreIt != scoreAdsrByProgram.end()) {
        adsr = scoreIt->second;
      }

      if (inst->kind == hub::HubInstrument::Kind::Drum || !inst->drumRecords.empty()) {
        std::int32_t firstDrumArt = -1;
        config::BankInstrumentLayout layout;
        layout.name = inst->name.empty() ? ("Program " + std::to_string(prog)) : inst->name;
        layout.drum = true;
        for (const hub::HubDrumRecord& rec : inst->drumRecords) {
          const auto smpIt = sampleById.find(rec.sample);
          if (smpIt == sampleById.end()) continue;
          const std::int16_t percPan = rec.pan.has_value()
              ? static_cast<std::int16_t>(std::clamp(static_cast<int>(std::lround((*rec.pan + 1.0) * 63.5)), 0, 127))
              : static_cast<std::int16_t>(-1);
          const std::int32_t artIdx = ensureEncodedArt(
              *smpIt->second, adsr, 1.0, 1.0, rec.relUnityKey, static_cast<std::int16_t>(rec.key),
              percPan, inst->name.empty() ? ("Drum " + std::to_string(rec.key)) : inst->name);
          if (artIdx < 0) continue;
          if (firstDrumArt < 0) firstDrumArt = artIdx;
          const int k = std::clamp(rec.key, 0, 127);
          config::BankRegionLayout rl;
          rl.articulation = artIdx;
          rl.keyLow = k;
          rl.keyHigh = k;
          rl.pan = percPan >= 0 ? static_cast<int>(percPan) : 64;
          layout.regions.push_back(rl);
          if (rec.key >= 0 && rec.key < 64) {
            const std::size_t pSlot =
                static_cast<std::size_t>(play::AkaoBank::kPercussionProgramBase) +
                static_cast<std::size_t>(rec.key);
            if (programMap.size() <= pSlot) programMap.resize(pSlot + 1, -1);
            programMap[pSlot] = artIdx;
          }
        }
        for (const hub::HubRegion& reg : inst->regions) {
          const auto smpIt = sampleById.find(reg.sample);
          if (smpIt == sampleById.end()) continue;
          const int repKey = std::clamp((reg.lowKey + reg.highKey) / 2, 0, 127);
          const std::int16_t percPan = reg.pan.has_value()
              ? static_cast<std::int16_t>(std::clamp(static_cast<int>(std::lround((*reg.pan + 1.0) * 63.5)), 0, 127))
              : static_cast<std::int16_t>(-1);
          const std::int32_t artIdx = ensureEncodedArt(
              *smpIt->second, adsr, reg.pitchRatio, reg.volume, -1, static_cast<std::int16_t>(repKey),
              percPan, inst->name.empty() ? ("Drum " + std::to_string(repKey)) : inst->name);
          if (artIdx < 0) continue;
          if (firstDrumArt < 0) firstDrumArt = artIdx;
          config::BankRegionLayout rl;
          rl.articulation = artIdx;
          rl.keyLow = std::clamp(reg.lowKey, 0, 127);
          rl.keyHigh = std::clamp(reg.highKey, rl.keyLow, 127);
          rl.pan = percPan >= 0 ? static_cast<int>(percPan) : 64;
          layout.regions.push_back(rl);
          if (repKey >= 0 && repKey < 64) {
            const std::size_t pSlot =
                static_cast<std::size_t>(play::AkaoBank::kPercussionProgramBase) +
                static_cast<std::size_t>(repKey);
            if (programMap.size() <= pSlot) programMap.resize(pSlot + 1, -1);
            programMap[pSlot] = artIdx;
          }
        }
        if (firstDrumArt >= 0 && prog >= 0) {
          const std::size_t uProg = static_cast<std::size_t>(prog);
          if (programMap.size() <= uProg) programMap.resize(uProg + 1, -1);
          programMap[uProg] = firstDrumArt;
          if (layout.regions.size() > 1) anyMultiRegion = true;
          if (!layout.regions.empty()) layoutsByProg[prog] = std::move(layout);
        } else if (firstDrumArt < 0) {
          ++out.stats.instrumentsSkipped;
        }
        continue;
      }

      // Melodic instrument: encode every resolvable region into `instrumentLayout` so multi-sample
      // targets retain all key splits, while keeping the representative region (covering key 60 or
      // median played pitch) in `programMap[prog]` for single-program paths.
      const hub::HubRegion* chosen = nullptr;
      const play::GcNativeSample* chosenSample = nullptr;
      int targetKey = 60;
      if (!usage.pitches.empty()) {
        std::vector<int> sorted = usage.pitches;
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2),
                         sorted.end());
        targetKey = sorted[sorted.size() / 2];
      }
      const std::string label = inst->name.empty() ? ("Program " + std::to_string(prog)) : inst->name;
      config::BankInstrumentLayout layout;
      layout.name = label;
      layout.drum = false;
      std::int32_t chosenArtIdx = -1;
      for (const hub::HubRegion& reg : inst->regions) {
        const auto smpIt = sampleById.find(reg.sample);
        if (smpIt == sampleById.end()) continue;
        const std::int32_t regArtIdx =
            ensureEncodedArt(*smpIt->second, adsr, reg.pitchRatio, reg.volume, -1, -1, -1, label);
        if (regArtIdx < 0) continue;
        config::BankRegionLayout rl;
        rl.articulation = regArtIdx;
        rl.keyLow = std::clamp(reg.lowKey, 0, 127);
        rl.keyHigh = std::clamp(reg.highKey, rl.keyLow, 127);
        rl.pan = reg.pan.has_value()
                     ? std::clamp(static_cast<int>(std::lround((*reg.pan + 1.0) * 63.5)), 0, 127)
                     : 64;
        layout.regions.push_back(rl);

        const bool preferTarget = (targetKey >= reg.lowKey && targetKey <= reg.highKey);
        const bool preferMiddle = (60 >= reg.lowKey && 60 <= reg.highKey);
        if (chosen == nullptr || preferTarget ||
            (preferMiddle && !(targetKey >= chosen->lowKey && targetKey <= chosen->highKey))) {
          chosen = &reg;
          chosenSample = smpIt->second;
          chosenArtIdx = regArtIdx;
        }
      }
      if (chosen == nullptr || chosenSample == nullptr || chosenArtIdx < 0) {
        ++out.stats.wavesMissing;
        ++out.stats.instrumentsSkipped;
        continue;
      }
      if (prog >= 0) {
        const std::size_t uProg = static_cast<std::size_t>(prog);
        if (programMap.size() <= uProg) programMap.resize(uProg + 1, -1);
        programMap[uProg] = chosenArtIdx;
        if (layout.regions.size() > 1) anyMultiRegion = true;
        if (!layout.regions.empty()) layoutsByProg[prog] = std::move(layout);
      }
    }

    out.bank.sampleSize = static_cast<std::uint32_t>(out.bank.samples.size());
    out.bank.programMap = std::move(programMap);
    if (anyMultiRegion && !layoutsByProg.empty()) {
      out.bank.instrumentLayout.resize(
          static_cast<std::size_t>(layoutsByProg.rbegin()->first + 1));
      for (auto& [p, lay] : layoutsByProg) {
        if (p >= 0 && static_cast<std::size_t>(p) < out.bank.instrumentLayout.size()) {
          out.bank.instrumentLayout[static_cast<std::size_t>(p)] = std::move(lay);
        }
      }
    }
    if (out.bank.articulations.empty()) {
      return {.error = {.code = Code::NoSequence,
                        .detail = "no hub instrument resolved to a decoded wave",
                        .offset = 0}};
    }
    return {.value = std::move(out)};
  };

  const double initialMax = options.targetRate > 0.0 ? std::min(options.targetRate, 32000.0) : 32000.0;
  Result<GcPsxBakeResult> baked = buildAtMaxRate(initialMax);
  // THE 16 kHz COMPACTION IS ALL-OR-NOTHING (2026-12-02, the "Twilight Princess shop04 IT driver is distorted" report).
  // It used to be adopted whenever it was merely SMALLER. `resamplePcm` has no anti-alias low-pass, so every sample
  // above 16 kHz was folded back into the band, and a bank that cannot reach 460 KiB at 16 kHz anyway (shop04: 7 MB
  // before, still 7 MB after) paid that damage for nothing - no PSX ARAM was saved and every wave was aliased. A
  // compaction that does not make the bank fit is not a compaction; the full-rate bake stays.
  constexpr std::size_t kPsxAramBudget = 460u * 1024u;
  if (!options.pcmOnlyForUsedPrograms && baked.ok() && baked.value.bank.samples.size() > kPsxAramBudget) {
    Result<GcPsxBakeResult> compact = buildAtMaxRate(16000.0);
    if (compact.ok() && compact.value.bank.samples.size() <= kPsxAramBudget) {
      baked = std::move(compact);
      baked.value.report.push_back("baked at <=16 kHz to keep source sample bank inside 512 KiB PSX ARAM");
    }
  }
  return baked;
}

}  // namespace akseq::codec::gc
