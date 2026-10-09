// Akao Sequencer — the real FF7 sample bank. See `akseq/play/akao_bank.h` for the two-collection
// design and why the second one is the difference between a silent passage and One-Winged Angel's
// choir.

#include "akseq/play/akao_bank.h"

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_adsr.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace akseq::play {

// Compose the SPU's 32-bit ADSR register from the eight AKAO rate/mode bytes, exactly as VGMTrans
// does. The bit positions are the documented ones (see chip/spu_adsr.h): attack is shift 14-10 and
// step 9-8, so the 7-bit AKAO attack rate spans bits 14-8 directly; likewise sustain spans 12-6.
chip::spu::EnvelopeRegister adsrFromFields(const std::uint8_t* b) noexcept {
  const std::uint8_t attackRate = b[0];
  const std::uint8_t decayRate = b[1];
  const std::uint8_t sustainLevel = b[2];
  const std::uint8_t sustainRate = b[3];
  const std::uint8_t releaseRate = b[4];
  const std::uint8_t attackMode = b[5];
  const std::uint8_t sustainMode = b[6];
  const std::uint8_t releaseMode = b[7];

  const std::uint16_t adsr1 = static_cast<std::uint16_t>(
      ((attackMode & 4u) ? 0x8000u : 0u) | (static_cast<std::uint16_t>(attackRate & 0x7Fu) << 8) |
      (static_cast<std::uint16_t>(decayRate & 0x0Fu) << 4) |
      static_cast<std::uint16_t>(sustainLevel & 0x0Fu));
  const std::uint16_t adsr2 = static_cast<std::uint16_t>(
      ((sustainMode & 4u) ? 0x8000u : 0u) | ((sustainMode & 2u) ? 0x4000u : 0u) |
      (static_cast<std::uint16_t>(sustainRate & 0x7Fu) << 6) |
      ((releaseMode & 4u) ? 0x0020u : 0u) | static_cast<std::uint16_t>(releaseRate & 0x1Fu));

  const std::uint32_t word = (static_cast<std::uint32_t>(adsr2) << 16) | adsr1;
  return chip::spu::EnvelopeRegister::fromRegister(word);
}

namespace {

constexpr std::size_t kArtSize = 0x40;
constexpr std::size_t kHeaderOffsetToSamples = 0x10;
constexpr std::uint32_t kSpuRamSize = 0x80000;
// A ceiling on how many sections one image may contribute. Two is what FF7 has; the cap only stops a
// pathological image from making this quadratic.
constexpr std::size_t kMaxSections = 4;
// The reference's own size window for a sample section, kept: collection 1 is 0x75F90 and collection
// 2 is 0x3D4E0, both comfortably inside it.
constexpr std::uint32_t kMinSectionSize = 0x10000u;
constexpr std::uint32_t kMaxSectionSize = 0x80000u;

std::uint32_t readLe32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool headerAt(const std::uint8_t* data, std::size_t size, std::size_t o, std::uint32_t* destOut,
              std::uint32_t* sizeOut, std::size_t* samplesAtOut) noexcept {
  const std::uint32_t dest = readLe32(data + o);
  const std::uint32_t sampleSize = readLe32(data + o + 4);
  // A SPU destination is 8-byte aligned, because a voice's start address is, and the sample section
  // is copied there as whole BRR blocks. Requiring alignment costs nothing and prunes seven eighths
  // of the offsets before the expensive part.
  if (dest < 0x1000u || (dest & 7u) != 0) return false;
  if (sampleSize < kMinSectionSize || sampleSize > kMaxSectionSize) return false;
  const std::size_t samplesAt = o + kHeaderOffsetToSamples;
  if (samplesAt + sampleSize > size) return false;
  // VGMTrans documents that a sample section begins with sixteen zero bytes, and articulation 0
  // starts exactly at the destination address. Both must hold.
  for (int i = 0; i < 16; ++i) {
    if (data[samplesAt + static_cast<std::size_t>(i)] != 0) return false;
  }
  *destOut = dest;
  *sizeOut = sampleSize;
  *samplesAtOut = samplesAt;
  return true;
}

AkaoArticulation readArticulation(const std::uint8_t* p) noexcept {
  AkaoArticulation art;
  art.spuStart = readLe32(p);
  art.spuLoop = readLe32(p + 4);
  art.adsr = adsrFromFields(p + 8);
  std::memcpy(art.adsrFields.data(), p + 8, art.adsrFields.size());
  // Base pitch for C: the sample's natural playback rate as a 12.4-ish fixed point, where 4096 means
  // "plays at its own rate". Mirrors VGMTrans's unity-key derivation.
  const std::uint32_t basePitch = readLe32(p + 0x10);
  const double multiplier = static_cast<double>(basePitch) / 4096.0;
  const double cents = std::log2(multiplier > 0.0 ? multiplier : 1.0) * 1200.0;
  art.unityKey = 72 - static_cast<int>(cents / 100.0);
  art.fineTuneCents = static_cast<int>(cents) % 100;
  return art;
}

// A record is plausible when its addresses land inside the sample section, the sustain level field
// is clean, and enough of its twelve base pitches look like fixed-point rates rather than noise.
bool looksLikeArticulation(const std::uint8_t* p, std::uint32_t dest, std::uint32_t end) noexcept {
  const std::uint32_t start = readLe32(p);
  const std::uint32_t loop = readLe32(p + 4);
  if (start < dest || start > end) return false;
  if (loop < start || loop > end) return false;
  if ((p[0x0A] & 0xF0u) != 0) return false;
  int sane = 0;
  for (int k = 0; k < 12; ++k) {
    const std::uint32_t pitch = readLe32(p + 0x10 + 4 * k);
    if (pitch >= 0x0200u && pitch <= 0x10000u) ++sane;
  }
  return sane >= 8;
}

std::size_t runLength(const std::uint8_t* base, std::size_t available, std::uint32_t dest,
                      std::uint32_t end, std::size_t limit) noexcept {
  std::size_t n = 0;
  while (n < limit && (n + 1) * kArtSize <= available) {
    if (!looksLikeArticulation(base + n * kArtSize, dest, end)) break;
    ++n;
  }
  return n;
}

// The table offset of the best record run in the padding window that follows a sample section, with
// the run length written to `runOut`. Shared by both passes so the two cannot drift apart.
std::size_t bestTableAfter(const std::uint8_t* data, std::size_t size, std::size_t afterSamples,
                           std::uint32_t dest, std::uint32_t end, std::size_t* runOut) noexcept {
  std::size_t bestRun = 0;
  std::size_t bestAt = 0;
  const std::size_t window = std::min<std::size_t>(size - afterSamples, 0x1000);
  for (std::size_t pad = 0; pad + kArtSize <= window; pad += 4) {
    const std::size_t n =
        runLength(data + afterSamples + pad, size - afterSamples - pad, dest, end, 400);
    if (n > bestRun) {
      bestRun = n;
      bestAt = afterSamples + pad;
    }
    if (bestRun >= 32) break;
  }
  *runOut = bestRun;
  return bestAt;
}

}  // namespace

std::optional<AkaoBank> AkaoBank::find(std::span<const std::uint8_t> image) {
  const std::uint8_t* data = image.data();
  const std::size_t size = image.size();
  if (size < 0x100) return std::nullopt;

  AkaoBank best;
  std::size_t bestRun = 0;
  std::size_t bestTableAt = 0;

  // ---------------------------------------------------------------------------------------------
  // PASS 1 - the PRIMARY collection. Deliberately the same search, and the same scoring, as before
  // collection 2 existed: 89 of the 90 songs have exactly one section and their bank must not move.
  // ---------------------------------------------------------------------------------------------
  for (std::size_t o = 0; o + kHeaderOffsetToSamples + 16 <= size; o += 4) {
    std::uint32_t dest = 0;
    std::uint32_t sampleSize = 0;
    std::size_t samplesAt = 0;
    if (!headerAt(data, size, o, &dest, &sampleSize, &samplesAt)) continue;
    if (dest > 0x8000u) continue;  // the primary's own historical window, unchanged

    const std::uint32_t end = dest + sampleSize;
    const std::size_t afterSamples = samplesAt + sampleSize;
    if (afterSamples + kArtSize > size) continue;

    // The table follows the samples, possibly after a little padding, so allow a small window.
    std::size_t bestHere = 0;
    const std::size_t bestAt = bestTableAfter(data, size, afterSamples, dest, end, &bestHere);
    if (bestHere > bestRun) {
      bestRun = bestHere;
      bestTableAt = bestAt;
      best.spuDest = dest;
      best.sampleOffsetInImage = static_cast<std::uint32_t>(samplesAt);
      best.sampleSize = sampleSize;
      best.samples.assign(data + samplesAt, data + samplesAt + sampleSize);
      best.articulations.clear();
      for (std::size_t i = 0; i < bestHere; ++i) {
        best.articulations.push_back(readArticulation(data + bestAt + i * kArtSize));
      }
    }
  }

  if (bestRun < 8 || best.articulations.empty()) return std::nullopt;

  AkaoSampleCollection primary;
  primary.spuDest = best.spuDest;
  primary.sampleOffsetInImage = best.sampleOffsetInImage;
  primary.sampleSize = best.sampleSize;
  primary.samples = best.samples;
  primary.startingArtId = 0;
  primary.articulations = best.articulations;
  best.collections.push_back(std::move(primary));

  // ---------------------------------------------------------------------------------------------
  // PASS 2 - FURTHER collections, found by SHAPE and identified by OVERLAP. This is what reads
  // One-Winged Angel's choir.
  //
  // WHY STRUCTURAL AND NOT THE REFERENCE'S OFFSETS. For a whole round this project's measurement of
  // the second collection's offsets and VGMTrans' hard-coded ones disagreed by exactly 0x800 - the
  // PSF frame offset - and both sides had byte evidence. A reader that finds the section by its OWN
  // shape (`dest`, `size`, the sixteen zero bytes, the record run that follows) and then derives the
  // id from the records themselves cannot be wrong about a frame, and it is the principle this file
  // already stated: found structurally rather than by hard-coded offsets.
  //
  // HOW THE ID IS DERIVED. The reference hard-codes `starting_art_id = 53` for this collection; that
  // 53 is not a guess, it is the index of the primary record this collection's FIRST record
  // duplicates. Measured on the real image: the whole 64-byte record at collection 2's table equals
  // collection 1's record 53, and 53 is the ONLY index that matches. So the constant is derived, and
  // a test asserts the derivation yields 53.
  // ---------------------------------------------------------------------------------------------
  for (std::size_t o = 0; o + kHeaderOffsetToSamples + 16 <= size; o += 4) {
    if (best.collections.size() >= kMaxSections) break;
    std::uint32_t dest = 0;
    std::uint32_t sampleSize = 0;
    std::size_t samplesAt = 0;
    if (!headerAt(data, size, o, &dest, &sampleSize, &samplesAt)) continue;
    if (dest >= kSpuRamSize) continue;
    if (samplesAt == best.sampleOffsetInImage) continue;
    if (dest == best.spuDest) continue;  // the primary seen again through a different header

    const std::uint32_t end = dest + sampleSize;
    const std::size_t afterSamples = samplesAt + sampleSize;
    if (afterSamples + kArtSize > size) continue;

    std::size_t run = 0;
    const std::size_t tableAt = bestTableAfter(data, size, afterSamples, dest, end, &run);
    if (run == 0 || tableAt == bestTableAt) continue;

    // THE IDENTIFICATION, and the only thing that admits a second section: its first record must be
    // a record the primary already has, and exactly one of them. Value equality over the whole 64
    // bytes is specific enough that a coincidence is not a live risk, which is why no offset and no
    // count is hard-coded here.
    const std::uint8_t* firstRecord = data + tableAt;
    std::size_t id = best.articulations.size();
    std::size_t matches = 0;
    for (std::size_t i = 0; i < best.articulations.size(); ++i) {
      const std::uint8_t* primaryRecord = data + bestTableAt + i * kArtSize;
      if (std::memcmp(primaryRecord, firstRecord, kArtSize) != 0) continue;
      ++matches;
      id = i;
      if (matches > 1) break;
    }
    if (matches != 1) continue;

    const std::uint32_t primaryEnd = best.spuDest + best.sampleSize;
    std::uint32_t targetDest = dest;
    if (dest < primaryEnd && dest + sampleSize > best.spuDest) {
      // Overlaps the primary collection in SPU RAM. Relocate to non-overlapping area
      // (above 512 KB, e.g. 0x80000) so choir samples never overwrite legitimate samples in RAM.
      targetDest = std::max(0x80000u, (primaryEnd + 0x7FFu) & ~0x7FFu);
    }

    AkaoSampleCollection extra;
    extra.spuDest = targetDest;
    extra.sampleOffsetInImage = static_cast<std::uint32_t>(samplesAt);
    extra.sampleSize = sampleSize;
    extra.samples.assign(data + samplesAt, data + samplesAt + sampleSize);
    extra.startingArtId = static_cast<std::uint32_t>(best.articulations.size());
    for (std::size_t i = 0; i < run; ++i) {
      AkaoArticulation art = readArticulation(data + tableAt + i * kArtSize);
      if (targetDest != dest) {
        if (art.spuStart >= dest) art.spuStart = targetDest + (art.spuStart - dest);
        if (art.spuLoop >= dest) art.spuLoop = targetDest + (art.spuLoop - dest);
      }
      extra.articulations.push_back(art);
    }
    best.collections.push_back(std::move(extra));
  }

  // ---------------------------------------------------------------------------------------------
  // THE MERGE - additional collections are assigned their OWN sample numbers and articulations,
  // appended after the primary collection (e.g. choir samples at 93..98).
  // Primary articulations (0..92: tom, drumroll, Kbass, banjo, fiddle, etc.) are kept intact.
  // ---------------------------------------------------------------------------------------------
  for (std::size_t ci = 1; ci < best.collections.size(); ++ci) {
    const AkaoSampleCollection& extra = best.collections[ci];
    for (const auto& art : extra.articulations) {
      best.articulations.push_back(art);
    }
  }

  return best;
}

const AkaoSampleCollection* AkaoBank::collectionForArticulation(std::size_t index) const noexcept {
  for (const auto& c : collections) {
    if (index >= c.startingArtId && index < c.startingArtId + c.articulations.size()) {
      return &c;
    }
  }
  return collections.empty() ? nullptr : &collections.front();
}

namespace {

// Copy one section into sound RAM at its own destination, whole 16-byte BRR blocks at a time.
void uploadSection(chip::spu::Ram& ram, std::uint32_t dest,
                   const std::vector<std::uint8_t>& samples) noexcept {
  if (samples.empty()) return;
  const std::uint32_t firstBlock = dest / 16u;
  const std::size_t blocks = samples.size() / 16u;
  for (std::size_t i = 0; i < blocks; ++i) {
    ram.writeFileBlock(firstBlock + static_cast<std::uint32_t>(i), samples.data() + i * 16u);
  }
}

}  // namespace

void AkaoBank::upload(chip::spu::Ram& ram) const noexcept {
  // EVERY SECTION, IN ORDER. The order is the mechanism, not a detail: collection 1 and collection 2
  // overlap in RAM (0x1010..0x76FA0 against 0x38560..0x75A40), so whichever is written last owns the
  // bytes at the addresses both of them name. Measured on a captured real SPU RAM: the bytes at
  // 0x38560 are collection 2's, not collection 1's - so the hardware wrote collection 2 last, and so
  // does this.
  if (!collections.empty()) {
    for (const AkaoSampleCollection& c : collections) uploadSection(ram, c.spuDest, c.samples);
    return;
  }
  // A bank built by hand rather than found - the app's ADSR editor copies one and changes fields -
  // has no `collections`, so the primary fields are the whole story.
  uploadSection(ram, spuDest, samples);
}

std::uint16_t AkaoBank::pitchFor(int key, std::size_t articulation, unsigned outputRate) const noexcept {
  if (articulations.empty()) return chip::spu::kPitchUnity;
  const AkaoArticulation& art = articulations[std::min(articulation, articulations.size() - 1)];
  const double semitones = static_cast<double>(key - art.unityKey) + art.fineTuneCents / 100.0;
  const double ratio = std::pow(2.0, semitones / 12.0);
  // THE STEP IS IN SOURCE SAMPLES PER OUTPUT SAMPLE, SO UNITY IS ONLY 0x1000 AT 44100 Hz.
  //
  // This used to be `kPitchUnity * ratio` and nothing else, which is the hardware's answer only when
  // the output rate is the chip's own. The preview path (player.cpp's pitchFor) divides by
  // `sampleRate`; this one did not, because it did not know the rate at all. The consequence, measured
  // through the real Player: every song using the real bank played 48000/44100 = 1.08844x fast at
  // 48000 Hz - +147.0 cents, which is what "a bit sharp" was. At 44100 the factor is exactly 1, which
  // is why psfinfo, every test and every 44100 render were all correct and the fault only appeared
  // once this app moved to 48000.
  //
  // A voice at register p consumes (p / 0x1000) * outputRate source samples a second, so scaling the
  // register by kSpuNativeRate/outputRate makes that (p/0x1000) * 44100 - the sample's own rate,
  // independent of the host's - and 0x1000 means 44100 Hz again, as spu_pitch.h defines it.
  const double rateScale = outputRate > 0
                               ? static_cast<double>(chip::spu::kSpuNativeRate) /
                                     static_cast<double>(outputRate)
                               : 1.0;
  long value = std::lround(static_cast<double>(chip::spu::kPitchUnity) * ratio * rateScale);
  if (value < 1) value = 1;
  if (value >= chip::spu::kPitchMax) value = chip::spu::kPitchMax - 1;
  return static_cast<std::uint16_t>(value);
}

// =============================================================================
// BRR -> PCM
// =============================================================================
namespace {

std::int32_t clamp16i(std::int32_t value) noexcept {
  if (value > 0x7FFF) return 0x7FFF;
  if (value < -0x8000) return -0x8000;
  return value;
}

}  // namespace

BrrStream decodeBrr(std::span<const std::uint8_t> brr) noexcept {
  BrrStream out;
  std::int32_t p1 = 0;
  std::int32_t p2 = 0;

  std::size_t at = 0;
  while (at + 9 <= brr.size()) {
    const std::uint8_t* const block = brr.data() + at;
    const std::uint8_t header = block[0];
    const int shift = header >> 4;
    const int filter = (header >> 2) & 3;
    const bool loopFlag = (header & 2) != 0;
    const bool endFlag = (header & 1) != 0;
    // NINE BYTES PER BLOCK, one header and eight data bytes. Advancing by one here was a real bug
    // caught the first time this was measured: every subsequent "header" was a data byte, so the
    // decode ended at the first data byte with bit 0 set and instruments came out 40x short.
    at += 9;

    for (int byte = 0; byte < 8; ++byte) {
      const std::uint8_t packed = block[1 + static_cast<std::size_t>(byte)];
      // HIGH NIBBLE FIRST, then low: the S-DSP's own order, and the one the Python reference uses.
      for (int half = 0; half < 2; ++half) {
        int nibble = half == 0 ? (packed >> 4) : (packed & 0x0F);
        if (nibble >= 8) nibble -= 16;

        // Shift 13..15 behave as 9 on hardware; the Python reference expresses that as
        // `(nibble >> 1) << 12`, which is the same substitution written in the sample domain.
        const std::int32_t sample = shift <= 12 ? (nibble << shift) : ((nibble >> 1) << 12);

        std::int32_t value = 0;
        switch (filter) {
          case 0:
            value = sample;
            break;
          case 1:
            value = sample + p1 + ((-p1) >> 4);
            break;
          case 2:
            value = sample + (p1 << 1) + ((-((p1 << 1) + p1)) >> 5) - p2 + (p2 >> 4);
            break;
          default:
            value = sample + (p1 << 1) + ((-((p1 << 1) + (p1 << 2) + (p1 << 3))) >> 6) - p2 +
                    (((p2 << 1) + p2) >> 4);
            break;
        }

        value = clamp16i(value);
        p2 = p1;
        p1 = value;
        out.pcm.push_back(static_cast<std::int16_t>(value));
      }
    }

    ++out.blocks;
    if (endFlag) {
      out.ended = true;
      out.looped = loopFlag;
      break;
    }
  }
  return out;
}

// =============================================================================
// PCM -> SPU ADPCM (the inverse of chip/spu_adpcm.cpp)
// =============================================================================
namespace {

// The decoder's predictor, restated here rather than reached for, because it is private there and the
// encoder must minimize exactly this quantity: two separately truncated products, not one rounded
// division. See spu_adpcm.cpp for the sources that settled it.
[[nodiscard]] inline std::int32_t adpcmPredict(std::int32_t old, std::int32_t older,
                                               chip::spu::FilterCoefficients coefficients) noexcept {
  return ((old * coefficients.positive) >> 6) + ((older * coefficients.negative) >> 6);
}

// Nearest multiple of `step` to `residual`, ties away from zero, clamped into the nibble's range.
// `step` is the decoder's `1 << (12 - shift)`, so shift 12 is the finest quantization available.
[[nodiscard]] inline std::int32_t quantizeNibble(std::int32_t residual, std::int32_t step) noexcept {
  std::int32_t n = residual >= 0 ? (residual + step / 2) / step : -((-residual + step / 2) / step);
  if (n > 7) n = 7;
  if (n < -8) n = -8;
  return n;
}

}  // namespace

AdpcmStream encodeSpuAdpcm(std::span<const std::int16_t> pcm, std::int64_t loopStartSample) {
  AdpcmStream out;
  out.sourceSamples = pcm.size();

  const std::size_t blockCount = (pcm.size() + chip::spu::kSamplesPerBlock - 1) /
                                 chip::spu::kSamplesPerBlock;
  out.blocks.assign(blockCount * chip::spu::kBlockBytes, 0);
  out.info.resize(blockCount);
  out.codedSamples = blockCount * chip::spu::kSamplesPerBlock;

  std::int64_t loopBlock = -1;
  if (loopStartSample >= 0 && static_cast<std::size_t>(loopStartSample) < pcm.size() &&
      blockCount > 0) {
    // ROUNDED DOWN, and the rounded value is what the caller gets back in `loopBlock`: a loop point
    // that is not a block boundary cannot be expressed by the repeat address in this model, so the
    // honest thing is to say which block it became rather than to pretend the point was kept.
    loopBlock = loopStartSample / static_cast<std::int64_t>(chip::spu::kSamplesPerBlock);
    if (loopBlock >= static_cast<std::int64_t>(blockCount)) {
      loopBlock = static_cast<std::int64_t>(blockCount) - 1;
    }
    if (loopBlock < 0) loopBlock = 0;
    out.looped = true;
    out.loopBlock = static_cast<std::size_t>(loopBlock);
  }

  std::int32_t old = 0;
  std::int32_t older = 0;

  for (std::size_t b = 0; b < blockCount; ++b) {
    double bestError = -1.0;
    int bestFilter = 0;
    int bestShift = 0;
    std::array<std::int32_t, chip::spu::kSamplesPerBlock> bestNibbles{};
    std::int32_t bestOld = 0;
    std::int32_t bestOlder = 0;

    // THE EXHAUSTIVE SEARCH, over the five filters and the thirteen usable shifts. Shift 13..15 are
    // excluded because the decoder substitutes 9 for them, so an encoder that chose one would be
    // optimizing a different arithmetic than the hardware performs. The error is accumulated with the
    // decoder's own recursion - each sample predicted from the DECODED previous samples, and those
    // samples clamped to 16 bits - which is why the winning pair is the pair the hardware will
    // actually reproduce, not the pair that looks best against the original waveform.
    for (int filter = 0; filter <= 4; ++filter) {
      const chip::spu::FilterCoefficients coefficients =
          chip::spu::filterCoefficients(static_cast<std::uint8_t>(filter));
      for (int shift = 0; shift <= 12; ++shift) {
        const std::int32_t step = 1 << (12 - shift);
        std::int32_t o = old;
        std::int32_t oo = older;
        double error = 0.0;
        std::array<std::int32_t, chip::spu::kSamplesPerBlock> nibbles{};

        for (std::size_t i = 0; i < chip::spu::kSamplesPerBlock; ++i) {
          const std::size_t at = b * chip::spu::kSamplesPerBlock + i;
          const std::int32_t target = at < pcm.size() ? static_cast<std::int32_t>(pcm[at]) : 0;
          const std::int32_t n = quantizeNibble(
              target - adpcmPredict(o, oo, coefficients), step);
          const std::int32_t decoded = clamp16i(adpcmPredict(o, oo, coefficients) + n * step);
          const double diff = static_cast<double>(decoded - target);
          error += diff * diff;
          nibbles[i] = n;
          oo = o;
          o = decoded;
        }

        if (bestError < 0.0 || error < bestError) {
          bestError = error;
          bestFilter = filter;
          bestShift = shift;
          bestNibbles = nibbles;
          bestOld = o;
          bestOlder = oo;
        }
      }
    }

    std::uint8_t* const block = out.blocks.data() + b * chip::spu::kBlockBytes;
    block[0] = static_cast<std::uint8_t>((static_cast<unsigned>(bestFilter) << 4) |
                                         static_cast<unsigned>(bestShift));
    std::uint8_t flags = 0;
    if (loopBlock >= 0 && b == static_cast<std::size_t>(loopBlock)) flags |= 0x04u;  // Loop-Start
    if (b + 1 == blockCount) {
      flags |= loopBlock >= 0 ? 0x02u : 0x00u;  // Loop-End|Repeat, or End+Mute
      flags |= 0x01u;
    }
    block[1] = flags;

    for (std::size_t i = 0; i < chip::spu::kSamplesPerBlock; ++i) {
      const std::uint8_t nibble = static_cast<std::uint8_t>(bestNibbles[i] & 0x0F);
      std::uint8_t& packed = block[2 + i / 2];
      if (i % 2 == 0) {
        packed = nibble;
      } else {
        packed = static_cast<std::uint8_t>(packed | static_cast<std::uint8_t>(nibble << 4));
      }
    }

    out.info[b].shift = static_cast<std::uint8_t>(bestShift);
    out.info[b].filter = static_cast<std::uint8_t>(bestFilter);
    out.info[b].squaredError = bestError;

    old = bestOld;
    older = bestOlder;
  }

  return out;
}

std::vector<std::int16_t> decodeSpuAdpcm(std::span<const std::uint8_t> blocks) {
  std::vector<std::int16_t> pcm;
  const std::size_t count = blocks.size() / chip::spu::kBlockBytes;
  pcm.reserve(count * chip::spu::kSamplesPerBlock);

  chip::spu::History history{};
  chip::spu::Block block{};
  for (std::size_t i = 0; i < count; ++i) {
    chip::spu::decodeBlock(blocks.data() + i * chip::spu::kBlockBytes, block, history);
    for (const std::int16_t sample : block.samples) pcm.push_back(sample);
  }
  return pcm;
}

// =============================================================================
// RESAMPLING 32000 -> 44100
// =============================================================================
namespace {

// 64 taps: offsets -31..+32 around each output position.
//
// THE RADIUS WAS CHOSEN BY MEASUREMENT, not by taste, and resampling happens once per instrument at bank
// build time rather than per audio sample, so its cost is irrelevant. Gain-corrected SNR of a 2 s tone
// through 32000 -> 44100, interior of the buffer only (scratch/bank-transcode/verify_main.cpp):
//
//     radius  8 (16 taps):  1k 81.2  4k 85.2  7k 83.5  11k 56.7  13k 23.1  15.5k  5.0 dB
//     radius 16 (32 taps):  1k 87.2  4k 92.8  7k 84.5  11k 75.4  13k 74.7  15.5k  7.5 dB
//     radius 32 (64 taps):  1k 87.8  4k 94.0  7k 88.2  11k 88.0  13k 82.2  15.5k 15.7 dB
//
// A 16-tap kernel loses 23 dB of SNR at 13 kHz, which is audible on a cymbal; 64 taps holds better than
// 82 dB everywhere below 13 kHz. At 15.5 kHz the response droops (-1.2 dB) and the residual is large -
// that is the windowed sinc's transition band sitting on the source's 16 kHz Nyquist, inherent to a
// finite kernel, and reported rather than hidden. A 32 kHz source has nothing above 16 kHz to lose.
constexpr int kResampleRadius = 32;
constexpr double kPi = 3.14159265358979323846;

[[nodiscard]] inline double sincAt(double x) noexcept {
  if (std::fabs(x) < 1e-12) return 1.0;
  const double px = kPi * x;
  return std::sin(px) / px;
}

// Blackman window. Chosen over Hann because the kernel's stopband is what suppresses the images an
// upsample creates, and Blackman's is about 15 dB deeper for one more multiply.
[[nodiscard]] inline double blackmanAt(double x) noexcept {
  const double t = x / static_cast<double>(kResampleRadius);
  return 0.42 + 0.5 * std::cos(kPi * t) + 0.08 * std::cos(2.0 * kPi * t);
}

}  // namespace

std::vector<std::int16_t> resamplePcm(std::span<const std::int16_t> pcm, double fromRate,
                                      double toRate, std::int64_t loopStart, bool looped) {
  std::vector<std::int16_t> out;
  const std::size_t length = pcm.size();
  if (length == 0 || fromRate <= 0.0 || toRate <= 0.0) return out;

  const double ratio = toRate / fromRate;
  const double step = fromRate / toRate;  // source samples per output sample

  const bool wraps = looped && loopStart >= 0 && static_cast<std::size_t>(loopStart) < length;
  const std::int64_t loopBegin = wraps ? loopStart : 0;
  const std::int64_t loopLength = wraps ? static_cast<std::int64_t>(length) - loopBegin : 0;

  const auto read = [&](std::int64_t index) -> double {
    if (wraps && loopLength > 0) {
      // FORWARD WRAP ONLY. Taps that reach past the end come back to the loop point - that is the
      // seam the hardware plays - while taps before the sample start clamp, because the attack really
      // does begin there.
      while (index >= static_cast<std::int64_t>(length)) index -= loopLength;
    }
    if (index < 0) index = 0;
    if (index >= static_cast<std::int64_t>(length)) index = static_cast<std::int64_t>(length) - 1;
    return static_cast<double>(pcm[static_cast<std::size_t>(index)]);
  };

  std::size_t outputLength =
      static_cast<std::size_t>(std::ceil(static_cast<double>(length) * ratio));
  const std::size_t padded =
      ((outputLength + chip::spu::kSamplesPerBlock - 1) / chip::spu::kSamplesPerBlock) *
      chip::spu::kSamplesPerBlock;
  out.assign(padded, 0);

  for (std::size_t j = 0; j < outputLength; ++j) {
    const double position = static_cast<double>(j) * step;
    const std::int64_t centre = static_cast<std::int64_t>(std::floor(position));
    const double fraction = position - static_cast<double>(centre);

    double accumulated = 0.0;
    double weightSum = 0.0;
    for (int k = -kResampleRadius + 1; k <= kResampleRadius; ++k) {
      const double offset = static_cast<double>(k) - fraction;
      const double weight = sincAt(offset) * blackmanAt(offset);
      accumulated += weight * read(centre + k);
      weightSum += weight;
    }
    // Normalizing by the actual weight sum makes DC exact at every phase and removes the amplitude
    // ripple a truncated sinc otherwise has near the band edge. It is also what lets the loop-aware
    // clamp at the edges stay gain-neutral.
    const double value = weightSum != 0.0 ? accumulated / weightSum : read(centre);
    out[j] = static_cast<std::int16_t>(clamp16i(static_cast<std::int32_t>(std::lround(value))));
  }

  // A LOOPED SAMPLE IS PADDED WITH ITS OWN CONTINUATION, not with silence: the padding is inside the
  // loop, so a zero tail would be a click on every wrap. read() already wraps, so the padding samples
  // are the correct next samples of the loop body.
  if (wraps) {
    for (std::size_t j = outputLength; j < padded; ++j) {
      const double position = static_cast<double>(j) * step;
      const std::int64_t centre = static_cast<std::int64_t>(std::floor(position));
      const double fraction = position - static_cast<double>(centre);
      double accumulated = 0.0;
      double weightSum = 0.0;
      for (int k = -kResampleRadius + 1; k <= kResampleRadius; ++k) {
        const double offset = static_cast<double>(k) - fraction;
        const double weight = sincAt(offset) * blackmanAt(offset);
        accumulated += weight * read(centre + k);
        weightSum += weight;
      }
      const double value = weightSum != 0.0 ? accumulated / weightSum : read(centre);
      out[j] = static_cast<std::int16_t>(clamp16i(static_cast<std::int32_t>(std::lround(value))));
    }
  }

  return out;
}

bool readFileBytes(const std::string& path, std::vector<std::uint8_t>& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return false;
  const std::streamoff size = in.tellg();
  if (size < 0) return false;
  in.seekg(0);
  out.resize(static_cast<std::size_t>(size));
  if (size > 0 && !in.read(reinterpret_cast<char*>(out.data()), size)) return false;
  return true;
}

// =============================================================================
// THE FF4 BANK
// =============================================================================
namespace {

constexpr std::uint32_t kFf4SoundBase = 0x024000u;
constexpr std::uint32_t kFf4BrrPointerField = 0x03u;   // 24-bit pointer, sound base + 3
constexpr std::uint32_t kFf4LoopPointerField = 0x09u;  // 24-bit pointer, sound base + 9
constexpr std::uint32_t kFf4FreqPointerField = 0x0Cu;  // 24-bit pointer, sound base + 12
constexpr double kSnesRate = 32000.0;

std::uint32_t readLe16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8);
}

