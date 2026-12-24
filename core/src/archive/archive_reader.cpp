// Archive reader for RSN (SNES SPC albums), RAR, and ZIP containers.
//
// UnRAR source code notice (license paragraph 2):
// UnRAR source code may be used in any software to handle RAR archives without limitations
// free of charge, but cannot be used to develop RAR (WinRAR) compatible archiver and to
// re-create RAR compression algorithm, which is proprietary. Distribution of modified UnRAR
// source code in separate form or as a part of other software is permitted, provided that
// full text of this paragraph, starting from "UnRAR source code" words, is included in
// license, or in documentation if license is not available, and in source code comments of
// resulting package.

#include "akseq/archive/archive_reader.h"
#include "akseq/base/sha256.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

#include <zlib.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#ifndef _UNIX
#define _UNIX
#endif
#endif
#include <dll.hpp>

namespace akseq::archive {
namespace {

constexpr std::uint32_t kZipLocalSig = 0x04034b50u;
constexpr std::uint32_t kZipCentralSig = 0x02014b50u;
constexpr std::uint32_t kZipEocdSig = 0x06054b50u;
constexpr std::uint32_t kZip64EocdLocatorSig = 0x07064b50u;
constexpr std::uint32_t kZip64EocdSig = 0x06064b50u;
constexpr std::uint16_t kZip64ExtraId = 0x0001u;
constexpr std::uint16_t kZipFlagEncrypted = 0x0001u;
constexpr std::uint16_t kZipMethodStored = 0;
constexpr std::uint16_t kZipMethodDeflate = 8;
constexpr std::uint32_t kZipMarker32 = 0xFFFFFFFFu;
constexpr std::uint16_t kZipMarker16 = 0xFFFFu;
constexpr std::size_t kZipLocalHeaderSize = 30;
constexpr std::size_t kZipCentralHeaderSize = 46;
constexpr std::size_t kZipEocdSize = 22;
constexpr std::size_t kZipMaxCommentSize = 65535;
constexpr std::size_t kStreamChunk = 64 * 1024;
constexpr std::size_t kMaxInfoBytes = 64 * 1024;
constexpr std::size_t kMaxCacheDirs = 12;

char asciiLowerChar(char ch) noexcept {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

std::string asciiLower(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    ch = asciiLowerChar(ch);
  }
  return out;
}

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (asciiLowerChar(a[i]) != asciiLowerChar(b[i])) return false;
  }
  return true;
}

std::filesystem::path fromUtf8(std::string_view text) {
#if defined(__cpp_char8_t)
  if (text.empty()) return {};
  const auto* first = reinterpret_cast<const char8_t*>(text.data());
  return std::filesystem::path(std::u8string(first, first + text.size()));
#else
  return std::filesystem::u8path(text.begin(), text.end());
#endif
}

std::string pathToUtf8(const std::filesystem::path& path) {
#if defined(__cpp_char8_t)
  const std::u8string u8 = path.u8string();
  if (u8.empty()) return {};
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
#else
  return path.u8string();
#endif
}

#ifdef _WIN32
std::string wideToUtf8(std::wstring_view wide) {
  std::string out;
  out.reserve(wide.size());
  for (std::size_t i = 0; i < wide.size(); ++i) {
    std::uint32_t cp = static_cast<std::uint16_t>(wide[i]);
    if (cp >= 0xD800u && cp <= 0xDBFFu && i + 1 < wide.size()) {
      const std::uint32_t low = static_cast<std::uint16_t>(wide[i + 1]);
      if (low >= 0xDC00u && low <= 0xDFFFu) {
        cp = 0x10000u + (((cp - 0xD800u) << 10u) | (low - 0xDC00u));
        ++i;
      }
    }
    if (cp < 0x80u) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
  }
  return out;
}
#endif

std::string sanitizeTextToUtf8(std::string_view raw) {
  // Trim trailing NULs and whitespace first.
  const std::size_t nul = raw.find('\0');
  if (nul != std::string_view::npos) {
    raw = raw.substr(0, nul);
  }
  while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' ||
                          raw.front() == '\n')) {
    raw.remove_prefix(1);
  }
  while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' ||
                          raw.back() == '\n')) {
    raw.remove_suffix(1);
  }
  if (raw.empty()) return {};

  // Check if already valid UTF-8.
  bool validUtf8 = true;
  for (std::size_t i = 0; i < raw.size();) {
    const auto b = static_cast<unsigned char>(raw[i]);
    if (b < 0x80u) {
      ++i;
    } else if ((b & 0xE0u) == 0xC0u && i + 1 < raw.size() &&
               (static_cast<unsigned char>(raw[i + 1]) & 0xC0u) == 0x80u) {
      i += 2;
    } else if ((b & 0xF0u) == 0xE0u && i + 2 < raw.size() &&
               (static_cast<unsigned char>(raw[i + 1]) & 0xC0u) == 0x80u &&
               (static_cast<unsigned char>(raw[i + 2]) & 0xC0u) == 0x80u) {
      i += 3;
    } else if ((b & 0xF8u) == 0xF0u && i + 3 < raw.size() &&
               (static_cast<unsigned char>(raw[i + 1]) & 0xC0u) == 0x80u &&
               (static_cast<unsigned char>(raw[i + 2]) & 0xC0u) == 0x80u &&
               (static_cast<unsigned char>(raw[i + 3]) & 0xC0u) == 0x80u) {
      i += 4;
    } else {
      validUtf8 = false;
      break;
    }
  }
  if (validUtf8) return std::string(raw);

  // Fallback: treat bytes >= 0x80 as ISO-8859-1 / Latin-1.
  std::string out;
  out.reserve(raw.size());
  for (const unsigned char b : raw) {
    if (b < 0x80u) {
      out.push_back(static_cast<char>(b));
    } else {
      out.push_back(static_cast<char>(0xC0u | (b >> 6u)));
      out.push_back(static_cast<char>(0x80u | (b & 0x3Fu)));
    }
  }
  return out;
}

