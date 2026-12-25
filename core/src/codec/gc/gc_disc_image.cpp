// Akao Sequencer — the GameCube disc-image byte stream: raw ISO/GCM and RVZ (implementation).
// Contract and the licensing/porting note: gc_disc_image.h.

#include "akseq/codec/gc/gc_disc_image.h"

#include <zstd.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace akseq::codec::gc {
namespace {

constexpr std::uint32_t kGcDiscMagic = 0xC2339F3D;
// RVZ disc-info word 0: 1 = GameCube, 2 = Wii (the Python extraction validated this on the three
// Collector's Edition images: all read 1 and carry a single raw-data range over the whole ISO).
constexpr std::uint32_t kRvzDiscTypeGameCube = 1;
constexpr std::uint32_t kRvzDiscTypeWii = 2;
constexpr std::uint32_t kRvzCompressionNone = 0;
constexpr std::uint32_t kRvzCompressionZstd = 5;
constexpr std::size_t kRvzHeaderBytes = 0x48;
constexpr std::size_t kRvzMinDiscInfo = 0xDC;
constexpr std::size_t kRvzMaxDiscInfo = 0x10000;
constexpr std::uint32_t kRvzMaxChunkSize = 4u * 1024u * 1024u;
constexpr std::uint32_t kRvzMaxGroups = 1u << 21;
constexpr std::uint32_t kRvzMaxRawRanges = 4096;
constexpr std::size_t kChunkCacheLimit = 256;

[[nodiscard]] Error fail(Code code, std::string detail) {
  return {.code = code, .detail = std::move(detail), .offset = 0};
}

[[nodiscard]] bool inBounds(std::uint64_t total, std::uint64_t offset, std::uint64_t length) {
  return offset <= total && length <= total - offset;
}

[[nodiscard]] std::uint32_t readBe32(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 24) | (static_cast<std::uint32_t>(data[at + 1]) << 16) |
         (static_cast<std::uint32_t>(data[at + 2]) << 8) | static_cast<std::uint32_t>(data[at + 3]);
}

[[nodiscard]] std::uint64_t readBe64(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint64_t>(readBe32(data, at)) << 32) | readBe32(data, at + 4);
}

[[nodiscard]] Result<std::vector<std::uint8_t>> zstdDecompress(std::span<const std::uint8_t> source,
                                                               std::size_t maxOutput) {
  if (maxOutput == 0) maxOutput = 1;
  std::vector<std::uint8_t> out(maxOutput);
  const std::size_t written = ZSTD_decompress(out.data(), out.size(), source.data(), source.size());
  if (ZSTD_isError(written)) {
    return {.error = fail(Code::UnsupportedValue,
                          std::string("zstd decompression failed: ") + ZSTD_getErrorName(written))};
  }
  out.resize(written);
  return {.value = std::move(out)};
}

// ---- raw ISO/GCM ------------------------------------------------------------------------------------
class RawDiscImage final : public GcDiscImage {
 public:
  static Result<std::unique_ptr<GcDiscImage>> open(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {.error = fail(Code::Io, "cannot open " + path.string())};
    const auto end = file.tellg();
    if (end < 0x440) return {.error = fail(Code::TooSmall, "image is smaller than a GameCube boot header")};
    std::vector<std::uint8_t> header(0x440);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (file.gcount() != static_cast<std::streamsize>(header.size())) {
      return {.error = fail(Code::Io, "could not read the GameCube boot header")};
    }
    if (readBe32(header, 0x1C) != kGcDiscMagic) {
      return {.error = fail(Code::BadSignature, "not a GameCube disc image (boot magic missing)")};
    }
    auto image = std::make_unique<RawDiscImage>();
    image->file_ = std::move(file);
    image->size_ = static_cast<std::uint64_t>(end);
    image->path_ = path;
    return {.value = std::move(image)};
  }

  [[nodiscard]] std::uint64_t size() const noexcept override { return size_; }

  [[nodiscard]] bool read(std::uint64_t offset, std::span<std::uint8_t> out) override {
    if (!inBounds(size_, offset, out.size())) return false;
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset));
    file_.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return file_.gcount() == static_cast<std::streamsize>(out.size());
  }

  [[nodiscard]] std::string_view formatName() const noexcept override { return "iso"; }

 private:
  std::ifstream file_;
  std::uint64_t size_ = 0;
  std::filesystem::path path_;
};

