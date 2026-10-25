#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace akseq::update {

struct ZipEntry {
  std::string path;                    // archive path, '/' separators, no trailing slash
  std::uint64_t compressedBytes = 0;
  std::uint64_t uncompressedBytes = 0;
  std::uint32_t crc32 = 0;
};

struct ZipListing {
  std::vector<ZipEntry> entries;
  std::uint64_t totalUncompressedBytes = 0;
};

enum class ZipError : std::uint8_t {
  Ok,
  Io,
  Format,
  Unsupported,
  TooLarge,
  UnsafePath,
  CrcMismatch,
  DecompressFailed
};

struct ZipResult {
  ZipError error = ZipError::Ok;
  std::string detail;  // human-readable; names the entry/reason when error != Ok
  explicit operator bool() const noexcept { return error == ZipError::Ok; }
};

inline constexpr std::uint64_t kMaxZipArchiveBytes = 512ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxZipTotalUncompressed = 1024ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxZipEntryUncompressed = 512ull * 1024 * 1024;
inline constexpr std::size_t kMaxZipEntries = 8192;

ZipResult listArchive(std::span<const std::uint8_t> archive, ZipListing* out);
ZipResult listArchiveFile(const std::filesystem::path& archivePath, ZipListing* out);
ZipResult extractArchive(std::span<const std::uint8_t> archive, const std::filesystem::path& destDir);
ZipResult extractArchiveFile(const std::filesystem::path& archivePath, const std::filesystem::path& destDir);

}  // namespace akseq::update
