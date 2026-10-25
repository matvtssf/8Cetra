// ZIP reading for the self-updater. An archive downloaded from the network is treated as
// hostile input: every offset and size is checked against the buffer before it is used,
// entry paths are confined to the destination directory, and no exception leaves these
// functions. Deflate uses zlib's raw mode (-MAX_WBITS); the public header hides zlib.
//
// Deliberate limitations: ZIP64 and multi-disk archives are refused rather than supported,
// and the central directory is authoritative for sizes/CRC (data-descriptor entries are
// read through their central values, never their local ones).
#include "akseq/update/zip_reader.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <new>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

#include <zlib.h>

namespace akseq::update {
namespace {

// ---------------------------------------------------------------------------
// Format constants
// ---------------------------------------------------------------------------

constexpr std::uint32_t kLocalHeaderSignature = 0x04034b50u;
constexpr std::uint32_t kCentralHeaderSignature = 0x02014b50u;
constexpr std::uint32_t kEndOfCentralDirectorySignature = 0x06054b50u;
constexpr std::uint16_t kZip64ExtraFieldId = 0x0001u;

constexpr std::uint16_t kFlagEncrypted = 0x0001u;

constexpr std::uint16_t kMethodStored = 0;
constexpr std::uint16_t kMethodDeflate = 8;

// ZIP64 marks a 32-bit field by setting it to all ones.
constexpr std::uint32_t kZip64Marker = 0xFFFFFFFFu;

constexpr std::size_t kLocalHeaderSize = 30;
constexpr std::size_t kCentralHeaderSize = 46;
constexpr std::size_t kEndOfCentralDirectorySize = 22;
constexpr std::size_t kMaxZipCommentSize = 65535;
constexpr std::size_t kStreamChunk = 64 * 1024;
constexpr std::uint32_t kUnixFileTypeMask = 0xF000u;
constexpr std::uint32_t kUnixSymlinkType = 0xA000u;

// ---------------------------------------------------------------------------
// Little-endian reads and bounds checks
// ---------------------------------------------------------------------------

std::uint16_t loadU16(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint16_t>(static_cast<unsigned>(bytes[0]) |
                                    (static_cast<unsigned>(bytes[1]) << 8u));
}

std::uint32_t loadU32(const std::uint8_t* bytes) noexcept {
  return static_cast<std::uint32_t>(static_cast<std::uint32_t>(bytes[0]) |
                                    (static_cast<std::uint32_t>(bytes[1]) << 8u) |
                                    (static_cast<std::uint32_t>(bytes[2]) << 16u) |
                                    (static_cast<std::uint32_t>(bytes[3]) << 24u));
}

// offset <= archiveSize and the whole [offset, offset + length) range is present.
bool fits(std::size_t archiveSize, std::uint64_t offset, std::uint64_t length) noexcept {
  const auto size = static_cast<std::uint64_t>(archiveSize);
  return offset <= size && length <= size - offset;
}

// ---------------------------------------------------------------------------
// Result and text helpers
// ---------------------------------------------------------------------------

ZipResult fail(ZipError error, std::string detail) {
  ZipResult result;
  result.error = error;
  result.detail = std::move(detail);
  return result;
}

ZipResult success() {
  return ZipResult{};
}

// Control characters in a hostile entry name must not reach logs or UI output.
std::string printable(std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (const char character : text) {
    const auto value = static_cast<unsigned char>(character);
    result.push_back(value >= 0x20u && value != 0x7Fu ? character : '?');
  }
  return result;
}

std::string quoteEntry(std::string_view text) {
  return "'" + printable(text) + "'";
}

std::string hex32(std::uint32_t value) {
  constexpr char kDigits[] = "0123456789abcdef";
  std::string text(8, '0');
  for (std::size_t index = 0; index < 8; ++index) {
    text[7 - index] = kDigits[(value >> (index * 4)) & 0xFu];
  }
  return text;
}

// Windows filesystem paths are UTF-16 while archive names are UTF-8. Going through the
// u8string overloads keeps non-ASCII names intact instead of using the ANSI code page.
std::filesystem::path fromUtf8(std::string_view text) {
#if defined(__cpp_char8_t)
  if (text.empty()) {
    return {};
  }
  const auto* first = reinterpret_cast<const char8_t*>(text.data());
  return std::filesystem::path(std::u8string(first, first + text.size()));
#else
  return std::filesystem::u8path(text.begin(), text.end());
#endif
}

std::string pathText(const std::filesystem::path& path) {
#if defined(__cpp_char8_t)
  const std::u8string text = path.u8string();
  if (text.empty()) {
    return {};
  }
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
  return path.u8string();
#endif
}

// ---------------------------------------------------------------------------
// Entry path validation: the zip-slip / Windows-name boundary
// ---------------------------------------------------------------------------

bool isAsciiAlpha(char character) noexcept {
  return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
}

char asciiLowerChar(char character) noexcept {
  return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
}

bool asciiEqualsIgnoreCase(std::string_view left, std::string_view right) noexcept {
  if (left.size() != right.size()) {
    return false;
  }
  for (std::size_t index = 0; index < left.size(); ++index) {
    if (asciiLowerChar(left[index]) != asciiLowerChar(right[index])) {
      return false;
    }
  }
  return true;
}

std::string asciiLower(std::string_view text) {
  std::string result(text);
  for (char& character : result) {
    character = asciiLowerChar(character);
  }
  return result;
}

bool isIllegalWindowsChar(char character) noexcept {
  switch (character) {
    case '<':
    case '>':
    case ':':
    case '"':
    case '|':
    case '?':
    case '*':
      return true;
    default:
      return false;
  }
}

constexpr std::string_view kReservedDeviceNames[] = {
    "con",  "prn",  "aux",  "nul",
    "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
    "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
};

bool isReservedDeviceName(std::string_view component) noexcept {
  const std::string_view stem = component.substr(0, component.find('.'));
  for (const std::string_view reserved : kReservedDeviceNames) {
    if (asciiEqualsIgnoreCase(stem, reserved)) {
      return true;
    }
  }
  return false;
}

// Normalises '\' to '/', strips a directory entry's trailing slash, and rejects anything
// that could escape the destination directory or name a Windows device. `.` components are
// canonicalised away. False always means ZipError::UnsafePath, with `problem` naming why.
bool normalizeEntryPath(std::string_view raw, std::string& normalized, bool& isDirectory,
                        std::string& problem) {
  std::string text(raw);
  std::replace(text.begin(), text.end(), '\\', '/');

  for (const char character : text) {
    if (static_cast<unsigned char>(character) < 0x20u) {
      problem = "control character in entry path";
      return false;
    }
  }
  if (text.empty()) {
    problem = "empty entry path";
    return false;
  }
  if (text.front() == '/') {
    problem = "absolute entry path";
    return false;
  }
  if (text.size() >= 2 && isAsciiAlpha(text[0]) && text[1] == ':') {
    problem = "drive-letter entry path";
    return false;
  }

  isDirectory = text.back() == '/';
  if (isDirectory) {
    text.pop_back();
    if (text.empty()) {
      problem = "empty entry path";
      return false;
    }
  }

  std::string result;
  std::size_t start = 0;
  for (;;) {
    const std::size_t slash = text.find('/', start);
    const std::size_t end = slash == std::string::npos ? text.size() : slash;
    const std::string_view component(text.data() + start, end - start);
    if (component.empty()) {
      problem = "empty path component";
      return false;
    }
    if (component == "..") {
      problem = "parent-directory component (..) in entry path";
      return false;
    }
    // "." components are harmless and are simply canonicalised away.
    if (component != ".") {
      for (const char character : component) {
        if (isIllegalWindowsChar(character)) {
          problem = "character not allowed on Windows in entry path";
          return false;
        }
      }
      if (component.back() == '.' || component.back() == ' ') {
        problem = "path component ends with a dot or space";
        return false;
      }
      if (isReservedDeviceName(component)) {
        problem = "reserved Windows device name in entry path";
        return false;
      }
      if (!result.empty()) {
        result.push_back('/');
      }
      result.append(component);
    }
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1;
  }

  if (result.empty()) {
    problem = "empty entry path";
    return false;
  }
  normalized = std::move(result);
  return true;
}

// ---------------------------------------------------------------------------
// Extra-field scan (ZIP64 must be refused, not guessed at)
// ---------------------------------------------------------------------------

enum class ExtraScan : std::uint8_t { Ok, Zip64, Malformed };

ExtraScan scanExtraForZip64(std::span<const std::uint8_t> archive, std::uint64_t offset,
                            std::uint16_t length) {
  const std::uint64_t end = offset + length;
  if (end > static_cast<std::uint64_t>(archive.size())) {
    return ExtraScan::Malformed;
  }
  std::uint64_t cursor = offset;
  while (cursor < end) {
    if (end - cursor < 4) {
      return ExtraScan::Malformed;
    }
    const auto fieldStart = static_cast<std::size_t>(cursor);
    const std::uint16_t fieldId = loadU16(archive.data() + fieldStart);
    const std::uint16_t fieldSize = loadU16(archive.data() + fieldStart + 2);
    cursor += 4;
    if (static_cast<std::uint64_t>(fieldSize) > end - cursor) {
      return ExtraScan::Malformed;
    }
    if (fieldId == kZip64ExtraFieldId) {
      return ExtraScan::Zip64;
    }
    cursor += fieldSize;
  }
  return ExtraScan::Ok;
}

// ---------------------------------------------------------------------------
// Central-directory parse
// ---------------------------------------------------------------------------

struct InternalEntry {
  ZipEntry meta;
  std::uint64_t localHeaderOffset = 0;
  std::uint16_t method = 0;
  bool directory = false;
};

struct InternalListing {
  std::vector<InternalEntry> entries;
  std::uint64_t totalUncompressedBytes = 0;
};

ZipResult parseArchive(std::span<const std::uint8_t> archive, InternalListing& out) {
  out.entries.clear();
  out.totalUncompressedBytes = 0;

  const std::size_t archiveSize = archive.size();
  if (archiveSize < kEndOfCentralDirectorySize) {
    return fail(ZipError::Format, "archive is too small to hold an end-of-central-directory record");
  }

  // Scan backwards over the last 64 KiB + 22 bytes for the EOCD signature. A comment may
  // itself contain the signature, so a candidate must also fit its declared comment length.
  const std::size_t lowest = archiveSize > kEndOfCentralDirectorySize + kMaxZipCommentSize
                                 ? archiveSize - (kEndOfCentralDirectorySize + kMaxZipCommentSize)
                                 : 0;
  std::size_t eocdOffset = 0;
  bool found = false;
  for (std::size_t position = archiveSize - kEndOfCentralDirectorySize;; --position) {
    if (loadU32(archive.data() + position) == kEndOfCentralDirectorySignature) {
      const std::uint16_t commentLength = loadU16(archive.data() + position + 20);
      if (fits(archiveSize, position,
               static_cast<std::uint64_t>(kEndOfCentralDirectorySize) + commentLength)) {
        eocdOffset = position;
        found = true;
        break;
      }
    }
    if (position == lowest) {
      break;
    }
  }
  if (!found) {
    return fail(ZipError::Format, "end-of-central-directory record not found");
  }

  const std::uint8_t* eocd = archive.data() + eocdOffset;
  const std::uint16_t diskNumber = loadU16(eocd + 4);
  const std::uint16_t directoryDisk = loadU16(eocd + 6);
  const std::uint16_t entriesOnDisk = loadU16(eocd + 8);
  const std::uint16_t entryCount = loadU16(eocd + 10);
  const std::uint32_t directorySize = loadU32(eocd + 12);
  const std::uint32_t directoryOffset = loadU32(eocd + 16);

  if (diskNumber != 0 || directoryDisk != 0 || entriesOnDisk != entryCount) {
    return fail(ZipError::Unsupported, "multi-disk archive");
  }
  if (directorySize == kZip64Marker || directoryOffset == kZip64Marker) {
    return fail(ZipError::Unsupported, "zip64 archive (end-of-central-directory fields)");
  }
  if (static_cast<std::uint64_t>(entryCount) > kMaxZipEntries) {
    return fail(ZipError::TooLarge,
                "archive declares " + std::to_string(entryCount) + " entries (limit " +
                    std::to_string(kMaxZipEntries) + ")");
  }
  if (!fits(archiveSize, directoryOffset, directorySize)) {
    return fail(ZipError::Format, "central directory is outside the archive");
  }

  const std::uint64_t directoryEnd =
      static_cast<std::uint64_t>(directoryOffset) + static_cast<std::uint64_t>(directorySize);
  std::uint64_t cursor = directoryOffset;
  std::uint64_t totalUncompressed = 0;
  std::unordered_set<std::string> seenPaths;
  seenPaths.reserve(entryCount);
  out.entries.reserve(entryCount);

  for (std::uint32_t index = 0; index < entryCount; ++index) {
    if (cursor > directoryEnd || directoryEnd - cursor < kCentralHeaderSize) {
      return fail(ZipError::Format, "truncated central directory");
    }
    const auto headerOffset = static_cast<std::size_t>(cursor);
    const std::uint8_t* header = archive.data() + headerOffset;
    if (loadU32(header) != kCentralHeaderSignature) {
      return fail(ZipError::Format, "bad central-directory entry signature");
    }

    const std::uint16_t flags = loadU16(header + 8);
    const std::uint16_t method = loadU16(header + 10);
    const std::uint32_t crc = loadU32(header + 16);
    const std::uint32_t compressedSize = loadU32(header + 20);
    const std::uint32_t uncompressedSize = loadU32(header + 24);
    const std::uint16_t nameLength = loadU16(header + 28);
    const std::uint16_t extraLength = loadU16(header + 30);
    const std::uint16_t commentLength = loadU16(header + 32);
    const std::uint16_t startDisk = loadU16(header + 34);
    const std::uint32_t externalAttributes = loadU32(header + 38);
    const std::uint32_t localOffset = loadU32(header + 42);

    const std::uint64_t recordEnd =
        cursor + kCentralHeaderSize + nameLength + extraLength + commentLength;
    if (recordEnd > directoryEnd) {
      return fail(ZipError::Format, "central-directory entry extends past the central directory");
    }
    const auto nameOffset = headerOffset + kCentralHeaderSize;
    const std::string_view name(reinterpret_cast<const char*>(archive.data() + nameOffset), nameLength);

    if ((flags & kFlagEncrypted) != 0) {
      return fail(ZipError::Unsupported, "encrypted entry " + quoteEntry(name));
    }
    if (compressedSize == kZip64Marker || uncompressedSize == kZip64Marker ||
        localOffset == kZip64Marker) {
      return fail(ZipError::Unsupported, "zip64 entry " + quoteEntry(name));
    }
    if (method != kMethodStored && method != kMethodDeflate) {
      return fail(ZipError::Unsupported, "unsupported compression method " +
                                             std::to_string(method) + " for " + quoteEntry(name));
    }
    if (startDisk != 0) {
      return fail(ZipError::Unsupported, "multi-disk entry " + quoteEntry(name));
    }

    const ExtraScan centralExtra =
        scanExtraForZip64(archive, cursor + kCentralHeaderSize + nameLength, extraLength);
    if (centralExtra == ExtraScan::Zip64) {
      return fail(ZipError::Unsupported, "zip64 extra field in entry " + quoteEntry(name));
    }
    if (centralExtra == ExtraScan::Malformed) {
      return fail(ZipError::Format, "malformed extra field in entry " + quoteEntry(name));
    }

    std::string normalizedPath;
    std::string pathProblem;
    bool isDirectory = false;
    if (!normalizeEntryPath(name, normalizedPath, isDirectory, pathProblem)) {
      return fail(ZipError::UnsafePath, pathProblem + ": " + quoteEntry(name));
    }
    if (!seenPaths.insert(asciiLower(normalizedPath)).second) {
      return fail(ZipError::UnsafePath, "duplicate entry path " + quoteEntry(normalizedPath));
    }

    const std::uint32_t unixMode = externalAttributes >> 16;
    if ((unixMode & kUnixFileTypeMask) == kUnixSymlinkType) {
      return fail(ZipError::UnsafePath, "symbolic link entry " + quoteEntry(normalizedPath));
    }

    const std::uint64_t compressed = compressedSize;
    const std::uint64_t uncompressed = uncompressedSize;
    if (uncompressed > kMaxZipEntryUncompressed) {
      return fail(ZipError::TooLarge,
                  "entry " + quoteEntry(normalizedPath) + " declares " + std::to_string(uncompressed) +
                      " uncompressed bytes (limit " + std::to_string(kMaxZipEntryUncompressed) + ")");
    }
    if (uncompressed > kMaxZipTotalUncompressed ||
        totalUncompressed > kMaxZipTotalUncompressed - uncompressed) {
      return fail(ZipError::TooLarge,
                  "archive expands past " + std::to_string(kMaxZipTotalUncompressed) + " bytes");
    }
    totalUncompressed += uncompressed;

    // The central directory is authoritative, but the local header it points at must at
    // least exist, and the payload it declares must fit after that header.
    if (!fits(archiveSize, localOffset, kLocalHeaderSize) ||
        !fits(archiveSize, static_cast<std::uint64_t>(localOffset) + kLocalHeaderSize, compressed)) {
      return fail(ZipError::Format,
                  "local header or data out of bounds for " + quoteEntry(normalizedPath));
    }

    InternalEntry entry;
    entry.meta.path = std::move(normalizedPath);
    entry.meta.compressedBytes = compressed;
    entry.meta.uncompressedBytes = uncompressed;
    entry.meta.crc32 = crc;
    entry.localHeaderOffset = localOffset;
    entry.method = method;
    entry.directory = isDirectory;
    out.entries.push_back(std::move(entry));
    cursor = recordEnd;
  }

  out.totalUncompressedBytes = totalUncompressed;
  return success();
}

// ---------------------------------------------------------------------------
// Extraction
// ---------------------------------------------------------------------------

ZipResult extractDirectoryEntry(const InternalEntry& entry, const std::filesystem::path& destRoot) {
  const std::filesystem::path relative = fromUtf8(entry.meta.path);
  if (relative.is_absolute() || relative.has_root_path()) {
    return fail(ZipError::UnsafePath, "absolute entry path " + quoteEntry(entry.meta.path));
  }
  const std::filesystem::path destination = destRoot / relative;
  std::error_code error;
  std::filesystem::create_directories(destination, error);
  if (error) {
    return fail(ZipError::Io,
                "cannot create directory '" + pathText(destination) + "': " + error.message());
  }
  return success();
}

ZipResult extractFileEntry(std::span<const std::uint8_t> archive, const InternalEntry& entry,
                           const std::filesystem::path& destRoot) {
  const std::size_t archiveSize = archive.size();
  const std::string entryName = quoteEntry(entry.meta.path);
  const std::uint64_t localOffset = entry.localHeaderOffset;

  if (!fits(archiveSize, localOffset, kLocalHeaderSize)) {
    return fail(ZipError::Format, "local header out of bounds for " + entryName);
  }
  const auto* localHeader = archive.data() + static_cast<std::size_t>(localOffset);
  if (loadU32(localHeader) != kLocalHeaderSignature) {
    return fail(ZipError::Format, "bad local header signature for " + entryName);
  }
  if ((loadU16(localHeader + 6) & kFlagEncrypted) != 0) {
    return fail(ZipError::Unsupported, "encrypted entry " + entryName);
  }
  if (loadU16(localHeader + 8) != entry.method) {
    return fail(ZipError::Format, "local and central compression methods disagree for " + entryName);
  }
  const std::uint16_t nameLength = loadU16(localHeader + 26);
  const std::uint16_t extraLength = loadU16(localHeader + 28);
  const std::uint64_t dataOffset = localOffset + kLocalHeaderSize + nameLength + extraLength;
  if (!fits(archiveSize, dataOffset, entry.meta.compressedBytes)) {
    return fail(ZipError::Format, "entry data out of bounds for " + entryName);
  }

  const ExtraScan localExtra =
      scanExtraForZip64(archive, localOffset + kLocalHeaderSize + nameLength, extraLength);
  if (localExtra == ExtraScan::Zip64) {
    return fail(ZipError::Unsupported, "zip64 extra field in entry " + entryName);
  }
  if (localExtra == ExtraScan::Malformed) {
    return fail(ZipError::Format, "malformed local extra field in entry " + entryName);
  }

  const std::filesystem::path relative = fromUtf8(entry.meta.path);
  if (relative.is_absolute() || relative.has_root_path()) {
    return fail(ZipError::UnsafePath, "absolute entry path " + entryName);
  }
  for (const std::filesystem::path& part : relative) {
    if (part.empty() || part == std::filesystem::path("..")) {
      return fail(ZipError::UnsafePath, "unsafe entry path " + entryName);
    }
  }
  const std::filesystem::path destination = destRoot / relative;
  const std::filesystem::path parent = destination.parent_path();
  if (!parent.empty()) {
    std::error_code directoryError;
    std::filesystem::create_directories(parent, directoryError);
    if (directoryError) {
      return fail(ZipError::Io,
                  "cannot create directory '" + pathText(parent) + "': " + directoryError.message());
    }
  }

  // Extract beside the destination and move into place, so a failed entry never leaves a
  // half-written file where the updater would later trust it.
  std::filesystem::path tempPath = destination;
  tempPath += ".zip-part";
  std::ofstream output(tempPath, std::ios::binary | std::ios::trunc);
  if (!output) {
    return fail(ZipError::Io, "cannot open '" + pathText(tempPath) + "' for writing");
  }

  auto discardAndFail = [&output, &tempPath](ZipError error, std::string detail) -> ZipResult {
    output.close();
    std::error_code removeError;
    std::filesystem::remove(tempPath, removeError);
    return fail(error, std::move(detail));
  };

  std::uint64_t written = 0;
  uLong runningCrc = crc32(0L, Z_NULL, 0);
  bool writeFailed = false;
  bool oversized = false;
  const auto emit = [&output, &written, &runningCrc, &writeFailed, &oversized, &entry](
                        const std::uint8_t* bytes, std::size_t count) {
    if (count == 0) {
      return;
    }
    if (written > entry.meta.uncompressedBytes || count > entry.meta.uncompressedBytes - written) {
      oversized = true;
      return;
    }
    output.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(count));
    if (!output) {
      writeFailed = true;
      return;
    }
    written += count;
    runningCrc = crc32(runningCrc, reinterpret_cast<const Bytef*>(bytes), static_cast<uInt>(count));
  };

