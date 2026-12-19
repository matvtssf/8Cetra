// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64): the container, the sequence bank and the B1 bank.
// See `conker.h` for the measured layouts, the pointer bases and the laws these parses serve.

#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_mp3.h"
#include "akseq/base/debug_env.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

#include <zlib.h>

namespace akseq::codec::n64 {
namespace {

[[nodiscard]] bool conkerTimingEnabled() {
  static const bool enabled = akseq::base::debugEnvSet("AKSEQ_N64_TIMING");
  return enabled;
}

[[nodiscard]] double conkerMsSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> result;
  result.error = Error{code, std::move(detail), offset};
  return result;
}

std::string hex(std::uint64_t value) {
  std::string text = "0x";
  const char* digits = "0123456789ABCDEF";
  bool started = false;
  for (int shift = 60; shift >= 0; shift -= 4) {
    const int digit = static_cast<int>((value >> shift) & 0xF);
    if (digit != 0 || started || shift == 0) {
      text.push_back(digits[digit]);
      started = true;
    }
  }
  return text;
}

[[nodiscard]] bool readU8(std::span<const std::uint8_t> bytes, std::uint64_t at, int* out) noexcept {
  if (at + 1 > bytes.size()) return false;
  *out = static_cast<int>(bytes[static_cast<std::size_t>(at)]);
  return true;
}

[[nodiscard]] bool readU16(std::span<const std::uint8_t> bytes, std::uint64_t at,
                           int* out) noexcept {
  if (at + 2 > bytes.size()) return false;
  const auto* p = bytes.data() + at;
  *out = (static_cast<int>(p[0]) << 8) | static_cast<int>(p[1]);
  return true;
}

[[nodiscard]] bool readI16(std::span<const std::uint8_t> bytes, std::uint64_t at,
                           int* out) noexcept {
  int raw = 0;
  if (!readU16(bytes, at, &raw)) return false;
  *out = raw >= 0x8000 ? raw - 0x10000 : raw;
  return true;
}

[[nodiscard]] bool readU32(std::span<const std::uint8_t> bytes, std::uint64_t at,
                           std::uint32_t* out) noexcept {
  if (at + 4 > bytes.size()) return false;
  const auto* p = bytes.data() + at;
  *out = (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
  return true;
}

[[nodiscard]] bool readI32(std::span<const std::uint8_t> bytes, std::uint64_t at,
                           std::int32_t* out) noexcept {
  std::uint32_t raw = 0;
  if (!readU32(bytes, at, &raw)) return false;
  *out = static_cast<std::int32_t>(raw);
  return true;
}

// ---- the directory ------------------------------------------------------------------------------

// Parse one directory table at `base` that owns [base, limitEnd). Returns the records; an EMPTY record
// (size 0) keeps its position with `empty` set, so the caller's index space is the file's own.
Result<std::vector<ConkerAssetRecord>> parseTable(std::span<const std::uint8_t> rom, std::uint32_t base,
                                                  std::uint64_t limitEnd,
                                                  std::uint32_t* tableBytesOut) {
  std::uint32_t tableBytes = 0;
  if (!readU32(rom, base, &tableBytes)) {
    return fail<std::vector<ConkerAssetRecord>>(Code::TooSmall,
                                                "asset table: no room for the length word", base);
  }
  if (tableBytes == 0 || (tableBytes % 8) != 0) {
    return fail<std::vector<ConkerAssetRecord>>(
        Code::CorruptHeader,
        "asset table at " + hex(base) + ": length " + hex(tableBytes) + " is not a nonzero multiple of 8",
        base);
  }
  if (static_cast<std::uint64_t>(base) + tableBytes > limitEnd) {
    return fail<std::vector<ConkerAssetRecord>>(
        Code::CorruptHeader,
        "asset table at " + hex(base) + ": " + std::to_string(tableBytes) + " bytes run past the owner",
        base);
  }
  if (tableBytesOut != nullptr) *tableBytesOut = tableBytes;
  std::vector<ConkerAssetRecord> records;
  records.reserve(tableBytes / 8);
  std::uint64_t previousEnd = static_cast<std::uint64_t>(base) + tableBytes;
  for (std::uint32_t i = 0; i < tableBytes / 8; ++i) {
    std::uint32_t rel = 0;
    std::uint32_t sizeAndFlags = 0;
    if (!readU32(rom, base + 8 * static_cast<std::uint64_t>(i), &rel) ||
        !readU32(rom, base + 8 * static_cast<std::uint64_t>(i) + 4, &sizeAndFlags)) {
      return fail<std::vector<ConkerAssetRecord>>(Code::CorruptHeader,
                                                  "asset table record is truncated", base);
    }
    ConkerAssetRecord record;
    record.flags = static_cast<std::uint8_t>(sizeAndFlags >> 28);
    record.size = sizeAndFlags & 0x0FFFFFFFu;
    if (record.size == 0) {
      record.empty = true;
      records.push_back(record);
      continue;
    }
    const std::uint64_t start = static_cast<std::uint64_t>(base) + rel;
    if (start < previousEnd) {
      return fail<std::vector<ConkerAssetRecord>>(
          Code::CorruptHeader,
          "asset table record " + std::to_string(i) + " at " + hex(start) +
              " is out of order (it must begin at/after " + hex(previousEnd) + ")",
          base);
    }
    if (start + record.size > limitEnd) {
      return fail<std::vector<ConkerAssetRecord>>(
          Code::CorruptHeader,
          "asset table record " + std::to_string(i) + " span " + hex(start) + "+" +
              hex(record.size) + " leaves its owner",
          base);
    }
    record.offset = static_cast<std::uint32_t>(start);
    previousEnd = start + record.size;
    records.push_back(record);
  }
  return Result<std::vector<ConkerAssetRecord>>{std::move(records), Error{}};
}

// The audio signature that makes a directory hit CONKER: one bank holds an `S1` sequence bank and one
// bank's first record is an RZIP chunk inflating to a `B1` bank file.
[[nodiscard]] bool hasConkerAudioSignature(std::span<const std::uint8_t> rom,
                                           const ConkerAssetDirectory& directory) {
  bool sawSequenceBank = false;
  bool sawControl = false;
  for (const ConkerAssetBank& bank : directory.banks) {
    if (bank.flags != 0) continue;
    for (const ConkerAssetRecord& record : bank.records) {
      if (record.empty || record.size < 2) continue;
      int magic = 0;
      if (!readU16(rom, record.offset, &magic)) continue;
      if (magic == static_cast<int>(kConkerSequenceBankMagic)) sawSequenceBank = true;
    }
    if (!bank.records.empty() && !bank.records.front().empty && bank.records.front().size >= 8) {
      std::uint32_t declared = 0;
      if (!readU32(rom, bank.records.front().offset, &declared)) continue;
      if (declared == 0 || declared > 1024u * 1024u) continue;
      const auto chunk = rom.subspan(bank.records.front().offset, bank.records.front().size);
      const auto inflated = inflateRzip(chunk, declared + 1u);
      if (inflated.ok() && inflated->size() >= 2) {
        const int bankMagic = (static_cast<int>((*inflated)[0]) << 8) | static_cast<int>((*inflated)[1]);
        if (bankMagic == static_cast<int>(kConkerBankMagic)) sawControl = true;
      }
    }
    if (sawSequenceBank && sawControl) return true;
  }
  return false;
}

}  // namespace

// =================================================================================================
// The container
// =================================================================================================

Result<std::vector<std::uint8_t>> inflateRzip(std::span<const std::uint8_t> chunk,
                                             std::uint32_t maxBytes) {
  if (chunk.size() < 5) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "RZIP chunk is shorter than its 5-byte header");
  }
  std::uint32_t declared = 0;
  if (!readU32(chunk, 0, &declared)) {
    return fail<std::vector<std::uint8_t>>(Code::TooSmall, "RZIP chunk has no declared size");
  }
  if (declared == 0) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader, "RZIP chunk declares a zero-byte payload", 0);
  }
  if (declared > maxBytes) {
    return fail<std::vector<std::uint8_t>>(
        Code::UnsupportedValue,
        "RZIP chunk declares " + std::to_string(declared) + " bytes, above the " +
            std::to_string(maxBytes) + "-byte bound",
        0);
  }

  std::vector<std::uint8_t> out;
  out.reserve(declared);
  z_stream stream{};
  if (inflateInit2(&stream, -15) != Z_OK) {
    return fail<std::vector<std::uint8_t>>(Code::Inflate, "RZIP: inflateInit2(-15) failed");
  }
  stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(chunk.data() + 4));
  stream.avail_in = static_cast<uInt>(chunk.size() - 4);
  std::uint8_t buffer[16 * 1024];
  for (;;) {
    stream.next_out = buffer;
    stream.avail_out = sizeof(buffer);
    const int rc = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = sizeof(buffer) - stream.avail_out;
    out.insert(out.end(), buffer, buffer + produced);
    if (out.size() > declared) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          "RZIP: the stream decodes past its declared " + std::to_string(declared) + " bytes");
    }
    if (rc == Z_STREAM_END) break;
    if (rc != Z_OK) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(
          Code::Inflate,
          std::string("RZIP: ") + (stream.msg != nullptr ? stream.msg : "corrupt or truncated deflate stream"));
    }
    if (stream.avail_in == 0 && produced == 0) {
      inflateEnd(&stream);
      return fail<std::vector<std::uint8_t>>(Code::Inflate, "RZIP: the deflate stream is truncated");
    }
  }
  inflateEnd(&stream);
  if (out.size() != declared) {
    return fail<std::vector<std::uint8_t>>(
        Code::Inflate,
        "RZIP: declared " + std::to_string(declared) + " bytes, decoded " + std::to_string(out.size()));
  }
  return Result<std::vector<std::uint8_t>>{std::move(out), Error{}};
}

Result<ConkerAssetDirectory> parseConkerDirectory(std::span<const std::uint8_t> rom,
                                                  std::uint32_t tableOffset) {
  if (rom.size() < 8) return fail<ConkerAssetDirectory>(Code::TooSmall, "the image holds no table");
  std::uint32_t tableBytes = 0;
  auto outer = parseTable(rom, tableOffset, rom.size(), &tableBytes);
  if (!outer.ok()) return fail<ConkerAssetDirectory>(outer.error.code, outer.error.detail, outer.error.offset);
  if (outer->empty()) {
    return fail<ConkerAssetDirectory>(Code::CorruptHeader, "the outer asset table has no records", tableOffset);
  }
  ConkerAssetDirectory directory;
  directory.tableOffset = tableOffset;
  directory.tableBytes = tableBytes;
  directory.banks.reserve(outer->size());
  for (std::size_t i = 0; i < outer->size(); ++i) {
    const ConkerAssetRecord& record = (*outer)[i];
    ConkerAssetBank bank;
    bank.index = static_cast<int>(i);
    if (record.empty) {
      return fail<ConkerAssetDirectory>(
          Code::CorruptHeader,
          "outer asset record " + std::to_string(i) + " is empty; a bank cannot be absent", tableOffset);
    }
    bank.offset = record.offset;
    bank.size = record.size;
    bank.flags = record.flags;
    if (record.flags != 0) {
      // A flagged outer bank is ONE asset, not a directory (measured: bank 0x1D).
      ConkerAssetRecord whole;
      whole.offset = record.offset;
      whole.size = record.size;
      whole.flags = record.flags;
      bank.records.push_back(whole);
      directory.banks.push_back(std::move(bank));
      continue;
    }
    std::uint32_t innerBytes = 0;
    auto inner = parseTable(rom, record.offset, static_cast<std::uint64_t>(record.offset) + record.size,
                            &innerBytes);
    if (!inner.ok()) {
      return fail<ConkerAssetDirectory>(
          Code::CorruptHeader,
          "bank " + hex(static_cast<std::uint32_t>(i)) + " at " + hex(record.offset) + ": " +
              inner.error.detail,
          record.offset);
    }
    bank.records = std::move(*inner);
    for (const ConkerAssetRecord& entry : bank.records) {
      if (entry.empty) ++bank.emptySlots;
    }
    directory.banks.push_back(std::move(bank));
  }
  directory.note = "asset table at " + hex(tableOffset) + ": " + std::to_string(directory.banks.size()) +
                   " bank(s), " + std::to_string(tableBytes) + " table bytes";
  return Result<ConkerAssetDirectory>{std::move(directory), Error{}};
}