bool isReservedWindowsDevice(std::string_view component) noexcept {
  constexpr std::string_view kReserved[] = {
      "con",  "prn",  "aux",  "nul",
      "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
      "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
  };
  const std::string_view stem = component.substr(0, component.find('.'));
  for (const std::string_view name : kReserved) {
    if (asciiEqualsIgnoreCase(stem, name)) return true;
  }
  return false;
}

bool isIllegalWindowsChar(unsigned char ch) noexcept {
  if (ch < 0x20u) return true;
  switch (ch) {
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

// Sanitizes a relative archive path into a safe, non-escaping relative path under destDir.
// Returns false if the entry should be skipped (directories, traversal `..`, __MACOSX junk, empty).
bool sanitizeArchiveEntryPath(std::string_view raw, std::string& outRel,
                              std::unordered_set<std::string>& seenLower) {
  std::string text(raw);
  std::replace(text.begin(), text.end(), '\\', '/');
  if (text.empty()) return false;
  if (text.back() == '/') return false;  // directory entry

  // Strip leading slashes or drive prefix.
  if (text.size() >= 2 &&
      ((text[0] >= 'a' && text[0] <= 'z') || (text[0] >= 'A' && text[0] <= 'Z')) &&
      text[1] == ':') {
    text.erase(0, 2);
  }
  while (!text.empty() && text.front() == '/') {
    text.erase(text.begin());
  }
  if (text.empty()) return false;

  std::vector<std::string> parts;
  std::size_t start = 0;
  for (;;) {
    const std::size_t slash = text.find('/', start);
    const std::size_t end = slash == std::string::npos ? text.size() : slash;
    std::string_view comp(text.data() + start, end - start);
    if (!comp.empty() && comp != ".") {
      if (comp == "..") return false;
      if (parts.empty() && asciiEqualsIgnoreCase(comp, "__MACOSX")) return false;
      std::string clean;
      clean.reserve(comp.size());
      for (const char ch : comp) {
        const auto uc = static_cast<unsigned char>(ch);
        clean.push_back(isIllegalWindowsChar(uc) ? '_' : ch);
      }
      while (!clean.empty() && (clean.back() == '.' || clean.back() == ' ')) {
        clean.pop_back();
      }
      if (clean.empty()) return false;
      if (isReservedWindowsDevice(clean)) {
        clean.insert(clean.begin(), '_');
      }
      parts.push_back(std::move(clean));
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  if (parts.empty()) return false;
  if (asciiEqualsIgnoreCase(parts.back(), ".DS_Store")) return false;

  std::string joined;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) joined.push_back('/');
    joined.append(parts[i]);
  }

  std::string candidate = joined;
  if (!seenLower.insert(asciiLower(candidate)).second) {
    const std::size_t lastSlash = joined.rfind('/');
    const std::size_t dot = joined.rfind('.');
    const bool hasExt = dot != std::string::npos && (lastSlash == std::string::npos || dot > lastSlash);
    const std::string stem = hasExt ? joined.substr(0, dot) : joined;
    const std::string ext = hasExt ? joined.substr(dot) : std::string();
    for (std::size_t suffix = 1; suffix < 10000; ++suffix) {
      candidate = stem + "_" + std::to_string(suffix) + ext;
      if (seenLower.insert(asciiLower(candidate)).second) break;
    }
  }
  outRel = std::move(candidate);
  return true;
}

bool isRomExtension(const std::filesystem::path& path) {
  const std::string ext = asciiLower(pathToUtf8(path.extension()));
  return ext == ".sfc" || ext == ".smc";
}

bool isMidiExtension(const std::filesystem::path& path) {
  const std::string ext = asciiLower(pathToUtf8(path.extension()));
  return ext == ".mid" || ext == ".midi" || ext == ".rmi";
}

bool isInfoTextPath(std::string_view relPath) {
  const std::size_t slash = relPath.rfind('/');
  const std::string_view leaf = slash == std::string::npos ? relPath : relPath.substr(slash + 1);
  return asciiEqualsIgnoreCase(leaf, "info.txt");
}

std::string firstAlbumLine(std::string_view infoText) {
  std::size_t pos = 0;
  while (pos < infoText.size()) {
    const std::size_t nl = infoText.find('\n', pos);
    const std::size_t end = nl == std::string_view::npos ? infoText.size() : nl;
    std::string line = sanitizeTextToUtf8(infoText.substr(pos, end - pos));
    if (!line.empty()) {
      if (line.size() > 120) line.resize(120);
      return line;
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
  return {};
}

// ---------------------------------------------------------------------------
// Little-endian readers
// ---------------------------------------------------------------------------

std::uint16_t readU16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(static_cast<unsigned>(p[0]) | (static_cast<unsigned>(p[1]) << 8u));
}

std::uint32_t readU32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(static_cast<std::uint32_t>(p[0]) |
                                    (static_cast<std::uint32_t>(p[1]) << 8u) |
                                    (static_cast<std::uint32_t>(p[2]) << 16u) |
                                    (static_cast<std::uint32_t>(p[3]) << 24u));
}

std::uint64_t readU64(const std::uint8_t* p) noexcept {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    v |= static_cast<std::uint64_t>(p[i]) << (i * 8);
  }
  return v;
}

bool rangeFits(std::size_t total, std::uint64_t offset, std::uint64_t len) noexcept {
  const auto limit = static_cast<std::uint64_t>(total);
  return offset <= limit && len <= limit - offset;
}

// ---------------------------------------------------------------------------
// RAR / RSN extraction via official UnRAR library
// ---------------------------------------------------------------------------

struct RarStreamContext {
  std::ofstream* activeFile = nullptr;
  std::uint64_t activeWritten = 0;
  std::uint64_t totalWritten = 0;
  bool captureInfo = false;
  std::string* infoOut = nullptr;
  std::string error;
};

int CALLBACK rarCallback(UINT msg, LPARAM userData, LPARAM p1, LPARAM p2) {
  auto* ctx = reinterpret_cast<RarStreamContext*>(userData);
  if (ctx == nullptr) return -1;

  switch (msg) {
    case UCM_PROCESSDATA: {
      if (p2 < 0) return -1;
      const auto chunkSize = static_cast<std::size_t>(p2);
      if (chunkSize == 0) return 1;
      if (ctx->activeWritten + chunkSize > kMaxArchiveEntryBytes) {
        ctx->error = "archive entry exceeds 256 MiB limit";
        return -1;
      }
      if (ctx->totalWritten + chunkSize > kMaxArchiveTotalBytes) {
        ctx->error = "archive exceeds 512 MiB extracted size limit";
        return -1;
      }
      const auto* bytes = reinterpret_cast<const char*>(p1);
      if (ctx->activeFile != nullptr) {
        ctx->activeFile->write(bytes, static_cast<std::streamsize>(chunkSize));
        if (!(*ctx->activeFile)) {
          ctx->error = "failed writing extracted entry";
          return -1;
        }
      }
      if (ctx->captureInfo && ctx->infoOut != nullptr && ctx->infoOut->size() < kMaxInfoBytes) {
        const std::size_t take = std::min(chunkSize, kMaxInfoBytes - ctx->infoOut->size());
        ctx->infoOut->append(bytes, take);
      }
      ctx->activeWritten += chunkSize;
      ctx->totalWritten += chunkSize;
      return 1;
    }
    case UCM_NEEDPASSWORD:
    case UCM_NEEDPASSWORDW:
      ctx->error = "archive is password-protected";
      return -1;
    case UCM_CHANGEVOLUME:
    case UCM_CHANGEVOLUMEW:
      ctx->error = "multi-volume RAR archives are not supported";
      return -1;
    default:
      return 1;
  }
}

std::string rarErrorMessage(int code) {
  switch (code) {
    case ERAR_NO_MEMORY:
      return "out of memory reading RAR archive";
    case ERAR_BAD_DATA:
      return "corrupt data or CRC mismatch in RAR archive";
    case ERAR_BAD_ARCHIVE:
      return "corrupt or incomplete RAR archive";
    case ERAR_UNKNOWN_FORMAT:
      return "unknown RAR archive format";
    case ERAR_EOPEN:
      return "cannot open RAR archive";
    case ERAR_EREAD:
      return "read error in RAR archive";
    case ERAR_MISSING_PASSWORD:
    case ERAR_BAD_PASSWORD:
      return "archive is password-protected";
    case ERAR_LARGE_DICT:
      return "RAR dictionary exceeds unpacker limit";
    default:
      return "RAR extraction error (" + std::to_string(code) + ")";
  }
}

ArchiveResult extractRar(const std::filesystem::path& archivePath,
                         const std::filesystem::path& destDir, ArchiveFormat format) {
  ArchiveResult res;
  res.archive.format = format;
  res.archive.archivePath = archivePath;
  res.archive.stagingDir = destDir;

  RarStreamContext ctx;
  ctx.infoOut = &res.archive.infoText;

  std::vector<char> commentBuf(kMaxInfoBytes, '\0');
  RAROpenArchiveDataEx openData{};
#ifdef _WIN32
  std::wstring widePath = archivePath.wstring();
  openData.ArcNameW = widePath.data();
#else
  std::string utf8Path = pathToUtf8(archivePath);
  openData.ArcName = utf8Path.data();
#endif
  openData.OpenMode = RAR_OM_EXTRACT;
  openData.CmtBuf = commentBuf.data();
  openData.CmtBufSize = static_cast<unsigned int>(commentBuf.size());
  openData.Callback = rarCallback;
  openData.UserData = reinterpret_cast<LPARAM>(&ctx);

  HANDLE arc = RAROpenArchiveEx(&openData);
  if (arc == nullptr || openData.OpenResult != ERAR_SUCCESS) {
    if (arc != nullptr) RARCloseArchive(arc);
    res.error = !ctx.error.empty() ? ctx.error : rarErrorMessage(static_cast<int>(openData.OpenResult));
    return res;
  }

  struct ArcGuard {
    HANDLE handle = nullptr;
    ~ArcGuard() {
      if (handle != nullptr) RARCloseArchive(handle);
    }
  } guard{arc};

  std::string archiveComment;
  if (openData.CmtState == 1 && openData.CmtSize > 0) {
    const std::size_t len = std::min<std::size_t>(openData.CmtSize, commentBuf.size());
    archiveComment = sanitizeTextToUtf8(std::string_view(commentBuf.data(), len));
  }

  std::unordered_set<std::string> seenLower;
  std::size_t entryCount = 0;

  RARHeaderDataEx header{};
#ifdef _WIN32
  std::vector<wchar_t> wideNameBuf(4096);
  header.FileNameEx = wideNameBuf.data();
  header.FileNameExSize = static_cast<unsigned int>(wideNameBuf.size());
#endif

  for (;;) {
    const int readRc = RARReadHeaderEx(arc, &header);
    if (readRc == ERAR_END_ARCHIVE) {
      break;
    }
    if (readRc != ERAR_SUCCESS) {
      res.error = !ctx.error.empty() ? ctx.error : rarErrorMessage(readRc);
      return res;
    }
    if (++entryCount > kMaxArchiveEntries) {
      res.error = "archive exceeds maximum entry limit";
      return res;
    }
    if ((header.Flags & RHDF_ENCRYPTED) != 0) {
      res.error = "archive contains encrypted entries";
      return res;
    }

    const bool isDirectory = (header.Flags & RHDF_DIRECTORY) != 0;
    const bool isRedirect = header.RedirType != 0;
    if (isDirectory || isRedirect) {
#ifdef _WIN32
      const int skipRc = RARProcessFileW(arc, RAR_SKIP, nullptr, nullptr);
#else
      const int skipRc = RARProcessFile(arc, RAR_SKIP, nullptr, nullptr);
#endif
      if (skipRc != ERAR_SUCCESS) {
        res.error = !ctx.error.empty() ? ctx.error : rarErrorMessage(skipRc);
        return res;
      }
      continue;
    }

    std::string rawName;
#ifdef _WIN32
    if (header.FileNameEx != nullptr && header.FileNameEx[0] != L'\0') {
      rawName = wideToUtf8(header.FileNameEx);
    } else if (header.FileNameW[0] != L'\0') {
      rawName = wideToUtf8(header.FileNameW);
    } else {
      rawName = header.FileName;
    }
#else
    rawName = header.FileName;
#endif

    std::string relPath;
    if (!sanitizeArchiveEntryPath(rawName, relPath, seenLower)) {
#ifdef _WIN32
      const int skipRc = RARProcessFileW(arc, RAR_SKIP, nullptr, nullptr);
#else
      const int skipRc = RARProcessFile(arc, RAR_SKIP, nullptr, nullptr);
#endif
      if (skipRc != ERAR_SUCCESS) {
        res.error = !ctx.error.empty() ? ctx.error : rarErrorMessage(skipRc);
        return res;
      }
      continue;
    }

    const std::filesystem::path outPath = destDir / fromUtf8(relPath);
    std::error_code ec;
    std::filesystem::create_directories(outPath.parent_path(), ec);
    if (ec) {
      res.error = "cannot create destination folder: " + ec.message();
      return res;
    }

    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
      res.error = "cannot open destination file '" + pathToUtf8(outPath) + "'";
      return res;
    }

    ctx.activeFile = &out;
    ctx.activeWritten = 0;
    ctx.captureInfo = isInfoTextPath(relPath) && res.archive.infoText.empty();

#ifdef _WIN32
    const int procRc = RARProcessFileW(arc, RAR_TEST, nullptr, nullptr);
#else
    const int procRc = RARProcessFile(arc, RAR_TEST, nullptr, nullptr);
#endif

    ctx.activeFile = nullptr;
    ctx.captureInfo = false;
    out.close();

    if (procRc != ERAR_SUCCESS || !ctx.error.empty()) {
      std::error_code rmEc;
      std::filesystem::remove(outPath, rmEc);
      res.error = !ctx.error.empty() ? ctx.error : rarErrorMessage(procRc);
      return res;
    }
  }

  if (res.archive.infoText.empty() && !archiveComment.empty()) {
    res.archive.infoText = std::move(archiveComment);
  } else {
    res.archive.infoText = sanitizeTextToUtf8(res.archive.infoText);
  }
  res.ok = true;
  return res;
}

