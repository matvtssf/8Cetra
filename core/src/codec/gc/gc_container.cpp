// Akao Sequencer — GameCube JAudio container layer: implementation (see gc_container.h for the measured
// layouts and the evidence references; docs/194 §194.1).

#include "akseq/codec/gc/gc_container.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace akseq::codec::gc {
namespace {

constexpr std::uint32_t kDiscMagic = 0xC2339F3D;   // GameCube boot header magic at 0x1C
constexpr std::uint32_t kTgcMagic = 0xAE0F38A2;    // TGC container header magic
constexpr std::uint32_t kMaxFstEntries = 16384;    // every observed disc is far below this
constexpr std::uint32_t kMaxNameLength = 512;

[[nodiscard]] bool inBounds(std::span<const std::uint8_t> data, std::uint64_t offset, std::uint64_t length) {
  return offset <= data.size() && length <= data.size() - offset;
}

// THE STREAMING FORM: the same bound check against an image SIZE, for a loader that holds only the header and
// the FST region of a 1.4 GiB disc (the file offsets still have to land inside the whole image).
[[nodiscard]] bool inBounds(std::uint64_t size, std::uint64_t offset, std::uint64_t length) {
  return offset <= size && length <= size - offset;
}

[[nodiscard]] std::uint32_t readBe32(std::span<const std::uint8_t> data, std::size_t offset) {
  return (static_cast<std::uint32_t>(data[offset]) << 24) | (static_cast<std::uint32_t>(data[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(data[offset + 2]) << 8) | static_cast<std::uint32_t>(data[offset + 3]);
}

[[nodiscard]] std::uint16_t readBe16(std::span<const std::uint8_t> data, std::size_t offset) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[offset]) << 8) | data[offset + 1]);
}

[[nodiscard]] std::string readAscii(std::span<const std::uint8_t> data, std::size_t offset, std::size_t maxLength) {
  std::string text;
  while (offset < data.size() && text.size() < maxLength && data[offset] != 0) {
    const auto ch = data[offset++];
    if (ch < 0x20 || ch > 0x7E) break;
    text.push_back(static_cast<char>(ch));
  }
  return text;
}

[[nodiscard]] bool isPrintableName(const std::string& name) {
  if (name.empty() || name.size() > kMaxNameLength) return false;
  for (const char ch : name) {
    if (ch == '/' || ch == '\\') return false;
  }
  return true;
}