  if (entry.method == kMethodStored) {
    std::uint64_t offset = dataOffset;
    std::uint64_t remaining = entry.meta.compressedBytes;
    while (remaining > 0 && !writeFailed && !oversized) {
      const std::size_t chunk =
          static_cast<std::size_t>(std::min<std::uint64_t>(remaining, kStreamChunk));
      emit(archive.data() + static_cast<std::size_t>(offset), chunk);
      offset += chunk;
      remaining -= chunk;
    }
  } else {
    z_stream stream{};
    if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
      return discardAndFail(ZipError::DecompressFailed, "cannot initialise inflate for " + entryName);
    }
    std::array<std::uint8_t, kStreamChunk> buffer{};
    bool ended = false;
    std::uint64_t consumed = 0;
    while (!ended && !writeFailed && !oversized) {
      if (stream.avail_in == 0 && consumed < entry.meta.compressedBytes) {
        const std::uint64_t remaining = entry.meta.compressedBytes - consumed;
        const std::size_t chunk =
            static_cast<std::size_t>(std::min<std::uint64_t>(remaining, kStreamChunk));
        const std::uint8_t* next = archive.data() + static_cast<std::size_t>(dataOffset + consumed);
        stream.next_in = reinterpret_cast<Bytef*>(const_cast<std::uint8_t*>(next));
        stream.avail_in = static_cast<uInt>(chunk);
        consumed += chunk;
      }
      stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
      stream.avail_out = static_cast<uInt>(buffer.size());
      const uInt inputBefore = stream.avail_in;
      const int status = inflate(&stream, Z_NO_FLUSH);
      const std::size_t produced = buffer.size() - static_cast<std::size_t>(stream.avail_out);
      if (produced > 0) {
        emit(buffer.data(), produced);
      }
      if (status == Z_STREAM_END) {
        ended = true;
      } else if (status != Z_OK) {
        inflateEnd(&stream);
        return discardAndFail(ZipError::DecompressFailed,
                              "deflate stream failed for " + entryName + " (zlib " +
                                  std::to_string(status) + ")");
      } else if (produced == 0 && stream.avail_in == inputBefore) {
        inflateEnd(&stream);
        if (stream.avail_in == 0 && consumed >= entry.meta.compressedBytes) {
          return discardAndFail(ZipError::DecompressFailed,
                                "truncated deflate stream for " + entryName);
        }
        return discardAndFail(ZipError::DecompressFailed, "deflate stream stalled for " + entryName);
      }
    }
    inflateEnd(&stream);
  }