// ---------------------------------------------------------------------------
// Tolerant ZIP extraction via zlib (supports ZIP64 & data descriptors)
// ---------------------------------------------------------------------------

void readZip64Extra(std::span<const std::uint8_t> bytes, std::uint64_t offset, std::uint16_t length,
                    std::uint64_t& uncompSize, std::uint64_t& compSize,
                    std::uint64_t& localOffset) {
  if (!rangeFits(bytes.size(), offset, length)) return;
  std::uint64_t cursor = offset;
  const std::uint64_t end = offset + length;
  while (cursor + 4 <= end) {
    const std::uint16_t id = readU16(bytes.data() + static_cast<std::size_t>(cursor));
    const std::uint16_t sz = readU16(bytes.data() + static_cast<std::size_t>(cursor + 2));
    cursor += 4;
    if (sz > end - cursor) break;
    if (id == kZip64ExtraId) {
      std::uint64_t fieldPos = cursor;
      const std::uint64_t fieldEnd = cursor + sz;
      if (uncompSize == kZipMarker32 && fieldPos + 8 <= fieldEnd) {
        uncompSize = readU64(bytes.data() + static_cast<std::size_t>(fieldPos));
        fieldPos += 8;
      }
      if (compSize == kZipMarker32 && fieldPos + 8 <= fieldEnd) {
        compSize = readU64(bytes.data() + static_cast<std::size_t>(fieldPos));
        fieldPos += 8;
      }
      if (localOffset == kZipMarker32 && fieldPos + 8 <= fieldEnd) {
        localOffset = readU64(bytes.data() + static_cast<std::size_t>(fieldPos));
      }
      return;
    }
    cursor += sz;
  }
}