// A parsed FST table entry (both GameCube FST shapes share this record).
struct FstRecord {
  bool directory = false;
  std::uint32_t nameOffset = 0;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

// Try one FST layout. Returns the parsed entries, or empty + a reason.
[[nodiscard]] Result<std::vector<GcFileEntry>> walkFst(std::uint64_t imageSize,
                                                       std::span<const std::uint8_t> fst,
                                                       std::uint32_t entryStart,
                                                       std::uint32_t count,
                                                       std::uint32_t stringStart) {
  std::vector<FstRecord> records(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t at = static_cast<std::size_t>(entryStart) + static_cast<std::size_t>(i) * 12u;
    if (!inBounds(fst, at, 12)) return {.error = {.code = Code::CorruptHeader, .detail = "FST entry past the table"}};
    const std::uint32_t typeAndName = readBe32(fst, at);
    const std::uint32_t type = typeAndName >> 24;
    if (type > 1) return {.error = {.code = Code::CorruptHeader, .detail = "FST entry has an unknown type"}};
    records[i].directory = type == 1;
    records[i].nameOffset = typeAndName & 0x00FFFFFFu;
    records[i].offset = readBe32(fst, at + 4);
    records[i].size = readBe32(fst, at + 8);
  }
  if (!records[0].directory) {
    return {.error = {.code = Code::CorruptHeader, .detail = "FST entry 0 is not the root directory"}};
  }
  std::vector<GcFileEntry> out;
  std::vector<std::string> paths(count);
  std::uint32_t currentDir = 0;
  for (std::uint32_t i = 1; i < count; ++i) {
    const FstRecord& rec = records[i];
    if (rec.nameOffset > 0xFFFFFFu || stringStart + rec.nameOffset >= fst.size()) {
      return {.error = {.code = Code::CorruptHeader, .detail = "FST name offset is outside the string table"}};
    }
    const std::string name = readAscii(fst, static_cast<std::size_t>(stringStart) + rec.nameOffset, kMaxNameLength);
    if (!isPrintableName(name)) {
      return {.error = {.code = Code::CorruptHeader, .detail = "FST name is empty or not printable", .offset = i}};
    }
    if (rec.directory) {
      if (rec.offset >= i) {
        return {.error = {.code = Code::CorruptHeader, .detail = "FST directory parent is not an earlier entry", .offset = i}};
      }
      paths[i] = paths[rec.offset].empty() ? name : paths[rec.offset] + "/" + name;
      currentDir = i;
      out.push_back({.path = paths[i], .directory = true});
      continue;
    }
    if (!inBounds(imageSize, rec.offset, rec.size)) {
      return {.error = {.code = Code::CorruptHeader, .detail = "FST file is outside the image", .offset = i}};
    }
    const std::string path = paths[currentDir].empty() ? name : paths[currentDir] + "/" + name;
    out.push_back({.path = path, .offset = rec.offset, .size = rec.size, .directory = false});
  }
  return {.value = std::move(out)};
}

[[nodiscard]] Result<std::vector<GcFileEntry>> parseFstCore(std::span<const std::uint8_t> fst,
                                                          std::uint64_t imageSize) {
  if (fst.size() < 12) {
    return {.error = {.code = Code::CorruptHeader, .detail = "FST region is too small"}};
  }
  // Headerless shape: entry 0 is the root dir and its size field is the entry count.
  const std::uint32_t headerlessRootType = readBe32(fst, 0) >> 24;
  if (headerlessRootType == 1) {
    const std::uint32_t count = readBe32(fst, 8);
    if (count >= 2 && count <= kMaxFstEntries) {
      const std::uint64_t stringStart = static_cast<std::uint64_t>(count) * 12u;
      if (stringStart < fst.size()) {
        return walkFst(imageSize, fst, 0, count, static_cast<std::uint32_t>(stringStart));
      }
    }
  }
  // Documented shape: u32 count, u32 unknown, then entries (the same record layout).
  const std::uint32_t count = readBe32(fst, 0);
  if (count >= 2 && count <= kMaxFstEntries) {
    const std::uint64_t stringStart = 8u + static_cast<std::uint64_t>(count) * 12u;
    if (stringStart < fst.size()) {
      auto documented = walkFst(imageSize, fst, 8, count, static_cast<std::uint32_t>(stringStart));
      if (documented.ok()) return documented;
    }
  }
  return {.error = {.code = Code::CorruptHeader, .detail = "FST is neither the headerless nor the documented GameCube layout"}};
}

[[nodiscard]] Result<std::vector<GcFileEntry>> parseFst(std::span<const std::uint8_t> image,
                                                        std::uint32_t fstOffset,
                                                        std::uint32_t fstSize) {
  if (fstSize < 12 || !inBounds(image, fstOffset, fstSize)) {
    return {.error = {.code = Code::CorruptHeader, .detail = "FST offset/size is outside the image"}};
  }
  return parseFstCore(image.subspan(fstOffset, fstSize), image.size());
}

}  // namespace

