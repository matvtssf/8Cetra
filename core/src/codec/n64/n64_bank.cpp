// Akao Sequencer — N64 sound banks: the SM64 `.ctl`/`.tbl` parser, program-use resolution, and the
// VADPCM -> PS1-ADPCM transcode (implementation).
//
// THE CONTRACT IS `n64_bank.h`; the format laws are docs/165 §10 (SM64 bank layout), §11 (VADPCM),
// §7 (instruments/key splits/drums/envelope/release), docs/166 §7-§8 (the shared soundfont/ADPCM facts),
// and docs/167 §167.2.5/§167.5 (the transcode pipeline and the exact reused functions).
//
// THIS FILE IS IN TWO HALVES:
//   1. THE PARSER + RESOLVER (`parseSm64Banks`, `collectSm64ProgramUses`) — total, no over-read, every
//      malformed field a named `Result` error. This half has no dependency on the VADPCM decoder.
//   2. THE TRANSCODE (`buildN64Bank`) — decodes the used VADPCM samples (the parallel N2 deliverable
//      `codec::n64::decodeVadpcm`), solves the PSX loop grid, resamples/encodes, converts envelopes by
//      measured time, bakes programs, and enforces the ARAM window.
//
// Everything is a pure function of the bytes handed in: no file I/O, no UI, no globals (docs/83 §2).

#include "akseq/codec/n64/n64_bank.h"

#include "akseq/play/loop_alignment.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

// ===================================================================================================
// byte readers — every read is bounds-checked; the parser never indexes past a span
// ===================================================================================================

[[nodiscard]] bool readU16(std::span<const std::uint8_t> bytes, std::size_t offset,
                           std::uint16_t* out) noexcept {
  if (offset > bytes.size() || bytes.size() - offset < 2) return false;
  *out = static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) |
                                    static_cast<std::uint16_t>(bytes[offset + 1]));
  return true;
}

[[nodiscard]] bool readS16(std::span<const std::uint8_t> bytes, std::size_t offset,
                           std::int16_t* out) noexcept {
  std::uint16_t raw = 0;
  if (!readU16(bytes, offset, &raw)) return false;
  *out = static_cast<std::int16_t>(raw);
  return true;
}

[[nodiscard]] bool readU32(std::span<const std::uint8_t> bytes, std::size_t offset,
                           std::uint32_t* out) noexcept {
  if (offset > bytes.size() || bytes.size() - offset < 4) return false;
  *out = (static_cast<std::uint32_t>(bytes[offset]) << 24) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
         static_cast<std::uint32_t>(bytes[offset + 3]);
  return true;
}

[[nodiscard]] bool readS32(std::span<const std::uint8_t> bytes, std::size_t offset,
                           std::int32_t* out) noexcept {
  std::uint32_t raw = 0;
  if (!readU32(bytes, offset, &raw)) return false;
  *out = static_cast<std::int32_t>(raw);
  return true;
}

// A big-endian IEEE-754 float, as the bank's TunedSample.tuning field is stored (docs/165 §10.4).
[[nodiscard]] bool readF32(std::span<const std::uint8_t> bytes, std::size_t offset, double* out) noexcept {
  std::uint32_t raw = 0;
  if (!readU32(bytes, offset, &raw)) return false;
  float value = 0.0f;
  static_assert(sizeof(value) == sizeof(raw), "32-bit float expected");
  std::memcpy(&value, &raw, sizeof(value));
  *out = static_cast<double>(value);
  return true;
}

[[nodiscard]] bool inRange(std::uint32_t offset, std::uint32_t size, std::uint64_t blobSize) noexcept {
  return static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(size) <= blobSize;
}

[[nodiscard]] std::string hex8(std::uint32_t value) {
  static const char* kDigits = "0123456789ABCDEF";
  std::string out = "0x";
  bool started = false;
  for (int shift = 28; shift >= 0; shift -= 4) {
    const std::uint32_t digit = (value >> shift) & 0xFu;
    if (digit != 0 || started || shift == 0) {
      out.push_back(kDigits[digit]);
      started = true;
    }
  }
  return out;
}

[[nodiscard]] std::string countText(std::uint32_t count, const char* singular, const char* plural) {
  return std::to_string(count) + " " + (count == 1 ? singular : plural);
}

constexpr std::uint32_t kSm64CtlMagic = 1;
constexpr std::uint32_t kSm64TblMagic = 2;
constexpr std::uint32_t kAlSeqFileHeaderWords = 2;  // magic, count
constexpr std::uint32_t kAlSeqDataBytes = 8;        // s32 offset + u32 len
constexpr std::uint32_t kAlSeqHeaderMin = 4;        // magic + count
constexpr std::uint32_t kMaxAlSeqEntries = 256;
constexpr std::uint32_t kBankHeaderBytes = 0x10;
constexpr std::uint32_t kSampleRecordBytes = 0x14;
constexpr std::uint32_t kInstrumentBytes = 0x20;
constexpr std::uint32_t kDrumBytes = 0x10;
constexpr std::uint32_t kEnvelopeRecordBytes = 4;
constexpr std::uint32_t kMaxEnvelopePoints = 64;
constexpr std::int32_t kMaxBookOrder = 8;
constexpr std::int32_t kMaxBookPredictors = 64;
constexpr std::uint32_t kVadpcmFrameBytes = 9;
constexpr std::uint32_t kVadpcmFrameSamples = 16;

// The ALSeqFile header (docs/165 §2.3, `include/PR/libaudio.h:6-47`): s16 magic; s16 count; then
// count * {s32 offset; u32 len}, header padded to 16 bytes by the producer. The stored offsets are
// relative to the blob start (already 32-bit file offsets in a ROM slice read from offset 0).
struct AlSeqEntry {
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

struct AlSeqHeader {
  std::uint32_t magic = 0;
  std::uint32_t count = 0;
  std::uint32_t headerSize = 0;
  std::vector<AlSeqEntry> entries;
};

[[nodiscard]] Result<AlSeqHeader> parseAlSeqFile(std::span<const std::uint8_t> blob,
                                                 std::uint32_t expectedMagic, const char* label) {
  Result<AlSeqHeader> result;
  if (blob.size() < kAlSeqHeaderMin) {
    result.error = Error{Code::TooSmall,
                         std::string(label) + " is " + std::to_string(blob.size()) +
                             " bytes, shorter than the 4-byte ALSeqFile header",
                         0};
    return result;
  }
  std::uint16_t magic = 0;
  std::uint16_t count = 0;
  (void)readU16(blob, 0, &magic);
  (void)readU16(blob, 2, &count);
  if (magic != expectedMagic) {
    result.error = Error{Code::BadSignature,
                         std::string(label) + " has ALSeqFile magic " + std::to_string(magic) +
                             ", expected " + std::to_string(expectedMagic),
                         2};
    return result;
  }
  if (count == 0 || count > kMaxAlSeqEntries) {
    result.error = Error{Code::CorruptHeader,
                         std::string(label) + " declares " + std::to_string(count) +
                             " entries, outside the 1.." + std::to_string(kMaxAlSeqEntries) + " bound",
                         2};
    return result;
  }
  const std::uint64_t tableEnd = static_cast<std::uint64_t>(kAlSeqHeaderMin) +
                                 static_cast<std::uint64_t>(count) * kAlSeqDataBytes;
  if (tableEnd > blob.size()) {
    result.error = Error{Code::TooSmall,
                         std::string(label) + " header table needs " + std::to_string(tableEnd) +
                             " bytes but the blob is " + std::to_string(blob.size()),
                         0};
    return result;
  }
  AlSeqHeader header;
  header.magic = magic;
  header.count = count;
  header.headerSize = (tableEnd + 15u) & ~static_cast<std::uint64_t>(15u);
  header.entries.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    std::int32_t offset = 0;
    std::uint32_t size = 0;
    const std::size_t at = kAlSeqHeaderMin + static_cast<std::size_t>(i) * kAlSeqDataBytes;
    (void)readS32(blob, at, &offset);
    (void)readU32(blob, at + 4, &size);
    if (offset < 0 || !inRange(static_cast<std::uint32_t>(offset), size, blob.size())) {
      result.error = Error{Code::CorruptHeader,
                           std::string(label) + " entry " + countText(i, "", "") +
                               " spans [" + std::to_string(offset) + ", +" + std::to_string(size) +
                               "), outside the " + std::to_string(blob.size()) + "-byte blob",
                           at};
      return result;
    }
    header.entries.push_back(AlSeqEntry{static_cast<std::uint32_t>(offset), size});
  }
  result.value = std::move(header);
  return result;
}

// ===================================================================================================
// 1. THE SM64 BANK PARSER (docs/165 §10.2-§10.4)
// ===================================================================================================

struct BankParse {
  Sm64Bank bank;
  std::map<std::uint32_t, int> sampleIndexByOffset;
  std::map<std::uint32_t, int> envelopeIndexByOffset;
  std::set<std::pair<std::uint32_t, std::uint32_t>> sampleBanks;
};