  if (writeFailed) {
    return discardAndFail(ZipError::Io, "cannot write '" + pathText(destination) + "'");
  }
  if (oversized) {
    return discardAndFail(ZipError::DecompressFailed,
                          "entry " + entryName + " expands past its declared size");
  }
  if (written != entry.meta.uncompressedBytes) {
    return discardAndFail(ZipError::DecompressFailed,
                          "uncompressed size mismatch for " + entryName + " (central " +
                              std::to_string(entry.meta.uncompressedBytes) + ", got " +
                              std::to_string(written) + ")");
  }
  const auto actualCrc = static_cast<std::uint32_t>(runningCrc);
  if (actualCrc != entry.meta.crc32) {
    return discardAndFail(ZipError::CrcMismatch,
                          "crc mismatch for " + entryName + " (central 0x" + hex32(entry.meta.crc32) +
                              ", got 0x" + hex32(actualCrc) + ")");
  }

  output.close();
  if (!output) {
    return discardAndFail(ZipError::Io, "cannot finish writing '" + pathText(destination) + "'");
  }

  std::error_code renameError;
  std::filesystem::rename(tempPath, destination, renameError);
  if (renameError) {
    // Some filesystems refuse to replace an existing file; the updater extracts into a
    // staging directory, but overwriting in place must still work.
    std::error_code removeError;
    std::filesystem::remove(destination, removeError);
    renameError.clear();
    std::filesystem::rename(tempPath, destination, renameError);
  }
  if (renameError) {
    std::error_code removeError;
    std::filesystem::remove(tempPath, removeError);
    return fail(ZipError::Io, "cannot move extracted data into '" + pathText(destination) +
                                  "': " + renameError.message());
  }
  return success();
}

