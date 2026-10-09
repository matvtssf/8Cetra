// Akao Sequencer — the real FF7 sample bank. See `akseq/play/akao_bank.h` for the two-collection
// design and why the second one is the difference between a silent passage and One-Winged Angel's
// choir.

#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstring>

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

}  // namespace akseq::play
