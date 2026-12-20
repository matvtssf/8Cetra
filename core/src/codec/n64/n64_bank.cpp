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

#include "akseq/codec/n64/n64_set.h"
#include "akseq/hub/envelope_matrix.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/play/psx_envelope_law.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iomanip>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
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

  // Returns the index of the (existing or new) use, or -1 when the note cannot be expressed as one. The
  // returned index is what N64ProgramUseSite::useIndex carries to the importer's 0xA1 bake.
  const auto addUse = [&](int bankOperand, int operand, int key, int trackIndex,
                          N64UseKind forcedKind) -> int {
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
      return -1;
    }
    if (kind == N64UseKind::Unknown) {
      ++list.unresolvedOperands;
      list.diagnostics.push_back("instrument operand " + std::to_string(operand) +
                                 " is outside every range the ABI defines");
      return -1;
    }
    const int dedupeKey = static_cast<int>(kind);
    if (!seen.emplace(soundfont, dedupeKey, operand, key).second) {
      ++list.usesDeduped;
      // The duplicate resolves to the use already collected; find its index (the set is keyed by the same
      // tuple, so a linear scan over `uses` is exact and the list is small).
      for (std::size_t i = 0; i < list.uses.size(); ++i) {
        const N64ProgramUse& use = list.uses[i];
        if (use.soundfont == soundfont && static_cast<int>(use.kind) == dedupeKey &&
            use.operand == operand && use.key == key) {
          return static_cast<int>(i);
        }
      }
      return -1;
    }
    N64ProgramUse use;
    use.soundfont = soundfont;
    use.kind = kind;
    use.operand = operand;
    use.key = key;
    use.trackIndex = trackIndex;
    list.uses.push_back(use);
    if (kind == N64UseKind::ChannelInstrument) ++list.channelInstrumentUses;
    return static_cast<int>(list.uses.size()) - 1;
  };

  for (const MmlChannel& channel : sequence.channels) {
    int channelOperand = channel.program;      // the last channel instrument select
    int bankOperand = channel.soundfont >= 0 ? channel.soundfont : 0;
    if (channelOperand < 0) channelOperand = -1;
    for (const MmlLayer& layer : channel.layers) {
      int layerOperand = -1;
      int noteOrdinal = 0;  // index among this layer's usable-key notes, matching N64ProgramUseSite
      for (const MmlCommand& command : layer.commands) {
        switch (command.kind) {
          case MmlCommandKind::Instrument: {
            if (command.argCount == 0) break;
            const int operand = command.args[0];
            if (command.section == kMmlSectionLayer) {
              layerOperand = operand;
            } else {
              channelOperand = operand;
            }
            break;
          }
          case MmlCommandKind::FontInstrument: {
            if (command.argCount >= 2) {
              bankOperand = command.args[0];
              const int operand = command.args[1];
              if (command.section == kMmlSectionLayer) {
                layerOperand = operand;
              } else {
                channelOperand = operand;
              }
            } else if (command.argCount == 1) {
              const int operand = command.args[0];
              if (command.section == kMmlSectionLayer) {
                layerOperand = operand;
              } else {
                channelOperand = operand;
              }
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
        int useIndex = -1;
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
            } else {
              ++list.channelInstrumentUses;
              useIndex = addUse(bankOperand, channelOperand, key, trackIndex, N64UseKind::Unknown);
            }
          } else {
            useIndex = addUse(bankOperand, operand, key, trackIndex, N64UseKind::Unknown);
          }
        } else if (channelOperand >= 0) {
          useIndex = addUse(bankOperand, channelOperand, key, trackIndex, N64UseKind::Unknown);
        } else {
          ++list.unresolvedOperands;
          list.diagnostics.push_back("note at track " + std::to_string(trackIndex) +
                                     " sounds before any instrument was selected");
        }
        // One site per note with a usable key, in walk order: the importer's 0xA1 bake walks the same
        // notes in the same order and uses `useIndex` (+ `N64BankBuild::modelProgram`) to pick the
        // program operand. A -1 site is a note the bank cannot voice; it gets no 0xA1 and is counted.
        N64ProgramUseSite site;
        site.channel = channel.index;
        site.layer = layer.index;
        site.noteOrdinal = noteOrdinal++;
        site.key = key;
        site.useIndex = useIndex;
        list.sites.push_back(site);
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
    // For percussive instruments or zero/low-sustain envelopes, release is evaluated from the
    // nominal envelope ceiling so the release tail does not cut off instantly.
    const double effectiveLevel01 = times.sustainLevel01 > 0.05 ? times.sustainLevel01 : 1.0;
    times.releaseSeconds = hub::n64Sm64ReleaseRateSeconds(releaseRate, effectiveLevel01);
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
  // THE AUDIT's per-segment fact (2026-11-10): which segment missed the >2x saturation bar and by how
  // much, so "9 saturated" names a measurable fit failure instead of a count without a cause.
  double worstRatio = 1.0;
  const char* worstSegment = "none";
  double worstWantedSeconds = 0.0;  // the script's own measured time for that segment
  double worstChosenSeconds = 0.0;  // what the chosen field delivers
  bool silentSustain = false;  // the script's sustain level is 0: the model holds the 0x800 nibble floor
  bool faded = false;          // the long fade mapped to a decreasing-sustain ramp
  Sm64EnvelopeTimes nativeTimes{};
};

[[nodiscard]] EnvelopeChoice choosePsxEnvelope(const Sm64EnvelopeTimes& times) {
  EnvelopeChoice choice;
  choice.nativeTimes = times;
  // Sustain: the level nibble is N => level = (N+1) * 0x800, and the sustain RATE is the all-bits-set
  // "never ticks" rate 0x7F, i.e. a HOLD at that level (chip/spu_adsr.h U-4; the NDS round's held-decay
  // approximation, docs/121 §5.6). Nibble 0xF means 0x8000 > the level ceiling, so the model skips the
  // decay segment entirely and the envelope holds at full attack level.
  const int sustainNibble = std::clamp(
      static_cast<int>(std::lround(times.sustainLevel01 * 16.0)) - 1, 0, 15);
  choice.fields[2] = static_cast<std::uint8_t>(sustainNibble);
  choice.silentSustain = times.sustainLevel01 <= 0.0;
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
  const double attackError = std::fabs(std::log(attackCandidates[static_cast<std::size_t>(attackRate)] / wantedAttack));
  choice.saturated = choice.saturated || attackError > 0.69;  // ~2x
  if (attackError > std::log(choice.worstRatio)) {
    choice.worstRatio = std::exp(attackError);
    choice.worstSegment = "attack";
    choice.worstWantedSeconds = wantedAttack;
    choice.worstChosenSeconds = attackCandidates[static_cast<std::size_t>(attackRate)];
  }
  // ---- decay: 16 shift fields; decay from the first record's level to the sustain level -----------
  // A script that decays TO SILENCE (sustain level 0) has no all-zero candidate table to fit: the level
  // 1.0 stand-in keeps the candidate ladder real so the DECAY TIME is still fitted (the auditable defect
  // this fixes: nearestByRatio over all-zero candidates returned the fastest shift with an infinite
  // error, snapping a long decay to near-instant). The sustain nibble cannot express silence either - the
  // model holds the 0x800 floor - and the report names that mapping.
  const double decayToLevel = times.sustainLevel01 > 0.0 ? times.sustainLevel01 * static_cast<double>(kEnvelopeMax)
                                                         : 1.0;
  const int decayShift = [&] {
    std::vector<double> candidates(16);
    for (int shift = 0; shift < 16; ++shift) {
      candidates[static_cast<std::size_t>(shift)] =
          psxExponentialDecreaseSeconds(shift, static_cast<double>(kEnvelopeMax), decayToLevel);
    }
    if (times.decaySeconds <= 0.0) {
      // A hold: choose the slowest decay (the model skips it entirely at nibble 0xF anyway).
      return 15;
    }
    const int best = nearestByRatio(candidates, times.decaySeconds);
    const double decayError = std::fabs(std::log(candidates[static_cast<std::size_t>(best)] / times.decaySeconds));
    choice.saturated = choice.saturated || decayError > 0.69;
    if (decayError > std::log(choice.worstRatio)) {
      choice.worstRatio = std::exp(decayError);
      choice.worstSegment = "decay";
      choice.worstWantedSeconds = times.decaySeconds;
      choice.worstChosenSeconds = candidates[static_cast<std::size_t>(best)];
    }
    return best;
  }();
  choice.fields[1] = static_cast<std::uint8_t>(decayShift);
  // ---- THE LONG FADE (the 2026-11-10 audit's envelope fix) ---------------------------------------
  // When the script's decay-to-sustain time exceeds the slowest DECAY field by more than the saturation
  // bar, the decay field cannot carry it - but the chip's SUSTAIN segment is a full ramp with its own
  // 5-bit shift and a decreasing mode (chip/spu_adsr.cpp Ramp: decrement 8..5 per 2^(shift-11) samples),
  // so the fade maps THERE: the decay field hands over at the peak level (a no-op drop), and a decreasing
  // linear sustain ramps from the peak toward silence over the script's own seconds. A note that ends
  // mid-fade releases from wherever the ramp is - which is what the engine's own point ladder shows too.
  const double slowestDecay =
      psxExponentialDecreaseSeconds(15, static_cast<double>(kEnvelopeMax), decayToLevel);
  // Near-silence sustains only: a decreasing SPU sustain always ramps to zero, so a script that fades to a
  // HALF-level hold (the SM64 fixture's 0.5) maps better as the held-decay approximation than as a ramp
  // past its hold level. The audit's Lon Lon rows fade to 0 - those are the ramps.
  //
  // EXACTLY-ZERO SUSTAIN ALWAYS TAKES THE RAMP (2026-11-12, user report: "release ADSR is too fast now in
  // End Credits C"). A script whose sustain level is 0 cannot be expressed by the decay field at all: the
  // field always hands over to the 0x800 sustain floor (6 %), which then HOLDS until key-off and releases
  // from 6 %, so the tail is the floor level times the release field instead of the script's fade. The
  // decreasing-sustain ramp is the only segment that reaches exact silence, so a decay-to-silence script
  // takes it whenever it has a decay time to express (any length: the ramp ladder is dense from microseconds
  // to hours). This is not the old "long fade the decay field cannot express" test (`slowestDecay * 2.0`,
  // which for a zero-sustain script degenerates to a 30 s threshold because the decay stand-in level is 1.0
  // and the decay therefore never qualifies). MEASURED on 82c End Credits C: the six decay-to-silence rows
  // carry ~0.83-1.25 s scripts; before this the chip faded to the 6 % floor in ~0.26 s, held it, and cut in
  // 0.0116-0.0929 s - against the oracle's 0.919 s median / 2.694 s max release on the same song.
  const bool zeroSustainFade = times.sustainLevel01 <= 0.0 && times.decaySeconds > 0.0;
  const bool longNearSilenceFade = times.decaySeconds > slowestDecay * 2.0 &&
                                   times.sustainLevel01 > 0.0 && times.sustainLevel01 <= 0.25;
  if (zeroSustainFade || longNearSilenceFade) {
    std::vector<double> sustainCandidates(128);
    for (int rate = 0; rate < 128; ++rate) {
      if (rate == 127) {
        sustainCandidates[static_cast<std::size_t>(rate)] = std::numeric_limits<double>::infinity();
        continue;  // the all-bits-set rate never updates (U-4)
      }
      const int shift = rate >> 2;
      const int decrement = 8 - (rate & 0x03);
      double seconds = 0.0;
      if (shift < 11) {
        const double scaledStep =
            static_cast<double>(decrement) * static_cast<double>(1u << (11 - shift));
        seconds = (static_cast<double>(kEnvelopeMax) / scaledStep) / 44100.0;
      } else {
        const double cycles = static_cast<double>(1ull << (shift - 11));
        seconds = (static_cast<double>(kEnvelopeMax) / static_cast<double>(decrement)) * cycles / 44100.0;
      }
      sustainCandidates[static_cast<std::size_t>(rate)] = seconds;
    }
    const int sustainRate = nearestByRatio(sustainCandidates, times.decaySeconds);
    choice.fields[2] = 15;  // the fade starts from the peak level
    choice.fields[1] = 15;  // the decay lands at the peak level: a no-op hand-over
    choice.fields[3] = static_cast<std::uint8_t>(sustainRate);
    choice.fields[6] = 2;   // sustain mode: decreasing, linear
    const double fadeError =
        std::fabs(std::log(sustainCandidates[static_cast<std::size_t>(sustainRate)] / times.decaySeconds));
    choice.worstRatio = std::exp(fadeError);
    choice.worstSegment = "decay-sustain-fade";
    choice.worstWantedSeconds = times.decaySeconds;
    choice.worstChosenSeconds = sustainCandidates[static_cast<std::size_t>(sustainRate)];
    choice.faded = true;
    // The fade path RE-EXPRESSES the decay time the decay field could not carry: the decay segment's own
    // saturation verdict is superseded by the ramp's fit.
    choice.saturated = fadeError > 0.69;
  }
  // ---- release: 32 shift fields ----------------------------------------------------------------
  const int releaseShift = [&] {
    std::vector<double> candidates(32);
    // THE LEVEL THE RELEASE IS FITTED FROM IS THE WANTED TIME'S OWN LEVEL (2026-11-12 fix). The source release
    // time is level-proportional: `measureSm64Envelope` computes `ticks = level/(24*releaseRate)` with
    // `level = effectiveLevel01 * kEnvelopeMax`, and `measureOotEnvelope` computes `level01 * scaleInv / 60`.
    // The chip's LINEAR release step is a CONSTANT (chip/spu_adsr.cpp Ramp: -8 per interval, independent of
    // level), so its duration is proportional to the starting level too. The candidate ladder must therefore
    // be measured from the SAME level as the wanted time, or the fit is short by that level: with the ladder
    // at full scale (the e71107bb change this corrects), a wanted time W is matched by a full-scale candidate
    // S(W), the chip then releases from L in S(W)*L = L*W seconds - the user's "the release envelopes are too
    // short compared to the original game" (a 0.5 script hold halves it, a 0.125 hold cuts it to an eighth).
    // The >0.05 stand-in is the rule the two source-time functions already use: a script that decays to
    // silence has no sustain level to start from, so BOTH sides take full scale and cannot drift apart.
    const double releaseLevel01 = times.sustainLevel01 > 0.05 ? times.sustainLevel01 : 1.0;
    const double releaseFrom = releaseLevel01 * static_cast<double>(kEnvelopeMax);
    for (int shift = 0; shift < 32; ++shift) {
      candidates[static_cast<std::size_t>(shift)] = psxLinearDecreaseSeconds(shift, releaseFrom, 1.0);
    }
    if (times.releaseHolds) {
      choice.saturated = true;
      choice.worstRatio = std::max(choice.worstRatio, std::numeric_limits<double>::infinity());
      choice.worstSegment = "release-hold";
      return 31;  // the release that never ticks
    }
    const int best = nearestByRatio(candidates, times.releaseSeconds);
    const double releaseError =
        std::fabs(std::log(candidates[static_cast<std::size_t>(best)] / times.releaseSeconds));
    choice.saturated = choice.saturated || releaseError > 0.69;
    if (releaseError > std::log(choice.worstRatio)) {
      choice.worstRatio = std::exp(releaseError);
      choice.worstSegment = "release";
      choice.worstWantedSeconds = times.releaseSeconds;
      choice.worstChosenSeconds = candidates[static_cast<std::size_t>(best)];
    }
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
  // THE LOOP-PLAN FALLBACK LADDER's provenance (docs/167 §167.5.5). `loopFitted` = the block-grid snap;
  // `loopDropped` = one-shot with the loop not in the model. `loopFallbackNote` is the named reason.
  bool loopFitted = false;
  bool loopDropped = false;
  std::string loopFallbackNote;
  int rateHz = 44100;
  double unityKeyFull = 60.0;  // before the integer/cents split
  int unityKey = 60;
  int fineTuneCents = 0;
  int loopResidualCents = 0;
  double snrDb = 0.0;
  // THE LOOP SEAM (docs/200 §200.5): the decoded wrap step divided by the loop body's median adjacent step.
  // 0 = not measured (a one-shot row); see the measurement in encodeRow for why this is the audible click.
  bool seamMeasured = false;
  double seamStepRatio = 0.0;
  // THE LOOP POINT THIS ROW ACTUALLY ENCODED, in source samples (the plan's startSource), next to the source's own
  // `AdpcmLoop.start`. A shift is the loop point MOVING, which the hardware never does (it reseeds the ADPCM state
  // at the recorded address) - the measurement docs/200 §200.4 records per song.
  std::size_t loopStartSource = 0;
  std::size_t sourceLoopStart = 0;
  // The same metric on the encoder's INPUT (the resampled source PCM): the source's own wrap step. A large
  // input seam means the material itself jumps; a small one with a large `seamStepRatio` is the encoder's.
  double inputSeamStepRatio = 0.0;
  // The wrap measured at the next 16-sample frame boundary instead of `loop.start` (see the hypothesis note in
  // encodeRow): the value the stored loop state seeds the hardware's decode to.
  double seamNextFrameStepRatio = 0.0;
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

// The pitch fold (docs/167 §167.5.4, law corrected 2026-11-10).
//
// THE PLAYER'S PITCH LAW IS ABSOLUTE: a voice at key K consumes `44100 * 2^((K - unityKey + F/100)/12)`
// stored samples per second, because the chip's register unity (0x1000) is 44100 Hz
// (`AkaoBank::pitchFor`; `chip::spu::kPitchUnity`). A row stored at `storedRate` samples per second
// reproduces its recorded pitch when consumed at `storedRate` (it was resampled onto that grid from
// `sourceRate`). The source engine's law is `rate = sourceRate * 2^((p - 39)/12)` (docs/165 §7.1), and the
// importer keeps the source's ABSOLUTE key (K == p). Matching the two at K == p:
//
//     44100 * 2^((p - U)/12) = storedRate * 2^((p - 39)/12)
//  => U = 39 + 12 * log2(44100 / storedRate)                       [referenceKey = 39]
//
// The key fact is that the fold is against the STORAGE rate: the default native-rate storage has
// storedRate == sourceRate, while `resampleTo44100` has storedRate == 44100, and both must play the same
// pitch at key 39. The law this replaced used referenceKey 60 and `storedRate / sourceRate`, which for
// native 32 kHz rows is a constant 60 / 0 - so every sampled row played 21 semitones below its source key
// and +5.62 semitones too high at once: "all instruments and drums sound wrong" (user, 2026-11-10),
// measured against the USF oracle. `sourceRate` stays in the signature for provenance; the fold itself is
// storage-rate and 44.1 kHz reference only.
constexpr double kPsxReferenceRate = 44100.0;
// The source engine's absolute-pitch unity (docs/165 §7.1: pitch unit 39 is the 1.0 frequency point), and
// therefore the model key the source's own keys are relative to (the importer keeps raw source keys).
constexpr double kN64SourcePitchUnity = 39.0;
[[nodiscard]] double unityKeyFullForRate(double storedRate, double sourceRate, double referenceKey) {
  if (!(storedRate > 0.0) || !(sourceRate > 0.0)) return referenceKey;
  return referenceKey + 12.0 * std::log2(kPsxReferenceRate / storedRate);
}

// A SNAP IS A FRACTIONAL CORRECTION, NOT A DIFFERENT LOOP: beyond this residual the block-grid rung refuses
// and the one-shot rung takes the row (the loop is dropped and named instead of misrepresented). One semitone
// is the widest a grid snap can be and still be the same loop; the measured real-ROM residuals are <= 30c.
constexpr int kMaxLoopSnapCents = 100;

// THE QUALITY WINDOW for a stored rate: within +-10 % of the preferred rate. The N64 engine's samples are
// 32000 Hz material and 4-bit ADPCM above that is inaudible, so a rate inside this window keeps the audible
// bandwidth; a larger divisor (the band floor) throws ~30 % of it away and an accidental upsampling copy
// costs memory for nothing. `log2(1.10)`.
constexpr double kQualityBandLog2 = 0.1375;

// THE GENERAL EXACT-GRID RATE LAW (2026-11-12, the Zelda loop-click fix). `play::planExactLoop`'s route B
// solves the PSX grid with one fixed rate law, `R = 896000/divisor = 28*32000/divisor`, which is only valid
// for a 32000 Hz source: it is what makes `outputSamples = 28*total/d` the resampled length. The same algebra
// holds for ANY source rate:
//     R = 28 * sourceRate / d,   d | gcd(start, total),   R inside the caller's band,
// because then startOutput = 28*start/d and outputSamples = 28*total/d are whole blocks while the loop's
// DURATION is preserved exactly: (outputSamples - startOutput)/R == (total - start)/sourceRate, so the loop
// residual is 0 cents instead of the block-grid snap's fractional error. The rate change is compensated by the
// existing storage-rate fold into `unityKey`/`fineTuneCents` (docs/167 §167.5.4), exactly as the 32000 Hz
// solver's route B already relies on.
//
// WHY THE LADDER NEEDED IT: below 32000 Hz - most of a Zelda soundfont's tuned rows, e.g. Title Theme's
// 20158.8 Hz rows - the exact grid refused (its rate law did not apply) and the block-grid snap floored the
// loop start onto a 28-sample block while keeping the padded sample end as the loop end. The loop LENGTH is
// then wrong by the residual the report names (measured up to 49 cents), so every wrap lands at a different
// phase of the periodic body and clicks on a sustained note. MEASURED on End Credits A before this rung: 10 of
// its 11 distinct looped payloads were snaps and 9 of the 11 showed a wrap discontinuity >= 3x the material's
// own sample-to-sample step.
//
// The construction is `planExactLoop`'s: append whole bodies (`copies`) so a divisor in the band exists, and
// put the loop start on the period grid. `k >= 1` whenever a period was measured, so the material immediately
// before the chosen start is the body's own PREVIOUS period: that is what makes the ADPCM encoder's predictor
// history entering the loop-start block match the history the wrap produces (the decoder does not reset at the
// repeat address), which removes the second click source rather than masking it.
//
// QUALITY-FIRST CANDIDATE ORDER (2026-11-12, the "low quality previews" regression): the stored rate IS the
// audible bandwidth, so among solved plans the caller's report wants the rate CLOSEST to the source's own.
// This function therefore ranks candidates by |log2(R/sourceRate)| first, then by output size (fewer body
// copies), then by the earlier loop start - and it only stops early at an exact source-rate solve. The rate
// band remains a guard; ARAM is fitted afterwards by the builders' downshift ladder, which names every row it
// degrades. (An earlier version ranked by smallest output, which for `R = 28*sourceRate/d` is the LARGEST
// divisor = the band floor: every general-law row stored at 0.70x its source rate, losing ~30 % of bandwidth.)
[[nodiscard]] play::ExactLoopPlan planGeneralExactLoop(std::size_t totalSource, std::size_t loopStartSource,
                                                       double periodSource, double sourceRate,
                                                       double minRate, double maxRate, double preferredRate,
                                                       std::size_t maxCopies) {
  play::ExactLoopPlan best;
  if (totalSource == 0 || loopStartSource >= totalSource || !(sourceRate > 0.0)) return best;
  if (!(minRate > 0.0) || !(maxRate > minRate)) return best;
  const std::size_t body = totalSource - loopStartSource;
  if (body < play::kPsxSamplesPerBlock) return best;
  const double periodsInBody =
      periodSource > 1.0 ? std::max(1.0, std::round(static_cast<double>(body) / periodSource)) : 1.0;
  const double period = static_cast<double>(body) / periodsInBody;
  const bool periodMeasured = periodsInBody >= 2.0;
  // R = 28*sourceRate/d inside [minRate,maxRate] bounds the divisor.
  const std::size_t dMin =
      static_cast<std::size_t>(std::max(1.0, std::ceil(28.0 * sourceRate / maxRate)));
  const std::size_t dMax =
      static_cast<std::size_t>(std::max(1.0, std::floor(28.0 * sourceRate / minRate)));
  if (dMin > dMax) return best;
  for (std::size_t copies = 0; copies <= maxCopies; ++copies) {
    const std::size_t total = totalSource + copies * body;
    const std::size_t periods = static_cast<std::size_t>(
        std::max(1.0, std::round(periodsInBody * static_cast<double>(copies + 1))));
    const std::size_t firstK = (periodMeasured || copies >= 1) ? 1u : 0u;
    for (std::size_t k = firstK; k + 1 <= periods; ++k) {
      const std::size_t start =
          loopStartSource + static_cast<std::size_t>(std::llround(static_cast<double>(k) * period));
      if (start >= total) break;
      if (total - start < play::kPsxSamplesPerBlock) continue;
      const auto consider = [&](play::ExactLoopPlan candidate) {
        candidate.copies = copies;
        candidate.startSource = start;
        candidate.periodsInLoop = periods - k;
        // QUALITY-FIRST (2026-11-12, user report: "some of the output previews are low quality ... is it a
        // resampling thing?"). The stored rate IS the audible bandwidth. The first version preferred the
        // candidate with the SMALLEST output, and with R = 28*sourceRate/d that means the LARGEST divisor -
        // i.e. always the band floor: a 32 kHz sample stored at 22.4 kHz, a 20.16 kHz row at 14.1 kHz. Every
        // general-law row lost ~30 % of its bandwidth (measured on The Last Battle: oracle spectrum centroid
        // 707 Hz, the old build 677 Hz, the rate-floor build 372 Hz).
        //
        // Ranking, cheapest key first:
        //   1. MEMORY TIER - within the SPU-friendly extension budget (output <= 1.25x the decoded source
        //      length) before beyond it. Body copies exist to buy an exact-rate divisor, but a row that needs
        //      several copies costs multiples of its decoded size; the ARAM window is hard, and when the plan
        //      says "no memory candidate" for a row the builder's downshift ladder then degrades EVERY row of
        //      the song (measured: 75 % downshift on The Last Battle / End Credits A, undoing the quality fix).
        //   2. RATE DISTANCE to the preferred rate (the source's own 32000 Hz base at ARAM scale 1.0; the scaled
        //      target after a downshift) - the Lead's quality-first rule, applied among the affordable plans.
        //   3. smaller output, then the earlier loop start.
        // If NO candidate fits the memory budget (rare), prefer the in-quality-band one (+-10 % of the preferred
        // rate), then the closest rate: least-bad rather than unbounded memory.
        const double rateTarget = preferredRate > 0.0 ? preferredRate : sourceRate;
        const bool withinMemory = static_cast<double>(candidate.outputSamples) <=
                                  1.25 * static_cast<double>(totalSource);
        const double rateDistance = std::fabs(std::log2(candidate.rate / rateTarget));
        bool better = !best.solved;
        if (!better) {
          const bool bestWithinMemory =
              static_cast<double>(best.outputSamples) <= 1.25 * static_cast<double>(totalSource);
          const double bestDistance = std::fabs(std::log2(best.rate / rateTarget));
          if (withinMemory != bestWithinMemory) {
            better = withinMemory;
          } else if (withinMemory) {
            better = rateDistance < bestDistance - 1e-12 ||
                     (std::fabs(rateDistance - bestDistance) <= 1e-12 &&
                      (candidate.outputSamples < best.outputSamples ||
                       (candidate.outputSamples == best.outputSamples &&
                        candidate.startSource < best.startSource)));
          } else {
            const bool inQualityBand = rateDistance <= kQualityBandLog2;
            const bool bestInQualityBand = bestDistance <= kQualityBandLog2;
            if (inQualityBand != bestInQualityBand) {
              better = inQualityBand;
            } else {
              better = rateDistance < bestDistance - 1e-12 ||
                       (std::fabs(rateDistance - bestDistance) <= 1e-12 &&
                        candidate.outputSamples < best.outputSamples);
            }
          }
        }
        if (better) best = std::move(candidate);
      };
      // QUICK ROUTE: both endpoints already sit on the 28-sample grid at the source rate - no resampling.
      if (start % play::kPsxSamplesPerBlock == 0 && total % play::kPsxSamplesPerBlock == 0 &&
          std::fabs(preferredRate - sourceRate) < 0.5) {  // no-resample route only when the budget allows the source rate
        play::ExactLoopPlan candidate;
        candidate.solved = true;
        candidate.sourceRate = true;
        candidate.rate = sourceRate;
        candidate.outputSamples = total;
        candidate.startOutput = start;
        consider(std::move(candidate));
      }
      const std::size_t common = std::gcd(start, total);
      for (std::size_t trial = 1; trial * trial <= common; ++trial) {
        if (common % trial != 0) continue;
        const std::size_t divisors[2] = {trial, common / trial};
        for (const std::size_t divisor : divisors) {
          if (divisor < dMin || divisor > dMax) continue;
          const double rate = 28.0 * sourceRate / static_cast<double>(divisor);
          if (rate < minRate || rate > maxRate) continue;
          play::ExactLoopPlan candidate;
          candidate.solved = true;
          candidate.sourceRate = false;
          candidate.rate = rate;
          candidate.outputSamples = 28u * total / divisor;
          candidate.startOutput = 28u * start / divisor;
          consider(std::move(candidate));
        }
      }
    }
    // Full search over every copy count: a larger extension can offer a different divisor, and the ranking
    // above may prefer a within-memory candidate at a slightly worse rate to an exact-rate multi-body one.
  }
  return best;
}

// THE ENCODE LADDER (docs/167 §167.5.5). The exact 28-sample grid is the default; when it cannot place a
// loop, the row falls back - FIRST to a block-grid snap at the source rate (the loop start/end snap to PSX
// block boundaries, the fractional residual is reported and folded into `fineTuneCents`), THEN to a one-shot
// encode with the loop dropped and a named report line. A fallback never drops the USE: the sample still
// resolves and still gets its program (the old behaviour unresolved 39/82 uses of the real Title Theme).
[[nodiscard]] EncodedRow encodeRow(std::span<const std::int16_t> pcm, std::int64_t loopStartSource,
                                   double sourceRate, double targetRate, double referenceKey,
                                   const N64BankOptions& options) {
  EncodedRow row;
  if (pcm.empty()) {
    row.error = "the decoded sample is empty";
    return row;
  }
  if (!(sourceRate > 0.0) || !(targetRate > 0.0)) {
    row.error = "a sample rate is zero";
    return row;
  }
  const std::int64_t total = static_cast<std::int64_t>(pcm.size());
  const bool looped = loopStartSource >= 0 && loopStartSource < total;
  const auto snapToBlock = [](std::size_t samples) { return (samples / 28u) * 28u; };
  std::vector<std::int16_t> finalInput;  // the PCM the encoded blocks represent (for the SNR round trip)

  // (1) THE EXACT GRID (the default). `exactFailure` names why it refused; the ladder then continues.
  std::string exactFailure;
  if (looped) {
    const std::size_t loopStart = static_cast<std::size_t>(loopStartSource);
    const std::size_t body = pcm.size() - loopStart;
    // ACCEPT ONE SOLVED PLAN: extend by whole bodies, resample loop-wrap aware, encode CONTINUOUSLY across the
    // seam (the encoder's predictor history runs from the sample start through the loop end - the decoder never
    // resets it at the repeat address), then measure the residual against the source's own loop duration.
    // Shared by both solvers, so the 32000 Hz route and the general route cannot drift apart in what they
    // accept or in the facts they report.
    // THE WRAP AT THE SOURCE'S OWN LOOP POINT, as the yardstick for any candidate that moves it (docs/200 §200.4).
    // `pcm[loopStart]` against `pcm.back()` is exactly the discontinuity a listener hears when the player wraps,
    // divided by the body's median adjacent step - the same metric the bank reports. Computed once here; the
    // candidate check below is O(1) per plan.
    double baselineSeamRatio = 0.0;
    double bodyMedianStep = 0.0;
    {
      const std::size_t start = static_cast<std::size_t>(std::max<std::int64_t>(0, loopStart));
      if (start + 32u < pcm.size()) {
        std::vector<int> steps;
        steps.reserve(pcm.size() - start);
        for (std::size_t i = start; i + 1 < pcm.size(); ++i) {
          steps.push_back(std::abs(static_cast<int>(pcm[i + 1]) - static_cast<int>(pcm[i])));
        }
        if (!steps.empty()) {
          std::sort(steps.begin(), steps.end());
          bodyMedianStep = static_cast<double>(steps[steps.size() / 2]);
          if (bodyMedianStep > 0.0) {
            baselineSeamRatio =
                std::fabs(static_cast<double>(pcm[start]) - static_cast<double>(pcm.back())) / bodyMedianStep;
          }
        }
      }
    }
    // (1a) THE GENERAL RATE LAW, QUALITY-FIRST (2026-11-12, the low-quality-previews regression fix): R =
    // 28*sourceRate/d keeps the loop's duration exact at ANY source rate, and the planner now prefers the d
    const auto acceptPlan = [&](const play::ExactLoopPlan& plan, EncodedRow& out) -> bool {
      if (plan.startSource >= pcm.size() + plan.copies * body) {
        exactFailure = "the loop solver placed the start past the material it built";
        return false;
      }
      std::vector<std::int16_t> extended(pcm.begin(), pcm.end());
      // THE SHIFT MUST NOT MAKE THE WRAP WORSE (docs/200 §200.4, the gate the first attempt at this lacked).
      // These planners place the loop start on a period boundary, which MOVES the loop by whole periods. That is
      // inaudible when the measured period holds - the wave at the shifted start is the same as at the source's -
      // and it is exactly wrong when the period estimate does not hold, where the shifted start lands on a
      // different part of the wave and the wrap jumps. Comparing the source-domain wrap step at the plan's start
      // against the source's own is a direct, per-row test: a periodic loop's two agree (so the exact-period law
      // that fixed the +300-cent Title Theme defect stays available), a broken one's is worse (so the ladder
      // reaches the block-grid snap, which keeps the source's point).
      if (bodyMedianStep > 0.0 && baselineSeamRatio > 0.0) {
        std::size_t mappedStart = plan.startSource;
        if (mappedStart >= pcm.size() && body > 0) {
          mappedStart = static_cast<std::size_t>(std::max<std::int64_t>(0, loopStart)) +
                        (mappedStart - pcm.size()) % body;
        }
        if (mappedStart < pcm.size()) {
          const double candidateSeam =
              std::fabs(static_cast<double>(pcm[mappedStart]) - static_cast<double>(pcm.back())) / bodyMedianStep;
          if (candidateSeam > 2.0 * baselineSeamRatio + 0.5) {
            exactFailure = "the exact plan's loop start (" + std::to_string(plan.startSource) + ", moved from " +
                           std::to_string(loopStart) + ") wraps " + std::to_string(candidateSeam) +
                           "x against the source point''s " + std::to_string(baselineSeamRatio) +
                           "x (docs/200 §200.4)";
            return false;
          }
        }
      }
      for (std::size_t copy = 0; copy < plan.copies; ++copy) {
        extended.insert(extended.end(), pcm.begin() + static_cast<std::ptrdiff_t>(loopStart), pcm.end());
      }
      std::vector<std::int16_t> input = play::resamplePcm(
          extended, sourceRate, plan.rate, static_cast<std::int64_t>(plan.startSource), true);
      if (input.size() < plan.outputSamples) {
        exactFailure = "resampling produced " + std::to_string(input.size()) + " samples, fewer than the " +
                       std::to_string(plan.outputSamples) + " the loop plan requires";
        return false;
      }
      input.resize(plan.outputSamples);
      // THE SEAM CROSSFADE THE FALLBACK RUNG ALREADY HAD (docs/200 §200.4). This rung places the loop start on a
      // period boundary chosen for its geometry, which only coincides with the source's own start when the
      // divisors allow it - and when it does not, the wrap lands on a different part of the waveform: measured,
      // the RAW VADPCM decode's wrap step is 1.4-3.5x the loop body's median adjacent step while this rung's
      // encoded rows reach 3.6-31.7x, which is the click the user reports on "most of the sample loops". The
      // fallback rung below has blended the tail into the pre-start samples since it was written; doing the same
      // here makes the wrap continuous for every planned row, at the price of up to one block of blended tail.
      {
        const std::size_t startOut = plan.startOutput;
        const std::size_t fadeLen = std::min<std::size_t>(28u, startOut);
        if (fadeLen > 0 && input.size() >= startOut + fadeLen) {
          const std::size_t endOut = input.size();
          for (std::size_t i = 0; i < fadeLen; ++i) {
            const double alpha = static_cast<double>(i + 1) / static_cast<double>(fadeLen);
            const std::size_t tailIdx = endOut - fadeLen + i;
            const std::size_t leadIdx = startOut - fadeLen + i;
            const double blended =
                (1.0 - alpha) * static_cast<double>(input[tailIdx]) + alpha * static_cast<double>(input[leadIdx]);
            input[tailIdx] = static_cast<std::int16_t>(std::lround(std::clamp(blended, -32768.0, 32767.0)));
          }
        }
      }
      const play::AdpcmStream encoded =
          play::encodeSpuAdpcm(input, static_cast<std::int64_t>(plan.startOutput));
      if (!encoded.looped) {
        exactFailure = "the PSX encoder did not mark the exact-grid stream looped";
        return false;
      }
      if (encoded.loopBlock != static_cast<std::size_t>(plan.startOutput) / 28) {
        exactFailure = "the PSX encoder moved the loop block: expected " +
                       std::to_string(static_cast<std::size_t>(plan.startOutput) / 28) + ", got " +
                       std::to_string(encoded.loopBlock);
        return false;
      }
      out.blocks = encoded.blocks;
      out.loopBlock = encoded.loopBlock;
      out.looped = true;
      out.loopStartSource = plan.startSource;
      out.sourceLoopStart = static_cast<std::size_t>(loopStart);
      out.rateHz = static_cast<int>(std::lround(plan.rate));
      out.pcmSamples = static_cast<std::uint32_t>(plan.outputSamples);
      const double idealLoopSamples =
          static_cast<double>(extended.size() - plan.startSource) * plan.rate / sourceRate;
      const double actualLoopSamples = static_cast<double>(plan.outputSamples - plan.startOutput);
      if (idealLoopSamples > 0.0 && actualLoopSamples > 0.0) {
        out.loopResidualCents =
            static_cast<int>(std::lround(1200.0 * std::log2(idealLoopSamples / actualLoopSamples)));
      }
      out.ok = true;
      finalInput = std::move(input);
      return true;
    };

    const std::size_t maxCopies = static_cast<std::size_t>(std::max(options.maxLoopCopies, 1));
    // THE PERIOD IS MEASURED LAZILY (2026-11-12, the loading-speed fix). `measureLoopPeriodSource` is an
    // O(body x min(body/2, 4096)) autocorrelation - measured at ~100-200 ms for one long Zelda sample, and it
    // THE PERIOD IS MEASURED ONCE PER ROW, as before. (A lazy "solve without the period first" experiment was
    // reverted: it did not lower the import time - with no period menu the general solver answered with larger
    // body-copy extensions, which cost more resampling than the autocorrelation saved - and it changed the loop
    // start placement this round's measured route counts name.)
    const double period = static_cast<double>(play::measureLoopPeriodSource(
        pcm.subspan(loopStart), static_cast<std::size_t>(2), options.loopPeriodMinCorrelation));
    // closest to 28 - i.e. the stored rate closest to the source's own - instead of the smallest output (which
    // was always the band floor, d=40, 0.70x). It is run FIRST for every rate: for a 32000 Hz source its law is
    // the same `R = 896000/d` arithmetic, with the extra freedom that d need not divide 896000, and it carries
    // the same no-resampling "source rate" route. The shared solver below is kept as a fallback for any geometry
    // the general search does not reach.
    if (!row.ok) {
      const play::ExactLoopPlan general = planGeneralExactLoop(
          pcm.size(), loopStart, period, sourceRate, targetRate * 0.70, targetRate * 1.40, targetRate,
          maxCopies);
      if (general.solved) {
        EncodedRow generalRow;
        if (acceptPlan(general, generalRow)) row = std::move(generalRow);
      }
    }
    // (1b) THE SHARED 32000 Hz SOLVER as a fallback: route B's `R = 896000/divisor` law is only duration-exact
    // at a 32000 Hz source, so a plan it solves for any other rate is refused rather than accepted with a wrong
    // loop length (the measured +300-cent Title Theme defect this guard was added for). Its own candidate
    // preference is smallest-output, hence it stays a fallback: the general planner above is quality-first.
    if (!row.ok && std::abs(sourceRate - 32000.0) < 0.5 &&
        std::fabs(targetRate - sourceRate) < 0.5) {  // the shared solver only knows the source-rate route
      const play::ExactLoopPlan plan = play::planExactLoop(
          pcm.size(), loopStart, period, sourceRate, targetRate * 0.70, targetRate * 1.40, maxCopies);
      if (plan.solved) {
        EncodedRow exact;
        if (acceptPlan(plan, exact)) row = std::move(exact);
      }
    }
    if (!row.ok && exactFailure.empty()) {
      exactFailure = "a " + std::to_string(body) + "-sample loop body at " + std::to_string(loopStart) +
                     " cannot be placed on the PSX 28-sample grid inside the rate band " +
                     std::to_string(static_cast<std::uint32_t>(targetRate * 0.70)) + ".." +
                     std::to_string(static_cast<std::uint32_t>(targetRate * 1.40)) + " Hz at any body-copy count";
    }
  }

  // (2) FALLBACK (a): snap the loop to the PSX block grid at the source rate and report the residual.
  if (looped && !row.ok) {
    EncodedRow snapped;
    // Pass loopStartSource and looped = true so that resamplePcm wraps sinc taps past the loop end back to
    // the loop point, and pads the final block with continuation of the loop rather than zero silence.
    std::vector<std::int16_t> input =
        play::resamplePcm(pcm, sourceRate, targetRate, loopStartSource, true);
    if (input.size() < 2u * 28u) {
      snapped.error = "the block-grid snap has no playable loop body (" + std::to_string(input.size()) +
                      " stored sample(s) at " + std::to_string(static_cast<std::int64_t>(targetRate)) + " Hz)";
    } else {
      const double idealStart = static_cast<double>(static_cast<std::size_t>(loopStartSource)) * targetRate /
                                sourceRate;
      std::size_t startOut = snapToBlock(static_cast<std::size_t>(std::max(0.0, std::floor(idealStart))));
      const std::size_t lastBlock = snapToBlock(input.size() - 1u);
      if (startOut > lastBlock) startOut = lastBlock;

      // SEAM CROSSFADE: when the SPU finishes the last 28-sample block, it wraps back to startOut.
      // If startOut > 0, the natural predecessor to input[startOut] is input[startOut - 1]. Crossfading
      // the final samples of the tail towards input[startOut - fadeLen .. startOut - 1] guarantees that
      // the sample immediately preceding the wrap connects smoothly into input[startOut] with zero step,
      // eliminating audible clicks on loop repeat.
      const std::size_t fadeLen = std::min<std::size_t>(28u, startOut);
      if (fadeLen > 0 && input.size() >= startOut + fadeLen) {
        const std::size_t endOut = input.size();
        for (std::size_t i = 0; i < fadeLen; ++i) {
          const double alpha = static_cast<double>(i + 1) / static_cast<double>(fadeLen);
          const std::size_t tailIdx = endOut - fadeLen + i;
          const std::size_t leadIdx = startOut - fadeLen + i;
          const double blended = (1.0 - alpha) * static_cast<double>(input[tailIdx]) +
                                 alpha * static_cast<double>(input[leadIdx]);
          input[tailIdx] = static_cast<std::int16_t>(std::lround(std::clamp(blended, -32768.0, 32767.0)));
        }
      } else if (startOut == 0 && input.size() >= 28u) {
        // When looping from the very beginning (sample 0), eliminate any wrap discontinuity by fading the
        // step difference across the tail only when there is a true edge discontinuity (and not for zero-crossing waveforms).
        const std::size_t endOut = input.size();
        const double step = static_cast<double>(input[0]) - static_cast<double>(input[endOut - 1]);
        if (std::abs(step) > 4.0) {
          const std::size_t zeroFadeLen = std::min<std::size_t>(14u, endOut / 2u);
          for (std::size_t i = 0; i < zeroFadeLen; ++i) {
            const double alpha = static_cast<double>(i + 1) / static_cast<double>(zeroFadeLen);
            const std::size_t tailIdx = endOut - zeroFadeLen + i;
            const double blended = static_cast<double>(input[tailIdx]) + alpha * step;
            input[tailIdx] = static_cast<std::int16_t>(std::lround(std::clamp(blended, -32768.0, 32767.0)));
          }
        }
      }

      const play::AdpcmStream encoded = play::encodeSpuAdpcm(input, static_cast<std::int64_t>(startOut));
      if (!encoded.looped || encoded.blocks.empty() ||
          encoded.loopBlock != startOut / 28u) {
        snapped.error = "the PSX encoder refused the block-grid snap at " + std::to_string(startOut) +
                        " sample(s)";
      } else {
        snapped.blocks = encoded.blocks;
        snapped.loopBlock = encoded.loopBlock;
        snapped.looped = true;
        snapped.loopFitted = true;
        snapped.sourceLoopStart = static_cast<std::size_t>(std::max<std::int64_t>(0, loopStartSource));
        snapped.loopStartSource = static_cast<std::size_t>(std::llround(
            static_cast<double>(startOut) * sourceRate / (targetRate > 0.0 ? targetRate : sourceRate)));
        snapped.rateHz = static_cast<int>(std::lround(targetRate));
        snapped.pcmSamples = static_cast<std::uint32_t>(input.size());
        const double idealLoop =
            static_cast<double>(pcm.size() - static_cast<std::size_t>(loopStartSource)) * targetRate / sourceRate;
        const double actualLoop =
            static_cast<double>(encoded.blocks.size() / 16u * 28u - startOut);
        if (idealLoop > 0.0 && actualLoop > 0.0) {
          snapped.loopResidualCents = static_cast<int>(std::lround(1200.0 * std::log2(idealLoop / actualLoop)));
        }
        // A SNAP IS A FRACTIONAL CORRECTION, NOT A DIFFERENT LOOP. A residual beyond a semitone means the
        // block padding changed the loop materially (a 34-sample body padded to two blocks is 864 cents
        // wrong); that row belongs to the one-shot rung, where the loop is dropped and NOT misrepresented.
        if (std::abs(snapped.loopResidualCents) > kMaxLoopSnapCents) {
          snapped.error = "the block-grid snap's loop residual is " +
                          std::to_string(snapped.loopResidualCents) + " cents (limit " +
                          std::to_string(kMaxLoopSnapCents) + ")";
        } else {
          snapped.loopFallbackNote =
              "exact grid refused (" + exactFailure + "); snapped the loop start to the 28-sample block grid at " +
              std::to_string(static_cast<std::int64_t>(targetRate)) + " Hz (loop residual " +
              std::to_string(snapped.loopResidualCents) + " cents, a loop-length metric not folded into pitch)";
          snapped.ok = true;
          finalInput = input;
          row = std::move(snapped);
        }
      }
    }
    if (!row.ok) exactFailure += "; the block-grid snap refused: " + snapped.error;
  }

  // (3) FALLBACKS (b) one-shot: no loop (either the source has none, or both loop rungs refused).
  if (!row.ok) {
    EncodedRow plain;
    std::vector<std::int16_t> input;
    if (std::fabs(targetRate - sourceRate) < 0.5) {
      input.assign(pcm.begin(), pcm.end());
      plain.rateHz = static_cast<int>(std::lround(sourceRate));
    } else {
      input = play::resamplePcm(pcm, sourceRate, targetRate, -1, false);
      plain.rateHz = static_cast<int>(std::lround(targetRate));
    }
    if (input.empty()) {
      plain.error = "the one-shot resample produced no samples";
    } else {
      const play::AdpcmStream encoded = play::encodeSpuAdpcm(input, -1);
      if (encoded.blocks.empty()) {
        plain.error = "the one-shot PSX encode produced no blocks";
      } else {
        plain.blocks = encoded.blocks;
        plain.looped = false;
        plain.pcmSamples = static_cast<std::uint32_t>(input.size());
        if (looped) {
          plain.loopDropped = true;
          plain.loopFallbackNote = "loop dropped: " + exactFailure;
        }
        plain.ok = true;
        finalInput = input;
        row = std::move(plain);
      }
    }
    if (!row.ok) return row;
  }
  row.ok = true;
  row.unityKeyFull = unityKeyFullForRate(static_cast<double>(row.rateHz), sourceRate, referenceKey);
  row.unityKey = static_cast<int>(std::lround(row.unityKeyFull));
  // THE FINE-TUNE SIGN IS THE PLAYER'S, NOT THE SPLIT'S (oracle-verified 2026-11-10). The Player computes
  // `semitones = key - unityKey + fine/100`, so to make the effective unity `unityKeyFull` the correction is
  // `fine = (unityKey - unityKeyFull) * 100` - the OPPOSITE sign of the rounding residual. The builder used
  // `unityKeyFull - unityKey`, which put every sampled row 89.7 cents sharp (median measured against the
  // oracle's per-voice RESAMPLE register; 8/58 notes were exact only because their unity was an integer).
  // The loop-snap residual is a LOOP-LENGTH metric, not a pitch correction: the oracle shows no loop
  // compensation (folded rows were off by exactly their residual, -26.5 / -6.6 cents measured), so it stays
  // in `loopResidualCents` and the report but is no longer added here.
  row.fineTuneCents = static_cast<int>(
      std::lround((static_cast<double>(row.unityKey) - row.unityKeyFull) * 100.0));
  // The round trip is measured against the encoder's OWN input padded exactly as the encoder padded it.
  std::vector<std::int16_t> padded(finalInput.begin(), finalInput.end());
  padded.resize(row.blocks.size() / 16u * 28u, 0);
  row.snrDb = measureEncodeSnr(row.blocks, padded);
  // THE LOOP SEAM (docs/200 §200.5, the user's "most of the sample loops are bad... I'm hearing clicks
  // everywhere"). The player wraps at the loop block and the ADPCM history carries ACROSS the wrap, while the
  // source engine resets its predictor state there (the loop record's stored state exists for exactly that). So
  // the wrap step of the DECODED stream is what a listener hears, and it is measured here the way the project's
  // other families measure it: the discontinuity across the wrap divided by the loop body's own median adjacent
  // step. 1.0 = no worse than the material itself; a click law is usually quoted at 3x.
  if (row.looped && row.blocks.size() >= 16u) {
    const std::vector<std::int16_t> decoded = play::decodeSpuAdpcm(row.blocks);
    const std::size_t loopStartSample = row.loopBlock * 28u;
    if (decoded.size() >= 28u && loopStartSample + 28u < decoded.size()) {
      const std::size_t last = decoded.size() - 1;
      const double seam = std::fabs(static_cast<double>(decoded[loopStartSample]) - static_cast<double>(decoded[last]));
      std::vector<int> steps;
      steps.reserve(decoded.size() - loopStartSample);
      for (std::size_t i = loopStartSample; i + 1 < decoded.size(); ++i) {
        steps.push_back(std::abs(static_cast<int>(decoded[i + 1]) - static_cast<int>(decoded[i])));
      }
      if (!steps.empty()) {
        std::sort(steps.begin(), steps.end());
        const double median = static_cast<double>(steps[steps.size() / 2]);
        row.seamMeasured = true;
        row.seamStepRatio = median > 0.0 ? seam / median : (seam > 0.0 ? 1e6 : 0.0);
        // THE FRAME-BOUNDARY HYPOTHESIS (docs/165 §11.4): the stored loop state is the state AFTER the frame
        // that contains `loop.start`, so the hardware's wrap resumes at the NEXT frame boundary with a seeded
        // decode, while the frame containing the start is only ever played linearly once. The player wraps to
        // `loop.start` itself, where our PCM holds that linear frame - a mismatch. This measures the wrap at the
        // next frame boundary (where the seeded decode begins) so the two can be compared before changing the
        // loop point: a small value here is the evidence for the fix.
        const std::size_t nextFrame = (loopStartSample / 16u + 1u) * 16u;
        if (median > 0.0 && nextFrame + 16u < decoded.size()) {
          row.seamNextFrameStepRatio =
              std::fabs(static_cast<double>(decoded[nextFrame]) - static_cast<double>(decoded[last])) / median;
        }
        // THE SAME METRIC ON THE ENCODER'S OWN INPUT (the resampled source PCM): a large input seam is the
        // SOURCE's discontinuity (nothing to encode away); a small input seam with a large decoded one is the
        // encoder's - which is the case that can be fixed here rather than blamed on the material.
        if (finalInput.size() == decoded.size()) {
          const double inputSeam =
              std::fabs(static_cast<double>(finalInput[loopStartSample]) - static_cast<double>(finalInput[last]));
          row.inputSeamStepRatio = median > 0.0 ? inputSeam / median : 0.0;
        }
      }
    }
  }
  return row;
}

}  // namespace

double n64UnityKeyForStoredRate(double storedRate) noexcept {
  const double safeRate = storedRate > 0.0 ? storedRate : 1.0;
  return unityKeyFullForRate(safeRate, safeRate, kN64SourcePitchUnity);
}

std::string n64SnrReportText(double worstSnrDb, bool anySampleMeasured, bool cappedAt100) {
  if (!anySampleMeasured) return "n/a";
  if (cappedAt100) return ">100 dB";
  return std::to_string(worstSnrDb) + " dB";
}

namespace {

// THE STORED-RATE DISTRIBUTION (2026-11-12, the low-quality-previews fix): the stored rate is the audible
// bandwidth, so the report states how much of each row's source bandwidth survived rather than leaving a
// silent band-floor. `sourceScale` < 1 means the ARAM ladder had to shrink every row's target rate.
[[nodiscard]] std::string storedRateDistributionLine(std::vector<std::pair<double, int>> rows,
                                                     double sourceScale) {
  if (rows.empty()) return {};
  int exact = 0;
  int atLeast90 = 0;
  int below90 = 0;
  int below75 = 0;
  double minRate = 0.0;
  double minSource = 0.0;
  for (const auto& [sourceHz, encodedHz] : rows) {
    if (!(sourceHz > 0.0) || encodedHz <= 0) continue;
    const double ratio = static_cast<double>(encodedHz) / sourceHz;
    if (ratio >= 0.995) {
      ++exact;
    } else if (ratio >= 0.90) {
      ++atLeast90;
    } else {
      ++below90;
      if (ratio < 0.75) ++below75;
    }
    if (minRate == 0.0 || static_cast<double>(encodedHz) < minRate) {
      minRate = static_cast<double>(encodedHz);
      minSource = sourceHz;
    }
  }
  std::string line = "stored rates: " + std::to_string(rows.size()) + " row(s): " + std::to_string(exact) +
                     " == source rate, " + std::to_string(atLeast90) + " >= 90 %" +
                     (below90 > 0 ? ", " + std::to_string(below90) + " < 90 % (" +
                                        std::to_string(below75) + " below 75 %)" : std::string()) +
                     "; min " + std::to_string(static_cast<int>(std::lround(minRate))) + " Hz";
  if (minSource > 0.0) {
    line += " = " + std::to_string(static_cast<int>(std::lround(100.0 * minRate / minSource))) + " % of its source";
  }
  if (sourceScale < 0.999) {
    line += "; ARAM downshift: every row stored at " +
            std::to_string(static_cast<int>(std::lround(sourceScale * 100.0))) +
            " % of its own source rate to fit the SPU window (named, not silent)";
  }
  return line;
}

// THE ARAM WINDOW IS OPTIONAL (2026-11-30). `N64BankOptions::aramBudget == 0` means the caller's target has
// NO sample-RAM limit - the N64 renderer plays `N64NativeBank`'s native material and the .it/.sf2 writers have
// no window at all - so the downshift ladder must not run and no row is fitted to a 512 KiB window. A non-zero
// budget keeps the PS1 window's law, ladder and report wording exactly as before.
[[nodiscard]] bool aramWindowIsLimited(const N64BankOptions& options) noexcept {
  return options.aramBudget > 0;
}

[[nodiscard]] std::uint64_t usableAramBytes(const N64BankOptions& options) noexcept {
  return options.aramBudget > options.spuBase ? options.aramBudget - options.spuBase : 0;
}

// The `ARAM:` report line for one build. The no-limit case is stated rather than printed as a 0-byte budget.
// It must NOT claim "the source rate" for every row: the exact-grid solver may store a looped row above (or
// within its 0.70x band below) the source rate to place the loop on the 28-sample grid. What the no-limit case
// guarantees is that no SONG-WIDE downshift is applied.
[[nodiscard]] std::string aramReportLine(const N64BankBuild& build, const N64BankOptions& options,
                                         double aramScale, bool policyExhausted,
                                         const std::string& songName) {
  if (!aramWindowIsLimited(options)) {
    return "ARAM: " + std::to_string(build.encodedSampleBytes) + " + base " +
           std::to_string(options.spuBase) + " = " +
           std::to_string(build.encodedSampleBytes + options.spuBase) +
           " bytes with no ARAM downshift (the N64 target has no sample-RAM limit: no row is fitted to a "
           "512 KiB window; the exact-grid loop solver's own rate choice still applies)";
  }
  if (build.fitsAram) {
    return "ARAM: " + std::to_string(build.encodedSampleBytes) + " + base " +
           std::to_string(options.spuBase) + " = " +
           std::to_string(build.encodedSampleBytes + options.spuBase) + " of " +
           std::to_string(options.aramBudget) + " bytes: fits" +
           (aramScale < 0.999
                ? " (fitted at " +
                      std::to_string(static_cast<int>(std::lround(aramScale * 100.0))) +
                      " % of each row's source rate)"
                : std::string());
  }
  const std::uint32_t used = build.encodedSampleBytes + options.spuBase;
  const std::uint32_t over = used > options.aramBudget ? used - options.aramBudget : 0;
  return "ARAM: OVER BUDGET by " + std::to_string(over) + " bytes (" + std::to_string(used) + " of " +
         std::to_string(options.aramBudget) + ") for song " + songName +
         (policyExhausted ? " after the downshift ladder" : "");
}

}  // namespace
N64RowEncodeFacts encodeN64RowForTest(std::span<const std::int16_t> pcm,
                                      std::int64_t loopStartSource, double sourceRate,
                                      double targetRate) {
  const N64BankOptions options;  // the defaults the builders use
  const EncodedRow row = encodeRow(pcm, loopStartSource, sourceRate, targetRate,
                                   kN64SourcePitchUnity, options);
  N64RowEncodeFacts facts;
  facts.ok = row.ok;
  facts.looped = row.looped;
  facts.loopFitted = row.loopFitted;
  facts.loopDropped = row.loopDropped;
  facts.rateHz = row.rateHz;
  facts.loopResidualCents = row.loopResidualCents;
  facts.note = row.loopFallbackNote;
  facts.error = row.error;
  return facts;
}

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
    // In N64, unity pitch is pitch 39 (kN64SourcePitchUnity). The synthetic wave of 168 samples at 44.1 kHz
    // has a 262.5 Hz (C4) fundamental. In the N64 playback engine, gWaveSamples (64 samples at 32 kHz with
    // 1.0465 freqRatio) has unity frequency 523.25 Hz (C5) at key 39. To match the N64 pitch unity without
    // playing 2-3 octaves too low, referenceKey is anchored to kN64SourcePitchUnity - 12.0 (27.0), so key 39
    // plays C5 (525 Hz) rather than C2/D#2.
    slot.referenceKey = kN64SourcePitchUnity - 12.0;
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
  // RAGGED PAYLOAD LAW (docs/165 §11.4 and the same measured property docs/170 §8 records for OoT: the real
  // SM64 corpus also has sampleSize values that are not 9-byte multiples — the .ctl size is align2 padded
  // while the VADPCM decoder consumes floor(size/9) WHOLE frames; measured: 18,118 / 9,046 / 15,760 / 6,598 /
  // 2,116 / 12,178-byte records). Slice the whole frames the decoder can read; the declared size stays in
  // `sourceBytes` below and the padding tail is never decoded. Not a refusal: the engine itself ignores it.
  const std::size_t wholeFrameBytes =
      static_cast<std::size_t>(record.sampleSize / kVadpcmFrameBytes) * kVadpcmFrameBytes;
  const std::span<const std::uint8_t> payload(set.tblBytes.data() + record.payloadOffset, wholeFrameBytes);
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
  if (soundfonts.model == N64BankModel::OotSoundfont) {
    // The model dispatch docs/167 §167.2.5 promises: the import layer never switches on the bank model.
    return buildZelda64Bank(soundfonts, uses, options);
  }
  if (soundfonts.model != N64BankModel::Sm64Ctl) {
    return fail("buildN64Bank: unknown N64 bank model");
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
      // THE MODEL KEY IS THE SOURCE'S OWN ABSOLUTE KEY (the importer emits `finalPitch` unchanged), so the
      // tuning fold's unity reference is the source engine's pitch unit 39 for DRUMS TOO: the engine's
      // percussion path also pitches the record through `gNoteFrequencies[finalPitch] * drum.tuning`
      // (docs/165 §7.3), the drum index merely doubles as finalPitch.
      slot.referenceKey = kN64SourcePitchUnity;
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
  const bool aramLimited = aramWindowIsLimited(options);
  const std::uint64_t usableAram = usableAramBytes(options);
  encodeAll(1.0);
  bool fitted = !aramLimited || encodedTotal <= usableAram;
  bool policyExhausted = false;
  if (aramLimited && !fitted && options.fitAram) {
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
  std::vector<SlotKey> slotKeys;  // slot index -> the key, so the native material can find a row's decoded PCM
  int nextSlot = 0;
  for (auto& [key, slot] : slots) {
    (void)slot;
    slotKeys.push_back(key);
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
    if (slot.encoded.seamMeasured) {
      ++build.loopSeamRows;
      build.worstLoopSeamRatio = std::max(build.worstLoopSeamRatio, slot.encoded.seamStepRatio);
      build.worstInputSeamRatio = std::max(build.worstInputSeamRatio, slot.encoded.inputSeamStepRatio);
      build.worstNextFrameSeamRatio = std::max(build.worstNextFrameSeamRatio, slot.encoded.seamNextFrameStepRatio);
      if (slot.encoded.looped) {
        ++build.loopPointRows;
        const std::size_t shift = slot.encoded.loopStartSource > slot.encoded.sourceLoopStart
                                      ? slot.encoded.loopStartSource - slot.encoded.sourceLoopStart
                                      : slot.encoded.sourceLoopStart - slot.encoded.loopStartSource;
        build.worstLoopStartShift = std::max(build.worstLoopStartShift, shift);
        if (shift > 28u) ++build.loopPointShiftedRows;
      }

      if (slot.encoded.seamStepRatio > 3.0) ++build.loopSeamRowsAbove3x;
    }
    if (slot.encoded.loopFitted) {
      ++build.loopFitSamples;
      build.worstLoopSnapCents =
          std::max(build.worstLoopSnapCents, std::abs(slot.encoded.loopResidualCents));
    }
    if (slot.encoded.loopDropped) ++build.loopDroppedSamples;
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
  // THE NATIVE MATERIAL, in articulation order (see N64NativeSample): the same decoded PCM the transcode consumed.
  build.nativeSamples.assign(build.bank.articulations.size(), N64NativeSample{});
  for (std::size_t a = 0; a < build.bank.articulations.size(); ++a) {
    const std::size_t slotIndexAt = static_cast<std::size_t>(articulationRows[a].slotIndex);
    if (slotIndexAt >= slotKeys.size()) continue;
    const auto slotIt = slots.find(slotKeys[slotIndexAt]);
    if (slotIt == slots.end()) continue;
    const Slot& slot = slotIt->second;
    if (slot.pcm.empty()) continue;
    N64NativeSample& native = build.nativeSamples[a];
    native.pcm = slot.pcm;
    native.sourceRateHz = slot.sourceRateHz;
    const play::AkaoArticulation& articulation = build.bank.articulations[a];
    const double encodedRate = slot.encoded.rateHz > 0 ? static_cast<double>(slot.encoded.rateHz) : 44100.0;
    native.rootKeyFull = (static_cast<double>(articulation.unityKey) -
                          static_cast<double>(articulation.fineTuneCents) / 100.0) +
                         12.0 * std::log2(encodedRate / 44100.0);
    native.rootKey = static_cast<int>(std::lround(native.rootKeyFull));
    native.looped = slot.encoded.looped && slot.loopStart >= 0 &&
                    static_cast<std::size_t>(slot.loopStart) + 1 < native.pcm.size();
    if (native.looped) {
      native.loopStartSamples = static_cast<std::uint32_t>(slot.loopStart);
      native.loopEndSamples = static_cast<std::uint32_t>(native.pcm.size());
    }
    if (a < articulationRows.size()) {
      const Sm64EnvelopeTimes& envTimes = articulationRows[a].envelope.nativeTimes;
      native.hasNativeEnvelope = true;
      native.attackSeconds = std::max(0.0, envTimes.attackSeconds);
      native.decaySeconds = std::max(0.0, envTimes.decaySeconds);
      native.sustainLevel = std::clamp(envTimes.sustainLevel01, 0.0, 1.0);
      native.releaseHolds = envTimes.releaseHolds || !std::isfinite(envTimes.releaseSeconds);
      native.releaseSeconds = native.releaseHolds ? 60.0 : std::max(0.0, envTimes.releaseSeconds);
    }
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
  double worstEnvelopeRatio = 1.0;
  const char* worstEnvelopeSegment = "none";
  double worstWanted = 0.0;
  double worstChosen = 0.0;
  int silentSustain = 0;
  int faded = 0;
  double worstSnr = 1e9;
  int worstFineTuneCents = 0;
  int worstLoopResidualCents = 0;
  std::uint32_t sourceBytesTotal = 0;
  for (const N64TranscodedSample& sample : build.samples) {
    if (sample.modelProgram < 0) continue;
    const int kind = std::clamp(sample.sourceKind, 0, 4);
    ++sampleKinds[kind];
    sourceBytesTotal += sample.sourceBytes;
    worstSnr = std::min(worstSnr, sample.snrDb);
    worstFineTuneCents = std::max(worstFineTuneCents, std::abs(sample.fineTuneCents));
  }
  for (const ArtRow& row : articulationRows) {
    if (row.envelope.saturated) ++saturated;
    if (row.envelope.held) ++held;
    if (row.envelope.worstRatio > worstEnvelopeRatio) {
      worstEnvelopeRatio = row.envelope.worstRatio;
      worstEnvelopeSegment = row.envelope.worstSegment;
      worstWanted = row.envelope.worstWantedSeconds;
      worstChosen = row.envelope.worstChosenSeconds;
    }
    if (row.envelope.silentSustain && !row.envelope.faded) ++silentSustain;
    if (row.envelope.faded) ++faded;
    worstLoopResidualCents = std::max(worstLoopResidualCents, std::abs(row.loopResidualCents));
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
  build.worstSnrCappedAt100 = !build.samples.empty() && worstSnr > 100.0;
  build.worstSnrDb = build.samples.empty() || build.worstSnrCappedAt100 ? 0.0 : worstSnr;
  build.worstLoopCents = std::max(worstFineTuneCents, worstLoopResidualCents);
  build.envelopeRows = static_cast<int>(articulationRows.size());
  build.envelopeSaturated = saturated;
  build.envelopeHeld = held;
  build.envelopeWorstRatio = worstEnvelopeRatio;
  build.envelopeWorstSegment = worstEnvelopeSegment;
  build.envelopeSilentSustain = silentSustain;
  build.envelopeFadeRamps = faded;
  build.envelopeWorstWantedSeconds = worstWanted;
  build.envelopeWorstChosenSeconds = worstChosen;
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

  std::vector<std::pair<double, int>> storedRateRows;
  for (const auto& [slotKey, slot] : slots) {
    (void)slotKey;
    if (!slot.ok || !slot.encoded.ok) continue;
    storedRateRows.emplace_back(slot.sourceRateHz, slot.encoded.rateHz);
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
  // WHICH ROUTE EACH LOOPED ROW TOOK (2026-11-12, the loop-click fix): exact on the source-rate grid, the
  // general R = 28*sourceRate/divisor law (rate change shown by a non-source storage rate), the block-grid
  // snap, or the one-shot rung. Named here as well as in the Zelda64 build so both bank models report it.
  build.diagnostics.push_back(
      "loops: " + std::to_string(build.loopedSamples) + " looped use(s): " +
      std::to_string(build.exactGridSamples) + " exact at the source rate, " +
      std::to_string(build.loopExtendedSamples) +
      " placed by the general integer-block rate law (stored rate = 28*sourceRate/divisor, loop length exact "
      "to 0 cents), " + std::to_string(build.loopFitSamples) + " snapped, " +
      std::to_string(build.loopDroppedSamples) + " dropped");
  build.diagnostics.push_back(storedRateDistributionLine(storedRateRows, aramScale));
  // THE LOOP-PLAN FALLBACK LADDER's report (docs/167 §167.5.5): the exact grid is the default; a snapped
  // loop names its worst residual and a dropped loop is named per reason. A use is never left unresolved by
  // this ladder, so these lines describe the samples that DO resolve.
  if (build.loopFitSamples > 0) {
    build.diagnostics.push_back(
        "loop fallback: " + std::to_string(build.loopFitSamples) +
        " looped row(s) the exact 28-sample grid could not place were snapped to the block grid at their "
        "source rate (worst loop residual " + std::to_string(build.worstLoopSnapCents) +
        " cents, a loop-length metric, not folded into pitch; docs/167 §167.5.5)");
  }  if (build.loopSeamRows > 0) {
    // THE SEAM, MEASURED (docs/200 §200.5): what a listener hears at the wrap, against the body's own step.
    std::ostringstream seam;
    seam << std::fixed << std::setprecision(2);
    seam << "loop seam: worst " << build.worstLoopSeamRatio << "x the loop body's median adjacent step (raw decode " << build.worstRawSeamRatio << "x, source " << build.worstInputSeamRatio << "x, next frame " << build.worstNextFrameSeamRatio << "x) over "
         << build.loopSeamRows << " measured looped row(s), " << build.loopSeamRowsAbove3x
         << " above the 3x click law (the player carries the ADPCM history across the wrap while the source "
            "engine resets its predictor there; docs/200 §200.5)";
    build.diagnostics.push_back(seam.str());
    if (build.loopPointRows > 0) {
      std::ostringstream points;
      points << "loop points: worst " << build.worstLoopStartShift << " source sample(s) of start shift over "
             << build.loopPointRows << " looped row(s), " << build.loopPointShiftedRows
             << " moved by more than one 28-sample block (the hardware never moves a loop point: it reseeds the "
                "ADPCM state at the recorded address; docs/200 §200.4)";
      build.diagnostics.push_back(points.str());
    }
  }
  {
    std::map<std::string, int> loopDropReasons;
    for (const auto& [key, slot] : slots) {
      if (!slot.ok || !slot.encoded.ok || !slot.encoded.loopDropped) continue;
      ++loopDropReasons[slot.encoded.loopFallbackNote];
    }
    for (const auto& [reason, count] : loopDropReasons) {
      build.diagnostics.push_back("loop dropped: " + std::to_string(count) + " row(s): " + reason);
    }
  }
  build.diagnostics.push_back(
      "encoder: worst SNR " +
      n64SnrReportText(build.worstSnrDb, !build.samples.empty(), build.worstSnrCappedAt100) +
      "; worst tuning residual " + std::to_string(worstFineTuneCents) +
      " cents (folded into fineTuneCents); worst loop residual " +
      std::to_string(worstLoopResidualCents) + " cents (reported only, not folded into pitch)");
  {
    std::string line = "envelopes: " + std::to_string(build.envelopeRows) +
                       " row(s) converted by measured time (" + std::to_string(build.envelopeHeld) +
                       " hang-sustain, " + std::to_string(build.envelopeSaturated) + " saturated)";
    if (build.envelopeSaturated > 0) {
      line += build.envelopeWorstSegment == "release-hold"
                  ? "; worst segment release-hold (the script never releases)"
                  : "; worst segment " + build.envelopeWorstSegment + " " +
                        std::to_string(build.envelopeWorstRatio).substr(0, 5) + "x wanted (script " +
                        std::to_string(build.envelopeWorstWantedSeconds).substr(0, 6) + " s vs chosen " +
                        std::to_string(build.envelopeWorstChosenSeconds).substr(0, 6) + " s)";
    }
    if (build.envelopeFadeRamps > 0) {
      line += "; " + std::to_string(build.envelopeFadeRamps) +
              " long fade(s) the decay field cannot express mapped to decreasing-sustain ramps";
    }
    if (build.envelopeSilentSustain > 0) {
      line += "; " + std::to_string(build.envelopeSilentSustain) +
              " short-decay script(s) decay to silence: the decay field fits them, so the model holds the "
              "0x800 sustain floor (the PSX sustain nibble cannot express silence) until the note's release "
              "(a LONG decay to silence maps to a decreasing-sustain ramp instead, counted above)";
    }
    build.diagnostics.push_back(std::move(line));
  }
  build.diagnostics.push_back(
      "tuning: statement of convention \u2014 the source's absolute pitch unity is unit 39; the model keeps "
      "the source's own key, and each row's unity key folds its STORAGE rate against the Player's 44100 Hz "
      "reference (docs/165 \u00a77.1, docs/167 \u00a7167.5.4)");
  build.diagnostics.push_back(aramReportLine(build, options, aramScale, policyExhausted, songName));
  for (const auto& [reason, count] : unresolvedReasons) {
    build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
  }
  result.error = Error{};
  return result;
}



// ===================================================================================================
// 7. THE ZELDA64 (OotSoundfont) HALF: parse, slot maps, envelopes, use resolution, wave synthesis
// ===================================================================================================
//
// The shared parser (`n64_soundfont.h`) owns the Audiobank/AudioTable record semantics. This section
// adds the three things a BANK BUILD needs on top of it, each documented where the info comes from:
//   * the raw-slot maps, because the engine indexes raw pointer arrays with null slots (docs/166 §7.2,
//     decomp seqplayer.c:767-792 / playback.c:336-360) and the shared `Soundfont` vectors hold real
//     entries only (n64_soundfont.h:267-270);
//   * the EnvelopePoint lists, because `SoundfontInstrument::envelope`/`SoundfontDrum::envelope` are
//     file offsets and the measured-time ADSR conversion needs the points (docs/166 §7.2 records);
//   * the sample-span resolution report, because a set with one unsupported codec must still parse
//     (the builder names the use).
namespace {

constexpr std::uint32_t kN64dMagic = 0x4434364Eu;  // "N64D" (n64_set.h)
constexpr std::uint32_t kN64dVersion = 1u;
constexpr std::uint32_t kN64dHeaderBytes = 16;
constexpr std::uint32_t kN64dTableRecordBytes = 24;
constexpr std::uint32_t kN64dMaxTables = 64;
constexpr std::uint32_t kOotTickRate = 240;  // envelope script delay unit: tick*ticksPerUpdateScaled/tickRate
constexpr std::uint32_t kMaxSoundfontEnvelopePoints = 64;

[[nodiscard]] bool fitsBlob(std::span<const std::uint8_t> blob, std::uint64_t offset, std::uint64_t size) {
  return offset <= blob.size() && size <= blob.size() - static_cast<std::size_t>(offset);
}

// Build the shared `AudioTables` from the container's decoded descriptor records (the set-image route has
// no code segment to re-parse). The descriptor records are the AudioTableEntry fields, so the conversion
// is field-for-field; the raw sequence-font-table bytes live in the SequenceFontList aux array.
// `soundfontBlobs` is how many Soundfont BLOBS the image carries. docs/167 §167.2.8: the extracted/ROM loader
// packs the WHOLE Audiobank segment into ONE Soundfont blob while the descriptor table keeps one row per
// soundfont (38 in the measured OoT set, docs/166 §3.5) — so one blob legitimately covers many rows and the
// row count must NOT be required to equal the blob count. A per-row writer (N blobs) must match N rows.
[[nodiscard]] Result<AudioTables> audioTablesFromDescriptors(
    const std::vector<N64DescriptorTable>& tables, int soundfontBlobs) {
  Result<AudioTables> result;
  const auto fail = [&result](Code code, std::string detail) {
    result.error = Error{code, std::move(detail), 0};
    return result;
  };
  AudioTables out;
  const N64DescriptorTable* fontTable = nullptr;
  const N64DescriptorTable* bankTable = nullptr;
  const N64DescriptorTable* sequenceTable = nullptr;
  const std::vector<std::uint8_t>* fontAux = nullptr;
  for (const N64DescriptorTable& table : tables) {
    switch (table.kind) {
      case N64DescriptorKind::SoundfontTable: fontTable = &table; break;
      case N64DescriptorKind::SampleBankTable: bankTable = &table; break;
      case N64DescriptorKind::SequenceTable: sequenceTable = &table; break;
      case N64DescriptorKind::SequenceFontList: fontAux = &table.aux; break;
      default: break;
    }
  }
  if (fontTable == nullptr) return fail(Code::CorruptHeader, "the AudioTables payload has no soundfont table");
  if (bankTable == nullptr) return fail(Code::CorruptHeader, "the AudioTables payload has no sample-bank table");
  if (sequenceTable == nullptr) return fail(Code::CorruptHeader, "the AudioTables payload has no sequence table");
  if (fontAux == nullptr || fontAux->empty()) {
    return fail(Code::CorruptHeader, "the AudioTables payload has no sequence-font-list bytes");
  }
  const auto convert = [](const N64DescriptorTable& table) {
    AudioTable outTable;
    outTable.numEntries = static_cast<std::int32_t>(table.entries.size());
    outTable.entries.reserve(table.entries.size());
    for (const N64DescriptorEntry& entry : table.entries) {
      AudioTableEntry converted;
      converted.romAddr = entry.romAddr;
      converted.size = entry.size;
      converted.medium = entry.medium;
      converted.cachePolicy = entry.cachePolicy;
      converted.shortData1 = entry.shortData1;
      converted.shortData2 = entry.shortData2;
      converted.shortData3 = entry.shortData3;
      outTable.entries.push_back(converted);
    }
    return outTable;
  };
  out.soundFontTable = convert(*fontTable);
  out.sampleBankTable = convert(*bankTable);
  out.sequenceTable = convert(*sequenceTable);
  if (out.soundFontTable.entries.empty()) {
    return fail(Code::CorruptHeader, "the AudioTables payload's soundfont table has no rows");
  }
  if (soundfontBlobs != 1 && soundfontBlobs != static_cast<int>(out.soundFontTable.entries.size())) {
    // One blob = the whole Audiobank segment (any number of rows, docs/167 §167.2.8); otherwise the writer
    // must pack exactly one blob per descriptor row.
    return fail(Code::CorruptHeader,
                "the set has " + std::to_string(soundfontBlobs) + " soundfont blob(s) but the descriptor table has " +
                    std::to_string(out.soundFontTable.entries.size()) +
                    " entries (one blob is the whole Audiobank segment)");
  }
  // gSequenceFontTable law (docs/166 §3.4): u16 offsets at the head, then per-list [count, ids...].
  const auto& aux = *fontAux;
  const std::size_t sequenceCount = out.sequenceTable.entries.size();
  if (sequenceCount > 0 && (sequenceCount * 2 > aux.size())) {
    return fail(Code::CorruptHeader, "the sequence-font table is shorter than its sequence-id offset array");
  }
  out.sequenceFontTableBytes = static_cast<std::uint32_t>(aux.size());
  for (std::size_t seq = 0; seq < sequenceCount; ++seq) {
    std::uint16_t offset = 0;
    if (!readU16(aux, seq * 2, &offset)) {
      return fail(Code::CorruptHeader, "a sequence-font-table offset is past the blob");
    }
    if (2u * offset + 1u > aux.size() && offset < 2u * sequenceCount) {
      return fail(Code::CorruptHeader, "a sequence-font-table list points into the offset array");
    }
    if (offset >= aux.size()) {
      return fail(Code::CorruptHeader, "sequence " + std::to_string(seq) +
                                           "'s font list starts past the sequence-font table");
    }
    SequenceFontList list;
    list.offset = offset;
    const std::size_t count = aux[static_cast<std::size_t>(offset)];
    if (static_cast<std::size_t>(offset) + 1 + count > aux.size()) {
      return fail(Code::CorruptHeader, "sequence " + std::to_string(seq) + "'s font list runs past the blob");
    }
    list.fontIds.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint8_t id = aux[static_cast<std::size_t>(offset) + 1 + i];
      if (id >= out.soundFontTable.entries.size()) {
        return fail(Code::CorruptHeader, "sequence " + std::to_string(seq) + " names font id " +
                                             std::to_string(id) + ", outside the soundfont table");
      }
      list.fontIds.push_back(id);
    }
    out.sequenceFonts.push_back(std::move(list));
  }
  result.value = std::move(out);
  return result;
}

// ONE font's raw slot maps and envelope lists, read from the SAME Audiobank blob the shared parser read.
// The layout is docs/166 §7.2 (file header: drums pointer-list offset, SFX-list offset, then the
// instrument pointer list starts at +8; every list is 16-byte aligned and every struct pointer is
// 16-byte aligned). A pointer of 0 is a null slot: the AudioTable entry's `shortData2` packs the SLOT
// COUNTS, not the record counts — docs/170 §8 measures the real OoT corpus at 528 instrument slots /
// 393 real instruments and 1029 drum slots / 1007 real drums, so a null slot is DATA, not corruption
// (docs/166 §7.2; decomp seqplayer.c:767-792 searches raw pointer arrays). The shared parser has already
// read the pointer arrays and produced the REAL record counts, so the consistency check below compares
// against THOSE (`realInstruments`/`realDrums`), never against the descriptor's slot counts.
[[nodiscard]] Result<FontSlotMap> readFontSlotMap(std::span<const std::uint8_t> blob,
                                                  const SoundfontDescriptor& descriptor, int fontId,
                                                  int realInstruments, int realDrums) {
  Result<FontSlotMap> result;
  const auto fail = [&result](Code code, std::string detail, std::uint64_t offset) {
    result.error = Error{code, std::move(detail), offset};
    return result;
  };
  FontSlotMap map;
  map.fontId = fontId;
  if (!fitsBlob(blob, 0, 8)) {
    return fail(Code::TooSmall, "soundfont " + std::to_string(fontId) + " is shorter than its 8-byte header", 0);
  }
  std::uint32_t drumsBase = 0;
  std::uint32_t sfxBase = 0;
  (void)readU32(blob, 0, &drumsBase);
  (void)readU32(blob, 4, &sfxBase);
  (void)sfxBase;
  const std::uint64_t instrumentSlots = static_cast<std::uint64_t>(descriptor.numInstruments);
  if (!fitsBlob(blob, 8, instrumentSlots * 4)) {
    return fail(Code::CorruptHeader, "soundfont " + std::to_string(fontId) + "'s instrument pointer list is past the blob", 8);
  }
  map.numInstrumentSlots = static_cast<int>(instrumentSlots);
  map.instrumentSlots.assign(static_cast<std::size_t>(instrumentSlots), -1);
  int real = 0;
  for (std::uint64_t i = 0; i < instrumentSlots; ++i) {
    std::uint32_t pointer = 0;
    (void)readU32(blob, 8 + i * 4, &pointer);
    map.instrumentSlots[static_cast<std::size_t>(i)] = pointer == 0 ? -1 : real++;
  }
  if (real != realInstruments) {
    // Both counts are read from the same pointer array; a disagreement is a corrupt/aliased blob, not a
    // null slot (docs/166 §7.2: the null slots are exactly what makes `real` smaller than the slot count).
    return fail(Code::CorruptHeader,
                "soundfont " + std::to_string(fontId) + "'s non-null instrument pointer count " +
                    std::to_string(real) + " disagrees with the shared parser's " +
                    std::to_string(realInstruments) + " real instrument record(s)",
                8);
  }
  const std::uint64_t drumSlots = static_cast<std::uint64_t>(descriptor.numDrums);
  if (drumSlots > 0) {
    if (drumsBase == 0 || drumsBase % 16 != 0) {
      return fail(Code::CorruptHeader, "soundfont " + std::to_string(fontId) + "'s drum pointer list base is not 16-byte aligned", 0);
    }
    if (!fitsBlob(blob, drumsBase, drumSlots * 4)) {
      return fail(Code::CorruptHeader, "soundfont " + std::to_string(fontId) + "'s drum pointer list is past the blob", drumsBase);
    }
  }
  map.numDrumSlots = static_cast<int>(drumSlots);
  map.drumSlots.assign(static_cast<std::size_t>(drumSlots), -1);
  real = 0;
  for (std::uint64_t i = 0; i < drumSlots; ++i) {
    std::uint32_t pointer = 0;
    (void)readU32(blob, drumsBase + i * 4, &pointer);
    map.drumSlots[static_cast<std::size_t>(i)] = pointer == 0 ? -1 : real++;
  }
  if (real != realDrums) {
    return fail(Code::CorruptHeader,
                "soundfont " + std::to_string(fontId) + "'s non-null drum pointer count " +
                    std::to_string(real) + " disagrees with the shared parser's " +
                    std::to_string(realDrums) + " real drum record(s)",
                0);
  }
  result.value = std::move(map);
  return result;
}

// Parse one EnvelopePoint list (docs/166 §7.2: {s16 delay; s16 target}, terminals 0/-1/-2/-3 exactly as the
// SM64 script, docs/165 §6.4; the record type is shared because the record law is).
[[nodiscard]] bool parseOotEnvelope(std::span<const std::uint8_t> blob, std::uint32_t offset,
                                    Sm64Envelope& envelope) {
  std::size_t at = offset;
  bool terminated = false;
  while (envelope.points.size() < kMaxSoundfontEnvelopePoints) {
    std::int16_t delay = 0;
    std::int16_t target = 0;
    if (!fitsBlob(blob, at, 4) || !readS16(blob, at, &delay) || !readS16(blob, at + 2, &target)) return false;
    at += 4;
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
      envelope.gotoIndex = target;
      terminated = true;
      break;
    }
    if (delay == -3) {
      envelope.terminal = Sm64EnvelopeTerminal::Restart;
      terminated = true;
      break;
    }
    envelope.points.push_back(Sm64EnvelopePoint{delay, target});
  }
  return terminated;
}

// The engine's default envelope (decomp data.c:548-553): {1,32000} {1000,32000} HANG. It is used when a
// record's `envelope` offset is 0 (docs/166 §7.2 does not state the bytes; the decomp does, and the report
// says which was used).
[[nodiscard]] Sm64Envelope defaultOotEnvelope() {
  Sm64Envelope envelope;
  envelope.index = -1;
  envelope.terminal = Sm64EnvelopeTerminal::Hang;
  envelope.points.push_back(Sm64EnvelopePoint{1, 32000});
  envelope.points.push_back(Sm64EnvelopePoint{1000, 32000});
  return envelope;
}

struct OotSpanReport {
  std::uint64_t payloadBytes = 0;
  std::uint64_t vadpcmFrames = 0;
  std::uint64_t pcmSamples = 0;
  std::map<std::string, int> refusedCodecs;
  int resolved = 0;
  int raggedSamples = 0;
};

[[nodiscard]] Result<SoundfontSet> parseZelda64BankSetImpl(const AudioTables& tables,
                                                           std::span<const std::uint8_t> audiobankSegment,
                                                           std::span<const std::uint8_t> audiotableSegment,
                                                           int sequenceId, int fontFilter);

}  // namespace

Result<SoundfontSet> parseZelda64BankSet(const Zelda64BankSegments& segments) {
  Result<SoundfontSet> result;
  const auto fail = [&result](Code code, std::string detail, std::uint64_t offset) {
    result.error = Error{code, std::move(detail), offset};
    return result;
  };
  // 1. The descriptor tables (the shared parser owns this law).
  Result<AudioTables> tables = parseAudioTables(segments.codeSegment, segments.tableAddresses);
  if (!tables.ok()) {
    result.error = tables.error;
    return result;
  }
  if (segments.sequenceId < 0 || static_cast<std::size_t>(segments.sequenceId) >= tables->sequenceFonts.size()) {
    return fail(Code::NoSequence,
                "sequence id " + std::to_string(segments.sequenceId) + " is outside the parsed sequence table (" +
                    std::to_string(tables->sequenceFonts.size()) + " entries)",
                0);
  }
  return parseZelda64BankSetImpl(*tables, segments.audiobankSegment, segments.audiotableSegment,
                                 segments.sequenceId, segments.fontFilter);
}


// ---------------------------------------------------------------------------------------------------
// The shared Zelda64 parse implementation (behind both public overloads).
// ---------------------------------------------------------------------------------------------------
namespace {

[[nodiscard]] Result<SoundfontSet> parseZelda64BankSetImpl(const AudioTables& tables,
                                                           std::span<const std::uint8_t> audiobankSegment,
                                                           std::span<const std::uint8_t> audiotableSegment,
                                                           int sequenceId, int fontFilter) {
  Result<SoundfontSet> result;
  const auto fail = [&result](Code code, std::string detail, std::uint64_t offset) {
    result.error = Error{code, std::move(detail), offset};
    return result;
  };
  if (sequenceId < 0 || static_cast<std::size_t>(sequenceId) >= tables.sequenceFonts.size()) {
    return fail(Code::NoSequence,
                "sequence id " + std::to_string(sequenceId) + " is outside the sequence font table (" +
                    std::to_string(tables.sequenceFonts.size()) + " entries)",
                0);
  }
  Result<int> sequenceEntry = resolveAudioTableEntry(tables.sequenceTable, sequenceId);
  if (!sequenceEntry.ok()) {
    result.error = sequenceEntry.error;
    return result;
  }
  const SequenceFontList& fonts =
      tables.sequenceFonts[static_cast<std::size_t>(*sequenceEntry)];
  if (fonts.fontIds.empty()) {
    return fail(Code::CorruptHeader,
                "sequence " + std::to_string(sequenceId) + " has an empty gSequenceFontTable list", 0);
  }

  SoundfontSet set;
  set.model = N64BankModel::OotSoundfont;
  set.audioTables = tables;
  set.audiotableBytes.assign(audiotableSegment.begin(), audiotableSegment.end());
  set.sequenceId = sequenceId;
  set.sequenceFontList.assign(fonts.fontIds.begin(), fonts.fontIds.end());

  const std::size_t rows = tables.soundFontTable.entries.size();
  std::vector<Soundfont> parsedFonts(rows);
  std::vector<FontSlotMap> parsedSlotMaps(rows);
  std::vector<bool> parsed(rows, false);
  std::vector<bool> aliased(rows, false);
  OotSpanReport spanReport;
  int realFonts = 0;
  int instrumentSlots = 0;
  int realInstruments = 0;
  int drumSlots = 0;
  int realDrums = 0;
  int sampleRecords = 0;
  int sfxEntries = 0;
  int envelopeLists = 0;
  int defaultEnvelopes = 0;

  // Parse each REAL soundfont row once (a zero-size row aliases its target, docs/166 §3.3).
  for (std::size_t row = 0; row < rows; ++row) {
    Result<int> resolved = resolveAudioTableEntry(tables.soundFontTable, static_cast<int>(row));
    if (!resolved.ok()) {
      result.error = resolved.error;
      return result;
    }
    if (static_cast<std::size_t>(*resolved) != row) {
      aliased[row] = true;
      continue;
    }
    ++realFonts;
    const AudioTableEntry& entry = tables.soundFontTable.entries[row];
    const SoundfontDescriptor descriptor = describeSoundfont(entry, static_cast<int>(row));
    if (fontFilter >= 0 && static_cast<int>(row) != fontFilter) {
      parsedFonts[row] = Soundfont{};
      parsedFonts[row].descriptor = descriptor;
      parsedSlotMaps[row] = FontSlotMap{};
      parsedSlotMaps[row].fontId = static_cast<int>(row);
      continue;
    }
    const std::uint64_t fontOffset =
        static_cast<std::uint64_t>(tables.soundFontTable.romAddr) + descriptor.segmentOffset;
    if (!fitsBlob(audiobankSegment, fontOffset, descriptor.segmentSize) || descriptor.segmentSize < 0x10) {
      return fail(Code::CorruptHeader,
                  "soundfont " + std::to_string(row) + " spans [" + std::to_string(fontOffset) + ", +" +
                      std::to_string(descriptor.segmentSize) + ") outside the " +
                      std::to_string(audiobankSegment.size()) + "-byte Audiobank segment",
                  fontOffset);
    }
    const std::span<const std::uint8_t> blob(audiobankSegment.data() + fontOffset, descriptor.segmentSize);
    Result<Soundfont> font = parseSoundfont(blob, descriptor);
    if (!font.ok()) {
      result.error = Error{font.error.code,
                           "soundfont " + std::to_string(row) + ": " + font.error.detail,
                           font.error.offset};
      return result;
    }
    Result<FontSlotMap> slotMap =
        readFontSlotMap(blob, descriptor, static_cast<int>(row),
                        static_cast<int>(font->instruments.size()),
                        static_cast<int>(font->drums.size()));
    if (!slotMap.ok()) {
      result.error = slotMap.error;
      return result;
    }
    // EnvelopePoint lists, shared by the records that point at them (offset 0 = the engine default).
    std::set<std::uint32_t> offsets;
    for (const SoundfontInstrument& instrument : font->instruments) {
      if (instrument.envelope != 0) offsets.insert(static_cast<std::uint32_t>(instrument.envelope));
    }
    for (const SoundfontDrum& drum : font->drums) {
      if (drum.envelope != 0) offsets.insert(static_cast<std::uint32_t>(drum.envelope));
    }
    int defaultCount = 0;
    for (const SoundfontInstrument& instrument : font->instruments) {
      if (instrument.envelope == 0) ++defaultCount;
    }
    for (const SoundfontDrum& drum : font->drums) {
      if (drum.envelope == 0) ++defaultCount;
    }
    defaultEnvelopes += defaultCount;
    for (const std::uint32_t offset : offsets) {
      Sm64Envelope envelope;
      envelope.index = static_cast<int>(slotMap->envelopes.size());
      envelope.ctlOffset = offset;
      if (!parseOotEnvelope(blob, offset, envelope)) {
        return fail(Code::CorruptHeader,
                    "soundfont " + std::to_string(row) + " envelope at " + hex8(offset) +
                        " is malformed (past the blob, unaligned list, or no terminator)",
                    offset);
      }
      slotMap->envelopeByOffset.emplace_back(offset, envelope.index);
      slotMap->envelopes.push_back(std::move(envelope));
      ++envelopeLists;
    }
    instrumentSlots += static_cast<int>(slotMap->instrumentSlots.size());
    realInstruments += static_cast<int>(font->instruments.size());
    drumSlots += static_cast<int>(slotMap->drumSlots.size());
    realDrums += static_cast<int>(font->drums.size());
    sampleRecords += static_cast<int>(font->samples.size());
    sfxEntries += static_cast<int>(font->soundEffects.size());
    for (const SoundfontSample& sample : font->samples) {
      Result<SampleSpan> span = resolveSampleSpan(sample, descriptor, tables, audiotableSegment);
      if (!span.ok()) {
        if (span.error.code == Code::UnsupportedValue) {
          ++spanReport.refusedCodecs[span.error.detail];
        } else {
          ++spanReport.refusedCodecs["payload outside its sample bank: " + span.error.detail];
        }
        continue;
      }
      ++spanReport.resolved;
      spanReport.payloadBytes += span->bytes;
      spanReport.vadpcmFrames += span->vadpcmFrames;
      spanReport.pcmSamples += span->pcmSamples;
      if (span->remainderBytes != 0) ++spanReport.raggedSamples;
    }
    parsed[static_cast<std::size_t>(row)] = true;
    parsedFonts[row] = std::move(font.value);
    parsedSlotMaps[row] = std::move(slotMap.value);
  }

  // Row order with pointer aliases copied, so `soundfonts[fontId]` is always direct (the engine resolves a
  // font id to the aliased target, so a use of an aliasing row must see the target's records).
  set.soundfonts.resize(rows);
  set.fontSlotMaps.resize(rows);
  for (std::size_t row = 0; row < rows; ++row) {
    if (aliased[row]) {
      Result<int> target = resolveAudioTableEntry(tables.soundFontTable, static_cast<int>(row));
      if (!target.ok()) {
        result.error = target.error;
        return result;
      }
      set.soundfonts[row] = parsedFonts[static_cast<std::size_t>(*target)];
      set.fontSlotMaps[row] = parsedSlotMaps[static_cast<std::size_t>(*target)];
      set.fontSlotMaps[row].fontId = static_cast<int>(row);
    } else {
      set.soundfonts[row] = std::move(parsedFonts[row]);
      set.fontSlotMaps[row] = std::move(parsedSlotMaps[row]);
    }
  }

  std::string fontListText;
  for (std::size_t i = 0; i < set.sequenceFontList.size(); ++i) {
    if (i != 0) fontListText += ",";
    fontListText += std::to_string(set.sequenceFontList[i]);
  }
  set.diagnostics.push_back(
      "zelda64 banks: " + std::to_string(rows) + " soundfont row(s) (" + std::to_string(realFonts) +
      " real); sequence " + std::to_string(sequenceId) + " font list [" + fontListText + "] (reverse operand law)");
  set.diagnostics.push_back(
      "soundfont records: " + std::to_string(instrumentSlots) + " instrument slot(s)/" +
      std::to_string(realInstruments) + " real, " + std::to_string(drumSlots) + " drum slot(s)/" +
      std::to_string(realDrums) + " real, " + std::to_string(sampleRecords) + " sample header(s), " +
      std::to_string(sfxEntries) + " font SFX entr(ies)");
  set.diagnostics.push_back(
      "sample payloads: " + std::to_string(spanReport.resolved) + " resolved/" +
      std::to_string(sampleRecords) + ", " + std::to_string(spanReport.payloadBytes) + " bytes, " +
      std::to_string(spanReport.vadpcmFrames) + " VADPCM frame(s), " +
      std::to_string(spanReport.pcmSamples) + " decoded sample(s), " +
      std::to_string(spanReport.raggedSamples) + " ragged tail(s)");
  for (const auto& [reason, count] : spanReport.refusedCodecs) {
    set.diagnostics.push_back("sample payload refused: " + std::to_string(count) + " sample(s): " + reason);
  }
  set.diagnostics.push_back(
      "envelopes: " + std::to_string(envelopeLists) + " EnvelopePoint list(s) parsed, " +
      std::to_string(defaultEnvelopes) + " record(s) use the engine default envelope "
      "(decomp data.c:548-553 [V])");
  if (fontFilter >= 0) {
    set.diagnostics.push_back("font filter: only font " + std::to_string(fontFilter) +
                              " was parsed; other rows are descriptor-only");
  }
  result.value = std::move(set);
  return result;
}

}  // namespace

Result<SoundfontSet> parseZelda64BankSet(const N64SetImage& image, int sequenceId, int fontFilter) {
  Result<SoundfontSet> result;
  const std::span<const std::uint8_t> payload = image.blob(N64BlobKind::AudioTables, 0);
  if (payload.empty()) {
    result.error = Error{Code::CorruptHeader,
                         "parseZelda64BankSet: the set image carries no AudioTables blob", 0};
    return result;
  }
  Result<std::vector<N64DescriptorTable>> decoded = parseAudioTables(payload);
  if (!decoded.ok()) {
    result.error = decoded.error;
    return result;
  }
  const std::size_t soundfontBlobs = image.blobCount(N64BlobKind::Soundfont);
  if (soundfontBlobs != 1) {
    result.error = Error{Code::UnsupportedValue,
                         "parseZelda64BankSet: a Zelda64 set carries ONE Soundfont blob (the whole Audiobank "
                         "segment, docs/167 §167.2.8); this image has " + std::to_string(soundfontBlobs), 0};
    return result;
  }
  const std::size_t sampleBankBlobs = image.blobCount(N64BlobKind::SampleBank);
  if (sampleBankBlobs != 1) {
    result.error = Error{Code::UnsupportedValue,
                         "parseZelda64BankSet: a Zelda64 set carries ONE SampleBank blob (the whole Audiotable "
                         "segment, docs/167 §167.2.8); this image has " + std::to_string(sampleBankBlobs), 0};
    return result;
  }
  // One blob = the WHOLE Audiobank segment, so the descriptor table's row count is unrelated to the blob
  // count (docs/167 §167.2.8: the extracted/ROM loader packs every soundfont into this one blob). The
  // per-font slicing happens inside `parseZelda64BankSetImpl` from each row's segmentOffset/segmentSize.
  Result<AudioTables> tables = audioTablesFromDescriptors(*decoded, static_cast<int>(soundfontBlobs));
  if (!tables.ok()) {
    result.error = tables.error;
    return result;
  }
  if (sequenceId < 0) {
    result.error = Error{Code::NoSequence,
                         "parseZelda64BankSet: sequenceId is required (a set image does not say which sequence "
                         "is being imported)", 0};
    return result;
  }
  return parseZelda64BankSetImpl(*tables, image.blob(N64BlobKind::Soundfont, 0),
                                 image.blob(N64BlobKind::SampleBank, 0), sequenceId, fontFilter);
}

// ===================================================================================================
// 8. THE ZELDA64 USE COLLECTOR (docs/166 §7.4: the channel font operand maps REVERSED through the list)
// ===================================================================================================
namespace {

// docs/166 §7.4 / decomp seqplayer.c:1352-1356: realFontId = fontIds[numFonts - 1 - operand]; operand 0
// names the LAST list entry. (The shared helper `SequenceFontList::resolveFontOperand` is 1-based and
// refuses operand 0; the engine law is 0-based, so the bank layer applies the engine's own index math.)
[[nodiscard]] int ootFontIdForOperand(std::span<const int> fontIds, int operand) {
  if (fontIds.empty()) return -1;
  if (operand < 0 || static_cast<std::size_t>(operand) >= fontIds.size()) return -1;
  return fontIds[fontIds.size() - 1 - static_cast<std::size_t>(operand)];
}

}  // namespace

N64ProgramUseList collectZelda64ProgramUses(const MmlSequence& sequence, const MmlAbi& abi,
                                             std::span<const int> fontIds) {
  N64ProgramUseList list;
  std::set<std::tuple<int, int, int, int>> seen;
  // Returns the index of the (existing or new) use, or -1 when the note cannot be expressed as one - the
  // value N64ProgramUseSite::useIndex carries to the importer's 0xA1 bake (docs/167 §167.5.3).
  const auto addUse = [&](int fontOperand, int operand, int key, int trackIndex,
                          N64UseKind forcedKind) -> int {
    int effective = operand;
    const N64UseKind kind =
        forcedKind == N64UseKind::ChannelInstrument ? forcedKind : classifyOperand(abi, operand, &effective);
    const int fontId = ootFontIdForOperand(fontIds, fontOperand);
    if (fontId < 0) {
      ++list.unresolvedOperands;
      list.diagnostics.push_back("font operand " + std::to_string(fontOperand) +
                                 " is outside the sequence's " + std::to_string(fontIds.size()) +
                                 "-entry gSequenceFontTable list");
      return -1;
    }
    if (kind == N64UseKind::Unknown) {
      ++list.unresolvedOperands;
      list.diagnostics.push_back("instrument operand " + std::to_string(operand) +
                                 " is outside every range the ABI defines");
      return -1;
    }
    if (!seen.emplace(fontId, static_cast<int>(kind), operand, key).second) {
      ++list.usesDeduped;
      for (std::size_t i = 0; i < list.uses.size(); ++i) {
        const N64ProgramUse& use = list.uses[i];
        if (use.soundfont == fontId && static_cast<int>(use.kind) == static_cast<int>(kind) &&
            use.operand == operand && use.key == key) {
          return static_cast<int>(i);
        }
      }
      return -1;
    }
    N64ProgramUse use;
    use.soundfont = fontId;
    use.kind = kind;
    use.operand = operand;
    use.key = key;
    use.trackIndex = trackIndex;
    list.uses.push_back(use);
    if (kind == N64UseKind::ChannelInstrument) ++list.channelInstrumentUses;
    return static_cast<int>(list.uses.size()) - 1;
  };

  for (const MmlChannel& channel : sequence.channels) {
    int channelOperand = channel.program;
    int fontOperand = channel.soundfont >= 0 ? channel.soundfont : 0;  // channel font default = operand 0
    int channelTransposition = 0;
    for (const MmlLayer& layer : channel.layers) {
      int layerOperand = -1;
      int layerTransposition = 0;
      int noteOrdinal = 0;  // index among this layer's usable-key notes, matching N64ProgramUseSite
      for (const MmlCommand& command : layer.commands) {
        switch (command.kind) {
          case MmlCommandKind::Instrument: {
            if (command.argCount == 0) break;
            const int operand = command.args[0];
            if (command.section == kMmlSectionLayer) {
              layerOperand = operand;
            } else {
              channelOperand = operand;
            }
            break;
          }
          case MmlCommandKind::FontInstrument: {
            if (command.argCount >= 2) {
              fontOperand = command.args[0];
              const int operand = command.args[1];
              if (command.section == kMmlSectionLayer) {
                layerOperand = operand;
              } else {
                channelOperand = operand;
              }
            } else if (command.argCount == 1) {
              const int operand = command.args[0];
              if (command.section == kMmlSectionLayer) {
                layerOperand = operand;
              } else {
                channelOperand = operand;
              }
            }
            break;
          }
          case MmlCommandKind::Soundfont: {
            if (command.argCount == 0) break;
            fontOperand = command.args[0];
            break;
          }
          case MmlCommandKind::Transpose: {
            if (command.argCount == 0) break;
            const int value = static_cast<std::int8_t>(static_cast<std::uint8_t>(command.args[0]));
            if (command.section == kMmlSectionLayer) {
              layerTransposition = value;
            } else {
              channelTransposition = value;
            }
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
        int useIndex = -1;
        int operand = layerOperand >= 0 ? (layerOperand & 0xFF) : (channelOperand >= 0 ? (channelOperand & 0xFF) : -1);
        if (operand < 0) {
          ++list.unresolvedOperands;
          list.diagnostics.push_back("note at track " + std::to_string(trackIndex) +
                                     " sounds before any instrument was selected");
        } else {
          if (layerOperand >= 0 && operand == static_cast<int>(abi.channelInstrumentSentinel)) {
            // The layer's sentinel means "use the channel's instrument" (docs/166 §7.2).
            if (channelOperand < 0) {
              ++list.channelInstrumentUses;
              ++list.unresolvedOperands;
              list.diagnostics.push_back("note at track " + std::to_string(trackIndex) +
                                         " uses the 0xFF channel-instrument sentinel but no channel instrument "
                                         "was selected");
              operand = -1;
            } else {
              ++list.channelInstrumentUses;
              operand = channelOperand & 0xFF;
            }
          }
          if (operand >= 0) {
            // The SFX list is indexed by the engine's sfx id, not by the note: `(layerTransposition << 6) +
            // semitone` (decomp seqplayer.c:918-923), where semitone already carries the transpositions.
            if (operand == static_cast<int>(abi.sfxListOperand)) {
              const int semitone = key + channelTransposition + layerTransposition;
              const int sfxId = (layerTransposition << 6) + semitone;
              useIndex = addUse(fontOperand, operand, sfxId, trackIndex, N64UseKind::Unknown);
            } else {
              useIndex = addUse(fontOperand, operand, key, trackIndex, N64UseKind::Unknown);
            }
          }
        }
        // One site per note with a usable key, in walk order: the importer's 0xA1 bake walks the same notes
        // and uses `useIndex` + `N64BankBuild::modelProgram` to pick the program operand (docs/167 §167.5.3).
        N64ProgramUseSite site;
        site.channel = channel.index;
        site.layer = layer.index;
        site.noteOrdinal = noteOrdinal++;
        site.key = key;
        site.useIndex = useIndex;
        list.sites.push_back(site);
      }
    }
  }
  if (list.notes == 0) {
    list.diagnostics.push_back("no note commands were found: the sequence sounds nothing");
  }
  return list;
}

// ===================================================================================================
// 9. THE N64 SYNTHETIC WAVES (nine shapes for the Zelda64 operand range; docs/166 §7.2)
// ===================================================================================================
namespace {
constexpr std::size_t kN64WaveSamples = 168;  // six PSX blocks at 44100 Hz (the SM64 round's construction)
constexpr double kN64WaveHz = 44100.0 / static_cast<double>(kN64WaveSamples);
}  // namespace

std::vector<std::int16_t> synthesiseN64Wave(int wave) {
  const int index = wave - 0x80;
  if (index < 0 || index > 8) return {};
  std::vector<std::int16_t> body(kN64WaveSamples);
  const double amplitude = 24000.0;
  std::uint32_t noiseState = 0x1234'5678u;
  for (std::size_t i = 0; i < body.size(); ++i) {
    const double phase = static_cast<double>(i) / static_cast<double>(body.size());
    double value = 0.0;
    switch (index) {
      case 0:  // sawtooth
        value = 2.0 * phase - 1.0;
        break;
      case 1:  // triangle
        value = 1.0 - 4.0 * std::fabs(phase - 0.5);
        break;
      case 2:  // sine
        value = std::sin(2.0 * 3.14159265358979323846 * phase);
        break;
      case 3:  // square: 50% pulse width (decomp data.c gSquareWaveSample: 1/4 zero, 1/4 pos, 1/4 zero, 1/4 neg)
        if (phase >= 0.25 && phase < 0.5) {
          value = 1.0;
        } else if (phase >= 0.75 && phase < 1.0) {
          value = -1.0;
        } else {
          value = 0.0;
        }
        break;
      case 4:  // noise: deterministic LCG, one body per cycle (reported as an approximation)
        noiseState = noiseState * 1664525u + 1013904223u;
        value = static_cast<double>((noiseState >> 16) & 0xFFFFu) / 32767.5 - 1.0;
        break;
      case 5:  // bell: fundamental + a decaying third harmonic (approximation)
        value = 0.75 * std::sin(2.0 * 3.14159265358979323846 * phase) +
                0.25 * std::sin(6.0 * 3.14159265358979323846 * phase);
        break;
      case 6:  // 8-pulse: 1/8 active duty cycle (decomp data.c gEighthPulseWaveSample: 1/16 pos, 1/16 neg)
        if (phase >= 0.25 && phase < 0.3125) {
          value = 1.0;
        } else if (phase >= 0.75 && phase < 0.8125) {
          value = -1.0;
        } else {
          value = 0.0;
        }
        break;
      case 7:  // 4-pulse: 1/4 active duty cycle (decomp data.c gQuarterPulseWaveSample: 1/8 pos, 1/8 neg)
        if (phase >= 0.25 && phase < 0.375) {
          value = 1.0;
        } else if (phase >= 0.75 && phase < 0.875) {
          value = -1.0;
        } else {
          value = 0.0;
        }
        break;
      default:  // ASM noise: a second deterministic noise with a coarser step
        noiseState = noiseState * 1103515245u + 12345u;
        value = static_cast<double>((noiseState >> 20) & 0xFFFu) / 2047.5 - 1.0;
        break;
    }
    body[i] = static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0, 1.0) * amplitude));
  }
  return body;
}

// ---------------------------------------------------------------------------------------------------
// 10. THE ZELDA64 BUILD (the twin of the SM64 build, sharing every encode/ARAM/report helper)
// ---------------------------------------------------------------------------------------------------
namespace {

// The Zelda64 SAMPLE identity: (font, sampled record index) or (font, synthetic wave id). The TunedSample
// tuning is deliberately NOT part of the key (2026-11-12, the "low quality previews" regression): the tuning
// is a per-use PITCH multiplier on the engine's 32000 Hz sample, not a different sample. Keying the slot by
// tuning made the builder decode and encode one full copy per tuning - measured on The Last Battle, one
// 60k-sample record was encoded THIRTEEN times (445 KB of a 516 KB ARAM window) because the song uses it at
// thirteen semitone tunings. Every copy then pushed the ARAM ladder down until it stored ALL rows at 38 % of
// their source rate. With the tuning folded into each articulation's unity key (see the articulation bake) one
// encoded copy serves every tuning: bandwidth preserved, ARAM cost divided by the tuning multiplicity, and the
// import no longer re-encodes the same payload. The tuning lives in `OotResolved::tuningPpm`.
struct OotSlotKey {
  int font = 0;
  int kind = 0;  // 0 sampled record, 1 synthetic wave
  int sample = -1;
  int wave = -1;

  [[nodiscard]] bool operator<(const OotSlotKey& other) const noexcept {
    return std::tie(kind, font, sample, wave) < std::tie(other.kind, other.font, other.sample, other.wave);
  }
};

struct OotSlot {
  bool ok = false;
  std::string error;
  std::vector<std::int16_t> pcm;
  std::int64_t loopStart = -1;
  // THE RAW DECODE'S OWN WRAP STEP (docs/200 §200.4): |pcm[loopStart] - pcm[end-1]| divided by the loop body's
  // median adjacent step, measured BEFORE any resampling or encoding. Comparing it with the encoded row's seam
  // says whether the transcode adds the click (small raw, large encoded) or the material already has it.
  double rawSeamStepRatio = 0.0;
  double sourceRateHz = 32000.0;
  std::uint32_t sourceBytes = 0;
  bool synthetic = false;
  // THE ROW'S UNITY-KEY REFERENCE (docs/167 §167.5.4 correction, oracle-verified 2026-11-10): the OoT/MM
  // ABI's music pitch anchor is the SAME source pitch unit 39 as SM64 (oracle median 39.00 over 63 matched
  // notes), not the old 60 middle-C convention. A sampled row gets 39; a synthetic wave keeps 60 (its body
  // is generated on the 44100 grid and its base key is a stated convention).
  double referenceKey = 60.0;
  EncodedRow encoded;
};

struct OotResolved {
  bool ok = false;
  std::string error;
  int font = 0;
  int operand = 0;
  int key = -1;
  int keyLow = 0;
  int keyHigh = 127;
  int sourceKind = 0;
  int drumIndex = -1;
  double pan = -1.0;
  // docs/166 §7.2: the record's `envelope` field is the FILE OFFSET of the EnvelopePoint list; 0 means the
  // engine default envelope (decomp data.c:548-553 [V]). `envelope` below is the INDEX into
  // `fontSlotMaps[font].envelopes` that offset maps to, resolved once here; -1 = engine default.
  // `envelopeOffset` keeps the raw field for the report, and `envelopeUnmapped` marks an offset the parsed
  // font did not list (degraded to the default WITH a named diagnostic, never silently).
  int envelope = -1;
  int envelopeOffset = 0;
  bool envelopeUnmapped = false;
  int decayIndex = 0;
  OotSlotKey slot;
  // THE PER-USE TUNING, as the engine's TunedSample carries it (`tuning` is a pitch multiplier on the sample's
  // 32000 Hz base rate). It is NOT part of the slot key: one encoded payload serves every tuning, and the
  // articulation bake folds `12*log2(tuning)` semitones into the unity key (with the residual in fineTuneCents).
  long long tuningPpm = 1000000;
  std::string label;
};

constexpr double kOotSampleBaseRate = 32000.0;  // docs/166 §4.3 audio spec 0
constexpr double kEngineTicksPerSecondOot = 240.0;  // envelope delay unit derivation, see cpp comment below

// The key-off release law. Verified directly against live NUS-CZLE-USA.usflib RDRAM 0x1A7940
// (`adsrDecayTable[256]`) and shared via `hub::n64OotDecayIndexReleaseSeconds`.
[[nodiscard]] double ootDecayIndexReleaseSeconds(int decayIndex, double level01) {
  return hub::n64OotDecayIndexReleaseSeconds(decayIndex, level01);
}

// The OoT envelope script is linear fades of `delay` ticks to `target` levels (decomp effects.c:260-305).
// The delay unit is the SM64 script's unit: `delay * ticksPerUpdateScaled / tickRate` = delay * 0.75 / 180
// = delay / 240 seconds (decomp heap.c:981-983, effects.c:298), so the same 240 Hz constant as docs/165 §9.
[[nodiscard]] Sm64EnvelopeTimes measureOotEnvelope(const Sm64Envelope& envelope, int decayIndex) {
  Sm64EnvelopeTimes times;
  if (envelope.points.empty()) {
    times.sustainLevel01 = 1.0;
  } else {
    times.attackSeconds = static_cast<double>(envelope.points.front().ticks) / kEngineTicksPerSecondOot;
    double level = static_cast<double>(envelope.points.front().level);
    const double peak = level;
    double decaySeconds = 0.0;
    for (std::size_t i = 1; i < envelope.points.size(); ++i) {
      decaySeconds += static_cast<double>(envelope.points[i].ticks) / kEngineTicksPerSecondOot;
      level = static_cast<double>(envelope.points[i].level);
    }
    times.sustainLevel01 = std::clamp(level / static_cast<double>(kEnvelopeMax), 0.0, 1.0);
    if (level < peak) times.decaySeconds = decaySeconds;
  }
  times.hangTerminal = envelope.terminal == Sm64EnvelopeTerminal::Hang;
  const double effectiveLevel01 = times.sustainLevel01 > 0.05 ? times.sustainLevel01 : 1.0;
  const double release = ootDecayIndexReleaseSeconds(decayIndex, effectiveLevel01);
  times.releaseHolds = !std::isfinite(release);
  times.releaseSeconds = release;
  return times;
}

// Resolve the engine's raw slot selection for one use (docs/166 §7.2 laws).
[[nodiscard]] OotResolved resolveOotUse(const SoundfontSet& set, const N64ProgramUse& use) {
  OotResolved resolved;
  resolved.font = use.soundfont;
  resolved.operand = use.operand;
  resolved.key = use.key;
  const auto fail = [&resolved](std::string message) {
    resolved.ok = false;
    resolved.error = std::move(message);
    return resolved;
  };
  if (use.soundfont < 0 || static_cast<std::size_t>(use.soundfont) >= set.soundfonts.size()) {
    return fail("font " + std::to_string(use.soundfont) + " is outside the parsed " +
                std::to_string(set.soundfonts.size()) + "-row soundfont table");
  }
  const Soundfont& font = set.soundfonts[static_cast<std::size_t>(use.soundfont)];
  const FontSlotMap& slots = set.fontSlotMaps[static_cast<std::size_t>(use.soundfont)];
  if (font.instruments.empty() && font.drums.empty() && font.samples.empty() && font.soundEffects.empty()) {
    return fail("font " + std::to_string(use.soundfont) + " was not parsed (or has no records)");
  }
  // docs/166 §7.2: `Instrument.envelope`/`Drum.envelope` are FILE OFFSETS into the soundfont blob, and 0 is
  // the engine default envelope (decomp data.c:548-553 [V]). The parse stored each distinct offset -> parsed
  // list index in `FontSlotMap::envelopeByOffset`; look the offset up there — never index `envelopes` with an
  // offset. An offset the parse did not list degrades to the engine default and is named by the builder.
  const auto envelopeIndexFor = [&slots](int fileOffset, bool* mapped) -> int {
    *mapped = true;
    if (fileOffset == 0) return -1;  // 0 = engine default envelope, NOT envelopes[0]
    for (const auto& entry : slots.envelopeByOffset) {
      if (static_cast<int>(entry.first) == fileOffset) return entry.second;
    }
    *mapped = false;  // defensive: a record naming an offset the font's parsed lists do not contain
    return -1;
  };
  const auto sampleSlot = [&](const TunedSample& tuned, int sourceKind, int drumIndex, double pan,
                              int envelope, int decayIndex, std::string label) -> OotResolved {
    if (tuned.sample < 0) {
      return fail(label + " has no sample for this use (the engine plays silence: docs/166 §7.2)");
    }
    resolved.ok = true;
    resolved.sourceKind = sourceKind;
    resolved.drumIndex = drumIndex;
    resolved.pan = pan;
    resolved.envelope = envelope;
    resolved.decayIndex = decayIndex;
    resolved.slot = OotSlotKey{use.soundfont, 0, tuned.sample, -1};
    resolved.tuningPpm = static_cast<long long>(std::llround(tuned.tuning * 1e6));
    if (resolved.tuningPpm <= 0) resolved.tuningPpm = 1000000;
    resolved.label = std::move(label);
    return resolved;
  };
  switch (use.kind) {
    case N64UseKind::Instrument: {
      if (use.operand < 0 || static_cast<std::size_t>(use.operand) >= slots.instrumentSlots.size()) {
        return fail("instrument operand " + std::to_string(use.operand) + " is past font " +
                    std::to_string(use.soundfont) + "'s " + std::to_string(slots.instrumentSlots.size()) +
                    " instrument slots (the engine mutes it)");
      }
      const int realIndex = slots.instrumentSlots[static_cast<std::size_t>(use.operand)];
      if (realIndex < 0) {
        return fail("font " + std::to_string(use.soundfont) + " instrument slot " +
                    std::to_string(use.operand) + " is NULL (the engine plays silence)");
      }
      const SoundfontInstrument& instrument = font.instruments[static_cast<std::size_t>(realIndex)];
      const int key = use.key >= 0 ? std::clamp(use.key, 0, 127) : 60;
      const TunedSample* zone = &instrument.normal;
      if (key < instrument.normalLow) zone = &instrument.low;
      else if (key > instrument.normalHigh) zone = &instrument.high;
      resolved.keyLow = instrument.normalLow;
      resolved.keyHigh = instrument.normalHigh;
      const bool keySplit = instrument.low.sample >= 0 || instrument.high.sample >= 0;
      bool envelopeMapped = true;
      const int envelopeIndex = envelopeIndexFor(instrument.envelope, &envelopeMapped);
      OotResolved resolvedUse =
          sampleSlot(*zone, keySplit ? 2 : 0, -1, -1.0, envelopeIndex, instrument.decayIndex,
                     "font " + std::to_string(use.soundfont) + " instrument " +
                         std::to_string(use.operand) + " (key " + std::to_string(key) + ")");
      resolvedUse.envelopeOffset = instrument.envelope;
      resolvedUse.envelopeUnmapped = resolvedUse.ok && !envelopeMapped;
      return resolvedUse;
    }
    case N64UseKind::DrumList: {
      if (use.key < 0) {
        return fail("drum use without a note: the engine's drum id is the final semitone (docs/166 §7.2)");
      }
      if (static_cast<std::size_t>(use.key) >= slots.drumSlots.size()) {
        return fail("drum semitone " + std::to_string(use.key) + " is past font " +
                    std::to_string(use.soundfont) + "'s " + std::to_string(slots.drumSlots.size()) +
                    " drum slots (the engine mutes it)");
      }
      const int realIndex = slots.drumSlots[static_cast<std::size_t>(use.key)];
      if (realIndex < 0) {
        return fail("font " + std::to_string(use.soundfont) + " drum slot " + std::to_string(use.key) +
                    " is NULL (the engine plays silence)");
      }
      const SoundfontDrum& drum = font.drums[static_cast<std::size_t>(realIndex)];
      resolved.drumIndex = use.key;
      bool envelopeMapped = true;
      const int envelopeIndex = envelopeIndexFor(drum.envelope, &envelopeMapped);
      OotResolved resolvedUse =
          sampleSlot(drum.sample, 1, use.key, static_cast<double>(drum.pan), envelopeIndex,
                     drum.decayIndex, "font " + std::to_string(use.soundfont) + " drum " +
                                          std::to_string(use.key));
      resolvedUse.envelopeOffset = drum.envelope;
      resolvedUse.envelopeUnmapped = resolvedUse.ok && !envelopeMapped;
      return resolvedUse;
    }
    case N64UseKind::SfxList: {
      if (use.key < 0 || static_cast<std::size_t>(use.key) >= font.soundEffects.size()) {
        return fail("font " + std::to_string(use.soundfont) + " has no SFX entry " +
                    std::to_string(use.key) + " (font SFX count " +
                    std::to_string(font.soundEffects.size()) + ")");
      }
      const TunedSample& tuned = font.soundEffects[static_cast<std::size_t>(use.key)];
      return sampleSlot(tuned, 3, -1, -1.0, -1, 0,
                        "font " + std::to_string(use.soundfont) + " SFX " + std::to_string(use.key));
    }
    case N64UseKind::SyntheticWave: {
      const std::vector<std::int16_t> body = synthesiseN64Wave(use.operand);
      if (body.empty()) {
        return fail("synthetic wave " + hex8(static_cast<std::uint32_t>(use.operand)) +
                    " is outside the ABI's 0x80..0x88 range");
      }
      resolved.ok = true;
      resolved.sourceKind = 4;
      resolved.key = use.key >= 0 ? std::clamp(use.key, 0, 127) : 60;
      resolved.slot = OotSlotKey{use.soundfont, 1, -1, use.operand};
    resolved.tuningPpm = 1000000;  // a synthetic wave is generated on the 44100 grid: no tuning fold
      resolved.label = std::string("synthetic wave ") + hex8(static_cast<std::uint32_t>(use.operand));
      return resolved;
    }
    case N64UseKind::ChannelInstrument:
      return fail("operand 0xFF (channel-instrument sentinel) reached the bank builder unresolved");
    case N64UseKind::Unknown:
      break;
  }
  return fail("instrument operand " + std::to_string(use.operand) + " cannot be classified");
}

// Decode one slot's PCM. VADPCM goes through the shared decoder; the uncompressed codecs are converted to
// the same PCM16 form, and the RAM-only codec is refused by name (the engine mutes it off RAM, docs/166 §7.3).
[[nodiscard]] OotSlot buildOotSlot(const SoundfontSet& set, const OotSlotKey& key,
                                   const N64BankOptions& options) {
  OotSlot slot;
  if (key.kind == 1) {
    slot.pcm = synthesiseN64Wave(key.wave);
    if (slot.pcm.empty()) {
      slot.error = "the synthetic-wave generator returned no samples";
      return slot;
    }
    slot.loopStart = 0;
    slot.sourceRateHz = 44100.0;
    // In N64, unity pitch is pitch 39 (kN64SourcePitchUnity). The synthetic wave of 168 samples at 44.1 kHz
    // has a 262.5 Hz (C4) fundamental. In the N64 playback engine, gWaveSamples (64 samples at 32 kHz with
    // 1.0465 freqRatio) has unity frequency 523.25 Hz (C5) at key 39. To match the N64 pitch unity without
    // playing 2-3 octaves too low, referenceKey is anchored to kN64SourcePitchUnity - 12.0 (27.0), so key 39
    // plays C5 (525 Hz) rather than C2/D#2.
    slot.referenceKey = kN64SourcePitchUnity - 12.0;
    slot.synthetic = true;
    slot.ok = true;
    return slot;
  }
  const Soundfont& font = set.soundfonts[static_cast<std::size_t>(key.font)];
  if (key.sample < 0 || static_cast<std::size_t>(key.sample) >= font.samples.size()) {
    slot.error = "font " + std::to_string(key.font) + " sample index " + std::to_string(key.sample) +
                 " is outside the parsed records";
    return slot;
  }
  const SoundfontSample& sample = font.samples[static_cast<std::size_t>(key.sample)];
  Result<SampleSpan> span = resolveSampleSpan(sample, font.descriptor, set.audioTables, set.audiotableBytes);
  if (!span.ok()) {
    slot.error = "font " + std::to_string(key.font) + " sample " + std::to_string(key.sample) + ": " +
                 sampleCodecName(sample.codec) + ": " + span.error.detail;
    return slot;
  }
  // THE PAYLOAD STARTS AT THE BANK'S OWN BASE PLUS THE BANK-RELATIVE OFFSET (2026-11-14, the user's "bad intro
  // samples" report for 12 Inside the Deku Tree / 69 Spirit Temple / 42 Inside Jabu-Jabu / 33 Goron City). The
  // slice used to start at `span->bankOffset` alone, i.e. that offset inside the WHOLE Audiotable, so every
  // sample whose font names sample bank 2/3/5/6 was decoded from bank 0's bytes: the first ~164 frames of
  // bank 0 happen to be a valid VADPCM stream and the frames after it are another sample's, whose predictor
  // pages exceed the book's - "vadpcm: frame 164 predictor page 2 is not below npredictors 2". Every use
  // failed, the bank came out EMPTY and those four songs played with wrong material. Sample banks 0 and its
  // alias 1 start at offset 0, which is why every song whose font uses bank 0/1 was unaffected.
  const std::uint64_t payloadAt = span->bankBase + span->bankOffset;
  if (!fitsBlob(set.audiotableBytes, payloadAt, span->bytes)) {
    slot.error = "font " + std::to_string(key.font) + " sample " + std::to_string(key.sample) +
                 " payload leaves the Audiotable segment (bank " + std::to_string(span->sampleBank) +
                 " at " + std::to_string(span->bankBase) + " + " + std::to_string(span->bankOffset) + ")";
    return slot;
  }
  const std::span<const std::uint8_t> payload(set.audiotableBytes.data() + payloadAt,
                                              static_cast<std::size_t>(span->bytes));
  VadpcmDecodeOptions decodeOptions;
  decodeOptions.useLoopState = true;
  decodeOptions.maxSamples = std::max(options.maxSampleBytes / 2u, 1024u);
  switch (sample.codec) {
    case static_cast<int>(SampleCodec::Adpcm):
    case static_cast<int>(SampleCodec::SmallAdpcm): {
      decodeOptions.format =
          sample.codec == static_cast<int>(SampleCodec::Adpcm) ? VadpcmFormat::Adpcm4Bit : VadpcmFormat::Adpcm2Bit;
      // RAGGED PAYLOAD LAW (docs/166 §8.2 corrected by docs/170 §8's measured corpus: real OoT sample sizes
      // are not 9-byte multiples, 4,544,790 bytes over 548,660 whole frames): the decomp decoder reads
      // floor(size / frameBytes) COMPLETE frames and ignores the tail, which `resolveSampleSpan` already
      // reported as `vadpcmFrames`/`remainderBytes`. Decode those whole frames; a ragged tail is not a decode
      // error and must not refuse the sample (the shipped `decodeVadpcm` contract takes whole frames only).
      const auto frameBytes = static_cast<std::size_t>(sampleFrameBytes(sample.codec));
      const std::size_t wholeFrameBytes =
          static_cast<std::size_t>(span->vadpcmFrames) * frameBytes;
      const std::span<const std::uint8_t> wholeFrames = payload.first(wholeFrameBytes);
      const Result<VadpcmPcm> decoded = decodeVadpcm(wholeFrames, sample.book, &sample.loop, decodeOptions);
      if (!decoded.ok()) {
        slot.error = "font " + std::to_string(key.font) + " sample " + std::to_string(key.sample) +
                     " could not be decoded: " + codeNameText(decoded.error.code) + ": " + decoded.error.detail;
        return slot;
      }
      slot.pcm = decoded->pcm;
      break;
    }
    case static_cast<int>(SampleCodec::S8): {
      slot.pcm.reserve(payload.size());
      for (const std::uint8_t byte : payload) {
        slot.pcm.push_back(static_cast<std::int16_t>(static_cast<std::int8_t>(byte)) << 8);
      }
      break;
    }
    case static_cast<int>(SampleCodec::S16): {
      slot.pcm.reserve(payload.size() / 2);
      for (std::size_t at = 0; at + 1 < payload.size(); at += 2) {
        std::int16_t value = 0;
        (void)readS16(payload, at, &value);
        slot.pcm.push_back(value);
      }
      break;
    }
    case static_cast<int>(SampleCodec::S16InMemory):
      slot.error = "font " + std::to_string(key.font) + " sample " + std::to_string(key.sample) +
                   " is CODEC_S16_INMEMORY: the engine mutes it unless it is RAM-resident (docs/166 §7.3)";
      return slot;
    case static_cast<int>(SampleCodec::Reverb):
      slot.error = "font " + std::to_string(key.font) + " sample " + std::to_string(key.sample) +
                   " is CODEC_REVERB: docs/166 §7.3 does not state its frame geometry";
      return slot;
    default:
      slot.error = "font " + std::to_string(key.font) + " sample " + std::to_string(key.sample) +
                   " has codec " + std::to_string(sample.codec) + ", which is not a documented SampleCodec";
      return slot;
  }
  if (slot.pcm.empty()) {
    slot.error = "the decoded sample is empty";
    return slot;
  }
  // Playable window: a looping sample's loop start must be inside the decode; the loop's `end` is the
  // engine's end of the looping section, and `loopNumFrames` (when set) is the total clip length.
  const std::size_t decoded = slot.pcm.size();
  const bool looping = sample.loop.count != 0;
  if (looping) {
    if (sample.loop.start >= decoded) {
      slot.error = "the loop start is past the decoded length";
      return slot;
    }
    std::size_t playable = sample.loop.end != 0 ? std::min<std::size_t>(sample.loop.end, decoded) : decoded;
    if (playable <= sample.loop.start) {
      slot.error = "the loop end is at/before its start";
      return slot;
    }
    slot.pcm.resize(playable);
    slot.loopStart = static_cast<std::int64_t>(sample.loop.start);
    // THE RAW DECODE'S WRAP STEP (docs/200 §200.4), measured before any resampling: the yardstick is the loop
    // body's median adjacent step.
    {
      const std::size_t start = static_cast<std::size_t>(slot.loopStart);
      if (start + 32u < slot.pcm.size()) {
        std::vector<int> steps;
        steps.reserve(slot.pcm.size() - start);
        for (std::size_t i = start; i + 1 < slot.pcm.size(); ++i) {
          steps.push_back(std::abs(static_cast<int>(slot.pcm[i + 1]) - static_cast<int>(slot.pcm[i])));
        }
        std::sort(steps.begin(), steps.end());
        const double median = steps.empty() ? 0.0 : static_cast<double>(steps[steps.size() / 2]);
        if (median > 0.0) {
          slot.rawSeamStepRatio =
              std::fabs(static_cast<double>(slot.pcm[start]) - static_cast<double>(slot.pcm.back())) / median;
        }
      }
    }
  } else if (sample.loopNumFrames != 0 && sample.loopNumFrames < decoded) {
    slot.pcm.resize(sample.loopNumFrames);
  }
  slot.sourceBytes = static_cast<std::uint32_t>(span->bytes);
  // THE STORED MATERIAL IS AT THE ENGINE'S OWN 32000 Hz BASE (2026-11-12, the tuning-dedupe fix). The decoded
  // VADPCM bytes are identical for every TunedSample tuning of this record, so the tuning cannot be a storage
  // rate: it is folded into each articulation's unity key (see the bake) and one encoded copy serves every
  // tuning. Previously the slot key carried the tuning and this line set sourceRateHz = 32000*tuning, which
  // encoded one full copy per tuning (13 copies of one Last Battle sample = 445 KB of a 516 KB window).
  slot.sourceRateHz = kOotSampleBaseRate;
  // THE OoT/ZELDA64 MUSIC ANCHOR IS UNIT 39, THE SAME AS SM64 (oracle measurement 2026-11-10: the matched
  // per-note pitch implied A = 39.00 median over Fairy Flying/Kokiri/Boss Battle). The old hardcoded 60 in
  // `buildZelda64Bank`'s encode call was the whole defect: every OoT music note rendered exactly 2100 cents
  // (21 semitones) flat, while one-shot/voice samples at natural pitch sounded right - the user's "Zelda's
  // sample pitches are not correct for the music. The voice samples are correct though".
  slot.referenceKey = kN64SourcePitchUnity;
  slot.ok = true;
  if (slot.pcm.size() > options.maxSampleBytes / 2u) {
    slot.ok = false;
    slot.error = "the decoded sample is larger than N64BankOptions::maxSampleBytes";
  }
  return slot;
}

[[nodiscard]] int fontCodecOf(const SoundfontSet& set, const OotResolved& use) {
  if (use.slot.kind != 0 || use.slot.sample < 0) return -1;
  const Soundfont& font = set.soundfonts[static_cast<std::size_t>(use.font)];
  if (static_cast<std::size_t>(use.slot.sample) >= font.samples.size()) return 0;
  return font.samples[static_cast<std::size_t>(use.slot.sample)].codec;
}

}  // namespace

Result<N64BankBuild> buildZelda64Bank(const SoundfontSet& set, std::span<const N64ProgramUse> uses,
                                      const N64BankOptions& options) {
  Result<N64BankBuild> result;
  N64BankBuild& build = result.value;
  const auto fail = [&result](std::string message) {
    result.error = Error{Code::UnsupportedValue, std::move(message), 0};
    return result;
  };
  if (set.model != N64BankModel::OotSoundfont) {
    return fail("buildZelda64Bank: the set is not an OotSoundfont set (use buildN64Bank's dispatch)");
  }
  if (set.soundfonts.empty() || set.audiotableBytes.empty()) {
    return fail("buildZelda64Bank: the parsed set has no soundfonts or no Audiotable bytes");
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
  // ---- 1. resolve uses and decode every distinct sample payload --------------------------------
  std::vector<OotResolved> resolved(uses.size());
  std::map<OotSlotKey, OotSlot> slots;
  std::map<std::string, int> unresolvedReasons;
  std::set<int> fontsUsed;
  int usesResolved = 0;
  for (std::size_t i = 0; i < uses.size(); ++i) {
    resolved[i] = resolveOotUse(set, uses[i]);
    if (!resolved[i].ok) {
      ++build.usesUnresolved;
      ++unresolvedReasons[resolved[i].error];
      continue;
    }
    ++usesResolved;
    fontsUsed.insert(resolved[i].font);
    if (slots.find(resolved[i].slot) == slots.end()) {
      slots.emplace(resolved[i].slot, buildOotSlot(set, resolved[i].slot, options));
    }
  }
  for (std::size_t i = 0; i < uses.size(); ++i) {
    OotResolved& use = resolved[i];
    if (!use.ok) continue;
    const OotSlot& slot = slots.find(use.slot)->second;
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
    build.diagnostics.push_back("bank model: zelda64 AudioTables/Audiobank/Audiotable");
    build.diagnostics.push_back("uses: 0 of " + std::to_string(uses.size()) + " resolved");
    for (const auto& [reason, count] : unresolvedReasons) {
      build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
    }
    result.error = Error{Code::UnsupportedValue,
                         "buildZelda64Bank: no use resolved, so the song would sound nothing", 0};
    return result;
  }
  // ---- 2. encode + ARAM fit (identical law to the SM64 build) ----------------------------------
  const auto encodeAll = [&](double scale) {
    std::size_t total = 0;
    for (auto& [key, slot] : slots) {
      (void)key;
      if (!slot.ok) continue;
      const double target = options.resampleTo44100 ? 44100.0 : slot.sourceRateHz * scale;
      slot.encoded = encodeRow(slot.pcm, slot.loopStart, slot.sourceRateHz, target, slot.referenceKey, options);
      if (slot.encoded.ok) total += slot.encoded.blocks.size();
    }
    return total;
  };
  const bool aramLimited = aramWindowIsLimited(options);
  const std::uint64_t usableAram = usableAramBytes(options);
  std::size_t encodedTotal = encodeAll(1.0);
  bool fitted = !aramLimited || encodedTotal <= usableAram;
  bool policyExhausted = false;
  double aramScale = 1.0;  // < 1 when the ARAM ladder had to shrink every row's target rate (named in the report)

  if (aramLimited && !fitted && options.fitAram) {
    for (const double scale : kAramDownshifts) {
      if (std::fabs(scale - 1.0) < 1e-9) continue;
      aramScale = scale;
      encodedTotal = encodeAll(scale);

      if (encodedTotal <= usableAram) {
        fitted = true;
        break;
      }
    }
    policyExhausted = !fitted;
  }
  build.fitsAram = fitted;

  for (std::size_t i = 0; i < uses.size(); ++i) {
    OotResolved& use = resolved[i];
    if (!use.ok) continue;
    const OotSlot& slot = slots.find(use.slot)->second;
    if (!slot.encoded.ok) {
      use.ok = false;
      use.error = slot.encoded.error;
      --usesResolved;
      ++build.usesUnresolved;
      ++unresolvedReasons[use.error];
    }
  }
  build.usesResolved = usesResolved;
  // ---- 3. bake articulations + programs --------------------------------------------------------
  struct ArtKey {
    OotSlotKey slot;
    int envelope = -1;
    int decayIndex = 0;
    int key = -1;  // drums only
    long long tuningPpm = 1000000;  // the per-use pitch fold lives in the articulation's unity key

    [[nodiscard]] bool operator<(const ArtKey& other) const noexcept {
      return std::tie(slot, envelope, decayIndex, key, tuningPpm) <
             std::tie(other.slot, other.envelope, other.decayIndex, other.key, other.tuningPpm);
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
  std::map<OotSlotKey, int> slotIndex;
  int nextSlot = 0;
  for (const auto& [key, slot] : slots) {
    (void)slot;
    slotIndex.emplace(key, nextSlot++);
  }
  std::map<ArtKey, int> articulationByKey;
  std::map<int, int> programToArticulation;
  std::map<int, int> articulationToProgram;
  std::vector<ArtRow> articulationRows;
  int nextMelodicProgram = 0;
  std::map<std::pair<int, int>, EnvelopeChoice> envelopeCache;  // (envelope idx, decay index) -> choice
  std::map<int, int> decayIndexRowCount;
  // (font id, raw envelope file offset) -> use rows that named an offset the parse did not list. The build
  // degrades those to the engine default envelope and NAMES them in the report (docs/166 §7.2: offset 0 is
  // the default; any other offset must have been parsed into FontSlotMap::envelopes at parse time).
  std::map<std::pair<int, int>, int> unmappedEnvelopeRows;
  // THE NATIVE MATERIAL, sized to the articulations (docs/200 §200.6) BEFORE the per-use loop that fills it: a row
  // shared by several programs keeps one decode, and the fill below only accepts an index that exists.
  build.nativeSamples.assign(build.bank.articulations.size(), N64NativeSample{});
  for (std::size_t i = 0; i < uses.size(); ++i) {
    const OotResolved& use = resolved[i];
    if (!use.ok) {
      build.modelProgram.push_back(-1);
      build.samples.emplace_back();
      continue;
    }
    const OotSlot& slot = slots.find(use.slot)->second;
    const int slotIdx = slotIndex.find(use.slot)->second;
    const std::pair<int, int> envelopeKey{use.envelope, use.decayIndex};
    EnvelopeChoice choice;
    const auto cached = envelopeCache.find(envelopeKey);
    if (cached != envelopeCache.end()) {
      choice = cached->second;
    } else {
      Sm64Envelope envelope = defaultOotEnvelope();
      const FontSlotMap& slotMap = set.fontSlotMaps[static_cast<std::size_t>(use.font)];
      // `use.envelope` is the parsed-list INDEX that `resolveOotUse` mapped the record's file offset to
      // (docs/166 §7.2); -1 is the engine default envelope. Never index the vector with a raw file offset.
      if (use.envelope >= 0 && static_cast<std::size_t>(use.envelope) < slotMap.envelopes.size()) {
        envelope = slotMap.envelopes[static_cast<std::size_t>(use.envelope)];
      }
      choice = choosePsxEnvelope(measureOotEnvelope(envelope, use.decayIndex));
      envelopeCache.emplace(envelopeKey, choice);
    }
    if (use.envelopeUnmapped) ++unmappedEnvelopeRows[{use.font, use.envelopeOffset}];
    ++decayIndexRowCount[use.decayIndex];
    const ArtKey artKey{use.slot, use.envelope, use.decayIndex, use.drumIndex >= 0 ? use.key : -1,
                        use.tuningPpm};
    auto artIt = articulationByKey.find(artKey);
    if (artIt == articulationByKey.end()) {
      const int artIndex = static_cast<int>(build.bank.articulations.size());
      // KEEP THE NATIVE BANK IN STEP WITH THE ARTICULATIONS (docs/200 §200.6): the row is appended just below, so
      // the native slot must exist from the same moment.
      build.nativeSamples.resize(build.bank.articulations.size() + 1);
      if (artIndex >= std::min<int>(options.maxArticulations, static_cast<int>(kMaxPrograms))) {
        return fail("this song resolves to more than " + std::to_string(options.maxArticulations) +
                    " articulations; the model's 0xA1 program operand is one byte");
      }
      int program = 0;
      play::AkaoArticulation art;
      art.adsrFields = choice.fields;
      art.adsr = play::adsrFromFields(choice.fields.data());
      art.unityKey = slot.encoded.unityKey;
      art.fineTuneCents = slot.encoded.fineTuneCents;
      // THE STEP LIMITER'S RATE IS THE RATE THE PLAYER CONSUMES AT KEY 39, i.e. the storage rate times the
      // row's tuning - the same quantity the old per-tuning slots stored as their source rate. It is not the
      // shared payload's storage rate: the Player's `applyVoiceStepLimit` caps the pitch step at
      // storedRateHz/outputRate, so a tuned row that reports the untuned rate would be clamped at ~1.0x and
      // play flat. (docs/167 §167.5.4 fold; the sfx pitch-law gate pins U = 39 + 12*log2(44100/this).)
      art.storedRateHz = static_cast<std::uint32_t>(std::max<long long>(
          1, static_cast<long long>(std::llround(static_cast<double>(slot.encoded.rateHz) *
                                                 static_cast<double>(use.tuningPpm) / 1e6))));
      // THE PER-USE TUNING FOLD (2026-11-12, the low-quality-previews fix). The slot key no longer carries the
      // TunedSample tuning, so one encoded payload serves every tuning. The tuning is a pitch multiplier on the
      // engine's own sample rate, and the storage-rate fold already turned the encoded rate into a unity key, so
      // the tuning is one more semitone offset on top: unityKey -= 12*log2(tuning), with the sub-semitone
      // residue in fineTuneCents (an int-cent field). The synthetic-wave rows carry tuningPpm 1000000 (no fold).
      const double tuningSemitones =
          use.tuningPpm > 0 ? 12.0 * std::log2(static_cast<double>(use.tuningPpm) / 1e6) : 0.0;
      const int tuningWholeSemitones = static_cast<int>(std::lround(tuningSemitones));
      const int tuningCents = static_cast<int>(
          std::lround((tuningSemitones - static_cast<double>(tuningWholeSemitones)) * 100.0));
      art.unityKey -= tuningWholeSemitones;
      art.fineTuneCents += tuningCents;
      if (use.drumIndex >= 0) {
        if (use.drumIndex >= static_cast<int>(kMelodicProgramLimit)) {
          return fail("drum semitone " + std::to_string(use.drumIndex) +
                      " cannot be baked: drum programs live at " +
                      std::to_string(play::AkaoBank::kPercussionProgramBase) +
                      "..127 and only 64 fit (docs/167 §167.5.3)");
        }
        program = static_cast<int>(play::AkaoBank::kPercussionProgramBase) + use.drumIndex;
        if (programToArticulation.count(program) != 0) {
          return fail("two different drum rows claim the percussion program " + std::to_string(program));
        }
        art.drumUnityKey = art.unityKey;
        art.percussionIndex = static_cast<std::int16_t>(use.drumIndex);
        art.percussionPan = static_cast<std::int16_t>(
            std::clamp(static_cast<int>(std::lround(use.pan < 0.0 ? 64.0 : use.pan)), 0, 127));
      } else {
        if (nextMelodicProgram >= static_cast<int>(kMelodicProgramLimit)) {
          return fail("this song resolves to more than 64 melodic programs (0..63)");
        }
        program = nextMelodicProgram++;
      }
      build.bank.articulations.push_back(art);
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
    sample.soundfont = use.font;
    sample.program = use.operand;
    sample.key = use.key;
    sample.keyLow = use.keyLow;
    sample.keyHigh = use.keyHigh;
    sample.modelProgram = artIndex;
    sample.sourceCodec = slot.synthetic ? -1 : fontCodecOf(set, use);
    sample.sourceKind = use.sourceKind;
    sample.sourceRateHz = slot.sourceRateHz;
    sample.sourceBytes = slot.sourceBytes;
    sample.encodedBytes = slot.encoded.blocks.size();
    sample.pcmSamples = slot.encoded.pcmSamples;
    sample.looped = slot.encoded.looped;
    sample.sourceLoopSample = slot.loopStart < 0 ? 0 : static_cast<std::uint32_t>(slot.loopStart);
    sample.encodedRateHz = slot.encoded.rateHz;
    // The row's pitch facts are the ARTICULATION's, so the tuning fold applied above is what a reader sees
    // (the slot fields are the shared, pre-tune encoding facts).
    sample.unityKey = build.bank.articulations[static_cast<std::size_t>(artIndex)].unityKey;
    sample.fineTuneCents = build.bank.articulations[static_cast<std::size_t>(artIndex)].fineTuneCents;
    sample.snrDb = slot.encoded.snrDb;
    sample.label = use.label;
    // THE NATIVE MATERIAL (docs/200 §200.6): the same decoded VADPCM PCM, in articulation order, with the EXACT
    // native root key derived by equating the two engines' speeds (see N64NativeSample::rootKeyFull). This is what
    // lets the N64 target sound the source's own samples instead of the PSX re-encode - the gap named in §200.6.
    if (artIndex >= 0 && static_cast<std::size_t>(artIndex) < build.nativeSamples.size() &&
        build.nativeSamples[static_cast<std::size_t>(artIndex)].pcm.empty()) {
      N64NativeSample& native = build.nativeSamples[static_cast<std::size_t>(artIndex)];
      native.pcm = slot.pcm;
      native.sourceRateHz = slot.sourceRateHz;
      const play::AkaoArticulation& articulation = build.bank.articulations[static_cast<std::size_t>(artIndex)];
      const double encodedRate = slot.encoded.rateHz > 0 ? static_cast<double>(slot.encoded.rateHz) : 44100.0;
      native.rootKeyFull = (static_cast<double>(articulation.unityKey) -
                            static_cast<double>(articulation.fineTuneCents) / 100.0) +
                           12.0 * std::log2(encodedRate / 44100.0);
      native.rootKey = static_cast<int>(std::lround(native.rootKeyFull));
      native.looped = slot.encoded.looped && slot.loopStart >= 0 &&
                      static_cast<std::size_t>(slot.loopStart) + 1 < native.pcm.size();
      if (native.looped) {
        native.loopStartSamples = static_cast<std::uint32_t>(slot.loopStart);
        native.loopEndSamples = static_cast<std::uint32_t>(native.pcm.size());
      }
      if (static_cast<std::size_t>(artIndex) < articulationRows.size()) {
        const Sm64EnvelopeTimes& envTimes = articulationRows[static_cast<std::size_t>(artIndex)].envelope.nativeTimes;
        native.hasNativeEnvelope = true;
        native.attackSeconds = std::max(0.0, envTimes.attackSeconds);
        native.decaySeconds = std::max(0.0, envTimes.decaySeconds);
        native.sustainLevel = std::clamp(envTimes.sustainLevel01, 0.0, 1.0);
        native.releaseHolds = envTimes.releaseHolds || !std::isfinite(envTimes.releaseSeconds);
        native.releaseSeconds = native.releaseHolds ? 60.0 : std::max(0.0, envTimes.releaseSeconds);
      }
    }
    build.samples.push_back(std::move(sample));
    if (slot.encoded.looped) ++build.loopedSamples;
    if (slot.encoded.seamMeasured) {
      ++build.loopSeamRows;
      build.worstLoopSeamRatio = std::max(build.worstLoopSeamRatio, slot.encoded.seamStepRatio);
      build.worstInputSeamRatio = std::max(build.worstInputSeamRatio, slot.encoded.inputSeamStepRatio);
      build.worstNextFrameSeamRatio = std::max(build.worstNextFrameSeamRatio, slot.encoded.seamNextFrameStepRatio);
      if (slot.encoded.looped) {
        ++build.loopPointRows;
        const std::size_t shift = slot.encoded.loopStartSource > slot.encoded.sourceLoopStart
                                      ? slot.encoded.loopStartSource - slot.encoded.sourceLoopStart
                                      : slot.encoded.sourceLoopStart - slot.encoded.loopStartSource;
        build.worstLoopStartShift = std::max(build.worstLoopStartShift, shift);
        if (shift > 28u) ++build.loopPointShiftedRows;
      }
      build.worstRawSeamRatio = std::max(build.worstRawSeamRatio, slot.rawSeamStepRatio);
      if (slot.encoded.seamStepRatio > 3.0) ++build.loopSeamRowsAbove3x;
    }
    if (slot.encoded.loopFitted) {
      ++build.loopFitSamples;
      build.worstLoopSnapCents =
          std::max(build.worstLoopSnapCents, std::abs(slot.encoded.loopResidualCents));
    }
    if (slot.encoded.loopDropped) ++build.loopDroppedSamples;
  }
  // ---- 4. lay out the sample section + absolute SPU addresses ----------------------------------
  std::uint32_t offset = 0;
  std::map<int, std::pair<std::uint32_t, std::uint32_t>> slotLayout;
  for (const auto& [key, slot] : slots) {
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
  for (std::size_t a = 0; a < build.bank.articulations.size(); ++a) {
    const auto layout = slotLayout.find(articulationRows[a].slotIndex);
    if (layout == slotLayout.end()) continue;
    build.bank.articulations[a].spuStart = layout->second.first;
    build.bank.articulations[a].spuLoop = layout->second.second;
  }
  // THE NATIVE MATERIAL IS NOT FILLED HERE YET, AND THAT IS WHY (2026-11-14, the OoT bug-list round). The SM64
  // builder fills `nativeSamples`; this one does not, so every OoT/MM song has no native material, the N64 engine
  // refuses by name and the session uses the PlayStation model. Turning it on is NOT a copy: the plan declares
  // each row at the rate its PSX-ADPCM copy is stored at while the native material is the SOURCE-rate decode, so
  // the native path needs its own pitch declaration. A first attempt (root = unity - 12*log2(encoded/source),
  // the renderer re-declaring each row at the material's rate) was BUILT AND MEASURED and then held back: against
  // the PlayStation path's own render of the same songs the dominant frequency came out 257, -438, -438, -1391,
  // -1702, -464 and -1083 cents away, i.e. the derivation is wrong somewhere and shipping it would transpose the
  // whole OoT corpus. The native bank, the renderer hand-over and the audio comparison are in docs/200 §200.6;
  // what is missing is the Player's exact step law as the reference for the equality, not more plumbing.
  build.bank.programMap.assign(kMaxPrograms, -1);
  for (const auto& [program, art] : programToArticulation) {
    if (program >= 0 && static_cast<std::size_t>(program) < build.bank.programMap.size()) {
      build.bank.programMap[static_cast<std::size_t>(program)] = art;
    }
  }
  // ---- 5. counts + report ---------------------------------------------------------------------
  int sampleKinds[5] = {0, 0, 0, 0, 0};
  int saturated = 0;
  int held = 0;
  double worstEnvelopeRatio = 1.0;
  const char* worstEnvelopeSegment = "none";
  double worstWanted = 0.0;
  double worstChosen = 0.0;
  int silentSustain = 0;
  int faded = 0;
  int decayRows = 0;
  std::uint32_t sourceBytesTotal = 0;
  double worstSnr = 1e9;
  int worstFineTuneCents = 0;
  int worstLoopResidualCents = 0;
  for (const N64TranscodedSample& sample : build.samples) {
    if (sample.modelProgram < 0) continue;
    ++sampleKinds[std::clamp(sample.sourceKind, 0, 4)];
    sourceBytesTotal += sample.sourceBytes;
    worstSnr = std::min(worstSnr, sample.snrDb);
    worstFineTuneCents = std::max(worstFineTuneCents, std::abs(sample.fineTuneCents));
  }
  for (const ArtRow& row : articulationRows) {
    if (row.envelope.saturated) ++saturated;
    if (row.envelope.held) ++held;
    if (row.envelope.worstRatio > worstEnvelopeRatio) {
      worstEnvelopeRatio = row.envelope.worstRatio;
      worstEnvelopeSegment = row.envelope.worstSegment;
      worstWanted = row.envelope.worstWantedSeconds;
      worstChosen = row.envelope.worstChosenSeconds;
    }
    if (row.envelope.silentSustain && !row.envelope.faded) ++silentSustain;
    if (row.envelope.faded) ++faded;
    worstLoopResidualCents = std::max(worstLoopResidualCents, std::abs(row.loopResidualCents));
  }
  for (const auto& [index, count] : decayIndexRowCount) {
    (void)count;
    build.decayIndexesSeen.push_back(index);
    ++decayRows;
  }
  for (const auto& [key, slot] : slots) {
    (void)key;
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
  build.worstSnrCappedAt100 = !build.samples.empty() && worstSnr > 100.0;
  build.worstSnrDb = build.samples.empty() || build.worstSnrCappedAt100 ? 0.0 : worstSnr;
  build.worstLoopCents = std::max(worstFineTuneCents, worstLoopResidualCents);
  build.envelopeRows = static_cast<int>(articulationRows.size());
  build.envelopeSaturated = saturated;
  build.envelopeHeld = held;
  build.envelopeWorstRatio = worstEnvelopeRatio;
  build.envelopeWorstSegment = worstEnvelopeSegment;
  build.envelopeSilentSustain = silentSustain;
  build.envelopeFadeRamps = faded;
  build.envelopeWorstWantedSeconds = worstWanted;
  build.envelopeWorstChosenSeconds = worstChosen;
  build.decayIndexRows = decayRows;
  build.rows.clear();
  for (const ArtRow& row : articulationRows) {
    codec::akao::SourceInstrument instrument;
    instrument.row = row.program;
    instrument.program = row.program;
    instrument.label = "font program " + std::to_string(row.program);
    instrument.drumKit = row.drumIndex >= 0;
    instrument.directArt = row.program;
    build.rows.push_back(std::move(instrument));
  }

  std::vector<std::pair<double, int>> storedRateRows;
  for (const auto& [slotKey, slot] : slots) {
    (void)slotKey;
    if (!slot.ok || !slot.encoded.ok) continue;
    storedRateRows.emplace_back(slot.sourceRateHz, slot.encoded.rateHz);
  }
  const std::string songName = options.songLabel.empty() ? "this song" : ("'" + options.songLabel + "'");
  std::string fontList;
  for (std::size_t i = 0; i < set.sequenceFontList.size(); ++i) {
    if (i != 0) fontList += ",";
    fontList += std::to_string(set.sequenceFontList[i]);
  }
  build.diagnostics.push_back("bank model: zelda64 AudioTables/Audiobank/Audiotable (" +
                              std::to_string(set.soundfonts.size()) + " font row(s), " +
                              std::to_string(fontsUsed.size()) + " used by the song)");
  build.diagnostics.push_back("font list: sequence " + std::to_string(set.sequenceId) + " [" + fontList +
                              "] reverse operand law (docs/166 §7.4)");
  build.diagnostics.push_back("uses: " + std::to_string(build.usesResolved) + " of " +
                              std::to_string(uses.size()) + " resolved; kinds sample " +
                              std::to_string(sampleKinds[0]) + ", key-split " +
                              std::to_string(sampleKinds[2]) + ", drum " + std::to_string(sampleKinds[1]) +
                              ", font-SFX " + std::to_string(sampleKinds[3]) + ", synthetic-wave " +
                              std::to_string(sampleKinds[4]));
  build.diagnostics.push_back("samples: " + std::to_string(build.samplesTranscoded) +
                              " distinct payload(s), " + std::to_string(build.loopedSamples) + " looped; " +
                              std::to_string(build.sourceSampleBytes) + " source bytes -> " +
                              std::to_string(build.encodedSampleBytes) + " encoded bytes");
  // WHICH ROUTE EACH LOOPED ROW TOOK (2026-11-12): the two exact-grid solvers put the loop on the block grid
  // with an exact duration (the 32000 Hz route, counted exact at the source rate, or the general
  // R = 28*sourceRate/divisor law, whose rate change shows as a non-source storage rate). `snapped` is the
  // block-grid fallback and `dropped` is the one-shot last resort; both are reported separately by name.
  build.diagnostics.push_back(
      "loops: " + std::to_string(build.loopedSamples) + " looped use(s): " +
      std::to_string(build.exactGridSamples) + " exact at the source rate, " +
      std::to_string(build.loopExtendedSamples) +
      " placed by the general integer-block rate law (stored rate = 28*sourceRate/divisor, loop length exact "
      "to 0 cents), " + std::to_string(build.loopFitSamples) + " snapped, " +
      std::to_string(build.loopDroppedSamples) + " dropped");
  build.diagnostics.push_back(storedRateDistributionLine(storedRateRows, aramScale));
  if (build.loopFitSamples > 0) {
    build.diagnostics.push_back(
        "loop fallback: " + std::to_string(build.loopFitSamples) +
        " looped row(s) the exact 28-sample grid could not place were snapped to the block grid at their "
        "source rate (worst loop residual " + std::to_string(build.worstLoopSnapCents) +
        " cents, a loop-length metric, not folded into pitch; docs/167 §167.5.5)");
  }  if (build.loopSeamRows > 0) {
    // THE SEAM, MEASURED (docs/200 §200.5): what a listener hears at the wrap, against the body's own step.
    std::ostringstream seam;
    seam << std::fixed << std::setprecision(2);
    seam << "loop seam: worst " << build.worstLoopSeamRatio << "x the loop body's median adjacent step (raw decode " << build.worstRawSeamRatio << "x, source " << build.worstInputSeamRatio << "x, next frame " << build.worstNextFrameSeamRatio << "x) over "
         << build.loopSeamRows << " measured looped row(s), " << build.loopSeamRowsAbove3x
         << " above the 3x click law (the player carries the ADPCM history across the wrap while the source "
            "engine resets its predictor there; docs/200 §200.5)";
    build.diagnostics.push_back(seam.str());
    if (build.loopPointRows > 0) {
      std::ostringstream points;
      points << "loop points: worst " << build.worstLoopStartShift << " source sample(s) of start shift over "
             << build.loopPointRows << " looped row(s), " << build.loopPointShiftedRows
             << " moved by more than one 28-sample block (the hardware never moves a loop point: it reseeds the "
                "ADPCM state at the recorded address; docs/200 §200.4)";
      build.diagnostics.push_back(points.str());
    }
  }
  {
    std::map<std::string, int> loopDropReasons;
    for (const auto& [key, slot] : slots) {
      if (!slot.ok || !slot.encoded.ok || !slot.encoded.loopDropped) continue;
      ++loopDropReasons[slot.encoded.loopFallbackNote];
    }
    for (const auto& [reason, count] : loopDropReasons) {
      build.diagnostics.push_back("loop dropped: " + std::to_string(count) + " row(s): " + reason);
    }
  }
  build.diagnostics.push_back(
      "encoder: worst SNR " +
      n64SnrReportText(build.worstSnrDb, !build.samples.empty(), build.worstSnrCappedAt100) +
      "; worst tuning residual " + std::to_string(worstFineTuneCents) +
      " cents (folded into fineTuneCents); worst loop residual " +
      std::to_string(worstLoopResidualCents) + " cents (reported only, not folded into pitch)");
  {
    std::string line = "envelopes: " + std::to_string(build.envelopeRows) +
                       " row(s) converted by measured time (" + std::to_string(build.envelopeHeld) +
                       " hang-sustain, " + std::to_string(build.envelopeSaturated) + " saturated)";
    if (build.envelopeSaturated > 0) {
      line += build.envelopeWorstSegment == "release-hold"
                  ? "; worst segment release-hold (the script never releases)"
                  : "; worst segment " + build.envelopeWorstSegment + " " +
                        std::to_string(build.envelopeWorstRatio).substr(0, 5) + "x wanted (script " +
                        std::to_string(build.envelopeWorstWantedSeconds).substr(0, 6) + " s vs chosen " +
                        std::to_string(build.envelopeWorstChosenSeconds).substr(0, 6) + " s)";
    }
    if (build.envelopeFadeRamps > 0) {
      line += "; " + std::to_string(build.envelopeFadeRamps) +
              " long fade(s) the decay field cannot express mapped to decreasing-sustain ramps";
    }
    if (build.envelopeSilentSustain > 0) {
      line += "; " + std::to_string(build.envelopeSilentSustain) +
              " short-decay script(s) decay to silence: the decay field fits them, so the model holds the "
              "0x800 sustain floor (the PSX sustain nibble cannot express silence) until the note's release "
              "(a LONG decay to silence maps to a decreasing-sustain ramp instead, counted above)";
    }
    line += "; segment times use the 240 Hz envelope-delay unit derived in n64_bank.cpp";
    build.diagnostics.push_back(std::move(line));
  }
  // The decay-index gap, stated explicitly (docs/167 F13): the table is not in docs/166; this build uses
  // the decomp's own law and says so, per index, rather than inventing a curve.
  build.diagnostics.push_back(
      "release: " + std::to_string(build.decayIndexRows) + " distinct adsrDecayIndex row(s) "
      "[? docs/166 does not state the rate table; applied the decomp's own law (heap.c:25-56): "
      "t = level * scaleInv/60 s]");
  for (const int index : build.decayIndexesSeen) {
    build.diagnostics.push_back("decay-index " + std::to_string(index) + ": " +
                                std::to_string(decayIndexRowCount[index]) + " use row(s)");
  }
  // A record naming an envelope file offset the parsed font does not list is the documented degraded case:
  // the engine default envelope is used and the fact is NAMED here (docs/166 §7.2 makes 0 the default; any
  // other offset must have been parsed into FontSlotMap::envelopes, so this only fires on an inconsistent set).
  for (const auto& [key, count] : unmappedEnvelopeRows) {
    build.diagnostics.push_back(
        "envelope: " + std::to_string(count) + " use row(s) of font " + std::to_string(key.first) +
        " name EnvelopePoint file offset " + hex8(static_cast<std::uint32_t>(key.second)) +
        " that the parsed font does not list; the engine default envelope is used (docs/166 §7.2)");
  }
  build.diagnostics.push_back(
      "tuning: the source's absolute pitch unity is unit 39 (decomp data.c gPitchFrequencies[39]=1.0 x the "
      "32000 Hz resample rate); the model keeps the source's own key and each row's unity key folds its "
      "storage rate against the Player's 44100 Hz reference (docs/166 \u00a77.1, docs/167 \u00a7167.5.4)");
  build.diagnostics.push_back(aramReportLine(build, options, aramScale, policyExhausted, songName));
  for (const auto& [reason, count] : unresolvedReasons) {
    build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
  }
  result.error = Error{};
  return result;
}

// ===================================================================================================
// THE CONKER (B1 / ALBank) BUILDER — the third bank model (conker.h)
// ===================================================================================================
//
// The pipeline is the Zelda64 one (VADPCM decode -> the exact-grid loop solver -> PSX ADPCM -> one
// articulation per resolved sound), because the two sources are the same AL family: a sound selects a
// wave table by KEY and VELOCITY, the wave carries the predictor book and the loop, and the envelope is
// a per-sound record. Three facts are Conker's own and are named here rather than guessed:
//
//   * THE SOURCE RATE IS THE BANK'S `sampleRate` (22050 in the corpus). A Conker wave table has no rate
//     field of its own, so the bank header is the only statement of it (`conker.h`).
//   * THE PITCH UNITY IS THE SOUND'S `keyBase`, NOT the EAL machine's fixed unit 39: the game's player
//     computes `cents = (key - keyMap.keyBase) * 100 + keyMap.detune` (`n_csplayer.c`), so a note at
//     keyBase plays the sample at its own recorded rate. `encodeRow`'s `referenceKey` is exactly that
//     key, with the record's detune (signed cents) folded in.
//   * THE ENVELOPE IS ALREADY IN MICROSECONDS (attack/decay/release times plus two 0..127 volumes), so
//     its measured times come straight from the record: no script, no 240 Hz delay unit. A negative
//     decay time is the record's "hold" sentinel (the round note measured it as 0xFFFFFFFF) and becomes
//     "no decay, hold the attack level".
//
// PROGRAM SPACE. One articulation per distinct SOUND, because the sound is what carries the sample, the
// envelope and the pitch unity. A sound whose key map is a SINGLE key is a kit slot (the played key
// selects it and does not transpose it), so it takes a percussion program (`kPercussionProgramBase +
// key`) exactly as the Zelda64 builder does for a drum: the articulation's `drumUnityKey` carries the
// pitch the recorded key would have played. Everything else takes a melodic program 0..63. A song that
// needs more than 64 melodic rows is refused by name - the model's 0xA1 operand is one byte.

namespace {

// THE MODEL'S NAME IN ITS OWN REPORTS. The record graph is the AL family's; Conker's build and the SDK's own
// bank file (GoldenEye 007, `ConkerBankPointers::PlainOffsets`) are two encodings of it, so the builder is one
// and the name is the caller's to state. Empty keeps the Conker wording every earlier report line carries.
std::string bankModelLabel(const N64BankOptions& options) {
  return options.bankModelName.empty() ? std::string("conker") : options.bankModelName;
}

// One resolved Conker sound, decoded once per sound index (a song sounds many keys through one sound).
struct ConkerSlot {
  bool ok = false;
  std::string error;
  std::vector<std::int16_t> pcm;
  std::int64_t loopStart = -1;
  double sourceRateHz = 22050.0;
  double referenceKey = 60.0;
  std::uint32_t sourceBytes = 0;
  bool loopClamped = false;  // the record's loop end ran past the payload's whole frames (sound 928)
  EncodedRow encoded;
  bool fromCache = false;    // `encoded` is already the scale-1.0 encode (the cache key includes the options)
};

[[nodiscard]] ConkerSlot buildConkerSlot(const ConkerBank& bank, std::span<const std::uint8_t> samples,
                                         int soundIndex, const N64BankOptions& options) {
  ConkerSlot slot;
  if (soundIndex < 0 || static_cast<std::size_t>(soundIndex) >= bank.sounds.size()) {
    slot.error = "sound index " + std::to_string(soundIndex) + " is outside the parsed bank";
    return slot;
  }
  const ConkerSound& sound = bank.sounds[static_cast<std::size_t>(soundIndex)];
  slot.sourceRateHz = bank.sampleRate > 0 ? static_cast<double>(bank.sampleRate) : 22050.0;
  if (sound.keyMap >= 0 && static_cast<std::size_t>(sound.keyMap) < bank.keyMaps.size()) {
    const ConkerKeyMap& keyMap = bank.keyMaps[static_cast<std::size_t>(sound.keyMap)];
    // THE UNITY KEY IS `keyBase - detune/100`, NOT keyBase + detune/100. The engine's pitch is
    // `2^(((key - keyBase)*100 + detune)/1200)` (n_csplayer.c), and the model's is `2^((key - unityKey)/12)`;
    // equating them gives `unityKey = keyBase - detune/100`. The sign matters: sound 0 of the SFX list carries
    // detune 40, so the other sign would play every such sound 80 cents out.
    slot.referenceKey = static_cast<double>(keyMap.keyBase) - static_cast<double>(keyMap.detune) / 100.0;
  }
  if (sound.wave < 0 || static_cast<std::size_t>(sound.wave) >= bank.waves.size()) {
    slot.error = "sound " + std::to_string(soundIndex) + " names no readable wave table";
    return slot;
  }
  const ConkerWaveTable& wave = bank.waves[static_cast<std::size_t>(sound.wave)];
  if (wave.sampleBytes <= 0 || static_cast<std::uint64_t>(wave.sampleOffset) +
                                       static_cast<std::uint64_t>(wave.sampleBytes) >
                                   samples.size()) {
    slot.error = "sound " + std::to_string(soundIndex) + ": wave span leaves the sample blob";
    return slot;
  }
  // WHERE THE SAMPLE'S BYTES ACTUALLY START: the SDK's own bank file states a wave's data 7 bytes before its
  // frame stream (`ConkerWaveTable::payloadOffset` carries the measurement); Conker's Rare-encoded file does not.
  const std::int32_t payloadBytes = wave.payloadBytes > 0 ? wave.payloadBytes : wave.sampleBytes;
  const std::size_t payloadOffset = wave.payloadBytes > 0 ? wave.payloadOffset
                                                          : static_cast<std::size_t>(wave.sampleOffset);
  if (payloadBytes <= 0 || payloadOffset + static_cast<std::uint64_t>(payloadBytes) > samples.size()) {
    slot.error = "sound " + std::to_string(soundIndex) + ": the sample's payload leaves the sample blob";
    return slot;
  }
  // A RAW16 WAVE (`AL_RAW16_WAVE`, type 1) IS ALREADY PCM: big-endian signed 16-bit samples, no book, and
  // `len` counts bytes (`alLoadPull` clips at `len`). GoldenEye 007 ships two (instruments 2 and 51).
  if (wave.type == 1) {
    if ((payloadBytes & 1) != 0) {
      slot.error = "sound " + std::to_string(soundIndex) + ": a raw16 wave has an odd byte length";
      return slot;
    }
    const std::size_t count = static_cast<std::size_t>(payloadBytes) / 2u;
    if (count > options.maxSampleBytes / 2u) {
      slot.error = "sound " + std::to_string(soundIndex) + ": the raw16 sample exceeds maxSampleBytes";
      return slot;
    }
    slot.pcm.resize(count);
    const std::uint8_t* raw = samples.data() + payloadOffset;
    for (std::size_t i = 0; i < count; ++i) {
      slot.pcm[i] = static_cast<std::int16_t>(static_cast<std::uint16_t>((static_cast<std::uint16_t>(raw[2 * i]) << 8) |
                                                                         static_cast<std::uint16_t>(raw[2 * i + 1])));
    }
    // The loop record means the same here as below (sample indices, the file's infinite count).
    if (wave.hasLoop && wave.loop.start < wave.loop.end && wave.loop.end <= count) {
      slot.pcm.resize(static_cast<std::size_t>(wave.loop.end));
      slot.loopStart = static_cast<std::int64_t>(wave.loop.start);
    }
    slot.sourceBytes = static_cast<std::uint32_t>(wave.sampleBytes);
    slot.ok = !slot.pcm.empty();
    if (!slot.ok) slot.error = "sound " + std::to_string(soundIndex) + ": the raw16 sample is empty";
    return slot;
  }
  if (!wave.hasBook) {
    slot.error = "sound " + std::to_string(soundIndex) + ": the wave has no predictor book";
    return slot;
  }
  VadpcmBook book;
  book.order = wave.book.order;
  book.predictors = wave.book.npredictors;
  book.coefficients = wave.book.coefficients;
  if (!book.valid()) {
    slot.error = "sound " + std::to_string(soundIndex) + ": the book is malformed (order " +
                 std::to_string(book.order) + ", " + std::to_string(book.predictors) + " predictor(s))";
    return slot;
  }
  const std::size_t frameBytes = static_cast<std::size_t>(wave.vadpcmFrames) * 9u;
  const auto payload = samples.subspan(payloadOffset, std::min<std::size_t>(frameBytes,
                                                                           static_cast<std::size_t>(payloadBytes)));
  const std::uint32_t decodedSamples = wave.vadpcmSamples;
  // THE LOOP, clamped to the payload's whole frames. Every loop in the corpus carries
  // `count = 0xFFFFFFFF` (infinite); one record (sound 928) names an end past its own payload, which is
  // the format's one measured anomaly - clamped here and counted, never repaired in the parse.
  VadpcmLoop loop;
  bool looped = false;
  if (wave.hasLoop) {
    loop.start = wave.loop.start;
    loop.end = std::min(wave.loop.end, decodedSamples);
    loop.count = -1;  // infinite: the file's 0xFFFFFFFF
    loop.state = wave.loop.state;
    loop.hasState = true;
    looped = loop.count != 0 && loop.start < loop.end && loop.end <= decodedSamples;
    if (loop.start >= loop.end) looped = false;
    if (looped && wave.loop.end > decodedSamples) slot.loopClamped = true;
  }
  VadpcmDecodeOptions decodeOptions;
  // THE LOOP-STATE LAW FOLLOWS THE FILE FORM. Conker's bank stores a state that IS this decoder's history, so it
  // seeds. The SDK's own bank file (the 7-byte-prefix form, `ConkerWaveTable::plainOffsets`) does not: measured
  // 2026-11-28 on GoldenEye 007's 63 active loops, its stored state matched our decode at the loop start, at the
  // loop end and at the payload's last frame NOWHERE, before or after removing a least-squares gain (median
  // residual +2..+5 dB, gain ~0). Seeding then injects a foreign predictor history INSIDE the loop region - a
  // click on every pass - and the loop it is meant to protect is already seamless without it (its seam is within
  // a few times the sample's own median step). The caller's `useLoopStates` can still turn seeding off for any
  // form; it cannot turn it back on for this one.
  decodeOptions.useLoopState = options.useLoopStates && wave.seedLoopState;
  decodeOptions.maxSamples = std::max<std::uint32_t>(options.maxSampleBytes / 2u, 1024u);
  // THE SDK'S OWN BANK FILE: a handful of frames name a predictor page past its book (measured < 1% of frames in
  // GoldenEye 007's two files). The hardware indexes the book without a bounds check, so those frames are clamped
  // into the last predictor (`conker.h`'s `payloadOffset` note) rather than costing the song its whole bank.
  decodeOptions.clampPredictorPage = wave.clampPredictor;
  const Result<VadpcmPcm> decoded = decodeVadpcm(payload, book, looped ? &loop : nullptr, decodeOptions);
  if (!decoded.ok()) {
    slot.error = "sound " + std::to_string(soundIndex) + " could not be decoded: " +
                 codeNameText(decoded.error.code) + ": " + decoded.error.detail;
    return slot;
  }
  slot.pcm = decoded->pcm;
  if (slot.pcm.empty()) {
    slot.error = "sound " + std::to_string(soundIndex) + ": the decoded sample is empty";
    return slot;
  }
  if (looped) {
    const std::size_t end = static_cast<std::size_t>(loop.end);
    if (end < slot.pcm.size()) slot.pcm.resize(end);
    slot.loopStart = static_cast<std::int64_t>(loop.start);
  }
  if (slot.pcm.size() > options.maxSampleBytes / 2u) {
    slot.pcm.clear();
    slot.error = "sound " + std::to_string(soundIndex) + ": the decoded sample exceeds maxSampleBytes";
    return slot;
  }
  slot.sourceBytes = static_cast<std::uint32_t>(wave.sampleBytes);
  slot.ok = true;
  return slot;
}

}  // namespace

namespace {

using ConkerSlotCacheKey = std::pair<std::uint64_t, std::uint64_t>;

[[nodiscard]] std::uint64_t conkerMix(std::uint64_t hash, std::uint64_t value) {
  hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
  return hash;
}

[[nodiscard]] std::uint64_t conkerHashBytes(std::span<const std::uint8_t> bytes, std::uint64_t hash) {
  for (const std::uint8_t value : bytes) {
    hash ^= value;
    hash *= 1099511628211ull;
  }
  return hash;
}

[[nodiscard]] std::optional<ConkerSlotCacheKey> conkerSlotCacheKey(
    const ConkerBank& bank, const N64BankOptions& options, std::span<const std::uint8_t> samples,
    int soundIndex, std::uint64_t sampleHash) {
  if (soundIndex < 0 || static_cast<std::size_t>(soundIndex) >= bank.sounds.size()) return std::nullopt;
  const ConkerSound& sound = bank.sounds[static_cast<std::size_t>(soundIndex)];
  if (sound.wave < 0 || static_cast<std::size_t>(sound.wave) >= bank.waves.size()) return std::nullopt;
  const ConkerWaveTable& wave = bank.waves[static_cast<std::size_t>(sound.wave)];
  std::uint64_t meta = 0xC0FFEE123456789ull;
  const auto mix = [&meta](std::uint64_t value) { meta = conkerMix(meta, value); };
  mix(static_cast<std::uint64_t>(bank.revision));
  mix(static_cast<std::uint64_t>(bank.sampleRate));
  mix(static_cast<std::uint64_t>(soundIndex));
  mix(static_cast<std::uint64_t>(sound.instrument));
  mix(static_cast<std::uint64_t>(sound.soundInInstrument));
  mix(static_cast<std::uint64_t>(sound.tag));
  mix(static_cast<std::uint64_t>(sound.envelope));
  mix(static_cast<std::uint64_t>(sound.keyMap));
  mix(static_cast<std::uint64_t>(sound.wave));
  mix(static_cast<std::uint64_t>(sound.samplePan));
  mix(static_cast<std::uint64_t>(sound.sampleVolume));
  mix(static_cast<std::uint64_t>(sound.flags));
  mix(static_cast<std::uint64_t>(sound.soundOffset));
  const ConkerKeyMap* keyMap =
      sound.keyMap >= 0 && static_cast<std::size_t>(sound.keyMap) < bank.keyMaps.size()
          ? &bank.keyMaps[static_cast<std::size_t>(sound.keyMap)]
          : nullptr;
  if (keyMap != nullptr) {
    mix(static_cast<std::uint64_t>(keyMap->velocityMin));
    mix(static_cast<std::uint64_t>(keyMap->velocityMax));
    mix(static_cast<std::uint64_t>(keyMap->keyMin));
    mix(static_cast<std::uint64_t>(keyMap->keyMax));
    mix(static_cast<std::uint64_t>(keyMap->keyBase));
    mix(static_cast<std::uint64_t>(keyMap->detune));
  }
  mix(wave.sampleOffset);
  mix(static_cast<std::uint64_t>(wave.sampleBytes));
  mix(static_cast<std::uint64_t>(wave.type));
  mix(static_cast<std::uint64_t>(wave.flags));
  mix(static_cast<std::uint64_t>(wave.useFlag));
  mix(static_cast<std::uint64_t>(wave.field14));
  mix(static_cast<std::uint64_t>(wave.hasLoop ? 1 : 0));
  mix(static_cast<std::uint64_t>(wave.loop.start));
  mix(static_cast<std::uint64_t>(wave.loop.end));
  mix(static_cast<std::uint64_t>(wave.loop.count));
  for (const std::int16_t value : wave.loop.state) {
    mix(static_cast<std::uint64_t>(static_cast<std::uint16_t>(value)));
  }
  mix(static_cast<std::uint64_t>(wave.hasBook ? 1 : 0));
  mix(static_cast<std::uint64_t>(wave.book.order));
  mix(static_cast<std::uint64_t>(wave.book.npredictors));
  for (const std::int16_t value : wave.book.coefficients) {
    mix(static_cast<std::uint64_t>(static_cast<std::uint16_t>(value)));
  }
  mix(static_cast<std::uint64_t>(wave.payloadOffset));
  mix(static_cast<std::uint64_t>(wave.payloadBytes));
  mix(static_cast<std::uint64_t>(wave.plainOffsets ? 1 : 0));
  mix(static_cast<std::uint64_t>(wave.seedLoopState ? 1 : 0));
  mix(static_cast<std::uint64_t>(wave.clampPredictor ? 1 : 0));
  mix(static_cast<std::uint64_t>(wave.vadpcmFrames));
  mix(static_cast<std::uint64_t>(wave.vadpcmSamples));
  mix(static_cast<std::uint64_t>(options.resampleTo44100 ? 1 : 0));
  mix(static_cast<std::uint64_t>(options.useLoopStates ? 1 : 0));
  mix(static_cast<std::uint64_t>(options.maxSampleBytes));
  mix(static_cast<std::uint64_t>(options.maxLoopCopies));
  mix(static_cast<std::uint64_t>(options.aramBudget));
  mix(static_cast<std::uint64_t>(options.fitAram ? 1 : 0));
  // The same sample bytes at a different offset are different records; the pair's first half hashes
  // the whole blob so two sources cannot share a cached row by a coincidental index.
  (void)sampleHash;
  (void)samples;
  return ConkerSlotCacheKey{sampleHash, meta};
}

[[nodiscard]] std::size_t conkerSlotBytes(const ConkerSlot& slot) {
  return slot.pcm.size() * sizeof(std::int16_t) + slot.encoded.blocks.size();
}

constexpr std::size_t kConkerSampleCacheCapBytes = 256ull * 1024ull * 1024ull;

}  // namespace

struct ConkerSampleCache::Impl {
  mutable std::mutex mutex;
  std::map<ConkerSlotCacheKey, ConkerSlot> slots;
  std::size_t bytes = 0;
  std::uint64_t hits = 0;
  std::uint64_t misses = 0;
};

struct ConkerSampleCacheAccess {
  static ConkerSampleCache::Impl& get(ConkerSampleCache& cache) { return *cache.impl_; }
};

ConkerSampleCache::ConkerSampleCache() : impl_(std::make_unique<Impl>()) {}
ConkerSampleCache::~ConkerSampleCache() = default;

std::size_t ConkerSampleCache::entryCount() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->slots.size();
}

std::uint64_t ConkerSampleCache::hitCount() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->hits;
}

std::uint64_t ConkerSampleCache::missCount() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->misses;
}

std::size_t ConkerSampleCache::cachedBytes() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->bytes;
}

namespace {

[[nodiscard]] bool conkerCacheLookup(ConkerSampleCache* cache, const ConkerSlotCacheKey& key,
                                     ConkerSlot* out) {
  if (cache == nullptr) return false;
  auto& impl = ConkerSampleCacheAccess::get(*cache);
  std::lock_guard<std::mutex> lock(impl.mutex);
  const auto found = impl.slots.find(key);
  if (found == impl.slots.end()) {
    ++impl.misses;
    return false;
  }
  ++impl.hits;
  *out = found->second;
  out->fromCache = true;
  return true;
}

void conkerCacheStore(ConkerSampleCache* cache, const ConkerSlotCacheKey& key, const ConkerSlot& slot) {
  if (cache == nullptr || !slot.ok || !slot.encoded.ok) return;
  auto& impl = ConkerSampleCacheAccess::get(*cache);
  std::lock_guard<std::mutex> lock(impl.mutex);
  const auto existing = impl.slots.find(key);
  if (existing != impl.slots.end()) {
    impl.bytes -= conkerSlotBytes(existing->second);
    impl.slots.erase(existing);
  }
  const std::size_t add = conkerSlotBytes(slot);
  if (impl.bytes + add > kConkerSampleCacheCapBytes) {
    impl.slots.clear();
    impl.bytes = 0;
  }
  ConkerSlot stored = slot;
  stored.fromCache = false;
  impl.slots.emplace(key, std::move(stored));
  impl.bytes += add;
}

}  // namespace

Result<N64BankBuild> buildConkerBank(const ConkerBank& bank, std::span<const std::uint8_t> samples,
                                     std::span<const ConkerUse> uses,
                                     const N64BankOptions& options) {
  Result<N64BankBuild> result;
  N64BankBuild& build = result.value;
  const auto fail = [&result](std::string message) {
    result.error = Error{Code::UnsupportedValue, std::move(message), 0};
    return result;
  };
  if (options.maxArticulations <= 0) {
    return fail("N64BankOptions::maxArticulations is zero: no articulation could be built");
  }
  build.bank.spuDest = options.spuBase;
  build.bank.programMapIsPerSong = true;
  build.bank.id = 0;
  if (uses.empty()) {
    build.diagnostics.push_back("no (instrument, key, velocity) uses were requested; the bank is empty");
    build.fitsAram = true;
    return result;
  }
  // ---- 1. resolve every use to a sound and decode each distinct sound once -----------------------
  std::vector<int> useSound(uses.size(), -1);
  std::map<int, ConkerSlot> slots;
  std::map<std::string, int> unresolvedReasons;
  const bool useCache = options.conkerSampleCache != nullptr;
  const std::uint64_t sampleHash =
      useCache ? conkerHashBytes(samples, 1469598103934665603ull) : 0;
  int cacheHits = 0;
  int cacheMisses = 0;
  int usesResolved = 0;
  for (std::size_t i = 0; i < uses.size(); ++i) {
    const ConkerUse& use = uses[i];
    int sound = use.sound;
    if (sound < 0) sound = conkerLookupSound(bank, use.instrument, use.key, use.velocity);
    if (sound < 0) {
      ++build.usesUnresolved;
      ++unresolvedReasons["instrument " + std::to_string(use.instrument) + " key " +
                           std::to_string(use.key) + " (velocity " + std::to_string(use.velocity) +
                           ") matches no sound in the bank"];
      continue;
    }
    useSound[i] = sound;
    if (slots.find(sound) == slots.end()) {
      ConkerSlot slot;
      const auto key = conkerSlotCacheKey(bank, options, samples, sound, sampleHash);
      if (key.has_value() && conkerCacheLookup(options.conkerSampleCache.get(), *key, &slot)) {
        ++cacheHits;
      } else {
        if (key.has_value()) ++cacheMisses;
        slot = buildConkerSlot(bank, samples, sound, options);
      }
      slots.emplace(sound, std::move(slot));
    }
    const ConkerSlot& slot = slots.find(sound)->second;
    if (!slot.ok) {
      ++build.usesUnresolved;
      ++unresolvedReasons[slot.error];
      useSound[i] = -1;
      continue;
    }
    ++usesResolved;
  }
  build.usesResolved = usesResolved;
  if (usesResolved == 0) {
    // A FAILED BUILD MUST NAME WHY (the diagnostics used to be discarded with the local build value, so a caller
    // saw only "no use resolved" and could not tell a malformed book from a key map that matched nothing).
    std::string reason;
    for (const auto& [text, count] : unresolvedReasons) {
      if (!reason.empty()) reason += "; ";
      reason += text + " (" + std::to_string(count) + " use(s))";
    }
    return fail("buildConkerBank: no use resolved, so the song would sound nothing" +
                (reason.empty() ? std::string() : ": " + reason));
  }
  // ---- 2. encode + the ARAM ladder (the shared law) ----------------------------------------------
  const auto encodeAll = [&](double scale) {
    std::size_t total = 0;
    for (auto& entry : slots) {
      ConkerSlot& slot = entry.second;
      if (!slot.ok) continue;
      if (slot.fromCache && std::fabs(scale - 1.0) < 1e-9) {
        total += slot.encoded.blocks.size();
        continue;
      }
      const double target = options.resampleTo44100 ? 44100.0 : slot.sourceRateHz * scale;
      slot.encoded = encodeRow(slot.pcm, slot.loopStart, slot.sourceRateHz, target, slot.referenceKey,
                               options);
      if (slot.encoded.ok) total += slot.encoded.blocks.size();
    }
    return total;
  };
  const bool aramLimited = aramWindowIsLimited(options);
  const std::uint64_t usableAram = usableAramBytes(options);
  std::size_t encodedTotal = encodeAll(1.0);
  if (useCache) {
    for (const auto& entry : slots) {
      const auto key = conkerSlotCacheKey(bank, options, samples, entry.first, sampleHash);
      if (key.has_value()) conkerCacheStore(options.conkerSampleCache.get(), *key, entry.second);
    }
    build.diagnostics.push_back("sample cache: " + std::to_string(cacheHits) + " hit(s), " +
                                std::to_string(cacheMisses) + " miss(es)");
  }
  bool fitted = !aramLimited || encodedTotal <= usableAram;
  bool policyExhausted = false;
  double aramScale = 1.0;
  if (aramLimited && !fitted && options.fitAram) {
    for (const double scale : kAramDownshifts) {
      if (std::fabs(scale - 1.0) < 1e-9) continue;
      aramScale = scale;
      encodedTotal = encodeAll(scale);
      if (encodedTotal <= usableAram) {
        fitted = true;
        break;
      }
    }
    policyExhausted = !fitted;
  }
  build.fitsAram = fitted;
  for (std::size_t i = 0; i < uses.size(); ++i) {
    if (useSound[i] < 0) continue;
    const ConkerSlot& slot = slots.find(useSound[i])->second;
    if (slot.encoded.ok) continue;
    ++build.usesUnresolved;
    --build.usesResolved;
    ++unresolvedReasons[slot.encoded.error];
    useSound[i] = -1;
  }
  // ---- 3. bake one articulation per (sound, kit key) --------------------------------------------
  struct ArtKey {
    int sound = -1;
    int drumKey = -1;
    [[nodiscard]] bool operator<(const ArtKey& other) const noexcept {
      return std::tie(sound, drumKey) < std::tie(other.sound, other.drumKey);
    }
  };
  struct ArtRow {
    int slotIndex = 0;
    int program = 0;
    int drumKey = -1;
    int sourceInstrument = -1;
    int keyLow = 0;
    int keyHigh = 127;
    int pan = 64;
    int rawPan = -1;
    bool kitSlot = false;
    EnvelopeChoice envelope;
  };
  std::map<int, int> slotIndex;
  int nextSlot = 0;
  for (const auto& entry : slots) slotIndex.emplace(entry.first, nextSlot++);
  std::map<ArtKey, int> articulationByKey;
  std::map<int, int> programToArticulation;
  std::map<int, int> articulationToProgram;
  std::vector<ArtRow> articulationRows;
  std::map<int, EnvelopeChoice> envelopeCache;  // sound -> choice
  int nextMelodicProgram = 0;
  build.modelProgram.assign(uses.size(), -1);
  build.nativeSamples.assign(0, N64NativeSample{});
  for (std::size_t i = 0; i < uses.size(); ++i) {
    if (useSound[i] < 0) {
      build.samples.emplace_back();
      continue;
    }
    const int soundIndex = useSound[i];
    const ConkerSound& sound = bank.sounds[static_cast<std::size_t>(soundIndex)];
    const ConkerSlot& slot = slots.find(soundIndex)->second;
    const ConkerKeyMap* keyMap = sound.keyMap >= 0 &&
                                         static_cast<std::size_t>(sound.keyMap) < bank.keyMaps.size()
                                     ? &bank.keyMaps[static_cast<std::size_t>(sound.keyMap)]
                                     : nullptr;
    // A single-key map is a kit slot: its key selects the sound and does not transpose it.
    const bool kitSlot = keyMap != nullptr && keyMap->keyMin == keyMap->keyMax;
    const int kitKey = kitSlot ? keyMap->keyMin : -1;
    auto cached = envelopeCache.find(soundIndex);
    EnvelopeChoice choice;
    if (cached != envelopeCache.end()) {
      choice = cached->second;
    } else {
      Sm64EnvelopeTimes times;
      const ConkerEnvelope* envelope =
          sound.envelope >= 0 && static_cast<std::size_t>(sound.envelope) < bank.envelopes.size()
              ? &bank.envelopes[static_cast<std::size_t>(sound.envelope)]
              : nullptr;
      if (envelope != nullptr) {
        times.attackSeconds = std::max(0.0, static_cast<double>(envelope->attackTime) / 1e6);
        if (envelope->decayTime > 0) {
          times.decaySeconds = static_cast<double>(envelope->decayTime) / 1e6;
          times.sustainLevel01 = std::clamp(static_cast<double>(envelope->decayVolume) / 127.0, 0.0, 1.0);
        } else {
          // decay < 0 is the "hold" sentinel: no decay, the attack level is the sustain.
          times.decaySeconds = 0.0;
          times.sustainLevel01 = std::clamp(static_cast<double>(envelope->attackVolume) / 127.0, 0.0, 1.0);
        }
        if (envelope->releaseTime > 0) {
          times.releaseSeconds = static_cast<double>(envelope->releaseTime) / 1e6;
        } else {
          times.releaseHolds = true;
          times.releaseSeconds = std::numeric_limits<double>::infinity();
        }
      } else {
        times.sustainLevel01 = 1.0;
      }
      choice = choosePsxEnvelope(times);
      envelopeCache.emplace(soundIndex, choice);
    }
    const ArtKey artKey{soundIndex, kitKey};
    auto artIt = articulationByKey.find(artKey);
    constexpr std::size_t kConkerMaxPrograms = 256;
    if (artIt == articulationByKey.end()) {
      if (build.bank.articulations.size() >=
          static_cast<std::size_t>(std::min<int>(options.maxArticulations, static_cast<int>(kConkerMaxPrograms)))) {
        return fail("this song resolves to more than " + std::to_string(options.maxArticulations) +
                    " articulations; the model's 0xA1 program operand is one byte");
      }
      // A kit slot takes the percussion program its key names WHEN the key fits the 64..127 band and that
      // number is still free; otherwise (a key above 63, or another instrument's kit already owns the
      // number) it takes a melodic program. Either way the played key still drives the pitch, because the
      // row's unity key is the sound's keyBase - the program number only tells a consumer "this is a drum".
      int program = 0;
      bool percussion = false;
      const int kitProgram = static_cast<int>(play::AkaoBank::kPercussionProgramBase) + kitKey;
      if (kitKey >= 0 && kitKey < static_cast<int>(kMelodicProgramLimit) &&
          programToArticulation.count(kitProgram) == 0) {
        program = kitProgram;
        percussion = true;
      } else {
        if (nextMelodicProgram == static_cast<int>(kMelodicProgramLimit)) {
          nextMelodicProgram = static_cast<int>(play::AkaoBank::kPercussionProgramBase) +
                               static_cast<int>(kMelodicProgramLimit);  // 128: skip 64..127 percussion band
        }
        if (nextMelodicProgram >= static_cast<int>(kConkerMaxPrograms)) {
          return fail("this song resolves to more than " + std::to_string(kConkerMaxPrograms) +
                      " program rows; " + std::to_string(build.bank.articulations.size()) + " rows so far");
        }
        program = nextMelodicProgram++;
      }
      if (programToArticulation.count(program) != 0) {
        return fail("two different rows claim program " + std::to_string(program));
      }
      const int artIndex = static_cast<int>(build.bank.articulations.size());
      play::AkaoArticulation art;
      art.adsrFields = choice.fields;
      art.adsr = play::adsrFromFields(choice.fields.data());
      art.unityKey = slot.encoded.unityKey;
      art.fineTuneCents = slot.encoded.fineTuneCents;
      art.storedRateHz = static_cast<std::uint32_t>(std::max<long long>(
          1, static_cast<long long>(std::llround(static_cast<double>(slot.encoded.rateHz)))));
      // THE SOUND'S OWN LEVEL: the engine multiplies the voice by `sampleVolume` (0..127, 127 = unity);
      // the articulation's `sourceVolume` is that same unity-127 field.
      art.sourceVolume = static_cast<std::uint8_t>(std::clamp(sound.sampleVolume, 0, 127));
      if (percussion) {
        art.drumUnityKey = art.unityKey;
        art.percussionIndex = static_cast<std::int16_t>(kitKey);
        art.percussionPan = static_cast<std::int16_t>(std::clamp(sound.samplePan, 0, 127));
      }
      // THE INSTRUMENT'S OWN VIBRATO OSCILLATOR (docs/246 §246.2): the Rare compact players copy the
      // instrument's vibType/vibRate/vibDepth/vibDelay into the channel state at a program change and start
      // the oscillator at every note-on when vibDelay > 0. Type 0x80 is the only vibrato type the decomp's
      // osc_init/osc_update implements; period = 259-vibRate audio frames at 60 Hz; depth =
      // 1.0309929847717^vibDepth cents peak; delay = vibDelay<<14 microseconds. The census found no shared
      // sound used by two instruments with different vibrato settings, so the per-(sound,key) articulation
      // is a safe owner; a shared sound with the same settings is of course identical.
      {
        const int sourceInstrument = uses[i].instrument;
        if (sourceInstrument >= 0 &&
            static_cast<std::size_t>(sourceInstrument) < bank.instruments.size()) {
          const ConkerInstrument& sourceInst =
              bank.instruments[static_cast<std::size_t>(sourceInstrument)];
          const int period = 259 - sourceInst.vibrato[1];
          if (sourceInst.present && sourceInst.vibrato[0] == 0x80 && sourceInst.vibrato[3] > 0 && period > 0) {
            art.instrumentVibratoRateHz = 60.0 / static_cast<double>(period);
            art.instrumentVibratoDepthCents =
                2.0 * std::pow(1.0309929847717, static_cast<double>(sourceInst.vibrato[2]));
            art.instrumentVibratoDelaySeconds = static_cast<double>(sourceInst.vibrato[3]) * 0.016384;
          }
        }
      }
      build.bank.articulations.push_back(art);
      // THE ROW'S OWN NAME, for the Tracks and Instruments panes: the source names nothing, so the honest
      // label is the bank record the row transcodes - which instrument and which key selected it - never a
      // game name the file does not carry.
      build.bank.articulationNames.push_back(
          "Instrument " + std::to_string(uses[i].instrument) + (kitKey >= 0 ? " kit key " : " key ") +
          std::to_string(kitKey >= 0 ? kitKey : uses[i].key));
      build.nativeSamples.resize(build.bank.articulations.size());
      artIt = articulationByKey.emplace(artKey, artIndex).first;
      programToArticulation[program] = artIndex;
      articulationToProgram[artIndex] = program;
      ArtRow row;
      row.slotIndex = slotIndex.find(soundIndex)->second;
      row.program = program;
      row.drumKey = kitKey;
      row.sourceInstrument = uses[i].instrument;
      row.keyLow = keyMap != nullptr ? std::clamp(keyMap->keyMin, 0, 127) : 0;
      row.keyHigh = keyMap != nullptr ? std::clamp(keyMap->keyMax, 0, 127) : 127;
      row.pan = std::clamp(sound.samplePan, 0, 127);
      row.rawPan = sound.samplePan;
      row.kitSlot = kitSlot;
      row.envelope = choice;
      articulationRows.push_back(row);
    }
    const int artIndex = artIt->second;
    build.modelProgram[i] = articulationToProgram[artIndex];
    N64TranscodedSample row;
    row.soundfont = 0;
    row.program = uses[i].instrument;
    row.key = uses[i].key;
    row.keyLow = keyMap != nullptr ? keyMap->keyMin : 0;
    row.keyHigh = keyMap != nullptr ? keyMap->keyMax : 127;
    row.modelProgram = artIndex;
    row.sourceCodec = 0;
    row.sourceKind = kitKey >= 0 ? 1 : (row.keyLow != 0 || row.keyHigh != 127 ? 2 : 0);
    row.sourceRateHz = slot.sourceRateHz;
    row.sourceBytes = slot.sourceBytes;
    row.encodedBytes = slot.encoded.blocks.size();
    row.pcmSamples = slot.encoded.pcmSamples;
    row.looped = slot.encoded.looped;
    row.sourceLoopSample =
        slot.loopStart < 0 ? 0 : static_cast<std::uint32_t>(slot.loopStart);
    row.encodedRateHz = slot.encoded.rateHz;
    row.unityKey = build.bank.articulations[static_cast<std::size_t>(artIndex)].unityKey;
    row.fineTuneCents = build.bank.articulations[static_cast<std::size_t>(artIndex)].fineTuneCents;
    row.snrDb = slot.encoded.snrDb;
    row.label = "instrument " + std::to_string(uses[i].instrument) + " key " +
                std::to_string(uses[i].key) + " (sound " + std::to_string(soundIndex) + ")";
    build.samples.push_back(row);
    // THE NATIVE MATERIAL: the source-rate VADPCM decode, declared at the key where it plays at its own
    // rate (the PSX row's own pitch declaration, equated to the native speed; docs/200 section 200.6).
    if (static_cast<std::size_t>(artIndex) < build.nativeSamples.size() &&
        build.nativeSamples[static_cast<std::size_t>(artIndex)].pcm.empty()) {
      N64NativeSample& native = build.nativeSamples[static_cast<std::size_t>(artIndex)];
      native.pcm = slot.pcm;
      native.sourceRateHz = slot.sourceRateHz;
      const play::AkaoArticulation& articulation =
          build.bank.articulations[static_cast<std::size_t>(artIndex)];
      const double encodedRate =
          slot.encoded.rateHz > 0 ? static_cast<double>(slot.encoded.rateHz) : 44100.0;
      native.rootKeyFull = (static_cast<double>(articulation.unityKey) -
                            static_cast<double>(articulation.fineTuneCents) / 100.0) +
                           12.0 * std::log2(encodedRate / 44100.0);
      native.rootKey = static_cast<int>(std::lround(native.rootKeyFull));
      native.looped = slot.encoded.looped && slot.loopStart >= 0 &&
                      static_cast<std::size_t>(slot.loopStart) + 1 < native.pcm.size();
      if (native.looped) {
        native.loopStartSamples = static_cast<std::uint32_t>(slot.loopStart);
        native.loopEndSamples = static_cast<std::uint32_t>(native.pcm.size());
      }
      const Sm64EnvelopeTimes& envTimes = articulationRows[static_cast<std::size_t>(artIndex)].envelope.nativeTimes;
      native.hasNativeEnvelope = true;
      native.attackSeconds = std::max(0.0, envTimes.attackSeconds);
      native.decaySeconds = std::max(0.0, envTimes.decaySeconds);
      native.sustainLevel = std::clamp(envTimes.sustainLevel01, 0.0, 1.0);
      native.releaseHolds = envTimes.releaseHolds || !std::isfinite(envTimes.releaseSeconds);
      native.releaseSeconds = native.releaseHolds ? 60.0 : std::max(0.0, envTimes.releaseSeconds);
    }
    if (slot.encoded.looped) ++build.loopedSamples;
    if (slot.encoded.loopFitted) ++build.loopFitSamples;
    if (slot.encoded.loopDropped) ++build.loopDroppedSamples;
    if (slot.encoded.seamMeasured) {
      ++build.loopSeamRows;
      build.worstLoopSeamRatio = std::max(build.worstLoopSeamRatio, slot.encoded.seamStepRatio);
      build.worstInputSeamRatio = std::max(build.worstInputSeamRatio, slot.encoded.inputSeamStepRatio);
      build.worstNextFrameSeamRatio =
          std::max(build.worstNextFrameSeamRatio, slot.encoded.seamNextFrameStepRatio);
      build.worstRawSeamRatio = std::max(build.worstRawSeamRatio, 0.0);
      if (slot.encoded.seamStepRatio > 3.0) ++build.loopSeamRowsAbove3x;
    }
  }

  // ---- 3b. group the rows by SOURCE INSTRUMENT (the multi-sample bank the source actually has) ------
  //
  // Each Conker note selects a (instrument, key, velocity) sound; the builder had to bake one Akao
  // program per articulation because the PS1 Player has no per-key routing, and the Instruments tab
  // then honestly listed one row per program. The source instrument owns those sounds, so declare
  // that grouping in `AkaoBank::instrumentLayout`: the model builder, the IT writer and the hub's
  // stereo/region readers already consume it. A streamed voice (instrument -1) is not part of a
  // source instrument and gets its own single-region entry.
  if (!articulationRows.empty()) {
    struct LayoutBuild {
      config::BankInstrumentLayout layout;
      bool allKit = true;
    };
    std::map<int, LayoutBuild> byInstrument;
    std::vector<config::BankInstrumentLayout> loose;
    for (std::size_t art = 0; art < articulationRows.size(); ++art) {
      const ArtRow& row = articulationRows[art];
      config::BankRegionLayout region;
      region.articulation = static_cast<int>(art);
      region.keyLow = row.keyLow;
      region.keyHigh = std::max(row.keyLow, row.keyHigh);
      region.pan = row.pan;
      region.rawPan = row.rawPan;
      if (row.sourceInstrument >= 0) {
        LayoutBuild& buildLayout = byInstrument[row.sourceInstrument];
        if (buildLayout.layout.name.empty()) {
          buildLayout.layout.name = "Instrument " + std::to_string(row.sourceInstrument);
        }
        buildLayout.layout.regions.push_back(region);
        buildLayout.allKit = buildLayout.allKit && row.kitSlot;
      } else {
        config::BankInstrumentLayout layout;
        layout.name = art < build.bank.articulationNames.size() && !build.bank.articulationNames[art].empty()
                          ? build.bank.articulationNames[art]
                          : ("Streamed voice " + std::to_string(art));
        layout.drum = row.kitSlot;
        layout.regions.push_back(region);
        loose.push_back(std::move(layout));
      }
    }
    for (auto& entry : byInstrument) {
      LayoutBuild& buildLayout = entry.second;
      buildLayout.layout.drum = buildLayout.allKit;
      std::stable_sort(buildLayout.layout.regions.begin(), buildLayout.layout.regions.end(),
                       [](const config::BankRegionLayout& a, const config::BankRegionLayout& b) {
                         return std::tie(a.keyLow, a.keyHigh, a.articulation) <
                                std::tie(b.keyLow, b.keyHigh, b.articulation);
                       });
      build.bank.instrumentLayout.push_back(std::move(buildLayout.layout));
    }
    for (config::BankInstrumentLayout& layout : loose) {
      build.bank.instrumentLayout.push_back(std::move(layout));
    }
  }

  // ---- 4. lay out the sample section + absolute SPU addresses ------------------------------------
  std::uint32_t offset = 0;
  std::map<int, std::pair<std::uint32_t, std::uint32_t>> slotLayout;
  for (const auto& entry : slots) {
    const ConkerSlot& slot = entry.second;
    if (!slot.encoded.ok) continue;
    const std::uint32_t start = options.spuBase + offset;
    const std::uint32_t loop =
        slot.encoded.looped ? start + static_cast<std::uint32_t>(slot.encoded.loopBlock * 16u) : start;
    slotLayout[slotIndex.find(entry.first)->second] = {start, loop};
    build.bank.samples.insert(build.bank.samples.end(), slot.encoded.blocks.begin(),
                              slot.encoded.blocks.end());
    offset += static_cast<std::uint32_t>(slot.encoded.blocks.size());
  }
  build.bank.sampleSize = offset;
  for (std::size_t a = 0; a < build.bank.articulations.size(); ++a) {
    const auto layout = slotLayout.find(articulationRows[a].slotIndex);
    if (layout == slotLayout.end()) continue;
    build.bank.articulations[a].spuStart = layout->second.first;
    build.bank.articulations[a].spuLoop = layout->second.second;
  }
  build.bank.programMap.assign(256, -1);
  for (const auto& [program, art] : programToArticulation) {
    if (program >= 0 && static_cast<std::size_t>(program) < build.bank.programMap.size()) {
      build.bank.programMap[static_cast<std::size_t>(program)] = art;
    }
  }
  // ---- 5. counts + report -----------------------------------------------------------------------
  int kitRows = 0;
  int melodicRows = 0;
  std::uint32_t sourceBytesTotal = 0;
  double worstSnr = 1e9;
  int worstFineTuneCents = 0;
  int worstLoopResidualCents = 0;
  int clampedLoops = 0;
  for (const N64TranscodedSample& sample : build.samples) {
    if (sample.modelProgram < 0) continue;
    if (sample.sourceKind == 1) ++kitRows; else ++melodicRows;
    sourceBytesTotal += sample.sourceBytes;
    worstSnr = std::min(worstSnr, sample.snrDb);
    worstFineTuneCents = std::max(worstFineTuneCents, std::abs(sample.fineTuneCents));
  }
  for (const auto& entry : slots) {
    if (!entry.second.encoded.ok) continue;
    worstLoopResidualCents =
        std::max(worstLoopResidualCents, std::abs(entry.second.encoded.loopResidualCents));
  }
  for (const auto& entry : slots) {
    if (entry.second.loopClamped) ++clampedLoops;
  }
  build.drumInstruments = kitRows > 0 ? 1 : 0;
  build.sampleInstruments = melodicRows;
  build.samplesTranscoded = static_cast<int>(slotLayout.size());
  build.sourceSampleBytes = sourceBytesTotal;
  build.encodedSampleBytes = static_cast<std::uint32_t>(build.bank.samples.size());
  build.worstSnrCappedAt100 = !build.samples.empty() && worstSnr > 100.0;
  build.worstSnrDb = build.samples.empty() || build.worstSnrCappedAt100 ? 0.0 : worstSnr;
  build.worstLoopCents = worstFineTuneCents;
  build.envelopeRows = static_cast<int>(articulationRows.size());
  build.rows.clear();
  for (const ArtRow& row : articulationRows) {
    codec::akao::SourceInstrument instrument;
    instrument.row = row.program;
    instrument.program = row.program;
    instrument.label = bankModelLabel(options) + " program " + std::to_string(row.program);
    instrument.drumKit = row.drumKey >= 0;
    instrument.directArt = row.program;
    build.rows.push_back(std::move(instrument));
  }
  const std::string songName = options.songLabel.empty() ? "this song" : ("'" + options.songLabel + "'");
  build.diagnostics.push_back("bank model: " + bankModelLabel(options) + " B1 ALBank (one bank, " +
                              std::to_string(bank.instruments.size()) + " instrument(s), " +
                              std::to_string(bank.sounds.size()) + " sound(s), " +
                              std::to_string(bank.sampleRate) + " Hz)");
  build.diagnostics.push_back("uses: " + std::to_string(build.usesResolved) + " of " +
                              std::to_string(uses.size()) + " resolved; rows " +
                              std::to_string(build.bank.articulations.size()) + " (" +
                              std::to_string(melodicRows) + " melodic, " + std::to_string(kitRows) +
                              " single-key kit row(s))");
  build.diagnostics.push_back("samples: " + std::to_string(build.samplesTranscoded) +
                              " distinct payload(s), " + std::to_string(build.loopedSamples) +
                              " looped; " + std::to_string(build.sourceSampleBytes) + " source bytes -> " +
                              std::to_string(build.encodedSampleBytes) + " encoded bytes" +
                              (clampedLoops > 0 ? "; " + std::to_string(clampedLoops) +
                                                      " loop end(s) clamped to the payload's whole frames"
                                                : std::string()));
  build.diagnostics.push_back(
      "pitch: unity key = the sound's keyBase + detune/100 (the game's own law), the source rate is the "
      "bank's " + std::to_string(bank.sampleRate) + " Hz");
  build.diagnostics.push_back("encoder: worst SNR " +
                              n64SnrReportText(build.worstSnrDb, !build.samples.empty(),
                                               build.worstSnrCappedAt100) +
                              "; worst tuning residual " + std::to_string(worstFineTuneCents) + " cents");
  if (build.loopFitSamples > 0 || build.loopDroppedSamples > 0) {
    build.diagnostics.push_back("loop fallback: " + std::to_string(build.loopFitSamples) +
                                " snapped to the block grid, " + std::to_string(build.loopDroppedSamples) +
                                " encoded one-shot (the loop is not in the model)");
  }
  build.diagnostics.push_back(aramReportLine(build, options, aramScale, policyExhausted, songName));
  for (const auto& [reason, count] : unresolvedReasons) {
    build.diagnostics.push_back("unresolved: " + std::to_string(count) + " use(s): " + reason);
  }
  result.error = Error{};
  return result;
}

}  // namespace akseq::codec::n64
