std::uint32_t readLe24(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16);
}

// FF4's sound-data pointers are stored in the SNES's bank-relative form. This is
// tools/snes_sample_extract.py's `_add_ptr_offset` verbatim, which is the VGMTrans rule; the
// threshold table is what turns a pointer into a ROM offset and nothing here is a free choice.
std::uint32_t addPtrOffset(std::uint32_t value) noexcept {
  const std::uint32_t low = value & 0xFFu;
  std::uint32_t midHigh = (value >> 8) & 0xFFFFu;
  if (midHigh < 0x0040u) {
    midHigh += 0x04C0u;
  } else if (midHigh < 0x00C0u) {
    midHigh += 0x0540u;
  } else if (midHigh < 0x0140u) {
    midHigh += 0x05C0u;
  } else if (midHigh < 0x01C0u) {
    midHigh += 0x0640u;
  } else {
    midHigh += 0x06C0u;
  }
  midHigh &= 0xFFFFu;
  const std::uint32_t full = (midHigh << 8) | low;
  const std::uint32_t bank = (full >> 16) & 0xFFu;
  const std::uint32_t addr = full & 0xFFFFu;
  return bank * 0x8000u + (addr - 0x8000u);
}

// The 22 instrument names tools/snes_sample_extract.py pre-seeds, index 1..22.
const char* const kFf4InstrumentNames[23] = {
    "",
    "Harp Arpeggio",
    "Snare Drum",
    "Bass Drum",
    "Strings Ensemble",
    "Timpani",
    "Trumpet Lead",
    "Crash Cymbal",
    "Organ Sustained",
    "Flute / Piccolo",
    "Choir Aahs",
    "Pizzicato Strings",
    "French Horn",
    "Oboe",
    "Acoustic Guitar Pluck",
    "Acoustic Bass",
    "Clarinet",
    "Tubular Bell / Chime",
    "Slap Bass",
    "Synth Lead",
    "Harpsichord",
    "Tambourine",
    "Castanet / Percussion",
};

