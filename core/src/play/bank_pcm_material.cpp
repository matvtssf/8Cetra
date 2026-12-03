// Akao Sequencer — the shared bank -> PCM material builder. See the header for the contract.

#include "akseq/play/bank_pcm_material.h"

#include "akseq/chip/spu_adpcm.h"

#include <algorithm>
#include <span>

namespace akseq::play {
namespace {

constexpr std::size_t kPsxAdpcmBlockBytes = chip::spu::kBlockBytes;
constexpr std::size_t kPsxAdpcmBlockSamples = chip::spu::kSamplesPerBlock;

// TURN A PING-PONG LOOP INTO THE SAME PERIODIC WAVEFORM AS A FORWARD LOOP: [body, reversed body]. The engine has
// one forward cursor, and mirroring preserves the tracker's loop DURATION (2B-2) and therefore its pitch exactly.
// The caller's frames are the module's own; this is not a PSX conversion and it does not touch the loop's phase.
std::size_t mirrorPingPongRegion(std::vector<std::int16_t>* pcm, std::size_t begin, std::size_t end) {
  if (pcm == nullptr || begin + 3 > end || end > pcm->size()) return end;
  const std::size_t body = end - begin;
  const std::size_t mirroredEnd = end + body - 2;
  pcm->resize(mirroredEnd);
  for (std::size_t index = end - 2, write = end; write < mirroredEnd; --index, ++write) {
    (*pcm)[write] = (*pcm)[index];
    if (index == begin + 1) break;
  }
  return mirroredEnd;
}

}  // namespace

BankPcmMaterial buildBankPcmMaterial(const AkaoBank& bank) {
  BankPcmMaterial material;
  material.pcm.assign(bank.articulations.size(), std::vector<std::int16_t>{});
  material.sources.resize(bank.articulations.size());
  for (std::size_t index = 0; index < bank.articulations.size(); ++index) {
    const AkaoArticulation& articulation = bank.articulations[index];
    // AN IMPORTER'S SOURCE PCM WINS, including a looped row: the bank carries the module's exact frames and its
    // own loop points, so the software mixer does not hear the 4-bit ADPCM decode or its 28-sample block-grid
    // loop seam. A NATIVE ROW IS NOT FADED OR CROSSFADED by the renderer: its loop is already the module's.
    if (index < bank.sourcePcm.size() && !bank.sourcePcm[index].pcm.empty()) {
      const AkaoBank::SourcePcm& sourcePcm = bank.sourcePcm[index];
      material.pcm[index] = sourcePcm.pcm;
      SdspSampleSource& source = material.sources[index];
      source.nativeSource = true;
      source.sourceRateHz = sourcePcm.sampleRate > 0 ? static_cast<double>(sourcePcm.sampleRate) : 0.0;
      source.rootKey = sourcePcm.rootKey >= 0 ? sourcePcm.rootKey : -1;
      source.tuneCents = sourcePcm.tuneCents;
      const std::size_t pcmSize = material.pcm[index].size();
      const auto regionEnd = [pcmSize](std::uint32_t end) {
        return end == 0 ? pcmSize : std::min<std::size_t>(end, pcmSize);
      };
      // THE NORMAL LOOP. When a sustain loop is also present the normal loop is the post-key-off region, so a
      // ping-pong mirror is only applied when the two regions cannot overlap (otherwise the mirror would rewrite
      // the frames the held phase is sounding). A sustain-only sample carries no normal loop here.
      std::size_t loopStart = std::min<std::size_t>(sourcePcm.loopStart, pcmSize);
      std::size_t loopEnd = regionEnd(sourcePcm.loopEnd);
      bool looped = sourcePcm.looped && loopStart + 1 < loopEnd;
      if (looped && sourcePcm.pingPong && !sourcePcm.sustainLooped) {
        loopEnd = mirrorPingPongRegion(&material.pcm[index], loopStart, loopEnd);
      }
      source.pcm = material.pcm[index];
      source.looped = looped;
      source.loopStartSamples = looped ? loopStart : 0;
      source.loopEndSamples = looped ? loopEnd : pcmSize;
      // IT'S SUSTAIN LOOP (while the key is held). A ping-pong sustain loop is approximated forward: mirroring it
      // would rewrite the same buffer the normal loop may share. Named in the bank build's report.
      if (sourcePcm.sustainLooped) {
        const std::size_t sustainStart = std::min<std::size_t>(sourcePcm.sustainStart, pcmSize);
        const std::size_t sustainEnd = regionEnd(sourcePcm.sustainEnd);
        if (sustainStart + 1 < sustainEnd) {
          source.sustainLooped = true;
          source.sustainStartSamples = sustainStart;
          source.sustainEndSamples = sustainEnd;
        }
      }
      ++material.decodedSamples;
      ++material.nativeSamples;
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
    if (articulation.unityKey >= 0) {
      source.sourceRateHz = 44100.0;
      source.rootKey = articulation.unityKey;
      source.tuneCents = articulation.fineTuneCents;
    }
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