// ---- RVZ (Dolphin WIA-v2) ---------------------------------------------------------------------------
class RvzDiscImage final : public GcDiscImage {
 public:
  static Result<std::unique_ptr<GcDiscImage>> open(const std::filesystem::path& path) {
    auto image = std::make_unique<RvzDiscImage>();
    image->path_ = path;
    if (const Error error = image->load(); !error.detail.empty()) return {.error = error};
    return {.value = std::move(image)};
  }

  [[nodiscard]] std::uint64_t size() const noexcept override { return isoSize_; }

  [[nodiscard]] bool read(std::uint64_t offset, std::span<std::uint8_t> out) override {
    std::size_t filled = 0;
    std::uint64_t cursor = offset;
    while (filled < out.size()) {
      const RawRange* range = nullptr;
      for (const RawRange& candidate : rawRanges_) {
        if (cursor >= candidate.offset && cursor < candidate.offset + candidate.size) {
          range = &candidate;
          break;
        }
      }
      if (range == nullptr) return false;
      const std::uint64_t relative = cursor - range->offset;
      const std::uint64_t chunkIndex = relative / chunkSize_;
      const std::uint64_t inChunk = relative % chunkSize_;
      const std::uint64_t chunkStart = range->offset + chunkIndex * chunkSize_;
      const std::uint64_t dataInChunk = std::min<std::uint64_t>(chunkSize_, range->offset + range->size - chunkStart);
      auto chunk = chunkData(static_cast<std::uint32_t>(range->groupIndex + chunkIndex),
                             static_cast<std::size_t>(dataInChunk), chunkStart);
      if (!chunk.ok()) {
        lastError_ = chunk.error.detail;
        return false;
      }
      const std::uint64_t take = std::min<std::uint64_t>(out.size() - filled, dataInChunk - inChunk);
      std::memcpy(out.data() + filled, chunk.value.data() + inChunk, static_cast<std::size_t>(take));
      filled += static_cast<std::size_t>(take);
      cursor += take;
    }
    return true;
  }

  [[nodiscard]] std::string_view formatName() const noexcept override { return "rvz"; }

  [[nodiscard]] const std::string& lastError() const noexcept { return lastError_; }

 private:
  struct Group {
    std::uint64_t offset = 0;
    std::uint32_t dataSize = 0;  // low 31 bits; bit 31 = compressed (zstd)
    std::uint32_t packedSize = 0;
  };
  struct RawRange {
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::uint32_t groupIndex = 0;
    std::uint32_t groupCount = 0;
  };