Result<ConkerAssetDirectory> locateConkerDirectory(std::span<const std::uint8_t> rom,
                                                   std::uint32_t scanFrom, int maxBanks) {
  const auto locateStart = std::chrono::steady_clock::now();
  if (rom.size() < 0x200) {
    return fail<ConkerAssetDirectory>(Code::TooSmall, "the image is too small to hold an N64 asset table");
  }
  if (maxBanks < 8) maxBanks = 8;
  const std::uint64_t limit = std::min<std::uint64_t>(rom.size(), 0xFFFFFFFFull);
  int candidates = 0;
  int parsed = 0;
  std::vector<std::uint32_t> audioHits;
  for (std::uint64_t at = (scanFrom / 8) * 8; at + 8 <= limit; at += 8) {
    std::uint32_t tableBytes = 0;
    if (!readU32(rom, at, &tableBytes)) break;
    if (tableBytes == 0 || (tableBytes % 8) != 0) continue;
    if (tableBytes > static_cast<std::uint32_t>(maxBanks) * 8u) continue;
    if (tableBytes / 8u < 8u) continue;
    if (at + tableBytes > limit) continue;
    ++candidates;
    // Cheap structural filter before the (allocation-heavy) full parse.
    std::uint64_t previousEnd = at + tableBytes;
    bool plausible = true;
    for (std::uint32_t i = 0; i < tableBytes / 8u && plausible; ++i) {
      std::uint32_t rel = 0;
      std::uint32_t sizeAndFlags = 0;
      if (!readU32(rom, at + 8ull * i, &rel) || !readU32(rom, at + 8ull * i + 4, &sizeAndFlags)) {
        plausible = false;
        break;
      }
      const std::uint32_t size = sizeAndFlags & 0x0FFFFFFFu;
      if (size == 0) continue;  // an empty slot is legal
      const std::uint64_t start = at + rel;
      if (start < previousEnd || start + size > limit) {
        plausible = false;
        break;
      }
      previousEnd = start + size;
    }
    if (!plausible) continue;
    auto directory = parseConkerDirectory(rom, static_cast<std::uint32_t>(at));
    if (!directory.ok()) continue;
    ++parsed;
    if (!hasConkerAudioSignature(rom, *directory)) continue;
    audioHits.push_back(static_cast<std::uint32_t>(at));
    if (audioHits.size() >= 2) break;
  }
  if (audioHits.empty()) {
    return fail<ConkerAssetDirectory>(
        Code::NoSequence,
        "no Conker asset table in this image: " + std::to_string(candidates) + " length candidate(s), " +
            std::to_string(parsed) + " parsed as a directory, none carrying the S1 sequence bank and the "
            "RZIP B1 control bank");
  }
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: locateConkerDirectory %.1f ms over %zu byte(s), %d candidate(s)\n",
                 conkerMsSince(locateStart), rom.size(), candidates);
  }
  auto directory = parseConkerDirectory(rom, audioHits.front());
  if (!directory.ok()) return directory;
  directory->note += audioHits.size() > 1
                         ? "; " + std::to_string(audioHits.size()) +
                               " structurally valid Conker tables, the lowest offset is used"
                         : "; validated by the S1 sequence bank and the RZIP B1 control bank";
  return directory;
}

// =================================================================================================
// The S1 sequence bank
// =================================================================================================

Result<std::vector<ConkerSequenceEntry>> parseConkerSequenceBank(std::span<const std::uint8_t> s1) {
  if (s1.size() < 4) {
    return fail<std::vector<ConkerSequenceEntry>>(Code::TooSmall, "the sequence bank is shorter than its header");
  }
  int magic = 0;
  int count = 0;
  if (!readI16(s1, 0, &magic) || !readI16(s1, 2, &count)) {
    return fail<std::vector<ConkerSequenceEntry>>(Code::TooSmall, "the sequence bank header is truncated");
  }
  if (magic != static_cast<int>(kConkerSequenceBankMagic)) {
    return fail<std::vector<ConkerSequenceEntry>>(
        Code::BadSignature, "not an S1 compact-sequence bank (magic " + hex(static_cast<std::uint32_t>(magic & 0xFFFF)) + ")");
  }
  if (count <= 0) {
    return fail<std::vector<ConkerSequenceEntry>>(Code::CorruptHeader,
                                                 "the sequence bank declares " + std::to_string(count) + " sequence(s)");
  }
  const std::uint64_t tableBytes = 4ull + 8ull * static_cast<std::uint64_t>(count);
  if (tableBytes > s1.size()) {
    return fail<std::vector<ConkerSequenceEntry>>(
        Code::CorruptHeader,
        "the sequence bank's " + std::to_string(count) + "-entry table does not fit in " +
            std::to_string(s1.size()) + " bytes");
  }
  std::vector<ConkerSequenceEntry> entries;
  entries.reserve(static_cast<std::size_t>(count));
  for (int i = 0; i < count; ++i) {
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
    if (!readU32(s1, 4ull + 8ull * static_cast<std::uint64_t>(i), &offset) ||
        !readU32(s1, 8ull + 8ull * static_cast<std::uint64_t>(i), &size)) {
      return fail<std::vector<ConkerSequenceEntry>>(Code::CorruptHeader,
                                                   "sequence descriptor " + std::to_string(i) + " is truncated");
    }
    if (offset < tableBytes || static_cast<std::uint64_t>(offset) + size > s1.size()) {
      return fail<std::vector<ConkerSequenceEntry>>(
          Code::CorruptHeader,
          "sequence " + std::to_string(i) + " span " + hex(offset) + "+" + hex(size) +
              " leaves the bank (table is " + hex(static_cast<std::uint32_t>(tableBytes)) + " bytes)",
          offset);
    }
    entries.push_back(ConkerSequenceEntry{offset, size});
  }
  return Result<std::vector<ConkerSequenceEntry>>{std::move(entries), Error{}};
}

// =================================================================================================
// The compact sequence
// =================================================================================================

namespace {

// One track's byte reader: the back-reference window and the physical loop-end read, exactly as the
// game's `__getTrackByte` behaves (including the loop-end read bypassing the window, `n_csq.c`).
class TrackReader {
 public:
  TrackReader(std::span<const std::uint8_t> sequence, std::size_t start, std::size_t end)
      : sequence_(sequence), pos_(start), end_(end) {}

  [[nodiscard]] bool get(int* out) {
    if (buLen_ != 0) {
      *out = static_cast<int>(sequence_[buPtr_]);
      ++buPtr_;
      --buLen_;
      return true;
    }
    if (pos_ >= end_) {
      failNow(Code::TrackOutOfRange, "the track reads past its own end");
      return false;
    }
    int byte = static_cast<int>(sequence_[pos_]);
    ++pos_;
    if (byte == kBlockCode) {
      if (pos_ >= end_) {
        failNow(Code::TrackOutOfRange, "a back-reference code ends the track");
        return false;
      }
      const int next = static_cast<int>(sequence_[pos_++]);
      if (next != kBlockCode) {
        if (pos_ + 2 > end_) {
          failNow(Code::TrackOutOfRange, "a back-reference header is truncated");
          return false;
        }
        const int lo = static_cast<int>(sequence_[pos_++]);
        const int len = static_cast<int>(sequence_[pos_++]);
        const std::size_t backup = (static_cast<std::size_t>(next) << 8) | static_cast<std::size_t>(lo);
        if (len == 0) {
          failNow(Code::CorruptHeader, "a zero-length back-reference");
          return false;
        }
        if (backup + 4 > pos_) {
          failNow(Code::CorruptHeader, "a back-reference reaches before the sequence start");
          return false;
        }
        buPtr_ = pos_ - (backup + 4);
        buLen_ = static_cast<std::size_t>(len);
        if (buPtr_ + buLen_ > sequence_.size()) {
          failNow(Code::CorruptHeader, "a back-reference reaches past the sequence end");
          return false;
        }
        ++backReferences_;
        *out = static_cast<int>(sequence_[buPtr_]);
        ++buPtr_;
        --buLen_;
        return true;
      }
      *out = kBlockCode;  // the escape for a literal 0xFE
      return true;
    }
    *out = byte;
    return true;
  }

  [[nodiscard]] bool varLen(std::uint32_t* out) {
    int byte = 0;
    if (!get(&byte)) return false;
    std::uint32_t value = static_cast<std::uint32_t>(byte);
    if ((byte & 0x80) != 0) {
      value = static_cast<std::uint32_t>(byte & 0x7F);
      for (;;) {
        if (!get(&byte)) return false;
        value = (value << 7) + static_cast<std::uint32_t>(byte & 0x7F);
        if ((byte & 0x80) == 0) break;
      }
    }
    *out = value;
    return true;
  }

  // The six PHYSICAL bytes of a loop-end: the game reads them straight from the cursor, so a loop-end
  // that sits inside a back-referenced block reads the bytes that FOLLOW the block (a measured quirk of
  // the driver, not a guess). `physicalReads_` counts those reads for the report.
  [[nodiscard]] bool physical(std::uint8_t* out, int count) {
    if (static_cast<std::size_t>(count) > end_ - pos_) {
      failNow(Code::TrackOutOfRange, "a loop-end event is truncated");
      return false;
    }
    for (int i = 0; i < count; ++i) out[i] = sequence_[pos_ + static_cast<std::size_t>(i)];
    pos_ += static_cast<std::size_t>(count);
    ++physicalReads_;
    return true;
  }

  [[nodiscard]] std::size_t pos() const noexcept { return pos_; }
  // THE LOOP JUMP (`cseq.c`: `seq->curLoc[track] = tmpPtr - offset`): the cursor lands on the jump target and
  // the back-reference window is whatever it was, which in practice is closed (a loop end is read physically).
  void jumpTo(std::size_t position) noexcept {
    pos_ = position;
    buPtr_ = 0;
    buLen_ = 0;
  }
  [[nodiscard]] bool insideWindow() const noexcept { return buLen_ != 0; }
  [[nodiscard]] int backReferences() const noexcept { return backReferences_; }
  [[nodiscard]] int physicalReads() const noexcept { return physicalReads_; }
  [[nodiscard]] bool failed() const noexcept { return failed_; }
  [[nodiscard]] Code code() const noexcept { return code_; }
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

 private:
  static constexpr int kBlockCode = 0xFE;

  void failNow(Code code, std::string detail) {
    if (failed_) return;
    failed_ = true;
    code_ = code;
    error_ = std::move(detail);
  }

  std::span<const std::uint8_t> sequence_;
  std::size_t pos_ = 0;
  std::size_t end_ = 0;
  std::size_t buPtr_ = 0;
  std::size_t buLen_ = 0;
  int backReferences_ = 0;
  int physicalReads_ = 0;
  bool failed_ = false;
  Code code_ = Code::Ok;
  std::string error_;
};

constexpr int kMetaTempo = 0x51;
constexpr int kMetaEndOfTrack = 0x2F;
constexpr int kMetaLoopStart = 0x2E;
constexpr int kMetaLoopEnd = 0x2D;
// No time-signature meta exists in this driver: `n_csq.c`'s meta branch handles ONLY these four types
// (0x58 would be an unknown meta to the game itself). All 149 compact sequences decode through this
// switch with no other meta type (`n64_conker` pins 149/149), so Conker's meter is implicit 4/4.

struct SequenceHeader {
  std::uint32_t division = 0;
  std::uint32_t headerBytes = 0;
  std::vector<std::uint32_t> offsets;
};

template <class T>
bool readSequenceHeader(std::span<const std::uint8_t> sequence, ConkerSequenceLayout layout,
                        SequenceHeader* out, Result<T>* errorOut) {
  if (layout == ConkerSequenceLayout::BanjoTooie32) {
    if (sequence.size() < 8u) {
      *errorOut = fail<T>(Code::TooSmall,
                          "the Banjo-Tooie sequence is shorter than its 8-byte header (" +
                              std::to_string(sequence.size()) + " bytes)");
      return false;
    }
    std::uint32_t division = 0;
    std::uint32_t trackCount = 0;
    (void)readU32(sequence, 0, &division);
    (void)readU32(sequence, 4, &trackCount);
    if (division == 0) {
      *errorOut = fail<T>(Code::CorruptHeader, "the sequence declares a zero tick division");
      return false;
    }
    if (trackCount == 0 || trackCount > static_cast<std::uint32_t>(kBanjoTooieMaxTracks)) {
      *errorOut = fail<T>(Code::CorruptHeader,
                          "the sequence declares " + std::to_string(trackCount) + " track(s), outside 1..32");
      return false;
    }
    const std::uint32_t headerBytes = 8u + 4u * trackCount;
    if (sequence.size() < headerBytes) {
      *errorOut = fail<T>(Code::TooSmall,
                          "the sequence is shorter than its " + std::to_string(headerBytes) +
                              "-byte header (" + std::to_string(sequence.size()) + " bytes)");
      return false;
    }
    out->division = division;
    out->headerBytes = headerBytes;
    out->offsets.resize(trackCount);
    for (std::uint32_t i = 0; i < trackCount; ++i) {
      (void)readU32(sequence, 8ull + 4ull * static_cast<std::uint64_t>(i), &out->offsets[i]);
    }
    return true;
  }
  if (sequence.size() < kConkerSequenceHeaderBytes) {
    *errorOut = fail<T>(Code::TooSmall,
                        "the sequence is shorter than its 68-byte header (" +
                            std::to_string(sequence.size()) + " bytes)");
    return false;
  }
  out->offsets.resize(kConkerMaxTracks);
  for (int i = 0; i < kConkerMaxTracks; ++i) {
    if (!readU32(sequence, 4ull * static_cast<std::uint64_t>(i), &out->offsets[static_cast<std::size_t>(i)])) {
      *errorOut = fail<T>(Code::TooSmall, "the track offset table is truncated");
      return false;
    }
  }
  std::uint32_t division = 0;
  if (!readU32(sequence, 64, &division) || division == 0) {
    *errorOut = fail<T>(Code::CorruptHeader, "the sequence declares a zero tick division");
    return false;
  }
  out->division = division;
  out->headerBytes = kConkerSequenceHeaderBytes;
  return true;
}

}  // namespace