[[nodiscard]] Result<Sm64BankSet> parseSm64BanksImpl(std::span<const std::uint8_t> ctl,
                                                     std::span<const std::uint8_t> tbl) {
  Result<Sm64BankSet> result;
  const auto fail = [&result](Code code, std::string detail, std::uint64_t offset) {
    result.error = Error{code, std::move(detail), offset};
    return result;
  };

  Result<AlSeqHeader> ctlHeader = parseAlSeqFile(ctl, kSm64CtlMagic, "the .ctl blob");
  if (!ctlHeader.ok()) {
    result.error = ctlHeader.error;
    return result;
  }
  Result<AlSeqHeader> tblHeader = parseAlSeqFile(tbl, kSm64TblMagic, "the .tbl blob");
  if (!tblHeader.ok()) {
    result.error = tblHeader.error;
    return result;
  }
  if (ctlHeader->count != tblHeader->count) {
    return fail(Code::CorruptHeader,
                "the .ctl declares " + std::to_string(ctlHeader->count) +
                    " banks while the .tbl declares " + std::to_string(tblHeader->count) +
                    "; the two ALSeqFile tables must agree (docs/165 §10.1)",
                2);
  }
  if (ctlHeader->headerSize > ctl.size() || tblHeader->headerSize > tbl.size()) {
    return fail(Code::TooSmall, "one of the bank blobs is shorter than its own ALSeqFile header", 0);
  }

  Sm64BankSet set;
  set.ctlSize = static_cast<std::uint32_t>(ctl.size());
  set.tblSize = static_cast<std::uint32_t>(tbl.size());
  set.tblBytes.assign(tbl.begin(), tbl.end());

  std::uint64_t instrumentTotal = 0;
  std::uint64_t instrumentUsedTotal = 0;
  std::uint64_t drumTotal = 0;
  std::uint64_t sampleTotal = 0;
  std::uint64_t envelopeTotal = 0;
  std::set<std::pair<std::uint32_t, std::uint32_t>> distinctSampleBanks;

  for (std::uint32_t bankId = 0; bankId < ctlHeader->count; ++bankId) {
    const AlSeqEntry& ctlEntry = ctlHeader->entries[bankId];
    const AlSeqEntry& tblEntry = tblHeader->entries[bankId];
    if (ctlEntry.size < kBankHeaderBytes) {
      return fail(Code::CorruptHeader,
                  "bank " + std::to_string(bankId) + "'s .ctl record is " +
                      std::to_string(ctlEntry.size) + " bytes, shorter than its 16-byte header",
                  ctlEntry.offset);
    }
    if (ctlEntry.offset < ctlHeader->headerSize) {
      return fail(Code::CorruptHeader,
                  "bank " + std::to_string(bankId) + "'s .ctl record starts at " +
                      std::to_string(ctlEntry.offset) + ", inside the ALSeqFile header",
                  ctlEntry.offset);
    }
    BankParse parse;
    Sm64Bank& bank = parse.bank;
    bank.descriptor.bankId = static_cast<int>(bankId);
    bank.descriptor.ctlSegmentOffset = ctlEntry.offset;
    bank.descriptor.ctlSegmentSize = ctlEntry.size;
    bank.descriptor.tblEntryOffset = tblEntry.offset;
    bank.descriptor.tblEntrySize = tblEntry.size;

    const std::size_t base = static_cast<std::size_t>(ctlEntry.offset) + kBankHeaderBytes;
    const std::size_t segmentEnd = static_cast<std::size_t>(ctlEntry.offset) + ctlEntry.size;
    std::uint32_t word0 = 0;
    std::uint32_t word1 = 0;
    std::uint32_t word2 = 0;
    std::uint32_t word3 = 0;
    (void)readU32(ctl, base - 0x10, &word0);
    (void)readU32(ctl, base - 0x0C, &word1);
    (void)readU32(ctl, base - 0x08, &word2);
    (void)readU32(ctl, base - 0x04, &word3);
    if (word0 > 0xFFFFu || word1 > 0xFFFFu) {
      return fail(Code::CorruptHeader,
                  "bank " + std::to_string(bankId) + " declares " + std::to_string(word0) +
                      " instruments and " + std::to_string(word1) + " drums, outside the 16-bit bound",
                  base - 0x10);
    }
    bank.descriptor.numInstruments = static_cast<int>(word0);
    bank.descriptor.numDrums = static_cast<int>(word1);
    bank.descriptor.sharedSampleBank = word2 != 0;
    bank.descriptor.bcdDate = word3;

    // B = base: the per-bank control block's origin (all stored offsets are relative to it).
    std::uint32_t drumTableOffset = 0;
    if (!readU32(ctl, base, &drumTableOffset)) {
      return fail(Code::TooSmall, "bank " + std::to_string(bankId) + "'s control block is truncated", base);
    }
    std::vector<std::uint32_t> instrumentOffsets;
    instrumentOffsets.reserve(static_cast<std::size_t>(word0));
    for (std::uint32_t i = 0; i < word0; ++i) {
      std::uint32_t offset = 0;
      if (!readU32(ctl, base + 4 + static_cast<std::size_t>(i) * 4, &offset)) {
        return fail(Code::TooSmall,
                    "bank " + std::to_string(bankId) + " has fewer than its " + std::to_string(word0) +
                        " declared instrument-table words",
                    base + 4);
      }
      instrumentOffsets.push_back(offset);
    }

    // ---- the instrument records: read the three TunedSamples and the envelope pointer ------------
    std::vector<std::uint32_t> sampleOffsets;
    std::vector<std::uint32_t> envelopeOffsets;
    std::vector<std::array<std::tuple<std::uint32_t, double>, 3>> instrumentSounds(
        static_cast<std::size_t>(word0));
    std::vector<std::array<std::uint8_t, 4>> instrumentRanges(static_cast<std::size_t>(word0));
    std::vector<std::uint32_t> instrumentEnvelopes(static_cast<std::size_t>(word0), 0);
    std::vector<bool> instrumentPresent(static_cast<std::size_t>(word0), false);
    for (std::uint32_t i = 0; i < word0; ++i) {
      const std::uint32_t offset = instrumentOffsets[i];
      const std::size_t at = base + offset;
      if (offset == 0) continue;  // a null instrument_list slot (docs/165 §10.2)
      if (!inRange(static_cast<std::uint32_t>(at), kInstrumentBytes, ctl.size())) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " instrument " + std::to_string(i) + " offset " +
                        hex8(offset) + " does not hold a 0x20-byte Instrument record",
                    base);
      }
      std::uint8_t loaded = 0;
      std::uint8_t low = 0;
      std::uint8_t high = 0;
      std::uint8_t release = 0;
      std::uint32_t envelopeOffset = 0;
      loaded = ctl[at];
      low = ctl[at + 1];
      high = ctl[at + 2];
      release = ctl[at + 3];
      (void)loaded;
      (void)readU32(ctl, at + 4, &envelopeOffset);
      instrumentRanges[i] = {low, high, release, 0};
      instrumentEnvelopes[i] = envelopeOffset;
      if (envelopeOffset != 0) envelopeOffsets.push_back(envelopeOffset);
      for (int sound = 0; sound < 3; ++sound) {
        std::uint32_t sampleOffset = 0;
        double tuning = 1.0;
        const std::size_t soundAt = at + 8 + static_cast<std::size_t>(sound) * 8;
        (void)readU32(ctl, soundAt, &sampleOffset);
        (void)readF32(ctl, soundAt + 4, &tuning);
        if (sampleOffset != 0) sampleOffsets.push_back(sampleOffset);
        std::get<0>(instrumentSounds[i][static_cast<std::size_t>(sound)]) = sampleOffset;
        std::get<1>(instrumentSounds[i][static_cast<std::size_t>(sound)]) = tuning;
      }
      instrumentPresent[i] = true;
    }

    // ---- the drum records -----------------------------------------------------------------------
    std::vector<std::uint32_t> drumRecordOffsets;
    std::vector<std::array<std::uint32_t, 3>> drumFields;  // sound offset, env offset, packed pan/rel
    std::vector<double> drumTunings;
    if (word1 > 0) {
      if (drumTableOffset == 0) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " declares " + std::to_string(word1) +
                        " drums but its drum pointer-table offset is 0",
                    base);
      }
      std::uint32_t drumTableAt = drumTableOffset;
      if (!inRange(drumTableAt, static_cast<std::uint32_t>(word1) * 4, ctl.size())) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + "'s drum pointer table (" +
                        std::to_string(word1) + " words at " + hex8(drumTableAt) +
                        ") leaves the .ctl blob",
                    base);
      }
      drumRecordOffsets.reserve(static_cast<std::size_t>(word1));
      drumFields.reserve(static_cast<std::size_t>(word1));
      drumTunings.reserve(static_cast<std::size_t>(word1));
      for (std::uint32_t i = 0; i < word1; ++i) {
        std::uint32_t recordOffset = 0;
        (void)readU32(ctl, base + drumTableAt + static_cast<std::size_t>(i) * 4, &recordOffset);
        drumRecordOffsets.push_back(recordOffset);
        if (recordOffset == 0) {
          drumFields.push_back({0, 0, 0});
          drumTunings.push_back(1.0);
          continue;
        }
        const std::size_t at = base + recordOffset;
        if (!inRange(static_cast<std::uint32_t>(at), kDrumBytes, ctl.size())) {
          return fail(Code::CorruptHeader,
                      "bank " + std::to_string(bankId) + " drum " + std::to_string(i) + " offset " +
                          hex8(recordOffset) + " does not hold a 0x10-byte Drum record",
                      base);
        }
        std::uint32_t soundOffset = 0;
        std::uint32_t envelopeOffset = 0;
        double tuning = 1.0;
        (void)readU32(ctl, at + 4, &soundOffset);
        (void)readF32(ctl, at + 8, &tuning);
        (void)readU32(ctl, at + 12, &envelopeOffset);
        const std::uint32_t packed = (static_cast<std::uint32_t>(ctl[at]) << 8) |
                                     static_cast<std::uint32_t>(ctl[at + 1]);
        drumFields.push_back({soundOffset, envelopeOffset, packed});
        drumTunings.push_back(tuning);
        if (soundOffset != 0) sampleOffsets.push_back(soundOffset);
        if (envelopeOffset != 0) envelopeOffsets.push_back(envelopeOffset);
      }
    }

    // ---- distinct sample records, in ascending offset order (deterministic) ---------------------
    std::sort(sampleOffsets.begin(), sampleOffsets.end());
    sampleOffsets.erase(std::unique(sampleOffsets.begin(), sampleOffsets.end()), sampleOffsets.end());
    for (const std::uint32_t sampleOffset : sampleOffsets) {
      const std::size_t at = base + sampleOffset;
      if (!inRange(static_cast<std::uint32_t>(at), kSampleRecordBytes, ctl.size())) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        " does not hold a 0x14-byte AudioBankSample record",
                    base);
      }
      Sm64SampleRecord sample;
      sample.index = static_cast<int>(bank.samples.size());
      sample.recordOffset = static_cast<std::uint32_t>(at);
      (void)readU32(ctl, at + 4, &sample.sampleAddr);
      (void)readU32(ctl, at + 8, &sample.loopOffset);
      (void)readU32(ctl, at + 12, &sample.bookOffset);
      (void)readU32(ctl, at + 16, &sample.sampleSize);
      if (sample.sampleSize == 0) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        " declares a 0-byte payload",
                    base);
      }
      if (sample.sampleSize / kVadpcmFrameBytes < 1) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        " declares " + std::to_string(sample.sampleSize) + " bytes, shorter than one " +
                        std::to_string(kVadpcmFrameBytes) + "-byte VADPCM frame",
                    base);
      }
      // sampleAddr is relative to the bank's .tbl sample-bank blob (docs/165 §10.3).
      if (static_cast<std::uint64_t>(sample.sampleAddr) + sample.sampleSize > tblEntry.size) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        " spans [" + std::to_string(sample.sampleAddr) + ", +" +
                        std::to_string(sample.sampleSize) + ") but the bank's .tbl sample blob is " +
                        std::to_string(tblEntry.size) + " bytes",
                    base);
      }
      sample.payloadOffset = tblEntry.offset + sample.sampleAddr;
      // The predictor book.
      const std::size_t bookAt = base + sample.bookOffset;
      std::int32_t order = 0;
      std::int32_t predictors = 0;
      if (!readS32(ctl, bookAt, &order) || !readS32(ctl, bookAt + 4, &predictors)) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        "'s AdpcmBook offset " + hex8(sample.bookOffset) + " leaves the .ctl blob",
                    base);
      }
      if (order <= 0 || order > kMaxBookOrder || predictors <= 0 || predictors > kMaxBookPredictors) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        " has book order " + std::to_string(order) + " / predictors " +
                        std::to_string(predictors) + ", outside 1.." + std::to_string(kMaxBookOrder) +
                        " / 1.." + std::to_string(kMaxBookPredictors),
                    bookAt);
      }
      const std::uint64_t coefficientCount =
          static_cast<std::uint64_t>(8) * static_cast<std::uint64_t>(order) *
          static_cast<std::uint64_t>(predictors);
      const std::uint64_t bookBytes = 8u + coefficientCount * 2u;
      if (!inRange(sample.bookOffset, static_cast<std::uint32_t>(bookBytes), ctl.size())) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        "'s AdpcmBook needs " + std::to_string(bookBytes) + " bytes and leaves the blob",
                    bookAt);
      }
      sample.book.order = order;
      sample.book.predictors = predictors;
      sample.book.coefficients.resize(static_cast<std::size_t>(coefficientCount));
      for (std::uint64_t i = 0; i < coefficientCount; ++i) {
        std::int16_t value = 0;
        (void)readS16(ctl, bookAt + 8 + static_cast<std::size_t>(i) * 2, &value);
        sample.book.coefficients[static_cast<std::size_t>(i)] = value;
      }
      // The loop record: 0x10 bytes, plus 0x20 bytes of decoder state when the loop is active
      // (docs/165 §10.4/§11.4).
      const std::size_t loopAt = base + sample.loopOffset;
      std::uint32_t loopStart = 0;
      std::uint32_t loopEnd = 0;
      std::uint32_t loopCount = 0;
      if (!readU32(ctl, loopAt, &loopStart) || !readU32(ctl, loopAt + 4, &loopEnd) ||
          !readU32(ctl, loopAt + 8, &loopCount)) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                        "'s AdpcmLoop offset " + hex8(sample.loopOffset) + " leaves the .ctl blob",
                    base);
      }
      const std::uint32_t frames = sample.sampleSize / kVadpcmFrameBytes;
      const std::uint64_t decodedSamples =
          static_cast<std::uint64_t>(frames) * kVadpcmFrameSamples;
      sample.decodedSamples = static_cast<std::uint32_t>(decodedSamples);
      sample.loop.start = loopStart;
      sample.loop.end = loopEnd;
      sample.loop.count = static_cast<std::int32_t>(loopCount);
      sample.hasLoop = loopCount != 0;
      if (sample.hasLoop) {
        if (loopStart >= loopEnd) {
          return fail(Code::CorruptHeader,
                      "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                          " has loop start " + std::to_string(loopStart) + " >= end " +
                          std::to_string(loopEnd),
                      loopAt);
        }
        // docs/165 §11.4: `end` can exceed the frame payload by one sample, never more.
        if (static_cast<std::uint64_t>(loopEnd) > decodedSamples + 1u) {
          return fail(Code::CorruptHeader,
                      "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                          " has loop end " + std::to_string(loopEnd) + " past its " +
                          std::to_string(decodedSamples) + " decodable samples",
                      loopAt);
        }
        const std::uint64_t stateBytes = 0x20;
        if (!inRange(sample.loopOffset, static_cast<std::uint32_t>(stateBytes), ctl.size())) {
          return fail(Code::CorruptHeader,
                      "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                          "'s loop state leaves the .ctl blob",
                      loopAt);
        }
        for (int i = 0; i < 16; ++i) {
          std::int16_t value = 0;
          (void)readS16(ctl, loopAt + 16 + static_cast<std::size_t>(i) * 2, &value);
          sample.loop.state[static_cast<std::size_t>(i)] = value;
        }
        sample.loop.hasState = true;
      } else {
        if (loopEnd > decodedSamples + 1u) {
          return fail(Code::CorruptHeader,
                      "bank " + std::to_string(bankId) + " sample structure " + hex8(sampleOffset) +
                          " has a one-shot end " + std::to_string(loopEnd) + " past its " +
                          std::to_string(decodedSamples) + " decodable samples",
                      loopAt);
        }
      }
      parse.sampleIndexByOffset[sampleOffset] = sample.index;
      bank.samples.push_back(std::move(sample));
    }

    // ---- envelopes (deduplicated, ascending) ----------------------------------------------------
    std::sort(envelopeOffsets.begin(), envelopeOffsets.end());
    envelopeOffsets.erase(std::unique(envelopeOffsets.begin(), envelopeOffsets.end()),
                          envelopeOffsets.end());
    for (const std::uint32_t envelopeOffset : envelopeOffsets) {
      Sm64Envelope envelope;
      envelope.index = static_cast<int>(bank.envelopes.size());
      envelope.ctlOffset = static_cast<std::uint32_t>(base + envelopeOffset);
      std::size_t at = base + envelopeOffset;
      bool terminated = false;
      while (envelope.points.size() < kMaxEnvelopePoints) {
        std::int16_t delay = 0;
        std::int16_t arg = 0;
        if (at >= segmentEnd || !readS16(ctl, at, &delay) || !readS16(ctl, at + 2, &arg)) {
          return fail(Code::CorruptHeader,
                      "bank " + std::to_string(bankId) + " envelope " + hex8(envelopeOffset) +
                          " runs past the end of the .ctl blob without a terminator",
                      base);
        }
        at += kEnvelopeRecordBytes;
        if (delay == 0) {
          envelope.terminal = Sm64EnvelopeTerminal::Disable;
          terminated = true;
          break;
        }
        if (delay == -1) {
          envelope.terminal = Sm64EnvelopeTerminal::Hang;
          terminated = true;
          break;
        }
        if (delay == -2) {
          envelope.terminal = Sm64EnvelopeTerminal::Goto;
          envelope.gotoIndex = arg;
          terminated = true;
          break;
        }
        if (delay == -3) {
          envelope.terminal = Sm64EnvelopeTerminal::Restart;
          terminated = true;
          break;
        }
        envelope.points.push_back(Sm64EnvelopePoint{delay, arg});
      }
      if (!terminated) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " envelope " + hex8(envelopeOffset) +
                        " has more than " + std::to_string(kMaxEnvelopePoints) +
                        " ramp records and no terminator",
                    base);
      }
      parse.envelopeIndexByOffset[envelopeOffset] = envelope.index;
      bank.envelopes.push_back(std::move(envelope));
    }

    // ---- instruments ----------------------------------------------------------------------------
    bank.instruments.resize(static_cast<std::size_t>(word0));
    for (std::uint32_t i = 0; i < word0; ++i) {
      Sm64Instrument& instrument = bank.instruments[i];
      instrument.index = static_cast<int>(i);
      instrument.present = instrumentPresent[i];
      if (!instrument.present) continue;
      instrument.normalLow = instrumentRanges[i][0];
      instrument.normalHigh = instrumentRanges[i][1];
      instrument.releaseRate = instrumentRanges[i][2];
      if (instrument.normalLow > instrument.normalHigh) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " instrument " + std::to_string(i) +
                        " has normalRangeLo " + std::to_string(instrument.normalLow) + " above hi " +
                        std::to_string(instrument.normalHigh),
                    base);
      }
      const auto envelopeIt = parse.envelopeIndexByOffset.find(instrumentEnvelopes[i]);
      if (instrumentEnvelopes[i] == 0) {
        instrument.envelope = -1;
      } else if (envelopeIt != parse.envelopeIndexByOffset.end()) {
        instrument.envelope = envelopeIt->second;
      } else {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " instrument " + std::to_string(i) +
                        "'s envelope offset did not parse",
                    base);
      }
      const auto zone = [&parse](const std::tuple<std::uint32_t, double>& sound) -> Sm64TunedSample {
        Sm64TunedSample tuned;
        const std::uint32_t sampleOffset = std::get<0>(sound);
        if (sampleOffset == 0) return tuned;
        const auto it = parse.sampleIndexByOffset.find(sampleOffset);
        if (it == parse.sampleIndexByOffset.end()) return tuned;
        tuned.sample = it->second;
        tuned.tuning = std::get<1>(sound);
        return tuned;
      };
      instrument.low = zone(instrumentSounds[i][0]);
      instrument.normal = zone(instrumentSounds[i][1]);
      instrument.high = zone(instrumentSounds[i][2]);
    }

    // ---- drums ----------------------------------------------------------------------------------
    bank.drums.resize(static_cast<std::size_t>(word1));
    for (std::uint32_t i = 0; i < word1; ++i) {
      Sm64Drum& drum = bank.drums[i];
      drum.index = static_cast<int>(i);
      const std::uint32_t soundOffset = drumFields[i][0];
      if (soundOffset == 0 && drumFields[i][1] == 0) {
        drum.present = false;
        continue;
      }
      const std::size_t at = base + drumRecordOffsets[i];
      if (!inRange(static_cast<std::uint32_t>(at), kDrumBytes, ctl.size())) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " drum " + std::to_string(i) +
                        " record leaves the .ctl blob",
                    base);
      }
      drum.present = true;
      drum.releaseRate = ctl[at];
      drum.pan = ctl[at + 1];
      const auto sampleIt = parse.sampleIndexByOffset.find(soundOffset);
      if (sampleIt == parse.sampleIndexByOffset.end() && soundOffset != 0) {
        return fail(Code::CorruptHeader,
                    "bank " + std::to_string(bankId) + " drum " + std::to_string(i) +
                        "'s sample offset was not parsed",
                    base);
      }
      if (soundOffset != 0) {
        drum.sample.sample = sampleIt->second;
        drum.sample.tuning = drumTunings[i];
      }
      const auto envelopeIt = parse.envelopeIndexByOffset.find(drumFields[i][1]);
      drum.envelope = drumFields[i][1] == 0
                          ? -1
                          : (envelopeIt == parse.envelopeIndexByOffset.end()
                                 ? -1
                                 : envelopeIt->second);
    }

    instrumentTotal += static_cast<std::uint64_t>(word0);
    for (const bool used : instrumentPresent) {
      if (used) ++instrumentUsedTotal;
    }
    drumTotal += static_cast<std::uint64_t>(word1);
    sampleTotal += static_cast<std::uint64_t>(bank.samples.size());
    envelopeTotal += static_cast<std::uint64_t>(bank.envelopes.size());
    distinctSampleBanks.insert({tblEntry.offset, tblEntry.size});
    set.banks.push_back(std::move(bank));
  }

  set.diagnostics.push_back("sm64 banks: " + countText(static_cast<std::uint32_t>(set.banks.size()), "bank", "banks") +
                            ", " + std::to_string(instrumentTotal) + " instrument slot(s) (" +
                            std::to_string(instrumentUsedTotal) + " used), " +
                            std::to_string(drumTotal) + " drum slot(s), " +
                            std::to_string(sampleTotal) + " distinct sample record(s), " +
                            std::to_string(envelopeTotal) + " envelope block(s)");
  set.diagnostics.push_back(".tbl: " + std::to_string(distinctSampleBanks.size()) +
                            " distinct sample-bank blob(s) shared by " +
                            std::to_string(set.banks.size()) + " bank(s)");
  result.value = std::move(set);
  return result;
}

}  // namespace

