// Akao Sequencer — the second sample collection: found by shape, identified by overlap, merged, and
// uploaded over the first.
//
// The mechanism this pins is documented in `akao_bank.h` and was established by measurement, not by
// reading: the FF7 image holds TWO sample sections, the reference's own loader for the second one is
// commented out so it never loads it either, and because the two sections OVERLAP in SPU RAM the
// same articulation address means different sample bytes depending on which was uploaded last. That
// overlap is why One-Winged Angel has no choir: collection 1's arts 53..58 are two-block stubs and
// collection 2's are the six choirs.
//
// WHY IT IS SYNTHETIC. A test that needs `FF7PSF` to run is weaker than one that does not, and the
// rules being pinned here - the derivation, the merge, the no-growth rule, the upload order - are
// properties of the READER, not of one song. So the image is built here, with two sections whose
// address ranges deliberately overlap the way the real ones do, and everything is checked against
// bytes this file placed itself. The real image is verified separately, by comparing captured SPU RAM
// against the image (`scratch/mml_c2_verify.py`, `scratch/mml_choir_base.py`) and by the render A/B
// in a4e2e61.
//
// =============================================================================
// WHAT THIS TEST DOES NOT CATCH
// =============================================================================
//
// Measured against what it actually exercises, not assumed - the house style set by
// tests/vibrato_rate.cpp, which records both the anchor it pins and the wiring it cannot see:
//
//   1. IT DOES NOT TEST THE REAL OFFSETS. It says nothing about where collection 2 lives in FF7. A
//      reader that found collection 2 at the wrong image offset would pass every check here. That is
//      what the captured-RAM byte comparison and the render numbers are for.
//   2. IT DOES NOT CATCH THE `+0x800` FRAME ERROR, and that is deliberate: the reader is structural,
//      so a whole-image frame shift moves both sections and their headers together and the result is
//      IDENTICAL. A test cannot catch a class of error the design has removed, and claiming otherwise
//      would be the more dangerous statement.
//   3. IT DOES NOT TEST THE `sample_num` CUMULATIVE OFFSET RULE from `mapSampleCollections`. Cetra
//      addresses samples by ABSOLUTE SPU ADDRESS from the art record, not by an index into a
//      concatenated sample list, so there is no counterpart to test. Recorded because the reference
//      states it and a reader of this file should know it was considered and not forgotten.
//   4. IT DOES NOT TEST AUDIBILITY, the SPU decode, `adsrFromFields` or `pitchFor`. It tests the
//      reader's discovery, identification, merge and upload, and nothing downstream of the RAM.
//   5. IT DOES NOT PIN `headerAt`'s DESTINATION AND SIZE WINDOWS. A change that widened them would
//      still admit the synthetic sections here; only the fixture set would notice.
//   6. IT DOES NOT TEST MORE THAN TWO SECTIONS. The cap is four; a three-section image constructs
//      fine but its merge order has no measured case behind it, so it is not asserted.

#include <cstdint>
#include <cstdio>
#include <optional>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "akseq/play/akao_bank.h"
#include "test_harness.h"