Result<std::vector<std::uint8_t>> decompressYaz0(std::span<const std::uint8_t> data, std::size_t maxOutputBytes) {
  if (data.size() < 16 || std::memcmp(data.data(), "Yaz0", 4) != 0) {
    return {.error = {.code = Code::BadSignature, .detail = "not a Yaz0 stream", .offset = 0}};
  }
  const std::uint32_t outputSize = readBe32(data, 4);
  if (outputSize > maxOutputBytes) {
    return {.error = {.code = Code::CorruptHeader,
                      .detail = "Yaz0 output size " + std::to_string(outputSize) + " exceeds the cap",
                      .offset = 4}};
  }
  std::vector<std::uint8_t> out;
  out.reserve(outputSize);
  std::size_t pos = 16;
  while (out.size() < outputSize) {
    if (pos >= data.size()) {
      return {.error = {.code = Code::CorruptHeader, .detail = "Yaz0 stream ended early", .offset = pos}};
    }
    const std::uint8_t flags = data[pos++];
    for (int bit = 7; bit >= 0 && out.size() < outputSize; --bit) {
      if ((flags >> bit) & 1u) {
        if (pos >= data.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "Yaz0 literal past the end", .offset = pos}};
        }
        out.push_back(data[pos++]);
        continue;
      }
      if (pos + 1 >= data.size()) {
        return {.error = {.code = Code::CorruptHeader, .detail = "Yaz0 back reference past the end", .offset = pos}};
      }
      const std::uint8_t b1 = data[pos];
      const std::uint8_t b2 = data[pos + 1];
      pos += 2;
      std::size_t copy = static_cast<std::size_t>(b1 >> 4);
      if (copy == 0) {
        if (pos >= data.size()) {
          return {.error = {.code = Code::CorruptHeader, .detail = "Yaz0 long back reference past the end", .offset = pos}};
        }
        copy = static_cast<std::size_t>(data[pos++]) + 0x12u;
      } else {
        copy += 2;
      }
      const std::size_t distance = ((static_cast<std::size_t>(b1) & 0x0Fu) << 8) | b2;
      if (distance + 1 > out.size()) {
        return {.error = {.code = Code::CorruptHeader, .detail = "Yaz0 back reference before the output start", .offset = pos}};
      }
      const std::size_t source = out.size() - (distance + 1);
      for (std::size_t i = 0; i < copy && out.size() < outputSize; ++i) out.push_back(out[source + i]);
    }
  }
  return {.value = std::move(out)};
}

Result<std::vector<GcFileEntry>> parseDiscFilesystem(std::span<const std::uint8_t> image) {
  if (image.size() < 0x440) {
    return {.error = {.code = Code::TooSmall, .detail = "image is smaller than a GameCube boot header"}};
  }
  if (readBe32(image, 0x1C) != kDiscMagic) {
    return {.error = {.code = Code::BadSignature, .detail = "not a GameCube disc image (boot magic missing)", .offset = 0x1C}};
  }
  const std::uint32_t fstOffset = readBe32(image, 0x424);
  const std::uint32_t fstSize = readBe32(image, 0x428);
  return parseFst(image, fstOffset, fstSize);
}

Result<GcDiscGeometry> readDiscGeometry(std::span<const std::uint8_t> bootHeader) {
  if (bootHeader.size() < 0x440) {
    return {.error = {.code = Code::TooSmall, .detail = "header is smaller than a GameCube boot header"}};
  }
  if (readBe32(bootHeader, 0x1C) != kDiscMagic) {
    return {.error = {.code = Code::BadSignature, .detail = "not a GameCube disc image (boot magic missing)",
                      .offset = 0x1C}};
  }
  GcDiscGeometry geometry;
  geometry.fileSystemOffset = readBe32(bootHeader, 0x424);
  geometry.fileSystemSize = readBe32(bootHeader, 0x428);
  return {.value = geometry};
}

Result<std::vector<GcFileEntry>> parseFstTable(std::span<const std::uint8_t> fstBytes, std::uint64_t imageSize) {
  return parseFstCore(fstBytes, imageSize);
}