Result<Sm64BankSet> parseSm64Banks(std::span<const std::uint8_t> ctl,
                                   std::span<const std::uint8_t> tbl) {
  return parseSm64BanksImpl(ctl, tbl);
}

Result<SoundfontSet> parseSm64BankSet(std::span<const std::uint8_t> ctl,
                                      std::span<const std::uint8_t> tbl) {
  Result<SoundfontSet> result;
  Result<Sm64BankSet> parsed = parseSm64Banks(ctl, tbl);
  if (!parsed.ok()) {
    result.error = parsed.error;
    return result;
  }
  result.value.model = N64BankModel::Sm64Ctl;
  result.value.diagnostics = parsed->diagnostics;
  result.value.sm64 = std::move(parsed.value);
  return result;
}

namespace {

// ===================================================================================================
// 2. PROGRAM-USE RESOLUTION (N1's MmlSequence -> the bank builder's use list)
// ===================================================================================================

[[nodiscard]] bool isNoteKind(MmlCommandKind kind) noexcept {
  return kind == MmlCommandKind::Note || kind == MmlCommandKind::NoteNoDelay ||
         kind == MmlCommandKind::NoteVelocityGate || kind == MmlCommandKind::ShortNote;
}

[[nodiscard]] N64UseKind classifyOperand(const MmlAbi& abi, int operand, int* effectiveOperand) {
  *effectiveOperand = operand;
  const int value = operand & 0xFF;
  if (value < 0) return N64UseKind::Unknown;
  if (abi.sfxListOperand != 0xFF && value == static_cast<int>(abi.sfxListOperand)) {
    return N64UseKind::SfxList;
  }
  if (value == static_cast<int>(abi.drumListOperand)) return N64UseKind::DrumList;
  if (value >= static_cast<int>(abi.firstSyntheticWave) &&
      value <= static_cast<int>(abi.lastSyntheticWave)) {
    return N64UseKind::SyntheticWave;
  }
  if (value == static_cast<int>(abi.channelInstrumentSentinel)) return N64UseKind::ChannelInstrument;
  // Anything between the synthetic-wave range and the sentinel is not an operand this ABI defines:
  // SM64's engine would index its four-wave table out of bounds (docs/165 §7.3), so it is refused here.
  if (value > static_cast<int>(abi.lastSyntheticWave)) return N64UseKind::Unknown;
  return N64UseKind::Instrument;
}

// The engine's bank-set indexing, backwards: `chan_setbank n` selects JSON-order `count-1-n` and the
// default bank is JSON index 0 (docs/165 §2.4/§10.7). -1 means "outside the set".
[[nodiscard]] int bankIdForOperand(std::span<const int> bankSet, int operand) {
  // gAlBankSets[offset + count - operand] with the ids stored reversed: the absolute index works out to
  // the JSON-order list's element operand, so operand 0 is the default (first listed) bank.
  if (bankSet.empty()) return -1;
  if (operand < 0 || static_cast<std::size_t>(operand) >= bankSet.size()) return -1;
  return bankSet[static_cast<std::size_t>(operand)];
}

}  // namespace