  [[nodiscard]] Error load() {
    std::error_code ec;
    const std::uint64_t fileSize = std::filesystem::file_size(path_, ec);
    if (ec || fileSize < kRvzHeaderBytes) return fail(Code::TooSmall, "RVZ is smaller than its header");
    file_.open(path_, std::ios::binary);
    if (!file_) return fail(Code::Io, "cannot open " + path_.string());
    fileSize_ = fileSize;
    std::vector<std::uint8_t> header(kRvzHeaderBytes);
    if (!readAt(0, header)) return fail(Code::Io, "could not read the RVZ header");
    if (std::memcmp(header.data(), "RVZ\x01", 4) != 0) {
      return fail(Code::BadSignature, "not an RVZ image (the RVZ\\x01 magic is missing)");
    }
    const std::uint32_t discInfoSize = readBe32(header, 0x0C);
    isoSize_ = readBe64(header, 0x24);
    if (discInfoSize < kRvzMinDiscInfo || discInfoSize > kRvzMaxDiscInfo) {
      return fail(Code::CorruptHeader, "RVZ disc-info size is out of range");
    }
    if (isoSize_ < 0x440 || isoSize_ > 0x200000000ull) {
      return fail(Code::CorruptHeader, "RVZ ISO size is out of range");
    }
    std::vector<std::uint8_t> info(discInfoSize);
    if (!readAt(kRvzHeaderBytes, info)) return fail(Code::Io, "could not read the RVZ disc info");
    const std::uint32_t discType = readBe32(info, 0x00);
    compression_ = readBe32(info, 0x04);
    chunkSize_ = readBe32(info, 0x0C);
    if (discType != kRvzDiscTypeGameCube) {
      return fail(Code::UnsupportedValue,
                  "this RVZ contains a Wii disc (disc type " + std::to_string(discType) +
                      "); only GameCube RVZ images are supported");
    }
    if (compression_ != kRvzCompressionNone && compression_ != kRvzCompressionZstd) {
      return fail(Code::UnsupportedValue,
                  "RVZ compression method " + std::to_string(compression_) +
                      " is not supported (RVZ uses none or zstd)");
    }
    if (chunkSize_ == 0 || chunkSize_ > kRvzMaxChunkSize || (chunkSize_ % 4) != 0) {
      return fail(Code::CorruptHeader, "RVZ chunk size is implausible");
    }
    const std::uint32_t rawCount = readBe32(info, 0xB4);
    const std::uint64_t rawTableOffset = readBe64(info, 0xB8);
    const std::uint32_t rawTableSize = readBe32(info, 0xC0);
    const std::uint32_t groupCount = readBe32(info, 0xC4);
    const std::uint64_t groupTableOffset = readBe64(info, 0xC8);
    const std::uint32_t groupTableSize = readBe32(info, 0xD0);
    if (rawCount > kRvzMaxRawRanges || groupCount == 0 || groupCount > kRvzMaxGroups) {
      return fail(Code::CorruptHeader, "RVZ table counts are out of range");
    }
    // THE GROUP TABLE: one 12-byte record per 32 KiB-ish chunk, the table itself compressed with the disc's
    // method. Its decompressed size is derived from the count, which is what bounds the allocation.
    std::vector<std::uint8_t> groupTable(static_cast<std::size_t>(groupCount) * 12u);
    if (groupTableSize == 0 || !inBounds(fileSize_, groupTableOffset, groupTableSize)) {
      return fail(Code::CorruptHeader, "RVZ group table is outside the file");
    }
    std::vector<std::uint8_t> packedGroupTable(groupTableSize);
    if (!readAt(groupTableOffset, packedGroupTable)) return fail(Code::Io, "could not read the RVZ group table");
    if (const Error error = decompressTable(packedGroupTable, groupTable); !error.detail.empty()) return error;
    groups_.resize(groupCount);
    for (std::uint32_t i = 0; i < groupCount; ++i) {
      const std::size_t at = static_cast<std::size_t>(i) * 12u;
      Group group;
      group.offset = static_cast<std::uint64_t>(readBe32(groupTable, at)) * 4u;
      group.dataSize = readBe32(groupTable, at + 4);
      group.packedSize = readBe32(groupTable, at + 8);
      const std::uint64_t stored = group.dataSize & 0x7FFFFFFFu;
      if (stored != 0 && !inBounds(fileSize_, group.offset, stored)) {
        return fail(Code::CorruptHeader, "an RVZ group points outside the file");
      }
      groups_[i] = group;
    }
    // THE RAW DATA TABLE: which logical ISO ranges each group run covers. A GameCube RVZ has one range.
    if (rawCount == 0) return fail(Code::CorruptHeader, "RVZ has no raw-data ranges");
    std::vector<std::uint8_t> rawTable(static_cast<std::size_t>(rawCount) * 24u);
    if (rawTableSize == 0 || !inBounds(fileSize_, rawTableOffset, rawTableSize)) {
      return fail(Code::CorruptHeader, "RVZ raw-data table is outside the file");
    }
    std::vector<std::uint8_t> packedRawTable(rawTableSize);
    if (!readAt(rawTableOffset, packedRawTable)) return fail(Code::Io, "could not read the RVZ raw-data table");
    if (const Error error = decompressTable(packedRawTable, rawTable); !error.detail.empty()) return error;
    rawRanges_.reserve(rawCount);
    for (std::uint32_t i = 0; i < rawCount; ++i) {
      const std::size_t at = static_cast<std::size_t>(i) * 24u;
      RawRange range;
      range.offset = readBe64(rawTable, at);
      range.size = readBe64(rawTable, at + 8);
      range.groupIndex = readBe32(rawTable, at + 16);
      range.groupCount = readBe32(rawTable, at + 20);
      // The measured WIT/Dolphin quirk: the first raw range starts at 0x80 with a size that omits that
      // prefix; round the offset down instead of special-casing it (the Python extraction validated this).
      if (range.offset > 0 && range.offset < 0x8000) {
        if (range.size > std::numeric_limits<std::uint64_t>::max() - range.offset) {
          return fail(Code::CorruptHeader, "an RVZ raw-data range size overflows");
        }
        range.size += range.offset;
        range.offset = 0;
      }
      if (range.size == 0 || range.groupCount == 0 ||
          static_cast<std::uint64_t>(range.groupIndex) + range.groupCount > groupCount ||
          !inBounds(isoSize_, range.offset, range.size)) {
        return fail(Code::CorruptHeader, "an RVZ raw-data range is out of range");
      }
      rawRanges_.push_back(range);
    }
    return {};
  }