Result<ConkerSequence> decodeConkerSequence(std::span<const std::uint8_t> sequence, int maxEventsPerTrack,
                                            ConkerSequenceLayout layout) {
  SequenceHeader header;
  Result<ConkerSequence> headerError;
  if (!readSequenceHeader(sequence, layout, &header, &headerError)) return headerError;
  const int trackCount = static_cast<int>(header.offsets.size());
  ConkerSequence decoded;
  decoded.division = static_cast<std::int32_t>(header.division);
  decoded.tracks.resize(static_cast<std::size_t>(trackCount));
  for (int i = 0; i < trackCount; ++i) {
    ConkerTrack& track = decoded.tracks[static_cast<std::size_t>(i)];
    track.index = i;
    const std::uint32_t start = header.offsets[static_cast<std::size_t>(i)];
    if (start == 0) continue;
    if (start < header.headerBytes || start >= sequence.size()) {
      return fail<ConkerSequence>(
          Code::CorruptHeader,
          "track " + std::to_string(i) + " offset " + hex(start) + " is outside the sequence (" +
              std::to_string(sequence.size()) + " bytes)",
          start);
    }
    ++decoded.activeTracks;
  }
  for (int i = 0; i < trackCount; ++i) {
    ConkerTrack& track = decoded.tracks[static_cast<std::size_t>(i)];
    if (header.offsets[static_cast<std::size_t>(i)] == 0) continue;
    track.startOffset = header.offsets[static_cast<std::size_t>(i)];
    // A track's span ends where the NEXT active track begins: the payloads are laid out in offset order.
    std::size_t end = sequence.size();
    for (int other = 0; other < trackCount; ++other) {
      const std::uint32_t candidate = header.offsets[static_cast<std::size_t>(other)];
      if (candidate > track.startOffset && candidate < end) end = candidate;
    }
    TrackReader reader(sequence, track.startOffset, end);
    std::uint32_t firstDelta = 0;
    if (!reader.varLen(&firstDelta)) {
      return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                  track.startOffset);
    }
    track.startTick = static_cast<std::int32_t>(firstDelta);
    std::int32_t tick = track.startTick;
    std::int32_t lastStatus = 0;
    int events = 0;
    bool ended = false;
    while (!ended) {
      if (++events > maxEventsPerTrack) {
        return fail<ConkerSequence>(
            Code::EventLimit,
            "track " + std::to_string(i) + " exceeds " + std::to_string(maxEventsPerTrack) +
                " events (a byte-stream loop)",
            reader.pos());
      }
      ConkerEvent event;
      event.tick = tick;
      event.byteOffset = static_cast<std::uint32_t>(reader.pos());
      int status = 0;
      if (!reader.get(&status)) {
        return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                    reader.pos());
      }
      if (status == 0xFF) {
        int type = 0;
        if (!reader.get(&type)) {
          return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                      reader.pos());
        }
        switch (type) {
          case kMetaTempo: {
            std::uint8_t raw[3] = {0, 0, 0};
            for (int b = 0; b < 3; ++b) {
              int byte = 0;
              if (!reader.get(&byte)) {
                return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                            reader.pos());
              }
              raw[b] = static_cast<std::uint8_t>(byte);
            }
            event.kind = ConkerEventKind::Tempo;
            event.tempoMicrosPerQuarter = (static_cast<std::int32_t>(raw[0]) << 16) |
                                          (static_cast<std::int32_t>(raw[1]) << 8) |
                                          static_cast<std::int32_t>(raw[2]);
            lastStatus = 0;  // `lastStatus not supported after meta`
            ++decoded.tempos;
            break;
          }
          case kMetaEndOfTrack:
            event.kind = ConkerEventKind::EndOfTrack;
            ended = true;
            break;
          case kMetaLoopStart: {
            int hi = 0;
            int lo = 0;
            if (!reader.get(&hi) || !reader.get(&lo)) {
              return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                          reader.pos());
            }
            event.kind = ConkerEventKind::LoopStart;
            event.loopMarker = (hi << 8) | lo;
            lastStatus = 0;
            ++decoded.loopStarts;
            break;
          }
          case kMetaLoopEnd: {
            std::uint8_t raw[6] = {0, 0, 0, 0, 0, 0};
            if (!reader.physical(raw, 6)) {
              return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                          reader.pos());
            }
            event.kind = ConkerEventKind::LoopEnd;
            event.loopCount = raw[0];
            event.loopCurrent = raw[1];
            event.loopBackDistance = (static_cast<std::uint32_t>(raw[2]) << 24) |
                                     (static_cast<std::uint32_t>(raw[3]) << 16) |
                                     (static_cast<std::uint32_t>(raw[4]) << 8) |
                                     static_cast<std::uint32_t>(raw[5]);
            lastStatus = 0;
            ++decoded.loopEnds;
            break;
          }
          default:
            return fail<ConkerSequence>(
                Code::CorruptHeader,
                "track " + std::to_string(i) + ": undefined meta type " + hex(static_cast<std::uint32_t>(type)) +
                    " at " + hex(static_cast<std::uint32_t>(reader.pos())),
                reader.pos());
        }
        track.events.push_back(event);
        if (ended) break;
      } else {
        int byte1 = 0;
        if ((status & 0x80) != 0) {
          lastStatus = status & 0xF0;
          event.status = lastStatus;
          if (!reader.get(&byte1)) {
            return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                        reader.pos());
          }
        } else {
          if (lastStatus == 0) {
            return fail<ConkerSequence>(
                Code::UnknownOpcode,
                "track " + std::to_string(i) + ": running status with no preceding status byte at " +
                    hex(static_cast<std::uint32_t>(reader.pos())),
                reader.pos());
          }
          event.status = lastStatus;
          byte1 = status;
        }
        const int nibble = event.status & 0xF0;
        if (nibble < 0x80 || nibble > 0xE0) {
          return fail<ConkerSequence>(
              Code::UnknownOpcode,
              "track " + std::to_string(i) + ": status byte " + hex(static_cast<std::uint32_t>(event.status)) +
                  " is not a MIDI channel status at " + hex(static_cast<std::uint32_t>(reader.pos())),
              reader.pos());
        }
        event.data1 = byte1;
        if (nibble != 0xC0 && nibble != 0xD0) {
          int byte2 = 0;
          if (!reader.get(&byte2)) {
            return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                        reader.pos());
          }
          event.data2 = byte2;
        }
        switch (nibble) {
          case 0x90: {
            std::uint32_t duration = 0;
            if (!reader.varLen(&duration)) {
              return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                          reader.pos());
            }
            event.kind = ConkerEventKind::NoteOn;
            event.durationTicks = static_cast<std::int32_t>(duration);
            ++decoded.notes;
            break;
          }
          case 0x80: event.kind = ConkerEventKind::NoteOff; break;
          case 0xA0: event.kind = ConkerEventKind::PolyPressure; break;
          case 0xB0: event.kind = ConkerEventKind::ControlChange; break;
          case 0xC0: event.kind = ConkerEventKind::ProgramChange; break;
          case 0xD0: event.kind = ConkerEventKind::ChannelPressure; break;
          case 0xE0: event.kind = ConkerEventKind::PitchBend; break;
          default: break;
        }
        track.events.push_back(event);
      }
      if (ended) break;
      if (reader.pos() >= end && !reader.insideWindow()) {
        return fail<ConkerSequence>(
            Code::TrackOutOfRange,
            "track " + std::to_string(i) + " ended without an end-of-track event at " +
                hex(static_cast<std::uint32_t>(reader.pos())),
            reader.pos());
      }
      std::uint32_t delta = 0;
      if (!reader.varLen(&delta)) {
        return fail<ConkerSequence>(reader.code(), "track " + std::to_string(i) + ": " + reader.error(),
                                    reader.pos());
      }
      tick += static_cast<std::int32_t>(delta);
    }
    track.endTick = tick;
    track.reachedEnd = true;
    track.backReferences = reader.backReferences();
    decoded.lengthTicks = std::max(decoded.lengthTicks, tick);
  }
  if (decoded.activeTracks == 0) {
    return fail<ConkerSequence>(Code::NoSequence, "every track offset is zero: the sequence is empty");
  }
  return Result<ConkerSequence>{std::move(decoded), Error{}};
}

// =================================================================================================
// The player's own walk of one track (the loops followed)
// =================================================================================================