N64ProgramUseList collectSm64ProgramUses(const MmlSequence& sequence, const MmlAbi& abi,
                                         std::span<const int> bankSet) {
  N64ProgramUseList list;
  std::set<std::tuple<int, int, int, int>> seen;
  bool warnedNoBankSet = false;

  const auto addUse = [&](int bankOperand, int operand, int key, int trackIndex,
                          N64UseKind forcedKind) {
    int effective = operand;
    const N64UseKind kind =
        forcedKind == N64UseKind::ChannelInstrument ? forcedKind : classifyOperand(abi, operand, &effective);
    int soundfont = bankIdForOperand(bankSet, bankOperand);
    if (bankSet.empty()) {
      // A caller without the sequence's bank list (a probe, or a sequence-only import): the operand is
      // used as the bank id, named once, because inferring a bank set would be a guess.
      soundfont = bankOperand;
      if (!warnedNoBankSet) {
        warnedNoBankSet = true;
        list.diagnostics.push_back(
            "no bank-set list was supplied: chan_setbank operands are used as bank ids directly");
      }
    }
    if (soundfont < 0) {
      ++list.unresolvedOperands;
      list.diagnostics.push_back("bank select operand " + std::to_string(bankOperand) +
                                 " is outside the sequence's " + std::to_string(bankSet.size()) +
                                 "-bank set");
      return;
    }
    if (kind == N64UseKind::Unknown) {
      ++list.unresolvedOperands;
      list.diagnostics.push_back("instrument operand " + std::to_string(operand) +
                                 " is outside every range the ABI defines");
      return;
    }
    const int dedupeKey = static_cast<int>(kind);
    if (!seen.emplace(soundfont, dedupeKey, operand, key).second) {
      ++list.usesDeduped;
      return;
    }
    N64ProgramUse use;
    use.soundfont = soundfont;
    use.kind = kind;
    use.operand = operand;
    use.key = key;
    use.trackIndex = trackIndex;
    list.uses.push_back(use);
    if (kind == N64UseKind::ChannelInstrument) ++list.channelInstrumentUses;
  };

  for (const MmlChannel& channel : sequence.channels) {
    int channelOperand = channel.program;      // the last channel instrument select
    int bankOperand = channel.soundfont >= 0 ? channel.soundfont : 0;
    if (channelOperand < 0) channelOperand = -1;
    for (const MmlLayer& layer : channel.layers) {
      int layerOperand = -1;
      for (const MmlCommand& command : layer.commands) {
        switch (command.kind) {
          case MmlCommandKind::Instrument:
          case MmlCommandKind::FontInstrument: {
            if (command.argCount == 0) break;
            const int operand = command.args[0];
            if (command.section == kMmlSectionLayer) {
              layerOperand = operand;
            } else {
              channelOperand = operand;
            }
            break;
          }
          case MmlCommandKind::Soundfont: {
            if (command.argCount == 0) break;
            bankOperand = command.args[0];
            break;
          }
          default:
            break;
        }
        if (!isNoteKind(command.kind)) continue;
        ++list.notes;
        if (command.key < 0) {
          ++list.notesWithoutKey;
          continue;
        }
        const int key = command.key;
        const int trackIndex = channel.index * 4 + layer.index;
        if (layerOperand >= 0) {
          const int operand = layerOperand & 0xFF;
          if (operand == static_cast<int>(abi.channelInstrumentSentinel)) {
            // The layer's sentinel means "use the channel's instrument" (docs/165 §7.3); resolve it
            // here, where the channel state is known, and count it as a channel-instrument use.
            if (channelOperand < 0) {
              ++list.channelInstrumentUses;
              ++list.unresolvedOperands;
              list.diagnostics.push_back("note at track " + std::to_string(trackIndex) +
                                         " uses the 0xFF channel-instrument sentinel but no channel "
                                         "instrument was selected");
              continue;
            }
            ++list.channelInstrumentUses;
            addUse(bankOperand, channelOperand, key, trackIndex, N64UseKind::Unknown);
          } else {
            addUse(bankOperand, operand, key, trackIndex, N64UseKind::Unknown);
          }
        } else if (channelOperand >= 0) {
          addUse(bankOperand, channelOperand, key, trackIndex, N64UseKind::Unknown);
        } else {
          ++list.unresolvedOperands;
          list.diagnostics.push_back("note at track " + std::to_string(trackIndex) +
                                     " sounds before any instrument was selected");
        }
      }
    }
  }
  if (list.notes == 0) {
    list.diagnostics.push_back("no note commands were found: the sequence sounds nothing");
  }
  return list;
}

