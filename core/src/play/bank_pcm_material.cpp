// Akao Sequencer — the shared bank -> PCM material builder. See the header for the contract.

#include "akseq/play/bank_pcm_material.h"

#include <algorithm>
#include <span>

namespace akseq::play {
namespace {

constexpr std::size_t kPsxAdpcmBlockBytes = 16;
constexpr std::size_t kPsxAdpcmBlockSamples = 28;

}  // namespace

BankPcmMaterial buildBankPcmMaterial(const AkaoBank& bank) {
  BankPcmMaterial material;
  material.pcm.assign(bank.articulations.size(), std::vector<std::int16_t>{});
  material.sources.resize(bank.articulations.size());
  for (std::size_t index = 0; index < bank.articulations.size(); ++index) {
    const AkaoArticulation& articulation = bank.articulations[index];
    // A BANK BUILT BY AN IMPORTER (IT/NDS/FFX) HAS NO `collections[]`: its primary section IS the bank's own
    // `spuDest`/`samples`, mirrored from collection 0 for exactly this reason. A bank found from an image uses
    // `collectionForArticulation` so an articulation reads the collection that actually uploaded its bytes.
    const AkaoSampleCollection* collection = bank.collectionForArticulation(index);
    std::uint32_t sectionDest = 0;
    const std::vector<std::uint8_t>* sectionSamples = nullptr;
    if (collection != nullptr) {
      sectionDest = collection->spuDest;
      sectionSamples = &collection->samples;
    } else if (bank.collections.empty() && !bank.samples.empty()) {
      sectionDest = bank.spuDest;
      sectionSamples = &bank.samples;
    }
    if (sectionSamples == nullptr || articulation.spuStart < sectionDest) continue;
    const std::size_t offset = articulation.spuStart - sectionDest;
    if (offset + kPsxAdpcmBlockBytes > sectionSamples->size()) continue;
    const std::span<const std::uint8_t> blocks(sectionSamples->data() + offset,
                                               sectionSamples->size() - offset);
    material.pcm[index] = decodeSpuAdpcm(blocks);
    if (material.pcm[index].empty()) continue;
    // THE LOOP IS THE BLOCKS' OWN FLAGS: the final block carries End|Repeat for a looped stream and the block carrying
    // the Loop-Start bit is the loop point. Comparing sample addresses cannot tell a one-shot whose loop address equals
    // its start from a loop-at-start row, which is why the flags decide.
    std::size_t loopStartBlock = 0;
    bool loopStartSeen = false;
    bool looped = false;
    const std::size_t blockCount = blocks.size() / kPsxAdpcmBlockBytes;
    for (std::size_t block = 0; block < blockCount; ++block) {
      const std::uint8_t flags = blocks[block * kPsxAdpcmBlockBytes + 1u];  // byte 0 is filter/shift; byte 1 is flags
      if ((flags & 0x04u) != 0 && !loopStartSeen) {                        // Loop-Start bit
        loopStartBlock = block;
        loopStartSeen = true;
      }
    }
    if (blockCount > 0) {
      const std::uint8_t lastFlags = blocks[(blockCount - 1) * kPsxAdpcmBlockBytes + 1u];
      looped = (lastFlags & 0x02u) != 0 && loopStartSeen;  // End|Repeat
    }
    SdspSampleSource& source = material.sources[index];
    source.pcm = material.pcm[index];
    if (looped) {
      source.looped = true;
      source.loopStartSamples = loopStartBlock * kPsxAdpcmBlockSamples;
      source.loopEndSamples = material.pcm[index].size();
      if (source.loopEndSamples <= source.loopStartSamples + 1) source.looped = false;
    }
    ++material.decodedSamples;
  }
  return material;
}

}  // namespace akseq::play