namespace {

using akseq::chip::spu::Ram;
using akseq::play::AkaoBank;

// The synthetic layout. Both destinations are 8-byte aligned, both sections are 0x10000 bytes (inside
// the reader's [0x10000, 0x80000] window), and the address ranges OVERLAP - which they must, or a
// record could not be valid for both sections and the byte-equality identification could not fire.
constexpr std::uint32_t kPrimaryHeaderAt = 0x0000;
constexpr std::uint32_t kPrimaryDest = 0x1000;      // valid records: 0x1000..0x11000
constexpr std::uint32_t kSecondaryHeaderAt = 0x20000;
constexpr std::uint32_t kSecondaryDest = 0x8000;    // valid records: 0x8000..0x18000
constexpr std::uint32_t kSectionSize = 0x10000;
constexpr std::uint32_t kArtSize = 0x40;
constexpr std::size_t kPrimaryRecords = 12;
constexpr std::size_t kExtraRealRecords = 4;
// The primary's records are at 0x8000 + i*0x20, so index 10 is 0x8140 and index 11 is 0x8160. The
// extra collection's FIRST record is a byte-for-byte copy of index 10 - that copy is the whole
// identification mechanism - and its second record names a different address, which is how the
// override is observed rather than merely asserted.
constexpr std::uint32_t kPrimaryStart = 0x8000;
constexpr std::uint32_t kPrimaryStep = 0x20;
constexpr std::size_t kAnchorIndex = 10;
constexpr std::uint32_t kExtraSecondStart = 0xB000;
// The samples are one repeated byte so that which section owns a RAM address is a one-byte question.
constexpr std::uint8_t kPrimaryFill = 0xAA;
constexpr std::uint8_t kSecondaryFill = 0xBB;

void putLe32(std::vector<std::uint8_t>& image, std::size_t off, std::uint32_t value) {
  image[off + 0] = static_cast<std::uint8_t>(value & 0xFF);
  image[off + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  image[off + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  image[off + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

// One 64-byte articulation record in the shape both real collections use: start, loop, eight ADSR
// fields with a clean sustain-level byte, then the twelve per-note base pitches (0x1000, the value
// the real image uses, which reads as "plays at its own rate").
void putRecord(std::vector<std::uint8_t>& image, std::size_t off, std::uint32_t start) {
  putLe32(image, off + 0x00, start);
  putLe32(image, off + 0x04, start + 0x10);
  const std::uint8_t adsr[8] = {0x00, 0x0F, 0x0F, 0x7F, 0x05, 0x01, 0x03, 0x03};
  for (std::size_t i = 0; i < 8; ++i) image[off + 0x08 + i] = adsr[i];
  for (std::size_t i = 0; i < 12; ++i) putLe32(image, off + 0x10 + 4 * i, 0x1000);
}

struct Options {
  bool includeSecondary = true;
  // Make primary index 7 an identical copy of the anchor, so the extra collection's first record
  // matches TWO primary records. The reader must refuse to place it.
  bool duplicateAnchor = false;
  // Corrupt the sixteen zero bytes a section must begin with.
  bool breakZeroPad = false;
};

std::vector<std::uint8_t> buildImage(const Options& options) {
  std::vector<std::uint8_t> image(0x31000, 0);

  // --- section 1: the primary ---
  putLe32(image, kPrimaryHeaderAt, kPrimaryDest);
  putLe32(image, kPrimaryHeaderAt + 4, kSectionSize);
  const std::size_t primarySamples = kPrimaryHeaderAt + 0x10;
  for (std::uint32_t i = 0; i < kSectionSize; ++i) image[primarySamples + i] = kPrimaryFill;
  // THE SIXTEEN ZERO BYTES ARE THE FIRST SIXTEEN BYTES OF THE SAMPLE DATA, not a gap before it - in
  // the real image collection 2's section begins 00 00 ... 00 and then the choir, and this is the
  // documented marker that a sample section starts here. Zeroing them is therefore part of building a
  // section, and `breakZeroPad` below corrupts it.
  for (std::size_t i = 0; i < 16; ++i) image[primarySamples + i] = 0;
  const std::size_t primaryTable = primarySamples + kSectionSize;
  for (std::size_t i = 0; i < kPrimaryRecords; ++i) {
    putRecord(image, primaryTable + i * kArtSize,
              kPrimaryStart + static_cast<std::uint32_t>(i) * kPrimaryStep);
  }
  if (options.duplicateAnchor) {
    // A second primary record identical to the anchor: the extra collection's first record now
    // matches two records, so its id is ambiguous and it must be rejected rather than guessed at.
    const std::size_t anchor = primaryTable + kAnchorIndex * kArtSize;
    const std::size_t clone = primaryTable + 7 * kArtSize;
    for (std::size_t i = 0; i < kArtSize; ++i) image[clone + i] = image[anchor + i];
  }
  if (options.breakZeroPad) image[primarySamples + 3] = 0x01;

  if (!options.includeSecondary) return image;

  // --- section 2: the extra collection, whose first record is a copy of the primary's anchor ---
  putLe32(image, kSecondaryHeaderAt, kSecondaryDest);
  putLe32(image, kSecondaryHeaderAt + 4, kSectionSize);
  const std::size_t secondarySamples = kSecondaryHeaderAt + 0x10;
  for (std::uint32_t i = 0; i < kSectionSize; ++i) image[secondarySamples + i] = kSecondaryFill;
  for (std::size_t i = 0; i < 16; ++i) image[secondarySamples + i] = 0;
  const std::size_t secondaryTable = secondarySamples + kSectionSize;
  putRecord(image, secondaryTable + 0 * kArtSize, kPrimaryStart + kAnchorIndex * kPrimaryStep);
  putRecord(image, secondaryTable + 1 * kArtSize, kExtraSecondStart);
  putRecord(image, secondaryTable + 2 * kArtSize, kExtraSecondStart + 0x1000);
  putRecord(image, secondaryTable + 3 * kArtSize, kExtraSecondStart + 0x2000);
  // A FIFTH RECORD OF ALL ZEROS, exactly as the real collection has records 6..74. It must STOP the
  // run rather than be merged, because `spuStart` 0 would point a voice at SPU address 0.
  for (std::size_t i = 0; i < kArtSize; ++i) image[secondaryTable + 4 * kArtSize + i] = 0;
  return image;
}

}  // namespace

int main() {
  std::printf("test_akao_bank_collections: two sample sections, by shape and by overlap\n");

  // ---------------------------------------------------------------------------------------------
  // 1. Two collections, both found by shape, and the second one's id DERIVED from the bytes.
  // ---------------------------------------------------------------------------------------------
  const std::vector<std::uint8_t> image = buildImage({});
  const std::optional<AkaoBank> found = AkaoBank::find(image);
  AKSEQ_CHECK(found.has_value());
  if (!found.has_value()) {
    std::printf("  nothing found at all - the synthetic image is not in the shape the reader expects\n");
    return akseq::chip::test::finish("test_akao_bank_collections");
  }
  const AkaoBank& bank = *found;
  AKSEQ_CHECK_EQ(bank.collections.size(), 2u);
  AKSEQ_CHECK_EQ(bank.articulations.size(), kPrimaryRecords);

  if (bank.collections.size() == 2) {
    const auto& primary = bank.collections[0];
    const auto& extra = bank.collections[1];
    AKSEQ_CHECK_EQ(primary.spuDest, kPrimaryDest);
    AKSEQ_CHECK_EQ(primary.sampleOffsetInImage, static_cast<std::uint32_t>(kPrimaryHeaderAt + 0x10));
    AKSEQ_CHECK_EQ(primary.articulationCount(), kPrimaryRecords);
    AKSEQ_CHECK_EQ(extra.spuDest, kSecondaryDest);
    AKSEQ_CHECK_EQ(extra.sampleOffsetInImage, static_cast<std::uint32_t>(kSecondaryHeaderAt + 0x10));
    AKSEQ_CHECK_EQ(extra.sampleSize, kSectionSize);
    // THE DERIVATION. The reference hard-codes 53 for the real image; here the anchor is index 10, and
    // 10 is what the reader must work out from the record equality alone.
    AKSEQ_CHECK_EQ(extra.startingArtId, static_cast<std::uint32_t>(kAnchorIndex));
    // THE RUN STOPS AT THE FIRST ZERO RECORD - the "six of seventy-five are real" rule. Without it the
    // merge below would take 75 records and overwrite real instruments with `spuStart` 0.
    AKSEQ_CHECK_EQ(extra.articulationCount(), kExtraRealRecords);
    if (extra.articulationCount() == kExtraRealRecords) {
      AKSEQ_CHECK_EQ(extra.articulations[0].spuStart,
                     kPrimaryStart + kAnchorIndex * kPrimaryStep);
      AKSEQ_CHECK_EQ(extra.articulations[1].spuStart, kExtraSecondStart);
    }
  }

  // ---------------------------------------------------------------------------------------------
  // 2. The merge: the later collection WINS for the ids it defines, the earlier is kept elsewhere,
  //    and NOTHING IS GROWN past the primary's end.
  // ---------------------------------------------------------------------------------------------
  if (bank.articulations.size() == kPrimaryRecords) {
    AKSEQ_CHECK_EQ(bank.articulations[0].spuStart, kPrimaryStart);
    AKSEQ_CHECK_EQ(bank.articulations[kAnchorIndex].spuStart,
                   kPrimaryStart + kAnchorIndex * kPrimaryStep);
    // Index 11 comes from the EXTRA collection's second record, which names a different address.
    // Without the merge this would still be the primary's 0x8160.
    AKSEQ_CHECK_EQ(bank.articulations[11].spuStart, kExtraSecondStart);
    // The extra collection has four records but only two of them land inside the primary's 12 ids
    // (10 and 11). Ids 12 and 13 must be DROPPED, not appended: a bank that grew would change
    // `program % articulationCount()` for every song, and the appended records name valid but
    // unrelated samples.
    AKSEQ_CHECK_EQ(bank.articulations.size(), kPrimaryRecords);
  }

  // ---------------------------------------------------------------------------------------------
  // 3. Upload order - the mechanism itself. The two sections overlap in RAM, so the later one owns
  //    the bytes at the addresses both of them name.
  // ---------------------------------------------------------------------------------------------
  Ram ram;
  ram.fill0(0x5A);  // a value neither section uses, so an address never written is obvious
  bank.upload(ram);
  // A primary-only address: 0x2000 is inside section 1 (0x1000..0x11000) and below section 2
  // (0x8000..0x18000), so nothing later can have touched it.
  AKSEQ_CHECK_EQ(ram.read(kPrimaryDest + 0x1000), kPrimaryFill);
  // THE OVERLAP, and this is the mechanism: 0x9000 is inside BOTH sections (0x1000..0x11000 and
  // 0x8000..0x18000), so it must hold the LATER section's byte. If `upload` wrote the primary last,
  // or wrote only one section, this is what fails.
  AKSEQ_CHECK_EQ(ram.read(0x9000), kSecondaryFill);
  AKSEQ_CHECK_EQ(ram.read(kSecondaryDest + 0x10), kSecondaryFill);
  AKSEQ_CHECK_EQ(ram.read(kSecondaryDest + kSectionSize - 1), kSecondaryFill);
  // Past the later section, and past the earlier one too, so untouched.
  AKSEQ_CHECK_EQ(ram.read(kSecondaryDest + kSectionSize + 0x100), 0x5Au);

  // ---------------------------------------------------------------------------------------------
  // 4. NEGATIVE CONTROLS. Each one removes a rule and must change the answer, or the rule is not
  //    being tested by this file.
  // ---------------------------------------------------------------------------------------------
  // (a) ONE section: nothing to merge, and no second collection invented out of the sample data.
  {
    const auto only = AkaoBank::find(buildImage({.includeSecondary = false}));
    AKSEQ_CHECK(only.has_value());
    if (only.has_value()) {
      AKSEQ_CHECK_EQ(only->collections.size(), 1u);
      AKSEQ_CHECK_EQ(only->articulations.size(), kPrimaryRecords);
      AKSEQ_CHECK_EQ(only->articulations[11].spuStart, kPrimaryStart + 11 * kPrimaryStep);
    }
  }
  // (b) AN AMBIGUOUS ID: the extra collection's first record now matches two primary records. A
  //     reader that took the first match, or the last, would place it wrongly; this one must refuse.
  {
    const auto ambiguous = AkaoBank::find(buildImage({.duplicateAnchor = true}));
    AKSEQ_CHECK(ambiguous.has_value());
    if (ambiguous.has_value()) AKSEQ_CHECK_EQ(ambiguous->collections.size(), 1u);
  }
  // (c) A SECTION WITH NO ZERO PADDING is not a section: the sixteen zero bytes are the documented
  //     marker that a sample section begins there, and this is the check that rejects the thousands
  //     of offsets inside sample data itself.
  {
    const auto broken = AkaoBank::find(buildImage({.includeSecondary = false, .breakZeroPad = true}));
    AKSEQ_CHECK(!broken.has_value());
  }
  // (d) AN EMPTY IMAGE, so the reader cannot mistake "no data" for "a bank".
  {
    const std::vector<std::uint8_t> empty;
    AKSEQ_CHECK(!AkaoBank::find(empty).has_value());
  }

  return akseq::chip::test::finish("test_akao_bank_collections");
}