ArchiveResult extractZip(const std::filesystem::path& archivePath,
                         const std::filesystem::path& destDir) {
  ArchiveResult res;
  res.archive.format = ArchiveFormat::Zip;
  res.archive.archivePath = archivePath;
  res.archive.stagingDir = destDir;

  std::error_code szEc;
  const std::uintmax_t fileSize = std::filesystem::file_size(archivePath, szEc);
  if (szEc) {
    res.error = "cannot inspect ZIP file: " + szEc.message();
    return res;
  }
  if (fileSize > kMaxArchiveTotalBytes) {
    res.error = "ZIP archive exceeds 512 MiB limit";
    return res;
  }
  if (fileSize < kZipEocdSize) {
    res.error = "file is too small to be a ZIP archive";
    return res;
  }

  std::ifstream input(archivePath, std::ios::binary);
  if (!input) {
    res.error = "cannot open ZIP archive";
    return res;
  }
  std::vector<std::uint8_t> archive(static_cast<std::size_t>(fileSize));
  if (fileSize > 0) {
    input.read(reinterpret_cast<char*>(archive.data()), static_cast<std::streamsize>(fileSize));
    if (!input || static_cast<std::uintmax_t>(input.gcount()) != fileSize) {
      res.error = "cannot read entire ZIP archive";
      return res;
    }
  }

  const std::size_t archiveSize = archive.size();
  const std::size_t lowest =
      archiveSize > kZipEocdSize + kZipMaxCommentSize ? archiveSize - (kZipEocdSize + kZipMaxCommentSize) : 0;
  std::size_t eocdPos = 0;
  bool foundEocd = false;
  for (std::size_t pos = archiveSize - kZipEocdSize;; --pos) {
    if (readU32(archive.data() + pos) == kZipEocdSig) {
      const std::uint16_t cmtLen = readU16(archive.data() + pos + 20);
      if (rangeFits(archiveSize, pos, static_cast<std::uint64_t>(kZipEocdSize) + cmtLen)) {
        eocdPos = pos;
        foundEocd = true;
        break;
      }
    }
    if (pos == lowest) break;
  }
  if (!foundEocd) {
    res.error = "ZIP end-of-central-directory record not found";
    return res;
  }

  const std::uint8_t* eocd = archive.data() + eocdPos;
  const std::uint16_t diskNum = readU16(eocd + 4);
  const std::uint16_t dirDisk = readU16(eocd + 6);
  std::uint64_t entryCount = readU16(eocd + 10);
  std::uint64_t dirSize = readU32(eocd + 12);
  std::uint64_t dirOffset = readU32(eocd + 16);

  if (diskNum != 0 || dirDisk != 0) {
    res.error = "multi-disk ZIP archives are not supported";
    return res;
  }

  if (entryCount == kZipMarker16 || dirSize == kZipMarker32 || dirOffset == kZipMarker32) {
    if (eocdPos < 20) {
      res.error = "ZIP64 locator missing";
      return res;
    }
    const std::uint8_t* loc = archive.data() + eocdPos - 20;
    if (readU32(loc) != kZip64EocdLocatorSig) {
      res.error = "ZIP64 locator signature mismatch";
      return res;
    }
    const std::uint64_t z64Offset = readU64(loc + 8);
    if (!rangeFits(archiveSize, z64Offset, 56) ||
        readU32(archive.data() + static_cast<std::size_t>(z64Offset)) != kZip64EocdSig) {
      res.error = "ZIP64 EOCD record invalid";
      return res;
    }
    const std::uint8_t* z64 = archive.data() + static_cast<std::size_t>(z64Offset);
    entryCount = readU64(z64 + 32);
    dirSize = readU64(z64 + 40);
    dirOffset = readU64(z64 + 48);
  }

  if (entryCount > kMaxArchiveEntries) {
    res.error = "ZIP archive exceeds maximum entry limit";
    return res;
  }
  if (!rangeFits(archiveSize, dirOffset, dirSize)) {
    res.error = "ZIP central directory is out of bounds";
    return res;
  }

  const std::uint64_t dirEnd = dirOffset + dirSize;
  std::uint64_t cursor = dirOffset;
  std::uint64_t totalExtracted = 0;
  std::unordered_set<std::string> seenLower;

  for (std::uint64_t i = 0; i < entryCount; ++i) {
    if (cursor > dirEnd || dirEnd - cursor < kZipCentralHeaderSize) {
      res.error = "truncated ZIP central directory";
      return res;
    }
    const std::uint8_t* cd = archive.data() + static_cast<std::size_t>(cursor);
    if (readU32(cd) != kZipCentralSig) {
      res.error = "bad ZIP central directory entry signature";
      return res;
    }

    const std::uint16_t flags = readU16(cd + 8);
    const std::uint16_t method = readU16(cd + 10);
    const std::uint32_t expectedCrc = readU32(cd + 16);
    std::uint64_t compSize = readU32(cd + 20);
    std::uint64_t uncompSize = readU32(cd + 24);
    const std::uint16_t nameLen = readU16(cd + 28);
    const std::uint16_t extraLen = readU16(cd + 30);
    const std::uint16_t commentLen = readU16(cd + 32);
    const std::uint32_t extAttr = readU32(cd + 38);
    std::uint64_t localOffset = readU32(cd + 42);

    const std::uint64_t recordEnd =
        cursor + kZipCentralHeaderSize + nameLen + extraLen + commentLen;
    if (recordEnd > dirEnd) {
      res.error = "ZIP central directory entry extends past directory";
      return res;
    }

    const std::string_view rawName(
        reinterpret_cast<const char*>(archive.data() + static_cast<std::size_t>(cursor) + kZipCentralHeaderSize),
        nameLen);
    readZip64Extra(archive, cursor + kZipCentralHeaderSize + nameLen, extraLen, uncompSize, compSize,
                   localOffset);
    cursor = recordEnd;

    const bool isDosDir = (extAttr & 0x10u) != 0 && (rawName.empty() || rawName.back() == '/');
    const std::uint32_t unixMode = extAttr >> 16u;
    const bool isUnixSymlink = (unixMode & 0xF000u) == 0xA000u;
    if (isDosDir || isUnixSymlink) {
      continue;
    }

    if ((flags & kZipFlagEncrypted) != 0) {
      res.error = "ZIP archive contains encrypted entries";
      return res;
    }

    std::string relPath;
    if (!sanitizeArchiveEntryPath(rawName, relPath, seenLower)) {
      continue;
    }

    if (method != kZipMethodStored && method != kZipMethodDeflate) {
      ++res.archive.skippedUnsupportedEntries;
      continue;
    }

    if (uncompSize > kMaxArchiveEntryBytes ||
        totalExtracted + uncompSize > kMaxArchiveTotalBytes) {
      res.error = "ZIP archive exceeds extracted size limit";
      return res;
    }

    if (!rangeFits(archiveSize, localOffset, kZipLocalHeaderSize)) {
      res.error = "ZIP local header out of bounds";
      return res;
    }
    const std::uint8_t* lh = archive.data() + static_cast<std::size_t>(localOffset);
    if (readU32(lh) != kZipLocalSig) {
      res.error = "bad ZIP local header signature";
      return res;
    }
    const std::uint16_t localNameLen = readU16(lh + 26);
    const std::uint16_t localExtraLen = readU16(lh + 28);
    const std::uint64_t dataOffset = localOffset + kZipLocalHeaderSize + localNameLen + localExtraLen;
    if (!rangeFits(archiveSize, dataOffset, compSize)) {
      res.error = "ZIP entry payload out of bounds";
      return res;
    }

    const std::filesystem::path outPath = destDir / fromUtf8(relPath);
    std::error_code dirEc;
    std::filesystem::create_directories(outPath.parent_path(), dirEc);
    if (dirEc) {
      res.error = "cannot create destination folder: " + dirEc.message();
      return res;
    }
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
      res.error = "cannot open destination file '" + pathToUtf8(outPath) + "'";
      return res;
    }

    const bool captureInfo = isInfoTextPath(relPath) && res.archive.infoText.empty();
    std::uint64_t written = 0;
    uLong runningCrc = crc32(0L, Z_NULL, 0);
    bool writeErr = false;

    const auto emit = [&](const std::uint8_t* data, std::size_t count) {
      if (count == 0) return;
      if (written + count > uncompSize) {
        writeErr = true;
        return;
      }
      out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(count));
      if (!out) {
        writeErr = true;
        return;
      }
      if (captureInfo && res.archive.infoText.size() < kMaxInfoBytes) {
        const std::size_t take = std::min(count, kMaxInfoBytes - res.archive.infoText.size());
        res.archive.infoText.append(reinterpret_cast<const char*>(data), take);
      }
      written += count;
      runningCrc = crc32(runningCrc, reinterpret_cast<const Bytef*>(data), static_cast<uInt>(count));
    };

    if (method == kZipMethodStored) {
      std::uint64_t off = dataOffset;
      std::uint64_t rem = compSize;
      while (rem > 0 && !writeErr) {
        const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(rem, kStreamChunk));
        emit(archive.data() + static_cast<std::size_t>(off), chunk);
        off += chunk;
        rem -= chunk;
      }
    } else {
      z_stream zs{};
      if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        res.error = "failed to initialize zlib inflate for ZIP entry";
        return res;
      }
      std::array<std::uint8_t, kStreamChunk> buf{};
      std::uint64_t consumed = 0;
      bool done = false;
      while (!done && !writeErr) {
        if (zs.avail_in == 0 && consumed < compSize) {
          const std::uint64_t rem = compSize - consumed;
          const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(rem, kStreamChunk));
          const std::uint8_t* ptr = archive.data() + static_cast<std::size_t>(dataOffset + consumed);
          zs.next_in = reinterpret_cast<Bytef*>(const_cast<std::uint8_t*>(ptr));
          zs.avail_in = static_cast<uInt>(chunk);
          consumed += chunk;
        }
        zs.next_out = reinterpret_cast<Bytef*>(buf.data());
        zs.avail_out = static_cast<uInt>(buf.size());
        const uInt inBefore = zs.avail_in;
        const int st = inflate(&zs, Z_NO_FLUSH);
        const std::size_t produced = buf.size() - static_cast<std::size_t>(zs.avail_out);
        if (produced > 0) emit(buf.data(), produced);
        if (st == Z_STREAM_END) {
          done = true;
        } else if (st != Z_OK || (produced == 0 && zs.avail_in == inBefore)) {
          inflateEnd(&zs);
          out.close();
          std::error_code rmEc;
          std::filesystem::remove(outPath, rmEc);
          res.error = "corrupt deflate stream in ZIP entry '" + relPath + "'";
          return res;
        }
      }
      inflateEnd(&zs);
    }

    out.close();
    if (writeErr || written != uncompSize || static_cast<std::uint32_t>(runningCrc) != expectedCrc) {
      std::error_code rmEc;
      std::filesystem::remove(outPath, rmEc);
      res.error = "ZIP CRC or size mismatch on entry '" + relPath + "'";
      return res;
    }
    totalExtracted += written;
  }

  res.archive.infoText = sanitizeTextToUtf8(res.archive.infoText);
  res.ok = true;
  return res;
}