Result<std::vector<ExtractedFile>> readRarc(std::span<const std::uint8_t> data, std::size_t maxFiles,
                                            std::size_t maxMemberBytes) {
  std::vector<std::uint8_t> decompressed;
  if (data.size() >= 4 && std::memcmp(data.data(), "Yaz0", 4) == 0) {
    auto inflated = decompressYaz0(data);
    if (!inflated.ok()) return {.error = inflated.error};
    decompressed = std::move(inflated.value);
    data = decompressed;
  }
  if (data.size() < 0x40 || std::memcmp(data.data(), "RARC", 4) != 0) {
    return {.error = {.code = Code::BadSignature, .detail = "not a JKRArchive (RARC magic missing)"}};
  }
  const std::uint32_t fileSize = readBe32(data, 4);
  const std::uint32_t dataSize = readBe32(data, 0x10);
  const std::uint32_t numDirs = readBe32(data, 0x20);
  const std::uint32_t dirTableOffset = readBe32(data, 0x24) + 0x20;
  const std::uint32_t numFiles = readBe32(data, 0x28);
  const std::uint32_t fileTableOffset = readBe32(data, 0x2C) + 0x20;
  const std::uint32_t stringSize = readBe32(data, 0x30);
  const std::uint32_t stringOffset = readBe32(data, 0x34) + 0x20;
  if (fileSize > data.size() || dataSize > fileSize || numDirs > 1024 || numFiles > maxFiles) {
    return {.error = {.code = Code::CorruptHeader, .detail = "RARC header counts/sizes are out of range"}};
  }
  if (!inBounds(data, dirTableOffset, static_cast<std::uint64_t>(numDirs) * 0x10u) ||
      !inBounds(data, fileTableOffset, static_cast<std::uint64_t>(numFiles) * 0x14u) ||
      !inBounds(data, stringOffset, stringSize)) {
    return {.error = {.code = Code::CorruptHeader, .detail = "RARC tables are outside the archive"}};
  }
  const std::size_t dataStart = fileSize - dataSize;
  const std::span<const std::uint8_t> strings = data.subspan(stringOffset, stringSize);
  const auto nameAt = [&](std::uint32_t nameOffset) -> std::string {
    std::size_t at = nameOffset;
    std::string text;
    while (at < strings.size() && text.size() < kMaxNameLength && strings[at] != 0) {
      const auto ch = strings[at++];
      if (ch < 0x20 || ch > 0x7E) break;
      text.push_back(static_cast<char>(ch));
    }
    return text;
  };
  struct DirRecord {
    std::string name;
    std::uint16_t entries = 0;
    std::uint32_t first = 0;
  };
  struct FileRecord {
    bool directory = false;
    std::string name;
    std::uint32_t offset = 0;
    std::uint32_t size = 0;
  };
  std::vector<DirRecord> dirs(numDirs);
  for (std::uint32_t i = 0; i < numDirs; ++i) {
    const std::size_t at = static_cast<std::size_t>(dirTableOffset) + static_cast<std::size_t>(i) * 0x10u;
    dirs[i] = {.name = nameAt(readBe32(data, at + 4)), .entries = readBe16(data, at + 10), .first = readBe32(data, at + 12)};
  }
  std::vector<FileRecord> files(numFiles);
  for (std::uint32_t i = 0; i < numFiles; ++i) {
    const std::size_t at = static_cast<std::size_t>(fileTableOffset) + static_cast<std::size_t>(i) * 0x14u;
    const std::uint16_t flags = readBe16(data, at + 4);
    files[i] = {.directory = (flags & 0x0200) != 0,
                .name = nameAt(readBe16(data, at + 6)),
                .offset = readBe32(data, at + 8),
                .size = readBe32(data, at + 12)};
  }
  std::vector<ExtractedFile> out;
  constexpr int kMaxRarcDepth = 32;
  constexpr std::uint64_t kMaxRarcTotalBytes = 256ull * 1024ull * 1024ull;
  std::vector<bool> visitedDirs(numDirs, false);
  std::uint64_t totalExtractedBytes = 0;
  const auto visit = [&](const auto& self, std::uint32_t dirIndex, const std::string& prefix,
                         int depth) -> void {
    if (dirIndex >= numDirs || depth > kMaxRarcDepth || visitedDirs[dirIndex]) return;
    visitedDirs[dirIndex] = true;
    const DirRecord& dir = dirs[dirIndex];
    for (std::uint16_t i = 0; i < dir.entries; ++i) {
      const std::uint32_t childIndex = dir.first + i;
      if (childIndex >= files.size()) return;
      const FileRecord& child = files[childIndex];
      if (child.name == "." || child.name == "..") continue;
      const std::string path = prefix.empty() ? child.name : prefix + "/" + child.name;
      if (child.directory) {
        if (child.offset < numDirs) self(self, child.offset, path, depth + 1);
        continue;
      }
      if (out.size() >= maxFiles || childIndex >= numFiles || child.size > maxMemberBytes ||
          child.size > kMaxRarcTotalBytes - totalExtractedBytes ||
          !inBounds(data, dataStart + child.offset, child.size)) {
        continue;
      }
      ExtractedFile member;
      member.path = path;
      member.bytes.assign(data.begin() + static_cast<std::ptrdiff_t>(dataStart + child.offset),
                          data.begin() + static_cast<std::ptrdiff_t>(dataStart + child.offset + child.size));
      totalExtractedBytes += child.size;
      out.push_back(std::move(member));
    }
  };
  if (!dirs.empty() && dirs[0].entries <= numFiles) visit(visit, 0, "", 0);
  return {.value = std::move(out)};
}

