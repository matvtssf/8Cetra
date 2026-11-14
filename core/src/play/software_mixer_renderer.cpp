// Akao Sequencer — the software-mixer renderer implementation. See the header for the contract and the named limits.

#include "akseq/play/software_mixer_renderer.h"

#include <algorithm>
#include <utility>

namespace akseq::play {
namespace {

constexpr std::size_t kPsxAdpcmBlockBytes = 16;
constexpr std::size_t kPsxAdpcmBlockSamples = 28;

}  // namespace

SoftwareMixerRenderer::SoftwareMixerRenderer(const SoftwareMixerConfig& config, const AkaoBank& bank)
    : config_(config), bank_(bank) {}

bool SoftwareMixerRenderer::configureFromPlan(const HubSchedule& schedule, std::string* error) {
  // THE MATERIAL: every merged articulation row becomes one candidate sample, decoded ONCE by the chip's own PSX-ADPCM
  // decoder from the collection whose SPU window the row addresses. A row that cannot be located is left empty and the
  // engine counts the notes that asked for it as missing (never silently dropped).
  pcm_.assign(bank_.articulations.size(), std::vector<std::int16_t>{});
  decodedSamples_ = 0;
  SdspEngineConfig engineConfig;
  engineConfig.sampleRate = config_.sampleRate;
  engineConfig.maxVoices = config_.maxVoices;
  engineConfig.masterVolume = config_.masterVolume;
  engineConfig.samples.resize(bank_.articulations.size());
  for (std::size_t index = 0; index < bank_.articulations.size(); ++index) {
    const AkaoArticulation& articulation = bank_.articulations[index];
    // A BANK BUILT BY AN IMPORTER (IT/NDS) HAS NO `collections[]`: its primary section IS the bank's own
    // `spuDest`/`samples`, mirrored from collection 0 for exactly this reason. A bank found from an image uses
    // `collectionForArticulation` so an articulation reads the collection that actually uploaded its bytes.
    const AkaoSampleCollection* collection = bank_.collectionForArticulation(index);
    std::uint32_t sectionDest = 0;
    const std::vector<std::uint8_t>* sectionSamples = nullptr;
    if (collection != nullptr) {
      sectionDest = collection->spuDest;
      sectionSamples = &collection->samples;
    } else if (bank_.collections.empty() && !bank_.samples.empty()) {
      sectionDest = bank_.spuDest;
      sectionSamples = &bank_.samples;
    }
    if (sectionSamples == nullptr || articulation.spuStart < sectionDest) continue;
    const std::size_t offset = articulation.spuStart - sectionDest;
    if (offset + kPsxAdpcmBlockBytes > sectionSamples->size()) continue;
    const std::span<const std::uint8_t> blocks(sectionSamples->data() + offset,
                                               sectionSamples->size() - offset);
    pcm_[index] = decodeSpuAdpcm(blocks);
    if (pcm_[index].empty()) continue;
    // THE LOOP IS THE BLOCKS' OWN FLAGS (docs/167 §167.5.1's PSX law): the final block carries End|Repeat for a looped
    // stream, and the block carrying the Loop-Start bit is the loop point. Comparing sample addresses cannot tell a
    // one-shot whose loop address equals its start from a loop-at-start row, which is why the flags decide.
    std::size_t loopStartBlock = 0;
    bool loopStartSeen = false;
    bool looped = false;
    const std::size_t blockCount = blocks.size() / kPsxAdpcmBlockBytes;
    for (std::size_t block = 0; block < blockCount; ++block) {
      const std::uint8_t flags = blocks[block * kPsxAdpcmBlockBytes + 1u];  // byte 0 is filter/shift; byte 1 is flags
      if ((flags & 0x04u) != 0 && !loopStartSeen) {  // Loop-Start bit
        loopStartBlock = block;
        loopStartSeen = true;
      }
    }
    if (blockCount > 0) {
      const std::uint8_t lastFlags = blocks[(blockCount - 1) * kPsxAdpcmBlockBytes + 1u];
      looped = (lastFlags & 0x02u) != 0 && loopStartSeen;  // End|Repeat
    }
    SdspSampleSource& source = engineConfig.samples[index];
    source.pcm = pcm_[index];
    if (looped) {
      source.looped = true;
      source.loopStartSamples = loopStartBlock * kPsxAdpcmBlockSamples;
      source.loopEndSamples = pcm_[index].size();
      if (source.loopEndSamples <= source.loopStartSamples + 1) {
        source.looped = false;
      }
    }
    ++decodedSamples_;
  }
  const bool configured = engine_.configure(engineConfig, schedule, error);
  return configured;
}

void SoftwareMixerRenderer::reset() noexcept { engine_.reset(); }

void SoftwareMixerRenderer::releaseAll() noexcept { engine_.releaseAll(); }

void SoftwareMixerRenderer::render(float* left, float* right, std::size_t frames) noexcept {
  engine_.render(left, right, frames);
}

std::uint64_t SoftwareMixerRenderer::frameAtTick(std::int32_t tick) const noexcept {
  return engine_.frameAtTick(tick);
}

std::int32_t SoftwareMixerRenderer::tickAtFrame(std::uint64_t frame) const noexcept {
  return engine_.tickAtFrame(frame);
}

std::int32_t SoftwareMixerRenderer::lengthTicks() const noexcept { return engine_.lengthTicks(); }

std::size_t SoftwareMixerRenderer::soundingVoiceCount() const noexcept { return engine_.soundingVoiceCount(); }

SdspVoiceView SoftwareMixerRenderer::voiceView(std::size_t slot) const noexcept { return engine_.voiceView(slot); }

RendererStatus SoftwareMixerRenderer::status() const noexcept {
  const SdspEngineStatus& engineStatus = engine_.status();
  RendererStatus out;
  out.notesStarted = engineStatus.notesStarted;
  out.notesStolen = engineStatus.notesStolen;
  out.missingSamples = engineStatus.missingSamples;
  out.notesEnded = engineStatus.notesEnded;
  out.activeVoices = engineStatus.activeVoices;
  return out;
}

std::size_t SoftwareMixerRenderer::plannedNotes() const noexcept { return engine_.plannedNotes(); }

std::size_t SoftwareMixerRenderer::plannedNotesWithSample() const noexcept {
  return engine_.plannedNotesWithSample();
}

}  // namespace akseq::play