Result<ConkerPlayedTrack> playConkerTrack(std::span<const std::uint8_t> sequence, int trackIndex,
                                          int maxEvents, ConkerSequenceLayout layout) {
  SequenceHeader header;
  Result<ConkerPlayedTrack> headerError;
  if (!readSequenceHeader(sequence, layout, &header, &headerError)) return headerError;
  const int trackCount = static_cast<int>(header.offsets.size());
  if (trackIndex < 0 || trackIndex >= trackCount) {
    return fail<ConkerPlayedTrack>(Code::TrackOutOfRange,
                                   "track index " + std::to_string(trackIndex) + " is outside 0.." +
                                       std::to_string(trackCount - 1));
  }
  const std::uint32_t start = header.offsets[static_cast<std::size_t>(trackIndex)];
  if (start == 0) {
    return fail<ConkerPlayedTrack>(Code::NoSequence,
                                   "track " + std::to_string(trackIndex) + " is not active (offset 0)");
  }
  if (start < header.headerBytes || start >= sequence.size()) {
    return fail<ConkerPlayedTrack>(
        Code::CorruptHeader,
        "track " + std::to_string(trackIndex) + " offset " + hex(start) + " is outside the sequence (" +
            std::to_string(sequence.size()) + " bytes)",
        start);
  }
  // A track's span ends where the NEXT active track begins (the decoder's own rule).
  std::size_t end = sequence.size();
  for (int other = 0; other < trackCount; ++other) {
    const std::uint32_t candidate = header.offsets[static_cast<std::size_t>(other)];
    if (candidate > start && candidate < end) end = candidate;
  }

  ConkerPlayedTrack played;
  TrackReader reader(sequence, start, end);
  // WHERE THE CURSOR HAS STOOD, and the FIRST time it stood there: position -> the clock and the output
  // length at that first visit. A loop end's target is one of these, and the section is the traversal that
  // BEGINS at the first visit - not the last one. That matters whenever the section contains a COUNTED loop
  // (GoldenEye's "Silo"): the counted loop jumps back over the section's own start, so the target is visited
  // again mid-pass, and the LAST visit would name a partial traversal as the section. The player replays the
  // whole traversal (its counted loop's count was reset by the final fall-through), so the first visit's
  // clock and length are the section's own - the same law `ge_expand.py` (the round's reference) applies.
  std::unordered_map<std::uint32_t, std::pair<std::int32_t, std::size_t>> visits;
  // The passes a COUNTED loop still owes (`cseq.c` keeps `curLpCt` in the stream itself; the walk keeps it
  // here so the bytes are never written).
  std::unordered_map<std::uint32_t, int> remaining;
  std::int32_t tick = 0;
  int lastStatus = 0;
  for (;;) {
    const std::uint32_t cursor = static_cast<std::uint32_t>(reader.pos());
    if (visits.find(cursor) == visits.end()) visits[cursor] = {tick, played.events.size()};
    std::uint32_t delta = 0;
    if (!reader.varLen(&delta)) {
      return fail<ConkerPlayedTrack>(reader.code(),
                                     "track " + std::to_string(trackIndex) + ": " + reader.error(), reader.pos());
    }
    tick += static_cast<std::int32_t>(delta);
    if (played.events.size() + 1 > static_cast<std::size_t>(maxEvents)) {
      return fail<ConkerPlayedTrack>(Code::EventLimit,
                                     "track " + std::to_string(trackIndex) + " exceeds " +
                                         std::to_string(maxEvents) + " played events (a byte-stream loop)",
                                     reader.pos());
    }
    ConkerEvent event;
    event.tick = tick;
    event.byteOffset = static_cast<std::uint32_t>(reader.pos());
    int status = 0;
    if (!reader.get(&status)) {
      return fail<ConkerPlayedTrack>(reader.code(),
                                     "track " + std::to_string(trackIndex) + ": " + reader.error(), reader.pos());
    }
    if (status == 0xFF) {
      int type = 0;
      if (!reader.get(&type)) {
        return fail<ConkerPlayedTrack>(reader.code(),
                                       "track " + std::to_string(trackIndex) + ": " + reader.error(), reader.pos());
      }
      switch (type) {
        case kMetaTempo: {
          std::uint8_t raw[3] = {0, 0, 0};
          for (int b = 0; b < 3; ++b) {
            int byte = 0;
            if (!reader.get(&byte)) {
              return fail<ConkerPlayedTrack>(reader.code(),
                                             "track " + std::to_string(trackIndex) + ": " + reader.error(),
                                             reader.pos());
            }
            raw[b] = static_cast<std::uint8_t>(byte);
          }
          event.kind = ConkerEventKind::Tempo;
          event.tempoMicrosPerQuarter = (static_cast<std::int32_t>(raw[0]) << 16) |
                                        (static_cast<std::int32_t>(raw[1]) << 8) |
                                        static_cast<std::int32_t>(raw[2]);
          lastStatus = 0;
          played.events.push_back(event);
          break;
        }
        case kMetaEndOfTrack:
          played.reachedEnd = true;
          played.endTick = tick;
          played.backReferences = reader.backReferences();
          return Result<ConkerPlayedTrack>{std::move(played), Error{}};
        case kMetaLoopStart: {
          int hi = 0;
          int lo = 0;
          if (!reader.get(&hi) || !reader.get(&lo)) {
            return fail<ConkerPlayedTrack>(reader.code(),
                                           "track " + std::to_string(trackIndex) + ": " + reader.error(),
                                           reader.pos());
          }
          // The marker is documentation for the tools (`status = __getTrackByte(); /* ignore them */`): the
          // engine records nothing, and the loop END's own distance does the jumping.
          lastStatus = 0;
          break;
        }
        case kMetaLoopEnd: {
          std::uint8_t raw[6] = {0, 0, 0, 0, 0, 0};
          if (!reader.physical(raw, 6)) {
            return fail<ConkerPlayedTrack>(reader.code(),
                                           "track " + std::to_string(trackIndex) + ": " + reader.error(),
                                           reader.pos());
          }
          event.kind = ConkerEventKind::LoopEnd;
          event.loopCount = raw[0];
          event.loopCurrent = raw[1];
          event.loopBackDistance = (static_cast<std::uint32_t>(raw[2]) << 24) |
                                   (static_cast<std::uint32_t>(raw[3]) << 16) |
                                   (static_cast<std::uint32_t>(raw[4]) << 8) |
                                   static_cast<std::uint32_t>(raw[5]);
          const std::uint32_t here = static_cast<std::uint32_t>(reader.pos() - 6u);
          const int current = event.loopCurrent;
          if (current == 0) {
            // Done looping: reset the count in the stream and continue past the event.
            remaining[here] = event.loopCount;
            lastStatus = 0;
            break;
          }
          const std::size_t target = reader.pos() - event.loopBackDistance;
          if (event.loopBackDistance == 0 || target >= reader.pos() || target < start) {
            return fail<ConkerPlayedTrack>(Code::CorruptHeader,
                                           "track " + std::to_string(trackIndex) + ": a loop end jumps to " +
                                               hex(static_cast<std::uint64_t>(target)) + ", outside the track",
                                           reader.pos());
          }
          if (current == 0xFF) {
            // FOREVER. This is where the track stops being linear: record the section it replays.
            const auto found = visits.find(static_cast<std::uint32_t>(target));
            if (found == visits.end()) {
              return fail<ConkerPlayedTrack>(Code::CorruptHeader,
                                             "track " + std::to_string(trackIndex) +
                                                 ": a loop end jumps to a position the cursor never stood on",
                                             reader.pos());
            }
            played.loops = true;
            played.loop.startTick = found->second.first;
            played.loop.endTick = tick;
            // THE PATTERN IS THE SECTION ITSELF: copy it OUT of `events` before truncating them to the intro
            // (copy first, then shrink - the shrink invalidates the iterators the copy would need).
            played.loop.pattern.assign(played.events.begin() + static_cast<std::ptrdiff_t>(found->second.second),
                                       played.events.end());
            played.events.resize(found->second.second);
            for (ConkerEvent& patternEvent : played.loop.pattern) {
              patternEvent.tick -= played.loop.startTick;
            }
            played.backReferences = reader.backReferences();
            return Result<ConkerPlayedTrack>{std::move(played), Error{}};
          }
          // A COUNTED loop: one pass fewer is owed, then the jump. When the last pass ends the count resets.
          int owed = remaining.count(here) != 0 ? remaining[here] : current;
          --owed;
          remaining[here] = owed == 0 ? event.loopCount : owed;
          lastStatus = 0;
          if (owed == 0) break;
          ++played.finitePasses;
          reader.jumpTo(target);
          break;
        }
        default:
          return fail<ConkerPlayedTrack>(
              Code::CorruptHeader,
              "track " + std::to_string(trackIndex) + ": undefined meta type " +
                  hex(static_cast<std::uint32_t>(type)) + " at " + hex(static_cast<std::uint64_t>(reader.pos())),
              reader.pos());
      }
      continue;
    }
    int byte1 = 0;
    if ((status & 0x80) != 0) {
      lastStatus = status & 0xF0;
      event.status = lastStatus;
      if (!reader.get(&byte1)) {
        return fail<ConkerPlayedTrack>(reader.code(),
                                       "track " + std::to_string(trackIndex) + ": " + reader.error(), reader.pos());
      }
    } else {
      if (lastStatus == 0) {
        return fail<ConkerPlayedTrack>(
            Code::UnknownOpcode,
            "track " + std::to_string(trackIndex) + ": running status with no preceding status byte at " +
                hex(static_cast<std::uint64_t>(reader.pos())),
            reader.pos());
      }
      event.status = lastStatus;
      byte1 = status;
    }
    const int nibble = event.status & 0xF0;
    if (nibble < 0x80 || nibble > 0xE0) {
      return fail<ConkerPlayedTrack>(
          Code::UnknownOpcode,
          "track " + std::to_string(trackIndex) + ": status byte " +
              hex(static_cast<std::uint64_t>(event.status)) + " is not a MIDI channel status at " +
              hex(static_cast<std::uint64_t>(reader.pos())),
          reader.pos());
    }
    event.data1 = byte1;
    if (nibble != 0xC0 && nibble != 0xD0) {
      int byte2 = 0;
      if (!reader.get(&byte2)) {
        return fail<ConkerPlayedTrack>(reader.code(),
                                       "track " + std::to_string(trackIndex) + ": " + reader.error(), reader.pos());
      }
      event.data2 = byte2;
    }
    switch (nibble) {
      case 0x90: {
        std::uint32_t duration = 0;
        if (!reader.varLen(&duration)) {
          return fail<ConkerPlayedTrack>(reader.code(),
                                         "track " + std::to_string(trackIndex) + ": " + reader.error(),
                                         reader.pos());
        }
        event.kind = ConkerEventKind::NoteOn;
        event.durationTicks = static_cast<std::int32_t>(duration);
        break;
      }
      case 0x80: event.kind = ConkerEventKind::NoteOff; break;
      case 0xA0: event.kind = ConkerEventKind::PolyPressure; break;
      case 0xB0: event.kind = ConkerEventKind::ControlChange; break;
      case 0xC0: event.kind = ConkerEventKind::ProgramChange; break;
      case 0xD0: event.kind = ConkerEventKind::ChannelPressure; break;
      case 0xE0: event.kind = ConkerEventKind::PitchBend; break;
      default: break;
    }
    played.events.push_back(event);
    if (reader.pos() >= end && !reader.insideWindow()) {
      return fail<ConkerPlayedTrack>(
          Code::TrackOutOfRange,
          "track " + std::to_string(trackIndex) + " ended without an end-of-track event at " +
              hex(static_cast<std::uint64_t>(reader.pos())),
          reader.pos());
    }
  }
}

// =================================================================================================
// The song the engine plays: the track-local loops expanded
// =================================================================================================

namespace {

// A period divides the song loop when a cycle boundary falls on the horizon - within two ticks, because
// tracks disagree by a tick about where the same bar ends (measured: 104447 against 104448 in "Control").
constexpr std::int32_t kLoopAlignmentTicks = 2;

[[nodiscard]] bool loopAligned(const ConkerPatternLoop& loop, std::int32_t start, std::int32_t horizon) {
  const std::int32_t period = loop.period();
  if (period <= 0) return false;
  const std::int32_t remainder = (horizon - start) % period;
  return remainder <= kLoopAlignmentTicks || period - remainder <= kLoopAlignmentTicks;
}

}  // namespace

Result<ConkerSequence> expandConkerLoops(std::span<const std::uint8_t> sequence, ConkerLoopFacts* factsOut,
                                         ConkerSequenceLayout layout) {
  ConkerLoopFacts facts;
  const auto finish = [&facts, factsOut]() {
    if (factsOut != nullptr) *factsOut = facts;
  };
  SequenceHeader header;
  Result<ConkerSequence> headerError;
  if (!readSequenceHeader(sequence, layout, &header, &headerError)) return headerError;
  const int trackCount = static_cast<int>(header.offsets.size());

  // ---- 1. every track's first pass ---------------------------------------------------------------------
  std::vector<ConkerPlayedTrack> played(static_cast<std::size_t>(trackCount));
  for (int i = 0; i < trackCount; ++i) {
    if (header.offsets[static_cast<std::size_t>(i)] == 0) continue;
    auto walk = playConkerTrack(sequence, i, 2000000, layout);
    if (!walk.ok()) {
      finish();
      Result<ConkerSequence> refused;
      refused.error = walk.error;
      return refused;
    }
    played[static_cast<std::size_t>(i)] = std::move(walk.value);
  }

  // ---- 2. the horizon and the loop start ----------------------------------------------------------------
  std::int32_t horizon = -1;
  for (int i = 0; i < trackCount; ++i) {
    const ConkerPlayedTrack& track = played[static_cast<std::size_t>(i)];
    if (header.offsets[static_cast<std::size_t>(i)] != 0 && track.loops) {
      horizon = std::max(horizon, track.loop.endTick);
    }
  }
  facts.hasSongLoop = horizon >= 0;
  std::int32_t loopStart = 0;
  if (facts.hasSongLoop) {
    // The candidates are the outermost tracks' section starts; the one that aligns the most periods wins,
    // and the earliest wins a tie (the shorter the intro, the more of the song is its loop).
    std::vector<std::int32_t> candidates;
    for (int i = 0; i < trackCount; ++i) {
      const ConkerPlayedTrack& track = played[static_cast<std::size_t>(i)];
      if (track.loops && track.loop.endTick == horizon && track.loop.period() > 0 &&
          std::find(candidates.begin(), candidates.end(), track.loop.startTick) == candidates.end()) {
        candidates.push_back(track.loop.startTick);
      }
    }
    std::sort(candidates.begin(), candidates.end());
    int best = -1;
    for (const std::int32_t candidate : candidates) {
      int score = 0;
      for (int i = 0; i < trackCount; ++i) {
        const ConkerPlayedTrack& track = played[static_cast<std::size_t>(i)];
        if (track.loops && loopAligned(track.loop, candidate, horizon)) ++score;
      }
      if (score > best) {
        best = score;
        loopStart = candidate;
      }
    }
  }
  facts.loopStartTick = facts.hasSongLoop ? loopStart : -1;
  facts.loopEndTick = horizon;
  const std::int32_t introEnd = facts.hasSongLoop ? loopStart : std::numeric_limits<std::int32_t>::max();

  // ---- 3. the timeline ----------------------------------------------------------------------------------
  ConkerSequence expanded;
  expanded.division = static_cast<std::int32_t>(header.division);
  expanded.tracks.resize(static_cast<std::size_t>(trackCount));
  int degenerateLoops = 0;
  for (int i = 0; i < trackCount; ++i) {
    if (header.offsets[static_cast<std::size_t>(i)] == 0) continue;
    const ConkerPlayedTrack& first = played[static_cast<std::size_t>(i)];
    ConkerTrack& track = expanded.tracks[static_cast<std::size_t>(i)];
    track.index = i;
    track.startOffset = header.offsets[static_cast<std::size_t>(i)];
    track.backReferences = first.backReferences;
    ++expanded.activeTracks;
    facts.finitePasses += first.finitePasses;
    std::int32_t endTick = 0;
    const auto push = [&track, &endTick](ConkerEvent event) {
      if (track.events.empty()) track.startTick = event.tick;
      endTick = std::max(endTick, event.tick);
      track.events.push_back(event);
    };
    // THE FIRST PASS is every event the engine plays before the song loop starts: the walk's events (up to
    // the section's own start, `s`) and the section's FIRST play (`s..e`, kept as `loop.pattern` with
    // section-relative ticks). A linear decode reads both in place, so both are the count `linearNotes` means.
    // Everything at/after the song loop start (`S`) plays once in the engine and is replaced by the steady
    // state, so it is COUNTED in the facts and never pushed.
    const auto pushFirstPass = [&](const ConkerEvent& event, std::int32_t tick, bool fromPreLoop) {
      if (event.kind == ConkerEventKind::NoteOn) ++facts.linearNotes;
      // Non-note setup events (such as Ch 0's opening Tempo at tick 0 before `FF 2E LoopStart`, or another
      // looping track's pre-loop `ProgramChange` at tick 1 when the earliest song loop starts at tick 0) sit
      // outside the loop pattern and must survive into the expanded timeline clamped to `introEnd`.
      if (tick < introEnd ||
          (fromPreLoop && event.kind != ConkerEventKind::NoteOn &&
           (tick == introEnd || first.loops))) {
        ConkerEvent copy = event;
        copy.tick = std::min(tick, introEnd);
        push(copy);
      } else if (first.loops) {
        // A LOOPING TRACK's first-pass event inside [S,H): the steady state's cycle reproduces that tick.
        // (A one-shot track's tail is NOT this: it is counted by the else branch below, which owns the whole
        // class and would otherwise count the same events twice.)
        ++facts.onceOnlyEvents;
        if (event.kind == ConkerEventKind::NoteOn) ++facts.onceOnlyNotes;
      }
    };
    for (const ConkerEvent& event : first.events) pushFirstPass(event, event.tick, true);
    if (first.loops) {
      for (const ConkerEvent& patternEvent : first.loop.pattern) {
        pushFirstPass(patternEvent, first.loop.startTick + patternEvent.tick, false);
      }
    }
    if (first.loops) {
      ++facts.patternTracks;
      const ConkerPatternLoop& loop = first.loop;
      const std::int32_t period = loop.period();
      if (period <= 0) {
        ++degenerateLoops;
      } else {
        if (!loopAligned(loop, loopStart, horizon)) ++facts.misalignedTracks;
        // THE CYCLES are anchored at the engine's own section start, from the first cycle boundary AT/after
        // the song loop start to the one before the horizon: the model's loop begins on a cycle boundary, so
        // a cycle that straddles `S` belongs to the first pass (its events < S are pushed above, its events
        // >= S are the ones the steady state would have to start mid-cycle - the reference implementation's
        // own law, `ge_expand.py`'s `k0`). `k0` is ceil((S - s) / period) for either sign of S - s.
        std::int32_t k = loopStart >= loop.startTick
                             ? (loopStart - loop.startTick) / period
                             : -((loop.startTick - loopStart + period - 1) / period);
        std::int32_t cycles = 0;
        for (;; ++k) {
          const std::int64_t base = static_cast<std::int64_t>(loop.startTick) +
                                    static_cast<std::int64_t>(k) * static_cast<std::int64_t>(period);
          if (base >= horizon) break;
          for (const ConkerEvent& patternEvent : loop.pattern) {
            const std::int64_t at = base + static_cast<std::int64_t>(patternEvent.tick);
            if (at < loopStart || at >= horizon) continue;
            ConkerEvent event = patternEvent;
            event.tick = static_cast<std::int32_t>(at);
            push(event);
          }
          ++cycles;
        }
        facts.patternCycles += cycles;
      }
      track.endTick = horizon;
      track.reachedEnd = true;
      // THE SONG LOOP is stated on every track that keeps playing through it, IN TICK ORDER: the mapper reads
      // the first LoopStart/LoopEnd pair as the song loop, and a model track whose events are out of tick
      // order would put the marker at the wrong place in the stream. The intro events are all < S, so the
      // start marker goes before the first event at/after S; the end marker goes last (H is the horizon).
      ConkerEvent start;
      start.kind = ConkerEventKind::LoopStart;
      start.tick = loopStart;
      const auto at = std::find_if(track.events.begin(), track.events.end(), [loopStart](const ConkerEvent& event) {
        return event.tick >= loopStart;
      });
      track.events.insert(at, start);
      ConkerEvent end;
      end.kind = ConkerEventKind::LoopEnd;
      end.tick = horizon;
      push(end);
      ++expanded.loopStarts;
      ++expanded.loopEnds;
    } else {
      // A track that ends stays silent for the rest of the loop; its tail past the loop start is COUNTED, never
      // silently dropped: the engine plays it once and the steady state replaces it.
      int droppedNotes = 0;
      int droppedEvents = 0;
      for (const ConkerEvent& event : first.events) {
        if (event.tick < introEnd) continue;
        ++droppedEvents;
        if (event.kind == ConkerEventKind::NoteOn) ++droppedNotes;
      }
      if (droppedEvents > 0) {
        ++facts.oneShotTailTracks;
        facts.oneShotTailNotes += droppedNotes;
      }
      track.endTick = std::max(endTick, std::min(first.endTick, introEnd));
      track.reachedEnd = first.reachedEnd;
    }
    const auto noteCount = static_cast<int>(std::count_if(track.events.begin(), track.events.end(),
                                                          [](const ConkerEvent& event) {
                                                            return event.kind == ConkerEventKind::NoteOn;
                                                          }));
    expanded.notes += noteCount;
    facts.playedNotes += noteCount;
    expanded.tempos += static_cast<int>(std::count_if(track.events.begin(), track.events.end(),
                                                      [](const ConkerEvent& event) {
                                                        return event.kind == ConkerEventKind::Tempo;
                                                      }));
    expanded.lengthTicks = std::max(expanded.lengthTicks, track.endTick);
  }
  if (expanded.activeTracks == 0) {
    finish();
    return fail<ConkerSequence>(Code::NoSequence, "every track offset is zero: the sequence is empty");
  }
  if (facts.finitePasses > 0) {
    facts.diagnostics.push_back("loops: " + std::to_string(facts.finitePasses) +
                                " counted-loop pass(es) expanded (the linear stream lacks them)");
  }
  if (facts.hasSongLoop) {
    std::string line = "loops: " + std::to_string(facts.patternTracks) + " track(s) loop forever; song loop " +
                       std::to_string(loopStart) + ".." + std::to_string(horizon) + " with " +
                       std::to_string(facts.patternCycles) + " pattern cycle(s) unrolled";
    if (facts.misalignedTracks > 0) {
      line += "; " + std::to_string(facts.misalignedTracks) +
              " pattern period(s) do not divide it, so those tracks restart at the loop point";
    }
    if (degenerateLoops > 0) line += "; " + std::to_string(degenerateLoops) + " zero-length loop(s) ignored";
    facts.diagnostics.push_back(std::move(line));
  } else {
    facts.diagnostics.push_back("loops: no track loops; the song plays once");
  }
  if (facts.onceOnlyEvents > 0) {
    facts.diagnostics.push_back("loops: " + std::to_string(facts.onceOnlyEvents) + " event(s) (" +
                                std::to_string(facts.onceOnlyNotes) +
                                " note(s)) play once inside the song loop in the engine and are replaced by "
                                "the loop's steady state");
  }
  if (facts.oneShotTailTracks > 0) {
    facts.diagnostics.push_back("loops: " + std::to_string(facts.oneShotTailTracks) +
                                " one-shot track(s) run past the song loop start; " +
                                std::to_string(facts.oneShotTailNotes) +
                                " note(s) of their tail play once in the engine and go silent at the loop");
  }
  finish();
  return Result<ConkerSequence>{std::move(expanded), Error{}};
}

