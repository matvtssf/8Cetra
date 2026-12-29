// Akao Sequencer — the real FF7 sample bank. See `akseq/play/akao_bank.h` for the two-collection
// design and why the second one is the difference between a silent passage and One-Winged Angel's
// choir.

#include "akseq/play/akao_bank.h"

// THE EXACT LOOP SOLVE: the arithmetic that replaced the loop-point search in the FF6 builder below.
#include "akseq/play/loop_alignment.h"
// THE TARGET-AWARE EXPORT TRADE: the PS1 host-image export is this file's `compactBankForExport` ->
// `replaceBankInImage` pair, so the user's "on PS1 and PS2 it should be used as a sample that eats the
// aram budget" transform is applied at the top of `compactBankForExport`, from the one implementation in
// `streamed_sample_animation.cpp` (never duplicated here).
#include "akseq/play/streamed_sample_animation.h"
#include "akseq/config/instrument_catalog.h"

// THE MODEL the ff9 bank fit reads: which program each note actually sounds (see fitBankToSampleBudget).
#include "akseq/codec/akao/akao_seq.h"

#include "akseq/chip/spu_adpcm.h"
#include "akseq/chip/spu_adsr.h"
// THE S-DSP'S OWN STEP CEILING: `pitchFor`'s wrap/clamp threshold is each row's ceiling, derived from its
// stored rate (see the comment there).
#include "akseq/chip/spu_pitch.h"
#include "akseq/base/sha256.h"
#include "akseq/chip/snes_gain.h"
// THE FF5 BANK READS THE CARTRIDGE THROUGH THE SNES CODEC, which is the layer that knows the ROM's layout.
// `play` depending on `codec` is the direction the FF4 bank already takes.
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/streamed_samples_generated.h"
#include "akseq/codec/snes/akao_snes_v3_rom.h"
#include "akseq/codec/snes/akao_snes_v5_bank.h"
#include "akseq/codec/snes/ff5_sample_library_generated.h"
#include "akseq/codec/snes/ff5_slot_map_generated.h"
// THE FF6 BANK'S THREE INPUTS: the ROM-sourced library (content-keyed facts only), the PER-SONG
// program -> row join, and the cartridge's own per-SAMPLE tuning word. See `buildFf6BankForImport`.
#include "akseq/codec/snes/ff6_sample_library_generated.h"
#include "akseq/codec/snes/ff6_slot_map_generated.h"
#include "akseq/codec/snes/ff6_tuning_generated.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>