// ---------------------------------------------------------------------------
// Whole-file input
// ---------------------------------------------------------------------------

ZipResult loadArchiveFile(const std::filesystem::path& archivePath,
                          std::vector<std::uint8_t>& bytes) {
  std::error_code sizeError;
  const std::uintmax_t fileSize = std::filesystem::file_size(archivePath, sizeError);
  if (sizeError) {
    return fail(ZipError::Io,
                "cannot read '" + pathText(archivePath) + "': " + sizeError.message());
  }
  if (fileSize > kMaxZipArchiveBytes) {
    return fail(ZipError::TooLarge, "archive '" + pathText(archivePath) + "' is " +
                                        std::to_string(fileSize) + " bytes (limit 512 MiB)");
  }
  std::ifstream input(archivePath, std::ios::binary);
  if (!input) {
    return fail(ZipError::Io, "cannot open '" + pathText(archivePath) + "' for reading");
  }
  bytes.resize(static_cast<std::size_t>(fileSize));
  if (fileSize > 0) {
    input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize));
    if (!input || static_cast<std::uintmax_t>(input.gcount()) != fileSize) {
      bytes.clear();
      return fail(ZipError::Io, "cannot read all of '" + pathText(archivePath) + "'");
    }
  }
  return success();
}

}  // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