// =================================================================================================
// The B1 sound bank
// =================================================================================================
// =================================================================================================

namespace {

constexpr std::size_t kMaxDiagnostics = 40;
constexpr std::uint32_t kBanjoTooieInstStride = 18u;
constexpr std::uint32_t kBanjoTooieSoundStride = 216u;

Result<ConkerBank> parseBanjoTooieFlatBank(std::span<const std::uint8_t> control,
                                           std::span<const std::uint8_t> samples) {
  if (control.size() < 8u) {
    return fail<ConkerBank>(Code::TooSmall, "the Banjo-Tooie bank control blob is shorter than 8 bytes");
  }
  int instCount = 0;
  int pad = 0;
  std::int32_t sampleRate = 0;
  (void)readU16(control, 0, &instCount);
  (void)readU16(control, 2, &pad);
  (void)readI32(control, 4, &sampleRate);
  if (instCount <= 0 || instCount > 512 || pad != 0) {
    return fail<ConkerBank>(Code::CorruptHeader,
                            "Banjo-Tooie bank header is invalid (instCount=" + std::to_string(instCount) +
                                ", pad=" + std::to_string(pad) + ")");
  }
  if (sampleRate < 8000 || sampleRate > 48000) {
    return fail<ConkerBank>(Code::CorruptHeader,
                            "Banjo-Tooie bank declares invalid sample rate " + std::to_string(sampleRate));
  }
  const std::uint64_t instTableEnd = 8ull + static_cast<std::uint64_t>(instCount) * kBanjoTooieInstStride;
  const std::uint64_t soundsStart = (instTableEnd + 3ull) & ~3ull;
  if (soundsStart > control.size()) {
    return fail<ConkerBank>(Code::CorruptHeader,
                            "Banjo-Tooie bank instrument table leaves the control blob");
  }
  ConkerBank bank;
  bank.revision = static_cast<int>(kConkerBankMagic);
  bank.sampleRate = sampleRate;
  const auto note = [&bank](std::string text) {
    if (bank.diagnostics.size() < kMaxDiagnostics) bank.diagnostics.push_back(std::move(text));
  };

  std::uint32_t totalSounds = 0;
  struct RawInstRange {
    int firstSound = 0;
    int soundCount = 0;
  };
  std::vector<RawInstRange> instRanges(static_cast<std::size_t>(instCount));
  bank.instruments.reserve(static_cast<std::size_t>(instCount));
  for (int i = 0; i < instCount; ++i) {
    const std::uint64_t at = 8ull + static_cast<std::uint64_t>(i) * kBanjoTooieInstStride;
    ConkerInstrument inst;
    inst.index = i;
    inst.present = true;
    inst.inControl = true;
    inst.offset = static_cast<std::uint32_t>(at);
    (void)readU8(control, at + 0, &inst.volume);
    (void)readU8(control, at + 1, &inst.pan);
    (void)readU8(control, at + 2, &inst.priority);
    (void)readU8(control, at + 3, &inst.flags);
    for (int k = 0; k < 4; ++k) {
      (void)readU8(control, at + 4 + static_cast<std::uint64_t>(k), &inst.tremolo[static_cast<std::size_t>(k)]);
      (void)readU8(control, at + 8 + static_cast<std::uint64_t>(k), &inst.vibrato[static_cast<std::size_t>(k)]);
    }
    int soundCount = 0;
    int firstSound = 0;
    (void)readI16(control, at + 12, &inst.bendRange);
    (void)readU16(control, at + 14, &soundCount);
    (void)readU16(control, at + 16, &firstSound);
    if (soundCount == 0) {
      inst.present = false;
      ++bank.nullInstruments;
    } else {
      const std::uint32_t end = static_cast<std::uint32_t>(firstSound) + static_cast<std::uint32_t>(soundCount);
      totalSounds = std::max(totalSounds, end);
      inst.sounds.reserve(static_cast<std::size_t>(soundCount));
      for (int s = 0; s < soundCount; ++s) inst.sounds.push_back(firstSound + s);
    }
    instRanges[static_cast<std::size_t>(i)] = {firstSound, soundCount};
    bank.instruments.push_back(std::move(inst));
  }
  if (totalSounds == 0 ||
      soundsStart + static_cast<std::uint64_t>(totalSounds) * kBanjoTooieSoundStride > control.size()) {
    return fail<ConkerBank>(Code::CorruptHeader,
                            "Banjo-Tooie bank sound array (" + std::to_string(totalSounds) +
                                " record(s)) does not fit in the control blob");
  }

  bank.sounds.reserve(totalSounds);
  bank.envelopes.reserve(totalSounds);
  bank.keyMaps.reserve(totalSounds);
  bank.waves.reserve(totalSounds);
  for (std::uint32_t s = 0; s < totalSounds; ++s) {
    const std::uint64_t at = soundsStart + static_cast<std::uint64_t>(s) * kBanjoTooieSoundStride;
    ConkerEnvelope envelope;
    (void)readI32(control, at + 0x00, &envelope.attackTime);
    (void)readI32(control, at + 0x04, &envelope.decayTime);
    (void)readI32(control, at + 0x08, &envelope.releaseTime);
    (void)readU8(control, at + 0x0C, &envelope.attackVolume);
    (void)readU8(control, at + 0x0D, &envelope.decayVolume);
    const int envIdx = static_cast<int>(bank.envelopes.size());
    bank.envelopes.push_back(envelope);

    ConkerKeyMap keyMap;
    int detune = 0;
    (void)readU8(control, at + 0x10, &keyMap.velocityMin);
    (void)readU8(control, at + 0x11, &keyMap.velocityMax);
    (void)readU8(control, at + 0x12, &keyMap.keyMin);
    (void)readU8(control, at + 0x13, &keyMap.keyMax);
    (void)readU8(control, at + 0x14, &keyMap.keyBase);
    (void)readU8(control, at + 0x15, &detune);
    keyMap.detune = detune >= 0x80 ? detune - 0x100 : detune;
    const int kmIdx = static_cast<int>(bank.keyMaps.size());
    bank.keyMaps.push_back(keyMap);

    ConkerWaveTable wave;
    std::uint32_t sampleOffset = 0;
    std::int32_t sampleBytes = 0;
    std::uint32_t loopStart = 0;
    std::uint32_t loopEnd = 0;
    std::int32_t loopCount = 0;
    std::int32_t order = 0;
    std::int32_t npredictors = 0;
    (void)readU32(control, at + 0x18, &sampleOffset);
    (void)readI32(control, at + 0x1C, &sampleBytes);
    (void)readU32(control, at + 0x20, &loopStart);
    (void)readU32(control, at + 0x24, &loopEnd);
    (void)readI32(control, at + 0x28, &loopCount);
    (void)readI32(control, at + 0x4C, &order);
    (void)readI32(control, at + 0xD0, &npredictors);

    wave.sampleOffset = sampleOffset;
    wave.sampleBytes = sampleBytes;
    wave.payloadOffset = sampleOffset;
    wave.payloadBytes = sampleBytes;
    wave.type = 0;
    wave.plainOffsets = true;
    wave.seedLoopState = true;
    wave.clampPredictor = true;

    const bool spanOk = sampleBytes > 0 && static_cast<std::uint64_t>(sampleOffset) +
                                               static_cast<std::uint64_t>(sampleBytes) <=
                                           samples.size();
    if (!spanOk) {
      ++bank.parseErrors;
      note("sound " + std::to_string(s) + ": wave span " + hex(sampleOffset) + "+" +
           std::to_string(sampleBytes) + " outside the " + std::to_string(samples.size()) + "-byte sample blob");
    } else {
      wave.vadpcmFrames = static_cast<std::uint32_t>(sampleBytes) / 9u;
      wave.vadpcmSamples = wave.vadpcmFrames * 16u;
    }
    if (order >= 1 && order <= 8 && npredictors >= 1 && npredictors <= 8 &&
        static_cast<std::size_t>(order) * static_cast<std::size_t>(npredictors) * 8u <= 64u) {
      ConkerBook book;
      book.order = order;
      book.npredictors = npredictors;
      const std::size_t coefCount =
          static_cast<std::size_t>(order) * static_cast<std::size_t>(npredictors) * 8u;
      book.coefficients.reserve(coefCount);
      for (std::size_t c = 0; c < coefCount; ++c) {
        int coef = 0;
        (void)readI16(control, at + 0x50 + 2ull * c, &coef);
        book.coefficients.push_back(static_cast<std::int16_t>(coef));
      }
      wave.hasBook = true;
      wave.book = std::move(book);
    } else {
      ++bank.parseErrors;
      note("sound " + std::to_string(s) + ": invalid VADPCM book order=" + std::to_string(order) +
           " npredictors=" + std::to_string(npredictors));
    }
    if (loopCount != 0) {
      ConkerLoop loop;
      loop.start = loopStart;
      loop.end = loopEnd;
      loop.count = static_cast<std::uint32_t>(loopCount);
      for (std::size_t st = 0; st < loop.state.size(); ++st) {
        int val = 0;
        (void)readI16(control, at + 0x2C + 2ull * st, &val);
        loop.state[st] = static_cast<std::int16_t>(val);
      }
      wave.hasLoop = true;
      wave.loop = loop;
      if (spanOk && (loop.end > wave.vadpcmSamples || loop.start > loop.end)) {
        ++bank.loopSpanAnomalies;
        if (bank.loopSpanAnomalies <= 4) {
          note("sound " + std::to_string(s) + ": loop [" + std::to_string(loop.start) + "," +
               std::to_string(loop.end) + ") is outside the decoded " + std::to_string(wave.vadpcmSamples) +
               " samples");
        }
      }
    }
    const int waveIdx = static_cast<int>(bank.waves.size());
    bank.waves.push_back(std::move(wave));

    ConkerSound sound;
    sound.index = static_cast<int>(s);
    sound.soundInInstrument = static_cast<int>(s);
    sound.envelope = envIdx;
    sound.keyMap = kmIdx;
    sound.wave = waveIdx;
    sound.soundOffset = static_cast<int>(at);
    (void)readU8(control, at + 0xD4, &sound.samplePan);
    (void)readU8(control, at + 0xD5, &sound.sampleVolume);
    bank.sounds.push_back(std::move(sound));
  }
  for (int i = 0; i < instCount; ++i) {
    const RawInstRange& r = instRanges[static_cast<std::size_t>(i)];
    for (int k = 0; k < r.soundCount; ++k) {
      ConkerSound& snd = bank.sounds[static_cast<std::size_t>(r.firstSound + k)];
      snd.instrument = i;
      snd.soundInInstrument = k;
    }
  }
  if (bank.diagnostics.size() == kMaxDiagnostics) {
    bank.diagnostics.push_back("... further bank parse diagnostics were truncated");
  }
  return Result<ConkerBank>{std::move(bank), Error{}};
}

}  // namespace