// VGMTrans' unity-key derivation, as tools/snes_sample_extract.py implements it: the tuning byte is a
// rate multiplier, not a key.
void ff4Tuning(std::uint8_t tuningByte, int& unityKey, int& fineCents) noexcept {
  const double scale = tuningByte <= 0x7F ? 1.0 + static_cast<double>(tuningByte) / 256.0
                                          : static_cast<double>(tuningByte) / 256.0;
  if (scale <= 0.0) {
    unityKey = 60;
    fineCents = 0;
    return;
  }
  const double semitones = std::log2(scale) * 12.0;
  const int coarse = static_cast<int>(std::lround(semitones));
  const double fine = semitones - static_cast<double>(coarse);
  unityKey = 69 - coarse;
  fineCents = static_cast<int>(std::lround(fine * 100.0));
}

// Sum of squared error between two PCM buffers over the shorter of the two.
void accumulateError(std::span<const std::int16_t> reference, std::span<const std::int16_t> measured,
                     double& signal, double& noise, double& worst) noexcept {
  const std::size_t count = std::min(reference.size(), measured.size());
  for (std::size_t i = 0; i < count; ++i) {
    const double x = static_cast<double>(reference[i]);
    const double e = static_cast<double>(measured[i]) - x;
    signal += x * x;
    noise += e * e;
    const double magnitude = std::fabs(e);
    if (magnitude > worst) worst = magnitude;
  }
}

}  // namespace