namespace {

// ===================================================================================================
// 3. THE ENVELOPE: measure the SM64 script, then choose PSX fields BY MEASURED TIME
// ===================================================================================================
//
// The SM64 envelope is a script of `{delay, target}` records in engine ticks (docs/165 §6.4/§7.4); the
// US release is a per-tick decrement of `releaseRate * 24` on a 0..32767 level (docs/165 §7.4,
// `playback.c:792-797`). The PSX side is the eight AKAO fields the shipping Player composes with
// `play::adsrFromFields`, and its measured segment times come from `play::measurePsxEnvelope` — the
// NDS D12 lesson (docs/121 §8.4): convert by TIME, never by rate-code position.
//
// The choice is made with the closed-form inverse of the chip model's own equations
// (`chip::spu_adsr.h:14-24`, `spu_adsr.cpp:46-104`) because running `measurePsxEnvelope` over every
// candidate would simulate up to 120 s per candidate for the slow fields; the CHOSEN fields are then
// measured through `measurePsxEnvelope` for the report/tests, so the two cannot silently disagree.
constexpr double kEngineTicksPerSecond = 240.0;   // docs/165 §9 (gAudioUpdatesPerFrame 4 * 60)
constexpr std::int32_t kEnvelopeMax = 0x7FFF;

struct Sm64EnvelopeTimes {
  double attackSeconds = 0.0;    // key-on to the first record's level
  double decaySeconds = 0.0;     // first level down to the terminal hold level (0 when none)
  double sustainLevel01 = 1.0;   // terminal hold level / 32767
  double releaseSeconds = 0.0;   // key-off to silence
  bool releaseHolds = false;     // releaseRate 0: the note never decays (the engine's stuck-release case)
  bool hangTerminal = false;     // the script terminates in `hang`
};

// The built-in envelope every SM64 channel starts with (docs/165 §6.4, `data.c:172-181`):
// {4, 32000}, {1000, 32000}, HANG.
[[nodiscard]] Sm64Envelope defaultSm64Envelope() {
  Sm64Envelope envelope;
  envelope.index = -1;
  envelope.ctlOffset = 0;
  envelope.points.push_back(Sm64EnvelopePoint{4, 32000});
  envelope.points.push_back(Sm64EnvelopePoint{1000, 32000});
  envelope.terminal = Sm64EnvelopeTerminal::Hang;
  return envelope;
}

[[nodiscard]] Sm64EnvelopeTimes measureSm64Envelope(const Sm64Envelope& envelope, int releaseRate) {
  Sm64EnvelopeTimes times;
  const auto toSeconds = [](std::int32_t ticks) {
    return static_cast<double>(ticks) / kEngineTicksPerSecond;
  };
  if (envelope.points.empty()) {
    // No ramp records: the engine's ADSR starts disabled; treat as an instant attack at full level.
    times.sustainLevel01 = 1.0;
  } else {
    times.attackSeconds = toSeconds(envelope.points.front().ticks);
    double level = static_cast<double>(envelope.points.front().level);
    const double peak = level;
    double decaySeconds = 0.0;
    for (std::size_t i = 1; i < envelope.points.size(); ++i) {
      decaySeconds += toSeconds(envelope.points[i].ticks);
      level = static_cast<double>(envelope.points[i].level);
    }
    times.sustainLevel01 = std::clamp(level / static_cast<double>(kEnvelopeMax), 0.0, 1.0);
    if (level < peak) {
      times.decaySeconds = decaySeconds;
    }
  }
  times.hangTerminal = envelope.terminal == Sm64EnvelopeTerminal::Hang;
  if (releaseRate <= 0) {
    times.releaseHolds = true;
    times.releaseSeconds = std::numeric_limits<double>::infinity();
  } else {
    const double level = times.sustainLevel01 * static_cast<double>(kEnvelopeMax);
    const double ticks = level / (24.0 * static_cast<double>(releaseRate));
    times.releaseSeconds = toSeconds(static_cast<std::int32_t>(std::ceil(ticks)));
  }
  return times;
}

// The chip model's attack: rate7 = shift<<2 | step; increasing, linear (the SM64 ramps are linear).
[[nodiscard]] double psxAttackSeconds(std::uint8_t rate7) {
  const int shift = static_cast<int>(rate7 >> 2);
  const int stepField = static_cast<int>(rate7 & 0x03u);
  double step = static_cast<double>(7 - stepField);
  std::uint64_t cycles = 1;
  if (shift < 11) {
    step *= static_cast<double>(1u << (11 - shift));
  } else {
    cycles = 1ull << (shift - 11);
  }
  const double updates = std::ceil(static_cast<double>(kEnvelopeMax) / step);
  return updates * static_cast<double>(cycles) / 44100.0;
}

// Exponential-decreasing segment (decay uses step 0 => base 7 => -8; release likewise), from `fromLevel`
// down to `toLevel`. `shift` is the field's shift (decay 0..15, release 0..31).
[[nodiscard]] double psxExponentialDecreaseSeconds(int shift, double fromLevel, double toLevel) {
  shift = std::clamp(shift, 0, 31);
  double stepMagnitude = 8.0;
  std::uint64_t cycles = 1;
  if (shift < 11) {
    stepMagnitude *= static_cast<double>(1u << (11 - shift));
  } else {
    cycles = 1ull << (shift - 11);
  }
  // The model's exponential step is `(step * level) >> 15`, floored, at least 1 (spu_adsr.cpp:92-98):
  // per update the level is multiplied by (1 - stepMagnitude / 32768) when the floor does not bite.
  const double ratio = 1.0 - stepMagnitude / 32768.0;
  if (fromLevel <= toLevel || ratio <= 0.0 || ratio >= 1.0) return 0.0;
  const double updates = std::log(toLevel / fromLevel) / std::log(ratio);
  return updates * static_cast<double>(cycles) / 44100.0;
}

// A LINEAR decreasing segment (used for the SM64-style linear release): the chip's `exp=false` release
// steps by a fixed magnitude every `cycles` samples (chip/spu_adsr.cpp:46-76/175-177).
[[nodiscard]] double psxLinearDecreaseSeconds(int shift, double fromLevel, double toLevel) {
  if (!(fromLevel > toLevel) || fromLevel <= 0.0) return 0.0;
  shift = std::clamp(shift, 0, 31);
  double stepMagnitude = 8.0;
  std::uint64_t cycles = 1;
  if (shift < 11) {
    stepMagnitude *= static_cast<double>(1u << (11 - shift));
  } else {
    cycles = 1ull << (shift - 11);
  }
  const double updates = std::ceil((fromLevel - toLevel) / stepMagnitude);
  return updates * static_cast<double>(cycles) / 44100.0;
}

// The analytical inverse used to ORDER candidates (chosen fields are then measured, see above).
[[nodiscard]] int nearestByRatio(const std::vector<double>& candidateSeconds, double wantedSeconds) {
  int best = 0;
  double bestError = std::numeric_limits<double>::infinity();
  for (std::size_t i = 0; i < candidateSeconds.size(); ++i) {
    if (!(candidateSeconds[i] > 0.0)) continue;
    const double error = std::fabs(std::log(candidateSeconds[i] / wantedSeconds));
    if (error < bestError) {
      bestError = error;
      best = static_cast<int>(i);
    }
  }
  return best;
}

struct EnvelopeChoice {
  std::array<std::uint8_t, 8> fields{};
  bool saturated = false;   // a requested time slower/faster than any field can express
  bool held = false;        // the script terminates in hang: the sustain level is the hold level
  double measuredAttackSeconds = 0.0;
  double measuredDecaySeconds = 0.0;
  double measuredReleaseSeconds = 0.0;
};

[[nodiscard]] EnvelopeChoice choosePsxEnvelope(const Sm64EnvelopeTimes& times) {
  EnvelopeChoice choice;
  // Sustain: the level nibble is N => level = (N+1) * 0x800, and the sustain RATE is the all-bits-set
  // "never ticks" rate 0x7F, i.e. a HOLD at that level (chip/spu_adsr.h U-4; the NDS round's held-decay
  // approximation, docs/121 §5.6). Nibble 0xF means 0x8000 > the level ceiling, so the model skips the
  // decay segment entirely and the envelope holds at full attack level.
  const int sustainNibble = std::clamp(
      static_cast<int>(std::lround(times.sustainLevel01 * 16.0)) - 1, 0, 15);
  choice.fields[2] = static_cast<std::uint8_t>(sustainNibble);
  choice.fields[3] = 0x7F;  // sustain rate: never ticks (hold)
  choice.fields[5] = 0;     // attack mode: linear (SM64's ramps are linear)
  choice.fields[6] = 0;     // sustain mode: increasing, linear (irrelevant while the rate holds)
  choice.fields[7] = 0;     // release mode: linear (the SM64 release law is a constant decrement)

  // ---- attack: 128 candidate 7-bit rates, ordered by the closed form, measured for the report -----
  std::vector<double> attackCandidates(128);
  for (int rate = 0; rate < 128; ++rate) {
    attackCandidates[static_cast<std::size_t>(rate)] = psxAttackSeconds(static_cast<std::uint8_t>(rate));
  }
  const double wantedAttack = std::max(times.attackSeconds, 1e-4);
  const int attackRate = nearestByRatio(attackCandidates, wantedAttack);
  choice.fields[0] = static_cast<std::uint8_t>(attackRate);
  choice.saturated = choice.saturated ||
                     std::fabs(std::log(attackCandidates[static_cast<std::size_t>(attackRate)] / wantedAttack)) >
                         0.69;  // ~2x
  // ---- decay: 16 shift fields; decay from the first record's level to the sustain level -----------
  const int decayShift = [&] {
    std::vector<double> candidates(16);
    for (int shift = 0; shift < 16; ++shift) {
      candidates[static_cast<std::size_t>(shift)] = psxExponentialDecreaseSeconds(
          shift, static_cast<double>(kEnvelopeMax), times.sustainLevel01 * kEnvelopeMax);
    }
    if (times.decaySeconds <= 0.0) {
      // A hold: choose the slowest decay (the model skips it entirely at nibble 0xF anyway).
      return 15;
    }
    const int best = nearestByRatio(candidates, times.decaySeconds);
    choice.saturated = choice.saturated ||
                       std::fabs(std::log(candidates[static_cast<std::size_t>(best)] / times.decaySeconds)) > 0.69;
    return best;
  }();
  choice.fields[1] = static_cast<std::uint8_t>(decayShift);
  // ---- release: 32 shift fields ----------------------------------------------------------------
  const int releaseShift = [&] {
    std::vector<double> candidates(32);
    for (int shift = 0; shift < 32; ++shift) {
      candidates[static_cast<std::size_t>(shift)] = psxLinearDecreaseSeconds(
          shift, times.sustainLevel01 * kEnvelopeMax, 1.0);
    }
    if (times.releaseHolds) {
      choice.saturated = true;
      return 31;  // the release that never ticks
    }
    const int best = nearestByRatio(candidates, times.releaseSeconds);
    choice.saturated = choice.saturated ||
                       std::fabs(std::log(candidates[static_cast<std::size_t>(best)] / times.releaseSeconds)) > 0.69;
    return best;
  }();
  choice.fields[4] = static_cast<std::uint8_t>(releaseShift);
  choice.held = times.hangTerminal;
  return choice;
}

// ===================================================================================================
// 4. THE SYNTHETIC WAVES (engine-generated, not sampled: docs/165 §7.3, docs/167 §167.5.1a)
// ===================================================================================================
//
// SM64 has four `gWaveSamples` bodies (sawtooth, triangle, sine, square; `data.c:340-379`) played as
// single-cycle loops at a length the engine picks from the note's frequency scale. The model plays a
// stored loop at its own rate, so one cycle at 44100 Hz is synthesised and the pitch fold is the same
// as any other row (unity key / fine tune). 168 samples = six 28-sample PSX blocks, 262.5 Hz at 44100 —
// the NDS PSG round's exact-body construction and the reason its pitch residual is a constant -5.8
// cents, which the report names instead of hiding.
constexpr std::size_t kSyntheticWaveSamples = 168;
constexpr double kSyntheticWaveHz = 44100.0 / static_cast<double>(kSyntheticWaveSamples);

[[nodiscard]] std::uint8_t syntheticWaveIndex(int wave) {
  if (wave < 0x80) return 0xFF;
  return static_cast<std::uint8_t>(wave - 0x80);
}

// ===================================================================================================
// 5. ONE TRANSCODED SAMPLE: decode -> exact grid -> resample -> encode -> measure
// ===================================================================================================

struct EncodedRow {
  bool ok = false;
  std::string error;
  std::vector<std::uint8_t> blocks;
  std::size_t loopBlock = 0;
  bool looped = false;
  int rateHz = 44100;
  double unityKeyFull = 60.0;  // before the integer/cents split
  int unityKey = 60;
  int fineTuneCents = 0;
  int loopResidualCents = 0;
  double snrDb = 0.0;
  std::uint32_t pcmSamples = 0;
};

[[nodiscard]] double measureEncodeSnr(std::span<const std::uint8_t> blocks,
                                      std::span<const std::int16_t> reference) {
  const std::vector<std::int16_t> roundTrip = play::decodeSpuAdpcm(blocks);
  const std::size_t count = std::min(reference.size(), roundTrip.size());
  double signal = 0.0;
  double noise = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double x = static_cast<double>(reference[i]);
    const double e = static_cast<double>(roundTrip[i]) - x;
    signal += x * x;
    noise += e * e;
  }
  if (!(noise > 0.0)) return 100.0;
  if (!(signal > 0.0)) return -100.0;
  return 10.0 * std::log10(signal / noise);
}

// The source-rate -> stored-rate pitch fold (docs/167 §167.5.4): a row stored at `storedRate` with the
// convention "source pitch unit 39 == model key 60" has unity key 60 + 12*log2(storedRate/sourceRate);
// whole semitones go to `unityKey`, the remainder to `fineTuneCents`. `referenceKey` is 60 for melodic
// rows and 0 for percussion rows (the Player reaches a percussion row through the program, and a N64
// drum's own pitch is the sample's, not the note's).
[[nodiscard]] double unityKeyFullForRate(double storedRate, double sourceRate, double referenceKey) {
  if (!(storedRate > 0.0) || !(sourceRate > 0.0)) return referenceKey;
  return referenceKey + 12.0 * std::log2(storedRate / sourceRate);
}

[[nodiscard]] EncodedRow encodeRow(std::span<const std::int16_t> pcm, std::int64_t loopStartSource,
                                   double sourceRate, double targetRate, double referenceKey,
                                   const N64BankOptions& options) {
  EncodedRow row;
  const auto fail = [&row](std::string message) {
    row.ok = false;
    row.error = std::move(message);
    return row;
  };
  if (pcm.empty()) return fail("the decoded sample is empty");
  if (!(sourceRate > 0.0) || !(targetRate > 0.0)) return fail("a sample rate is zero");
  const std::int64_t total = static_cast<std::int64_t>(pcm.size());
  const bool looped = loopStartSource >= 0 && loopStartSource < total;

  std::vector<std::int16_t> encodedInput;
  std::int64_t loopStartOut = -1;
  if (looped) {
    const std::size_t loopStart = static_cast<std::size_t>(loopStartSource);
    const std::size_t body = pcm.size() - loopStart;
    const double period =
        static_cast<double>(play::measureLoopPeriodSource(pcm.subspan(loopStart),
                                                          static_cast<std::size_t>(2),
                                                          options.loopPeriodMinCorrelation));
    const play::ExactLoopPlan plan =
        play::planExactLoop(pcm.size(), loopStart, period, sourceRate, targetRate * 0.70,
                            targetRate * 1.40, static_cast<std::size_t>(std::max(options.maxLoopCopies, 1)));
    if (!plan.solved) {
      return fail("a " + std::to_string(body) + "-sample loop body at " + std::to_string(loopStart) +
                  " cannot be placed on the PSX 28-sample grid inside the rate band " +
                  std::to_string(static_cast<std::uint32_t>(targetRate * 0.70)) + ".." +
                  std::to_string(static_cast<std::uint32_t>(targetRate * 1.40)) + " Hz");
    }
    // The stored material: the source bytes plus `copies` whole-body repeats (the solver's splice law,
    // docs/167 §167.5.5 / loop_alignment.h:15-36). The loop then starts at the solver's source offset.
    std::vector<std::int16_t> extended(pcm.begin(), pcm.end());
    for (std::size_t copy = 0; copy < plan.copies; ++copy) {
      extended.insert(extended.end(), pcm.begin() + static_cast<std::ptrdiff_t>(loopStart), pcm.end());
    }
    if (plan.startSource >= extended.size()) {
      return fail("the loop solver placed the start past the material it built");
    }
    const std::size_t outputSamples = plan.outputSamples;
    encodedInput = play::resamplePcm(extended, sourceRate, plan.rate, static_cast<std::int64_t>(plan.startSource),
                                     true);
    if (encodedInput.size() < outputSamples) {
      return fail("resampling produced " + std::to_string(encodedInput.size()) + " samples, fewer than the " +
                  std::to_string(outputSamples) + " the loop plan requires");
    }
    encodedInput.resize(outputSamples);
    loopStartOut = static_cast<std::int64_t>(plan.startOutput);
    row.rateHz = static_cast<int>(std::lround(plan.rate));
    const play::AdpcmStream encoded =
        play::encodeSpuAdpcm(encodedInput, loopStartOut);
    if (!encoded.looped) return fail("the PSX encoder did not mark the stream looped");
    const std::size_t expectedBlock = static_cast<std::size_t>(loopStartOut) / 28;
    if (encoded.loopBlock != expectedBlock) {
      return fail("the PSX encoder moved the loop block: expected " + std::to_string(expectedBlock) +
                  ", got " + std::to_string(encoded.loopBlock));
    }
    row.blocks = encoded.blocks;
    row.loopBlock = encoded.loopBlock;
    row.looped = true;
    row.pcmSamples = static_cast<std::uint32_t>(outputSamples);
    // The loop's own pitch consequence: the coded loop is (startOut..end) at `rate`; its ideal length is
    // (material - startSource) * rate / sourceRate. Fine tune absorbs the residual (capped by the
    // report so a residual cannot silently detune a whole row).
    const double idealLoopSamples =
        static_cast<double>(extended.size() - plan.startSource) * plan.rate / sourceRate;
    const double actualLoopSamples = static_cast<double>(outputSamples - plan.startOutput);
    if (idealLoopSamples > 0.0 && actualLoopSamples > 0.0) {
      row.loopResidualCents = static_cast<int>(
          std::lround(1200.0 * std::log2(idealLoopSamples / actualLoopSamples)));
    }
  } else {
    // One-shot: store at the target rate, resampling only when it differs.
    if (std::fabs(targetRate - sourceRate) < 0.5) {
      encodedInput.assign(pcm.begin(), pcm.end());
      row.rateHz = static_cast<int>(std::lround(sourceRate));
    } else {
      encodedInput = play::resamplePcm(pcm, sourceRate, targetRate, -1, false);
      row.rateHz = static_cast<int>(std::lround(targetRate));
    }
    const play::AdpcmStream encoded = play::encodeSpuAdpcm(encodedInput, -1);
    row.blocks = encoded.blocks;
    row.looped = false;
    row.pcmSamples = static_cast<std::uint32_t>(encodedInput.size());
  }
  if (row.blocks.empty()) return fail("the PSX encoder produced no blocks");
  row.ok = true;
  row.unityKeyFull = unityKeyFullForRate(static_cast<double>(row.rateHz), sourceRate, referenceKey);
  row.unityKey = static_cast<int>(std::lround(row.unityKeyFull));
  row.fineTuneCents = static_cast<int>(std::lround((row.unityKeyFull - row.unityKey) * 100.0)) +
                      (row.looped ? -row.loopResidualCents : 0);
  // The round trip is measured against the encoder's OWN input padded exactly as the encoder padded it.
  std::vector<std::int16_t> padded(encodedInput.begin(), encodedInput.end());
  padded.resize(row.blocks.size() / 16u * 28u, 0);
  row.snrDb = measureEncodeSnr(row.blocks, padded);
  return row;
}

}  // namespace