Result<ConkerBank> parseConkerBank(std::span<const std::uint8_t> control,
                                   std::span<const std::uint8_t> external,
                                   std::span<const std::uint8_t> samples,
                                   ConkerBankPointers pointers) {
  if (pointers == ConkerBankPointers::BanjoTooieFlat) {
    if (external.data() != control.data()) {
      return fail<ConkerBank>(Code::UnsupportedValue,
                              "a Banjo-Tooie flat bank file is one blob: pass the same control span as the external one");
    }
    return parseBanjoTooieFlatBank(control, samples);
  }
  // THE POINTER LAW. `PlainOffsets`/`PlainOffsetsDirect`/`PlainOffsetsAtBase` read the SDK's own bank file:
  // every pointer is file-relative, so the one control blob is the external blob too and every record base
  // is zero.
  const bool plain = (pointers == ConkerBankPointers::PlainOffsets ||
                      pointers == ConkerBankPointers::PlainOffsetsDirect ||
                      pointers == ConkerBankPointers::PlainOffsetsAtBase);
  if (plain && external.data() != control.data()) {
    return fail<ConkerBank>(Code::UnsupportedValue,
                            "a plain-offset bank file is one blob: pass the same control span as the external one");
  }
  if (control.size() < 8) {
    return fail<ConkerBank>(Code::TooSmall, "the bank control blob is shorter than its header");
  }
  int revision = 0;
  int bankCount = 0;
  if (!readI16(control, 0, &revision) || !readI16(control, 2, &bankCount)) {
    return fail<ConkerBank>(Code::TooSmall, "the bank control header is truncated");
  }
  if (revision != static_cast<int>(kConkerBankMagic)) {
    return fail<ConkerBank>(
        Code::BadSignature,
        "not a B1 bank file (revision " + hex(static_cast<std::uint32_t>(revision & 0xFFFF)) + ")");
  }
  if (bankCount <= 0) {
    return fail<ConkerBank>(Code::CorruptHeader,
                            "the bank file declares " + std::to_string(bankCount) + " bank(s)");
  }
  if (4ull + 4ull * static_cast<std::uint64_t>(bankCount) > control.size()) {
    return fail<ConkerBank>(Code::CorruptHeader, "the bank offset table does not fit in the control blob");
  }

  ConkerBank bank;
  bank.revision = revision;
  const auto note = [&bank](std::string text) {
    if (bank.diagnostics.size() < kMaxDiagnostics) bank.diagnostics.push_back(std::move(text));
  };

  for (int b = 0; b < bankCount; ++b) {
    std::uint32_t bankOffset = 0;
    if (!readU32(control, 4ull + 4ull * static_cast<std::uint64_t>(b), &bankOffset)) {
      return fail<ConkerBank>(Code::CorruptHeader, "bank record " + std::to_string(b) + " is truncated");
    }
    int instCount = 0;
    int flags = 0;
    std::int32_t sampleRate = 0;
    std::uint32_t percussion = 0;
    if (!readI16(control, bankOffset, &instCount) || !readU8(control, bankOffset + 2, &flags) ||
        !readI32(control, bankOffset + 4, &sampleRate) || !readU32(control, bankOffset + 8, &percussion)) {
      return fail<ConkerBank>(Code::CorruptHeader,
                              "bank record " + std::to_string(b) + " at " + hex(bankOffset) +
                                  " leaves the control blob");
    }
    if (instCount < 0) {
      return fail<ConkerBank>(Code::CorruptHeader,
                              "bank " + std::to_string(b) + " declares " + std::to_string(instCount) +
                                  " instruments");
    }
    bank.sampleRate = sampleRate;
    bank.percussion = static_cast<int>(percussion);
    if (4ull * static_cast<std::uint64_t>(instCount) + bankOffset + 12ull > control.size()) {
      return fail<ConkerBank>(Code::CorruptHeader,
                              "bank " + std::to_string(b) + "'s instrument pointer table leaves the control blob");
    }
    for (int i = 0; i < instCount; ++i) {
      std::uint32_t raw = 0;
      if (!readU32(control, bankOffset + 12ull + 4ull * static_cast<std::uint64_t>(i), &raw)) {
        return fail<ConkerBank>(Code::CorruptHeader, "instrument pointer " + std::to_string(i) + " is truncated");
      }
      ConkerInstrument instrument;
      instrument.index = i;
      if (plain) {
        // The SDK's file: a plain offset for EVERY instrument, 0 = a null instrument the engine mutes.
        if (raw == 0) {
          ++bank.nullInstruments;
          bank.instruments.push_back(std::move(instrument));
          continue;
        }
        instrument.inControl = true;
        instrument.offset = raw;
      } else if (i == 0) {
        // Instrument 0 lives in the CONTROL blob at a plain file offset.
        instrument.inControl = true;
        instrument.offset = raw;
      } else if (raw == 0) {
        ++bank.nullInstruments;
        bank.instruments.push_back(std::move(instrument));
        continue;
      } else {
        instrument.offset = (raw >> 5) & ~7u;
        instrument.tag = static_cast<int>(raw & 0x1Fu);
      }
      const std::span<const std::uint8_t> source = instrument.inControl ? control : external;
      if (instrument.offset + 16 > source.size()) {
        ++bank.parseErrors;
        note("instrument " + std::to_string(i) + ": record offset " + hex(instrument.offset) +
             " leaves the " + (instrument.inControl ? "control" : "external") + " blob");
        bank.instruments.push_back(std::move(instrument));
        continue;
      }
      int volume = 0;
      int pan = 0;
      int priority = 0;
      int instFlags = 0;
      (void)readU8(source, instrument.offset, &volume);
      (void)readU8(source, instrument.offset + 1, &pan);
      (void)readU8(source, instrument.offset + 2, &priority);
      (void)readU8(source, instrument.offset + 3, &instFlags);
      for (int k = 0; k < 4; ++k) {
        (void)readU8(source, instrument.offset + 4 + static_cast<std::uint64_t>(k),
                     &instrument.tremolo[static_cast<std::size_t>(k)]);
        (void)readU8(source, instrument.offset + 8 + static_cast<std::uint64_t>(k),
                     &instrument.vibrato[static_cast<std::size_t>(k)]);
      }
      int bendRange = 200;
      int soundCount = 0;
      (void)readI16(source, instrument.offset + 12, &bendRange);
      (void)readI16(source, instrument.offset + 14, &soundCount);
      instrument.present = true;
      instrument.volume = volume;
      instrument.pan = pan;
      instrument.priority = priority;
      instrument.flags = instFlags;
      instrument.bendRange = bendRange;
      if (soundCount < 0 || instrument.offset + 16 + 4ull * static_cast<std::uint64_t>(soundCount) >
                                source.size()) {
        ++bank.parseErrors;
        note("instrument " + std::to_string(i) + ": sound count " + std::to_string(soundCount) +
             " does not fit its blob");
        bank.instruments.push_back(std::move(instrument));
        continue;
      }
      for (int s = 0; s < soundCount; ++s) {
        std::uint32_t soundRaw = 0;
        if (!readU32(source, instrument.offset + 16ull + 4ull * static_cast<std::uint64_t>(s), &soundRaw)) {
          ++bank.parseErrors;
          break;
        }
        ConkerSound sound;
        sound.instrument = i;
        sound.soundInInstrument = s;
        // The inner pointer base: instrument 0's sounds are ENCODED into the external blob and their own
        // records are SOUND-relative; every other instrument's sounds and their records are
        // INSTRUMENT-relative (`conker.h`, measured corpus). A plain file has ONE base: the file's start.
        std::uint32_t ownBase = 0;
        if (plain) {
          sound.soundOffset = static_cast<int>(soundRaw);
        } else if (i == 0) {
          sound.tag = static_cast<int>(soundRaw & 0x1Fu);
          sound.soundOffset = static_cast<int>((soundRaw >> 5) & ~7u);
          ownBase = static_cast<std::uint32_t>(sound.soundOffset);
        } else {
          sound.soundOffset = static_cast<int>(instrument.offset + soundRaw);
          ownBase = instrument.offset;
        }
        const std::uint64_t soundAt = static_cast<std::uint64_t>(sound.soundOffset);
        if (soundAt + 16 > external.size()) {
          ++bank.parseErrors;
          note("instrument " + std::to_string(i) + " sound " + std::to_string(s) + ": record offset " +
               hex(soundAt) + " leaves the external blob");
          continue;
        }
        std::uint32_t envelopeOffset = 0;
        std::uint32_t keyMapOffset = 0;
        std::uint32_t waveOffset = 0;
        (void)readU32(external, soundAt, &envelopeOffset);
        (void)readU32(external, soundAt + 4, &keyMapOffset);
        (void)readU32(external, soundAt + 8, &waveOffset);
        int samplePan = 0;
        int sampleVolume = 0;
        int soundFlags = 0;
        (void)readU8(external, soundAt + 12, &samplePan);
        (void)readU8(external, soundAt + 13, &sampleVolume);
        (void)readU8(external, soundAt + 14, &soundFlags);
        sound.samplePan = samplePan;
        sound.sampleVolume = sampleVolume;
        sound.flags = soundFlags;
        sound.index = static_cast<int>(bank.sounds.size());

        // Envelope: 16 bytes of microseconds + two 0..127 volumes.
        const std::uint64_t envelopeAt = static_cast<std::uint64_t>(ownBase) + envelopeOffset;
        if (envelopeAt + 16 <= external.size()) {
          ConkerEnvelope envelope;
          (void)readI32(external, envelopeAt, &envelope.attackTime);
          (void)readI32(external, envelopeAt + 4, &envelope.decayTime);
          (void)readI32(external, envelopeAt + 8, &envelope.releaseTime);
          (void)readU8(external, envelopeAt + 12, &envelope.attackVolume);
          (void)readU8(external, envelopeAt + 13, &envelope.decayVolume);
          sound.envelope = static_cast<int>(bank.envelopes.size());
          bank.envelopes.push_back(envelope);
        } else {
          ++bank.parseErrors;
          note("sound " + std::to_string(sound.index) + ": envelope leaves the external blob");
        }

        // Key map: 8 bytes.
        const std::uint64_t keyMapAt = static_cast<std::uint64_t>(ownBase) + keyMapOffset;
        if (keyMapAt + 8 <= external.size()) {
          ConkerKeyMap keyMap;
          int velocityMin = 0;
          int velocityMax = 0;
          int keyMin = 0;
          int keyMax = 0;
          int keyBase = 0;
          int detune = 0;
          (void)readU8(external, keyMapAt, &velocityMin);
          (void)readU8(external, keyMapAt + 1, &velocityMax);
          (void)readU8(external, keyMapAt + 2, &keyMin);
          (void)readU8(external, keyMapAt + 3, &keyMax);
          (void)readU8(external, keyMapAt + 4, &keyBase);
          (void)readU8(external, keyMapAt + 5, &detune);
          keyMap.velocityMin = velocityMin;
          keyMap.velocityMax = velocityMax;
          keyMap.keyMin = keyMin;
          keyMap.keyMax = keyMax;
          keyMap.keyBase = keyBase;
          keyMap.detune = detune >= 0x80 ? detune - 0x100 : detune;
          sound.keyMap = static_cast<int>(bank.keyMaps.size());
          bank.keyMaps.push_back(keyMap);
        } else {
          ++bank.parseErrors;
          note("sound " + std::to_string(sound.index) + ": key map leaves the external blob");
        }

        // Wavetable: 24 bytes, plus the loop and book records it names.
        const std::uint64_t waveAt = static_cast<std::uint64_t>(ownBase) + waveOffset;
        if (waveAt + 24 <= external.size()) {
          ConkerWaveTable wave;
          std::uint32_t sampleOffset = 0;
          std::int32_t sampleBytes = 0;
          int type = 0;
          int waveFlags = 0;
          int useFlag = 0;
          std::uint32_t loopOffset = 0;
          std::uint32_t bookOffset = 0;
          std::uint32_t field14 = 0;
          (void)readU32(external, waveAt, &sampleOffset);
          (void)readI32(external, waveAt + 4, &sampleBytes);
          (void)readU8(external, waveAt + 8, &type);
          (void)readU8(external, waveAt + 9, &waveFlags);
          (void)readU8(external, waveAt + 10, &useFlag);
          (void)readU32(external, waveAt + 12, &loopOffset);
          (void)readU32(external, waveAt + 16, &bookOffset);
          (void)readU32(external, waveAt + 20, &field14);
          wave.sampleOffset = sampleOffset;
          wave.sampleBytes = sampleBytes;
          wave.type = type;
          wave.flags = waveFlags;
          wave.useFlag = useFlag;
          wave.field14 = field14;
          // THE SDK'S BANK FILE PHRASES AN ADPCM WAVE'S FRAME STREAM 7 BYTES LATE (`conker.h`'s `payloadOffset`
          // says how that was measured). A RAW16 WAVE IS NOT SHIFTED - its data starts exactly at `base`, and
          // that is visible in the bytes: GoldenEye's raw16 wave is a clean attack and a ramp at +0 and noise at
          // +7. Conker's Rare-encoded file shifts neither.
          wave.plainOffsets = plain;
          const bool hasPrefix7 = (pointers == ConkerBankPointers::PlainOffsets && type == 0);
          const std::uint32_t prefix = hasPrefix7 ? kPlainBankWavePrefixBytes : 0u;
          wave.payloadOffset = sampleOffset + prefix;
          wave.payloadBytes = static_cast<std::int32_t>(std::max<std::int64_t>(
              0, static_cast<std::int64_t>(sampleBytes) - static_cast<std::int64_t>(prefix)));
          wave.seedLoopState = (pointers != ConkerBankPointers::PlainOffsets &&
                                pointers != ConkerBankPointers::PlainOffsetsAtBase);
          wave.clampPredictor = plain;
          const bool spanOk = sampleBytes > 0 && static_cast<std::uint64_t>(sampleOffset) +
                                                     static_cast<std::uint64_t>(sampleBytes) <=
                                                 samples.size();
          if (!spanOk) {
            ++bank.parseErrors;
            note("sound " + std::to_string(sound.index) + ": wave span " + hex(sampleOffset) + "+" +
                 std::to_string(sampleBytes) + " outside the " + std::to_string(samples.size()) +
                 "-byte sample blob");
          } else {
            wave.vadpcmFrames = static_cast<std::uint32_t>(wave.payloadBytes) / 9u;
            wave.vadpcmSamples = wave.vadpcmFrames * 16u;
          }
          if (bookOffset != 0) {
            const std::uint64_t bookAt = static_cast<std::uint64_t>(ownBase) + bookOffset;
            int order = 0;
            int npredictors = 0;
            if (bookAt + 8 <= external.size() && readI32(external, bookAt, &order) &&
                readI32(external, bookAt + 4, &npredictors) && order >= 1 && order <= 8 &&
                npredictors >= 1 && npredictors <= 8 &&
                bookAt + 8 + 2ull * static_cast<std::uint64_t>(order) *
                                   static_cast<std::uint64_t>(npredictors) * 8ull <=
                    external.size()) {
              ConkerBook book;
              book.order = order;
              book.npredictors = npredictors;
              const std::size_t count = static_cast<std::size_t>(order) * 8u *
                                        static_cast<std::size_t>(npredictors);
              book.coefficients.reserve(count);
              for (std::size_t c = 0; c < count; ++c) {
                int coefficient = 0;
                (void)readI16(external, bookAt + 8 + 2ull * c, &coefficient);
                book.coefficients.push_back(static_cast<std::int16_t>(coefficient));
              }
              wave.hasBook = true;
              wave.book = std::move(book);
            } else {
              ++bank.parseErrors;
              note("sound " + std::to_string(sound.index) + ": book at " + hex(bookAt) +
                   " is unreadable (order/npredictors outside 1..8)");
            }
          }
          if (loopOffset != 0) {
            const std::uint64_t loopAt = static_cast<std::uint64_t>(ownBase) + loopOffset;
            if (loopAt + 44 <= external.size()) {
              ConkerLoop loop;
              (void)readU32(external, loopAt, &loop.start);
              (void)readU32(external, loopAt + 4, &loop.end);
              (void)readU32(external, loopAt + 8, &loop.count);
              for (std::size_t st = 0; st < loop.state.size(); ++st) {
                int value = 0;
                (void)readI16(external, loopAt + 12 + 2ull * st, &value);
                loop.state[st] = static_cast<std::int16_t>(value);
              }
              wave.hasLoop = true;
              wave.loop = loop;
              // THE ONE MEASURED ANOMALY (`conker.h`): sound 928's loop end is past the payload's
              // whole-frame length. Reported, not repaired - the builder clamps at use time.
              if (spanOk && (loop.end > wave.vadpcmSamples || loop.start > loop.end)) {
                ++bank.loopSpanAnomalies;
                if (bank.loopSpanAnomalies <= 4) {
                  note("sound " + std::to_string(sound.index) + ": loop [" + std::to_string(loop.start) +
                       "," + std::to_string(loop.end) + ") is outside the decoded " +
                       std::to_string(wave.vadpcmSamples) + " samples");
                }
              }
            } else {
              ++bank.parseErrors;
              note("sound " + std::to_string(sound.index) + ": loop record leaves the external blob");
            }
          }
          sound.wave = static_cast<int>(bank.waves.size());
          bank.waves.push_back(std::move(wave));
        } else {
          ++bank.parseErrors;
          note("sound " + std::to_string(sound.index) + ": wavetable leaves the external blob");
        }

        const int soundIndex = sound.index;
        bank.sounds.push_back(std::move(sound));
        instrument.sounds.push_back(soundIndex);
      }
      bank.instruments.push_back(std::move(instrument));
    }
    break;  // one bank file per control blob in this corpus; a second record would be a different bank
  }
  if (bank.diagnostics.size() == kMaxDiagnostics) {
    bank.diagnostics.push_back("... further bank parse diagnostics were truncated");
  }
  return Result<ConkerBank>{std::move(bank), Error{}};
}