// ---------------------------------------------------------------------------
// Post-extraction scan & cache management
// ---------------------------------------------------------------------------

void scanExtractedDirectory(ExtractedArchive& out) {
  out.extractedFiles.clear();
  out.songFiles.clear();
  out.romFiles.clear();
  out.midiFiles.clear();

  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(out.stagingDir, ec), end;
       it != end && !ec; it.increment(ec)) {
    if (it.depth() > 6) {
      it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file(ec)) continue;
    const std::filesystem::path p = it->path();
    const std::string name = pathToUtf8(p.filename());
    if (name == ".akseq-archive-ok") continue;

    out.extractedFiles.push_back(p);
    if (out.infoText.empty() && asciiEqualsIgnoreCase(name, "info.txt")) {
      std::ifstream f(p, std::ios::binary);
      if (f) {
        std::string raw(kMaxInfoBytes, '\0');
        f.read(raw.data(), static_cast<std::streamsize>(raw.size()));
        raw.resize(static_cast<std::size_t>(f.gcount()));
        out.infoText = sanitizeTextToUtf8(raw);
      }
    }
    if (isSupportedSongExtension(p)) {
      out.songFiles.push_back(p);
    } else if (isRomExtension(p)) {
      out.romFiles.push_back(p);
    } else if (isMidiExtension(p)) {
      out.midiFiles.push_back(p);
    }
  }

  std::sort(out.extractedFiles.begin(), out.extractedFiles.end(), naturalComparePaths);
  std::sort(out.songFiles.begin(), out.songFiles.end(), naturalComparePaths);
  std::sort(out.romFiles.begin(), out.romFiles.end(), naturalComparePaths);
  std::sort(out.midiFiles.begin(), out.midiFiles.end(), naturalComparePaths);

  out.albumTitle = firstAlbumLine(out.infoText);
  if (out.albumTitle.empty() && !out.archivePath.empty()) {
    out.albumTitle = pathToUtf8(out.archivePath.stem());
  }
}