std::array<std::uint8_t, 8> ff4AdsrFields() noexcept {
  // FF4's own note-on envelope is fixed: ADSR1 = 0xFF (instant attack, maximum decay rate, ADSR on) and
  // ADSR2 = 0xE0 (sustain level 7 = 100%, sustain rate 0 = hold for ever), with a GAIN exponential
  // decrease on release (docs/23 section 2.5). The PSX has no GAIN, so each of those has to become an
  // envelope field, and in this project's encoding (adsrFromFields above):
  //
  //   attack   0x00 -> shift 0, step 0 -> base step 7 << 11: full scale in 3 samples, 0.07 ms.
  //                    "Instant" is not a phrase here, it is a measured 3 samples.
  //   decay    0x0F -> shift 15, the slowest decay the register can ask for. It cannot run anyway:
  //                    sustain level 15 means 0x8000, above the envelope's 0x7FFF ceiling, so the decay
  //                    segment is left immediately (spu_adsr.cpp:167-173). Set to FF7's own template
  //                    value so an FF4 articulation is indistinguishable from an FF7 one here.
  //   sustain  level 15 (100%) and rate 0x7F, the all-bits-set rate that never ticks: FF4's sustain
  //                    rate 0 held for ever, and this is the same behaviour by a different route.
  //   release  0x08 with the exponential bit. GAIN's exponential decrease has no PSX counterpart at
  //                    all, so the rate was chosen for the tail it produces and then MEASURED:
  //                    ff4ReleaseToSilenceMs() returns what the envelope model does with it.
  const std::array<std::uint8_t, 8> fields = {
      0x00,  // attack rate
      0x0F,  // decay rate
      0x0F,  // sustain level
      0x7F,  // sustain rate
      0x08,  // release rate
      0x01,  // attack mode: bit 0x04 clear, so linear
      0x01,  // sustain mode: exponential and direction bits both clear, so "hold"
      0x04,  // release mode: bit 0x04 set, so exponential
  };
  return fields;
}