namespace akseq::play {

// THE SIZE OF A BANK'S PROGRAM MAP, and it is the DRIVER'S number rather than a bank's preference: an
// AKAO ProgramChange operand is ONE BYTE, so no program above 127 exists to map, and the FF7 image's own
// articulation table is exactly 128 records (`kMaxRecordsInTable` in this file, which
// `replaceBankInImage` enforces when it writes one record per program into that table).
//
// IT LIVES AT FILE SCOPE BECAUSE BOTH BUILDERS USE IT. The FF4 builder declared its own local copy and
// has always used 128; the FF5 builder allocated 256, which is why an FF5 song could not be exported at
// all -- measured, "replaceBankInImage: 256 records do not fit the host's 128-record table" -- while the
// FF4 bank exported 128 records and 113456 sample bytes. One constant, so the two cannot disagree again.
constexpr std::size_t kProgramMapSize = 128;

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

// THE INVERSE, field for field, written straight after the forward map so the two cannot drift. A sequence
// ADSR event edits ONE field of the envelope in force; with no bank the other seven can only come from the
// voice's own register, which is why this exists (see the declaration's comment).
std::array<std::uint8_t, 8> fieldsFromRegister(const chip::spu::EnvelopeRegister& r) noexcept {
  std::array<std::uint8_t, 8> b{};
  // Attack: bits 14-10 are the shift and 9-8 the step, which is how the 7-bit AKAO rate was packed above.
  b[0] = static_cast<std::uint8_t>((r.attackShift << 2) | (r.attackStep & 0x03));
  b[1] = static_cast<std::uint8_t>(r.decayShift & 0x0F);
  b[2] = static_cast<std::uint8_t>(r.sustainLevel & 0x0F);
  // Sustain rate: bits 28-24 shift, 23-22 step, packed from the 7-bit AKAO rate the same way as attack.
  b[3] = static_cast<std::uint8_t>((r.sustainShift << 2) | (r.sustainStep & 0x03));
  b[4] = static_cast<std::uint8_t>(r.releaseShift & 0x1F);
  b[5] = static_cast<std::uint8_t>(r.attackExponential ? 4 : 0);
  b[6] = static_cast<std::uint8_t>((r.sustainExponential ? 4 : 0) | (r.sustainDecreasing ? 2 : 0));
  b[7] = static_cast<std::uint8_t>(r.releaseExponential ? 4 : 0);
  return b;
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
      best.articulationTableOffsetInImage = static_cast<std::uint32_t>(bestAt);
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
  primary.tableOffsetInImage = best.articulationTableOffsetInImage;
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
    // (The derived articulation id this loop used to compute was never read -- CORE-19. The MATCH COUNT is
    // what admits the section; the primary record index adds nothing the reader does not already get from
    // startingArtId below, so the dead variable is gone rather than documented.)
    std::size_t matches = 0;
    for (std::size_t i = 0; i < best.articulations.size(); ++i) {
      const std::uint8_t* primaryRecord = data + bestTableAt + i * kArtSize;
      if (std::memcmp(primaryRecord, firstRecord, kArtSize) != 0) continue;
      ++matches;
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
    extra.tableOffsetInImage = static_cast<std::uint32_t>(tableAt);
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

std::size_t AkaoBank::articulationForProgram(std::int32_t program) const noexcept {
  const std::size_t p = static_cast<std::size_t>(program < 0 ? 0 : program);
  if (articulations.empty()) return 0;
  if (p < programMap.size()) {
    const std::int32_t mapped = programMap[p];
    if (mapped >= 0 && static_cast<std::size_t>(mapped) < articulations.size()) {
      return static_cast<std::size_t>(mapped);
    }
  }
  return p % articulations.size();
}

std::size_t AkaoBank::articulationForProgram(std::int32_t program,
                                             std::uint16_t sequenceId) const noexcept {
  const std::size_t p = static_cast<std::size_t>(program < 0 ? 0 : program);
  if (articulations.empty()) return 0;
  if (sequenceId == 82 && programMap.empty() && p >= 53 && p <= 58 &&
      articulations.size() >= 99) {
    return 93 + (p - 53);
  }
  return articulationForProgram(program);
}

std::string AkaoBank::nameForArticulation(std::size_t articulation) const {
  if (articulation >= articulationNames.size()) return {};
  return articulationNames[articulation];
}

std::string AkaoBank::sourceForArticulation(std::size_t articulation) const {
  if (articulation >= articulationSources.size()) return {};
  return articulationSources[articulation];
}

std::uint16_t AkaoBank::pitchFor(int key, std::size_t articulation, unsigned outputRate,
                                 bool wrapRegister, bool noCeiling,
                                 bool wrapPsxRegister) const noexcept {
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
  if (wrapPsxRegister && !noCeiling) {
    // Square PSX drivers (FF7/FF8/FF9/CC/PE/FFT/XG) mask VxPitch with `andi ..., 0x3FFF` in native
    // 44100 Hz register units before writing the SPU. Wrap BEFORE scaling to `outputRate` so 48 kHz
    // playback produces the exact same folded hardware pitch as 44.1 kHz.
    long nativeValue = std::lround(static_cast<double>(chip::spu::kPitchUnity) * ratio);
    if (nativeValue < 1) nativeValue = 1;
    nativeValue = static_cast<long>(static_cast<std::uint32_t>(nativeValue) % chip::spu::kPitchMax);
    long scaled = std::lround(static_cast<double>(nativeValue) * rateScale);
    if (nativeValue > 0 && scaled < 1) scaled = 1;
    if (scaled > 0xFFFF) scaled = 0xFFFF;
    return static_cast<std::uint16_t>(scaled);
  }
  long value = std::lround(static_cast<double>(chip::spu::kPitchUnity) * ratio * rateScale);
  if (value < 1) value = 1;
  // THE PITCH-RANGE CEILING IS THE SAMPLE ROW'S OWN, NOT A CONSTANT. This function works in this model's
  // step units (0x1000 = one source sample per OUTPUT sample), while the S-DSP's 14-bit register V is in
  // source samples per 32000 Hz DSP sample; the two relate through the ROW'S STORED RATE:
  // P_app = V * storedRateHz / outputRate (the derivation is in `chip::spu::snesStepLimit`, spu_pitch.h).
  // Wrapping/clamping at the constant 0x3FFF therefore lands at hardware register
  // 0x3FFF * outputRate / storedRateHz, which is wrong in BOTH directions: for a row the bank resampled to
  // 56000 Hz it wraps at hardware 12900, so a high note the cartridge plays is bottomed out to a near-zero
  // register - MEASURED on effect 80, whose key-92 note asks P_app = 16517 and was wrapped to 133, the
  // user's "a note bottoming out ... pitch limits clamping or overflowing" - and for a 32000 Hz row it
  // wraps 1.41x too late. The physical ceiling is `snesStepLimit(storedRateHz, outputRate)`, the same
  // number `Player::applyVoiceStepLimit` gives the voice, so register and voice now agree.
  // AN N64 VOICE IS NOT BOUND BY THE PSX/S-DSP REGISTER GEOMETRY: the source engine's pitch table spans
  // far more than 4x a row's rate, and clamping there squeezed the high range the user reported ("the high
  // range isn't nearly high enough"). `noCeiling` takes the widest 16-bit step instead; every other caller
  // keeps the hardware ceiling byte-identically.
  const std::uint16_t rangeLimit =
      noCeiling ? static_cast<std::uint16_t>(0xFFFFu)
                : chip::spu::snesStepLimit(art.storedRateHz, outputRate);
  if (wrapRegister) {
    value = static_cast<long>(static_cast<std::uint32_t>(value) % rangeLimit);
  } else if (value >= rangeLimit) {
    value = static_cast<long>(rangeLimit) - 1;
  }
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

// A BRR block: nine bytes, one header and eight data bytes carrying sixteen four-bit samples.
constexpr std::size_t kBrrBlockBytes = 9;
constexpr std::size_t kBrrSamplesPerBlock = 16;

// THE S-DSP'S PREDICTOR, IN ONE PLACE BECAUSE THE ENCODER MUST MINIMIZE THIS EXACT ARITHMETIC.
//
// `decodeBrr` below and `encodeBrr` below it call this same function, so the encoder's model of the decoder
// is the decoder rather than a restatement of it - the class of defect where an encoder optimizes one
// rounding and the hardware performs another cannot exist here. The formula is the S-DSP's own, quoted
// from the reference decode (docs/44 section 12 and tools/snes_sample_extract.py): the shifts are on the
// TWO separate products and the rounding is arithmetic (`>>` of a negative), which is why this is written
// as the decoder wrote it rather than as a division.
[[nodiscard]] inline std::int32_t brrPredict(std::int32_t old, std::int32_t older,
                                             int filter) noexcept {
  switch (filter) {
    case 0:
      return 0;
    case 1:
      return old + ((-old) >> 4);
    case 2:
      return (old << 1) + ((-((old << 1) + old)) >> 5) - older + (older >> 4);
    default:
      return (old << 1) + ((-((old << 1) + (old << 2) + (old << 3))) >> 6) - older +
             (((older << 1) + older) >> 4);
  }
}

// THE S-DSP'S OWN DECODE STEP, EXACTLY (2026-11-09) -- blargg's/higan's `brr.cpp`, the reference every
// accurate SNES core uses. The hardware works in a HALF-scale domain: the nibble is `(n << shift) >> 1`,
// the filters read `p1` (the previous output, full scale) and `p2 >> 1`, the sum is clamped to 16 bits,
// and only THEN doubled -- in a 16-bit register, so a sum past +/-0x3FFF WRAPS. `brrPredict` above is the
// full-scale approximation this file used to decode with: identical for ordinary samples, but it clamped on
// the doubled scale, so a block that saturates could never wrap, and its filter 3 weights `p1` by 14/64
// where the hardware's is 13/64 (115/64 overall). FF5's resident SFX3 is a deliberately saturating BRR: on
// the cartridge its flat run wraps and re-saturates every few samples (the bright 4-4.5 kHz buzz in The
// Battle's intro), and with the clamp it was a clean flat -- a dull tone at the right pitch.
[[nodiscard]] inline std::int32_t brrDecodeStep(std::int32_t nibble, int shift, int filter, std::int32_t p1,
                                                std::int32_t p2Full) noexcept {
  std::int32_t s = shift <= 12 ? ((nibble * (1 << shift)) >> 1) : (nibble < 0 ? -2048 : 0);
  const std::int32_t p2 = p2Full >> 1;
  switch (filter) {
    case 1:
      s += p1 >> 1;
      s += (-p1) >> 5;
      break;
    case 2:
      s += p1;
      s -= p2;
      s += p2 >> 4;
      s += (p1 * -3) >> 6;
      break;
    case 3:
      s += p1;
      s -= p2;
      s += (p1 * -13) >> 7;
      s += (p2 * 3) >> 4;
      break;
    default:
      break;
  }
  s = clamp16i(s);
  return static_cast<std::int16_t>(static_cast<std::uint16_t>(static_cast<std::uint32_t>(s) << 1));
}

// The nibble nearest `residual` at this range's step, ties away from zero, clamped into the four-bit
// two's-complement range [-8, 7]. Same rule as `quantizeNibble` for the PSX encoder, and the clamp is why
// the encoder searches the range at all: too coarse a step saturates, too fine a step cannot reach.
[[nodiscard]] inline std::int32_t quantizeBrrNibble(std::int32_t residual, std::int32_t step) noexcept {
  std::int32_t n = residual >= 0 ? (residual + step / 2) / step : -((-residual + step / 2) / step);
  if (n > 7) n = 7;
  if (n < -8) n = -8;
  return n;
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

        // THE HARDWARE'S OWN STEP (`brrDecodeStep`): half-scale filters, 16-bit clamp, doubling wrap. The
        // encoder below measures its error against the same function, so the two cannot disagree.
        const std::int32_t value = brrDecodeStep(nibble, shift, filter, p1, p2);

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
// PCM -> BRR (the inverse of `decodeBrr` above)
// =============================================================================
//
// THE SEARCH, AND WHY IT IS CLOSED-LOOP. Per block, for every one of the four filters and thirteen ranges,
// the samples are quantized greedily against the DECODED history - each sample's prediction comes from the
// previous samples as this candidate decodes them, clamped to 16 bits, never from the source - and the
// pair kept is the one whose decoded block has the lowest squared error against the source. That is the
// same exhaustive construction `encodeSpuAdpcm` uses above; the difference is the block layout and the
// predictor, and both are the S-DSP's here, so the number minimized is the error the SNES decoder will
// produce. Greedy within the block is deliberate (see the header's WHAT THIS DOES NOT DO).
BrrEncodeResult encodeBrr(std::span<const std::int16_t> pcm, std::int64_t loopStartSample, bool looped) {
  BrrEncodeResult out;
  out.sourceSamples = pcm.size();

  const std::size_t blockCount = (pcm.size() + kBrrSamplesPerBlock - 1) / kBrrSamplesPerBlock;
  out.blocks.assign(blockCount * kBrrBlockBytes, 0);
  out.encodedSamples = blockCount * kBrrSamplesPerBlock;
  if (blockCount == 0) {
    // No block exists to carry End or Loop, so a "looped" empty stream would be a claim the format cannot
    // express. Reported as a one-shot of zero length, which is what the bytes are.
    return out;
  }

  // THE LOOP POINT, CLAMPED INTO THE INPUT AND ROUNDED DOWN. Both steps are required by the format: a
  // repeat address is a block address (16 samples here), and a point at or past the end would address a
  // block that does not exist. The clamped request is kept because `loopLengthErrorCents` must measure the
  // SNAP, not an out-of-range request.
  std::int64_t requestedLoop = 0;
  if (looped) {
    requestedLoop = loopStartSample < 0 ? 0 : loopStartSample;
    if (requestedLoop > static_cast<std::int64_t>(pcm.size()) - 1) {
      requestedLoop = static_cast<std::int64_t>(pcm.size()) - 1;
    }
    const std::size_t loopBlock = static_cast<std::size_t>(requestedLoop) / kBrrSamplesPerBlock;
    out.looped = true;
    out.loopBlock = std::min(loopBlock, blockCount - 1);
    out.loopSample = out.loopBlock * kBrrSamplesPerBlock;
  }

  std::int32_t old = 0;
  std::int32_t older = 0;

  for (std::size_t b = 0; b < blockCount; ++b) {
    std::array<std::int32_t, kBrrSamplesPerBlock> target{};
    for (std::size_t i = 0; i < kBrrSamplesPerBlock; ++i) {
      const std::size_t at = b * kBrrSamplesPerBlock + i;
      target[i] = at < pcm.size() ? static_cast<std::int32_t>(pcm[at]) : 0;
    }

    double bestError = -1.0;
    int bestFilter = 0;
    int bestShift = 0;
    std::array<std::int32_t, kBrrSamplesPerBlock> bestNibbles{};
    std::int32_t bestOld = 0;
    std::int32_t bestOlder = 0;

    for (int filter = 0; filter <= 3; ++filter) {
      for (int shift = 0; shift <= 12; ++shift) {
        const std::int32_t step = 1 << shift;
        std::int32_t o = old;
        std::int32_t oo = older;
        double error = 0.0;
        std::array<std::int32_t, kBrrSamplesPerBlock> nibbles{};

        for (std::size_t i = 0; i < kBrrSamplesPerBlock; ++i) {
          const std::int32_t prediction = brrPredict(o, oo, filter);
          const std::int32_t n = quantizeBrrNibble(target[i] - prediction, step);
          // THE ERROR IS MEASURED ON THE HARDWARE'S DECODE (`brrDecodeStep`), so a candidate that would
          // wrap on the S-DSP scores as the wrap it is rather than as the clamp it is not.
          const std::int32_t decoded = brrDecodeStep(n, shift, filter, o, oo);
          const double diff = static_cast<double>(decoded - target[i]);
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

    std::uint8_t* const block = out.blocks.data() + b * kBrrBlockBytes;
    std::uint8_t flags = 0;
    if (out.looped && b == out.loopBlock) flags |= 0x02u;  // Loop (the loop-start block)
    if (b + 1 == blockCount) {
      // THE LAST BLOCK ALWAYS ENDS THE STREAM. A looped one carries Loop|End (0x03) so the hardware wraps
      // to the loop address; a one-shot carries End (0x01) with no Loop bit anywhere.
      flags = static_cast<std::uint8_t>(flags | (out.looped ? 0x03u : 0x01u));
    }
    block[0] = static_cast<std::uint8_t>((static_cast<unsigned>(bestShift) << 4) |
                                         (static_cast<unsigned>(bestFilter) << 2) | flags);

    // HIGH NIBBLE FIRST, matching `decodeBrr` and the reference decoder.
    for (std::size_t i = 0; i < kBrrSamplesPerBlock; i += 2) {
      block[1 + i / 2] = static_cast<std::uint8_t>(
          ((static_cast<unsigned>(bestNibbles[i]) & 0x0Fu) << 4) |
          (static_cast<unsigned>(bestNibbles[i + 1]) & 0x0Fu));
    }

    old = bestOld;
    older = bestOlder;
  }

  // THE MEASUREMENT. Decode the produced bytes with the real decoder and compare against the input
  // zero-padded to the encoded length - the same rule the PSX encoder's callers measure by, and the only
  // claim about this encoder that is about the decoder rather than about itself.
  const BrrStream roundTrip = decodeBrr(out.blocks);
  double signal = 0.0;
  double noise = 0.0;
  const std::size_t count = std::min(out.encodedSamples, roundTrip.pcm.size());
  for (std::size_t i = 0; i < count; ++i) {
    const double reference =
        i < pcm.size() ? static_cast<double>(pcm[i]) : 0.0;  // the encoder's own zero pad
    const double error = static_cast<double>(roundTrip.pcm[i]) - reference;
    signal += reference * reference;
    noise += error * error;
  }
  out.snrDb = noise > 0.0 ? 10.0 * std::log10(signal / noise) : 100.0;

  // THE SNAP'S PITCH CONSEQUENCE, measured over the loop bodies. Both lengths are in the ENCODED domain,
  // so the zero pad at the end cancels and the only difference left is where the loop start landed: a
  // loop shortened by the snap plays its material faster, which is a positive-cent error.
  if (out.looped) {
    const std::size_t encodedLoop = out.encodedSamples - out.loopSample;
    const std::size_t idealLoop = out.encodedSamples - static_cast<std::size_t>(requestedLoop);
    if (encodedLoop > 0 && idealLoop > 0) {
      out.loopLengthErrorCents =
          1200.0 * std::log2(static_cast<double>(idealLoop) / static_cast<double>(encodedLoop));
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
    // A LOOP THAT RESTARTS AT BLOCK 0 MUST NOT DEPEND ON PREDICTOR HISTORY (2026-11-09). The block is
    // played twice with two different histories: zero at key-on, and the END block's last two samples
    // after every wrap. Any filter other than 0 is optimized for the first and is wrong for the second.
    // MEASURED on FF5's resident SFX3 (The Battle's intro): the search chose filter 4 for block 0, the
    // first pass decoded the source exactly, and every later pass started from the -32000 tail and swung
    // to +14000 where the source holds 14 zeros -- the "wrong tone" (a smooth near-sine where the
    // cartridge plays an edge-rich buzz). The cartridge's own BRR uses filter 0 on that block for the
    // same reason. A loop that starts later keeps the full search: its first-play history is the
    // previous block's tail, which a seamless loop matches.
    const bool historyFreeBlock = loopBlock == 0 && b == 0;
    for (int filter = 0; filter <= (historyFreeBlock ? 0 : 4); ++filter) {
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

// HOW MANY TIMES TO REPEAT A SHORT LOOP, AND WHAT THAT LEAVES.
//
// A PSX repeat address is a 16-byte BLOCK address, so an encoded loop is always a whole number of
// 28-sample blocks - 0.635 ms each at 44.1 kHz. A looped tone's pitch is `periods / loopDuration`, so
// that grid quantises the loop's DURATION: half a block out on a two-block loop is 386 cents, and FF4's
// flute (sample 7) and guitar (2) really did come out 413 cents flat, its piano and trumpet 84 sharp.
//
// RESAMPLING CANNOT FIX IT. A per-sample ratio can make the encoded length a whole number of blocks, but
// then the loop's duration is out by the same amount: the grid is in the OUTPUT domain, so no choice of
// input rate shrinks the cell, it only moves which cell you land in.
//
// WHAT FIXES IT IS A LONGER LOOP. The loop body is periodic by construction, so playing it N times is the
// SAME sustained waveform, while the grid's worst case falls as 1/N (2 blocks 386 cents, 8 blocks 105,
// 32 blocks 27, 128 blocks 7). The pitch register's correction also falls to a few cents with it - and
// that matters as much as the pitch itself, because the correction shifts the WHOLE VOICE: on these short
// wavetables the loop is 5-9 % of the sample, so a 413-cent correction played 92-95 % of the sample (its
// attack, and every staccato note) four semitones sharp. Lengthening the loop removes that.
//
// So: for a loop short enough that the single-loop error is audible, pick the repeat count whose snapped
// length lands closest to the ideal one, up to a byte budget. The search mirrors the encoder's own
// accounting exactly - the resampled stream is padded up to a whole block, and the loop runs from the
// snapped start block to that end - because a prediction that differs from the encoder by one block would
// choose the wrong repeat count.
struct LoopRepeatChoice {
  std::size_t repeats = 1;
  double errorCents = 0.0;
  // True when the repeat count was chosen because it puts a COPY BOUNDARY on the PSX block grid, so the loop
  // point falls at the same phase the loop's end produces. Distinguishes "this loop is phase-aligned" from
  // "this loop is merely the right length", which are different questions and were conflated until now.
  bool phaseAligned = false;
};

[[nodiscard]] LoopRepeatChoice chooseLoopRepeats(std::size_t loopSource, std::size_t sourceLoop,
                                                 double ratio, std::size_t maxLoopBlocks) {
  constexpr int kBlock = static_cast<int>(chip::spu::kSamplesPerBlock);
  LoopRepeatChoice choice;
  if (loopSource == 0 || ratio <= 0.0) return choice;

  const auto snappedLength = [&](std::size_t repeats) {
    // The encoder's own sequence, step for step: resample the attack + N loop bodies, pad the output up
    // to a block, snap the loop start to the nearest block, and the loop is what is left. A repeated loop
    // also carries ONE WARM-UP COPY at the front that the loop does not play (see the build: the predictor
    // history entering the loop start has to be the one the loop's end produces), so the model includes it
    // - without it the chooser disagrees with the encoder by a block, which is a 26.8-cent residual on the
    // bass wavetable.
    const std::size_t warmup = repeats > 1 ? loopSource : 0;
    const double sourceTotal =
        static_cast<double>(sourceLoop + warmup + loopSource * repeats);
    const std::size_t outputLength =
        static_cast<std::size_t>(std::ceil(sourceTotal * ratio));
    const std::size_t padded =
        ((outputLength + chip::spu::kSamplesPerBlock - 1) / chip::spu::kSamplesPerBlock) *
        chip::spu::kSamplesPerBlock;
    const std::size_t startBlock =
        (static_cast<std::size_t>(std::llround(static_cast<double>(sourceLoop + warmup) * ratio)) +
         chip::spu::kSamplesPerBlock / 2) /
        chip::spu::kSamplesPerBlock;
    if (padded <= startBlock * chip::spu::kSamplesPerBlock) return std::size_t{0};
    return padded - startBlock * chip::spu::kSamplesPerBlock;
  };

  const auto centsFor = [&](std::size_t repeats) {
    const std::size_t actual = snappedLength(repeats);
    if (actual == 0) return 0.0;
    const double ideal = static_cast<double>(loopSource) * ratio * static_cast<double>(repeats);
    return 1200.0 * std::log2(ideal / static_cast<double>(actual));
  };

  choice.errorCents = centsFor(1);
  // BELOW FIVE CENTS THERE IS NOTHING TO HEAR, so nothing is spent: the long loops (FF4's strings,
  // organ, bass-piano and timpani are 0.5-2.5 cents) keep the ROM's own loop exactly as it was. **THIS IS THE
  // "LONG SAMPLES DO NOT NEED EXTENDING" CASE and it is correct as it stands** -- the user's point that a
  // sample with a long loop should be left alone is already the behaviour here.
  if (std::fabs(choice.errorCents) <= 5.0) return choice;

  // ---- PHASE ALIGNMENT: THE DEFECT THE USER NAMED, AND WHAT `centsFor` CANNOT SEE --------------------
  //
  // The user, on how a shortened loop was extended: *"your extension of the sample would play the looped
  // 898989898989898989 perfectly, and then you would loop somewhere in that 89 where the pattern would
  // continue flawlessly, except you're looping at somewhere that makes the '99' loop together causing the
  // click."*
  //
  // THAT IS EXACTLY RIGHT, and it is why this chooser was not enough. A repeated body is seamless AT A COPY
  // BOUNDARY -- the join from one copy to the next is the same join the loop itself makes -- so the loop has to
  // START on one. But the loop start is SNAPPED to the PSX's 28-sample block grid
  // (`chooseLoopStartBlock`, and the encoder's own blocking), and a copy boundary only coincides with that grid
  // when `repeats * loopSource * ratio` is a whole number of blocks.
  //
  // `centsFor` optimises the loop's LENGTH, which is its PITCH, and says nothing whatever about this. So the
  // chooser could -- and did -- pick a count whose length is pitch-perfect and whose loop point sits mid-copy,
  // splicing the wrong phase together. MEASURED on FF6's flute: the source loop is 32 samples -> 44.1 output
  // samples, the bank built 1540 = 35 x 44, and 1540 / 44.1 = **34.92 periods**, i.e. the wrap is 3.5 samples
  // out of phase, once per 35 ms. The amplitude step at that splice is only 0.22x the body's own median step
  // -- which is why every amplitude-based test in this project called it clean while the ear heard a click
  // train. THE STATISTIC WAS WRONG, NOT THE EAR.
  //
  // So: an ALIGNED repeat count is preferred whenever one is also within the five-cent pitch budget. 40 copies
  // of that 32-sample loop is 1764 samples = 63 blocks exactly, so the loop point lands on a copy boundary and
  // the wrap is a true copy join.
  const auto copyBoundaryIsBlockAligned = [&](std::size_t repeats) {
    const double exact = static_cast<double>(loopSource) * ratio * static_cast<double>(repeats);
    const double nearest = std::round(exact);
    if (std::fabs(exact - nearest) > 0.05) return false;  // not a whole number of output samples at all
    return static_cast<std::size_t>(nearest) % static_cast<std::size_t>(kBlock) == 0;
  };
  {
    std::size_t aligned = 0;
    double alignedCents = 1.0e9;
    for (std::size_t repeats = 2; repeats <= 64; ++repeats) {
      const double idealBlocks =
          static_cast<double>(loopSource) * ratio * static_cast<double>(repeats) / kBlock;
      if (idealBlocks > static_cast<double>(maxLoopBlocks)) break;
      if (!copyBoundaryIsBlockAligned(repeats)) continue;
      const double cents = std::fabs(centsFor(repeats));
      if (cents < alignedCents) {
        alignedCents = cents;
        aligned = repeats;
      }
    }
    // THE GATE IS THE PROJECT'S OWN AUDIBILITY LINE, not five cents. Five cents was the wrong bar here: it is
    // the threshold below which PITCH work is not worth doing, whereas this is a CLICK being removed, and the
    // user's stated priority is the click ("if we loop the sample like on the SNES then the samples will
    // detune" is why they did not want the SNES loop point, not an argument for accepting a splice). A quarter
    // tone is the ceiling the rest of this file already uses for a tuning change made in exchange for a seam.
    if (aligned != 0 && alignedCents <= 25.0) {  // 25 cents: the quarter-tone ceiling `kLoopStartMaxCentsShift`
                                                 // declares below, repeated here because that constant is
                                                 // declared after this function.
      choice.repeats = aligned;
      choice.errorCents = centsFor(aligned);
      choice.phaseAligned = true;
      return choice;
    }
  }

  double best = std::fabs(choice.errorCents);
  for (std::size_t repeats = 2; repeats <= 64; ++repeats) {
    const double idealBlocks =
        static_cast<double>(loopSource) * ratio * static_cast<double>(repeats) / kBlock;
    if (idealBlocks > static_cast<double>(maxLoopBlocks)) break;
    const double cents = centsFor(repeats);
    // A later repeat count wins only by a clear margin, so the smallest loop that is inaudible wins ties
    // and the bank does not grow for a fraction of a cent.
    if (std::fabs(cents) < best - 0.5) {
      best = std::fabs(cents);
      choice.repeats = repeats;
      choice.errorCents = cents;
    }
  }
  return choice;
}

// HOW LONG A SHORT LOOP MAY BE EXTENDED TO. The cap exists to bound bank size, and it was 128 blocks -- 81 ms
// of loop, whose grid floor is about 7 cents. MEASURED: the whole FF4 bank is 113,456 bytes of SPU ADPCM
// against the SPU's 524,288, so the cap was not protecting anything that was ever close to full, while it WAS
// the thing standing between dbass and a clean loop: dbass's body is 288 source samples (18 blocks), so 9
// repetitions is all 128 blocks allow, leaving a -5.8 cent residual that has to be corrected in the pitch
// register -- and that register retunes the ATTACK as well as the loop.
//
// 256 blocks doubles the longest loop to 162 ms and halves the grid floor. The material inside a loop is
// periodic by definition, so a longer loop is the same sound, only longer; the cost is bank bytes and nothing
// else. The measurement that justifies the number is in tests/ff4_import.cpp, which prints the residual for
// every looped row and the bank's size before and after.
constexpr std::size_t kFf4MaxLoopBlocks = 512;  // 162 ms of loop: the grid floor is then ~1.8 cents

// =============================================================================
// WHERE THE LOOP SEAM GOES -- choosing the start block, not just rounding to it
// =============================================================================
//
// THE DEFECT THIS EXISTS FOR, MEASURED. A looped sample is played as [loopStart..N) and then wrapped back
// to `loopStart`, so the waveform has to be at the same point of its cycle at both ends or the wrap is a
// step -- a click on every repetition. The builder used to round the ideal loop start to the NEAREST PSX
// block (`(outLoop + 14) / 28`), which moves the start by up to +-14 output samples and therefore decides
// the seam by luck: the loop END is the stream's last block and nothing moves it, so a 14-sample error in
// the start is a 14-sample phase error across the wrap.
//
// MEASURED with `scratch/lead/lead_census seam ff6 0` (the Lead's independent probe, which decodes the
// BANK's own SPU-ADPCM with the hardware's block semantics and compares the wrap step against the loop's
// median step) and predicted first with `scratch/ff6/seam_probe.exe` (the same metric plus a search over the
// start block): of 44 looped FF6 articulations, **21 had a wrap step at or above 4x the waveform's own
// step**, against **3 of 43** for the CARTRIDGE's own BRR measured the same way -- so the transcode was
// manufacturing about seven times as many clicking loops as the source material contains. The start search
// takes that to **2 of 44 on the Lead's probe**, and both survivors are rows the CARTRIDGE itself has a seam
// on (row 7 is a source CLICK, row 41 is the row whose `hasLoop` disagreed with the BRR flag -- see the
// loop-flag note in the FF6 section). The mean ratio over the 44 falls from 6.5 to 0.7 on `seam_probe`.
// (Those are the pre-2026-10-18 figures, when the kick was still looped; the bank now loops 43 rows and
// row 41 is a one-shot, so its survivor is gone.)
//
// WHY A SEARCH AND NOT AN EXACT RULE. The ideal start is not block-aligned, so the choice is between
// candidate blocks; which one lines the two ends up depends on the waveform's own period, and for a
// non-integer period no candidate is exact. A search measures the actual seam for the candidates the format
// can express, which is the same shape as `chooseLoopRepeats` next to it: pick the candidate that makes the
// artefact smallest rather than the one the arithmetic lands on.
//
// WHAT IT MOVES, AND THE BUDGET THAT BOUNDS IT. It does NOT move the loop END, which is the stream's last
// encoded block -- so moving the start moves the encoded loop LENGTH by the same displacement, and the
// length is what `loopErrorCents` measures. `fineTuneCents` then retunes the WHOLE voice, attack included,
// so an uncapped search buys a clean wrap with instrument detune: MEASURED uncapped on FF6, the correction
// moved by up to -107 cents (row 60), -81 (row 14), -62 (row 39) -- a semitone of detune on three rows. The
// user has a standing complaint that samples must stay tuned to their origin games, so that is not a trade
// this code is allowed to make silently.
//
// THE RULE, and it is enforced here rather than at each call site so FF4/FF5/FF6 cannot diverge:
// **the seam search may not buy a clean wrap with a tuning change.** A candidate is admissible only when the
// correction it implies is within `kLoopStartMaxCentsShift` of the correction the OLD nearest-block start
// would have produced; among admissible candidates the smallest wrap step wins, ties going to the candidate
// closest to the ideal start. If NO candidate is admissible the old start is kept and the seam is what it
// was -- and the caller is told, by `rejected`, so the number of rows left clicking to protect the tuning is
// reportable rather than invisible.
// HOW FAR THE SEARCH MAY LOOK, and why it is not 6 any more.
//
// MEASURED, 2026-10-15, on the BUILT banks rather than on the cartridge: the worst residual wrap in FF5's bank
// is articulation 21 (`b3`) at 5.3x the waveform's own median step, and in FF6's it is `tbell` at 12.4x --
// which is a full-scale jump, 104 % of the body's own peak. Both are rows the builder reports as "kept the old
// loop start because no candidate brought the wrap under 2x". With a window of 6 blocks the search can only
// look +-168 output samples around the ideal start; on a loop body hundreds of blocks long that is a search of
// the wrong size, and "no candidate" then means "none within 6 blocks", not "none".
//
// WIDENING IS SAFE BY CONSTRUCTION, which is why it is the first thing tried rather than a budget change:
//   * tier 1 still admits a candidate only within `kLoopStartMaxCentsShift` (25 cents);
//   * tier 2 still admits one only within `kLoopStartOverBudgetCents` (60) AND only when the old splice was a
//     click (>= 4x the median step) that the candidate removes (< 2x);
//   * the smallest wrap step still wins, ties going to the block nearest the ideal start.
// A wider window therefore cannot cost tuning that the budgets did not already allow; it only stops the
// search from concluding "nothing better exists" on the evidence of 12 candidates.
constexpr int kLoopSeamSearchBlocks = 64;
constexpr double kLoopStartMaxCentsShift = 25.0;  // a quarter tone
// TIER 2, and the only thing it is allowed to buy: a candidate that costs more tuning than the quarter tone
// above may still be taken -- up to a semitone's worth -- but ONLY when it actually removes a click, measured
// against the waveform's own step (from >= 4x the median step to < 2x). Decided by the Lead on FF5's numbers:
// library row 26's clean wrap costs 46 cents, its cartridge source wraps at 0.1x, and leaving it clicking is a
// 13 Hz buzz the user can hear, while the correction is the engine's own mechanism for keeping the SUSTAINED
// pitch right. The ceiling and the "removes a click" condition are what keep that from becoming an uncapped
// search: FF6's uncapped measurement moved corrections by up to 107 cents on rows that were not clicking.
constexpr double kLoopStartOverBudgetCents = 60.0;

struct LoopStartChoice {
  std::size_t block = 0;   // the block to snap the loop start to
  double shiftCents = 0.0; // the correction this choice moves, against the old nearest-block start
  bool rejected = false;   // no candidate fitted either budget, so the old start was kept
  bool overBudget = false; // taken by TIER 2: inside 60 cents, and only because it removed a click
};

// The correction `loopErrorCents` will carry for a loop starting at `block`, computed the way BOTH builders
// compute it: the ideal length is a WHOLE NUMBER OF SOURCE PERIODS, `round(actual / q) * q`, not a fixed
// sample count. Passing a single rounded ideal instead would make the budget measure the wrong quantity --
// MEASURED: it let FF6 rows 17 and 43 through with a 69- and 54-cent correction because the one rounded ideal
// sat between the ideal for two different candidate lengths.
[[nodiscard]] double loopCentsForBlock(std::size_t block, double periodOut, std::size_t totalSamples) noexcept {
  const std::size_t actual = totalSamples - block * chip::spu::kSamplesPerBlock;
  if (periodOut <= 0.0 || actual == 0) return 0.0;
  const double periods = std::max(1.0, std::round(static_cast<double>(actual) / periodOut));
  return 1200.0 * std::log2(periodOut * periods / static_cast<double>(actual));
}

// NO BUDGET IS APPLIED WHEN THE CALLER PASSES NO PERIOD, and that overload exists so a builder that applies
// its OWN budget basis can still call the seam search. It is not a silent default: a caller that omits
// `periodOut` cannot have a budget computed for it (zero would read as an infinite correction and reject every
// candidate), so it gets the plain seam-minimising search, which is the pre-budget behaviour, and it is that
// caller's job to bound the result. BOTH builders now pass `periodOut`, so both get the budget; the 2-arg
// form is kept only so this stays a usable seam search on its own. `periodOut` is ONE SOURCE PERIOD SCALED BY
// THE RESAMPLE RATIO, i.e. the
// loop body over its repeat count, which is what both builders already have to hand for their correction.
[[nodiscard]] LoopStartChoice chooseLoopStartBlock(std::span<const std::int16_t> resampled,
                                                   std::size_t idealStartSample,
                                                   double periodOut = 0.0) {
  constexpr std::size_t kBlock = chip::spu::kSamplesPerBlock;
  LoopStartChoice out;
  const std::size_t totalBlocks = resampled.size() / kBlock;
  if (totalBlocks == 0) return out;

  std::size_t idealBlock = (idealStartSample + kBlock / 2) / kBlock;
  if (idealBlock >= totalBlocks) idealBlock = totalBlocks - 1;
  out.block = idealBlock;
  const bool budgetEnforced = periodOut > 0.0;
  const double referenceCents = loopCentsForBlock(idealBlock, periodOut, resampled.size());

  // The loop body has to keep some length for the seam to mean anything; a candidate that leaves less than
  // two blocks is not a loop, it is the whole sample. The start also has to stay strictly inside, so the
  // candidate range is clipped rather than clamped into a degenerate loop.
  const std::size_t lowest = idealBlock > static_cast<std::size_t>(kLoopSeamSearchBlocks)
                                 ? idealBlock - kLoopSeamSearchBlocks
                                 : 1;
  std::size_t highest = idealBlock + kLoopSeamSearchBlocks;
  if (highest + 2 >= totalBlocks) highest = totalBlocks > 3 ? totalBlocks - 3 : totalBlocks - 1;

  const std::int16_t last = resampled[resampled.size() - 1];
  std::int64_t bestStep = -1;
  std::size_t bestDistance = 0;
  bool found = false;
  for (std::size_t b = lowest; b <= highest && b < totalBlocks; ++b) {
    const double shift = budgetEnforced ? loopCentsForBlock(b, periodOut, resampled.size()) -
                                              referenceCents
                                        : 0.0;
    // A CANDIDATE TABLE, PRINTED RATHER THAN INFERRED. `rejected` means the BUDGET refused the best candidate,
    // not that no candidate was better, and the two readings lead to different fixes: a candidate with a small
    // wrap step refused only by the 25-cent budget is the tier-2 family, while a candidate set where every step
    // is large is an endpoint mismatch no start can fix. `AKSEQ_LOOPSEAM_TRACE=1` prints every candidate
    // considered (block, the wrap step it would give, its pitch cost, and whether the budget skipped it), which
    // is the table that decides it. An env var because this is a diagnostic, not a behaviour.
    //
    // MEASURED WITH IT, for FF5's three short-loop rows (the census's "rejected" rows): the BEST wrap step any
    // candidate offers is 3,992 counts for one row and 15,123 / 23,128 for the other two, with most candidates
    // between 23,000 and 39,000. **So the GEOMETRY refused these rows, not the budget**: a start that would
    // bring the wrap near zero does not exist in their candidate sets, which is what an endpoint mismatch inside
    // the body looks like -- a body full of near-full-scale jumps gives a large step at every ~16-frame block
    // boundary, so there is no smooth start to find, and admitting a 60-cent candidate would detune the row
    // without removing the click.
    // MSVC deprecates `std::getenv` (C4996) and this tree is zero-warning, so the environment is read through
    // the platform's own call. A tiny local helper rather than a project-wide one because this is the only
    // site that needs it.
# if defined(_MSC_VER)
    char* traceEnv = nullptr;
    std::size_t traceEnvLen = 0;
    const bool traceSeam = _dupenv_s(&traceEnv, &traceEnvLen, "AKSEQ_LOOPSEAM_TRACE") == 0 && traceEnv != nullptr;
    std::free(traceEnv);
# else
    const bool traceSeam = std::getenv("AKSEQ_LOOPSEAM_TRACE") != nullptr;
# endif
    if (traceSeam) {
      const std::int64_t traceStep =
          std::abs(static_cast<std::int64_t>(resampled[b * kBlock]) - static_cast<std::int64_t>(last));
      std::fprintf(stderr, "    [cand] block %3zu of %3zu  wrapStep %7lld  shift %+8.2f cents%s%s\n", b,
                   totalBlocks, static_cast<long long>(traceStep), shift,
                   (budgetEnforced && std::fabs(shift) > kLoopStartMaxCentsShift) ? "  BUDGET-SKIPPED" : "",
                   (b == idealBlock) ? "  <- ideal (nearest block)" : "");
    }
    if (budgetEnforced && std::fabs(shift) > kLoopStartMaxCentsShift) continue;
    const std::int64_t step =
        std::abs(static_cast<std::int64_t>(resampled[b * kBlock]) - static_cast<std::int64_t>(last));
    const std::size_t distance = b > idealBlock ? b - idealBlock : idealBlock - b;
    if (!found || step < bestStep || (step == bestStep && distance < bestDistance)) {
      found = true;
      bestStep = step;
      bestDistance = distance;
      out.block = b;
      out.shiftCents = shift;
    }
  }
  if (budgetEnforced) {
    // ---- TIER 2: A CLICK MAY BE REMOVED AT UP TO 60 CENTS, AND ONLY FOR THAT -------------------------
    //
    // The waveform's own step is the yardstick (the same quantity `probe_loop_seam` and the Lead's census use):
    // the median |sample-to-sample| inside the loop the OLD start would have produced. Tier 2 fires only when
    // that old splice was a click by the project's own convention (>= 4x the median) and the candidate brings
    // it under 2x, so a row that was already clean can never be moved here.
    //
    // IT IS REACHED WHEN TIER 1'S BEST IS STILL A CLICK, not only when tier 1 is empty -- and that reading is
    // deliberate, because TIER 1 CAN NEVER BE EMPTY: the nearest block is always admissible at a shift of 0, so
    // a literal "if no tier-1 candidate exists" would make tier 2 unreachable and `rejected` dead, and row 26
    // (the Lead's deciding case, whose clean wrap costs 46 cents) would stay clicking. If the strict reading is
    // what was wanted, this is the line to change back.
    std::vector<std::int64_t> steps;
    const std::size_t referenceFirst = idealBlock * kBlock;
    if (referenceFirst < resampled.size()) {
      steps.reserve(resampled.size() - referenceFirst);
      for (std::size_t i = referenceFirst + 1; i < resampled.size(); ++i) {
        steps.push_back(std::abs(static_cast<std::int64_t>(resampled[i]) -
                                 static_cast<std::int64_t>(resampled[i - 1])));
      }
    }
    double medianStep = 0.0;
    if (!steps.empty()) {
      const std::size_t mid = steps.size() / 2;
      std::nth_element(steps.begin(), steps.begin() + static_cast<std::ptrdiff_t>(mid), steps.end());
      medianStep = static_cast<double>(steps[mid]);
    }
    const std::int64_t oldStep = std::abs(static_cast<std::int64_t>(resampled[idealBlock * kBlock]) -
                                          static_cast<std::int64_t>(last));
    const bool oldWasClick = medianStep > 0.0 && static_cast<double>(oldStep) >= 4.0 * medianStep;
    const bool bestStillClicks = found && medianStep > 0.0 && static_cast<double>(bestStep) >= 2.0 * medianStep;
    if (oldWasClick && (!found || bestStillClicks)) {
      std::int64_t bestOver = -1;
      std::size_t bestOverDistance = 0;
      for (std::size_t b = lowest; b <= highest && b < totalBlocks; ++b) {
        const double shift = loopCentsForBlock(b, periodOut, resampled.size()) - referenceCents;
        if (std::fabs(shift) > kLoopStartOverBudgetCents) continue;
        const std::int64_t step =
            std::abs(static_cast<std::int64_t>(resampled[b * kBlock]) - static_cast<std::int64_t>(last));
        if (static_cast<double>(step) >= 2.0 * medianStep) continue;  // does not actually remove the click
        const std::size_t distance = b > idealBlock ? b - idealBlock : idealBlock - b;
        if (bestOver < 0 || step < bestOver || (step == bestOver && distance < bestOverDistance)) {
          found = true;
          bestOver = step;
          bestOverDistance = distance;
          out.block = b;
          out.shiftCents = shift;
          out.overBudget = true;
        }
      }
      // THE CLICK IS STILL THERE: say so, so the bank report can name the rows the tuning budget protects.
      if (bestOver < 0) out.rejected = true;
    }
  }
  if (!found) {
    out.block = idealBlock;
    out.shiftCents = 0.0;
    out.rejected = true;
  }
  return out;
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

bool readFileBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& out) {
  // THE NATIVE-PATH OVERLOAD. `std::ifstream(const std::string&)` narrows through the C locale's ANSI code
  // page on Windows, so a non-ASCII name cannot be opened through the string form; the `std::filesystem::
  // path` overload of ifstream uses the wide Win32 call and has no such limit. Same body, one conversion
  // removed - deliberately not delegating to the string overload, which is the conversion being avoided.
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

// The 22 instrument names, mirroring FF4SNES/names.json - which is the ONE name set for FF4, and the
// same set `codec::snes::ff4SampleName` mirrors for the mapping modal.
//
// THIS TABLE USED TO HOLD A DIFFERENT, DISCREDITED SET. Its comment said the names came from
// `tools/snes_sample_extract.py`'s pre-seeded guesses, and that is exactly what they were: guesses.
// FF4SNES/instruments.json records a measurement per id, and on every id where the two vocabularies
// disagree the audio contradicts the descriptive guess - see its own `_note`, and the per-id `source`
// fields. Two examples that matter here, because they are the two ends of the loop question:
//
//   id 1 is a LOOPED sustained tone (BRR end+repeat, steady f0 near A4 for all 16 windows), so it is
//   not the guess table's "Harp Arpeggio" - an arpeggio steps pitch and does not loop;
//   id 4 is a ONE-SHOT that decays to silence, so it is not "Strings Ensemble" - strings sustain.
//
// Printing the guessed names beside measured loop figures, in the same manifest, is how a reader ends
// up believing the wrong one of the two.
const char* const kFf4InstrumentNames[23] = {
    "",       "strings",  "guit",     "piano",    "harp",    "organ",   "trumpet", "flute",
    "marimba", "dbass",   "timpani",  "bpianostr", "rsnare", "kick",    "hsnare",  "hkick",
    "crash",  "phh",      "agogo",    "maracas",  "cuica",   "timbale", "whistle",
};

// VGMTrans' unity-key derivation, as tools/snes_sample_extract.py implements it: the tuning byte is a
// rate multiplier, not a key.
void ff4Tuning(std::uint8_t tuningByte, int& unityKey, int& fineCents) noexcept {
  // THE ABSOLUTE LAW, RESTORED AFTER A MEASURED REGRESSION (2026-10-27). I changed this to apply the
  // byte as a DELTA on the pipeline's unity 72 and the oracle then measured the whole soundtrack
  // 2.96 semitones FLAT (channel 1, 420 aligned windows against spcplay) - because a HIGHER unity key
  // means a LOWER pitch, and 72 is three semitones above this law's 69. The user heard exactly that:
  // "the music is ALL flat now".
  //
  // This law is VGMTrans' unity-key derivation, as tools/snes_sample_extract.py implements it: the
  // tuning byte is a rate multiplier, and the sample is anchored at A440 - `69 - coarse`. It is the
  // law the oracle agrees with; leave the anchor alone.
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

// VGMTRANS' AKAOSNES_V3 TUNING LAW, which is the one FF5 needs and which this bank was not using at all.
//
// The driver keeps a per-slot tuning TABLE and reads it with its own instrument routine -- VGMTrans located
// that routine by signature and the disassembly is unambiguous:
//
//     //090b: f6 00 1a   mov a,$1a00+y      ; y = srcn*2, set by `asl a` / `mov y,a`
//     //090e: d5 20 fb   mov $fb20+x,a
//     //     f6 01 1a   mov a,$1a01+y      ; the second byte of the same 16-bit entry
//     //     f6 80 1a   mov a,$1a80+y      ; and the ADSR table beside it
//
// so `addrTuningTable + srcn * 2`, little-endian, is right for V3 -- which is what the decoder's
// `ff5InstrumentSlots` already reads at `$1A00`.
//
// VGMTrans' `AkaoSnesRgn` (AkaoSnesInstr.cpp, the `else` branch of the V1/V2 test) turns that 16-bit word
// into a pitch, and it is not a linear one:
//
//     pitch_scale = (tuning1 <= 0x7f) ? 1.0 + tuning1/256.0 : tuning1/256.0;
//     pitch_scale += tuning2 / 65536.0;
//     fine = modf(log2(pitch_scale) * 12.0, &coarse);      // semitones
//     if (fine >= 0.5)  { coarse += 1; fine -= 1; }        // normalise into [-0.5, 0.5)
//     else if (fine <= -0.5) { coarse -= 1; fine += 1; }
//     unityKey = 69 - coarse;   fineTune = fine * 100;
//
// MEASURED on "104 Hurry! Hurry!" with the decoder's own reading of the same word: slot 0 is 0xA0E0, whose
// scale is 224/256 + 160/65536 = 0.87744 and whose semitones are log2(.87744)*12 = -2.263 -- exactly the
// -2.264 the decoder reports. That agreement is what says the address, the stride, the endianness and the law
// are all the same on both sides, and that the only thing missing is that the bank never applied it.
//
// WHAT IT COSTS TODAY: `buildFf5BankForImport` hardcodes `unityKey = 72` and takes `fineTuneCents` from the
// LOOP error alone. Slot 37 of that song (the kick) implies -4.98 semitones, so it currently plays about five
// semitones sharp; the resident slots imply -2.26; slot 32 implies +0.03. That is the user's "tuning for
// samples are wrong".
//
// THE BASE KEY IS 69, IT IS NOW MEASURED RATHER THAN INHERITED, AND THE FUNCTION IS DRIVER-NEUTRAL.
//
// VGMTrans' 69 was the only evidence when FF5's bank adopted it. It has since been measured three ways, and
// the third is what lets FF6 use the same function:
//
//   1. FF5, against a live Mesen capture (docs/44 section 9.1): on "The Battle" the cartridge's own DSP pitch
//      register and our player's pitch for the same sample and the same key agree to 1.3 and 2.3 cents over
//      the five multi-key tracks. Moving the base to 72 would move every one of them by +300 cents.
//   2. FF6's 166 snapshots carry 1149 live DSP pitch registers. Under THIS law the median residual against
//      the driver's own pitch table is 3.06 cents; the plain signed-16-bit reading of the same words leaves
//      22.08 (scratch/ff6/gau_law.py, `gau_law2.py`). The residual tail is vibrato, not the law: grouping the
//      voices by (snapshot, program) shows the fractional offset is CONSTANT per program and spreads only
//      where a voice is being modulated.
//   3. FF6's samples themselves. 27 rows have a measurable fundamental; under this law with base key 69 every
//      one lands on a semitone of A440 -- 24 of the 27 in ONE class modulo 12 semitones, against 5 of 27 for
//      the signed-16-bit reading (scratch/ff6/gau_physics2.py). Game samples are recorded at musical pitches,
//      so that is the physics agreeing with the arithmetic.
//
// It is named for the FORMAT rather than for one game on purpose: both V3 (FF5) and V4 (FF6) read the same
// `$1A00 + slot*2` table, index the same 12-entry pitch table in the same way, and apply the same
// `1 + word/65536` multiplier -- V4 at ARAM `$0554`/`$1502`, V3 at `$090B`. A function named after one of
// them is how the other one ended up not calling it.
void akaoSnesTuningFromWord(std::uint16_t tuningWord, int& unityKey, int& fineCents) noexcept {
  const double t1 = static_cast<double>(tuningWord & 0xFFu);
  const double t2 = static_cast<double>((tuningWord >> 8) & 0xFFu);
  double scale = t1 <= 0x7F ? 1.0 + t1 / 256.0 : t1 / 256.0;
  scale += t2 / 65536.0;
  if (scale <= 0.0) {
    unityKey = 72;  // degenerate: keep the bank's old default rather than divide by zero
    fineCents = 0;
    return;
  }
  const double semitones = std::log2(scale) * 12.0;
  double coarse = 0.0;
  double fine = std::modf(semitones, &coarse);
  if (fine >= 0.5) {
    coarse += 1.0;
    fine -= 1.0;
  } else if (fine <= -0.5) {
    coarse -= 1.0;
    fine += 1.0;
  }
  unityKey = 69 - static_cast<int>(coarse);
  fineCents = static_cast<int>(std::lround(fine * 100.0));
}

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

// THE AKAO SNES TUNING LAW, PUBLIC FORM. The internal one is `akaoSnesTuningFromWord` above and is what the
// FF5 and FF6 builders call; this exposes the same law to the `.spc` slot banker (a snapshot's per-slot table
// is the same format) and to tests, so there is one formula rather than two.
void snesTuningKeyForWord(std::uint16_t tuningWord, int& unityKey, int& fineCents) noexcept {
  akaoSnesTuningFromWord(tuningWord, unityKey, fineCents);
}

// AN S-DSP (ADSR1, ADSR2) PAIR TO THIS PROJECT'S EIGHT-FIELD FF7 ENVELOPE DESCRIPTOR.
//
// This was a lambda inside the FF5 builder, which is why the FF6 builder could not use it and reached for
// `ff4AdsrFields()` instead -- a cross-driver leak. It is the SAME conversion the converter applies to the
// sequence's `$DD`/`$E0`/`$DF` commands (docs/46 sections 5.2-5.5: attack rate, decay rate, sustain level
// `(SL*2)+1`, sustain rate, and Standard-KOFF release), so hoisting it keeps one mapping in one place. The
// names below are still FF5's because FF5's driver is where the mapping was measured; the mapping itself is
// the S-DSP's, and FF6's own constant goes through it unchanged.
[[nodiscard]] std::array<std::uint8_t, 8> akaoSnesEnvelopeFor(std::uint8_t adsr1,
                                                             std::uint8_t adsr2) noexcept {
  // THE S-DSP'S OWN FIELD ORDER, from docs/46 section 2.1: ADSR1 bits 3-0 are the ATTACK rate, bits 6-4 the
  // DECAY rate and bit 7 the ADSR/GAIN mode select; ADSR2 bits 7-5 the sustain level and bits 4-0 the
  // sustain rate. THIS READ THE HIGH NIBBLE AS ATTACK UNTIL THE CHRONO TRIGGER SLOT BANK NEEDED IT: that
  // inversion happens to be invisible for the FF5/FF6 corpora (their tables' ADSR1 is always `$FF`, or the
  // FF6 default `$FF/$E0`, where both nibbles are equal), but a real pair such as CT's `$FE/$E0`
  // (song 24 slot 32) would have got attack 15/decay 6 instead of attack 14/decay 7 -- the wrong shape for
  // every note. `tests/ct_snes.cpp` pins the corrected mapping on that exact pair.
  const std::uint8_t ar = static_cast<std::uint8_t>(adsr1 & 0x0F);
  const std::uint8_t dr = static_cast<std::uint8_t>((adsr1 >> 4) & 0x07);
  const std::uint8_t sl = static_cast<std::uint8_t>((adsr2 >> 5) & 0x07);
  const std::uint8_t sr = static_cast<std::uint8_t>(adsr2 & 0x1F);
  namespace sc = akseq::codec::snes;
  std::array<std::uint8_t, 8> fields{};
  fields[0] = sc::kFf5AttackRateToFf7Exp[ar];
  fields[1] = sc::kFf5DecayRateToFf7[dr];
  fields[2] = static_cast<std::uint8_t>((sl * 2) + 1);
  fields[3] = sc::kFf5SustainRateToFf7[sr];
  fields[4] = sc::kFf5ReleaseRateFf7;
  fields[5] = ar == 15 ? sc::kFf5AttackModeLinear : sc::kFf5AttackModeExponential;
  fields[6] = sr == 0 ? sc::kFf5SustainModeHold : sc::kFf5SustainModeDecrease;
  fields[7] = sc::kFf5ReleaseModeExponential;
  return fields;
}

// FF6'S DEFAULT ENVELOPE LIVES IN THE ROM AT A NAMED ADDRESS, AND THAT IS WHY THIS CONSTANT EXISTS.
//
// A live read of ARAM `$1A80` from the running cartridge (docs/49 section 14.5au) shows programs 0-7 holding
// `FF E0` -- exactly the sixteen bytes of `ff e0` at ROM **0x05203A**, followed by `10 00`. So the per-program
// table's DEFAULT is cartridge data even though its per-program PATCHES are runtime state. The FF6 builder
// reads this address rather than using FF4's GAIN default, which was a cross-driver leak: all 71 FF6
// articulations measured FF4's neutral `00 0F 0F 7F 04 01 01 04` before the change.
inline constexpr std::uint32_t kFf6DefaultAdsrRomAddress = 0x05203A;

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
  //   release  0x04: Quick-cut release (4.7 ms). On hardware, note-off drops to silence within
  //                    8 ms (S-DSP KOFF). Release in ADSR cannot be used for musical decay because
  //                    when KeyOff is triggered at the end of a note, any long release setting causes
  //                    short staccato notes (e.g. in "The Porno Magazine") to ring out across subsequent
  //                    notes. Musical decay is governed by the GAIN envelope during note sustain, while
  //                    note-off is always a quick cut.
  const std::array<std::uint8_t, 8> fields = {
      0x00,  // attack rate
      0x0F,  // decay rate
      0x0F,  // sustain level
      0x7F,  // sustain rate
      0x04,  // release rate: 0x04 (4.7 ms quick cut, preventing note-off ringing)
      0x01,  // attack mode: bit 0x04 clear, so linear
      0x01,  // sustain mode: exponential and direction bits both clear, so "hold"
      0x04,  // release mode: bit 0x04 set, so exponential
  };
  return fields;
}

std::array<std::uint8_t, 8> ff4InstrumentAdsrFields(int instrumentId) noexcept {  std::uint8_t sr = 127;
  std::uint8_t sm = 1;  // hold
  switch (instrumentId) {
    case 1:   // strings (Sample 1): GAIN Rate 3 (32.5s decay) -> SPU SR 73 (32.22s decay)
    case 4:   // harp (Sample 4): GAIN Rate 3 -> SPU SR 73
      sr = 73; sm = 6; break;
    case 2:   // guit (Sample 2): GAIN Rate 17 (0.95s decay) -> SPU SR 54 (0.93s decay)
    case 3:   // piano (Sample 3): GAIN Rate 17 -> SPU SR 54
    case 20:  // cuica (Sample 20): GAIN Rate 17 -> SPU SR 54
      sr = 54; sm = 6; break;
    case 7:   // flute (Sample 7): GAIN Rate 13 (2.49s decay) -> SPU SR 56 (2.20s decay)
    case 9:   // dbass (Sample 9): GAIN Rate 13 -> SPU SR 56
    case 16:  // crash (Sample 16): GAIN Rate 13 -> SPU SR 56
      sr = 56; sm = 6; break;
    case 11:  // bpianostr (Sample 11): GAIN Rate 10 (5.66s decay) -> SPU SR 60 (4.39s decay)
      sr = 60; sm = 6; break;
    // Infinite hold / sustained instruments or one-shot acoustic samples:
    case 5:   // organ
    case 6:   // trumpet
    case 8:   // marimba (one-shot acoustic sample)
    case 10:  // timpani (one-shot acoustic sample)
    case 12:  // rsnare
    case 13:  // kick
    case 14:  // hsnare
    case 15:  // hkick
    case 17:  // phh
    case 18:  // agogo
    case 19:  // maracas
    case 21:  // timbale
    case 22:  // whistle
    default:
      sr = 127; sm = 1; break;
  }
  return {0x00, 0x0F, 0x0F, sr, 0x04, 0x01, sm, 0x04};
}

unsigned ff4InstrumentGainRate(int instrumentId) noexcept {
  // THE INSTRUMENT GROUPS ARE THE SAME ONES `ff4InstrumentAdsrFields` ABOVE USES, from docs/45 §3's hardware
  // measurement: strings/harp decay at rate 3, guit/piano/cuica at 17, flute/dbass/crash at 13, bpianostr at
  // 10, and every other FF4 instrument HOLDS (rate 0). A test pins the two switches to the same grouping, so
  // the displayed GAIN rate and the ADSR field the app plays cannot describe different instruments.
  switch (instrumentId) {
    case 1:   // strings
    case 4:   // harp
      return 3;
    case 2:   // guit
    case 3:   // piano
    case 20:  // cuica
      return 17;
    case 7:   // flute
    case 9:   // dbass
    case 16:  // crash
      return 13;
    case 11:  // bpianostr
      return 10;
    default:  // every other FF4 instrument: the rate-0 hold
      return 0;
  }
}

double ff4GainRateChipLawSilenceMs(unsigned gainRate) noexcept {
  // THE SAME LAW THE CODEC'S DECAY MODEL USES, so a readout cannot quote a different number from the audio.
  // `chip::snes::gainDecayToSilenceMs` is the theoretical chip law; docs/45 §2 separately records a hardware
  // measurement (its figures sit lower because the 11-bit envelope quantises to zero below about -42 dB).
  // Rate 0 is a hold: infinity, and the callers render that as a word rather than a number.
  return chip::snes::gainDecayToSilenceMs(gainRate);
}

double ff4ReleaseToSilenceMs(unsigned sampleRate) noexcept {
  return ff4ReleaseToSilenceMs(sampleRate, ff4AdsrFields()[4]);
}

// THE SAME MEASUREMENT FOR ANY RELEASE RATE, because the rate has to be CHOSEN rather than assumed.
// On the S-DSP a higher GAIN rate is a FASTER decrease (rate 0 takes 0x7FF samples, rate 23 about an
// eighth of that); on the PSX a higher release rate is SLOWER - measured here, rate 17 does not reach
// -60 dB inside ten seconds while rate 8 gets there in under 300 ms. The two scales therefore run in
// OPPOSITE directions, which the first version of `psxReleaseRateForGainRate` got backwards, and the
// only way to pick a rate that means what FF4's GAIN rate meant is to measure the tail each one gives.
double ff4ReleaseToSilenceMs(unsigned sampleRate, unsigned releaseRate) noexcept {
  std::array<std::uint8_t, 8> fields = ff4AdsrFields();
  fields[4] = static_cast<std::uint8_t>(releaseRate & 0x1Fu);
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

// THE MEASURED S-DSP GAIN DECAY LAW, on its own, so the converter's decay field can be CHOSEN against it
// rather than against the model this file used to carry.
//
// WHERE THE NUMBERS COME FROM. scratch/mesen_verify_report.md section 3a, measured on the SNES itself
// through the mesen-mcp fork (docs/24 section 12): GAIN rate 0 holds for ever, rate 3 -> 71.6 s to -60 dB,
// rate 13 -> 7.07 s, rate 15 -> 4.42 s, rate 17 (the driver's note-end value) -> 2.44 s, rate 31 -> about
// 0.10 s. The law behind those anchors is the S-DSP's own period table: an exponential GAIN decrease
// updates the envelope once every `period[rate]` samples and subtracts 1/256 of the current level per
// update, so the time constant is 256 periods and the -60 dB time is tau * ln(1000). At 32000 Hz that
// reproduces the whole table from one array: rate 3 = 256*1280/32000 * 6.9078 = 70.7 s (measured 71.6),
// rate 13 = 7.07 s (measured 7.07), rate 17 = 2.65 s (measured 2.44), rate 31 = 0.06 s (measured ~0.10 -
// the one anchor the model is short on, and it is 300x faster than any note FF4 plays).
//
// THE MODEL THIS REPLACES was "a logarithmic decrement of (rate + 1) per sample over an 11-bit counter,
// i.e. 63.97/(rate+1) ms": 16 ms at rate 3, 3.6 ms at rate 17. Wrong by ~4400x at rate 3 and by ~680x at
// rate 17, and it is why the converter sent fast PSX decay fields to FF4's slow string pads.
constexpr std::array<std::uint16_t, 32> kSdspGainPeriodSamples = {
    0,    2048, 1536, 1280, 1024, 768, 640, 512, 384, 320, 256, 192, 160, 128, 96, 80,
    64,   48,   40,   32,   24,   20,  16,  12,  10,  8,   6,   5,   4,   3,   2,  1};

double ff4GainDecayToSilenceMs(unsigned gainRate) noexcept {
  // THE LAW IS THE CHIP'S (chip/snes_gain.h): the FF4 codec records the 0xDC program's end decay from it,
  // and a codec must not depend on the bank layer. Unchanged numbers; this spelling stays for the tests.
  return chip::snes::gainDecayToSilenceMs(gainRate);
}

// THE SAME MEASUREMENT FOR A PSX DECAY FIELD (0..15), which is what `0xB0`'s low nibble carries and what
// the converter must choose.
//
// THE MEASUREMENT IS OF THE DECAY SEGMENT with sustain level 0, which is exactly what the converter emits
// alongside it: `0xB0 {field, 0}` leaves the segment heading for the SPU's sustain level 0 - 0x800, i.e.
// one sixteenth of full scale, -24 dB. A -60 dB figure therefore cannot be reached INSIDE the segment, so
// the segment's own time is measured to its floor and scaled by the log of the ratio: the ramp is
// exponential, so its time to any lower level is the floor time times ln(1000)/ln(0x7FFF/0x800). Measuring
// the floor and scaling is not the same as modelling the slope: the floor time is what the SPU model in
// chip/spu_adsr.cpp actually does with the register, and tests/akao_bank_collections.cpp prints the whole
// sweep and picks the field from it.
double ff4DecayToSilenceMs(unsigned sampleRate, unsigned decayRate) noexcept {
  std::array<std::uint8_t, 8> fields = ff4AdsrFields();
  fields[1] = static_cast<std::uint8_t>(decayRate & 0x0Fu);  // 0xB0's low nibble: the decay rate
  fields[2] = 0;                                             // 0xB0's high nibble: sustain level 0
  chip::spu::Envelope envelope;
  envelope.configure(adsrFromFields(fields.data()));
  envelope.keyOn();
  const unsigned rate = sampleRate == 0 ? chip::spu::kSpuNativeRate : sampleRate;
  // Past the attack (three samples at the FF4 fields) so the count is the decay's own.
  std::size_t guard = 0;
  while (envelope.phase == chip::spu::Phase::Attack && guard < 64) {
    envelope.tick();
    ++guard;
  }
  const std::int32_t floorLevel = chip::spu::sustainLevelOf(0);
  const std::size_t limit = static_cast<std::size_t>(rate) * 60u;  // a 60 s ceiling on any field
  std::size_t samples = 0;
  while (envelope.phase == chip::spu::Phase::Decay && samples < limit) {
    envelope.tick();
    ++samples;
  }
  const double toSixtyDb =
      std::log(1000.0) /
      std::log(static_cast<double>(chip::spu::kEnvelopeMax) / static_cast<double>(floorLevel));
  return 1000.0 * static_cast<double>(samples) / static_cast<double>(rate) * toSixtyDb;
}

// ================================================================================================
// THE EXACT LOOP SOLVE'S BOUNDS AND DIVISOR GRID, SHARED BY THE FF4 AND FF5 BUILDERS (FF6 keeps its
// own copies: its builder is the reference schema and is not to be modified)
// THESE MIRROR FF6'S BAND ON PURPOSE, AND ARE DELIBERATELY DUPLICATED RATHER THAN TAKEN FROM FF6'S CODE. FF6's
// builder is the reference implementation for this schema and is NOT to be modified, so the numbers are
// repeated here with the derivation pointed at rather than factored out of FF6's code.
// `planExactLoop` reaches the PSX grid by one of two routes, route A keeping the source rate (32000, no
// resampling, no pitch error) when the grid already allows it, and route B picking `R = 896000 /
// gcd(start, total)`. A BRR loop start and length are both multiples of 16, so `g` is a multiple of 16 and the
// reachable rates are 56000 (`g = 16`) and 28000 (`g = 32`) -- nothing else lands in a useful band. The band
// lets the solver prefer the CHEAP route rather than the loud one; excluding 56000 leaves rows unsolvable and
// excluding 28000 forces every rate-shifted row to 1.75x the source.
//
// THE COPY BOUND IS A BOUND ON THE EXTENSION, NOT A FEATURE: the solver stops here and reports `solved =
// false` rather than growing a sample without limit.
constexpr double kExactLoopRateMin = 24000.0;
constexpr double kExactLoopRateMax = 60000.0;
constexpr std::size_t kExactLoopMaxCopies = 40;

// ================================================================================================
// FF5'S EXACT LOOP PLAN -- FF6'S SCHEMA WITH A WIDER CANDIDATE SEARCH
// ================================================================================================
//
// FF6's solver takes `g = gcd(length, start)` and reaches the grid at `R = 896000 / g`. That is exact, and for
// FF6's library it lands in a usable band because its gcds are 16 or 32. MEASURED over FF5's 25 looped rows,
// the same rule fails ELEVEN of them: their gcds are 48, 64, 144 or 288, which put `R` at 18666, 14000, 6222
// or even 3111 Hz -- below any usable band. FF6 REFUSES the whole bank in that case; FF5 cannot, because that
// would refuse The Battle and six other songs.
//
// THE GCD IS NOT THE ONLY LEGAL ALIGNMENT -- EVERY DIVISOR OF IT IS TOO. The grid needs `d | start` and
// `d | length` for `R = 896000 / d`, and every divisor of the gcd satisfies both. With the divisor search all
// 25 looped FF5 rows solve exactly, at rates between 28000 and 56000 Hz (the table is in docs/57 section 15;
// `scratch/lead/ff5_rates2.py` recomputes it from the library header). `d = 28` is FF6's route A -- 32000 Hz,
// no resampling at all -- and falls out of the same search rather than being special-cased.
//
// THIS IS FF5'S OWN CODE. FF6's `planExactLoop` and its builder are NOT modified: the shared struct and the
// shared encoder are used exactly as FF6 uses them, and only the candidate search differs.
[[nodiscard]] ExactLoopPlan ff5PlanExactLoop(std::size_t totalSource, std::size_t loopStartSource,
                                             std::size_t maxCopies) noexcept {
  ExactLoopPlan best;
  double bestDistance = 0.0;
  bool haveBest = false;
  const std::size_t body = totalSource > loopStartSource ? totalSource - loopStartSource : 0;
  for (std::size_t copies = 0; copies <= maxCopies; ++copies) {
    const std::size_t total = totalSource + copies * body;
    const std::size_t common = std::gcd(total, loopStartSource);
    for (std::size_t divisor = 1; divisor <= common; ++divisor) {
      if (common % divisor != 0) continue;
      const double rate = static_cast<double>(kRateNumerator) / static_cast<double>(divisor);
      if (rate < kExactLoopRateMin || rate > kExactLoopRateMax) continue;
      // PREFER THE RATE CLOSEST TO THE CARTRIDGE'S OWN 32000 Hz. It is the least rate conversion -- 32000
      // itself is route A, where no resampling happens at all -- so both the quality and the offset the
      // articulation has to carry are smallest. Ties go to the fewest appended copies.
      const double distance = std::abs(std::log2(rate / kSnesRate));
      const bool better = !haveBest || distance < bestDistance - 1e-12 ||
                          (std::abs(distance - bestDistance) <= 1e-12 && copies < best.copies);
      if (!better) continue;
      haveBest = true;
      bestDistance = distance;
      best.solved = true;
      best.sourceRate = std::abs(rate - kSnesRate) < 1e-6;
      best.copies = copies;
      best.startSource = loopStartSource;
      best.rate = rate;
      // `divisor | start` and `divisor | total`, so both land exactly on the 28-sample grid with no rounding.
      best.outputSamples = total * kPsxSamplesPerBlock / divisor;
      best.startOutput = loopStartSource * kPsxSamplesPerBlock / divisor;
      best.phaseErrorSamples = 0.0;
    }
  }
  return best;
}

// ================================================================================================
// THE DIVISOR GRID, FOR ANY LOOP GEOMETRY (FF5's planner above and FF4's below both use it)
// ================================================================================================
//
// A loop lands EXACTLY on the PSX grid when `d | start` and `d | total` for `rate = 896000 / d`: both ends
// are then whole numbers of 28-sample blocks with no rounding at all. The candidates are therefore the
// divisors of `gcd(start, total)`, and the choice among them is the rate closest to the cartridge's own
// 32000 Hz -- the least rate conversion, so the best quality and the smallest offset for the articulation to
// carry. (`d = 28` is 32000 Hz exactly, which is FF6's route A: it falls out of this rather than being
// special-cased.) FF6's own `planExactLoop` tries only `d = gcd`, which is enough for FF6's library and is
// why FF6's code is left alone.
struct DivisorGridRate {
  bool ok = false;
  std::size_t divisor = 0;
  double rate = 0.0;
};

[[nodiscard]] DivisorGridRate chooseDivisorGridRate(std::size_t startSource, std::size_t totalSource) noexcept {
  DivisorGridRate best;
  if (startSource == 0 || totalSource <= startSource) return best;
  const std::size_t common = std::gcd(startSource, totalSource);
  double bestDistance = 0.0;
  for (std::size_t divisor = 1; divisor <= common; ++divisor) {
    if (common % divisor != 0) continue;
    const double rate = static_cast<double>(kRateNumerator) / static_cast<double>(divisor);
    if (rate < kExactLoopRateMin || rate > kExactLoopRateMax) continue;
    const double distance = std::abs(std::log2(rate / kSnesRate));
    if (best.ok && distance >= bestDistance - 1e-12) continue;
    best.ok = true;
    best.divisor = divisor;
    best.rate = rate;
    bestDistance = distance;
  }
  return best;
}

// ================================================================================================
// FF4'S EXACT LOOP PLAN -- THE WARM-UP COPY IS PART OF THE GEOMETRY
// ================================================================================================
//
// FF4's builder keeps a warm-up copy at the FRONT that the loop never plays, and starts the loop one copy in
// (see the comment at its call site: the encoder carries the ADPCM predictor's two-sample history from block to
// block, so the block at the loop start is otherwise encoded with the history the ATTACK left, while the player
// arrives at the wrap with the loop's own history -- a click every loop). The exact solve has to respect that
// geometry rather than the ROM's bare loop point, so for `repeats` copies of the body the encoded loop starts at
// `attack + 1 body` and ends at `attack + (repeats + 1) bodies`.
//
// `repeats == 1` is the ROM's own loop, unchanged in content. The search extends it only as far as the grid
// needs, and the rate is then chosen so that BOTH of those positions are exact.
[[nodiscard]] ExactLoopPlan ff4PlanExactLoop(std::size_t totalSource, std::size_t loopStartSource,
                                             std::size_t maxRepeats) noexcept {
  ExactLoopPlan best;
  const std::size_t body = totalSource > loopStartSource ? totalSource - loopStartSource : 0;
  if (body == 0) return best;
  double bestDistance = 0.0;
  for (std::size_t repeats = 1; repeats <= maxRepeats; ++repeats) {
    const std::size_t start = loopStartSource + body;
    const std::size_t total = loopStartSource + body * (repeats + 1);
    const DivisorGridRate grid = chooseDivisorGridRate(start, total);
    if (!grid.ok) continue;
    const double distance = std::abs(std::log2(grid.rate / kSnesRate));
    if (best.solved && distance >= bestDistance - 1e-12) continue;
    bestDistance = distance;
    best.solved = true;
    best.sourceRate = std::abs(grid.rate - kSnesRate) < 1e-6;
    best.copies = repeats;
    best.startSource = start;
    best.rate = grid.rate;
    best.outputSamples = total * kPsxSamplesPerBlock / grid.divisor;
    best.startOutput = start * kPsxSamplesPerBlock / grid.divisor;
    best.phaseErrorSamples = 0.0;
  }
  return best;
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
  if (brrTable + 23u * 3u > size || loopTable + 23u * 4u > size || freqTable + 22u > size) {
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
    // WHERE THE BRR PAYLOAD IS IN THE ROM: the record's own offset plus its two-byte length delimiter.
    // Carried so the articulation can name its source image location (`sourceBrrOffset`), which the
    // cross-SNES SPC export needs to copy the cartridge's bytes verbatim into another driver's snapshot.
    std::size_t brrAt = 0;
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
    instrument.brrAt = static_cast<std::size_t>(at) + 2u;
    instrument.brr = decodeBrr(std::span<const std::uint8_t>(data + at + 2u, length));
    // ---- THE LOOP TABLE IS 4-BYTE ENTRIES INDEXED BY SAMPLE ID, AND THE OFFSET IS THE u16 AT +2 ----
    //
    // This read used to be `readLe16(loopTable + (id-1)*2)`, which is wrong twice over: the stride is
    // four bytes, not two, and the table is indexed BY SAMPLE ID with entry 0 unused - like the BRR
    // pointer table, which is read at `brrTable + id*3`. The two errors compound, so every instrument
    // got another instrument's loop point, which is exactly the user's report: "they map correctly but
    // they still don't loop (they technically do, but they don't follow their proper sample looping
    // positions)". The worst case is not subtle - FF4's flute (sample 7) is 387 bytes with its loop at
    // +369, a two-block wavetable loop; the old read gave it +0, so the whole 21 ms sample looped,
    // attack and all, and a steady flute tone became a 46 Hz pulse train.
    //
    // WHAT PINS THIS READING, because it is a byte layout and a guess would be worthless:
    //   * SELF-CONSISTENCY, 22/22: the ROM's own loop bit (bit 1 of the END BRR block) marks exactly
    //     ten instruments as looped, and under this read exactly those ten have a non-zero loop offset
    //     and all twelve one-shots have zero. The old read gave non-zero offsets to five one-shots and
    //     zero to eight looped instruments.
    //   * THE DRIVER'S OWN RECORDS: the FF4 driver builds a table of (startARAM, loopARAM) pairs for
    //     the samples it loads (The Prelude's sits at ARAM 0x1F00), and across 24 snapshots the pair
    //     `(address, address + this offset)` is present in ARAM for 129 of 138 (sample, song) finds.
    //     The old read matched 30 of 118. Its own values are the proof in miniature: sample 1 -> 27,
    //     sample 7 -> 369, sample 4 -> 0, sample 10 -> 0, sample 16 -> 1467, all read here.
    //   * THE TABLE'S EXTENT: 23 entries of four bytes span 0x0248CF..0x02492B, which is exactly where
    //     the frequency table pointer (sound base + 12) points. The reading fits the region's end.
    instrument.loopBytes =
        readLe16(data + loopTable + static_cast<std::size_t>(id) * 4u + 2u);
    // ---- THE TUNING TABLE IS ID-INDEXED, LIKE THE TWO TABLES ABOVE IT (this read used to be `id - 1`) --
    //
    // A one-byte entry per SAMPLE, entry 0 unused, exactly like the BRR-pointer and loop tables beside it.
    // Read at (id-1), every instrument got its NEIGHBOUR's tuning: FF4's guitar, trumpet, harp and marimba
    // came out about two semitones sharp, which is the "samples are out of tune" report that prompted this.
    //
    // WHAT SETTLES IT, in order of strength:
    //   * VGMTRANS, AN INDEPENDENT IMPLEMENTATION. `AkaoSnesInstr.cpp` (the copy this project keeps at
    //     C:\SEDIT\vgmtrans_akao_source, docs/23 section 3.3) reads, for AKAOSNES_V1:
    //         tuning1 = readByte(addrTuningTable + srcn);      // one byte, indexed by srcn
    //     and its pitch-scale formula is the same one `ff4Tuning` implements. It is id-indexed, with no
    //     `- 1` anywhere.
    //   * THE DRIVER'S OWN INDEXING: the instrument-load routine stores the sample number and then reads
    //     `mov a,$ff00+y` with y = that number (docs/24 section 1.2), i.e. by sample number, not by
    //     sample-number-minus-one.
    //   * THE FAMILY RESEMBLANCE AND THE DRUMS: the region 0x02492B..0x024942 is 23 bytes for 22 samples,
    //     so entry 0 is unused - and under id-indexing every one of the ten percussion instruments reads
    //     0x00 (untuned), where (id-1) gave the snare a stray 0x02.
    //   * VGMTrans also confirms the envelope side of docs/27 independently: for V1 it does not read an
    //     ADSR table at all, it hardcodes adsr1 = 0xff, adsr2 = 0xe0 - FF4's note-on registers, exactly as
    //     the driver disassembly in docs/27 section 2 has them.
    instrument.tuning = data[freqTable + static_cast<std::size_t>(id)];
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

  // THE DIRECTORY SLOT THE SNAPSHOT LOADED A SAMPLE INTO, for the PS1 -> SNES SPC export's program map: the
  // S-DSP DIR entry whose `start` equals the ARAM address the content search found. It is the same rule the
  // auto bank uses for its snapshot route, applied to a bank the cartridge alone cannot supply.
  const auto dirSlotForAramAddress = [&spc](std::size_t address) -> std::uint16_t {
    if (spc.empty() || address == 0) return 0xFFFF;
    if (spc.size() < 0x10100u + 0x80u) return 0xFFFF;
    const std::uint32_t page = static_cast<std::uint32_t>(spc[0x10100u + 0x5Du]) << 8;
    if (static_cast<std::size_t>(page) + 4u * 256u > 0x10000u) return 0xFFFF;
    for (std::uint32_t slot = 0; slot < 256u; ++slot) {
      const std::size_t at = 0x100u + static_cast<std::size_t>(page) + 4u * static_cast<std::size_t>(slot);
      const std::uint16_t start = static_cast<std::uint16_t>(spc[at] | (spc[at + 1u] << 8));
      if (start == 0u || start == 0xFFFFu) continue;
      if (static_cast<std::size_t>(start) == address) return static_cast<std::uint16_t>(slot);
    }
    return 0xFFFF;
  };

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

    // ---- A SHORT LOOP IS LENGTHENED BEFORE IT IS ENCODED (see chooseLoopRepeats) --------------------
    //
    // The ROM's loop body is repeated N times in the SOURCE before resampling, so the loop's start is
    // untouched, the loop's body is the same periodic material, and the block grid has N times as much
    // room to land on. `resamplePcm` needs no change: it wraps taps past the end back to the loop point,
    // which is exactly what the hardware does at the seam.
    std::size_t loopRepeats = 1;
    // WHERE THE *ENCODED* LOOP BEGINS. Equal to the ROM's loop point, except that a repeated loop starts
    // one copy later - see the warm-up copy below.
    std::size_t loopStartSample = sourceLoop;
    std::vector<std::int16_t> extended;
    const std::int16_t* encodeData = source.data();
    std::size_t encodeCount = source.size();
    // THE LOOP IS SOLVED EXACTLY, THE WAY FF5'S AND FF6'S ARE (see `ff4PlanExactLoop`): both ends on the PSX
    // 28-sample grid, with the RATE as the dependent variable, so the loop is a whole number of source periods
    // and needs no pitch correction. THIS REPLACES `chooseLoopRepeats`, which lengthened the loop until the
    // block grid error was small and then PAID FOR WHAT REMAINED in cents on the articulation -- measured up to
    // -417.5 cents (four semitones) on the flute and the guitar, and -97.5 on the bass wavetable.
    //
    // FF4's warm-up copy is PART OF THE GEOMETRY, not an afterthought: `ff4PlanExactLoop` solves for a loop
    // that begins one body copy in (after the warm-up) and reports `copies` as the number of body copies the
    // loop body needs. The rate is then exact for both ends.
    ExactLoopPlan ff4Plan;
    double storedRate = kSnesRate;
    if (looped && sourceLoop < source.size()) {
      const std::size_t loopSource = source.size() - sourceLoop;
      ff4Plan = ff4PlanExactLoop(source.size(), sourceLoop, kExactLoopMaxCopies);
      if (ff4Plan.solved) {
        storedRate = ff4Plan.rate;
        loopRepeats = ff4Plan.copies;
      }
      // THE WARM-UP COPY IS ALWAYS BUILT WHEN THE PLAN IS SOLVED, even for `repeats == 1`, because the plan's
      // geometry assumes it: the encoded loop starts one body copy in, and the rate is exact for THAT start.
      // Skipping the copy would move both positions off the grid the rate was chosen for.
      if (ff4Plan.solved) {
        // ONE EXTRA COPY AT THE FRONT, WHICH THE LOOP DOES NOT PLAY, AND THE LOOP STARTS AFTER IT.
        //
        // The encoder carries the ADPCM predictor's two-sample history from block to block - it has to, to
        // model the hardware - so the block at the loop start is encoded with the history left by whatever
        // came BEFORE it. In the ROM's layout that is the attack: the player, wrapping from the loop's end,
        // arrives with the loop's own history instead, and the two disagree by exactly that predictor
        // error. On a two-block loop that is a buzz; on a loop repeated 60 times it is a click every 80 ms,
        // which is what "the flute is still not looping correctly" sounds like.
        //
        // A warm-up copy fixes it without touching the loop's content: the extra copy is encoded first, its
        // history is the steady state, the loop begins one copy in, and the history the player arrives with
        // at the wrap is the same steady state. The warm-up copy plays once, as part of the attack.
        extended.reserve(sourceLoop + loopSource * (loopRepeats + 1));
        extended.assign(source.begin(), source.begin() + static_cast<std::ptrdiff_t>(sourceLoop));
        for (std::size_t copy = 0; copy <= loopRepeats; ++copy) {
          extended.insert(extended.end(), source.begin() + static_cast<std::ptrdiff_t>(sourceLoop),
                          source.end());
        }
        loopStartSample = ff4Plan.solved ? ff4Plan.startSource : sourceLoop + loopSource;
        encodeData = extended.data();
        encodeCount = extended.size();
      }
    }
    const std::span<const std::int16_t> encodeSource(encodeData, encodeCount);

    std::vector<std::int16_t> resampled =
        resamplePcm(encodeSource, kSnesRate, storedRate,
                    looped ? static_cast<std::int64_t>(loopStartSample) : -1, looped);
    if (resampled.empty()) {
      result.error = "resampling produced no samples";
      return result;
    }

    std::size_t loopBlock = 0;
    double loopErrorCents = 0.0;
    if (looped) {
      // THE PLAN'S GUARANTEE, CHECKED RATHER THAN ASSUMED (the same acceptance criteria as FF5's and FF6's):
      // the loop start AND the sample end must both be whole numbers of 28-sample blocks, and the resampler's
      // own rounding must have produced exactly the length the plan promised. If any of that fails, the phase
      // guarantee is gone and the row is refused rather than shipped with a click.
      if (!ff4Plan.solved) {
        result.error = std::string("sample ") + std::to_string(instrument.id) +
                       " has no exact loop alignment within the rate band";
        return result;
      }
      const bool startOnGrid = ff4Plan.startOutput % kPsxSamplesPerBlock == 0;
      const bool endOnGrid = ff4Plan.outputSamples % kPsxSamplesPerBlock == 0;
      const bool lengthExact = resampled.size() == ff4Plan.outputSamples;
      if (!startOnGrid || !endOnGrid || !lengthExact) {
        result.error = std::string("sample ") + std::to_string(instrument.id) +
                       " was solved but the encoder's view does not match the plan (startOutput " +
                       std::to_string(ff4Plan.startOutput) + " % 28 = " +
                       std::to_string(ff4Plan.startOutput % kPsxSamplesPerBlock) + ", outputSamples " +
                       std::to_string(ff4Plan.outputSamples) + " % 28 = " +
                       std::to_string(ff4Plan.outputSamples % kPsxSamplesPerBlock) + ", resampled " +
                       std::to_string(resampled.size()) + ")";
        return result;
      }
      loopBlock = ff4Plan.startOutput / chip::spu::kSamplesPerBlock;
      // EXACT BY CONSTRUCTION, so there is no length error left to correct: the loop is a whole number of
      // source periods at an exactly expressible length. The field stays for the row's record.
      loopErrorCents = 0.0;
    }

    const AdpcmStream encoded = encodeSpuAdpcm(
        resampled, looped ? static_cast<std::int64_t>(loopBlock * chip::spu::kSamplesPerBlock) : -1);
    // THE ENCODER MUST NOT MOVE THE POINT (FF5's and FF6's rule): `encodeSpuAdpcm` rounds down to a block,
    // which is harmless only because the plan already put the start on one.
    if (looped && encoded.loopBlock != loopBlock) {
      result.error = std::string("sample ") + std::to_string(instrument.id) +
                     " encoded its loop start at block " + std::to_string(encoded.loopBlock) +
                     " instead of the plan's " + std::to_string(loopBlock);
      return result;
    }
    const std::vector<std::int16_t> roundTrip = decodeSpuAdpcm(encoded.blocks);

    Ff4BankRow row;
    row.sampleId = instrument.id;
    row.name = kFf4InstrumentNames[instrument.id];
    row.brrBytes = instrument.brrLength;
    row.sourceSamples = source.size();
    row.sourceLoopSample = sourceLoop;
    row.loopRepeats = loopRepeats;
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
    // THE INSTRUMENT'S CANONICAL GAIN RATE (docs/45 §3), carried for the interface's readout. It is measured
    // calibration data, not a song setting - see the field's comment in akako_bank.h - so the builder only
    // records it. `instrument.id` is the sample id 1..22 the table is keyed by.
    articulation.gainRate = static_cast<std::uint8_t>(ff4InstrumentGainRate(instrument.id));
    articulation.spuStart = row.spuStart;
    articulation.spuLoop =
        looped ? cursor + static_cast<std::uint32_t>(loopBlock * 16u) : row.spuStart;
    const std::array<std::uint8_t, 8> fields = ff4AdsrFields();
    articulation.adsr = adsrFromFields(fields.data());
    articulation.adsrFields = fields;
    articulation.unityKey = row.unityKey;
    // ---- THE LOOP'S LENGTH ERROR IS A PITCH ERROR, AND IT IS CORRECTED HERE -------------------------
    //
    // A PSX repeat address is a 16-byte BLOCK address, so an encoded loop is always a whole number of
    // 28-sample blocks; the nearest block to the ideal loop length can be half a block out, and for a
    // short wavetable loop that is a large fraction of the loop. A looped tone's pitch is
    // `periods / loopDuration`, so a loop that came out longer than the source played it makes the
    // tone FLAT by exactly the measured `loopLengthErrorCents` - and it does so for the sustained part,
    // which is the part you hear. Measured over the corrected loop points: FF4's flute (sample 7, a
    // two-block loop) came out -417.5 cents, its bass wavetable (9) -97.5, its guitar (2) -417.5, and
    // its trumpet (6) +80.5 - four semitones flat is not a detail.
    //
    // So the correction is applied to the ARTICULATION's tuning (which is what `pitchFor` reads) and
    // NOT to `Ff4BankRow::fineTuneCents`, which stays the instrument's own tuning byte so the tuning
    // derivation the tests pin remains the thing they were verified against. The two are reported
    // separately (`loopPitchCorrectionCents`) because they are different facts about different tables.
    row.loopPitchCorrectionCents = -static_cast<int>(std::llround(row.loopLengthErrorCents));
    // THE RATE FOLD, WHICH REPLACES MOST OF THAT CORRECTION. The exact solve stores a looped row at the rate
    // its alignment chose -- 32000 (route A, no resampling) or a rate near it -- and the SPU pitch register's
    // 0x1000 means "the recorded rate" only at 44100 Hz. A row stored at R therefore plays
    // `12*log2(R/44100)` semitones away from where its own tuning byte puts it, so the whole semitones go into
    // `unityKey` and the remainder into `fineTuneCents` -- FF6's and FF5's law, applied to FF4's row here.
    // `row.loopLengthErrorCents` is now 0 by construction, so `loopPitchCorrectionCents` is 0 too and the
    // fields stay for the row's record rather than silently disappearing.
    const RateTuningShift articulationShift = rateTuningShift(storedRate);
    articulation.unityKey = row.unityKey - articulationShift.semitones;
    articulation.fineTuneCents = row.fineTuneCents + row.loopPitchCorrectionCents + articulationShift.cents;
    articulation.loopPitchCorrectionCents = row.loopPitchCorrectionCents;
    articulation.storedRateHz = static_cast<std::uint32_t>(std::lround(storedRate));
    articulation.sourceBrrBytes = static_cast<std::uint32_t>(row.brrBytes);
    // THE CARTRIDGE LOCATION OF THOSE BYTES, for the cross-SNES SPC export (see the field's comment in
    // akako_bank.h): the ROM payload offset and the loop table's BRR byte offset. Both are facts this builder
    // read; the export copies `lengthBytes` from `offset` verbatim rather than decoding and re-encoding.
    articulation.sourceBrrOffset = static_cast<std::uint32_t>(instrument.brrAt);
    articulation.sourceBrrLoop = instrument.loopBytes;
    articulation.sourceTuningWord = instrument.tuning;
    articulation.hasSourceTuningWord = true;
    // THE SNAPSHOT'S DIRECTORY SLOT for this sample, when there is a snapshot: the PS1 -> SNES SPC export keeps
    // the supplied snapshot's bank, so the sequence's program operands must name its DIR entries (the FF4 driver
    // spelling is the DIR index itself, i.e. 0x40+k for the song window). A cartridge-only bank has no directory,
    // so the slot stays unknown and the export names the program rather than guessing.
    articulation.sourceDirSlot = dirSlotForAramAddress(instrument.aramAt);
    row.spuLoop = articulation.spuLoop;

    result.bank.samples.insert(result.bank.samples.end(), encoded.blocks.begin(),
                               encoded.blocks.end());
    result.bank.articulations.push_back(articulation);
    // The name travels WITH the articulation from here on, because this is the last scope that has both.
    result.bank.articulationNames.push_back(row.name);
    result.rows.push_back(std::move(row));
    cursor += static_cast<std::uint32_t>(encoded.blocks.size());
  }

  result.bank.spuDest = kSpuDest;
  result.bank.sampleOffsetInImage = 0;
  result.bank.sampleSize = static_cast<std::uint32_t>(result.bank.samples.size());

  // PROGRAM -> ARTICULATION, filled from the ids themselves rather than inferred from the order.
  //
  // An FF4 sequence selects its instrument by SAMPLE ID (`0xDB 0x40+k` names the k-th entry of the
  // song's sample manifest, which IS a sample id - docs/24 section 4), so that is the number the
  // caller's ProgramChange carries. The articulation list here is in ROM id order for the full bank
  // but in ARAM upload order for an SPC-restricted one, so the row a sample lands on cannot be
  // computed from the id - it is recorded here, where the build still knows both.
  result.bank.programMap.assign(kProgramMapSize, -1);
  for (std::size_t i = 0; i < result.rows.size(); ++i) {
    const int id = result.rows[i].sampleId;
    if (id >= 0 && static_cast<std::size_t>(id) < kProgramMapSize) {
      result.bank.programMap[static_cast<std::size_t>(id)] = static_cast<std::int32_t>(i);
    }
  }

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
  // subset, and one with twenty-two is the whole instrument set. The looped/one-shot split is here for
  // the same reason and answers a different question - the user reported that imported FF4 samples were
  // "not looping correctly", and this is the number that says whether the bank the import plays through
  // actually contains looped samples at all (measured over FF4's own ROM: 10 looped, 12 one-shot).
  std::size_t loopedRows = 0;
  std::size_t extendedRows = 0;
  for (const Ff4BankRow& row : built.rows) {
    if (row.looped) ++loopedRows;
    if (row.loopRepeats > 1) ++extendedRows;
  }
  char counts[256];
  std::snprintf(counts, sizeof(counts),
                "FF4 bank: %zu articulation(s) (%zu looped, %zu one-shot), %u bytes of SPU ADPCM, "
                "encoder %.2f dB",
                built.rows.size(), loopedRows, built.rows.size() - loopedRows, built.bank.sampleSize,
                built.snrDb);
  std::string summary = counts;
  // THE LOOP EXTENSION IS REPORTED, and the wording follows the CURRENT mechanism: the exact solve lengthens a
  // loop only where the 28-sample grid requires it, and the RATE is what makes the ends land on that grid --
  // so a repeated loop is not "made small enough to live with", it is made EXACT. The old sentence here
  // ("repeated so the block grid cannot detune them") described the chooser this replaced.
  if (extendedRows > 0) {
    summary += "; " + std::to_string(extendedRows) +
               " short loop(s) extended, each with its rate chosen so both ends land exactly on the PSX "
               "28-sample grid -- no loop carries a pitch correction";
  }
  if (detail != nullptr) *detail = summary;

  built.bank.sourceDriverId = "ff4";
  return std::make_shared<const AkaoBank>(std::move(built.bank));
}


// =============================================================================
// ONE CALL FOR ANY SNES DRIVER
// =============================================================================

// Defined below, beside the FF5 builder it is modelled on. Declared here so the dispatcher can name it
// without a forward reference to a definition that comes later in the file.
std::shared_ptr<const AkaoBank> buildFf6BankForImport(std::span<const std::uint8_t> rom,
                                                      std::string* detail, const char* songTitle);

std::shared_ptr<const AkaoBank> akaoSnesBankForImport(std::string_view driverId,
                                                      std::span<const std::uint8_t> rom,
                                                      std::span<const std::uint8_t> spc,
                                                      const char* songTitle,
                                                      std::string* detail) {
  // AN UNKNOWN ID IS REFUSED RATHER THAN DEFAULTED. Falling back to one of the two builders would produce a
  // bank from the WRONG GAME, which plays wrong samples and looks exactly like success -- the failure shape
  // this project keeps having to unpick. `detail` is always set on this path so a caller can say why.
  if (driverId == "ff4") return buildFf4BankForImport(rom, spc, detail);
  if (driverId == "ff5") return buildFf5BankForImport(rom, spc, detail, songTitle);
  // FF6 NEEDS THE SONG'S TITLE, and it is not an optional nicety: its program map is PER SONG (slot 33
  // holds 24 different samples across the corpus), so a bank built without knowing which song it is for
  // would map most programs to the wrong sample. The title is the song's identity in the ROM table.
  if (driverId == "ff6") return buildFf6BankForImport(rom, detail, songTitle);
  if (detail != nullptr) {
    *detail = "no SNES bank builder for driver '" + std::string(driverId) + "'";
  }
  return nullptr;
}

// =============================================================================
// THE FF5 BANK
// =============================================================================

// WHERE THE FF5 SAMPLE SECTION GOES IN SPU RAM, chosen to collide with nothing.
//
// The bank is a replacement, so the caller stops asking for the FF7 bank entirely and nothing from the FF7
// image is uploaded -- but a fixed, unremarkable address is still better than reusing one of the FF7 image's
// own locations, because a mistake in that arrangement would silently overwrite the FF7 samples rather than
// fail. $2000 leaves the region the FF5 driver reports as its ARAM base free.
namespace {
constexpr std::uint32_t kFf5BankSpuDest = 0x2000;

// WHICH LIBRARY SAMPLE A SONG'S SLOT HOLDS, looked up in the RECORDED slot table.
//
// This replaced a content search that could never succeed. The search compared a snapshot's ARAM against
// the library's ROM bytes, but a snapshot's ARAM holds the driver's LOADED copies, which are not
// byte-identical to the cartridge's BRR: measured, a 24-byte ROM search returned low-ROM padding (0x004909)
// for every program, restricting it to real library addresses found nothing, and the two sides' addresses
// are in different spaces (ARAM 0x490E against romAddress 269898). Every per-song bank was refused with
// "the snapshot's 0 loaded slot(s) match no row in the library", which is that failure's visible symptom.
//
// `tools/make_ff5_slot_map.py` records the answer where it is knowable -- it reads these snapshots and can
// say which sample each slot holds -- so this is a table lookup, and no search or arithmetic is involved.
//
// THE VALUE IS A 0-BASED POSITION into `kFf5LibrarySamples[]`, which is what `spuStartByIndex` and the
// copy loop below are keyed by. It used to be the library JSON's 1-BASED `index`, and that single
// difference is the defect this comment replaces: every slot copied the NEXT sample in the library, so an
// FF5 song with its bank replaced played complete, plausible, WRONG instruments -- which is the user's
// "samples are still defaulting to FF7 samples". Nothing here had to change for the fix; the generator did
// (`make_ff5_slot_map.py` now stores the position), and the two name lookups add one back.
[[nodiscard]] int ff5LibraryRowForSlot(int snapshotOrdinal, std::uint8_t slot) {
  namespace snes = akseq::codec::snes;
  if (snapshotOrdinal < 0 || snapshotOrdinal >= snes::kFf5SlotMapRows) return -1;
  if (slot >= 42) return -1;
  return snes::kFf5SlotMap[static_cast<std::size_t>(snapshotOrdinal)][slot];
}

// THE SNAPSHOT ORDINAL FOR A SONG, from the title the generated table carries.
//
// Verified rather than assumed: for all 67 songs the table's title appears in the filename of the snapshot
// at the same ordinal in the sorted `FF5SNES/*.spc` list, so this identity agrees with the way the slot map
// was built.
[[nodiscard]] int ff5SnapshotOrdinalForTitle(const char* title) {
  namespace snes = akseq::codec::snes;
  if (title == nullptr) return -1;
  for (std::size_t i = 0; i < snes::kFf5RomSongs.size(); ++i) {
    if (std::string(snes::kFf5RomSongs[i].title) == title) return static_cast<int>(i);
  }
  return -1;
}
}  // namespace

// ================================================================================================

std::shared_ptr<const AkaoBank> buildFf5BankForImport(std::span<const std::uint8_t> rom,
                                                      std::span<const std::uint8_t> spc,
                                                      std::string* detail, const char* songTitle) {
  namespace snes = akseq::codec::snes;
  if (rom.size() < 0x100000) {
    if (detail != nullptr) *detail = "FF5 bank: not a 1 MB+ Super Famicom image";
    return nullptr;
  }
  // THE ROM IS CHECKED BEFORE IT IS READ. Every library row is a file offset into this image, so a
  // different revision would copy the wrong bytes into SPU RAM and play them as samples -- a failure that
  // sounds like corrupt audio rather than like a rejected file.
  if (!snes::probeFf5Rom(rom).isFf5Rom) {
    if (detail != nullptr) *detail = "FF5 bank: not the FF5 ROM this library was built from";
    return nullptr;
  }

  // THE SNAPSHOT, WHEN GIVEN, RESTRICTS THE BANK TO THE SONG'S OWN SAMPLES. The identity is the CONTENT
  // rather than the slot number, because different songs place the same instrument in different slots.
  std::optional<snes::SpcFile> loadedSpc;
  // The ordinal the slot table is keyed by. When the caller gave a title, use it; otherwise the table
  // cannot be consulted and the whole-cartridge bank is the only honest answer.
  int snapshotOrdinal = ff5SnapshotOrdinalForTitle(songTitle);
  std::vector<std::uint8_t> wanted;
  std::size_t songSlots = 0;
  // WITH NO SNAPSHOT, SYNTHESISE ONE FROM THE ROM.
  //
  // MEASURED DEFECT THIS FIXES, and it is the one the user reported as "the sample replacements aren't
  // importing FF5's samples". The banks otherwise built fine -- 40 articulations, all of them the
  // cartridge's own BRR -- and then EVERY program resolved to -1:
  //
  //     program 32 -> articulation -1   <-- NOT SERVED
  //     program 35 -> articulation -1   <-- NOT SERVED
  //     0 program(s) mapped of 256
  //
  // because the PROGRAM MAP is built inside this `if (!spc.empty())` branch, from the sample directory the
  // snapshot carries at `$1B00`. With an empty `spc` that whole block was skipped, so the bank held 40
  // samples that nothing could reach: the instruments fell back, and the song played through the FF7 bank's
  // default while the transport still reported the FF5 bank as loaded -- a success that was not one.
  //
  // The ROM path legitimately has no `.spc` (the user's instruction is that snapshots are Mesen fixtures, not
  // app inputs), and the ROM carries everything needed: the synthesized image is exactly what the import
  // decodes from. So when the caller gives no snapshot and the title names a known ROM song, the image is
  // built here and the map is populated from it.
  std::vector<std::uint8_t> spcForMap(spc.begin(), spc.end());
  if (spcForMap.empty() && !rom.empty() && snapshotOrdinal >= 0 &&
      static_cast<std::size_t>(snapshotOrdinal) < snes::kFf5RomSongs.size()) {
    auto synthesised =
        snes::buildFf5SpcFromRom(rom, snes::kFf5RomSongs[static_cast<std::size_t>(snapshotOrdinal)]);
    if (synthesised.ok()) spcForMap = std::move(*synthesised);
  }
  if (!spcForMap.empty()) {
    auto loaded = snes::loadSpc(spcForMap);
    if (!loaded.ok()) {
      if (detail != nullptr) *detail = "FF5 bank: the snapshot could not be read";
      return nullptr;
    }
    loadedSpc = loaded.value;
    // THE SLOT'S IDENTITY COMES FROM THE RECORDED TABLE, NOT FROM A LENGTH.
    //
    // A zero-length gate used to sit here and it could never pass: `res.lengthBytes` is 0 for these slots
    // (the same measurement that broke the modal's name join). The gate also guarded the wrong thing --
    // `slotLoaded` already says the directory entry names a real sample, which is all this loop needs, and
    // `lengthBytes` is the END-walk's result rather than a precondition for identification.
    for (std::uint16_t slot = 0; slot < 42; ++slot) {
      const snes::Ff5ProgramSample res =
          snes::ff5ResolveProgram(*loadedSpc, static_cast<std::uint8_t>(slot));
      if (!res.slotLoaded) continue;
      ++songSlots;
      const int row = ff5LibraryRowForSlot(snapshotOrdinal, static_cast<std::uint8_t>(slot));
      if (row >= 0) wanted.push_back(static_cast<std::uint8_t>(row));
    }
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    // AN EMPTY SUBSET IS A REFUSAL, NOT AN EMPTY BANK: a bank with no articulations plays silence and looks
    // like a successful replacement, so saying so is better than shipping a silent bank.
    if (wanted.empty()) {
      if (detail != nullptr) {
        *detail = "FF5 bank: the snapshot's " + std::to_string(songSlots) +
                  " loaded slot(s) match no row in the library, so no bank was built";
      }
      return nullptr;
    }
  }

  AkaoBank bank;
  bank.spuDest = kFf5BankSpuDest;

  std::uint32_t cursor = bank.spuDest;
  std::size_t looped = 0;
  std::size_t resampledCount = 0;
  std::map<std::uint8_t, std::uint32_t> spuStartByIndex;

// THE TUNING TABLE THIS SONG LOADED, keyed by LIBRARY INDEX so the articulation loop below can reach it.
//
// THE TUNING IS A PER-SONG, PER-SLOT PROPERTY -- it lives in the driver's own table at ARAM `$1A00`, which
// the game fills when it starts the song -- while an articulation here is one per UNIQUE SAMPLE. So the
// mapping is: library index -> the first slot of THIS song that holds it -> that slot's tuning word. Doing it
// in the other direction (one tuning per library row, stored in the generated library) would be the same
// frame-of-reference mistake the loop offsets had, where a content-keyed table was asked a per-song question.
// THE DEFAULT FOR A ROW THIS SONG CARRIES NO TUNING WORD FOR IS UNITY 69, NOT 72.
//
// 69 is what the table's OWN LAW gives a word of `$FFFF` (scale 1.0 -> 12*log2(1) = 0 -> unityKey 69), and the
// driver writes exactly that word for a slot the song does not tune, so 69 is "the sample at its recorded rate"
// in this key space. The old default of 72 was 3 semitones sharp, and docs/44 section 9.2 already says so
// ("the table's own law reads $FFFF as unity key 69 and the default would be three semitones sharp"). It was
// unreachable while `wanted` was a filter -- no song names a slot whose word is the sentinel (0 of 68) -- and
// it becomes reachable the moment the whole library is built, because rows this song does not load have no word
// at all. Changing the DEFAULT cannot move a row the song does load: those are all set from their own slot.
std::vector<int> tuningUnityKey(static_cast<std::size_t>(snes::kFf5LibrarySampleCount), 69);
std::vector<int> tuningFineCents(static_cast<std::size_t>(snes::kFf5LibrarySampleCount), 0);
std::vector<std::uint16_t> tuningWords(static_cast<std::size_t>(snes::kFf5LibrarySampleCount), 0);
std::vector<bool> tuningApplied(static_cast<std::size_t>(snes::kFf5LibrarySampleCount), false);
std::size_t tuningSlotsUsed = 0;
if (loadedSpc.has_value() && snapshotOrdinal >= 0 && snapshotOrdinal < snes::kFf5SlotMapRows) {
  const std::vector<snes::Ff5InstrumentSlot> slots = snes::ff5InstrumentSlots(*loadedSpc);
  for (std::size_t slot = 0; slot < slots.size() && slot < 42u; ++slot) {
    const int libIndex = snes::kFf5SlotMap[static_cast<std::size_t>(snapshotOrdinal)][slot];
    if (libIndex < 0 || libIndex >= static_cast<int>(snes::kFf5LibrarySampleCount)) continue;
    if (tuningApplied[static_cast<std::size_t>(libIndex)]) continue;  // first slot that holds it wins
    if (slots[slot].tuningIsSentinel) continue;
    int unity = 72;
    int fine = 0;
    akaoSnesTuningFromWord(slots[slot].tuning, unity, fine);
    tuningUnityKey[static_cast<std::size_t>(libIndex)] = unity;
    tuningFineCents[static_cast<std::size_t>(libIndex)] = fine;
    tuningWords[static_cast<std::size_t>(libIndex)] = slots[slot].tuning;
    tuningApplied[static_cast<std::size_t>(libIndex)] = true;
    ++tuningSlotsUsed;
  }
}

// ---- THE ENVELOPE, WHICH WAS FF4'S NEUTRAL ONE FOR EVERY FF5 ARTICULATION --------------------------
//
// THE REPORTED DEFECT, in the user's words: "The ADSR is not being assigned." It was true: every FF5
// articulation was given `ff4AdsrFields()` -- FF4's instant-attack/hold-for-ever default -- and the
// instrument's OWN envelope was never read, so every FF5 instrument played with the same envelope regardless
// of what the cartridge does.
//
// WHERE THE DRIVER'S ENVELOPE LIVES. `$1A80` is EIGHT IDENTICAL `$FF/$E0` entries in every one of the 68
// fixtures (a uniform default); the table that varies is `$1AC0`, ten entries for the song's ten sample slots
// 32..41, and `Ff5Song::instruments.slotAdsr` is the decoder's own read of it. docs/44's header comment on
// that table records the measurement that ties it to the hardware: "slot 1 is $FF/$E1 where the live SRCN
// 32-34 voices are $FF/$E1, slot 2 is $FF/$EC where SRCN 36 is $FF/$EC".
//
// THE CONVERSION IS THE CONVERTER'S OWN, not a second one. `$EA`'s handler in `akao_snes_v3_convert.cpp`
// already turns a slot's ADSR1/ADSR2 into FF7 fields through `kFf5AttackRateToFf7`,
// `kFf5DecayRateToFf7` and `kFf5SustainRateToFf7` (docs/46 section 5's measured tables: SNES AR 15 is
// fastest and PS1 AR 0 is, so a verbatim nibble copy INVERTS the envelope). The same three tables are used
// here, with the same nibble extraction, so a bank articulation and a sequence's own `$EA` envelope cannot
// disagree about the same instrument.
//
// THE MODES AND THE RELEASE STAY FF4's, and that is deliberate: FF5's release is the S-DSP KOFF quick cut,
// not an ADSR field, which is the same finding that produced `ff4AdsrFields`' release 0x04 (4.7 ms) and the
// "hold" sustain mode. Only the four fields the S-DSP's ADSR1/ADSR2 actually carry are taken from the song.
std::vector<std::array<std::uint8_t, 2>> adsrByRow(
    static_cast<std::size_t>(snes::kFf5LibrarySampleCount), {0u, 0u});
std::size_t adsrSlotsUsed = 0;
if (loadedSpc.has_value() && snapshotOrdinal >= 0 && snapshotOrdinal < snes::kFf5SlotMapRows &&
    !spcForMap.empty()) {
  const auto decoded = snes::decodeFf5SpcSong(spcForMap);
  if (decoded.ok()) {
    const auto& slotAdsr = decoded.value.instruments.slotAdsr;
    for (std::uint16_t slot = 32; slot <= 41; ++slot) {
      const std::size_t entry = static_cast<std::size_t>(slot - 32);
      if (entry >= slotAdsr.size()) break;
      if (slotAdsr[entry][0] == 0 && slotAdsr[entry][1] == 0) continue;  // an unloaded slot, not an envelope
      if (slot >= snes::kFf5SlotMap[0].size()) break;
      const int libIndex = snes::kFf5SlotMap[static_cast<std::size_t>(snapshotOrdinal)][slot];
      if (libIndex < 0 || libIndex >= static_cast<int>(snes::kFf5LibrarySampleCount)) continue;
      auto& target = adsrByRow[static_cast<std::size_t>(libIndex)];
      if (target[0] != 0 || target[1] != 0) continue;  // the first slot holding the sample wins, as for tuning
      target = slotAdsr[entry];
      ++adsrSlotsUsed;
    }
  }
}
// ---- docs/46 SECTION 5, FIELD BY FIELD, WITH THE MODE EACH TABLE RECOMMENDS -------------------------
//
// The user corrected the conversion itself: "FF5 and FF6 should not be using FF4 ADSR. FF4's ADSR was used as
// a form of declicking and marcatoing since it faded before a note ended, but it relied on GAIN envelope. FF5
// and FF6 are straight sample ADSR." Every field below therefore comes from docs/46's own table for the S-DSP
// nibble it converts, INCLUDING the mode:
//
//   attack   docs/46 5.1, the row's "Recommended Mode" -- the EXPONENTIAL column
//            (`kFf5AttackRateToFf7Exp`) with `kFf5AttackModeExponential`, except AR 15 which the same table
//            recommends as Linear (Instant) at rate 0. The plain linear table is a different column for a
//            different mode and must not be paired with this one.
//   decay    docs/46 5.3 (`kFf5DecayRateToFf7`). The PS1 decay is exponential in hardware, so there is no mode
//            byte for it; the table's values are measured for that mode.
//   sustain  docs/46 5.2 for the LEVEL, exactly (SL*2)+1, and 5.4 for the RATE (`kFf5SustainRateToFf7`), whose
//            PS1 column is measured for an exponential DECREASE -- so the mode is 0x06, except SR 0, which the
//            table calls "(Hold)" and which is the S-DSP holding for ever: `kFf5SustainModeHold`.
//   release  docs/46 5.5: the SNES has no configurable release, KOFF is hardwired, so the PS1 equivalent of
//            Standard KOFF is RR 6 with an exponential release mode -- 7.94 ms measured against 8.00 ms, 0.8
//            per cent. FF4's 0x04 belongs to FF4's GAIN envelope and is not used here.
const auto ff5EnvelopeFor = [](std::uint8_t adsr1, std::uint8_t adsr2) {
  return akaoSnesEnvelopeFor(adsr1, adsr2);
};

// THE FALLBACK FOR A ROW THIS SONG DOES NOT LOAD IS THE DRIVER'S OWN DEFAULT, CONVERTED -- NOT FF4's.
// `$1A80` is eight identical `$FF/$E0` entries in all 68 fixtures, an FF5 value, so it goes through
// `ff5EnvelopeFor` like every other envelope; using `ff4AdsrFields()` here would put an FF4 GAIN-declick
// envelope on rows that are simply not loaded. (The user: "FF5 and FF6 should not be using FF4 ADSR.")
const std::array<std::uint8_t, 8> ff5DefaultEnvelope =
    ff5EnvelopeFor(snes::kFf5DefaultAdsr1, snes::kFf5DefaultAdsr2);

  // THE BANK IS THE WHOLE GAME'S LIBRARY, WITH THIS SONG'S OWN ROWS FIRST.
  //
  // The user's requirement, verbatim: "ROM import must bring the ENTIRE GAME's sample library, not only the
  // opened song's." Until this, `wanted` (the rows this song's directory loads) was a FILTER, so an FF5 song
  // imported with 9-15 articulations and 34,128-78,864 bytes against a 40-row, 236,336-byte library -- measured
  // by the Lead over all 67 songs, and by the ARAM pane's own `bank in use` line. Two consequences, both
  // measured elsewhere: the mapping modal could only ever offer the song's own slots, and a sequence that named
  // any other slot resolved to nothing.
  //
  // THE ORDER IS THE SONG'S ROWS FIRST, ASCENDING, THEN THE REST ASCENDING, and it is not cosmetic:
  // `MainWindow::ff5BankWithNames` joins names to articulations POSITIONALLY ("the k-th articulation is the
  // k-th wanted position"), and the modal names the first `positions.size()` entries. Putting the song's rows
  // first keeps that join exact for every song while the rest of the library rides behind them, unnamed.
  //
  // EVERY LIBRARY ROW IS BUILT unless one of the gates below rejects it, and each gate COUNTS what it rejects so
  // the report can name the exclusions rather than leaving a short bank unexplained.
  std::vector<std::uint8_t> order = wanted;  // already ascending and deduped
  for (std::size_t i = 0; i < snes::kFf5LibrarySampleCount; ++i) {
    const std::uint8_t row = static_cast<std::uint8_t>(i);
    if (std::find(order.begin(), order.end(), row) == order.end()) order.push_back(row);
  }
  std::size_t excludedNoData = 0;
  std::size_t excludedOutOfRange = 0;
  std::size_t excludedNotWholeBlocks = 0;
  std::size_t excludedTooShort = 0;
  std::size_t excludedNoResample = 0;
  std::size_t excludedNoBlocks = 0;
  // HOW THE LOOPED ROWS REACHED THE PSX 28-SAMPLE GRID, in the bank's own summary rather than only in a doc.
  // FF6's builder reports the same three numbers for the same reason: a solve that cannot say how it
  // succeeded is indistinguishable from one that silently fell back. There is no third case: a row that
  // cannot be aligned refuses the whole bank.
  std::size_t loopAlignedSourceRate = 0;
  std::size_t loopAlignedRateMoved = 0;
  std::size_t loopCopiesAppended = 0;

  for (const std::uint8_t rowByte : order) {
    const std::size_t i = rowByte;
    const snes::Ff5LibrarySample& s = snes::kFf5LibrarySamples[i];
    if (s.romAddress == 0 || s.lengthBytes == 0) {
      ++excludedNoData;
      continue;
    }
    if (s.romAddress + s.lengthBytes > rom.size()) {
      ++excludedOutOfRange;
      continue;
    }
    if (s.lengthBytes % 9 != 0) {
      ++excludedNotWholeBlocks;
      continue;
    }

    // ---- THE RESIDENT KIT IS DECODED AS THE DRIVER UPLOADS IT (2026-11-09) ---------------------------
    //
    // The driver prepends a silent 9-byte block (header `$02`) to every record it uploads -- the "+9"
    // documented below -- and the resident kit (rows every snapshot loads) loops from that block: DIR
    // `loop == start`, repeat bit on the record's END block. The library records those rows as `hasLoop 0`,
    // offset 0, so the ROM route built SFX1-3 as three-block ONE-SHOTS: The Battle's intro clicked on the ROM
    // route while the `.spc` route (whose slot bank reads the snapshot's real four-block, looping sample)
    // sustained -- the user's "previewing the ROM version, SFX3 goes back to not looping". Rebuilding the
    // uploaded form here makes the two routes decode identical bytes (byte-equal to `107 The Battle.spc`'s
    // ARAM $4848..$486B).
    const std::uint8_t lastRecordHeader = rom[s.romAddress + s.lengthBytes - 9u];
    const bool residentRow = s.usedBySongs >= 67u;
    const bool residentLoopsFromStart = residentRow && s.hasLoop == 0 && s.loopOffset == 0 &&
                                        (lastRecordHeader & 2u) != 0u;
    // EVERY RESIDENT ROW IS DECODED FROM ITS UPLOADED FORM (silent block + record), which is byte-equal to
    // the snapshot's DIR payload -- the loop offsets then agree with the snapshot's own directory, and the
    // streamed-noise hash below can match the pinned payload.
    std::vector<std::uint8_t> uploaded;
    if (residentRow) uploaded.assign({0x02u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u});
    uploaded.insert(uploaded.end(), rom.begin() + static_cast<std::ptrdiff_t>(s.romAddress),
                    rom.begin() + static_cast<std::ptrdiff_t>(s.romAddress + s.lengthBytes));
    const BrrStream brr = decodeBrr(uploaded);
    if (brr.pcm.size() < 32u) {
      ++excludedTooShort;
      continue;
    }

    const std::span<const std::int16_t> source(brr.pcm);
    // WHETHER IT LOOPS STAYS THE LIBRARY'S ANSWER, AND THAT WAS CHECKED RATHER THAN ASSUMED.
    //
    // Reading it from THIS song's directory instead looks more correct -- a directory entry that names a loop
    // address is the song saying "this loops, here" -- and it was tried. It is wrong on this path, and the
    // measurement that says so is `scratch/ff5/tempo/probe_loop_conflict.cpp`. For the four slots the
    // per-song answer would have changed (34, 35, 37, 38) the directory's loop offset equals the sample's
    // length EXACTLY -- 1125/1125, 4500/4500, 2700/2700, 3033/3033 -- which is the driver's convention for a
    // ONE-SHOT: point the loop at the end. The library's `hasLoop == 0` for those rows is therefore right, and
    // a per-song `isLooped` would have turned four one-shots into whole-sample loops.
    const bool isLooped = (s.hasLoop != 0) || residentLoopsFromStart;
    std::size_t sourceLoop = source.size();
    if (residentLoopsFromStart) {
      sourceLoop = 0;  // the whole uploaded sample, silent block included, is the loop
    } else if (isLooped) {
      // ---- DEFECT 2 IS CLOSED: THE PER-SONG LOOP THEORY IS NOT NEEDED, AND HERE IS THE EVIDENCE -------
      //
      // The objective states it as fact -- "the loop offset is a per-song, per-slot property held in that
      // song's own sample directory, while both the FF5 library and FF4's ROM table store one value per unique
      // sample, so the builder must read the loop from the song being imported." The first half is true; the
      // CONCLUSION IS NOT, and it was tested rather than argued.
      //
      // MEASURED against this song's own directory, every mapped slot, library row beside per-song directory
      // (`scratch/ff5/tempo/probe_loop_conflict.cpp`):
      //
      //     slot  3 : library 18    directory 27      slot 36 : library 2259  directory 2268
      //     slot 32 : library 2286  directory 2295    slot 39 : library 1260  directory 1269
      //     slot 33 : library 2340  directory 2349    slot 40 : library 1089  directory 1098
      //     slot 41 : library 1521  directory 1530    slot 34, 35, 37, 38 : the one-shot convention
      //
      // EVERY NON-ONE-SHOT ROW IS THE LIBRARY'S VALUE PLUS EXACTLY 9 -- one BRR block, the delimiter that the
      // ROM route's synthesised image does not contain because its ARAM sample area is zeroed. Correct for that
      // and the two agree in every single row. The four remaining rows are `loop address == sample length`,
      // which is how this driver says ONE-SHOT; the library records `hasLoop == 0` for exactly those.
      //
      // So there is no per-song variation to read: the disagreement was the frame of reference, twice over.
      // 5a72c47 fixed the first (the library measured from the directory entry instead of from `data_start`);
      // the second is the synthesised image's missing delimiter, and it cannot be fixed by reading the
      // directory, because the byte that would be read is zero.
      //
      // WHAT WOULD REOPEN IT: a song whose directory disagrees with the library by anything OTHER than 9 or the
      // one-shot equality. None has been found in 67 songs, and the comparison is cheap to re-run.
      //
      // THE LIBRARY'S OFFSET, WHICH IS ALREADY MEASURED FROM THE SAMPLE'S FIRST BYTE (5a72c47). Reading it
      // from the song's own directory instead was tried and is WRONG HERE, for a reason worth keeping: the
      // ROM route synthesises an image whose ARAM SAMPLE AREA IS ENTIRELY ZERO, so the delimiter block the
      // per-song reading has to detect is never there, every offset came out exactly 9 too large, and the
      // builder's `loopBlock >= blocks` guard then reset them to 0. The library was generated from REAL
      // snapshots, where the delimiter is visible, so it is the side that can answer this.
      std::size_t loopBlock = (s.loopOffset + (residentRow ? 9u : 0u)) / 9u;
      const std::size_t blocks = source.size() / 16u;
      if (loopBlock >= blocks) loopBlock = 0;
      sourceLoop = loopBlock * 16u;
    }

    std::size_t loopStartSample = sourceLoop;
    std::vector<std::int16_t> extended;
    const std::int16_t* encodeData = source.data();
    std::size_t encodeCount = source.size();
    ExactLoopPlan loopPlan;
    // THE LOOP IS SOLVED EXACTLY, THE WAY FF6'S BUILDER SOLVES IT -- FF6's code is the reference and is not
    // modified; this is FF5's own use of the same solver. The full derivation is in FF6's builder below; the
    // short version is that the PSX repeat address is a 16-byte block and the encoder stores 28 samples per
    // block, so the loop start AND the sample end both have to land on a 28-sample grid, and the loop has to
    // hold a whole number of source periods or the tone is detuned at the wrap. `planExactLoop` reaches that
    // grid by one of two routes -- A keeps 32000 (no resampling, no pitch error at all), B picks
    // `R = 896000 / gcd(start, total)` -- and appends whole copies of the loop body when it needs them.
    //
    // WHAT THIS REPLACES. FF5 used `chooseLoopRepeats` + `chooseLoopStartBlock`: a seam search that picked the
    // start whose WRAP STEP was smallest within a tuning budget, and then paid for the misaligned length with
    // a cents correction. That correction is now unnecessary by construction -- see the articulation's tuning
    // below.
    if (isLooped && sourceLoop < source.size()) {
      const std::size_t body = source.size() - sourceLoop;
      // FF5's planner, not the shared one: it searches DIVISORS of the gcd (see `ff5PlanExactLoop`, where the
      // eleven rows the shorter search cannot place are named). The shared solver and FF6's builder are
      // untouched.
      loopPlan = ff5PlanExactLoop(source.size(), sourceLoop, kExactLoopMaxCopies);
      if (!loopPlan.solved) {
        // FAIL LOUDLY, exactly as FF6 does: shipping the row with the loop where it happens to land is the
        // defect being removed, and a click is not visible in any statistic this bank prints.
        if (detail != nullptr) {
          *detail = "FF5 bank: library row " + std::to_string(i + 1) + " (total " +
                    std::to_string(source.size()) + " samples, loop " + std::to_string(sourceLoop) +
                    ", body " + std::to_string(body) + ") has NO exact loop alignment within the rate band " +
                    std::to_string(static_cast<int>(kExactLoopRateMin)) + "-" +
                    std::to_string(static_cast<int>(kExactLoopRateMax)) + " Hz and " +
                    std::to_string(kExactLoopMaxCopies) +
                    " appended copies, so the bank is refused rather than shipped with a click";
        }
        return nullptr;
      }
      if (loopPlan.sourceRate) {
        ++loopAlignedSourceRate;
      } else {
        ++loopAlignedRateMoved;
      }
      loopCopiesAppended += loopPlan.copies;
      // THE WHOLE SOURCE, then `copies` whole bodies appended AT THE END. `startSource` indexes THIS array, so
      // it must be built exactly as the plan assumed; FF6's comment records a subagent that resampled from the
      // start onward instead and lost the attack.
      extended.reserve(source.size() + loopPlan.copies * body);
      extended.assign(source.begin(), source.end());
      for (std::size_t copy = 0; copy < loopPlan.copies; ++copy) {
        extended.insert(extended.end(), source.begin() + static_cast<std::ptrdiff_t>(sourceLoop),
                        source.end());
      }
      loopStartSample = loopPlan.startSource;
      encodeData = extended.data();
      encodeCount = extended.size();
    }
    const std::span<const std::int16_t> encodeSource(encodeData, encodeCount);

    ++resampledCount;  // one per sample that reaches the encoder; reported, never assumed
    // A ONE-SHOT IS NOT RATE-CONVERTED (FF6's rule, and the arithmetic is the same here): nothing about a
    // one-shot has to land on the loop grid, so resampling it buys nothing and costs the rate offset.
    const double storedRate = isLooped ? loopPlan.rate : kSnesRate;
    std::vector<std::int16_t> resampled;
    if (isLooped) {
      resampled = resamplePcm(encodeSource, kSnesRate, storedRate,
                              static_cast<std::int64_t>(loopStartSample), true);
    } else {
      resampled.assign(encodeSource.begin(), encodeSource.end());
      // The same whole-block pad `resamplePcm` applies, with the encoder's own zero tail: a one-shot's
      // padding is silence at the END and no loop runs through it.
      resampled.resize(((resampled.size() + chip::spu::kSamplesPerBlock - 1) / chip::spu::kSamplesPerBlock) *
                           chip::spu::kSamplesPerBlock,
                       0);
    }
    if (resampled.empty()) {
      ++excludedNoResample;
      continue;
    }

    std::size_t loopBlock = 0;
    if (isLooped) {
      // THE PLAN'S GUARANTEE, CHECKED RATHER THAN ASSUMED -- FF6's acceptance criteria, and they can fail: the
      // resampler's own rounding and the encoder's block rounding are the two places exactness is lost.
      const bool startOnGrid = loopPlan.startOutput % kPsxSamplesPerBlock == 0;
      const bool endOnGrid = loopPlan.outputSamples % kPsxSamplesPerBlock == 0;
      const bool lengthExact = resampled.size() == loopPlan.outputSamples;
      if (!startOnGrid || !endOnGrid || !lengthExact) {
        if (detail != nullptr) {
          *detail = "FF5 bank: library row " + std::to_string(i + 1) +
                    " was solved but the encoder's view does not match the plan (startOutput " +
                    std::to_string(loopPlan.startOutput) + " % 28 = " +
                    std::to_string(loopPlan.startOutput % kPsxSamplesPerBlock) + ", outputSamples " +
                    std::to_string(loopPlan.outputSamples) + " % 28 = " +
                    std::to_string(loopPlan.outputSamples % kPsxSamplesPerBlock) + ", resampled " +
                    std::to_string(resampled.size()) +
                    "), so the phase guarantee is gone and the bank is refused";
        }
        return nullptr;
      }
      loopBlock = loopPlan.startOutput / chip::spu::kSamplesPerBlock;
    }

    const AdpcmStream encoded = encodeSpuAdpcm(
        resampled, isLooped ? static_cast<std::int64_t>(loopBlock * chip::spu::kSamplesPerBlock) : -1);
    if (encoded.blocks.empty()) {
      ++excludedNoBlocks;
      continue;
    }
    // THE ENCODER MUST NOT MOVE THE POINT. `encodeSpuAdpcm` ROUNDS DOWN to a block, which is harmless only
    // because the plan already put the start on one; if it ever rounds, the articulation's spuLoop and the
    // data's Loop-Start flag would disagree and the voice would repeat at the wrong address.
    if (isLooped && encoded.loopBlock != loopBlock) {
      if (detail != nullptr) {
        *detail = "FF5 bank: library row " + std::to_string(i + 1) + " encoded its loop start at block " +
                  std::to_string(encoded.loopBlock) + " instead of the plan's " +
                  std::to_string(loopBlock) + " -- the encoder moved the loop point, so the bank is refused";
      }
      return nullptr;
    }


    const std::uint32_t artStart = cursor;
    const std::uint32_t artLoop = isLooped ? cursor + static_cast<std::uint32_t>(loopBlock * 16u) : cursor;

    spuStartByIndex[static_cast<std::uint8_t>(i)] = artStart;

    AkaoArticulation art;
    art.spuStart = artStart;
    art.spuLoop = artLoop;
    // THE SAMPLE'S OWN ENVELOPE WHEN THIS SONG CARRIES ONE, FF4's neutral default when it does not (a row the
    // song does not load has no slot, and so no envelope, to read). `ff5EnvelopeFor` is above; ITS comment
    // carries the source (`$1AC0` via the decoder's `slotAdsr`) and why the conversion is the converter's own.
    const std::array<std::uint8_t, 2>& rowAdsr = adsrByRow[static_cast<std::size_t>(i)];
    const std::array<std::uint8_t, 8> neutralEnvelope =
        (rowAdsr[0] != 0 || rowAdsr[1] != 0) ? ff5EnvelopeFor(rowAdsr[0], rowAdsr[1]) : ff5DefaultEnvelope;
    art.adsrFields = neutralEnvelope;
    art.adsr = adsrFromFields(neutralEnvelope.data());
    // THE RATE OFFSET, NOT A LOOP CORRECTION -- and that difference is the whole point of the exact solve.
    //
    // FF5 used to pay for a misaligned loop with a cents correction here: a looped tone's pitch is
    // `register / loop duration`, so a body that came out longer than the cartridge's played flat and
    // `fineTuneCents` had to cancel it -- up to 57 cents uncapped and 22 under the shared budget. Under
    // `planExactLoop` the loop IS a whole number of source periods at an exactly expressible length, so that
    // quantity is 0 BY CONSTRUCTION and there is nothing left to correct.
    //
    // WHAT DOES NEED CORRECTING IS THE RATE, and this follows FF6's builder (its comment carries the
    // derivation): the SPU pitch register's 0x1000 means "plays at its recorded rate" only for a sample
    // stored at 44100 Hz, and a solved row is stored at the rate its alignment chose -- 32000 on route A,
    // 28000 or 56000 on route B. A row stored at R sounds `12*log2(R/44100)` semitones away from where its
    // tuning word puts it, so the whole semitones are folded into `unityKey` and the remainder into
    // `fineTuneCents`. That is what makes the EXPORTED record sound right on hardware, not only here.
    const RateTuningShift rateShift = rateTuningShift(storedRate);
    art.unityKey = tuningUnityKey[static_cast<std::size_t>(i)] - rateShift.semitones;
    art.fineTuneCents = tuningFineCents[static_cast<std::size_t>(i)] + rateShift.cents;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(storedRate));
    art.sourceBrrBytes = snes::kFf5LibrarySamples[i].lengthBytes;
    // THE CARTRIDGE LOCATION OF THOSE BYTES (see `AkaoArticulation::sourceBrrOffset`): the library row's own
    // ROM address and BRR loop offset. `romAddress == 0` means the sample exists only in ARAM, so the
    // articulation keeps offset 0 and the cross-SNES export names the row instead of copying from offset 0.
    art.sourceBrrOffset = snes::kFf5LibrarySamples[i].romAddress;
    art.sourceBrrLoop = snes::kFf5LibrarySamples[i].loopOffset;
    art.sourceTuningWord = tuningWords[static_cast<std::size_t>(i)];
    art.hasSourceTuningWord = tuningApplied[static_cast<std::size_t>(i)];
    if (rowAdsr[0] != 0 || rowAdsr[1] != 0) {
      art.sourceAdsr1 = rowAdsr[0];
      art.sourceAdsr2 = rowAdsr[1];
      art.hasSourceAdsr = true;
    }
    if (isLooped) {
      ++looped;
    }
    bank.articulations.push_back(art);
    bank.articulationNames.emplace_back();

    bank.samples.insert(bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
    cursor += static_cast<std::uint32_t>(encoded.blocks.size());

    // THE FF5 ROM ROUTE PLAYS THE CARTRIDGE'S OWN 45-BYTE SEED DIRECTLY (2026-11-09, docs/172). The 64-frame
    // `wave/noise2.wav` animation that used to be attached here replaced the bright cartridge seed (centroid
    // ~5.5 kHz) with 1 ms cuts of a dark reference recording (centroid 415 Hz, 97.1% < 0.9 kHz), which is why
    // the ROM pass sounded dark and garbled even after the `.spc` slot bank dropped the animation.
  }

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  if (bank.samples.empty()) {
    if (detail != nullptr) *detail = "FF5 bank: the library produced no whole-block sample to copy";
    return nullptr;
  }

  // PROGRAM -> ARTICULATION. An FF5 program IS its sample slot, so the mapping runs through the library by
  // content. A program the bank cannot serve keeps -1 and falls back to the player's own rule rather than
  // being given a wrong index.
  //
  // 128 ENTRIES, NOT 256, and the number is the FF7 DRIVER'S OWN TABLE SIZE rather than a round number.
  // The sequence's ProgramChange operand is ONE BYTE, so no program above 127 exists to map -- and
  // `replaceBankInImage` writes one articulation RECORD per program into the host image's table, which is
  // 128 records long (`kMaxRecordsInTable`). At 256 this bank could not be exported at all: measured,
  // "replaceBankInImage: 256 records do not fit the host's 128-record table", which is what stopped the
  // FF5 PSF export while the FF4 bank (128 entries, kProgramMapSize) exported 128 records and 113456
  // sample bytes. The FF4 builder has used 128 all along; this one differed for no reason.
  bank.programMap.assign(kProgramMapSize, -1);
  if (loadedSpc.has_value()) {
    // THE DRIVER'S PER-SLOT TUNING, so a slot can be given ITS OWN pitch rather than the library row's.
    //
    // ---- WHY THIS EXISTS, AND WHY THE COPIES GO AT THE END ------------------------------------------
    //
    // `tuningUnityKey` above is keyed by LIBRARY ROW and takes the first slot that holds the sample, because
    // an articulation is one per unique sample. But the tuning is the SONG's per-slot property: over the 68
    // snapshots `probe_tuning_scope.py` finds 6 songs where two slots hold the same sample at different
    // tunings, and one of them is material -- 128 "The Day Will Come" holds sample $6E6D at slot 35
    // ($A0FC = -0.23 semitones) and at slot 38 ($B0E0 = -2.26). Whichever slot wins, the other program is two
    // semitones out. MEASURED for the reference song, where the table is already right: all eight tracks of
    // "The Battle" match the cartridge's own pitch registers within a few cents, so this changes nothing there
    // and fixes the songs where the two slots disagree.
    //
    // THE COPY IS APPENDED, NOT INSERTED. `MainWindow::ff5BankWithNames` (ui/shell.cpp) joins the instrument
    // names to articulations POSITIONALLY -- "the k-th articulation is the k-th wanted position" -- and it
    // names only the first `positions.size()` entries. Appending keeps that join exact and leaves the copies
    // unnamed, which is the only ordering that does not hand some song's instruments their neighbour's name.
    const std::vector<snes::Ff5InstrumentSlot> slotTuning = snes::ff5InstrumentSlots(*loadedSpc);
    for (std::uint16_t slot = 0; slot < 42; ++slot) {
      const snes::Ff5ProgramSample res =
          snes::ff5ResolveProgram(*loadedSpc, static_cast<std::uint8_t>(slot));
      if (!res.slotLoaded) continue;
      const int row = ff5LibraryRowForSlot(snapshotOrdinal, static_cast<std::uint8_t>(slot));
      if (row < 0) continue;
      const auto it = spuStartByIndex.find(static_cast<std::uint8_t>(row));
      if (it == spuStartByIndex.end()) continue;
      for (std::size_t a = 0; a < bank.articulations.size(); ++a) {
        if (bank.articulations[a].spuStart != it->second) continue;
        std::size_t chosen = a;
        if (slot < slotTuning.size() && !slotTuning[slot].tuningIsSentinel &&
            static_cast<std::size_t>(row) < tuningFineCents.size()) {
          int unity = 72;
          int fine = 0;
          akaoSnesTuningFromWord(slotTuning[slot].tuning, unity, fine);
          // THE STORED-RATE FOLD IS PART OF THE ARTICULATION, so a copy carries it too. The exact-loop build
          // stores the row at whatever rate its loop alignment chose (not 44100), and `storedRateHz` is the
          // articulation's own record of it, so the copy can re-derive the same fold the row's articulation
          // applied. WITHOUT THIS the copy would be `12*log2(R/44100)` semitones off the cartridge -- MEASURED
          // before the fix: the tuning check reported a worst deviation of 801 cents (about the 28000 Hz
          // fold) on the nine slots that carry a tuning word.
          const RateTuningShift copyShift =
              rateTuningShift(static_cast<double>(bank.articulations[a].storedRateHz));
          // THE EXTRA CORRECTION IS WHATEVER THE ARTICULATION CARRIES BEYOND THE TABLE AND THE RATE FOLD: the
          // loop-length correction this comment used to name is now zero by construction (the exact solve
          // leaves no length error), so this reduces to 0 and stays correct if a correction ever returns.
          const int extraCorrection = (bank.articulations[a].fineTuneCents -
                                       tuningFineCents[static_cast<std::size_t>(row)]) - copyShift.cents;
          const int copyUnity = unity - copyShift.semitones;
          const int loopCorrected = fine + copyShift.cents + extraCorrection;
          if (bank.articulations[a].unityKey != copyUnity ||
              bank.articulations[a].fineTuneCents != loopCorrected) {
            AkaoArticulation copy = bank.articulations[a];
            copy.unityKey = copyUnity;
            copy.fineTuneCents = loopCorrected;
            bank.articulations.push_back(copy);
            bank.articulationNames.emplace_back();
            chosen = bank.articulations.size() - 1;
          }
        }
        bank.programMap[slot] = static_cast<std::int32_t>(chosen);
        // THE SLOT THIS ARTICULATION IS THE SONG'S LOADED COPY OF, for the PS1 -> SNES export's program map:
        // FF5's `$EA` operand IS the slot, so `programMap[slot]` already names the DIR entry. First slot wins
        // when two slots hold the same sample (the tuning copy pushed above keeps its own slot).
        if (bank.articulations[static_cast<std::size_t>(chosen)].sourceDirSlot == 0xFFFF) {
          bank.articulations[static_cast<std::size_t>(chosen)].sourceDirSlot = slot;
        }
        break;
      }
    }
  }

  // ---- THE RESIDENT KIT (DIR SLOTS 0..7) COMES FROM THE SNAPSHOT, NOT THE LIBRARY (2026-11-09) ----------
  //
  // The library's rows are the cartridge's RECORDS, and the driver does not upload a record as stored: it
  // prepends a silent 9-byte block (header `$02`, the loop-start marker) to every sample -- which is why
  // every library length is exactly 9 bytes shorter than the same sample in a snapshot's ARAM. For a song
  // sample that only shifts the attack by 16 frames. For the RESIDENT kit it changes the instrument: those
  // slots loop from their start (DIR `loop == start` plus the END block's repeat bit), so the hardware's
  // loop period INCLUDES the silent block. MEASURED on The Battle's intro (SFX3, slot 2): the library row
  // is a 3-block one-shot (`hasLoop 0`) and the ROM route played clicks with gaps, while the `.spc` route's
  // slot-bank row (4 blocks, looping) matches the cartridge's spectrum -- the user's "after previewing the
  // ROM version SFX3 goes back to not looping". So the ROM route takes its resident rows from the very
  // snapshot it synthesised (`spcForMap`), through the same slot-bank builder the `.spc` route uses: both
  // routes then play the hardware's own resident samples, byte for byte.
  if (!spcForMap.empty()) {
    std::string slotDetail;
    const std::shared_ptr<const AkaoBank> slotBank = buildSnesSpcSlotBankForImport(spcForMap, &slotDetail);
    if (slotBank != nullptr && !slotBank->empty()) {
      for (std::size_t slot = 0; slot < 8u && slot < slotBank->programMap.size(); ++slot) {
        const std::int32_t from = slotBank->programMap[slot];
        if (from < 0 || static_cast<std::size_t>(from) >= slotBank->articulations.size()) continue;
        const AkaoArticulation& src = slotBank->articulations[static_cast<std::size_t>(from)];
        // The row's bytes run from its start to the next row's start (the slot bank lays rows out contiguously).
        std::uint32_t endAbs = slotBank->spuDest + static_cast<std::uint32_t>(slotBank->samples.size());
        for (const AkaoArticulation& other : slotBank->articulations) {
          if (other.spuStart > src.spuStart && other.spuStart < endAbs) endAbs = other.spuStart;
        }
        const std::uint32_t begin = src.spuStart - slotBank->spuDest;
        const std::uint32_t end = endAbs - slotBank->spuDest;
        if (end <= begin || end > slotBank->samples.size()) continue;
        AkaoArticulation row = src;
        row.spuStart = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
        row.spuLoop = row.spuStart + (src.spuLoop >= src.spuStart ? src.spuLoop - src.spuStart : 0u);
        bank.samples.insert(bank.samples.end(), slotBank->samples.begin() + static_cast<std::ptrdiff_t>(begin),
                            slotBank->samples.begin() + static_cast<std::ptrdiff_t>(end));
        bank.articulations.push_back(row);
        const std::string residentName = slotBank->nameForArticulation(static_cast<std::size_t>(from));
        bank.articulationNames.push_back(residentName.empty() ? ("sfx" + std::to_string(slot + 1))
                                                               : residentName);
        if (slot < bank.programMap.size()) {
          bank.programMap[slot] = static_cast<std::int32_t>(bank.articulations.size() - 1u);
        }
        // THE STREAMED-NOISE ANIMATION TRAVELS WITH ITS ROW (2026-11-09). The slot bank attached the
        // resident-noise reference stream to slot 4's row; a graft that copied only articulations left the
        // ROM route playing the static captured sample -- the user's "no streamed noise" on the ROM side of
        // Musica Machina / The Prelude of Empty Skies. The row's NEW loop address is the one computed above.
        for (const AkaoBank::StreamedSample& streamed : slotBank->streamedSamples) {
          if (streamed.startAddress != src.spuStart) continue;
          AkaoBank::StreamedSample moved = streamed;
          const std::uint32_t delta = row.spuStart - src.spuStart;
          moved.startAddress += delta;
          moved.loopAddress += delta;
          bank.streamedSamples.push_back(std::move(moved));
          break;
        }
      }
      bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
    }
  }
  // When no snapshot is supplied (pure ROM import), `spcForMap` has no ARAM resident block at $4800..$490E
  // and `kFf5SlotMap` leaves resident slots 5..7 unmapped (-1) because the 40-row library stores only the
  // five resident rows 0..4 ($4800, $4824, $4848, $486C, $48AB). Point slots 5..7 at the resident pulse rows
  // 0..2 so a song that selects $EA 05 / $EA 06 on the ROM route (e.g. 127 Musica Machina Track 3 at tick
  // 1920) never falls back to `program % articulationCount` (a melodic instrument).
  for (std::size_t slot = 5; slot < 8u && slot < bank.programMap.size(); ++slot) {
    if (bank.programMap[slot] < 0 && bank.programMap[slot - 5u] >= 0) {
      bank.programMap[slot] = bank.programMap[slot - 5u];
    }
  }

  // THE COUNTS IN THIS LINE ARE MEASURED, NOT ASSERTED. It used to read
  //
  //     "BRR, resampled 0 (FF5's samples are already at the DSP's rate)"
  //
  // as a HARD-CODED string -- while the loop above calls `resamplePcm(encodeSource, kSnesRate,
  // kSpuNativeRate, ...)` on every sample. So the import report told the user, in the shipped UI, that no
  // resampling had happened and gave a reason for it that is false: the SNES S-DSP runs at 32 kHz and the
  // PlayStation SPU at 44.1 kHz, which is the entire reason the transcode exists. A report that describes work
  // the code did not do is worse than no report, because it is the thing a reader trusts instead of the code.
  //
  // The numbers below are counted during the walk (`resampledCount`, and the two rates the conversion actually
  // used), so the line cannot drift from the code again.
  //
  // AND THE LIBRARY ACCOUNTING IS HERE TOO, because "the whole game library" is only a claim if every row is
  // accounted for: the total, how many the song itself loads, and how many the gates rejected and why. A short
  // bank with no explanation is the failure mode this line exists to prevent.
  const std::size_t excluded = excludedNoData + excludedOutOfRange + excludedNotWholeBlocks +
                               excludedTooShort + excludedNoResample + excludedNoBlocks;
  char counts[768];
  std::snprintf(counts, sizeof(counts),
                "FF5 bank: %zu articulation(s) (%zu looped, %zu one-shot) from the WHOLE %zu-row library -- "
                "%zu of them the song's own rows first, %zu excluded (no data %zu, past the ROM end %zu, not "
                "whole BRR blocks %zu, under 32 PCM frames %zu, no resample %zu, no encoded blocks %zu); "
                "%u bytes of SPU-ADPCM encoded from the cartridge's own BRR; of the %zu looped row(s), %zu "
                "kept the cartridge's own 32000 Hz (route A: no resampling, no pitch offset at all) and %zu "
                "had their rate MOVED onto the PSX 28-sample loop grid (route B), with %zu whole loop-body "
                "copy/copies appended to reach it -- so every looped row's start AND end are on the grid and "
                "its loop is a whole number of source periods, which is why no looped row needs a pitch "
                "correction",
                bank.articulations.size(), looped, bank.articulations.size() - looped,
                snes::kFf5LibrarySampleCount, wanted.size(), excluded, excludedNoData, excludedOutOfRange,
                excludedNotWholeBlocks, excludedTooShort, excludedNoResample, excludedNoBlocks,
                bank.sampleSize, looped, loopAlignedSourceRate, loopAlignedRateMoved, loopCopiesAppended);
  if (detail != nullptr) *detail = counts;
  // THE STREAMED-NOISE ROW AS THE PLAN'S THREE KEY ZONES (docs/172 section 6). The join is the payload
  // sha256 -- the same one every route uses -- so the ROM route zones exactly the rows the `.spc` slot
  // bank zones. The zone programs allocate HERE because the song's own map above is final; the `.spc`
  // route's numbers come from the same above-the-highest law over the same slot set, so both routes of
  // a song name their zones with the same programs. The row's bytes are replaced with ONE appended copy
  // of the user's own bright isolation (`kStreamedNoiseBright*`, wave/ff5noise.wav) -- the seed's own
  // sustained sound -- so the low keys the songs actually play ask 0.45x of it instead of 0.06x.
  for (std::size_t row = 0; row < bank.articulations.size(); ++row) {
    const AkaoArticulation& art = bank.articulations[row];
    if (art.sourceBrrBytes == 0 ||
        static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes > rom.size()) {
      continue;
    }
    const std::span<const std::uint8_t> payload = rom.subspan(art.sourceBrrOffset, art.sourceBrrBytes);
    if (!isStreamedNoisePayload(payload)) continue;
    std::string zoneDetail;
    (void)installFf5NoiseKeyZones(bank, row, &zoneDetail);
  }
  bank.sourceDriverId = "ff5";
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// =============================================================================
// THE FF6 BANK
// =============================================================================
//
// WHY IT CAN EXIST NOW, AND WHY IT COULD NOT BEFORE. This builder was refused for several rounds with a
// stated reason rather than a wrong bank: FF6's `$DC ProgramChange n` writes n straight into SRCN, so a
// program IS a slot -- but WHICH SAMPLE a slot holds belongs to the SONG. Measured from the library, slot
// 33 is occupied by 24 different rows across the corpus, slot 36 by 26, slot 35 by 26, and one row appears
// in slots 32..40. A single program -> row table therefore plays the WRONG SAMPLE for most songs while
// reporting success, which is the failure shape the other two builders exist to prevent.
//
// `ff6_slot_map_generated.h` is the missing join: program -> library row, PER SONG, derived from each
// snapshot's runtime sample directory and cross-checked against the ROM by content. The bank below is
// otherwise FF5's shape, because it is the same problem: the cartridge already holds the samples as BRR
// at the rate the S-DSP plays them, so nothing is re-encoded from scratch -- the bytes are decoded and
// re-encoded to the PS1's ADPCM at the PS1's rate, which is what a replacement bank is.
std::shared_ptr<const AkaoBank> buildFf6BankForImport(std::span<const std::uint8_t> rom,
                                                      std::string* detail, const char* songTitle) {
  namespace snes = akseq::codec::snes;
  if (!snes::probeFf6Rom(rom).isFf6Rom) {
    if (detail != nullptr) *detail = "FF6 bank: not the FF6 ROM this library was built from";
    return nullptr;
  }
  // THE SONG'S ORDINAL, because the program map is per song. Without a title there is no honest map:
  // the bank would have to guess which song's directory applies, and every wrong guess is a wrong sample.
  int songIndex = -1;
  if (songTitle != nullptr) {
    for (std::size_t i = 0; i < snes::kFf6RomSongCount; ++i) {
      if (std::strcmp(snes::kFf6RomSongs[i].title, songTitle) == 0) {
        songIndex = static_cast<int>(i);
        break;
      }
    }
  }
  if (songIndex < 0) {
    if (detail != nullptr) {
      *detail = "FF6 bank: the song is not one of the 77 in the ROM table, and the program map is PER "
                "SONG, so there is no honest map to build";
    }
    return nullptr;
  }

  AkaoBank bank;
  bank.spuDest = kFf5BankSpuDest;  // the same collision-free section the FF5 bank uses
  // ================================================================================================
  // THE EXACT LOOP SOLVE'S TWO BOUNDS, AND WHY THEY ARE THESE NUMBERS (docs/49 section 15.3)
  // ================================================================================================
  //
  // THE RATE BAND IS NOT A PREFERENCE. `planExactLoop` reaches the grid by one of two routes: route A keeps
  // the source rate (32000, no resampling, no pitch error) when the grid already allows it, and route B picks
  // `R = 896000 / gcd(start, total)`. Because a BRR loop start and length are both multiples of 16, `g` is a
  // multiple of 16, so the reachable rates are 56000 (`g = 16`) and 28000 (`g = 32`) -- and NOTHING ELSE in a
  // useful band. 56000 is 1.75x the source and 28000 is 0.875x, so the band below is what lets the solver
  // prefer the CHEAP route rather than the loud one, which is what keeps this bank smaller than the old one.
  // Excluding 56000 leaves rows unsolvable (docs/49 section 15.3); excluding 28000 would force every
  // rate-shifted row to 1.75x the source.
  constexpr double kFf6LoopRateMin = 24000.0;
  constexpr double kFf6LoopRateMax = 60000.0;
  // A BOUND ON THE EXTENSION, NOT A FEATURE OF THE ALGORITHM: the solver stops at this many appended bodies
  // and reports `solved = false` rather than growing a sample without limit. The census over the whole
  // library (docs/49 section 17) prints the copies each row actually needed.
  constexpr std::size_t kFf6LoopMaxCopies = 40;

  std::uint32_t cursor = bank.spuDest;
  std::size_t looped = 0;
  std::size_t encodedCount = 0;
  // HOW OFTEN THE LIBRARY'S hasLoop AND THE HARDWARE'S BRR END|LOOP FLAG DISAGREE. Counted because the
  // library DECIDES and the flag VETOES, so every disagreement is either a deliberate library exception
  // (the five resident SFX: the flag loops, the library plays once) or a data error the veto caught (the
  // library says loop, the flag does not). After the 2026-10-18 fix the count is exactly 5, all of the
  // first kind; it used to be 6, with the kick of the second.
  std::size_t loopFlagDisagreements = 0;
  // HOW THE LOOPED ROWS WERE ALIGNED, in the bank's own summary rather than only in a doc. The old method
  // searched and could not say whether it had succeeded; these two counts do: `sourceRate` rows kept 32000
  // (no resampling at all, so no pitch offset to carry), and `rateMoved` rows had their rate chosen by the
  // solve. There is no third case -- a row that cannot be aligned refuses the whole bank above.
  std::size_t loopAlignedSourceRate = 0;
  std::size_t loopAlignedRateMoved = 0;
  std::size_t loopCopiesAppended = 0;
  // LIBRARY POSITION -> ARTICULATION INDEX, so the program map can be filled after the walk rather than
  // searched per program. A position that produced no articulation (an absent or unusable sample) keeps
  // -1 and its programs stay unmapped.
  std::vector<std::int32_t> articulationForRow(static_cast<std::size_t>(snes::kFf6LibrarySampleCount), -1);

  // THE USER'S SAMPLE NAMES, READ ONCE. `library/banks/ff6.sample_library.json` is the single source of
  // truth for them -- the SAME file the namer writes -- so a name the user types appears here on the next
  // import without a rebuild. An ABSENT, SHORT OR UNPARSEABLE FILE IS NOT AN ERROR: the join is refused and
  // every articulation is unnamed, which is this builder's behaviour before the naming pass existed rather
  // than an invented name.
  //
  // THE PATH IS RESOLVED, NOT HARD-CODED (config/instrument_catalog.h). It used to be the relative
  // `FF6SNES/sample_library.json`, which meant a published build -- whose package deliberately carries no
  // game directories -- had no FF6 sample names at all. The game id is the one `probeFf6Rom` answers from
  // the image's content, so the user's own ROM file name plays no part in the selection.
  //
  // THE PARSE IS A SCAN AND THE ANCHOR IS WHAT MAKES IT SAFE. It reads `"name"` string values in order from
  // the `"samples"` ARRAY onward, which is exact only because the manifest holds one `name` per row AND no
  // `name` key outside that array. Both were MEASURED before this was written: the file has exactly 71
  // `"name":` occurrences and ZERO of them precede the `samples` key, so the scan yields 71 values in row
  // order. The count is CHECKED anyway -- a manifest that gained a `name` elsewhere would shift every
  // instrument onto its neighbour's name, and a silent mis-join is worse than no names at all.
  std::vector<std::string> ff6LibraryNames;
  std::vector<std::string> ff6LibrarySources;
  // A SOURCE MAY CONTAIN A QUOTED PATCH NAME (`(pro.vox) \"Atmen\"`), so the simple "next quote" scan the
  // names use is not enough here: this walks the JSON string and unescapes it, returning the closing quote
  // position or npos.
  const auto parseJsonStringAt = [](const std::string& text, std::size_t openQuote,
                                    std::string& out) -> std::size_t {
    out.clear();
    for (std::size_t i = openQuote + 1; i < text.size(); ++i) {
      const char c = text[i];
      if (c == '"') return i;
      if (c != '\\' || i + 1 >= text.size()) {
        out.push_back(c);
        continue;
      }
      const char escaped = text[++i];
      switch (escaped) {
        case 'n': out.push_back('\n'); break;
        case 't': out.push_back('\t'); break;
        case 'r': out.push_back('\r'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        default: out.push_back(escaped); break;
      }
    }
    return std::string::npos;
  };
  {
    const std::string body = akseq::config::readInstrumentCatalog("ff6", "sample_library");
    if (!body.empty()) {
      const std::size_t array = body.find("\"samples\"");
      std::size_t at = array == std::string::npos ? std::string::npos : array;
      while (at != std::string::npos && ff6LibraryNames.size() < snes::kFf6LibrarySampleCount) {
        const std::size_t key = body.find("\"name\":", at);
        if (key == std::string::npos) break;
        const std::size_t openQuote = body.find('"', key + 7);
        if (openQuote == std::string::npos) break;
        const std::size_t closeQuote = body.find('"', openQuote + 1);
        if (closeQuote == std::string::npos) break;
        ff6LibraryNames.push_back(body.substr(openQuote + 1, closeQuote - openQuote - 1));
        // THE SOURCE IS AT THE END OF THE SAME ROW (the generator appends it after `wav`). Parse it only
        // when it occurs before the next row's `"index":`, so a row without one cannot borrow its
        // neighbour's attribution.
        std::string source;
        const std::size_t sourceKey = body.find("\"source\":", closeQuote + 1);
        const std::size_t nextRow = body.find("\"index\":", closeQuote + 1);
        if (sourceKey != std::string::npos && (nextRow == std::string::npos || sourceKey < nextRow)) {
          const std::size_t sourceOpen = body.find('"', sourceKey + 9);
          if (sourceOpen != std::string::npos) {
            std::string decoded;
            if (parseJsonStringAt(body, sourceOpen, decoded) != std::string::npos) {
              source = std::move(decoded);
            }
          }
        }
        ff6LibrarySources.push_back(std::move(source));
        at = closeQuote + 1;
      }
      if (ff6LibraryNames.size() != snes::kFf6LibrarySampleCount) {
        if (detail != nullptr) {
          *detail = "FF6 bank: library/banks/ff6.sample_library.json did not yield one name per row (" +
                    std::to_string(ff6LibraryNames.size()) + " of " +
                    std::to_string(snes::kFf6LibrarySampleCount) +
                    "), so NO names were applied rather than shifting each instrument onto its "
                    "neighbour's";
        }
        ff6LibraryNames.clear();
        ff6LibrarySources.clear();
      }
    }
  }

  for (std::size_t i = 0; i < snes::kFf6LibrarySampleCount; ++i) {
    const snes::Ff6LibrarySample& s = snes::kFf6LibrarySamples[i];
    if (s.romAddress == 0 || s.lengthBytes == 0) continue;
    if (s.romAddress + s.lengthBytes > rom.size()) continue;
    if (s.lengthBytes % 9 != 0) continue;

    const std::span<const std::uint8_t> brrSpan(rom.data() + s.romAddress, s.lengthBytes);
    const BrrStream brr = decodeBrr(brrSpan);
    if (brr.pcm.size() < 32u) continue;

    const std::span<const std::int16_t> source(brr.pcm);
    // WHETHER IT LOOPS NEEDS TWO FACTS, AND THE HARDWARE'S IS A VETO.
    //
    // §14.4 made the BRR END block's LOOP bit the authority. §14.5aj reversed that to the library's
    // `hasLoop`, because the two disagreed on 6 of the 71 rows and the library is the explicit per-row file.
    // THE USER'S REPORT (2026-10-18) is why the reversal was wrong for the most audible of those rows:
    // "a percussive drum sample imported from FF6 looping (the kick) when it's not supposed to". The kick
    // (library row 42) has an interior directory loop point at byte 1125, so the library said `hasLoop` --
    // but its END-flagged BRR block is `0x05` = END=1 **LOOP=0**. The S-DSP repeats a voice ONLY when the
    // END block carries the LOOP bit, so the cartridge plays the kick ONCE; the reversal looped the last
    // 192 source samples (6 ms) for ever -- the "note that never stops" shape §14.4 had removed once.
    //
    // THE RULE, FINAL: a row may be looped only when BOTH the library says so (which also supplies WHERE
    // the loop starts) AND the BRR END block carries the LOOP bit (which is what makes the hardware repeat
    // at all). The library is regenerated with that same rule, so data and builder now agree on every row:
    // 43 looped / 28 one-shot, where the hardware flag alone would flag 48.
    //
    // THE FIVE TINY RESIDENT SFX ARE THE ONE DELIBERATE EXCEPTION IN THE OTHER DIRECTION, and they are why
    // the library still decides the rows where it says one-shot: rows 0,1,2,5,6 are END=1 LOOP=1 with
    // `loop == start`, so the hardware repeats a 64/32-sample stream whose body is a pulse train --
    // wrapping it is a ~670 Hz buzz, the user's "click click click". The user's own
    // FF5SNES/instruments.json marks the byte-identical content one-shot, and
    // ff5_sample_library_generated.h records the same correction for FF5. They stay one-shots.
    //
    // Every disagreement is still COUNTED and named in the bank summary, so the exception stays visible
    // instead of being remembered as an absence of disagreements.
    const bool brrLoops = brr.looped;
    const bool libraryLoops = (s.hasLoop != 0);
    const bool isLooped = libraryLoops && brrLoops;
    std::size_t sourceLoop = source.size();
    if (isLooped) {
      std::size_t loopBlock = s.loopOffset / 9u;
      const std::size_t blocks = source.size() / 16u;
      if (loopBlock >= blocks) loopBlock = 0;
      sourceLoop = loopBlock * 16u;
    }
    if (brrLoops != isLooped) {
      ++loopFlagDisagreements;
      if (detail != nullptr && loopFlagDisagreements == 1) {
        *detail += std::string(detail->empty() ? "" : "; ") +
                   "FF6 bank: the library's hasLoop and the BRR END|LOOP flag DISAGREE on this row (" +
                   (brrLoops ? "the BRR loops, the library says one-shot; the library wins, because these "
                               "are the 1-2 ms resident pulse-train SFX and the user's FF5 file marks the "
                               "byte-identical content one-shot"
                             : "the library says looped but the BRR does not loop; the hardware plays it "
                               "once, so it is a one-shot") +
                   ")";
      }
    }

    // ================================================================================================
    // THE LOOP IS SOLVED, NOT SEARCHED (docs/49 sections 15-17; the solver is loop_alignment.h)
    // ================================================================================================
    //
    // WHAT REPLACED WHAT. This row used to be extended by `chooseLoopRepeats`'s cents search, resampled to a
    // FIXED 44100, and then have its loop start moved by `chooseLoopStartBlock`'s seam search -- a search for
    // a tolerable point on two incommensurate grids, which is structurally unable to be exact. The flute's
    // loop came out 34.92 periods long, 3.5 samples out of phase, splicing the wrong phase every 35 ms. The
    // amplitude statistics called that clean (the step at a phase slip is 0.22x the body's own median step),
    // which is why four verdicts in this thread were wrong.
    //
    // NOW: extend by whole copies of the body, put the start on a boundary where the material continues
    // correctly, and let the RATE be the dependent variable so both the loop start and the sample end land
    // exactly on the PSX's 28-sample grid. Route A keeps 32000 (no resampling, no pitch error at all); route
    // B moves the rate. Either way the wrap is a splice of the same phase by construction.
    ExactLoopPlan loopPlan;
    std::size_t loopStartSample = sourceLoop;
    std::vector<std::int16_t> extended;
    const std::int16_t* encodeData = source.data();
    std::size_t encodeCount = source.size();
    if (isLooped && sourceLoop < source.size()) {
      const std::size_t body = source.size() - sourceLoop;
      // PERIOD 0, i.e. THE START MENU IS THE COPY BOUNDARIES -- and that is now a MEASURED decision, not a
      // conservative default. The widened period menu was implemented, measured and REVERTED:
      //
      //   * it stores less (`strings` 16736 -> 8368 bytes, the bank 371920 -> 308560), and on strings it picks
      //     a period of 50 samples in a 15312-sample body and stores the row at 28000 Hz. MEASURED on the
      //     built bank: that row's wrap step is 6.1x the body's own median step at 52.6% of peak, while the
      //     COPY-BOUNDARY join measures 0.8x at 3.5% of peak. 52.6% of peak is an audible click, and the user
      //     reported exactly that on the strings before this was reverted.
      //   * the library-wide count moves the same way: `snes_library_scope` measures 4 clicking rows of 44
      //     with the copy menu against 7 with the period menu (the cartridge's own material has 3).
      //
      // WHY THE ESTIMATOR DID NOT CATCH IT, because that is the reusable part: a string ensemble is not
      // periodic at any lag -- vibrato and chorus mean `x[i] != x[i+50]` for every i -- yet the lag still shows
      // a local correlation maximum, the snapped period (15312/306 = 50.04) still agrees with it, and the mean
      // cross-lag step still passes a test built on the body's MEDIAN step. The property the plan actually
      // needs is that the material CONTINUES at the splice, and the only instrument that has answered that
      // question reliably in this project is the rendered wrap, not a source-domain statistic. So the period
      // menu stays in the library for FF4/FF5 (`measureLoopPeriodSource`, with its splice and snap tests and
      // its unit tests), but it is switched ON only when a row's rendered wrap has been measured clean -- which
      // is the next increment, and the reason `docs/49` section 17 records this experiment rather than a win.
      const std::size_t measuredPeriod = 0;  // see above: the period menu is measured and REVERTED for FF6
      loopPlan = planExactLoop(source.size(), sourceLoop, static_cast<double>(measuredPeriod), kSnesRate,
                               kFf6LoopRateMin, kFf6LoopRateMax, kFf6LoopMaxCopies);
      if (!loopPlan.solved) {
        // FAIL LOUDLY. The alternative -- shipping the row with the loop where it happens to land -- is
        // exactly the defect being removed, and a click is not visible in any statistic this project has.
        if (detail != nullptr) {
          *detail = "FF6 bank: library row " + std::to_string(i + 1) + " (total " +
                    std::to_string(source.size()) + " samples, loop " + std::to_string(sourceLoop) +
                    ", body " + std::to_string(body) +
                    ") has NO exact loop alignment within the rate band " +
                    std::to_string(static_cast<int>(kFf6LoopRateMin)) + "-" +
                    std::to_string(static_cast<int>(kFf6LoopRateMax)) + " Hz and " +
                    std::to_string(kFf6LoopMaxCopies) +
                    " appended copies, so the bank is refused rather than shipped with a click";
        }
        return nullptr;
      }
      // THE WHOLE SOURCE, then `copies` whole bodies appended AT THE END. The plan's `startSource` is an
      // index into THIS array, so it must be built exactly as the plan assumed -- appending anything else,
      // or resampling from the start onward, moves the loop point. (A subagent did the latter once: the
      // flute's 1968 source samples became 252 and the whole attack was gone -- docs/49 section 16.2.)
      if (loopPlan.sourceRate) {
        ++loopAlignedSourceRate;
      } else {
        ++loopAlignedRateMoved;
      }
      loopCopiesAppended += loopPlan.copies;
      extended.reserve(source.size() + loopPlan.copies * body);
      extended.assign(source.begin(), source.end());
      for (std::size_t copy = 0; copy < loopPlan.copies; ++copy) {
        extended.insert(extended.end(), source.begin() + static_cast<std::ptrdiff_t>(sourceLoop),
                        source.end());
      }
      loopStartSample = loopPlan.startSource;
      encodeData = extended.data();
      encodeCount = extended.size();
    }
    const std::span<const std::int16_t> encodeSource(encodeData, encodeCount);

    // ONE-SHOT ROWS ARE NOT RATE-CONVERTED (the user's hybrid rule, and the reason is arithmetic): nothing
    // about a one-shot has to land on the loop grid, so resampling it to 44100 bought nothing and cost the
    // 1.378x. It is encoded at the cartridge's own rate and the register carries the offset instead.
    const double storedRate = isLooped ? loopPlan.rate : kSnesRate;
    ++encodedCount;
    std::vector<std::int16_t> resampled;
    if (isLooped) {
      resampled = resamplePcm(encodeSource, kSnesRate, storedRate,
                              static_cast<std::int64_t>(loopStartSample), true);
    } else {
      resampled.assign(encodeSource.begin(), encodeSource.end());
      // The same whole-block pad `resamplePcm` applies, with the encoder's own zero tail: a one-shot's
      // padding is silence at the END and no loop runs through it.
      resampled.resize(
          ((resampled.size() + chip::spu::kSamplesPerBlock - 1) / chip::spu::kSamplesPerBlock) *
              chip::spu::kSamplesPerBlock,
          0);
    }
    if (resampled.empty()) continue;

    std::size_t loopBlock = 0;
    if (isLooped) {
      // ============================================================================================
      // THE PLAN'S GUARANTEE, CHECKED RATHER THAN ASSUMED -- this is acceptance criterion 1 and 2 of
      // docs/49 section 16.4, and it can fail: the resampler's own `ceil(length * rate/fromRate)` and the
      // encoder's block rounding are the two places the exactness could be lost, so both are asserted
      // here, before any byte reaches the bank.
      // ============================================================================================
      const bool startOnGrid = loopPlan.startOutput % kPsxSamplesPerBlock == 0;
      const bool endOnGrid = loopPlan.outputSamples % kPsxSamplesPerBlock == 0;
      const bool lengthExact = resampled.size() == loopPlan.outputSamples;
      if (!startOnGrid || !endOnGrid || !lengthExact) {
        if (detail != nullptr) {
          *detail = "FF6 bank: library row " + std::to_string(i + 1) +
                    " was solved but the encoder's view does not match the plan (startOutput " +
                    std::to_string(loopPlan.startOutput) + " % 28 = " +
                    std::to_string(loopPlan.startOutput % kPsxSamplesPerBlock) + ", outputSamples " +
                    std::to_string(loopPlan.outputSamples) + " % 28 = " +
                    std::to_string(loopPlan.outputSamples % kPsxSamplesPerBlock) + ", resampled " +
                    std::to_string(resampled.size()) +
                    "), so the phase guarantee is gone and the bank is refused";
        }
        return nullptr;
      }
      loopBlock = loopPlan.startOutput / chip::spu::kSamplesPerBlock;
    }

    const AdpcmStream encoded = encodeSpuAdpcm(
        resampled, isLooped ? static_cast<std::int64_t>(loopBlock * chip::spu::kSamplesPerBlock) : -1);
    if (encoded.blocks.empty()) continue;
    // THE ENCODER MUST NOT MOVE THE POINT. `encodeSpuAdpcm` ROUNDS DOWN to a block, which is harmless only
    // because the plan already put the start on one; if it ever rounds, the articulation's spuLoop and the
    // data's Loop-Start flag would disagree and the voice would repeat at the wrong address.
    if (isLooped && encoded.loopBlock != loopBlock) {
      if (detail != nullptr) {
        *detail = "FF6 bank: library row " + std::to_string(i + 1) + " encoded its loop start at block " +
                  std::to_string(encoded.loopBlock) + " instead of the plan's " +
                  std::to_string(loopBlock) + " -- the encoder moved the loop point, so the bank is refused";
      }
      return nullptr;
    }

    const std::uint32_t artStart = cursor;
    const std::uint32_t artLoop = isLooped ? cursor + static_cast<std::uint32_t>(loopBlock * 16u) : cursor;

    AkaoArticulation art;
    art.spuStart = artStart;
    art.spuLoop = artLoop;
    art.sourceBrrBytes = s.lengthBytes;
    // THE CARTRIDGE LOCATION OF THOSE BYTES (see `AkaoArticulation::sourceBrrOffset`): the library row's unique
    // ROM content match and its recorded BRR loop offset. Without these the cross-SNES export would have to
    // search the ROM for the bytes, and a search is a guess where the generator already recorded the answer.
    art.sourceBrrOffset = s.romAddress;
    art.sourceBrrLoop = s.loopOffset;
    // FF6'S OWN DEFAULT ENVELOPE, READ FROM THE ROM -- NOT FF4's, AND NOT A GUESS AT THE RUNTIME TABLE.
    //
    // `$DC ProgChange` (ARAM $1502) reads `!$1A80+y`/`!$1A81+y` with `y = 2*program` and writes those straight
    // to the voice's ADSR1/ADSR2, so ARAM $1A80 IS the per-program envelope table. It is RUNTIME-BUILT: the
    // driver image ends at ARAM $19B6 (ROM 0x051EB6), and a live read (§14.5au) shows programs 0-7 holding
    // `FF E0` -- which is exactly the ROM constant at **0x05203A**, sixteen bytes of `ff e0` followed by
    // `10 00`. So the table's DEFAULT is in the cartridge even though its per-program PATCHES are not.
    //
    // WHAT THIS REPLACES, AND WHY IT WAS A CROSS-DRIVER LEAK. These three lines used to call
    // `ff4AdsrFields()` -- FF4's GAIN-envelope declick/marcato default. FF5's builder was converted away from
    // that long ago (`ff5DefaultEnvelope` above, with the user's own words in its comment: "FF5 and FF6
    // should not be using FF4 ADSR"); FF6's was not, so an FF6 bank carried an FF4 envelope. MEASURED before
    // this change: all 71 FF6 articulations held FF4's neutral `00 0F 0F 7F 04 01 01 04`.
    //
    // AN EARLIER VERSION READ ROM 0x051F90 AS THE PER-PROGRAM TABLE AND GOT 54 PLAUSIBLE-LOOKING ENVELOPES
    // OUT OF IT -- reverted, and rightly: that range is data following the driver image, not a table. This is
    // a single constant read from a NAMED, verified address, and the gate pins both its value and the fact
    // that it is no longer FF4's. The per-program PATCHES remain a named open defect (docs/49 §14.6, R-6):
    // they need a live capture, and a snapshot or a ROM range cannot supply them.
    std::uint8_t ff6Adsr1 = 0xFF;
    std::uint8_t ff6Adsr2 = 0xE0;
    if (static_cast<std::size_t>(kFf6DefaultAdsrRomAddress) + 2 <= rom.size()) {
      ff6Adsr1 = rom[kFf6DefaultAdsrRomAddress];
      ff6Adsr2 = rom[kFf6DefaultAdsrRomAddress + 1];
    }
    const std::array<std::uint8_t, 8> neutralEnvelope = akaoSnesEnvelopeFor(ff6Adsr1, ff6Adsr2);
    art.adsrFields = neutralEnvelope;
    art.adsr = adsrFromFields(neutralEnvelope.data());
    art.sourceAdsr1 = ff6Adsr1;
    art.sourceAdsr2 = ff6Adsr2;
    art.hasSourceAdsr = true;
    // UNITY KEY 72 IS GONE: IT WAS THE DEFECT THE USER HEARD AS "Gau's theme's samples are completely out of
    // tune", AND EVERY FF6 INSTRUMENT CARRIED IT.
    //
    // THE CARTRIDGE PITCHES EVERY INSTRUMENT PER SAMPLE, and the number is the game's own. `$DC ProgramChange`
    // loads `$1A00 + program*2` into the voice's tuning cell (`$F740+x`) at ARAM `$1502`, and the driver's pitch
    // routine at ARAM `$0554` multiplies the note's pitch-table entry by `1 + word/65536`. So the word IS the
    // sample's base pitch, and `akaoSnesTuningFromWord` is the driver's own law for turning it into a key.
    //
    // WHERE THE WORD COMES FROM. Not the ROM: measured, the whole 64-entry `$1A00` table and the non-null
    // prefix of it occur ZERO times in the 3 MiB image, because the APU builds it at run time. It is in the
    // song's `.spc` snapshots -- ARAM at the moment the song plays -- and `ff6_tuning_generated.h` is the
    // generated, per-SAMPLE extraction of it. ONE WORD PER SAMPLE IS EXACT rather than a compromise: over 166
    // snapshots and 818 (song, slot) occurrences every one of the 71 rows carries exactly one word, so this is
    // a property of the sample and not of the song (tools/make_ff6_tuning.py refuses to generate otherwise).
    // That is also why the bank can stay one-articulation-per-library-row here while FF5 needs a per-song slot
    // join: FF5's own table is per-slot, FF6's is per-sample.
    //
    // WHAT IT WAS COSTING, MEASURED on "118 Gau": its seven instruments need unity keys 75, 71, 63, 76, 69, 76
    // and 69 -- a range of THIRTEEN semitones -- against the single 72 every one of them got. `nguit2` played 9
    // semitones sharp, `cello` 3 semitones flat. Across the whole 71-row library the game's own words imply 35
    // distinct unity keys spanning 62..81, so a flat bank was wrong for every song in the game, not just this
    // one. `scratch/ff6/gau_audit.exe 5` prints the per-program comparison.
    int sampleUnityKey = 69;
    int sampleFineCents = 0;
    const std::uint16_t ff6TuningWord = snes::ff6SampleTuningWord(i);
    akaoSnesTuningFromWord(ff6TuningWord, sampleUnityKey, sampleFineCents);
    art.sourceTuningWord = ff6TuningWord;
    art.hasSourceTuningWord = true;
    // ================================================================================================
    // THE STORED RATE'S OFFSET, WHICH IS NOW THE ONLY CORRECTION LEFT ON THIS ROW
    // ================================================================================================
    //
    // THE LOOP-LENGTH CORRECTION IS GONE BECAUSE THERE IS NO LONGER A LENGTH ERROR TO CORRECT. The old
    // pipeline's `loopErrorCents` measured how far the block-snapped loop length sat from a whole number of
    // source periods, and its sign was inverted for a whole round -- this file's own worst defect, up to ~57
    // cents on 40 of the 71 articulations (docs/49 section 14.5d). Under the exact solve the loop IS a whole
    // number of periods at an exactly expressible length, so that quantity is 0 by construction and the
    // correction has nothing to say.
    //
    // WHAT DOES NEED CORRECTING IS THE RATE. The SPU pitch register's 0x1000 means "plays at its recorded
    // rate" only for a sample stored at the chip's 44100 Hz, and this build stores rows at the rate their loop
    // alignment chose: 32000 (route A, no resampling at all), 28000, or 56000. A row stored at R sounds
    // `12*log2(R/44100)` semitones away from where its own tuning word puts it, so that offset is folded into
    // the two fields the articulation record already carries -- the whole semitones into `unityKey`, the
    // remainder into `fineTuneCents` -- which is also what makes the EXPORTED record sound right on hardware
    // rather than only in this player. The law is the RATE ratio, not the length ratio: deriving it from the
    // length is the mistake docs/49 section 16.2 records (45 cents out on rows whose length changed for
    // another reason).
    const RateTuningShift rateShift = rateTuningShift(storedRate);
    art.unityKey = sampleUnityKey - rateShift.semitones;
    art.fineTuneCents = sampleFineCents + rateShift.cents;
    art.storedRateHz = static_cast<std::uint32_t>(std::lround(storedRate));
    if (isLooped) ++looped;
    articulationForRow[i] = static_cast<std::int32_t>(bank.articulations.size());
    bank.articulations.push_back(art);
    // THE USER'S NAME FOR THIS SAMPLE, joined by LIBRARY POSITION.
    //
    // The join is exact because both sides are ordered by the library: `kFf6LibrarySamples[i]` is generated
    // from the manifest's `samples[i]`, and this loop walks them in that order while pushing one articulation
    // per row. A row that produced no articulation is skipped, which shifts nothing here because the NAME is
    // pushed in the same branch as the articulation -- that is the whole reason it is written this way
    // rather than as a second pass over a name vector.
    //
    // WITHOUT THIS THE WHOLE NAMING PASS WAS INVISIBLE: every `articulationName()` returned empty, so the
    // instrument pane and the transport fell through to the FF7 catalogue's names for FF6 samples. FF4's
    // builder has pushed `row.name` here all along; FF6's pushed an empty string.
    bank.articulationNames.push_back(
        i < ff6LibraryNames.size() ? ff6LibraryNames[i] : std::string());
    bank.articulationSources.push_back(
        i < ff6LibrarySources.size() ? ff6LibrarySources[i] : std::string());

    bank.samples.insert(bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
    cursor += static_cast<std::uint32_t>(encoded.blocks.size());

    // THE STREAMED NOISE INSTRUMENT ON THE FF6 ROM ROUTE now installs the plan's three key zones AFTER
    // the program map below is built (the payload-sha join runs there, before the return): the 64-frame
    // `wave/noise2.wav` animation this block used to attach wrote 1 ms cuts of a dark reference into the
    // seed's bright 1 ms loop, and the row's own register still rumbled on the songs' low keys.
  }

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  if (bank.samples.empty()) {
    if (detail != nullptr) *detail = "FF6 bank: the library produced no whole-block sample to copy";
    return nullptr;
  }

  // PROGRAM -> ARTICULATION, THROUGH THE PER-SONG JOIN. This is the whole reason the builder could not
  // exist before: for THIS song, program n is the slot the song's own directory loaded, and that slot's
  // sample is the library row the map names.
  bank.programMap.assign(kProgramMapSize, -1);
  std::size_t mapped = 0;
  for (int program = 0; program < static_cast<int>(kProgramMapSize); ++program) {
    const std::int16_t row = snes::ff6LibraryRowFor(songIndex, program);
    if (row == snes::kFf6NoLibraryRow) continue;
    // ONE-BASED MANIFEST INDEX -> ZERO-BASED ARRAY POSITION, AND THIS WAS A REAL DEFECT.
    //
    // `kFf6SlotMap` carries the library JSON's `index` field, which is 1-BASED (the extraction emits
    // `enumerate(..., start=1)`), while `articulationForRow` and `kFf6LibrarySamples` are indexed from 0.
    // Using the value directly made EVERY lookup one row off, and the symptom was small and misleading:
    // 76 of 77 songs still resolved every program they name, because a one-row shift usually lands on a
    // row that exists. The bank would have played the NEIGHBOURING sample and reported success -- the
    // failure shape this file's other builders exist to catch. The conversion is written once, here, with
    // the same rule `ff5NameForRow` documents for FF5's 1-based name files.
    if (row < 1) continue;
    const std::size_t position = static_cast<std::size_t>(row - 1);
    if (position >= articulationForRow.size()) continue;
    const std::int32_t articulation = articulationForRow[position];
    if (articulation < 0) continue;
    bank.programMap[static_cast<std::size_t>(program)] = articulation;
    // THE SLOT THIS ARTICULATION IS LOADED INTO (program IS the SRCN), for the PS1 -> SNES export's program
    // map: the exported file keeps the supplied snapshot's bank, so the sequence's operands must name these
    // DIR entries. First program wins when two slots hold the same row.
    if (bank.articulations[static_cast<std::size_t>(articulation)].sourceDirSlot == 0xFFFF) {
      bank.articulations[static_cast<std::size_t>(articulation)].sourceDirSlot =
          static_cast<std::uint16_t>(program);
    }
    ++mapped;
  }
  if (mapped == 0) {
    if (detail != nullptr) *detail = "FF6 bank: this song's programs match no library row, so no bank was "
                                     "built rather than a silent one";
    return nullptr;
  }
  // THIS MAP DESCRIBES ONE SONG, NOT THE BANK. The loop above walked `ff6LibraryRowFor(songIndex, program)`,
  // so the entries are the 15 or so programs THIS song names and every other program is -1 -- while the bank
  // itself holds all 71 library samples. The interface needs that distinction to list the LIBRARY rather than
  // the song, which is the user's report: "the instrument bank itself only shows what song is loaded which is
  // not how FF4 or FF7 does it". See the field's comment in `akao_bank.h`.
  bank.programMapIsPerSong = true;
  // FILLED BEFORE THE SUMMARY SO THE SUMMARY CAN CARRY IT: a program that resolved to no
  // articulation is a fact about this song's bank, not a footnote.
  std::string unresolvedNote;
  {
    std::size_t unresolved = 0;
    int firstUnresolvedProgram = -1;
    for (int program = 0; program < static_cast<int>(kProgramMapSize); ++program) {
      const std::int16_t row = snes::ff6LibraryRowFor(songIndex, program);
      if (row == snes::kFf6NoLibraryRow) continue;
      if (row < 1) continue;
      const std::size_t position = static_cast<std::size_t>(row - 1);
      if (position < articulationForRow.size() && articulationForRow[position] >= 0) continue;
      ++unresolved;
      if (firstUnresolvedProgram < 0) firstUnresolvedProgram = program;
    }
    if (unresolved > 0) {
      unresolvedNote = "; " + std::to_string(unresolved) +
                       " program(s) this song's directory names resolved to no articulation (first: "
                       "program " + std::to_string(firstUnresolvedProgram) + "), so those voices fall back";
    }
  }

  // HOW MANY DISTINCT UNITY KEYS THIS BANK CARRIES -- computed before the summary so the report can state it.
  // A bank whose instruments all share one unity key is the defect the user reported, and a count is the
  // cheapest way for the report to make that visible without anyone reading the articulation list.
  std::size_t tuningDistinctUnityKeys = 0;
  {
    std::set<int> unityKeys;
    for (const AkaoArticulation& a : bank.articulations) unityKeys.insert(a.unityKey);
    tuningDistinctUnityKeys = unityKeys.size();
  }

  // THE SUMMARY IS BUILT AS A `std::string`, AND THAT IS A FIX RATHER THAN A STYLE CHOICE. It used to be a
  // fixed `char counts[352]` with the unresolved-program note appended by `std::strcat`, which overflowed
  // the buffer and took the process down with a stack-buffer-overrun once the note was non-empty. Measured:
  // `ff6census.exe` died at exit code 0xC0000409 (STATUS_STACK_BUFFER_OVERRUN) partway through printing,
  // which looked like a decoder fault and was not. A string cannot have that failure.
  std::string summary =
      "FF6 bank: " + std::to_string(bank.articulations.size()) + " articulation(s) (" +
      std::to_string(looped) + " looped, " + std::to_string(bank.articulations.size() - looped) +
      " one-shot), " + std::to_string(bank.sampleSize) +
      " bytes of SPU-ADPCM encoded from the cartridge's own BRR; " +
      std::to_string(encodedCount) + " of " + std::to_string(snes::kFf6LibrarySampleCount) +
      " sample(s) encoded, ONE-SHOTS AT THE CARTRIDGE'S OWN " +
      std::to_string(static_cast<int>(kSnesRate)) + " Hz (not rate-converted) and LOOPED ROWS AT THE RATE " +
      "THE EXACT LOOP SOLVE CHOSE (32000, 28000 or 56000 Hz); " + std::to_string(mapped) +
      " of " + std::to_string(kProgramMapSize) +
      " program(s) mapped through the PER-SONG slot table for '" + std::string(songTitle) + "'" +
      (loopFlagDisagreements > 0
           ? "; " + std::to_string(loopFlagDisagreements) +
                 " row(s) where the library's hasLoop and the BRR END|LOOP flag disagreed, settled by the "
                 "LIBRARY's per-row flag (the resident 1-2 ms SFX: the hardware would repeat a pulse train, "
                 "which is the clicking buzz, and the user's FF5 file marks the identical content one-shot); "
                 "the hardware bit still vetoes -- NO row is looped whose END block has LOOP=0"
           : "; no row disagrees with the hardware's END|LOOP flag") +
      // HOW THE LOOPS WERE ALIGNED, in the artefact rather than only in a doc. Every looped row is exact by
      // construction, so the two counts below are the whole story: the rows that kept the source rate (no
      // resampling, no pitch offset) and the rows whose rate the solve had to move to reach the grid.
      "; " + std::to_string(loopAlignedSourceRate) + " looped row(s) aligned AT THE SOURCE RATE (no " +
      "resampling), " + std::to_string(loopAlignedRateMoved) + " at a rate the solve chose, " +
      std::to_string(loopCopiesAppended) + " whole cop(ies) appended in total; every loop start and sample " +
      "end is a whole 28-sample PSX block, checked rather than assumed" +
      // THE TUNING, IN THE REPORT RATHER THAN ONLY IN A DOC. A flat bank is exactly the defect this line
      // makes visible: `unityKeys=1` is what every FF6 song printed before this change, and the cartridge's
      // own words give this song's instruments the spread printed beside it.
      "; " + std::to_string(tuningDistinctUnityKeys) + " distinct unity key(s) across " +
      std::to_string(bank.articulations.size()) + " articulation(s) (from the cartridge's own $1A00 table, " +
      "each shifted by its row's stored-rate offset)" +
      unresolvedNote;
  if (detail != nullptr) *detail = summary;
  // THE STREAMED-NOISE ROW AS THE PLAN'S THREE KEY ZONES (docs/172 section 6), the same payload-sha
  // join and the same bright recording the `.spc` slot bank and the FF5 ROM route install. Library row
  // 5 (the 45-byte resident noise seed, sha256 88e538cc...) is the row Strong Wind's modulator and
  // every other FF6 noise voice plays; the per-frame reference animation that used to be attached in
  // the row loop above is gone with the loop it wrote into, and the zones keep the register inside the
  // ceiling on the songs' high keys. The map above is final, so the zone programs allocate here.
  for (std::size_t row = 0; row < bank.articulations.size(); ++row) {
    const AkaoArticulation& art = bank.articulations[row];
    if (art.sourceBrrBytes == 0 ||
        static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes > rom.size()) {
      continue;
    }
    const std::span<const std::uint8_t> payload = rom.subspan(art.sourceBrrOffset, art.sourceBrrBytes);
    if (!isStreamedNoisePayload(payload)) continue;
    std::string zoneDetail;
    (void)installFf5NoiseKeyZones(bank, row, &zoneDetail);
  }
  bank.sourceDriverId = "ff6";
  return std::make_shared<const AkaoBank>(std::move(bank));
}

// =============================================================================
// "IMPORT FROM INPUT": ONE SOURCE SAMPLE BROUGHT INTO A TARGET BANK
// =============================================================================

ImportedArticulation importArticulationFromBank(AkaoBank& target, const AkaoBank& source,
                                                std::size_t sourceArticulation, const std::string& name,
                                                int program) {
  ImportedArticulation result;
  if (sourceArticulation >= source.articulations.size()) {
    result.error = "the input bank has no articulation " + std::to_string(sourceArticulation);
    return result;
  }
  // A BANK FOUND IN A PSF IMAGE IS PLAYED FROM ITS RECORDED SECTIONS, so growing its in-memory copy would
  // never reach the player (`upload` copies whole sections at their destinations). Refused by name instead
  // of accepting a sample that would not be heard.
  if (!target.collections.empty()) {
    result.error =
        "the target bank was read from an image and its sample sections are at fixed SPU addresses; an "
        "imported sample cannot be placed in it";
    return result;
  }
  const AkaoArticulation& sourceArt = source.articulations[sourceArticulation];
  if (sourceArt.spuStart == 0) {
    result.error = "the input articulation names no sample (percussion and noise voices have none)";
    return result;
  }
  // WHY THE SOURCE'S OWN COLLECTION: an FF7 project bank (the ordinary INPUT column) holds its samples in a
  // `collections` section with an SPU destination, not at address zero of a flat buffer.
  const AkaoSampleCollection* collection = source.collectionForArticulation(sourceArticulation);
  const std::vector<std::uint8_t>& section = collection != nullptr ? collection->samples : source.samples;
  const std::uint32_t sectionDest = collection != nullptr ? collection->spuDest : source.spuDest;
  if (sourceArt.spuStart < sectionDest) {
    result.error = "the input articulation's sample address is below its own section's destination";
    return result;
  }
  const std::size_t begin = sourceArt.spuStart - sectionDest;
  if (begin >= section.size()) {
    result.error = "the input articulation's sample address lies outside its section";
    return result;
  }
  // THE SAMPLE ENDS WHERE THE NEXT ARTICULATION IN THE SAME SECTION BEGINS, or at the section's end. The
  // bank lays samples out contiguously, so there is no length field to read; the same rule the ARAM meter
  // and `replaceBankInImage` already use.
  std::size_t end = section.size();
  for (std::size_t i = 0; i < source.articulations.size(); ++i) {
    if (i == sourceArticulation) continue;
    if (source.collectionForArticulation(i) != collection) continue;
    const std::uint32_t other = source.articulations[i].spuStart;
    if (other > sourceArt.spuStart && (other - sectionDest) < end) end = other - sectionDest;
  }
  if (end <= begin) {
    result.error = "the input articulation has no sample bytes before the next one";
    return result;
  }

  // THE END AND LOOP BLOCK FLAGS, read the way the hardware reads them: END is bit 0 of a block's flag byte,
  // LOOP-START bit 2 on the block that owns the loop point, and the REPEAT flag on the END block is what
  // makes a stream looped. The stream is truncated at its END block so the next sample's bytes cannot be
  // decoded as this one's.
  const std::size_t available = end - begin;
  const std::size_t wholeBlocks = available / 16;
  std::size_t streamBytes = wholeBlocks * 16;
  std::size_t loopStartBlock = static_cast<std::size_t>(-1);
  bool finalRepeat = false;
  bool ended = false;
  for (std::size_t block = 0; block < wholeBlocks; ++block) {
    const std::uint8_t flags = section[begin + block * 16 + 1];
    if (loopStartBlock == static_cast<std::size_t>(-1) && (flags & 0x04) != 0) loopStartBlock = block;
    if ((flags & 0x01) != 0) {
      streamBytes = (block + 1) * 16;
      finalRepeat = (flags & 0x02) != 0;
      ended = true;
      break;
    }
  }
  if (streamBytes == 0) {
    result.error = "the input articulation's sample is too short to hold one SPU-ADPCM block";
    return result;
  }
  const bool looped = ended && finalRepeat && loopStartBlock != static_cast<std::size_t>(-1);

  // DECODE -> RE-ENCODE. No resampling: every bank builder folds the rate its sample was stored at into
  // `unityKey`/`fineTuneCents`, so the decoded stream is already 44100-Hz-semantics audio and the encoder's
  // output plays at the same rate the source did.
  const std::span<const std::uint8_t> blocks(section.data() + begin, streamBytes);
  const std::vector<std::int16_t> pcm = decodeSpuAdpcm(blocks);
  const std::int64_t loopSample =
      looped ? static_cast<std::int64_t>(loopStartBlock) * 28 : std::int64_t{-1};
  const AdpcmStream encoded = encodeSpuAdpcm(pcm, loopSample);
  if (encoded.blocks.empty()) {
    result.error = "the input sample could not be re-encoded as SPU-ADPCM";
    return result;
  }
  // MEASURED, NOT ASSERTED: the encoder's own round trip, decoded back through the real decoder.
  {
    const std::vector<std::int16_t> roundTrip = decodeSpuAdpcm(encoded.blocks);
    double signal = 0.0;
    double noise = 0.0;
    const std::size_t count = std::min(pcm.size(), roundTrip.size());
    for (std::size_t i = 0; i < count; ++i) {
      const double value = static_cast<double>(pcm[i]);
      const double error = value - static_cast<double>(roundTrip[i]);
      signal += value * value;
      noise += error * error;
    }
    result.snrDb = noise > 0.0 ? 10.0 * std::log10(signal / noise) : 100.0;
  }

  // APPEND AS A NEW SECTION ROW. The cursor rule is the SNES builders': `spuStart` is the section
  // destination plus the byte offset in `samples`, and blocks are 16-byte aligned.
  while (target.samples.size() % 16 != 0) target.samples.push_back(0);
  const std::uint32_t spuStart = target.spuDest + static_cast<std::uint32_t>(target.samples.size());
  target.samples.insert(target.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
  target.sampleSize = static_cast<std::uint32_t>(target.samples.size());

  AkaoArticulation imported = sourceArt;
  // The imported sample's bytes now live in `target.samples` at `imported.spuStart`, not in the target's
  // source ROM/SPC image; clear the source-image location so an arranged export transcodes this row.
  imported.sourceBrrOffset = 0;
  imported.sourceBrrLoop = 0;
  imported.sourceDirSlot = 0xFFFF;
  imported.sourceTuningWord = 0;
  imported.hasSourceTuningWord = false;
  imported.sourceAdsr1 = 0xFF;
  imported.sourceAdsr2 = 0xE0;
  imported.hasSourceAdsr = false;
  imported.spuStart = spuStart;
  imported.spuLoop =
      looped ? spuStart + static_cast<std::uint32_t>(encoded.loopBlock) * 16u : spuStart;
  // The stream is re-encoded at the chip's own rate semantics; the tuning fields already express the
  // source's rate offset (see the header).
  imported.storedRateHz = 44100;

  result.articulation = target.articulations.size();
  target.articulations.push_back(imported);
  target.articulationNames.push_back(name);

  // A PROGRAM FOR IT, so the sequence can name it. -1 picks the first number at or above the old articulation
  // count, which is deterministic and never collides with the builder's own program map.
  int chosen = program;
  if (chosen < 0) chosen = static_cast<int>(result.articulation);
  if (chosen < 0) chosen = 0;
  if (target.programMap.size() <= static_cast<std::size_t>(chosen)) {
    target.programMap.resize(static_cast<std::size_t>(chosen) + 1, -1);
  }
  target.programMap[static_cast<std::size_t>(chosen)] = static_cast<std::int32_t>(result.articulation);

  result.program = chosen;
  result.spuStart = imported.spuStart;
  result.spuLoop = imported.spuLoop;
  result.bytes = encoded.blocks.size();
  result.samples = pcm.size();
  result.looped = looped;
  return result;
}

// =============================================================================
// REPLACING THE BANK INSIDE A PSF IMAGE - see the header for what and why
// =============================================================================

std::array<std::uint32_t, 12> basePitchTableFor(int unityKey, int fineTuneCents) noexcept {
  std::array<std::uint32_t, 12> table{};
  // THE TABLE MUST BE READABLE BY THE DRIVER, WHICH MEANS EVERY ENTRY MUST FIT ITS FIXED-POINT RANGE.
  //
  // A record is plausible when at least 8 of its 12 entries lie in [0x200, 0x10000] (`looksLikeArticulation`),
  // and the reference bank's own records obey that: its lowest unity key is 48, which is exactly the key
  // whose first entry is 0x10000. A DEEP SAMPLE - the NES kick at unity 24, the noise voices at 24..39 -
  // asks for entries up to 0x12492, and the previous fix CLAMPED each one to 0x3FFF. That did not work, and
  // the export proved it: clamping one entry to 0x3FFF leaves every other entry above 0x10000, so record 80
  // (program 80) still failed the sanity test and `AkaoBank::find` validated only 80 of the 128 records the
  // splice wrote. Program 96 (the kick) then wrapped to `96 % 80 = 16` - a pulse - which is the weak kick.
  //
  // The fix scales the WHOLE table by the smallest power of two that brings its largest entry into range,
  // instead of distorting single entries. The semitone ratios inside an octave are exactly preserved; the
  // deepest notes play one or two octaves low, which is what the driver's own arithmetic would do anyway
  // and is the price of a record the driver will read at all.
  for (int c = 0; c < 12; ++c) {
    // table[c] is the rate for the C of the octave that contains the note `c`, and the driver shifts it
    // by whole octaves: PITCH(K) = table[K % 12] * 2^(floor(K/12) - 6). So the target
    // 4096 * 2^((K - unityKey + fine/100)/12) is met when
    //   table[c] = 4096 * 2^((72 + c - unityKey + fine/100)/12),
    // because 72 + c is the note that key 72's own octave position maps to. Truncated, not rounded:
    // the driver's own records are truncated, which is how art 37's second entry is 0x10F3 and not
    // 0x10F4.
    const double semitones = (72.0 + c - unityKey) + fineTuneCents / 100.0;
    const double rate = 4096.0 * std::pow(2.0, semitones / 12.0);
    constexpr double kMinPitchRate = 0x0200;
    const double floored = std::max(rate, kMinPitchRate);
    table[static_cast<std::size_t>(c)] = static_cast<std::uint32_t>(floored);
  }
  std::uint32_t widest = 0;
  for (const std::uint32_t v : table) widest = std::max(widest, v);
  constexpr std::uint32_t kMaxPitchEntry = 0x10000;  // the sanity window's own ceiling
  if (widest > kMaxPitchEntry) {
    int shift = 0;
    while ((widest >> shift) > kMaxPitchEntry) ++shift;
    for (std::uint32_t& v : table) v >>= shift;
  }
  for (std::uint32_t& v : table) {
    v = std::clamp(v, 0x0200u, kMaxPitchEntry);
  }
  return table;
}

namespace {

void writeLe32(std::vector<std::uint8_t>& image, std::size_t at, std::uint32_t v) {
  image[at + 0] = static_cast<std::uint8_t>(v & 0xFF);
  image[at + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  image[at + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  image[at + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

// One 64-byte record, in the format every reader here (and the driver) uses:
//   +0x00 start, +0x04 loop, +0x08 eight ADSR fields, +0x10 twelve base pitches.
void writeArticulationRecord(std::vector<std::uint8_t>& image, std::size_t at,
                             const AkaoArticulation& art, std::uint32_t spuStart, std::uint32_t spuLoop) {
  std::fill(image.begin() + static_cast<std::ptrdiff_t>(at),
            image.begin() + static_cast<std::ptrdiff_t>(at + kArtSize), std::uint8_t{0});
  writeLe32(image, at, spuStart);
  writeLe32(image, at + 4, spuLoop);
  std::memcpy(image.data() + at + 8, art.adsrFields.data(), art.adsrFields.size());
  const std::array<std::uint32_t, 12> pitches = basePitchTableFor(art.unityKey, art.fineTuneCents);
  for (std::size_t c = 0; c < pitches.size(); ++c) {
    writeLe32(image, at + 0x10 + 4 * c, pitches[c]);
  }
}

// The reference's own ceiling on a collection's record count: the primary table is 128 records, and
// image 0x156000..0x158000 is exactly that. Used to bound the zeroing, never to index a record.
constexpr std::size_t kMaxRecordsInTable = 128;

}  // namespace

bool replaceBankInImage(std::vector<std::uint8_t>& image, const AkaoBank& bank, BankSplice* out,
                        std::string* error) {
  const auto fail = [error](const std::string& why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (bank.samples.empty() || bank.articulations.empty()) {
    return fail("replaceBankInImage: the replacement bank has no samples or no articulations");
  }
  const auto host = AkaoBank::find(image);
  if (!host) {
    return fail("replaceBankInImage: the image carries no sample bank to replace");
  }
  const std::size_t samplesAt = host->sampleOffsetInImage;
  const std::size_t tableAt = host->articulationTableOffsetInImage;
  const std::size_t sampleRoom = host->sampleSize;
  if (tableAt == 0 || tableAt + kArtSize > image.size()) {
    return fail("replaceBankInImage: the host image's articulation table could not be located");
  }
  // The section keeps its own sixteen zero bytes, and the bank's first sample goes after them.
  constexpr std::size_t kZeroMarker = 0x10;
  if (kZeroMarker + bank.samples.size() > sampleRoom) {
    return fail("replaceBankInImage: the replacement bank needs " +
                std::to_string(kZeroMarker + bank.samples.size()) +
                " byte(s) of the host's sample section, which holds " + std::to_string(sampleRoom));
  }

  // WHICH RECORDS. `records` is indexed by the PROGRAM the driver will be handed, which is what makes
  // index == program true for the driver AND `program % records.size()` true for this project's own
  // Player reading the same file - the two agree because every program below the count maps to itself.
  std::vector<const AkaoArticulation*> records;
  const std::size_t programSpan = std::max<std::size_t>(bank.programMap.size(), bank.articulations.size());
  records.reserve(programSpan);
  for (std::size_t p = 0; p < programSpan; ++p) {
    records.push_back(&bank.articulations[bank.articulationForProgram(static_cast<std::int32_t>(p))]);
  }
  if (records.size() > kMaxRecordsInTable) {
    return fail("replaceBankInImage: " + std::to_string(records.size()) +
                " records do not fit the host's " + std::to_string(kMaxRecordsInTable) +
                "-record table");
  }
  if (tableAt + records.size() * kArtSize > image.size()) {
    return fail("replaceBankInImage: the record table would run past the end of the image");
  }

  // THE ADDRESS SHIFT. Bank byte i is SPU `bank.spuDest + i`; it is written at the image byte that the
  // host's destination maps to, sixteen bytes past the marker.
  const std::uint32_t newBase = host->spuDest + static_cast<std::uint32_t>(kZeroMarker);
  const std::int64_t delta = static_cast<std::int64_t>(newBase) - static_cast<std::int64_t>(bank.spuDest);
  const auto shiftAddress = [delta](std::uint32_t a) -> std::uint32_t {
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(a) + delta);
  };

  // THE RECORD WINDOW IS A FIXED 128-RECORD STRUCTURE THE HOST DRIVER USES AS-IS. A converted export that
  // names fewer programs than the host table holds must NOT leave the tail zeroed: measured through the
  // export oracle, a converted 106 Force Your Way (17 records) exported with a zeroed tail crashed the real
  // FF7 driver with "BREAK!" 0.18 s in, while the same file with the host's own tail records played
  // normally (78 key-ons in 5 s, 13 voices in ENVX). The tail is captured here, BEFORE the sample clear -
  // the FF7 art table sits INSIDE the sample section's declared range, which the clear below zeroes - and
  // restored after our own records are written.
  const std::size_t windowEnd =
      std::min<std::size_t>(tableAt + kMaxRecordsInTable * kArtSize, image.size());
  const std::vector<std::uint8_t> hostRecords(
      image.begin() + static_cast<std::ptrdiff_t>(tableAt),
      image.begin() + static_cast<std::ptrdiff_t>(windowEnd));

  // 1. the samples: the whole host section is cleared first, so nothing of the bank being replaced can
  // be reached by any address.
  std::fill(image.begin() + static_cast<std::ptrdiff_t>(samplesAt),
            image.begin() + static_cast<std::ptrdiff_t>(samplesAt + sampleRoom), std::uint8_t{0});
  std::copy(bank.samples.begin(), bank.samples.end(),
            image.begin() + static_cast<std::ptrdiff_t>(samplesAt + kZeroMarker));

  // 2. the records we have, then the HOST's own records for the entries the export does not name.
  for (std::size_t p = 0; p < records.size(); ++p) {
    const AkaoArticulation& art = *records[p];
    writeArticulationRecord(image, tableAt + p * kArtSize, art, shiftAddress(art.spuStart),
                            shiftAddress(art.spuLoop));
  }
  const std::size_t writtenBytes = records.size() * kArtSize;
  if (tableAt + writtenBytes < windowEnd) {
    std::copy(hostRecords.begin() + static_cast<std::ptrdiff_t>(writtenBytes), hostRecords.end(),
              image.begin() + static_cast<std::ptrdiff_t>(tableAt + writtenBytes));
  }

  if (out != nullptr) {
    out->sampleImageOffset = static_cast<std::uint32_t>(samplesAt + kZeroMarker);
    out->sampleBytes = bank.samples.size();
    out->recordsWritten = records.size();
    out->spuDest = newBase;
    out->tableImageOffset = static_cast<std::uint32_t>(tableAt);
  }
  return true;
}

AkaoBank compactBankForExport(const AkaoBank& bank, std::size_t programs) {
  AkaoBank out;
  if (programs == 0 || programs > kMaxRecordsInTable || bank.articulations.empty() ||
      bank.samples.empty()) {
    return out;
  }
  // THE USER'S TRADE FOR THE FF7 HOST-IMAGE EXPORT (the user, 2026-10-22: "On PS1 and PS2 though it
  // should be used as a sample that eats the aram budget. And the long loop point needs to be found if
  // used as a sample."). This function is the PS1 export's bank builder -- the UI's `psfBankRewrite`
  // passes its result to `replaceBankInImage` -- and there is no driver-side streaming on the
  // PlayStation, so the backup-noise row must become a REAL looping sample here. The transform lives in
  // `streamed_sample_animation.cpp` (one implementation for every target); a bank with no streamed row
  // is copied through unchanged, which is what keeps every existing export byte-identical.
  const AkaoBank* source = &bank;
  StreamedSampleExportPlan streamedPlan;
  if (!bank.streamedSamples.empty()) {
    streamedPlan = buildStreamedSampleExportPlan(bank, StreamedSampleExportTarget::PlayStation1);
    source = &streamedPlan.bank;
  }
  // EVERYTHING EXCEPT THE ARTICULATION TABLE TRAVELS UNCHANGED. The samples are the imported bank itself,
  // not a selection: the export's job is to carry the samples, and a program the sequence never names is
  // unreachable in the file anyway.
  out = *source;
  out.articulations.clear();
  out.articulationNames.clear();
  out.programMap.assign(programs, -1);
  std::vector<int> oldToNew(source->articulations.size(), -1);
  for (std::size_t p = 0; p < programs; ++p) {
    const std::size_t old = source->articulationForProgram(static_cast<std::int32_t>(p));
    if (old >= oldToNew.size()) return AkaoBank{};
    int& mapped = oldToNew[old];
    if (mapped < 0) {
      mapped = static_cast<int>(out.articulations.size());
      out.articulations.push_back(source->articulations[old]);
      out.articulationNames.push_back(old < source->articulationNames.size()
                                          ? source->articulationNames[old]
                                          : std::string());
    }
    out.programMap[p] = mapped;
  }
  return out;
}

std::shared_ptr<const AkaoBank> bankForBridgedAkao(const AkaoBank& source,
                                                   bool normalizeLowDrumUnityTo60) {
  auto copy = std::make_shared<AkaoBank>(source);
  const std::size_t count = copy->articulations.size();
  copy->programMap.resize(count);
  for (std::size_t i = 0; i < count; ++i) {
    copy->programMap[i] = static_cast<std::int32_t>(i);
    if (normalizeLowDrumUnityTo60 && copy->articulations[i].drumUnityKey >= 0) {
      const int shift = 60 - copy->articulations[i].drumUnityKey;
      copy->articulations[i].unityKey =
          std::clamp(copy->articulations[i].unityKey + shift, 0, 127);
      copy->articulations[i].drumUnityKey = 60;
    }
  }
  copy->programMapIsSourceDialect = false;
  return copy;
}

// =============================================================================
// FIT A BANK INTO A TARGET'S SAMPLE-RAM BUDGET (see akako_bank.h; plan 122 §122.2.8's ff9 trim)
// =============================================================================
namespace {

// One articulation's place in the bank's sample image, BEFORE the fit.
struct FitArticulationSlot {
  const AkaoSampleCollection* section = nullptr;  // null = the primary/merged section
  std::uint32_t rel = 0;                          // byte offset inside that section
  std::uint32_t extent = 0;                       // to the next distinct sample start, or section end
  bool valid = false;
};

const std::vector<std::uint8_t>& fitSectionSamples(const AkaoBank& bank,
                                                   const AkaoSampleCollection* section) noexcept {
  return section != nullptr ? section->samples : bank.samples;
}

std::uint32_t fitAlign16(std::uint32_t value) noexcept { return (value + 15u) & ~15u; }

}  // namespace

AkaoBank fitBankToSampleBudget(const AkaoBank& bank, const codec::akao::Sequence& sequence,
                               std::size_t sampleBudgetBytes, BankFitReport* out) {
  BankFitReport report;
  report.sampleBudgetBytes = sampleBudgetBytes;
  report.sampleBytesBefore = bank.samples.size();
  report.sampleBytesAfter = bank.samples.size();
  report.artsBefore = bank.articulations.size();
  report.artsAfter = bank.articulations.size();
  if (sampleBudgetBytes == 0 || bank.samples.empty() || bank.articulations.empty()) {
    if (out != nullptr) *out = std::move(report);
    return bank;
  }
  const std::size_t artCount = bank.articulations.size();

  // ---- 1. THE SONG'S PROGRAM USE, exactly as the Player and the target driver resolve it ----------
  // A track starts on program 0; an `0xA1` sets its program; a note sounds whatever is in force. The
  // sounding program is what a trimmed bank must keep, not "every program the bank lists".
  std::vector<std::size_t> usage(artCount, 0);
  std::set<int> usedPrograms;
  for (const codec::akao::Track& track : sequence.tracks) {
    int program = 0;
    for (const codec::akao::Event& event : track.events) {
      if (event.opcode == 0xA1) {
        program = event.operandBytes > 0 ? static_cast<int>(event.raw[0]) : event.operand;
        usedPrograms.insert(program);
        continue;
      }
      if (event.category != codec::akao::Category::Note) continue;
      usedPrograms.insert(program);
      const std::size_t art = bank.articulationForProgram(program);
      if (art < usage.size()) ++usage[art];
    }
  }

  // ---- 2. EACH ARTICULATION'S SAMPLE EXTENT; shared samples are one slot --------------------------
  // The bank has no per-articulation length field: an articulation's bytes run to the next DISTINCT
  // start in its own section (or the section's end). That is the same rule the ARAM meter charges by,
  // so a key-split bank's shared sample is copied once.
  std::vector<FitArticulationSlot> slots(artCount);
  std::map<std::pair<const AkaoSampleCollection*, std::uint32_t>, std::uint32_t> extentBySlot;
  for (std::size_t i = 0; i < artCount; ++i) {
    const AkaoArticulation& art = bank.articulations[i];
    const AkaoSampleCollection* section = bank.collectionForArticulation(i);
    const std::uint32_t dest = section != nullptr ? section->spuDest : bank.spuDest;
    const std::uint32_t size = section != nullptr ? section->sampleSize : bank.sampleSize;
    const std::vector<std::uint8_t>& bytes = fitSectionSamples(bank, section);
    if (art.spuStart < dest || art.spuStart - dest >= size) continue;  // no sample of its own
    const std::uint32_t rel = art.spuStart - dest;
    const std::size_t available = bytes.size() > rel ? bytes.size() - rel : 0;
    std::uint32_t extent = size - rel;
    if (available > 0 && static_cast<std::size_t>(extent) > available) {
      extent = static_cast<std::uint32_t>(available);
    }
    for (std::size_t j = 0; j < artCount; ++j) {
      if (j == i) continue;
      if (bank.collectionForArticulation(j) != section) continue;
      const std::uint32_t other = bank.articulations[j].spuStart;
      if (other <= art.spuStart || other < dest || other - dest >= size) continue;
      const std::uint32_t delta = other - art.spuStart;
      if (delta < extent) extent = delta;
    }
    if (extent == 0) continue;
    slots[i] = FitArticulationSlot{section, rel, extent, true};
    extentBySlot[{section, art.spuStart}] = extent;
  }

  // ---- 3. KEEP THE USED ARTS; THEN TRIM THE LEAST-USED UNTIL THE BYTES FIT ------------------------
  std::vector<bool> keep(artCount, false);
  std::size_t usedArts = 0;
  for (std::size_t i = 0; i < artCount; ++i) {
    if (usage[i] > 0) {
      keep[i] = true;
      ++usedArts;
    }
  }
  if (usedArts == 0) {
    // NO NOTES AT ALL: keep one row so the collection is well formed (the writers refuse an empty
    // articulation list). There is no music to trim, so this is the honest minimum, not a filter of a
    // real song.
    keep[0] = true;
    usedArts = 1;
  }
  std::size_t keptCount = usedArts;

  const auto fittedSampleBytes = [&](const std::vector<bool>& mask) {
    std::size_t bytes = 0;
    std::map<std::pair<const AkaoSampleCollection*, std::uint32_t>, bool> counted;
    for (std::size_t i = 0; i < artCount; ++i) {
      if (!mask[i] || !slots[i].valid) continue;
      const std::pair<const AkaoSampleCollection*, std::uint32_t> key{
          slots[i].section, bank.articulations[i].spuStart};
      if (!counted.emplace(key, true).second) continue;
      const auto extent = extentBySlot.find(key);
      if (extent != extentBySlot.end()) {
        bytes += static_cast<std::size_t>(fitAlign16(extent->second));
      }
    }
    return bytes;
  };

  std::size_t fittedBytes = fittedSampleBytes(keep);
  std::vector<std::size_t> dropOrder;
  dropOrder.reserve(keptCount);
  for (std::size_t i = 0; i < artCount; ++i) {
    if (keep[i]) dropOrder.push_back(i);
  }
  std::sort(dropOrder.begin(), dropOrder.end(), [&usage](std::size_t a, std::size_t b) {
    if (usage[a] != usage[b]) return usage[a] < usage[b];
    return a < b;
  });
  std::size_t nextDrop = 0;
  while (fittedBytes > sampleBudgetBytes && keptCount > 1 && nextDrop < dropOrder.size()) {
    const std::size_t candidate = dropOrder[nextDrop++];
    if (!keep[candidate]) continue;
    keep[candidate] = false;
    --keptCount;
    fittedBytes = fittedSampleBytes(keep);
  }

  // ---- 4. WHAT WAS LOST, COUNTED AGAINST THE SONG -------------------------------------------------
  std::vector<std::size_t> keptOrder;
  keptOrder.reserve(keptCount);
  for (std::size_t i = 0; i < artCount; ++i) {
    if (keep[i]) keptOrder.push_back(i);
  }
  std::vector<int> oldToNew(artCount, -1);
  for (std::size_t newIndex = 0; newIndex < keptOrder.size(); ++newIndex) {
    oldToNew[keptOrder[newIndex]] = static_cast<int>(newIndex);
  }
  // The nearest kept articulation (by original index; the lower index wins a tie) is the replacement.
  std::vector<int> replacement(artCount, -1);
  for (std::size_t i = 0; i < artCount; ++i) {
    if (keep[i]) {
      replacement[i] = static_cast<int>(i);
      continue;
    }
    int best = -1;
    std::size_t bestDistance = 0;
    for (const std::size_t candidate : keptOrder) {
      const long long difference = static_cast<long long>(candidate) - static_cast<long long>(i);
      const std::size_t distance =
          static_cast<std::size_t>(difference < 0 ? -difference : difference);
      if (best < 0 || distance < bestDistance) {
        best = static_cast<int>(candidate);
        bestDistance = distance;
      }
    }
    replacement[i] = best;
  }
  for (std::size_t i = 0; i < artCount; ++i) {
    if (keep[i]) continue;
    if (usage[i] > 0) {
      ++report.usedArticulationsDropped;
      report.notesRepointed += static_cast<int>(usage[i]);
    } else {
      ++report.unusedArticulationsDropped;
    }
  }

  // ---- 5. REBUILD THE SAMPLE SECTION AND THE ARTICULATION LIST ------------------------------------
  AkaoBank fitted = bank;
  fitted.samples.clear();
  fitted.articulations.clear();
  fitted.articulationNames.clear();
  fitted.collections.clear();  // the fitted bank is ONE section, which is what the V3 collection writes
  fitted.spuDest = bank.spuDest;
  fitted.sampleOffsetInImage = 0;
  fitted.articulationTableOffsetInImage = 0;
  fitted.percussionRows = 0;
  fitted.percussionFirstRow = 0;
  std::map<std::pair<const AkaoSampleCollection*, std::uint32_t>, std::uint32_t> newStarts;
  for (const std::size_t oldArt : keptOrder) {
    AkaoArticulation art = bank.articulations[oldArt];
    const FitArticulationSlot& slot = slots[oldArt];
    if (slot.valid) {
      const std::pair<const AkaoSampleCollection*, std::uint32_t> key{
          slot.section, bank.articulations[oldArt].spuStart};
      auto found = newStarts.find(key);
      if (found == newStarts.end()) {
        const std::vector<std::uint8_t>& bytes = fitSectionSamples(bank, slot.section);
        const std::size_t available = bytes.size() > slot.rel ? bytes.size() - slot.rel : 0;
        const std::size_t length =
            std::min<std::size_t>(static_cast<std::size_t>(slot.extent), available);
        const std::uint32_t offset =
            fitAlign16(static_cast<std::uint32_t>(fitted.samples.size()));
        if (fitted.samples.size() < offset) fitted.samples.resize(offset, 0);
        if (length > 0) {
          fitted.samples.insert(
              fitted.samples.end(),
              bytes.begin() + static_cast<std::ptrdiff_t>(slot.rel),
              bytes.begin() + static_cast<std::ptrdiff_t>(slot.rel + length));
        }
        while (fitted.samples.size() % 16u != 0) fitted.samples.push_back(0);
        report.largestKeptSampleBytes =
            std::max(report.largestKeptSampleBytes,
                     static_cast<std::size_t>(fitAlign16(slot.extent)));
        const std::uint32_t start = fitted.spuDest + offset;
        found = newStarts.emplace(key, start).first;
      }
      std::uint32_t loopDelta = art.spuLoop > art.spuStart ? art.spuLoop - art.spuStart : 0;
      if (static_cast<std::size_t>(loopDelta) >= slot.extent) loopDelta = 0;
      art.spuStart = found->second;
      art.spuLoop = found->second + loopDelta;
    } else {
      art.spuStart = fitted.spuDest;
      art.spuLoop = fitted.spuDest;
    }
    // AN OCTAVE COPY NAMES ITS BASE ROW BY INDEX; the base row may have been dropped, so follow it
    // through the same replacement map rather than leaving a dangling index.
    if (art.octaveCopyOf >= 0 && static_cast<std::size_t>(art.octaveCopyOf) < artCount) {
      const int base = replacement[static_cast<std::size_t>(art.octaveCopyOf)];
      const int newBase =
          base >= 0 ? oldToNew[static_cast<std::size_t>(base)] : -1;
      art.octaveCopyOf = static_cast<std::int16_t>(newBase);
    }
    if (art.percussionIndex >= 0) {
      if (fitted.percussionRows == 0) fitted.percussionFirstRow = fitted.articulations.size();
      ++fitted.percussionRows;
    }
    fitted.articulations.push_back(art);
    fitted.articulationNames.push_back(bank.nameForArticulation(oldArt));
  }
  fitted.sampleSize = static_cast<std::uint32_t>(fitted.samples.size());

  // ---- 6. THE PROGRAM MAP: EVERY PROGRAM 0..255 SELECTS WHAT IT SELECTED BEFORE, OR THE REPLACEMENT --
  // A `0xA1` operand is one byte, so 0..255 is the target's whole program space. Keeping the map complete
  // is what re-points a dropped articulation WITHOUT rewriting the song's bytes: the exported sequence
  // stays the song, and the fitted bank carries the redirection.
  fitted.programMap.assign(256, -1);
  fitted.programMapIsPerSong = false;
  std::vector<int> inverse(fitted.articulations.size(), -1);
  for (int program = 0; program < 256; ++program) {
    const std::size_t oldArt = bank.articulationForProgram(program);
    if (oldArt >= artCount) continue;
    const int viaReplacement = replacement[oldArt];
    if (viaReplacement < 0) continue;
    const int newIndex = oldToNew[static_cast<std::size_t>(viaReplacement)];
    if (newIndex < 0) continue;
    fitted.programMap[static_cast<std::size_t>(program)] = newIndex;
    if (inverse[static_cast<std::size_t>(newIndex)] < 0) {
      inverse[static_cast<std::size_t>(newIndex)] = program;
    }
  }
  for (const int program : usedPrograms) {
    if (program < 0 || program > 255) continue;
    const std::size_t oldArt = bank.articulationForProgram(program);
    if (oldArt >= artCount || keep[oldArt]) continue;  // this program's articulation survived whole
    const int viaReplacement = replacement[oldArt];
    if (viaReplacement < 0) continue;
    const int newIndex = oldToNew[static_cast<std::size_t>(viaReplacement)];
    if (newIndex < 0) continue;
    ++report.programsRemapped;
    report.droppedPrograms.emplace_back(program, newIndex);
  }

  // ---- 7. THE LEDGER LINES THE EXPORT DIALOG SHOWS ------------------------------------------------
  report.sampleBytesAfter = fitted.samples.size();
  report.artsAfter = fitted.articulations.size();
  const auto line = [&report](std::string text) {
    report.diagnostics.push_back(std::move(text));
  };
  if (report.trimmed() || !report.fits()) {
    line("bank fit: sample section " + std::to_string(report.sampleBytesBefore) + " -> " +
         std::to_string(report.sampleBytesAfter) + " B against the " +
         std::to_string(report.sampleBudgetBytes) + "-byte usable profile; articulations " +
         std::to_string(report.artsBefore) + " -> " + std::to_string(report.artsAfter));
  }
  if (report.unusedArticulationsDropped > 0) {
    line("bank fit: dropped " + std::to_string(report.unusedArticulationsDropped) +
         " articulation(s) the song's notes never address (no audible change)");
  }
  if (report.usedArticulationsDropped > 0) {
    line("bank fit: still over budget with the used set, dropped " +
         std::to_string(report.usedArticulationsDropped) + " least-used articulation(s); " +
         std::to_string(report.notesRepointed) +
         " note(s) now sound the nearest kept sample (timbre change) and " +
         std::to_string(report.programsRemapped) +
         " program number(s) are re-pointed in the fitted bank");
  }
  if (!report.fits() && report.sampleBytesAfter > 0) {
    line("bank fit: STILL OVER BUDGET: " + std::to_string(report.sampleBytesAfter) + " B > " +
         std::to_string(report.sampleBudgetBytes) + " B even after keeping " +
         std::to_string(report.artsAfter) +
         " articulation(s); this target cannot hold the song's samples");
  }
  if (out != nullptr) *out = std::move(report);
  return fitted;
}

// THE FF4 TUNING BYTE LAW, SHARED WITH THE SNAPSHOT BANK (snes_auto_bank.cpp's `buildFf4SpcBankForImport`).
// The driver keeps one tuning byte per instrument slot in ARAM `$FF40 + slot` (its `$0F13` ProgramChange
// reads `!$FF00+Y` with Y = the `0xDB` operand), and every snapshot carries that page - which is what makes
// a lone `.spc` tunable without its cartridge. The law itself is the bank's own `ff4Tuning` (VGMTrans'
// reading, byte < 0x80 scales up from 1, byte >= 0x80 divides by 256), kept file-local there.
void ff4TuningByteToUnity(std::uint8_t tuningByte, int& unityKey, int& fineTuneCents) noexcept {
  ff4Tuning(tuningByte, unityKey, fineTuneCents);
}

}  // namespace akseq::play