void pruneOldArchiveCaches(const std::filesystem::path& cacheRoot,
                           const std::filesystem::path& keepDir) {
  std::error_code ec;
  struct CacheEntry {
    std::filesystem::path path;
    std::filesystem::file_time_type mtime;
  };
  std::vector<CacheEntry> dirs;
  for (const auto& entry : std::filesystem::directory_iterator(cacheRoot, ec)) {
    if (!entry.is_directory(ec)) continue;
    if (entry.path() == keepDir) continue;
    const std::string name = pathToUtf8(entry.path().filename());
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0) continue;
    dirs.push_back({entry.path(), entry.last_write_time(ec)});
  }
  if (dirs.size() + 1 <= kMaxCacheDirs) return;
  std::sort(dirs.begin(), dirs.end(),
            [](const CacheEntry& a, const CacheEntry& b) { return a.mtime > b.mtime; });
  for (std::size_t i = kMaxCacheDirs - 1; i < dirs.size(); ++i) {
    std::error_code rmEc;
    std::filesystem::remove_all(dirs[i].path, rmEc);
  }
}

bool isAsciiDigitsOrBlank(std::span<const std::uint8_t> span) noexcept {
  for (const std::uint8_t b : span) {
    if (b == 0 || b == ' ') continue;
    if (b < '0' || b > '9') return false;
  }
  return true;
}