double ff4ReleaseToSilenceMs(unsigned sampleRate) noexcept {
  const std::array<std::uint8_t, 8> fields = ff4AdsrFields();
  chip::spu::Envelope envelope;
  envelope.configure(adsrFromFields(fields.data()));
  envelope.keyOn();
  const unsigned rate = sampleRate == 0 ? chip::spu::kSpuNativeRate : sampleRate;
  // Let the attack and decay settle before releasing. 1024 samples is 23 ms, which is three orders of
  // magnitude more than the 3 samples the attack takes.
  for (int i = 0; i < 1024; ++i) envelope.tick();
  envelope.keyOff();
  const std::int32_t threshold = chip::spu::kEnvelopeMax / 1000;  // -60 dB
  const std::size_t limit = static_cast<std::size_t>(rate) * 10u;
  std::size_t samples = 0;
  while (envelope.isOn() && envelope.currentLevel() > threshold && samples < limit) {
    envelope.tick();
    ++samples;
  }
  return 1000.0 * static_cast<double>(samples) / static_cast<double>(rate);
}

Ff4Bank buildFf4Bank(std::span<const std::uint8_t> rom, std::span<const std::uint8_t> spc) {
  Ff4Bank result;
  const std::uint8_t* const data = rom.data();
  const std::size_t size = rom.size();
  if (size < kFf4SoundBase + 0x1000u) {
    result.error = "the ROM is shorter than the FF4 sound data it must contain";
    return result;
  }

  const std::uint32_t brrTable = addPtrOffset(readLe24(data + kFf4SoundBase + kFf4BrrPointerField));
  const std::uint32_t loopTable = addPtrOffset(readLe24(data + kFf4SoundBase + kFf4LoopPointerField));
  const std::uint32_t freqTable = addPtrOffset(readLe24(data + kFf4SoundBase + kFf4FreqPointerField));
  if (brrTable + 23u * 3u > size || loopTable + 44u > size || freqTable + 22u > size) {
    result.error = "the FF4 pointer tables do not land inside the ROM";
    return result;
  }

  const std::uint8_t* aram = nullptr;
  if (!spc.empty()) {
    if (spc.size() < 0x10100u) {
      result.error = "the SPC is shorter than the 64 KB of APU RAM it must contain";
      return result;
    }
    aram = spc.data() + 0x100;
  }

  struct Instrument {
    int id = 0;
    std::size_t aramAt = 0;
    BrrStream brr;
    std::uint32_t loopBytes = 0;
    std::uint8_t tuning = 0;
    std::size_t brrLength = 0;
  };
  std::vector<Instrument> instruments;

  for (int id = 1; id <= 22; ++id) {
    const std::uint32_t raw = readLe24(data + brrTable + static_cast<std::size_t>(id) * 3u);
    if (raw == 0) break;
    const std::uint32_t at = addPtrOffset(raw);
    if (at + 2u > size) {
      result.error = "an FF4 sample pointer lands outside the ROM";
      return result;
    }
    const std::size_t length = readLe16(data + at);
    if (length < 9u || at + 2u + length > size) {
      result.error = "an FF4 sample length is not a whole number of BRR blocks inside the ROM";
      return result;
    }
    Instrument instrument;
    instrument.id = id;
    instrument.brrLength = length;
    instrument.brr = decodeBrr(std::span<const std::uint8_t>(data + at + 2u, length));
    instrument.loopBytes = readLe16(data + loopTable + static_cast<std::size_t>(id - 1) * 2u);
    instrument.tuning = data[freqTable + static_cast<std::size_t>(id - 1)];
    if (instrument.brr.pcm.size() < 32u) {
      result.error = "an FF4 sample decoded to less than two BRR blocks";
      return result;
    }

    if (aram != nullptr) {
      // WHICH SAMPLES THIS SONG ACTUALLY LOADED. docs/24 section 1.3: a snapshot holds only what the
      // driver uploaded for that song, so searching ARAM for the instrument's own BRR bytes is how the
      // per-song subset is derived. Nothing about the search is positional: a sample that is present is
      // present byte for byte, and the ARAM address it is found at is the order the driver used.
      const std::uint8_t* const begin = aram;
      const std::uint8_t* const end = aram + 0x10000u;
      const std::uint8_t* const hit = std::search(begin, end, data + at + 2u, data + at + 2u + length);
      if (hit == end) continue;
      instrument.aramAt = static_cast<std::size_t>(hit - begin);
    }
    instruments.push_back(std::move(instrument));
  }

  if (instruments.empty()) {
    result.error = spc.empty() ? "the ROM has no instrument samples at the FF4 table"
                               : "the SPC snapshot contains none of the ROM's instrument samples";
    return result;
  }
  if (aram != nullptr) {
    std::sort(instruments.begin(), instruments.end(),
              [](const Instrument& a, const Instrument& b) { return a.aramAt < b.aramAt; });
  }

  const std::array<std::uint8_t, 8> fields = ff4AdsrFields();
  const chip::spu::EnvelopeRegister envelope = adsrFromFields(fields.data());
  const double ratio = static_cast<double>(chip::spu::kSpuNativeRate) / kSnesRate;

  constexpr std::uint32_t kSpuDest = 0x1000u;
  std::uint32_t cursor = kSpuDest;  // absolute SPU byte address of the next block

  double totalSignal = 0.0;
  double totalNoise = 0.0;

  for (const Instrument& instrument : instruments) {
    const std::span<const std::int16_t> source(instrument.brr.pcm);

    // THE LOOP IS THE END BLOCK'S BIT 1 (see BrrStream), and its START is the loop table's byte offset.
    // A value that is not a whole number of blocks is not representable, so it rounds down.
    std::size_t sourceLoop = source.size();
    const bool looped = instrument.brr.looped;
    if (looped) {
      std::size_t loopBlock = instrument.loopBytes / 9u;
      const std::size_t blocks = source.size() / 16u;
      if (loopBlock >= blocks) loopBlock = 0;
      sourceLoop = loopBlock * 16u;
    }

    std::vector<std::int16_t> resampled =
        resamplePcm(source, kSnesRate, static_cast<double>(chip::spu::kSpuNativeRate),
                    looped ? static_cast<std::int64_t>(sourceLoop) : -1, looped);
    if (resampled.empty()) {
      result.error = "resampling produced no samples";
      return result;
    }

    std::size_t loopBlock = 0;
    double loopErrorCents = 0.0;
    if (looped) {
      const std::size_t totalBlocks = resampled.size() / chip::spu::kSamplesPerBlock;
      const std::size_t outLoop =
          static_cast<std::size_t>(std::llround(static_cast<double>(sourceLoop) * ratio));
      loopBlock = (outLoop + chip::spu::kSamplesPerBlock / 2) / chip::spu::kSamplesPerBlock;
      if (loopBlock >= totalBlocks) loopBlock = totalBlocks > 0 ? totalBlocks - 1 : 0;
      const std::size_t ideal = static_cast<std::size_t>(
          std::llround(static_cast<double>(source.size() - sourceLoop) * ratio));
      const std::size_t actual = resampled.size() - loopBlock * chip::spu::kSamplesPerBlock;
      if (ideal > 0 && actual > 0) {
        loopErrorCents = 1200.0 * std::log2(static_cast<double>(ideal) / static_cast<double>(actual));
      }
    }

    const AdpcmStream encoded = encodeSpuAdpcm(
        resampled, looped ? static_cast<std::int64_t>(loopBlock * chip::spu::kSamplesPerBlock) : -1);
    const std::vector<std::int16_t> roundTrip = decodeSpuAdpcm(encoded.blocks);

    Ff4BankRow row;
    row.sampleId = instrument.id;
    row.name = kFf4InstrumentNames[instrument.id];
    row.brrBytes = instrument.brrLength;
    row.sourceSamples = source.size();
    row.sourceLoopSample = sourceLoop;
    row.spuSamples = encoded.codedSamples;
    row.spuStart = cursor;
    row.looped = looped;
    row.loopLengthErrorCents = loopErrorCents;
    row.brrPcm.assign(source.begin(), source.end());
    ff4Tuning(instrument.tuning, row.unityKey, row.fineTuneCents);

    double signal = 0.0;
    double noise = 0.0;
    double worst = 0.0;
    accumulateError(resampled, roundTrip, signal, noise, worst);
    totalSignal += signal;
    totalNoise += noise;
    row.worstError = worst;
    row.snrDb = noise > 0.0 ? 10.0 * std::log10(signal / noise) : 100.0;

    AkaoArticulation articulation;
    articulation.spuStart = row.spuStart;
    articulation.spuLoop =
        looped ? cursor + static_cast<std::uint32_t>(loopBlock * 16u) : row.spuStart;
    articulation.adsr = envelope;
    articulation.adsrFields = fields;
    articulation.unityKey = row.unityKey;
    articulation.fineTuneCents = row.fineTuneCents;
    row.spuLoop = articulation.spuLoop;

    result.bank.samples.insert(result.bank.samples.end(), encoded.blocks.begin(),
                               encoded.blocks.end());
    result.bank.articulations.push_back(articulation);
    result.rows.push_back(std::move(row));
    cursor += static_cast<std::uint32_t>(encoded.blocks.size());
  }

  result.bank.spuDest = kSpuDest;
  result.bank.sampleOffsetInImage = 0;
  result.bank.sampleSize = static_cast<std::uint32_t>(result.bank.samples.size());
  result.snrDb = totalNoise > 0.0 ? 10.0 * std::log10(totalSignal / totalNoise) : 100.0;
  return result;
}

std::shared_ptr<const AkaoBank> buildFf4BankForImport(std::span<const std::uint8_t> rom,
                                                      std::span<const std::uint8_t> spc,
                                                      std::string* detail) {
  Ff4Bank built = buildFf4Bank(rom, spc);
  if (!built.ok()) {
    if (detail != nullptr) *detail = "FF4 bank: " + built.error;
    return nullptr;
  }

  // The count and the encoder figure go into the same line the UI shows, because they are the two numbers
  // that say whether the replacement is plausible: a bank with four articulations is The Prelude's own
  // subset, and one with twenty-two is the whole instrument set.
  char summary[192];
  std::snprintf(summary, sizeof(summary),
                "FF4 bank: %zu articulation(s), %u bytes of SPU ADPCM, encoder %.2f dB",
                built.rows.size(), built.bank.sampleSize, built.snrDb);
  if (detail != nullptr) *detail = summary;

  return std::make_shared<const AkaoBank>(std::move(built.bank));
}

}  // namespace akseq::play
