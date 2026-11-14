// Akao Sequencer — GameCube JAudio OUTPUT-side PS1 bake (implementation). Contract: gc_bake_to_psx.h.

#include "akseq/codec/gc/gc_bake_to_psx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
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
  out.report.push_back("GC envelopes are not measured: the transparent envelope (instant attack, full "
                       "sustain, shortest release) is applied to every baked sample");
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
    const GcWave* wave = resolveWave(archive, velocity.wsysId, velocity.waveId);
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
  out.bank.programMap = std::move(programMap);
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
                         " percussion instruments are not projected (PER2/Pmap key maps unmeasured)");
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

}  // namespace akseq::codec::gc
