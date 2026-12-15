#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace akseq::archive {

enum class ArchiveFormat : std::uint8_t {
  Unknown,
  Zip,
  Rar,
  Rsn,
};

struct SpcTagInfo {
  std::string songTitle;
  std::string gameTitle;
  std::string artist;
  int lengthSeconds = 0;
};

struct ExtractedArchive {
  ArchiveFormat format = ArchiveFormat::Unknown;
  std::filesystem::path archivePath;
  std::filesystem::path stagingDir;
  std::string albumTitle;
  std::string infoText;
  std::vector<std::filesystem::path> extractedFiles;
  std::vector<std::filesystem::path> songFiles;
  std::vector<std::filesystem::path> romFiles;
  std::vector<std::filesystem::path> midiFiles;
  std::size_t skippedUnsupportedEntries = 0;
};

struct ArchiveResult {
  bool ok = false;
  std::string error;
  ExtractedArchive archive;
};

inline constexpr std::size_t kMaxArchiveEntries = 16384;
inline constexpr std::uint64_t kMaxArchiveEntryBytes = 256ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxArchiveTotalBytes = 512ull * 1024 * 1024;

[[nodiscard]] bool hasArchiveExtension(const std::filesystem::path& path);
[[nodiscard]] bool isSupportedSongExtension(const std::filesystem::path& path);
[[nodiscard]] ArchiveFormat detectArchiveFormat(const std::filesystem::path& path);
[[nodiscard]] SpcTagInfo readSpcTagInfo(const std::filesystem::path& spcPath);
[[nodiscard]] bool naturalComparePaths(const std::filesystem::path& left,
                                       const std::filesystem::path& right);

[[nodiscard]] ArchiveResult extractArchiveToDirectory(const std::filesystem::path& archivePath,
                                                        const std::filesystem::path& destDir);

[[nodiscard]] ArchiveResult openOrExtractArchive(const std::filesystem::path& archivePath,
                                                   const std::filesystem::path& cacheRoot);

}  // namespace akseq::archive