int parseAsciiSeconds(std::span<const std::uint8_t> span) noexcept {
  int val = 0;
  bool anyDigit = false;
  for (const std::uint8_t b : span) {
    if (b >= '0' && b <= '9') {
      val = val * 10 + (b - '0');
      anyDigit = true;
    } else if (anyDigit) {
      break;
    }
  }
  return anyDigit ? val : 0;
}

}  // namespace

bool hasArchiveExtension(const std::filesystem::path& path) {
  const std::string ext = asciiLower(pathToUtf8(path.extension()));
  return ext == ".rsn" || ext == ".rar" || ext == ".zip";
}

bool isSupportedSongExtension(const std::filesystem::path& path) {
  const std::string ext = asciiLower(pathToUtf8(path.extension()));
  return ext == ".minipsf" || ext == ".psf" || ext == ".spc" || ext == ".mini2sf" ||
         ext == ".2sf" || ext == ".minipsf2" || ext == ".psf2" || ext == ".nes" || ext == ".it" ||
         ext == ".miniusf" || ext == ".usf";
}

ArchiveFormat detectArchiveFormat(const std::filesystem::path& path) {
  const std::string ext = asciiLower(pathToUtf8(path.extension()));
  std::ifstream f(path, std::ios::binary);
  if (f) {
    std::array<std::uint8_t, 8> hdr{};
    f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
    const auto got = static_cast<std::size_t>(f.gcount());
    if (got >= 7 && hdr[0] == 'R' && hdr[1] == 'a' && hdr[2] == 'r' && hdr[3] == '!' &&
        hdr[4] == 0x1Au && hdr[5] == 0x07u && (hdr[6] == 0x00u || hdr[6] == 0x01u)) {
      return ext == ".rsn" ? ArchiveFormat::Rsn : ArchiveFormat::Rar;
    }
    if (got >= 4 && hdr[0] == 'P' && hdr[1] == 'K' &&
        ((hdr[2] == 0x03u && hdr[3] == 0x04u) || (hdr[2] == 0x05u && hdr[3] == 0x06u))) {
      return ArchiveFormat::Zip;
    }
  }
  if (ext == ".rsn") return ArchiveFormat::Rsn;
  if (ext == ".rar") return ArchiveFormat::Rar;
  if (ext == ".zip") return ArchiveFormat::Zip;
  return ArchiveFormat::Unknown;
}

SpcTagInfo readSpcTagInfo(const std::filesystem::path& spcPath) {
  SpcTagInfo info;
  std::ifstream f(spcPath, std::ios::binary);
  if (!f) return info;

  std::array<std::uint8_t, 0x100> hdr{};
  f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
  const auto got = static_cast<std::size_t>(f.gcount());
  constexpr std::string_view kSpcPrefix = "SNES-SPC700 Sound File Data";
  if (got < 0xD2 || std::memcmp(hdr.data(), kSpcPrefix.data(), kSpcPrefix.size()) != 0) {
    return info;
  }
  if (hdr[0x23] != 0x1Au) {
    return info;
  }

  info.songTitle = sanitizeTextToUtf8(
      std::string_view(reinterpret_cast<const char*>(hdr.data() + 0x2E), 32));
  info.gameTitle = sanitizeTextToUtf8(
      std::string_view(reinterpret_cast<const char*>(hdr.data() + 0x4E), 32));

  // Distinguish text vs binary ID666 layout.
  const std::span<const std::uint8_t> lenSpan(hdr.data() + 0xA9, 3);
  const std::span<const std::uint8_t> fadeSpan(hdr.data() + 0xAC, 5);
  const bool textFieldsValid = isAsciiDigitsOrBlank(lenSpan) && isAsciiDigitsOrBlank(fadeSpan);
  const bool hasAsciiLenDigit = std::any_of(lenSpan.begin(), lenSpan.end(), [](std::uint8_t b) {
    return b >= '0' && b <= '9';
  });

  if (textFieldsValid && (hasAsciiLenDigit || hdr[0xB0] == 0 || hdr[0xB0] == ' ')) {
    info.lengthSeconds = parseAsciiSeconds(lenSpan);
    info.artist = sanitizeTextToUtf8(
        std::string_view(reinterpret_cast<const char*>(hdr.data() + 0xB1), 32));
  } else {
    const int sec = static_cast<int>(hdr[0xA9]) | (static_cast<int>(hdr[0xAA]) << 8) |
                    (static_cast<int>(hdr[0xAB]) << 16);
    if (sec > 0 && sec <= 36000) {
      info.lengthSeconds = sec;
    }
    info.artist = sanitizeTextToUtf8(
        std::string_view(reinterpret_cast<const char*>(hdr.data() + 0xB0), 32));
  }

  return info;
}

