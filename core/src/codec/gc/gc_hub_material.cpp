// Akao Sequencer — GameCube JAudio: input-side hub material (implementation).
// Contract and pipeline notes: gc_hub_material.h. The samples keep their source encoding by design
// (docs/189 D189-4); conversion is the output target's job (see gc_bake_to_psx.h for the PS1 fallback).

#include "akseq/codec/gc/gc_hub_material.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

namespace akseq::codec::gc {

const GcBank* findBank(const GcAudioArchive& archive, int bankId) {
  for (const GcBank& bank : archive.banks) {
    if (bank.id == bankId) return &bank;
  }
  return nullptr;
}

Result<GcHubMaterial> buildHubMaterial(const GcAudioArchive& archive, const GcBank& source,
                                       const GcWaveArchiveLoader& loadArchive,
                                       const GcHubMaterialOptions& options) {
  GcHubMaterial out;
  std::map<std::string, std::size_t, std::less<>> sampleIndexById;
  std::uint64_t totalEncodedBytes = 0;
  std::size_t multiVelocity = 0;
  std::size_t percussionSkipped = 0;
  // ONE SAMPLE PER (archive, wave) identity, shared by melodic regions and drum keys. A missing archive or a
  // wave range outside it is a NAMED miss, never fabricated frames.
  const auto ensureSample = [&](const GcWave& wave, std::string& sampleId) -> bool {
    sampleId = "gc:" + std::to_string(source.id) + ":" + wave.archive + "#" + std::to_string(wave.waveIndex);
    if (sampleIndexById.find(sampleId) != sampleIndexById.end()) return true;
    if (totalEncodedBytes + wave.length > options.maxEncodedBytes) return false;
    const std::span<const std::uint8_t> archiveBytes = loadArchive(wave.archive);
    if (archiveBytes.empty() || wave.start > archiveBytes.size() ||
        wave.length > archiveBytes.size() - wave.start) {
      out.notProjected.push_back("wave " + sampleId + " is not present in its archive; the region is dropped");
      return false;
    }
    GcHubSampleMaterial sample;
    sample.id = sampleId;
    sample.name = wave.archive + "#" + std::to_string(wave.waveIndex);
    sample.encoding = "gc_adpcm4";
    sample.sampleRate = static_cast<std::uint32_t>(std::lround(wave.sampleRate));
    sample.rootKey = static_cast<int>(wave.baseKey);
    sample.encodedBytes = wave.length;
    sample.loops = wave.loops;
    sample.loopStart = wave.loopStart;
    sample.loopEnd = wave.loopEnd;
    sample.sampleCount = wave.sampleCount;
    sample.frames.assign(archiveBytes.begin() + static_cast<std::ptrdiff_t>(wave.start),
                         archiveBytes.begin() + static_cast<std::ptrdiff_t>(wave.start + wave.length));
    totalEncodedBytes += wave.length;
    sampleIndexById.emplace(sampleId, out.samples.size());
    out.samples.push_back(std::move(sample));
    return true;
  };
  for (const GcInstrument& instrument : source.instruments) {
    if (instrument.percussion) {
      // THE DRUM KIT (oracle 2026-11-14): one hub region per key of the Perc/Pmap table. The key's own wave is
      // resolved in the BANK's wave bank. Before this the whole kit was skipped and every drum note played the
      // engine's default sample - the user's "all the notes are the same sample".
      GcHubInstrumentMaterial mapped;
      mapped.id = "gc:" + std::to_string(source.id) + ":program" + std::to_string(instrument.program);
      mapped.program = instrument.program;
      mapped.percussion = true;
      for (const GcPercussionKey& drum : instrument.drumKeys) {
        const GcWave* wave = resolveWave(archive, source.waveBankId, drum.waveId);
        if (wave == nullptr) {
          ++percussionSkipped;
          continue;
        }
        std::string sampleId;
        if (!ensureSample(*wave, sampleId)) continue;
        mapped.regions.push_back({.lowKey = drum.key, .highKey = drum.key, .sample = sampleId,
                                  .volume = std::clamp(drum.volume, 0.0, 4.0),
                                  .pitchRatio = std::clamp(drum.pitch, 0.1, 8.0),
                                  .pan = drum.pan});
      }
      if (!mapped.regions.empty()) out.instruments.push_back(std::move(mapped));
      if (instrument.drumKeys.empty()) ++percussionSkipped;
      continue;
    }
    if (instrument.keyRegions.empty()) continue;
    GcHubInstrumentMaterial mapped;
    mapped.id = "gc:" + std::to_string(source.id) + ":program" + std::to_string(instrument.program);
    mapped.program = instrument.program;
    int previousBaseKey = -1;
    for (const GcKeyRegion& region : instrument.keyRegions) {
      if (region.velocities.empty()) continue;
      if (region.velocities.size() > 1) ++multiVelocity;
      const GcVelocityRegion& velocity = region.velocities.front();
      // THE BANK OWNS THE WAVE BANK (see GcBank::waveBankId): a music bank's wave IDs live in the music
      // wave bank, not in whatever local wsysId its regions happen to carry (always 0 in TP).
      const GcWave* wave = resolveWave(archive, source.waveBankId, velocity.waveId);
      if (wave == nullptr) continue;
      std::string sampleId;
      if (!ensureSample(*wave, sampleId)) continue;
      // THE FIRST REGION SPANS FROM KEY 0 (oracle 2026-11-14): the source's first baseKey is the region's root,
      // not its floor; JAudio clamps a lower note to this region rather than leaving it unmatched. The old
      // `max(previousKey, baseKey)` made 11.4% of TP notes silent (zeldasong 77/81).
      const int baseKey = static_cast<int>(region.baseKey);
      // THE KEY REGIONS ARE (previous baseKey, baseKey] (2026-11-15). JAudio orders an instrument's key regions
      // by baseKey, the ROOT of that region's sample and its upper key bound. The old law treated baseKey as the
      // FLOOR, so with the common final `127` catch-all every note below 127 used the first region's sample and
      // root. Measured on indoor.bms against a headless in-game capture: the render's low band went from -20.4 dB
      // to -2.4 dB (the game's -0.9 dB) and its centroid from 955 Hz to 437 Hz (the game's 208 Hz).
      const int lowKey = previousBaseKey < 0 ? 0 : previousBaseKey + 1;
      const int highKey = std::clamp(std::max(lowKey, baseKey), 0, 127);
      previousBaseKey = baseKey;
      const double volume = std::clamp(static_cast<double>(velocity.volume), 0.0, 1.0);
      // THE SOURCE'S PITCH MULTIPLIERS. The velocity region's +0x0C float is a FREQUENCY RATIO (Jasper's fork
      // applies it as fine-tune: FrequencyRatioToCents), and the instrument's tail carries its own; both were read
      // and never applied. Measured on TP bank 51 program 4: 3.7755 (+22 semitones) and 0.2183 (-25 semitones) on
      // its two regions - the user's "howl_whatever notes are playing a couple octaves too high".
      const double velocityPitch = velocity.pitch > 0.01 ? static_cast<double>(velocity.pitch) : 1.0;
      const double instrumentPitch = instrument.pitch > 0.01 ? static_cast<double>(instrument.pitch) : 1.0;
      // EXTREME PITCH VALUES ARE NOT FINE-TUNE (2026-11-15). The velocity/instrument ratio is a fine-tune for
      // normal instruments (~0.99), but some programs carry values like 3.7755 / 0.2183: the howl program's two
      // regions share one wave and applying both ratios makes the melody jump four octaves at the key boundary
      // (the user's howl "still playing octaves too high"). Those extremes are rate/key data, not a pitch
      // multiplier, so they are ignored; only fine-tune-range ratios are applied.
      const double rawPitchRatio = velocityPitch * instrumentPitch;
      const double pitchRatio = (rawPitchRatio >= 0.5 && rawPitchRatio <= 2.0) ? rawPitchRatio : 1.0;
      mapped.regions.push_back({.lowKey = lowKey, .highKey = highKey, .sample = sampleId, .volume = volume,
                                .pitchRatio = pitchRatio});
    }
    if (!mapped.regions.empty()) out.instruments.push_back(std::move(mapped));
  }
  if (percussionSkipped != 0) {
    out.notProjected.push_back(std::to_string(percussionSkipped) +
                               " percussion key(s) could not be resolved to a wave and stay silent");
  }
  // Spans are closed per region (baseKey is the upper bound); the last region reaches key 127, because JAudio
  // clamps a note above the highest region to that region rather than leaving it silent.
  for (GcHubInstrumentMaterial& instrument : out.instruments) {
    for (std::size_t i = 0; i + 1 < instrument.regions.size(); ++i) {
      instrument.regions[i].highKey = instrument.regions[i + 1].lowKey - 1;
    }
    if (!instrument.regions.empty()) instrument.regions.back().highKey = 127;
  }
  out.notProjected.push_back(
      "this material carries samples and key/velocity regions only; the instrument envelope is projected by the "
      "import as hub ADSR lanes (docs/194 §194.11), and the JAS pitch/pan/FX oscillators are still not sounded");
  if (multiVelocity != 0) {
    out.notProjected.push_back(std::to_string(multiVelocity) +
                               " key regions have several velocity layers; only the first layer is projected");
  }
  if (!archive.notProjected.empty()) {
    out.notProjected.insert(out.notProjected.end(), archive.notProjected.begin(), archive.notProjected.end());
  }
  return {.value = std::move(out)};
}

}  // namespace akseq::codec::gc