int conkerLookupSound(const ConkerBank& bank, int instrument, int key, int velocity) {
  if (instrument < 0 || static_cast<std::size_t>(instrument) >= bank.instruments.size()) return -1;
  const ConkerInstrument& record = bank.instruments[static_cast<std::size_t>(instrument)];
  if (!record.present) return -1;
  for (const int soundIndex : record.sounds) {
    if (soundIndex < 0 || static_cast<std::size_t>(soundIndex) >= bank.sounds.size()) continue;
    const ConkerSound& sound = bank.sounds[static_cast<std::size_t>(soundIndex)];
    if (sound.keyMap < 0 || static_cast<std::size_t>(sound.keyMap) >= bank.keyMaps.size()) continue;
    const ConkerKeyMap& keyMap = bank.keyMaps[static_cast<std::size_t>(sound.keyMap)];
    if (key >= keyMap.keyMin && key <= keyMap.keyMax && velocity >= keyMap.velocityMin &&
        velocity <= keyMap.velocityMax) {
      return soundIndex;
    }
  }
  return -1;
}

// =================================================================================================
// The game's default aux-bus FX parameters
// =================================================================================================

namespace {

constexpr int kFxBlockInts = 66;  // 2 + 8 sections * 8 parameters

// One block's grammar, as the driver reads it (`n_alFxNew`): section count, delay length, then 8 ints per
// section. Returns the index of the first section that fails, or -1.
[[nodiscard]] int fxBlockFault(std::span<const std::uint8_t> rom, std::uint64_t base, ConkerFxBus* out) {
  int sections = 0;
  int length = 0;
  if (base + 8 > rom.size()) return 0;
  (void)readI32(rom, base, &sections);
  (void)readI32(rom, base + 4, &length);
  if (sections < 1 || sections > 16) return 0;
  if (length < 64 || length > 65536) return 0;
  if (base + 8 + 32ull * static_cast<std::uint64_t>(sections) > rom.size()) return 0;
  if (out != nullptr) {
    out->sectionCount = sections;
    out->lengthSamples = length;
    out->sections.clear();
  }
  for (int s = 0; s < sections; ++s) {
    const std::uint64_t at = base + 8 + 32ull * static_cast<std::uint64_t>(s);
    int values[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    for (int k = 0; k < 8; ++k) {
      if (!readI32(rom, at + 4ull * static_cast<std::uint64_t>(k), &values[k])) return s + 1;
    }
    const int input = values[0];
    const int output = values[1];
    const int feedback = values[2];
    const int feedforward = values[3];
    const int gain = values[4];
    const int chorusRate = values[5];
    const int chorusGain = values[6];
    const int lowpass = values[7];
    if (input < 0 || output <= 0 || output > length || input >= output) return s + 1;
    if (feedback < -16384 || feedback > 16384) return s + 1;
    if (feedforward < -16384 || feedforward > 16384) return s + 1;
    if (gain < 0 || gain > 32767) return s + 1;
    if (chorusRate < 0 || chorusRate > 100000) return s + 1;
    if (chorusGain < 0 || chorusGain > 100000) return s + 1;
    if (lowpass < 0 || lowpass > 32767) return s + 1;
    if (out != nullptr) {
      ConkerFxSection section;
      section.inputSamples = input;
      section.outputSamples = output;
      section.feedback = feedback;
      section.feedforward = feedforward;
      section.gain = gain;
      section.chorusRate = chorusRate;
      section.chorusGain = chorusGain;
      section.lowpassCutoff = lowpass;
      out->sections.push_back(section);
    }
  }
  return -1;
}

}  // namespace

Result<ConkerFxParameters> parseConkerFxParameters(std::span<const std::uint8_t> rom,
                                                   std::uint32_t romOffset) {
  ConkerFxParameters parameters;
  for (int bus = 0; bus < 2; ++bus) {
    const std::uint64_t base = static_cast<std::uint64_t>(romOffset) +
                               static_cast<std::uint64_t>(bus) * 4ull * kFxBlockInts;
    if (base + 8 > rom.size()) {
      return fail<ConkerFxParameters>(Code::TooSmall,
                                      "the aux-bus parameter block leaves the image at bus " +
                                          std::to_string(bus));
    }
    const int fault = fxBlockFault(rom, base, &parameters.bus[bus]);
    if (fault == 0) {
      return fail<ConkerFxParameters>(Code::TooSmall,
                                      "bus " + std::to_string(bus) + " is truncated at its header");
    }
    if (fault > 0) {
      return fail<ConkerFxParameters>(Code::CorruptHeader,
                                      "bus " + std::to_string(bus) + " section " +
                                          std::to_string(fault - 1) + " does not parse as an aux-bus "
                                          "section (n_alFxNew's grammar)",
                                      romOffset);
    }
  }
  parameters.note = "aux-bus parameters at " + hex(romOffset) + " (bus 0 " +
                    std::to_string(parameters.bus[0].sectionCount) + " section(s), delay " +
                    std::to_string(parameters.bus[0].lengthSamples) + "; bus 1 " +
                    std::to_string(parameters.bus[1].sectionCount) + " section(s), delay " +
                    std::to_string(parameters.bus[1].lengthSamples) + ")";
  return Result<ConkerFxParameters>{std::move(parameters), Error{}};
}

Result<ConkerFxParameters> locateConkerFxParameters(std::span<const std::uint8_t> rom,
                                                    std::uint32_t scanFrom, std::uint32_t scanTo) {
  const auto scanStart = std::chrono::steady_clock::now();
  if (rom.size() < 0x200) {
    return fail<ConkerFxParameters>(Code::TooSmall, "the image is too small to hold an N64 data segment");
  }
  const std::uint64_t begin = (scanFrom / 4u) * 4u;
  const std::uint64_t end = std::min<std::uint64_t>(rom.size(), scanTo);
  int candidates = 0;
  std::vector<std::uint32_t> hits;
  for (std::uint64_t at = begin; at + 8 + 4ull * kFxBlockInts <= end; at += 4) {
    if (fxBlockFault(rom, at, nullptr) != -1) continue;
    // The second bus's block must parse too: one block alone is a coincidence, a dependent pair is the
    // driver's own `config.params[2]` shape.
    if (fxBlockFault(rom, at + 4ull * kFxBlockInts, nullptr) != -1) continue;
    ++candidates;
    hits.push_back(static_cast<std::uint32_t>(at));
    if (hits.size() > 2) break;
  }
  if (hits.empty()) {
    return fail<ConkerFxParameters>(
        Code::NoSequence,
        "no aux-bus parameter block in this image: " + std::to_string(candidates) +
            " candidate(s) - a block must parse as n_alFxNew's grammar AND the block 66 ints later must "
            "parse too");
  }
  if (hits.size() > 1) {
    return fail<ConkerFxParameters>(
        Code::CorruptHeader,
        "more than one aux-bus parameter block parses (" + std::to_string(hits.size()) +
            "); refusing to pick one");
  }
  auto parsed = parseConkerFxParameters(rom, hits.front());
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: fx scan %.1f ms over %zu byte(s), %d candidate(s)\n",
                 conkerMsSince(scanStart), rom.size(), candidates);
  }
  return parsed;
}