bool naturalComparePaths(const std::filesystem::path& left,
                         const std::filesystem::path& right) {
  const std::string a = pathToUtf8(left);
  const std::string b = pathToUtf8(right);
  std::size_t ia = 0;
  std::size_t ib = 0;
  while (ia < a.size() && ib < b.size()) {
    const auto ca = static_cast<unsigned char>(a[ia]);
    const auto cb = static_cast<unsigned char>(b[ib]);
    const bool da = ca >= '0' && ca <= '9';
    const bool db = cb >= '0' && cb <= '9';
    if (da && db) {
      std::size_t ja = ia;
      while (ja < a.size() && a[ja] >= '0' && a[ja] <= '9') ++ja;
      std::size_t jb = ib;
      while (jb < b.size() && b[jb] >= '0' && b[jb] <= '9') ++jb;

      std::size_t za = ia;
      while (za < ja && a[za] == '0') ++za;
      std::size_t zb = ib;
      while (zb < jb && b[zb] == '0') ++zb;

      const std::size_t lenA = ja - za;
      const std::size_t lenB = jb - zb;
      if (lenA != lenB) return lenA < lenB;
      for (std::size_t k = 0; k < lenA; ++k) {
        if (a[za + k] != b[zb + k]) return a[za + k] < b[zb + k];
      }
      if ((ja - ia) != (jb - ib)) return (ja - ia) < (jb - ib);
      ia = ja;
      ib = jb;
      continue;
    }
    const char la = asciiLowerChar(static_cast<char>(ca));
    const char lb = asciiLowerChar(static_cast<char>(cb));
    if (la != lb) return static_cast<unsigned char>(la) < static_cast<unsigned char>(lb);
    ++ia;
    ++ib;
  }
  return ia == a.size() && ib < b.size();
}

ArchiveResult extractArchiveToDirectory(const std::filesystem::path& archivePath,
                                        const std::filesystem::path& destDir) {
  ArchiveResult res;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(archivePath, ec)) {
    res.error = "archive file not found: " + pathToUtf8(archivePath);
    return res;
  }

  const ArchiveFormat format = detectArchiveFormat(archivePath);
  if (format == ArchiveFormat::Unknown) {
    res.error = "unsupported archive format: " + pathToUtf8(archivePath.filename());
    return res;
  }

  std::filesystem::create_directories(destDir, ec);
  if (ec) {
    res.error = "cannot create archive staging directory: " + ec.message();
    return res;
  }

  if (format == ArchiveFormat::Zip) {
    res = extractZip(archivePath, destDir);
  } else {
    res = extractRar(archivePath, destDir, format);
  }
  if (!res.ok) return res;

  scanExtractedDirectory(res.archive);
  return res;
}

ArchiveResult openOrExtractArchive(const std::filesystem::path& archivePath,
                                   const std::filesystem::path& cacheRoot) {
  ArchiveResult res;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(archivePath, ec)) {
    res.error = "archive file not found: " + pathToUtf8(archivePath);
    return res;
  }

  const ArchiveFormat format = detectArchiveFormat(archivePath);
  if (format == ArchiveFormat::Unknown) {
    res.error = "unsupported archive format: " + pathToUtf8(archivePath.filename());
    return res;
  }

  const std::filesystem::path canonical = std::filesystem::weakly_canonical(archivePath, ec);
  const std::uintmax_t fileSize = std::filesystem::file_size(archivePath, ec);
  const auto mtime = std::chrono::duration_cast<std::chrono::microseconds>(
                         std::filesystem::last_write_time(archivePath, ec).time_since_epoch())
                         .count();
  const std::string cacheKey = pathToUtf8(canonical.empty() ? archivePath : canonical) + "|" +
                               std::to_string(fileSize) + "|" +
                               std::to_string(static_cast<long long>(mtime));
  const std::string keyHash = akseq::base::Sha256::hexOf(cacheKey).substr(0, 16);

  const std::filesystem::path stagingDir = cacheRoot / fromUtf8(keyHash);
  const std::filesystem::path markerPath = stagingDir / ".akseq-archive-ok";
  if (std::filesystem::is_regular_file(markerPath, ec)) {
    res.ok = true;
    res.archive.format = format;
    res.archive.archivePath = archivePath;
    res.archive.stagingDir = stagingDir;
    scanExtractedDirectory(res.archive);
    std::filesystem::last_write_time(stagingDir, std::filesystem::file_time_type::clock::now(), ec);
    return res;
  }

  std::filesystem::create_directories(cacheRoot, ec);
  if (ec) {
    res.error = "cannot create archive cache directory: " + ec.message();
    return res;
  }

  const std::filesystem::path tempDir = cacheRoot / fromUtf8(keyHash + ".tmp");
  std::filesystem::remove_all(tempDir, ec);
  ec.clear();

  res = extractArchiveToDirectory(archivePath, tempDir);
  if (!res.ok) {
    std::filesystem::remove_all(tempDir, ec);
    return res;
  }

  {
    std::ofstream marker(tempDir / ".akseq-archive-ok", std::ios::binary | std::ios::trunc);
    if (marker) marker << "1\n";
  }

  std::filesystem::remove_all(stagingDir, ec);
  ec.clear();
  std::filesystem::rename(tempDir, stagingDir, ec);
  if (ec) {
    // Fallback if rename fails across handle hold: extract directly or report error.
    res.error = "cannot finalize archive staging directory: " + ec.message();
    std::filesystem::remove_all(tempDir, ec);
    res.ok = false;
    return res;
  }

  res.archive.stagingDir = stagingDir;
  scanExtractedDirectory(res.archive);
  pruneOldArchiveCaches(cacheRoot, stagingDir);
  return res;
}

}  // namespace akseq::archive
