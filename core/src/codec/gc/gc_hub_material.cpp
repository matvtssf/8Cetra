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
  for (const GcInstrument& instrument : source.instruments) {
    if (instrument.percussion) {
      ++percussionSkipped;
      continue;
    }
    if (instrument.keyRegions.empty()) continue;
    GcHubInstrumentMaterial mapped;
    mapped.id = "gc:" + std::to_string(source.id) + ":program" + std::to_string(instrument.program);
    mapped.program = instrument.program;
    int previousKey = 0;
    for (const GcKeyRegion& region : instrument.keyRegions) {
      if (region.velocities.empty()) continue;
      if (region.velocities.size() > 1) ++multiVelocity;
      const GcVelocityRegion& velocity = region.velocities.front();
      // THE BANK OWNS THE WAVE BANK (see GcBank::waveBankId): a music bank's wave IDs live in the music
      // wave bank, not in whatever local wsysId its regions happen to carry (always 0 in TP).
      const GcWave* wave = resolveWave(archive, source.waveBankId, velocity.waveId);
      if (wave == nullptr) continue;
      const std::string sampleId =
          "gc:" + std::to_string(source.id) + ":" + wave->archive + "#" + std::to_string(wave->waveIndex);
      if (sampleIndexById.find(sampleId) == sampleIndexById.end()) {
        if (totalEncodedBytes + wave->length > options.maxEncodedBytes) {
          return {.error = {.code = Code::CorruptHeader,
                            .detail = "GC hub material exceeds the encoded-bytes cap",
                            .offset = wave->start}};
        }
        std::span<const std::uint8_t> archiveBytes;
        // The archive bytes are needed only to slice the wave's frames; the loader may return an empty span
        // for an archive that is not present, which is a named miss rather than fabricated frames.
        archiveBytes = loadArchive(wave->archive);
        if (archiveBytes.empty() || wave->start > archiveBytes.size() ||
            wave->length > archiveBytes.size() - wave->start) {
          out.notProjected.push_back("wave " + sampleId + " is not present in its archive; the region is dropped");
          continue;
        }
        GcHubSampleMaterial sample;
        sample.id = sampleId;
        sample.name = wave->archive + "#" + std::to_string(wave->waveIndex);
        sample.encoding = "gc_adpcm4";
        sample.sampleRate = static_cast<std::uint32_t>(std::lround(wave->sampleRate));
        sample.rootKey = static_cast<int>(wave->baseKey);
        sample.encodedBytes = wave->length;
        sample.loops = wave->loops;
        sample.loopStart = wave->loopStart;
        sample.loopEnd = wave->loopEnd;
        sample.sampleCount = wave->sampleCount;
        sample.frames.assign(archiveBytes.begin() + static_cast<std::ptrdiff_t>(wave->start),
                            archiveBytes.begin() + static_cast<std::ptrdiff_t>(wave->start + wave->length));
        totalEncodedBytes += wave->length;
        sampleIndexById.emplace(sampleId, out.samples.size());
        out.samples.push_back(std::move(sample));
      }
      const int lowKey = std::max(previousKey, static_cast<int>(region.baseKey));
      previousKey = static_cast<int>(region.baseKey) + 1;
      const double volume = std::clamp(static_cast<double>(velocity.volume), 0.0, 1.0);
      mapped.regions.push_back({.lowKey = lowKey, .highKey = 127, .sample = sampleId, .volume = volume});
    }
    if (!mapped.regions.empty()) out.instruments.push_back(std::move(mapped));
  }
  if (out.samples.empty() || out.instruments.empty()) {
    return {.error = {.code = Code::NoSequence,
                      .detail = "bank " + std::to_string(source.id) + " has no hub material",
                      .offset = 0}};
  }
  // Close each instrument's key spans now that every region is known (the last one reaches 127).
  for (GcHubInstrumentMaterial& instrument : out.instruments) {
    for (std::size_t i = 0; i + 1 < instrument.regions.size(); ++i) {
      instrument.regions[i].highKey = instrument.regions[i + 1].lowKey - 1;
    }
  }
  out.notProjected.push_back("GC envelopes/oscillators are not measured, so the hub carries no envelope lane");
  if (multiVelocity != 0) {
    out.notProjected.push_back(std::to_string(multiVelocity) +
                               " key regions have several velocity layers; only the first layer is projected");
  }
  if (percussionSkipped != 0) {
    out.notProjected.push_back(std::to_string(percussionSkipped) +
                               " percussion instruments are not projected (PER2/Pmap key maps unmeasured)");
  }
  if (!archive.notProjected.empty()) {
    out.notProjected.insert(out.notProjected.end(), archive.notProjected.begin(), archive.notProjected.end());
  }
  return {.value = std::move(out)};
}

}  // namespace akseq::codec::gc
