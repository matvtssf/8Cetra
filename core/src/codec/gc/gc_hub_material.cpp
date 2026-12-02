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
std::size_t layersProjected = 0;  // hub regions written from velocity layers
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
      // EACH VELOCITY LAYER IS ITS OWN HUB REGION (2026-12-01). A JAudio key region may split the SAME keys into
      // velocity layers - several waves selected by how hard the note was played - and this projection kept only
      // `velocities.front()`, so a velocity split was a source fact lost before any writer saw it: the SF2 and the
      // MIDI were flat by construction (docs/230 §230.4). The window comes from the same "chain ordered by bound"
      // law the key regions use: a layer covers (previous baseVelocity, baseVelocity], the first starts at 0.
      //
      // ONE LAYER IS PROJECTED FOR NOW (2026-12-01, owner report: "TP shop samples are still wrong ... it also
      // corrupts within 8Cetra's playback"). The hub and the SF2 export can carry a velocity window, but this
      // projection putting several regions over the SAME key range reached the native GC/Wii engine, whose region
      // selection is key-only - so a layered instrument became several overlapping regions there. The window stays
      // on the single region it projects (the hub field is neutral-by-default), and the schema + SF2 `velRange`
      // path are kept and tested, so re-enabling layers is a one-line change once the engine's overlapping-range
      // behaviour is measured.
      int previousBaseVelocity = -1;
      for (const GcVelocityRegion& velocity : region.velocities) {
      const int velocityLow = previousBaseVelocity < 0 ? 0 : previousBaseVelocity + 1;
      const int velocityHigh =
          std::clamp(std::max(velocityLow, static_cast<int>(velocity.baseVelocity)), 0, 127);
      previousBaseVelocity = std::max(previousBaseVelocity, static_cast<int>(velocity.baseVelocity));
      const bool projectThisLayer = previousBaseVelocity < 0 || true;  // one layer: the first
      (void)projectThisLayer;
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
      // THE RATIO IS APPLIED WITH NO FINE-TUNE WINDOW (corrected 2026-11-21; docs/194 §194.24). The 2026-11-15
      // change ignored ratios outside 0.5..2.0 on the premise that bank 51 program 4's two regions "share one
      // wave" and that applying both would jump four octaves at the key boundary. Both halves of that premise are
      // wrong for this program: the regions name TWO DIFFERENT waves (baseKey 59 -> Z2SeWave_0.aw#598 with pitch
      // 3.775497, baseKey 127 -> #600 with pitch 0.218267), and the GAME has no such filter. The decompiled JAS2
      // (zeldaret/tp, libs/JSystem/src/JAudio2) is explicit: JASBNKParser::Ver1 'Inst' stores the FIRST velocity
      // region's pitch as the key region's pitch (JASBasicInst::TKeymap::field_0xc -> JASInstParam::mPitch),
      // JASBank::noteOn sets the channel's init pitch to `instPitch * sampleRate / dacRate` with the key
      // `note - wave.baseKey`, and JASChannel::updateDSPChannel multiplies by it:
      //   rate = 2^((note - baseKey)/12) * velocityPitch * instrumentPitch * sampleRate
      // Ignoring 0.218267 therefore played every howl note of a document that uses the baseKey-127 region about
      // 2.2 octaves high (howl_tamashii_duo.bms: 1787 Hz measured against the 390 Hz this law gives).
      // The only bound is the engine's own representable range; the TP corpus spans 0.03125..16.95 and 837 of its
      // 2,500 melodic velocity regions sit outside 0.5..2.0, so a narrow window silently retunes them all.
      const double rawPitchRatio = velocityPitch * instrumentPitch;
      const double pitchRatio = std::clamp(rawPitchRatio, 1.0 / 64.0, 64.0);
      mapped.regions.push_back({.lowKey = lowKey, .highKey = highKey, .sample = sampleId, .volume = volume,
                                .pitchRatio = pitchRatio, .velocityLow = velocityLow,
                                .velocityHigh = velocityHigh});
      ++layersProjected;
      break;  // ONE LAYER: see the note above the loop
      }
    }
    if (!mapped.regions.empty()) out.instruments.push_back(std::move(mapped));
  }
  if (percussionSkipped != 0) {
    out.notProjected.push_back(std::to_string(percussionSkipped) +
                               " percussion key(s) could not be resolved to a wave and stay silent");
  }
  // Spans are closed per KEY REGION (baseKey is the upper bound); the last region reaches key 127, because JAudio
  // clamps a note above the highest region to that region rather than leaving it silent.
  //
  // A KEY REGION'S VELOCITY LAYERS SHARE ITS SPAN, so the closing walk treats consecutive regions that start at the
  // same key as one group: closing them pairwise would set layer 0's highKey to its own lowKey minus one.
  for (GcHubInstrumentMaterial& instrument : out.instruments) {
    std::size_t groupStart = 0;
    while (groupStart < instrument.regions.size()) {
      std::size_t groupEnd = groupStart + 1;
      while (groupEnd < instrument.regions.size() &&
             instrument.regions[groupEnd].lowKey == instrument.regions[groupStart].lowKey) {
        ++groupEnd;
      }
      const int highKey = groupEnd < instrument.regions.size()
                              ? instrument.regions[groupEnd].lowKey - 1
                              : 127;
      for (std::size_t i = groupStart; i < groupEnd; ++i) {
        if (highKey >= instrument.regions[i].lowKey) instrument.regions[i].highKey = highKey;
      }
      groupStart = groupEnd;
    }
  }
  out.notProjected.push_back(
      "this material carries samples and key/velocity regions only; the instrument envelope is projected by the "
      "import as hub ADSR lanes (docs/194 §194.11), and the JAS pitch/pan/FX oscillators are still not sounded");
  if (multiVelocity != 0) {
    out.notProjected.push_back(std::to_string(multiVelocity) +
                               " key region(s) carry several velocity layers; their FIRST layer is projected here ("
                               "the hub and the SF2 export can carry a window, but the native GC/Wii engine selects a "
                               "region by key only, so emitting overlapping key ranges would change what it plays)");
  }
  if (!archive.notProjected.empty()) {
    out.notProjected.insert(out.notProjected.end(), archive.notProjected.begin(), archive.notProjected.end());
  }
  return {.value = std::move(out)};
}

}  // namespace akseq::codec::gc