std::vector<std::int16_t> synthesiseSm64Wave(int wave) {
  const std::uint8_t index = syntheticWaveIndex(wave);
  if (index > 3) return {};
  std::vector<std::int16_t> body(kSyntheticWaveSamples);
  const double amplitude = 24000.0;
  for (std::size_t i = 0; i < body.size(); ++i) {
    const double phase = static_cast<double>(i) / static_cast<double>(body.size());
    double value = 0.0;
    switch (index) {
      case 0:  // sawtooth: -1..+1 rising
        value = 2.0 * phase - 1.0;
        break;
      case 1:  // triangle: -1..+1..-1
        value = 1.0 - 4.0 * std::fabs(phase - 0.5);
        break;
      case 2:  // sine
        value = std::sin(2.0 * 3.14159265358979323846 * phase);
        break;
      default:  // square
        value = phase < 0.5 ? 1.0 : -1.0;
        break;
    }
    body[i] = static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0, 1.0) * amplitude));
  }
  return body;
}

namespace {

// ===================================================================================================
// 6. THE BUILD: resolve -> decode -> plan -> encode -> bake -> report
// ===================================================================================================

// The identity of one encoded PCM payload (the transcode is done once per identity).
struct SlotKey {
  int kind = 0;          // 0 sampled, 1 synthetic wave
  int bank = 0;
  int sample = -1;       // the parsed sample record index
  int wave = -1;         // the synthetic wave id
  long long tuningPpm = 0;  // the TunedSample tuning, quantised (a sample may be used at different tunings)

  [[nodiscard]] bool operator<(const SlotKey& other) const noexcept {
    return std::tie(kind, bank, sample, wave, tuningPpm) <
           std::tie(other.kind, other.bank, other.sample, other.wave, other.tuningPpm);
  }
};

struct Slot {
  bool ok = false;
  std::string error;
  std::vector<std::int16_t> pcm;      // trimmed to the playable sample count
  std::int64_t loopStart = -1;
  double sourceRateHz = 32000.0;
  double referenceKey = 60.0;         // 60 melodic, 0 percussion
  std::uint32_t sourceBytes = 0;
  bool synthetic = false;
  EncodedRow encoded;
};

struct ResolvedUse {
  bool ok = false;
  bool silent = false;              // a use the source itself plays silently (no zone) — reported, not built
  std::string error;
  SlotKey slotKey;
  int soundfont = 0;
  int operand = 0;
  int key = -1;
  int keyLow = 0;
  int keyHigh = 127;
  int sourceKind = 0;
  int program = 0;                  // the source instrument operand (what a 0xA1 would carry into the source)
  double pan = -1.0;                // drums only: 0..128, -1 = do not override
  int envelope = -1;
  int releaseRate = 0;
  std::string label;
  int drumIndex = -1;
};

[[nodiscard]] int clampKey(int key) { return std::clamp(key, 0, 127); }

// The engine's instrument slot search (docs/165 §7.3): clamp an out-of-range index to the last slot, then
// walk DOWN while the slot is empty. -1 when no usable slot exists.
[[nodiscard]] int resolveInstrumentSlot(const Sm64Bank& bank, int operand) {
  if (bank.instruments.empty()) return -1;
  int index = std::min<int>(std::max(operand, 0), static_cast<int>(bank.instruments.size()) - 1);
  while (index >= 0 && !bank.instruments[static_cast<std::size_t>(index)].present) --index;
  return index;
}

// The engine's zone selection (docs/165 §7.3): below low => low, <= hi => normal, above => high.
[[nodiscard]] const Sm64TunedSample* selectZone(const Sm64Instrument& instrument, int key) {
  if (key < instrument.normalLow) return &instrument.low;
  if (key <= instrument.normalHigh) return &instrument.normal;
  return &instrument.high;
}

[[nodiscard]] ResolvedUse resolveUse(const Sm64BankSet& set, const N64ProgramUse& use) {
  ResolvedUse resolved;
  resolved.soundfont = use.soundfont;
  resolved.operand = use.operand;
  resolved.key = use.key;
  resolved.program = use.operand;
  const auto fail = [&resolved](std::string message) {
    resolved.ok = false;
    resolved.error = std::move(message);
    return resolved;
  };
  if (use.soundfont < 0 || static_cast<std::size_t>(use.soundfont) >= set.banks.size()) {
    return fail("bank " + std::to_string(use.soundfont) + " is outside the parsed " +
                std::to_string(set.banks.size()) + "-bank .ctl");
  }
  const Sm64Bank& bank = set.banks[static_cast<std::size_t>(use.soundfont)];
  switch (use.kind) {
    case N64UseKind::Instrument: {
      const int slot = resolveInstrumentSlot(bank, use.operand);
      if (slot < 0) return fail("bank " + std::to_string(use.soundfont) + " has no instrument for operand " +
                                std::to_string(use.operand));
      const Sm64Instrument& instrument = bank.instruments[static_cast<std::size_t>(slot)];
      const int key = use.key >= 0 ? clampKey(use.key) : 60;
      const Sm64TunedSample* zone = selectZone(instrument, key);
      if (zone->sample < 0) {
        return fail("bank " + std::to_string(use.soundfont) + " instrument " + std::to_string(slot) +
                    " has no sample for key " + std::to_string(key));
      }
      resolved.ok = true;
      resolved.slotKey = SlotKey{0, use.soundfont, zone->sample, -1,
                                static_cast<long long>(std::llround(zone->tuning * 1e6))};
      resolved.key = key;
      resolved.keyLow = instrument.normalLow;
      resolved.keyHigh = instrument.normalHigh;
      resolved.sourceKind = (instrument.low.present() || instrument.high.present()) ? 2 : 0;
      resolved.envelope = instrument.envelope;
      resolved.releaseRate = instrument.releaseRate;
      resolved.label = "bank " + std::to_string(use.soundfont) + " instrument " +
                       std::to_string(slot) + " (key " + std::to_string(key) + ")";
      (void)zone;
      return resolved;
    }
    case N64UseKind::DrumList: {
      if (bank.drums.empty()) {
        return fail("bank " + std::to_string(use.soundfont) + " has no drum kit (instrument 0x7F)");
      }
      const int index = use.key >= 0 ? std::min<int>(use.key, static_cast<int>(bank.drums.size()) - 1) : 0;
      const Sm64Drum& drum = bank.drums[static_cast<std::size_t>(index)];
      if (!drum.present || drum.sample.sample < 0) {
        return fail("bank " + std::to_string(use.soundfont) + " drum " + std::to_string(index) +
                    " is an empty kit slot");
      }
      resolved.ok = true;
      resolved.slotKey = SlotKey{0, use.soundfont, drum.sample.sample, -1,
                                static_cast<long long>(std::llround(drum.sample.tuning * 1e6))};
      resolved.key = use.key;
      resolved.keyLow = index;
      resolved.keyHigh = index;
      resolved.sourceKind = 1;
      resolved.envelope = drum.envelope;
      resolved.releaseRate = drum.releaseRate;
      resolved.pan = static_cast<double>(std::clamp(drum.pan, 0, 128));
      resolved.drumIndex = index;
      resolved.label = "bank " + std::to_string(use.soundfont) + " drum " + std::to_string(index);
      return resolved;
    }
    case N64UseKind::SyntheticWave: {
      const std::uint8_t index = syntheticWaveIndex(use.operand);
      if (index > 3) {
        return fail("synthetic wave " + hex8(static_cast<std::uint32_t>(use.operand)) +
                    " is outside the four SM64 waves (0x80..0x83)");
      }
      resolved.ok = true;
      resolved.slotKey = SlotKey{1, use.soundfont, -1, use.operand, 0};
      resolved.key = use.key >= 0 ? clampKey(use.key) : 60;
      resolved.keyLow = 0;
      resolved.keyHigh = 127;
      resolved.sourceKind = 4;
      resolved.envelope = -1;
      resolved.releaseRate = 0;
      resolved.label = std::string("synthetic wave ") +
                       (index == 0 ? "sawtooth" : index == 1 ? "triangle" : index == 2 ? "sine" : "square");
      return resolved;
    }
    case N64UseKind::SfxList:
      return fail("operand " + std::to_string(use.operand) +
                  " names the per-font SFX list, which this ABI does not have (docs/165 §7.3)");
    case N64UseKind::ChannelInstrument:
      return fail("operand 0xFF (channel-instrument sentinel) reached the bank builder unresolved: the "
                  "importer must resolve it against the channel's instrument");
    case N64UseKind::Unknown:
      break;
  }
  return fail("instrument operand " + std::to_string(use.operand) + " cannot be classified");
}

[[nodiscard]] std::string codeNameText(Code code);

// Decoded-PCM cache entry construction for one slot (the VADPCM decoder is the only new DSP here).
[[nodiscard]] Slot buildSlot(const Sm64BankSet& set, const SlotKey& key, const N64BankOptions& options) {
  Slot slot;
  if (key.kind == 1) {  // synthetic wave
    slot.pcm = synthesiseSm64Wave(key.wave);
    if (slot.pcm.empty()) {
      slot.error = "the synthetic wave generator returned no samples";
      return slot;
    }
    slot.loopStart = 0;
    slot.sourceRateHz = 44100.0;
    slot.referenceKey = 60.0;
    slot.synthetic = true;
    slot.ok = true;
    return slot;
  }
  const Sm64Bank& bank = set.banks[static_cast<std::size_t>(key.bank)];
  const Sm64SampleRecord& record = bank.samples[static_cast<std::size_t>(key.sample)];
  if (record.payloadOffset > set.tblBytes.size() ||
      set.tblBytes.size() - record.payloadOffset < record.sampleSize) {
    slot.error = "sample record " + std::to_string(record.index) + " of bank " + std::to_string(key.bank) +
                 " leaves the .tbl blob";
    return slot;
  }
  const std::span<const std::uint8_t> payload(set.tblBytes.data() + record.payloadOffset,
                                              record.sampleSize);
  VadpcmDecodeOptions decodeOptions;
  decodeOptions.useLoopState = true;
  decodeOptions.maxSamples = std::max(options.maxSampleBytes / 2u, 1024u);
  const Result<VadpcmPcm> decoded = decodeVadpcm(payload, record.book, &record.loop, decodeOptions);
  if (!decoded.ok()) {
    slot.error = "sample record " + std::to_string(record.index) + " of bank " + std::to_string(key.bank) +
                 " could not be decoded: " + codeNameText(decoded.error.code) + ": " +
                 decoded.error.detail;
    return slot;
  }
  slot.pcm = decoded->pcm;
  if (record.decodedSamples != 0 && slot.pcm.size() > record.decodedSamples) {
    slot.pcm.resize(record.decodedSamples);
  }
  // The playable length: the loop record's `end` is the sample count the engine plays (docs/165 §11.4);
  // a one-shot with end 0 is malformed but a whole decode is better than silence.
  std::size_t playable = record.loop.end == 0 ? slot.pcm.size()
                                              : std::min<std::size_t>(record.loop.end, slot.pcm.size());
  if (record.hasLoop && record.loop.start < playable) {
    slot.loopStart = static_cast<std::int64_t>(record.loop.start);
  } else if (record.hasLoop) {
    slot.error = "the loop start is past the decoded length";
    return slot;
  }
  if (playable == 0) {
    slot.error = "the decoded sample is empty";
    return slot;
  }
  slot.pcm.resize(playable);
  slot.sourceBytes = record.sampleSize;
  slot.sourceRateHz = 32000.0 * static_cast<double>(key.tuningPpm) / 1e6;
  if (!(slot.sourceRateHz > 0.0)) slot.sourceRateHz = 32000.0;
  slot.referenceKey = 60.0;
  slot.ok = true;
  if (slot.pcm.size() > options.maxSampleBytes / 2u) {
    slot.ok = false;
    slot.error = "the decoded sample is larger than N64BankOptions::maxSampleBytes";
  }
  return slot;
}

[[nodiscard]] std::string codeNameText(Code code) {
  switch (code) {
    case Code::Ok: return "Ok";
    case Code::TooSmall: return "TooSmall";
    case Code::BadSignature: return "BadSignature";
    case Code::UnsupportedVersion: return "UnsupportedVersion";
    case Code::CorruptHeader: return "CorruptHeader";
    case Code::CrcMismatch: return "CrcMismatch";
    case Code::Inflate: return "Inflate";
    case Code::BadPsxExe: return "BadPsxExe";
    case Code::Io: return "Io";
    case Code::LibMissing: return "LibMissing";
    case Code::LibDepthExceeded: return "LibDepthExceeded";
    case Code::NoSequence: return "NoSequence";
    case Code::UnknownOpcode: return "UnknownOpcode";
    case Code::UndefinedOpcode: return "UndefinedOpcode";
    case Code::TrackOutOfRange: return "TrackOutOfRange";
    case Code::EventLimit: return "EventLimit";
    case Code::UnsupportedValue: return "UnsupportedValue";
  }
  return "Unknown";
}

constexpr std::size_t kMaxPrograms = 128;
constexpr std::size_t kMelodicProgramLimit = 64;  // 0..63; drums own 64..127 (kPercussionProgramBase)
constexpr std::array<double, 5> kAramDownshifts{1.0, 0.75, 0.5, 0.375, 0.25};

}  // namespace