ZipResult listArchive(std::span<const std::uint8_t> archive, ZipListing* out) {
  if (out == nullptr) {
    return fail(ZipError::Format, "null listing output");
  }
  out->entries.clear();
  out->totalUncompressedBytes = 0;
  try {
    if (archive.size() > kMaxZipArchiveBytes) {
      return fail(ZipError::TooLarge, "archive is larger than the 512 MiB limit");
    }
    InternalListing listing;
    const ZipResult parsed = parseArchive(archive, listing);
    if (!parsed) {
      return parsed;
    }
    out->entries.reserve(listing.entries.size());
    for (const InternalEntry& entry : listing.entries) {
      out->entries.push_back(entry.meta);
    }
    out->totalUncompressedBytes = listing.totalUncompressedBytes;
    return success();
  } catch (const std::bad_alloc&) {
    out->entries.clear();
    out->totalUncompressedBytes = 0;
    return fail(ZipError::TooLarge, "out of memory while listing the archive");
  } catch (...) {
    out->entries.clear();
    out->totalUncompressedBytes = 0;
    return fail(ZipError::Io, "unexpected failure while listing the archive");
  }
}

ZipResult listArchiveFile(const std::filesystem::path& archivePath, ZipListing* out) {
  if (out == nullptr) {
    return fail(ZipError::Format, "null listing output");
  }
  out->entries.clear();
  out->totalUncompressedBytes = 0;
  try {
    std::vector<std::uint8_t> bytes;
    const ZipResult loaded = loadArchiveFile(archivePath, bytes);
    if (!loaded) {
      return loaded;
    }
    return listArchive(bytes, out);
  } catch (const std::bad_alloc&) {
    out->entries.clear();
    out->totalUncompressedBytes = 0;
    return fail(ZipError::TooLarge, "out of memory while reading the archive");
  } catch (...) {
    out->entries.clear();
    out->totalUncompressedBytes = 0;
    return fail(ZipError::Io, "unexpected failure while reading '" + pathText(archivePath) + "'");
  }
}