Result<TgcHeader> parseTgcHeader(std::span<const std::uint8_t> tgc) {
  if (tgc.size() < 0x8100) {
    return {.error = {.code = Code::TooSmall, .detail = "container is smaller than a TGC header + embedded boot header"}};
  }
  if (readBe32(tgc, 0) != kTgcMagic) {
    return {.error = {.code = Code::BadSignature, .detail = "not a TGC container (magic missing)", .offset = 0}};
  }
  if (readBe32(tgc, 0x801C) != kDiscMagic) {
    return {.error = {.code = Code::BadSignature, .detail = "TGC has no embedded GameCube boot header", .offset = 0x801C}};
  }
  TgcHeader header;
  header.fileSystemOffset = readBe32(tgc, 0x10);
  header.fileSystemSize = readBe32(tgc, 0x14);
  header.dolOffset = readBe32(tgc, 0x1C);
  header.dataStart = readBe32(tgc, 0x24);
  header.firstFileDiscOffset = readBe32(tgc, 0x34);
  header.gameId = readAscii(tgc, 0x8000, 6);
  header.title = readAscii(tgc, 0x8020, 0x3E0);
  return {.value = std::move(header)};
}

Result<std::vector<ExtractedFile>> extractTgcFiles(std::span<const std::uint8_t> tgc) {
  auto headerResult = parseTgcHeader(tgc);
  if (!headerResult.ok()) return {.error = headerResult.error};
  const TgcHeader& header = headerResult.value;
  if (header.fileSystemOffset < 0x8000 || header.dataStart >= tgc.size() || header.fileSystemSize == 0 ||
      !inBounds(tgc, header.fileSystemOffset, header.fileSystemSize)) {
    return {.error = {.code = Code::CorruptHeader, .detail = "TGC filesystem/data offsets are outside the container"}};
  }
  // The embedded FST is a normal GameCube filesystem; parse it with an image span that starts at the
  // embedded boot header (0x8000) so the entries' file offsets keep their original disc meaning.
  const std::span<const std::uint8_t> image = tgc.subspan(0x8000);
  auto entriesResult = parseFst(image, header.fileSystemOffset - 0x8000, header.fileSystemSize);
  if (!entriesResult.ok()) return {.error = entriesResult.error};
  std::vector<const GcFileEntry*> files;
  for (const GcFileEntry& entry : entriesResult.value) {
    if (!entry.directory) files.push_back(&entry);
  }
  std::sort(files.begin(), files.end(), [](const GcFileEntry* left, const GcFileEntry* right) {
    if (left->offset != right->offset) return left->offset < right->offset;
    return left->path < right->path;
  });
  if (files.empty()) {
    return {.error = {.code = Code::NoSequence, .detail = "TGC embedded filesystem has no files"}};
  }
  if (files.front()->offset != header.firstFileDiscOffset) {
    return {.error = {.code = Code::CorruptHeader,
                      .detail = "TGC first-file disc offset does not match the filesystem",
                      .offset = 0x34}};
  }
  std::vector<ExtractedFile> out;
  out.reserve(files.size());
  std::size_t position = header.dataStart;
  for (const GcFileEntry* file : files) {
    position = (position + 3u) & ~static_cast<std::size_t>(3u);
    if (!inBounds(tgc, position, file->size)) {
      return {.error = {.code = Code::CorruptHeader,
                        .detail = "TGC file body is outside the container: " + file->path,
                        .offset = position}};
    }
    ExtractedFile extracted;
    extracted.path = file->path;
    extracted.bytes.assign(tgc.begin() + static_cast<std::ptrdiff_t>(position),
                           tgc.begin() + static_cast<std::ptrdiff_t>(position + file->size));
    out.push_back(std::move(extracted));
    position += file->size;
  }
  return {.value = std::move(out)};
}

}  // namespace akseq::codec::gc
