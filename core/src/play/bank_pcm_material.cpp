// Akao Sequencer — the shared bank -> PCM material builder. See the header for the contract.

#include "akseq/play/bank_pcm_material.h"

#include "akseq/chip/spu_adpcm.h"

#include <algorithm>
#include <span>

namespace akseq::play {
namespace {

constexpr std::size_t kPsxAdpcmBlockBytes = chip::spu::kBlockBytes;
constexpr std::size_t kPsxAdpcmBlockSamples = chip::spu::kSamplesPerBlock;

}  // namespace

BankPcmMaterial buildBankPcmMaterial(const AkaoBank& bank) {
  BankPcmMaterial material;
  material.pcm.assign(bank.articulations.size(), std::vector<std::int16_t>{});
  material.sources.resize(bank.articulations.size());
  for (std::size_t index = 0; index < bank.articulations.size(); ++index) {
    const AkaoArticulation& articulation = bank.articulations[index];
    // AN IMPORTER'S SOURCE PCM WINS FOR A ONE-SHOT. The IT bank carries the exact frames it encoded; decoding
    // the 4-bit ADPCM back is lossy and quiet samples are where that quantisation is audible (docs/221 §8). A
    // LOOPED row keeps the ADPCM decode: the encoder's loop grid, repeated body and block padding are what
    // make its loop seamless, while the source frame's loop end is on the source grid. The PCM is already at
    // the articulation's storage rate, so the same unity key/tune describe its pitch.
    if (index < bank.sourcePcm.size() && !bank.sourcePcm[index].pcm.empty() &&
        !bank.sourcePcm[index].looped) {
      const AkaoBank::SourcePcm& sourcePcm = bank.sourcePcm[index];
      material.pcm[index] = sourcePcm.pcm;
      SdspSampleSource& source = material.sources[index];
      source.pcm = material.pcm[index];
      source.looped = false;
      source.loopStartSamples = 0;
      source.loopEndSamples = material.pcm[index].size();
      ++material.decodedSamples;
      continue;
    }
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

    // BOUND EACH ARTICULATION BY ITS ADPCM END FLAG AND NEXT SIBLING SPU START.
    // `decodeSpuAdpcm` decodes an entire buffer without stopping at `loopEnd` (flags & 0x01); passing
    // the remainder of `sectionSamples` decoded every later sample in the bank into each voice and
    // stamped the final library block's loop flag on every sample.
    std::size_t end = sectionSamples->size();
    const auto& siblings = collection != nullptr ? collection->articulations : bank.articulations;
    for (const AkaoArticulation& other : siblings) {
      if (other.spuStart <= articulation.spuStart || other.spuStart < sectionDest) continue;
      const std::size_t candidate = other.spuStart - sectionDest;
      if (candidate < end) end = candidate;
    }

    std::vector<std::int16_t> pcm;
    chip::spu::History history{};
    std::size_t loopStartBlock = 0;
    bool loopStartSeen = false;
    std::size_t waveLoopEnd = 0;
    bool waveLoopEndSeen = false;
    bool waveLoopRepeat = false;

    for (std::size_t pos = offset; pos + kPsxAdpcmBlockBytes <= end; pos += kPsxAdpcmBlockBytes) {
      chip::spu::Block block;
      chip::spu::decodeBlock(sectionSamples->data() + pos, block, history);
      pcm.insert(pcm.end(), block.samples.begin(), block.samples.end());
      if (block.loopStart && !loopStartSeen) {
        loopStartBlock = (pos - offset) / kPsxAdpcmBlockBytes;
        loopStartSeen = true;
      }
      if (block.loopEnd) {
        waveLoopEnd = pcm.size();
        waveLoopEndSeen = true;
        waveLoopRepeat = block.loopRepeat;
        break;
      }
    }

    if (pcm.empty()) continue;
    material.pcm[index] = std::move(pcm);

    SdspSampleSource& source = material.sources[index];
    source.pcm = material.pcm[index];
    if (waveLoopEndSeen && waveLoopRepeat) {
      const std::size_t loopStartSample =
          loopStartSeen
              ? loopStartBlock * kPsxAdpcmBlockSamples
              : (articulation.spuLoop > articulation.spuStart &&
                         (articulation.spuLoop - articulation.spuStart) < (end - offset)
                     ? ((articulation.spuLoop - articulation.spuStart) / kPsxAdpcmBlockBytes) *
                           kPsxAdpcmBlockSamples
                     : 0);
      if (waveLoopEnd > loopStartSample + 1) {
        source.looped = true;
        source.loopStartSamples = loopStartSample;
        source.loopEndSamples = waveLoopEnd;
      }
    }
    ++material.decodedSamples;
  }
  return material;
}

}  // namespace akseq::play