ZipResult extractArchive(std::span<const std::uint8_t> archive,
                         const std::filesystem::path& destDir) {
  if (destDir.empty()) {
    return fail(ZipError::Io, "empty destination directory");
  }
  try {
    if (archive.size() > kMaxZipArchiveBytes) {
      return fail(ZipError::TooLarge, "archive is larger than the 512 MiB limit");
    }
    InternalListing listing;
    const ZipResult parsed = parseArchive(archive, listing);
    if (!parsed) {
      return parsed;
    }

    std::error_code directoryError;
    std::filesystem::create_directories(destDir, directoryError);
    if (directoryError) {
      return fail(ZipError::Io, "cannot create destination directory '" + pathText(destDir) +
                                    "': " + directoryError.message());
    }
    directoryError.clear();
    const bool isDirectory = std::filesystem::is_directory(destDir, directoryError);
    if (directoryError || !isDirectory) {
      return fail(ZipError::Io, "destination is not a directory: '" + pathText(destDir) + "'");
    }

    for (const InternalEntry& entry : listing.entries) {
      const ZipResult result = entry.directory ? extractDirectoryEntry(entry, destDir)
                                               : extractFileEntry(archive, entry, destDir);
      if (!result) {
        return result;
      }
    }
    return success();
  } catch (const std::bad_alloc&) {
    return fail(ZipError::TooLarge, "out of memory while extracting the archive");
  } catch (...) {
    return fail(ZipError::Io, "unexpected failure while extracting the archive");
  }
}

ZipResult extractArchiveFile(const std::filesystem::path& archivePath,
                             const std::filesystem::path& destDir) {
  try {
    std::vector<std::uint8_t> bytes;
    const ZipResult loaded = loadArchiveFile(archivePath, bytes);
    if (!loaded) {
      return loaded;
    }
    return extractArchive(bytes, destDir);
  } catch (const std::bad_alloc&) {
    return fail(ZipError::TooLarge, "out of memory while reading the archive");
  } catch (...) {
    return fail(ZipError::Io, "unexpected failure while reading '" + pathText(archivePath) + "'");
  }
}

}  // namespace akseq::update