Result<N64BankBuild> buildN64Bank(const SoundfontSet& soundfonts, std::span<const N64ProgramUse> uses,
                                  const N64BankOptions& options) {
  Result<N64BankBuild> result;
  N64BankBuild& build = result.value;
  const auto fail = [&result](std::string message) {
    result.error = Error{Code::UnsupportedValue, std::move(message), 0};
    return result;
  };
  if (soundfonts.model != N64BankModel::Sm64Ctl) {
    return fail("buildN64Bank: this increment implements the Sm64Ctl (.ctl/.tbl) bank model only; the "
                "OotSoundfont model is refused by name until its parser lands (docs/168 N2)");
  }
  const Sm64BankSet& set = soundfonts.sm64;
  if (set.tblBytes.empty() || set.banks.empty()) {
    return fail("buildN64Bank: the parsed set has no banks or no .tbl sample bytes");
  }
  if (options.maxArticulations <= 0) {
    return fail("N64BankOptions::maxArticulations is zero: no articulation could be built");
  }
  build.bank.spuDest = options.spuBase;
  build.bank.programMapIsPerSong = true;
  build.bank.id = 0;
  if (uses.empty()) {
    build.diagnostics.push_back("no (instrument, key) uses were requested; the bank is empty");
    build.fitsAram = true;
    return result;
  }

  // ---- 1. resolve the uses to the source records and decode their PCM ----------------------------
  std::vector<ResolvedUse> resolved(uses.size());
  std::map<SlotKey, Slot> slots;
  std::map<std::string, int> unresolvedReasons;
  std::set<int> banksUsed;
  int usesResolved = 0;
  for (std::size_t i = 0; i < uses.size(); ++i) {
    resolved[i] = resolveUse(set, uses[i]);
    if (!resolved[i].ok) {
      ++build.usesUnresolved;
      ++unresolvedReasons[resolved[i].error];
      continue;
    }
    ++usesResolved;
    banksUsed.insert(resolved[i].soundfont);
    auto slotIt = slots.find(resolved[i].slotKey);
    if (slotIt == slots.end()) {
      Slot slot = buildSlot(set, resolved[i].slotKey, options);
      slot.referenceKey = resolved[i].drumIndex >= 0 ? 0.0 : 60.0;
      slotIt = slots.emplace(resolved[i].slotKey, std::move(slot)).first;
    }
  }
  // A slot that cannot be decoded fails every use that reaches it, named by the slot's reason.
  for (std::size_t i = 0; i < uses.size(); ++i) {
    ResolvedUse& use = resolved[i];
    if (!use.ok) continue;
    const Slot& slot = slots.find(use.slotKey)->second;
    if (!slot.ok) {
      use.ok = false;
      use.error = slot.error;
      --usesResolved;
      ++build.usesUnresolved;
      ++unresolvedReasons[slot.error];
    }
  }
  build.usesResolved = usesResolved;
  if (usesResolved == 0) {
    build.diagnostics.push_back("bank model: sm64 .ctl/.tbl (38-bank family)");
    build.diagnostics.push_back("uses: 0 of " + std::to_string(uses.size()) + " resolved");
    for (const auto& [reason, count] : unresolvedReasons) {
      build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
    }
    result.error = Error{Code::UnsupportedValue,
                         "buildN64Bank: no use resolved, so the song would sound nothing", 0};
    return result;
  }

  // ---- 2. encode every slot, then fit the ARAM window -------------------------------------------
  const double baseTargetRate = [&] {
    if (options.resampleTo44100) return 44100.0;
    return 0.0;  // per-slot: the sample's own rate
  }();
  std::size_t encodedTotal = 0;
  double aramScale = 1.0;
  auto encodeAll = [&](double scale) {
    encodedTotal = 0;
    for (auto& [key, slot] : slots) {
      if (!slot.ok) continue;
      const double target = baseTargetRate > 0.0 ? baseTargetRate : slot.sourceRateHz * scale;
      if (baseTargetRate == 0.0 && std::fabs(scale - 1.0) < 1e-9) {
        slot.encoded = encodeRow(slot.pcm, slot.loopStart, slot.sourceRateHz, slot.sourceRateHz,
                                 slot.referenceKey, options);
      } else {
        slot.encoded = encodeRow(slot.pcm, slot.loopStart, slot.sourceRateHz, target,
                                 slot.referenceKey, options);
      }
      if (slot.encoded.ok) encodedTotal += slot.encoded.blocks.size();
    }
  };
  const std::uint64_t usableAram =
      options.aramBudget > options.spuBase ? options.aramBudget - options.spuBase : 0;
  encodeAll(1.0);
  bool fitted = encodedTotal <= usableAram;
  bool policyExhausted = false;
  if (!fitted && options.fitAram) {
    for (const double scale : kAramDownshifts) {
      if (std::fabs(scale - 1.0) < 1e-9) continue;
      aramScale = scale;
      encodeAll(scale);
      if (encodedTotal <= usableAram) {
        fitted = true;
        break;
      }
    }
    policyExhausted = !fitted;
  }
  build.fitsAram = fitted;
  // An encoding failure this late is a named per-use refusal (a loop the grid cannot hold, etc.).
  for (std::size_t i = 0; i < uses.size(); ++i) {
    ResolvedUse& use = resolved[i];
    if (!use.ok) continue;
    const Slot& slot = slots.find(use.slotKey)->second;
    if (!slot.encoded.ok) {
      use.ok = false;
      use.error = slot.encoded.error;
      --usesResolved;
      ++build.usesUnresolved;
      ++unresolvedReasons[use.error];
    }
  }
  build.usesResolved = usesResolved;

  // ---- 3. bake the programs: melodic 0..63, drums at kPercussionProgramBase + index ---------------
  struct ArtKey {
    SlotKey slot;
    int envelope = -1;
    int key = -1;  // drums only (unity depends on the source key)

    [[nodiscard]] bool operator<(const ArtKey& other) const noexcept {
      return std::tie(slot, envelope, key) < std::tie(other.slot, other.envelope, other.key);
    }
  };
  struct ArtRow {
    int slotIndex = 0;
    int program = 0;
    int drumIndex = -1;
    EnvelopeChoice envelope;
    bool looped = false;
    int rateHz = 0;
    int loopResidualCents = 0;
  };
  std::map<SlotKey, int> slotIndex;
  int nextSlot = 0;
  for (auto& [key, slot] : slots) {
    (void)slot;
    slotIndex.emplace(key, nextSlot++);
  }
  std::map<ArtKey, int> articulationByKey;
  std::map<int, int> programToArticulation;
  std::map<int, int> articulationToProgram;  // index -> the 0xA1 operand that reaches it
  std::vector<ArtRow> articulationRows;
  std::vector<int> programArtIds;
  int nextMelodicProgram = 0;
  std::map<std::pair<int, int>, EnvelopeChoice> envelopeCache;
  for (std::size_t i = 0; i < uses.size(); ++i) {
    const ResolvedUse& use = resolved[i];
    if (!use.ok) {
      build.modelProgram.push_back(-1);
      build.samples.emplace_back();
      continue;
    }
    const Slot& slot = slots.find(use.slotKey)->second;
    const int slotIdx = slotIndex.find(use.slotKey)->second;
    // The envelope fields are chosen per (envelope block, release rate): one measurement per class.
    EnvelopeChoice choice;
    const std::pair<int, int> envelopeKey{use.envelope, use.releaseRate};
    const auto envelopeIt = envelopeCache.find(envelopeKey);
    if (envelopeIt != envelopeCache.end()) {
      choice = envelopeIt->second;
    } else {
      Sm64Envelope envelope =
          use.envelope >= 0 && static_cast<std::size_t>(use.envelope) <
                                   set.banks[static_cast<std::size_t>(use.soundfont)].envelopes.size()
              ? set.banks[static_cast<std::size_t>(use.soundfont)]
                    .envelopes[static_cast<std::size_t>(use.envelope)]
              : defaultSm64Envelope();
      if (use.envelope < 0) envelope = defaultSm64Envelope();
      choice = choosePsxEnvelope(measureSm64Envelope(envelope, use.releaseRate));
      envelopeCache.emplace(envelopeKey, choice);
    }
    const ArtKey artKey{use.slotKey, use.envelope, use.drumIndex >= 0 ? use.key : -1};
    auto artIt = articulationByKey.find(artKey);
    if (artIt == articulationByKey.end()) {
      const int artIndex = static_cast<int>(build.bank.articulations.size());
      if (artIndex >= std::min<int>(options.maxArticulations, static_cast<int>(kMaxPrograms))) {
        return fail("this song resolves to more than " + std::to_string(options.maxArticulations) +
                    " articulations; the model's 0xA1 program operand is one byte (max 128)");
      }
      int program = 0;
      if (use.drumIndex >= 0) {
        if (use.drumIndex >= static_cast<int>(kMelodicProgramLimit)) {
          return fail("drum index " + std::to_string(use.drumIndex) +
                      " cannot be baked: drum programs live at " +
                      std::to_string(play::AkaoBank::kPercussionProgramBase) +
                      "..127 and only 64 fit (docs/167 §167.5.3)");
        }
        program = static_cast<int>(play::AkaoBank::kPercussionProgramBase) + use.drumIndex;
        if (programToArticulation.count(program) != 0) {
          return fail("drum " + std::to_string(use.drumIndex) +
                      " needs one articulation but the program slot " + std::to_string(program) +
                      " is already taken; a source key-split inside one drum is not expressible");
        }
        play::AkaoArticulation art;
        art.spuStart = 0;  // assigned after the sample section is laid out
        art.spuLoop = 0;
        art.adsrFields = choice.fields;
        art.adsr = play::adsrFromFields(choice.fields.data());
        art.unityKey = slot.encoded.unityKey;
        art.fineTuneCents = slot.encoded.fineTuneCents;
        art.drumUnityKey = art.unityKey;
        art.percussionIndex = static_cast<std::int16_t>(use.drumIndex);
        art.percussionPan = static_cast<std::int16_t>(
            std::clamp(static_cast<int>(std::lround(use.pan < 0.0 ? 64.0 : use.pan)), 0, 127));
        art.storedRateHz = static_cast<std::uint32_t>(slot.encoded.rateHz);
        build.bank.articulations.push_back(art);
      } else {
        if (nextMelodicProgram >= static_cast<int>(kMelodicProgramLimit)) {
          return fail("this song resolves to more than 64 melodic programs (0..63); the model's "
                      "0xA1 program operand cannot address a 65th (docs/167 §167.5.3)");
        }
        program = nextMelodicProgram++;
        play::AkaoArticulation art;
        art.spuStart = 0;
        art.spuLoop = 0;
        art.adsrFields = choice.fields;
        art.adsr = play::adsrFromFields(choice.fields.data());
        art.unityKey = slot.encoded.unityKey;
        art.fineTuneCents = slot.encoded.fineTuneCents;
        art.storedRateHz = static_cast<std::uint32_t>(slot.encoded.rateHz);
        build.bank.articulations.push_back(art);
      }
      artIt = articulationByKey.emplace(artKey, artIndex).first;
      programToArticulation[program] = artIndex;
      articulationToProgram[artIndex] = program;
      ArtRow row;
      row.slotIndex = slotIdx;
      row.program = program;
      row.drumIndex = use.drumIndex;
      row.envelope = choice;
      row.looped = slot.encoded.looped;
      row.rateHz = slot.encoded.rateHz;
      row.loopResidualCents = slot.encoded.loopResidualCents;
      articulationRows.push_back(row);
    }
    const int artIndex = artIt->second;
    build.modelProgram.push_back(articulationToProgram[artIndex]);
    N64TranscodedSample sample;
    sample.soundfont = use.soundfont;
    sample.program = use.program;
    sample.key = use.key;
    sample.keyLow = use.keyLow;
    sample.keyHigh = use.keyHigh;
    sample.modelProgram = artIndex;
    sample.sourceCodec = slot.synthetic ? -1 : 0;
    sample.sourceKind = use.sourceKind;
    sample.sourceRateHz = slot.sourceRateHz;
    sample.sourceBytes = slot.sourceBytes;
    sample.encodedBytes = slot.encoded.blocks.size();
    sample.pcmSamples = slot.encoded.pcmSamples;
    sample.looped = slot.encoded.looped;
    sample.sourceLoopSample = slot.loopStart < 0 ? 0 : static_cast<std::uint32_t>(slot.loopStart);
    sample.encodedRateHz = slot.encoded.rateHz;
    sample.unityKey = slot.encoded.unityKey;
    sample.fineTuneCents = slot.encoded.fineTuneCents;
    sample.snrDb = slot.encoded.snrDb;
    sample.label = use.label;
    build.samples.push_back(std::move(sample));
    if (slot.encoded.looped) {
      ++build.loopedSamples;
    }
  }

  // ---- 4. lay the sample section out and assign absolute SPU addresses ---------------------------
  std::uint32_t offset = 0;
  std::map<int, std::pair<std::uint32_t, std::uint32_t>> slotLayout;  // slotIndex -> {start, loop}
  for (auto& [key, slot] : slots) {
    if (!slot.encoded.ok) continue;
    const std::uint32_t start = options.spuBase + offset;
    const std::uint32_t loop =
        slot.encoded.looped ? start + static_cast<std::uint32_t>(slot.encoded.loopBlock * 16u) : start;
    slotLayout[slotIndex.find(key)->second] = {start, loop};
    build.bank.samples.insert(build.bank.samples.end(), slot.encoded.blocks.begin(),
                              slot.encoded.blocks.end());
    offset += static_cast<std::uint32_t>(slot.encoded.blocks.size());
  }
  build.bank.sampleSize = offset;
  build.bank.sampleOffsetInImage = 0;
  for (std::size_t a = 0; a < build.bank.articulations.size(); ++a) {
    const auto& layout = slotLayout.find(articulationRows[a].slotIndex);
    if (layout == slotLayout.end()) continue;
    build.bank.articulations[a].spuStart = layout->second.first;
    build.bank.articulations[a].spuLoop = layout->second.second;
  }
  build.bank.programMap.assign(kMaxPrograms, -1);
  for (const auto& [program, art] : programToArticulation) {
    if (program >= 0 && static_cast<std::size_t>(program) < build.bank.programMap.size()) {
      build.bank.programMap[static_cast<std::size_t>(program)] = art;
    }
  }
  // ---- 5. counts + the report ------------------------------------------------------------------
  int sampleKinds[5] = {0, 0, 0, 0, 0};
  int saturated = 0;
  int held = 0;
  double worstSnr = 1e9;
  int worstLoopCents = 0;
  std::uint32_t sourceBytesTotal = 0;
  for (const N64TranscodedSample& sample : build.samples) {
    if (sample.modelProgram < 0) continue;
    const int kind = std::clamp(sample.sourceKind, 0, 4);
    ++sampleKinds[kind];
    sourceBytesTotal += sample.sourceBytes;
    worstSnr = std::min(worstSnr, sample.snrDb);
    worstLoopCents = std::max(worstLoopCents, std::abs(sample.fineTuneCents));
  }
  for (const ArtRow& row : articulationRows) {
    if (row.envelope.saturated) ++saturated;
    if (row.envelope.held) ++held;
    worstLoopCents = std::max(worstLoopCents, std::abs(row.loopResidualCents));
  }
  for (const auto& [key, slot] : slots) {
    if (!slot.ok || !slot.encoded.ok || !slot.encoded.looped) continue;
    if (std::fabs(static_cast<double>(slot.encoded.rateHz) - slot.sourceRateHz) < 0.5) {
      ++build.exactGridSamples;
    } else {
      ++build.loopExtendedSamples;
    }
  }
  build.sampleInstruments = sampleKinds[0];
  build.drumInstruments = sampleKinds[1];
  build.keySplitInstruments = sampleKinds[2];
  build.sfxInstruments = sampleKinds[3];
  build.syntheticWaveInstruments = sampleKinds[4];
  build.samplesTranscoded = static_cast<int>(slotLayout.size());
  build.sourceSampleBytes = sourceBytesTotal;
  build.encodedSampleBytes = static_cast<std::uint32_t>(build.bank.samples.size());
  build.worstSnrDb = build.samples.empty() || worstSnr > 100.0 ? 0.0 : worstSnr;
  build.worstLoopCents = worstLoopCents;
  build.envelopeRows = static_cast<int>(articulationRows.size());
  build.envelopeSaturated = saturated;
  build.envelopeHeld = held;
  build.bank.articulationNames.clear();
  build.rows.clear();
  for (const ArtRow& row : articulationRows) {
    codec::akao::SourceInstrument instrument;
    instrument.row = row.program;
    instrument.program = row.program;
    instrument.label = "bank " + std::to_string(build.bank.id) + " program " + std::to_string(row.program);
    instrument.drumKit = row.drumIndex >= 0;
    instrument.directArt = row.program;
    build.rows.push_back(std::move(instrument));
  }

  // ---- 6. diagnostics: one deterministic line per class of fact or approximation ----------------
  const std::string songName = options.songLabel.empty() ? "this song" : ("'" + options.songLabel + "'");
  build.diagnostics.push_back("bank model: sm64 .ctl/.tbl (" + std::to_string(set.banks.size()) +
                              " bank(s), " + std::to_string(banksUsed.size()) + " used by the song)");
  build.diagnostics.push_back("uses: " + std::to_string(build.usesResolved) + " of " +
                              std::to_string(uses.size()) + " resolved (banks " +
                              std::to_string(banksUsed.size()) + "); kinds sample " +
                              std::to_string(sampleKinds[0]) + ", key-split " +
                              std::to_string(sampleKinds[2]) + ", drum " + std::to_string(sampleKinds[1]) +
                              ", synthetic-wave " + std::to_string(sampleKinds[4]));
  build.diagnostics.push_back("samples: " + std::to_string(build.samplesTranscoded) +
                              " distinct payload(s), " + std::to_string(build.loopedSamples) +
                              " looped; " + std::to_string(build.sourceSampleBytes) + " source bytes -> " +
                              std::to_string(build.encodedSampleBytes) + " encoded bytes");
  build.diagnostics.push_back("encoder: worst SNR " + std::to_string(build.worstSnrDb) +
                              " dB; worst tuning residual " + std::to_string(build.worstLoopCents) +
                              " cents (folded into fineTuneCents)");
  build.diagnostics.push_back("envelopes: " + std::to_string(build.envelopeRows) +
                              " row(s) converted by measured time (" + std::to_string(build.envelopeHeld) +
                              " hang-sustain, " + std::to_string(build.envelopeSaturated) + " saturated)");
  build.diagnostics.push_back(
      "tuning: statement of convention — source pitch unit 39 maps to model key 60 "
      "(docs/165 §7.1: the unit's absolute pitch is a property of the sample set, not the format)");
  if (build.fitsAram) {
    build.diagnostics.push_back("ARAM: " + std::to_string(build.encodedSampleBytes) + " + base " +
                                std::to_string(options.spuBase) + " = " +
                                std::to_string(build.encodedSampleBytes + options.spuBase) + " of " +
                                std::to_string(options.aramBudget) + " bytes: fits");
  } else {
    const std::uint32_t used = build.encodedSampleBytes + options.spuBase;
    const std::uint32_t over = used > options.aramBudget ? used - options.aramBudget : 0;
    build.diagnostics.push_back("ARAM: OVER BUDGET by " + std::to_string(over) + " bytes (" +
                                std::to_string(used) + " of " + std::to_string(options.aramBudget) +
                                ") for song " + songName + (policyExhausted ? " after the downshift ladder" : ""));
  }
  for (const auto& [reason, count] : unresolvedReasons) {
    build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
  }
  result.error = Error{};
  return result;
}

}  // namespace akseq::codec::n64