ConkerFxParameters conkerTemplateFxParameters() {
  // Values measured from the retail Conker's Bad Fur Day ROM at 0x2AE54 (docs/220, and the FX report the
  // conker test prints): raw section fields, in the game's own order.
  struct RawSection {
    int input;
    int output;
    int feedback;
    int feedforward;
    int gain;
    int chorusRate;
    int chorusGain;
    int lowpass;
  };
  constexpr RawSection kBus0[8] = {
      {0, 192, 9830, -9830, 0, 0, 0, 0},
      {192, 392, 9830, -9830, 11140, 0, 0, 9472},
      {880, 2816, 16384, -16384, 4587, 0, 0, 12288},
      {1056, 2112, 8192, -8192, 0, 0, 0, 0},
      {3520, 6160, 16384, -16384, 4587, 0, 0, 13568},
      {3696, 5280, 8192, -8192, 0, 0, 0, 0},
      {5280, 5944, 8192, -8192, 0, 0, 0, 0},
      {0, 6512, 13000, -13000, 0, 380, 10, 17664},
  };
  constexpr RawSection kBus1[1] = {
      {0, 1536, 13108, 0, 29493, 0, 0, 0},
  };
  ConkerFxParameters parameters;
  parameters.bus[0].sectionCount = 8;
  parameters.bus[0].lengthSamples = 6712;
  for (const RawSection& raw : kBus0) {
    ConkerFxSection section;
    section.inputSamples = raw.input;
    section.outputSamples = raw.output;
    section.feedback = raw.feedback;
    section.feedforward = raw.feedforward;
    section.gain = raw.gain;
    section.chorusRate = raw.chorusRate;
    section.chorusGain = raw.chorusGain;
    section.lowpassCutoff = raw.lowpass;
    parameters.bus[0].sections.push_back(section);
  }
  parameters.bus[1].sectionCount = 1;
  parameters.bus[1].lengthSamples = 1760;
  for (const RawSection& raw : kBus1) {
    ConkerFxSection section;
    section.inputSamples = raw.input;
    section.outputSamples = raw.output;
    section.feedback = raw.feedback;
    section.feedforward = raw.feedforward;
    section.gain = raw.gain;
    section.chorusRate = raw.chorusRate;
    section.chorusGain = raw.chorusGain;
    section.lowpassCutoff = raw.lowpass;
    parameters.bus[1].sections.push_back(section);
  }
  parameters.activeBus = 0;
  parameters.note = "aux-bus template: the retail Conker block (docs/220, ROM 0x2AE54), 8 section(s) on a "
                    "6712-sample line plus a 1760-sample second bus";
  return parameters;
}

// =================================================================================================
// The audio set of a Conker ROM
// =================================================================================================

namespace {

// The audio bank of a Conker directory: the bank whose FIRST record is an RZIP chunk inflating to a `B1`
// header and which carries an `S1` sequence bank (the same signature the locator validates).
Result<const ConkerAssetBank*> findConkerAudioBank(std::span<const std::uint8_t> rom,
                                                   const ConkerAssetDirectory& directory,
                                                   std::vector<std::uint8_t>* control) {
  for (const ConkerAssetBank& bank : directory.banks) {
    if (bank.flags != 0 || bank.records.size() < 4) continue;
    if (bank.records[0].empty || bank.records[1].empty || bank.records[2].empty ||
        bank.records[3].empty) {
      continue;
    }
    const auto chunk = rom.subspan(bank.records[0].offset, bank.records[0].size);
    auto inflated = inflateRzip(chunk);
    if (!inflated.ok() || inflated->size() < 2) continue;
    const int magic = (static_cast<int>((*inflated)[0]) << 8) | static_cast<int>((*inflated)[1]);
    if (magic != static_cast<int>(kConkerBankMagic)) continue;
    const auto sequences = rom.subspan(bank.records[3].offset, bank.records[3].size);
    auto parsed = parseConkerSequenceBank(sequences);
    if (!parsed.ok()) continue;
    *control = std::move(*inflated);
    return Result<const ConkerAssetBank*>{&bank, Error{}};
  }
  return fail<const ConkerAssetBank*>(
      Code::NoSequence,
      "no bank of this directory holds the RZIP B1 control graph and an S1 sequence bank");
}

// THE MP3 STREAM BANK: the outer bank whose records are MPEG Layer III streams. The format has no
// signature word here, so the predicate is structural: at least 32 non-empty records, and at least 90 %
// of them begin with a valid MPEG-1/2/2.5 Layer III frame header. The retail directory's bank 0x16 is
// the only hit (453 of 453 records).
[[nodiscard]] bool looksLikeMp3FrameStart(std::span<const std::uint8_t> bytes) noexcept {
  if (bytes.size() < 4) return false;
  if (bytes[0] != 0xFF || (bytes[1] & 0xE0) != 0xE0) return false;
  if (((bytes[1] >> 3) & 3) == 1) return false;  // reserved version
  if (((bytes[1] >> 1) & 3) != 1) return false;   // Layer III only
  const int bitrateIndex = bytes[2] >> 4;
  const int rateIndex = (bytes[2] >> 2) & 3;
  return bitrateIndex != 0 && bitrateIndex != 15 && rateIndex != 3;
}

[[nodiscard]] const ConkerAssetBank* findConkerMp3Bank(std::span<const std::uint8_t> rom,
                                                       const ConkerAssetDirectory& directory) {
  const ConkerAssetBank* best = nullptr;
  int bestStreams = 0;
  for (const ConkerAssetBank& bank : directory.banks) {
    if (bank.flags != 0 || bank.records.size() < 32) continue;
    int nonEmpty = 0;
    int mp3 = 0;
    for (const ConkerAssetRecord& record : bank.records) {
      if (record.empty || record.size < 4) continue;
      ++nonEmpty;
      if (looksLikeMp3FrameStart(rom.subspan(record.offset, record.size))) ++mp3;
    }
    if (nonEmpty < 32 || mp3 * 10 < nonEmpty * 9) continue;
    if (mp3 > bestStreams) {
      bestStreams = mp3;
      best = &bank;
    }
  }
  return best;
}

}  // namespace

Result<N64SetImage> buildConkerSet(std::span<const std::uint8_t> rom, const ConkerAssetDirectory& directory,
                                   std::string* detail) {
  const auto buildStart = std::chrono::steady_clock::now();
  std::vector<std::uint8_t> control;
  auto audioBank = findConkerAudioBank(rom, directory, &control);
  if (!audioBank.ok()) {
    Result<N64SetImage> refused;
    refused.error = audioBank.error;
    return refused;
  }
  const ConkerAssetBank& bank = **audioBank;
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: audio bank/RZIP inflation %.1f ms, control %zu byte(s)\n",
                 conkerMsSince(buildStart), control.size());
  }
  const auto sequenceStart = std::chrono::steady_clock::now();
  auto sequences =
      parseConkerSequenceBank(rom.subspan(bank.records[3].offset, bank.records[3].size));
  if (!sequences.ok()) {
    Result<N64SetImage> refused;
    refused.error = sequences.error;
    return refused;
  }
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: sequence-bank parse %.1f ms, %zu sequence(s)\n",
                 conkerMsSince(sequenceStart), sequences->size());
  }
  std::vector<N64SetInput> inputs;
  inputs.reserve(3 + sequences->size());
  auto add = [&inputs](N64BlobKind kind, std::string name, std::span<const std::uint8_t> bytes) {
    N64SetInput input;
    input.kind = kind;
    input.name = std::move(name);
    input.bytes = bytes;
    inputs.push_back(std::move(input));
  };
  add(N64BlobKind::ConkerControl, "B1 control (RZIP entry 0)", control);
  add(N64BlobKind::Soundfont, "external bank data (entry 1)",
      rom.subspan(bank.records[1].offset, bank.records[1].size));
  add(N64BlobKind::SampleBank, "VADPCM store (entry 2)",
      rom.subspan(bank.records[2].offset, bank.records[2].size));
  const std::span<const std::uint8_t> s1 = rom.subspan(bank.records[3].offset, bank.records[3].size);
  for (std::size_t i = 0; i < sequences->size(); ++i) {
    const ConkerSequenceEntry& entry = (*sequences)[i];
    add(N64BlobKind::Sequence, "Sequence " + std::to_string(i),
        s1.subspan(entry.offset, entry.size));
  }
  // THE STREAMED VOICES: every MP3 a sequence triggers (CC27 major, CC26 minor -> resource
  // major*100+minor) is carried from asset bank 0x16 as a small self-describing blob: a 4-byte
  // big-endian resource id followed by the original stream bytes. Only the referenced streams travel
  // with the set, so the ROM opens without copying the whole 23 MB stream bank.
  std::vector<std::vector<std::uint8_t>> mp3Payloads;
  std::vector<int> mp3Ids;
  const ConkerAssetBank* mp3Bank = findConkerMp3Bank(rom, directory);
  const auto mp3Start = std::chrono::steady_clock::now();
  if (mp3Bank != nullptr) {
    std::set<int> referenced;
    for (std::size_t i = 0; i < sequences->size(); ++i) {
      const ConkerSequenceEntry& entry = (*sequences)[i];
      auto decoded = decodeConkerSequence(s1.subspan(entry.offset, entry.size));
      if (!decoded.ok()) continue;
      for (const ConkerMp3Trigger& trigger : conkerMp3Triggers(*decoded)) {
        referenced.insert(trigger.resource);
      }
    }
    mp3Payloads.reserve(referenced.size());
    mp3Ids.reserve(referenced.size());
    for (const int resource : referenced) {
      if (resource < 0 || static_cast<std::size_t>(resource) >= mp3Bank->records.size()) continue;
      const ConkerAssetRecord& record = mp3Bank->records[static_cast<std::size_t>(resource)];
      if (record.empty || record.size == 0) continue;
      const auto stream = rom.subspan(record.offset, record.size);
      mp3Ids.push_back(resource);
      mp3Payloads.push_back(makeConkerMp3Blob(resource, stream));
    }
    for (std::size_t i = 0; i < mp3Ids.size(); ++i) {
      add(N64BlobKind::ConkerMp3, "MP3 " + std::to_string(mp3Ids[i]), mp3Payloads[i]);
    }
  }
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: MP3-trigger scan over %zu sequence(s) and stream copy %.1f ms\n",
                 sequences->size(), conkerMsSince(mp3Start));
  }
  // THE REVERB THE SONGS PLAY THROUGH (see `ConkerFxParameters`): located structurally and named in the
  // set's own note, so the open route can show the real unit instead of only "reverb: CC91 carried".
  std::string fxNote;
  if (auto fx = locateConkerFxParameters(rom); fx.ok()) {
    fxNote = "; reverb unit: bus 0 " + std::to_string(fx->bus[0].sectionCount) + " section(s) / " +
             std::to_string(fx->bus[0].lengthSamples) + " samples, bus 1 " +
             std::to_string(fx->bus[1].sectionCount) + " section(s) / " +
             std::to_string(fx->bus[1].lengthSamples) + " samples (the game's own aux-bus parameters)";
  }
  const std::string sourceName = "Conker's Bad Fur Day (N64)";
  std::string note = "bank 0x" + hex(bank.index) + " at " + hex(bank.offset) + ": B1 control " +
                     std::to_string(control.size()) + " byte(s), external " +
                     std::to_string(bank.records[1].size) + ", samples " +
                     std::to_string(bank.records[2].size) + ", " +
                     std::to_string(sequences->size()) + " sequence(s)" + fxNote +
                     (mp3Bank != nullptr
                          ? "; streamed MP3: " + std::to_string(mp3Ids.size()) +
                                " referenced stream(s) carried from bank 0x" + hex(mp3Bank->index)
                          : "; streamed MP3: no stream bank found");
  if (detail != nullptr) *detail = note;
  const auto imageStart = std::chrono::steady_clock::now();
  auto image = buildSetImage(inputs, MmlAbiId::Conker, sourceName, note);
  if (!image.ok()) return image;
  if (conkerTimingEnabled()) {
    std::fprintf(stderr, "conker timing: set image build %.1f ms, total buildConkerSet %.1f ms\n",
                 conkerMsSince(imageStart), conkerMsSince(buildStart));
  }
  // The blob NAMES are out-of-band metadata; `buildSetImage` already carries each input's name on the
  // blob it built. They must NOT be reassigned by input index here: `buildSetImage` sorts blobs by KIND
  // (all Sequence blobs first), so assigning `inputs[i].name` to `blobs[i]` shifted every Conker title
  // by three slots and put "B1 control"/"external bank data"/"VADPCM store" on sequences 0..2.
  return image;
}

Result<N64SetImage> buildConkerSet(std::span<const std::uint8_t> rom, MmlAbiId abiHint,
                                   std::string* detail) {
  if (abiHint != MmlAbiId::Unknown && abiHint != MmlAbiId::Conker) {
    Result<N64SetImage> refused;
    refused.error = Error{Code::UnsupportedValue,
                          "buildConkerSet: the caller claims the " + std::to_string(static_cast<int>(abiHint)) +
                              " ABI, but this image is the Conker family",
                          0};
    return refused;
  }
  auto directory = locateConkerDirectory(rom);
  if (!directory.ok()) {
    Result<N64SetImage> refused;
    refused.error = directory.error;
    return refused;
  }
  std::string local;
  auto image = buildConkerSet(rom, *directory, &local);
  if (image.ok() && detail != nullptr) *detail = directory->note + "; " + local;
  return image;
}

}  // namespace akseq::codec::n64