  [[nodiscard]] bool readAt(std::uint64_t offset, std::span<std::uint8_t> out) {
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(offset));
    file_.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return file_.gcount() == static_cast<std::streamsize>(out.size());
  }

  // Raw and zstd table variants. The table's decompressed size is known from the record count, so the
  // allocation is bounded by that and a mismatch is a named refusal rather than a short read.
  [[nodiscard]] Error decompressTable(const std::vector<std::uint8_t>& packed,
                                      std::vector<std::uint8_t>& out) {
    if (compression_ == kRvzCompressionNone) {
      if (packed.size() < out.size()) return fail(Code::CorruptHeader, "RVZ table is shorter than its records");
      std::copy_n(packed.begin(), out.size(), out.begin());
      return {};
    }
    auto inflated = zstdDecompress(packed, out.size());
    if (!inflated.ok()) return inflated.error;
    if (inflated.value.size() < out.size()) return fail(Code::CorruptHeader, "RVZ table decompressed short");
    std::copy_n(inflated.value.begin(), out.size(), out.begin());
    return {};
  }

  // One chunk of decompressed ISO data (cache key = group index). The zstd frame's output size is bounded by
  // max(packed size, this chunk's data size) and the packing layer then maps it onto the logical offsets.
  [[nodiscard]] Result<std::vector<std::uint8_t>> chunkData(std::uint32_t groupIndex, std::size_t dataSize,
                                                            std::uint64_t discOffset) {
    const auto found = chunkCache_.find(groupIndex);
    if (found != chunkCache_.end()) return {.value = found->second};
    if (groupIndex >= groups_.size()) return {.error = fail(Code::CorruptHeader, "RVZ chunk index is out of range")};
    const Group& group = groups_[groupIndex];
    const bool compressed = (group.dataSize & 0x80000000u) != 0;
    const std::uint32_t storedSize = group.dataSize & 0x7FFFFFFFu;
    std::vector<std::uint8_t> chunk;
    if (storedSize == 0) {
      chunk.assign(dataSize, 0);
    } else {
      std::vector<std::uint8_t> stored(storedSize);
      if (!readAt(group.offset, stored)) return {.error = fail(Code::Io, "could not read an RVZ chunk")};
      if (compressed) {
        if (group.packedSize > kRvzMaxChunkSize) {
          return {.error = fail(Code::CorruptHeader, "RVZ chunk packed size exceeds limit")};
        }
        const std::size_t cap = std::max<std::size_t>(group.packedSize, dataSize);
        auto inflated = zstdDecompress(stored, cap);
        if (!inflated.ok()) return {.error = inflated.error};
        chunk = std::move(inflated.value);
      } else {
        chunk = std::move(stored);
      }
      if (group.packedSize != 0) {
        if (const Error error = unpackRvz(chunk, dataSize, discOffset); !error.detail.empty()) return {.error = error};
        return {.value = cacheChunk(groupIndex, std::move(chunk))};
      }
    }
    if (chunk.size() < dataSize) chunk.resize(dataSize, 0);
    return {.value = cacheChunk(groupIndex, std::move(chunk))};
  }

  std::vector<std::uint8_t>& cacheChunk(std::uint32_t groupIndex, std::vector<std::uint8_t> chunk) {
    auto& slot = chunkCache_[groupIndex];
    slot = std::move(chunk);
    chunkOrder_.push_back(groupIndex);
    if (chunkOrder_.size() > kChunkCacheLimit) {
      chunkCache_.erase(chunkOrder_.front());
      chunkOrder_.pop_front();
    }
    return slot;
  }

  // THE RVZ PACKING LAYER (docs/194: spec "RVZ packing"). A 521-word xorshift-derived stream supplies four
  // bytes per word at the spec's bit positions; the state is pre-advanced four times and starts at the word
  // matching the chunk's logical disc offset. Segment headers are either literal runs or seeded runs.
  [[nodiscard]] Error unpackRvz(std::vector<std::uint8_t>& chunk, std::size_t outSize,
                                std::uint64_t discOffset) {
    const std::vector<std::uint8_t>& source = chunk;
    std::vector<std::uint8_t> out;
    out.reserve(outSize + 4);
    std::size_t at = 0;
    while (at < source.size() && out.size() < outSize) {
      if (at + 4 > source.size()) return fail(Code::CorruptHeader, "RVZ packing segment header is truncated");
      std::uint32_t size = readBe32(source, at);
      at += 4;
      if ((size & 0x80000000u) == 0) {
        if (at + size > source.size()) return fail(Code::CorruptHeader, "RVZ packing literal run is truncated");
        const std::size_t take = std::min<std::size_t>(size, outSize - out.size());
        out.insert(out.end(), source.begin() + static_cast<std::ptrdiff_t>(at),
                   source.begin() + static_cast<std::ptrdiff_t>(at + take));
        at += size;
        continue;
      }
      size &= 0x7FFFFFFFu;
      if (at + 68 > source.size()) return fail(Code::CorruptHeader, "RVZ packing seed is truncated");
      std::uint32_t buf[521] = {};
      for (int k = 0; k < 17; ++k) buf[k] = readBe32(source, at + static_cast<std::size_t>(k) * 4u);
      at += 68;
      for (int k = 17; k < 521; ++k) {
        buf[k] = ((buf[k - 17] << 23) ^ (buf[k - 16] >> 9) ^ buf[k - 1]) & 0xFFFFFFFFu;
      }
      const auto advance = [&buf] {
        for (int k = 0; k < 32; ++k) buf[k] ^= buf[k + 521 - 32];
        for (int k = 32; k < 521; ++k) buf[k] ^= buf[k - 32];
      };
      for (int i = 0; i < 4; ++i) advance();
      const std::uint64_t segmentDiscOffset = discOffset + out.size();
      std::size_t position = 0;
      const std::size_t skipWords = static_cast<std::size_t>((segmentDiscOffset % 0x8000u) / 4u);
      for (std::size_t i = 0; i < skipWords; ++i) {
        if (++position == 521) {
          advance();
          position = 0;
        }
      }
      std::size_t produced = 0;
      while (produced < size && out.size() < outSize) {
        const std::uint32_t word = buf[position];
        const std::uint8_t bytes[4] = {static_cast<std::uint8_t>((word >> 24) & 0xFFu),
                                       static_cast<std::uint8_t>((word >> 18) & 0xFFu),
                                       static_cast<std::uint8_t>((word >> 8) & 0xFFu),
                                       static_cast<std::uint8_t>(word & 0xFFu)};
        const std::size_t take = std::min<std::size_t>(4, outSize - out.size());
        out.insert(out.end(), bytes, bytes + take);
        produced += 4;
        if (++position == 521) {
          advance();
          position = 0;
        }
      }
    }
    if (out.size() < outSize) out.resize(outSize, 0);
    chunk = std::move(out);
    return {};
  }

  std::ifstream file_;
  std::filesystem::path path_;
  std::uint64_t fileSize_ = 0;
  std::uint64_t isoSize_ = 0;
  std::uint32_t compression_ = 0;
  std::uint32_t chunkSize_ = 0x8000;
  std::vector<Group> groups_;
  std::vector<RawRange> rawRanges_;
  std::map<std::uint32_t, std::vector<std::uint8_t>> chunkCache_;
  std::deque<std::uint32_t> chunkOrder_;
  std::string lastError_;
};

}  // namespace

Result<std::unique_ptr<GcDiscImage>> openGcDiscImage(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    return {.error = fail(Code::Io, "not a file: " + path.string())};
  }
  std::ifstream probe(path, std::ios::binary);
  if (!probe) return {.error = fail(Code::Io, "cannot open " + path.string())};
  std::uint8_t magic[4] = {};
  probe.read(reinterpret_cast<char*>(magic), 4);
  if (probe.gcount() == 4 && std::memcmp(magic, "RVZ\x01", 4) == 0) {
    return RvzDiscImage::open(path);
  }
  probe.close();
  return RawDiscImage::open(path);
}

}  // namespace akseq::codec::gc
