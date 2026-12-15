#include "akseq/archive/archive_reader.h"
#include "akseq/codec/snes/akao_snes_v1.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

int gFailures = 0;

std::filesystem::path writableTestRoot() {
  std::vector<std::filesystem::path> candidates;
  std::error_code ec;
  const std::filesystem::path sysTemp = std::filesystem::temp_directory_path(ec);
  if (!ec && !sysTemp.empty()) {
    candidates.push_back(sysTemp / "8cetra-archive-reader-test");
  }
  candidates.push_back(std::filesystem::current_path() / "archive_reader_tmp");

  for (const auto& dir : candidates) {
    std::error_code probeEc;
    std::filesystem::create_directories(dir, probeEc);
    if (probeEc) continue;
    const std::filesystem::path probePath = dir / ".probe";
    std::ofstream probe(probePath, std::ios::binary | std::ios::trunc);
    if (!probe) continue;
    probe.close();
    std::filesystem::remove(probePath, probeEc);
    return dir;
  }
  return candidates.back();
}

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++gFailures;
  }
}

std::uint32_t ieeeCrc32(const std::vector<std::uint8_t>& data) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::uint8_t b : data) {
    crc ^= b;
    for (int i = 0; i < 8; ++i) {
      crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

void pushU16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void pushU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

std::vector<std::uint8_t> makeMinimalSpc(std::string_view songTitle, std::string_view gameTitle,
                                         std::string_view artist, std::string_view lengthText) {
  std::vector<std::uint8_t> spc(akseq::codec::snes::kSpcMinSize, 0);
  constexpr std::string_view kHeader = "SNES-SPC700 Sound File Data v0.30";
  std::memcpy(spc.data(), kHeader.data(), kHeader.size());
  spc[0x21] = 26;
  spc[0x22] = 26;
  spc[0x23] = 0x1A;  // ID666 tag present
  spc[0x24] = 30;
  auto copyField = [&](std::size_t off, std::size_t maxLen, std::string_view val) {
    const std::size_t n = std::min(val.size(), maxLen);
    std::memcpy(spc.data() + off, val.data(), n);
  };
  copyField(0x2E, 32, songTitle);
  copyField(0x4E, 32, gameTitle);
  copyField(0xA9, 3, lengthText);
  copyField(0xAC, 5, "5000");
  copyField(0xB1, 32, artist);
  return spc;
}

struct ZipInputEntry {
  std::string name;
  std::vector<std::uint8_t> data;
  bool useDeflate = false;
};

// RFC 1951 stored-block deflate stream (BTYPE=00) split into <= 65535-byte blocks so
// payloads larger than 64 KiB (like a 65920-byte SPC) exercise zlib inflate cleanly.
std::vector<std::uint8_t> wrapRawDeflateStored(const std::vector<std::uint8_t>& raw) {
  std::vector<std::uint8_t> out;
  std::size_t offset = 0;
  do {
    const std::size_t remain = raw.size() - offset;
    const std::uint16_t len = static_cast<std::uint16_t>(std::min<std::size_t>(remain, 65535u));
    const bool isFinal = (offset + len) == raw.size();
    const std::uint16_t nlen = static_cast<std::uint16_t>(~len);
    out.push_back(isFinal ? 0x01u : 0x00u);  // BTYPE=00
    pushU16(out, len);
    pushU16(out, nlen);
    out.insert(out.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
               raw.begin() + static_cast<std::ptrdiff_t>(offset + len));
    offset += len;
  } while (offset < raw.size());
  return out;
}

std::vector<std::uint8_t> buildSyntheticZip(const std::vector<ZipInputEntry>& entries) {
  std::vector<std::uint8_t> zip;
  struct CdRecord {
    std::string name;
    std::uint32_t crc = 0;
    std::uint32_t compSize = 0;
    std::uint32_t uncompSize = 0;
    std::uint32_t localOffset = 0;
    std::uint16_t method = 0;
  };
  std::vector<CdRecord> records;

  for (const auto& entry : entries) {
    const std::uint16_t method = entry.useDeflate ? 8u : 0u;
    const std::vector<std::uint8_t> payload =
        entry.useDeflate ? wrapRawDeflateStored(entry.data) : entry.data;
    const std::uint32_t crc = ieeeCrc32(entry.data);
    const std::uint32_t localOffset = static_cast<std::uint32_t>(zip.size());

    pushU32(zip, 0x04034b50u);
    pushU16(zip, 20u);
    pushU16(zip, 0u);
    pushU16(zip, method);
    pushU16(zip, 0u);
    pushU16(zip, 0u);
    pushU32(zip, crc);
    pushU32(zip, static_cast<std::uint32_t>(payload.size()));
    pushU32(zip, static_cast<std::uint32_t>(entry.data.size()));
    pushU16(zip, static_cast<std::uint16_t>(entry.name.size()));
    pushU16(zip, 0u);
    zip.insert(zip.end(), entry.name.begin(), entry.name.end());
    zip.insert(zip.end(), payload.begin(), payload.end());

    records.push_back({entry.name, crc, static_cast<std::uint32_t>(payload.size()),
                       static_cast<std::uint32_t>(entry.data.size()), localOffset, method});
  }

  const std::uint32_t cdOffset = static_cast<std::uint32_t>(zip.size());
  for (const auto& rec : records) {
    pushU32(zip, 0x02014b50u);
    pushU16(zip, 20u);
    pushU16(zip, 20u);
    pushU16(zip, 0u);
    pushU16(zip, rec.method);
    pushU16(zip, 0u);
    pushU16(zip, 0u);
    pushU32(zip, rec.crc);
    pushU32(zip, rec.compSize);
    pushU32(zip, rec.uncompSize);
    pushU16(zip, static_cast<std::uint16_t>(rec.name.size()));
    pushU16(zip, 0u);
    pushU16(zip, 0u);
    pushU16(zip, 0u);
    pushU16(zip, 0u);
    pushU32(zip, 0u);
    pushU32(zip, rec.localOffset);
    zip.insert(zip.end(), rec.name.begin(), rec.name.end());
  }
  const std::uint32_t cdSize = static_cast<std::uint32_t>(zip.size()) - cdOffset;

  pushU32(zip, 0x06054b50u);
  pushU16(zip, 0u);
  pushU16(zip, 0u);
  pushU16(zip, static_cast<std::uint16_t>(records.size()));
  pushU16(zip, static_cast<std::uint16_t>(records.size()));
  pushU32(zip, cdSize);
  pushU32(zip, cdOffset);
  pushU16(zip, 0u);
  return zip;
}

void testSyntheticZipAndTags(const std::filesystem::path& testRoot) {
  const std::filesystem::path root = testRoot / "synthetic";
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root, ec);

  const std::filesystem::path zipPath = root / "album.zip";
  const std::filesystem::path cacheRoot = root / "cache";
  const std::filesystem::path escapeTarget = root / "cache" / "escape.spc";

  const std::vector<std::uint8_t> spc2 =
      makeMinimalSpc("Theme of Love", "Final Fantasy IV", "Nobuo Uematsu", "123");
  const std::vector<std::uint8_t> spc10 =
      makeMinimalSpc("Battle 2", "Final Fantasy IV", "Nobuo Uematsu", "95");
  const std::string infoBody = "Final Fantasy IV Album\r\nDumped by Test\r\n";

  const std::vector<ZipInputEntry> entries = {
      {"info.txt", std::vector<std::uint8_t>(infoBody.begin(), infoBody.end()), false},
      {"disc1/track_10.spc", spc10, true},
      {"disc1/track_02.spc", spc2, false},
      {"__MACOSX/._track_02.spc", spc2, false},
      {"../escape.spc", spc2, false},
  };
  const std::vector<std::uint8_t> zipBytes = buildSyntheticZip(entries);
  {
    std::ofstream out(zipPath, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(zipBytes.data()),
              static_cast<std::streamsize>(zipBytes.size()));
  }

  check(akseq::archive::hasArchiveExtension(zipPath), "hasArchiveExtension(.zip)");
  check(akseq::archive::hasArchiveExtension("foo.RSN"), "hasArchiveExtension(.RSN)");
  check(akseq::archive::hasArchiveExtension("foo.rar"), "hasArchiveExtension(.rar)");
  check(!akseq::archive::hasArchiveExtension("foo.spc"), "!hasArchiveExtension(.spc)");

  const auto res1 = akseq::archive::openOrExtractArchive(zipPath, cacheRoot);
  check(res1.ok, "synthetic ZIP openOrExtractArchive ok");
  check(res1.archive.format == akseq::archive::ArchiveFormat::Zip, "synthetic ZIP format");
  check(res1.archive.albumTitle == "Final Fantasy IV Album", "synthetic ZIP albumTitle from info.txt");
  check(res1.archive.songFiles.size() == 2, "synthetic ZIP skips __MACOSX and traversal");
  check(!std::filesystem::exists(escapeTarget), "path traversal entry was not written outside");
  if (res1.archive.songFiles.size() == 2) {
    check(res1.archive.songFiles[0].filename() == "track_02.spc", "natural sort track_02 before track_10");
    check(res1.archive.songFiles[1].filename() == "track_10.spc", "natural sort track_10 second");
    const auto tag = akseq::archive::readSpcTagInfo(res1.archive.songFiles[0]);
    check(tag.songTitle == "Theme of Love", "ID666 song title");
    check(tag.gameTitle == "Final Fantasy IV", "ID666 game title");
    check(tag.artist == "Nobuo Uematsu", "ID666 artist");
    check(tag.lengthSeconds == 123, "ID666 length seconds");
  }

  // Second call hits cache cleanly.
  const auto res2 = akseq::archive::openOrExtractArchive(zipPath, cacheRoot);
  check(res2.ok, "synthetic ZIP cache hit ok");
  check(res2.archive.stagingDir == res1.archive.stagingDir, "cache hit reuses stagingDir");
  check(res2.archive.songFiles.size() == 2, "cache hit preserves song list");

  // Corrupt / non-archive refusal.
  const std::filesystem::path badPath = root / "bad.rsn";
  {
    std::ofstream bad(badPath, std::ios::binary);
    bad << "not a valid rar archive";
  }
  const auto badRes = akseq::archive::openOrExtractArchive(badPath, cacheRoot);
  check(!badRes.ok && !badRes.error.empty(), "corrupt RSN refused with error message");

  std::filesystem::remove_all(root, ec);
}

void testRealFixture(const std::filesystem::path& testRoot, const std::filesystem::path& path,
                     akseq::archive::ArchiveFormat expectedFormat,
                     const std::string& expectedAlbumPrefix, std::size_t minSongs,
                     bool verifySpcLoad) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    std::printf("fixture skipped (absent): %s\n", path.string().c_str());
    return;
  }

  const std::filesystem::path cacheRoot = testRoot / "fixture-cache";
  const auto res = akseq::archive::openOrExtractArchive(path, cacheRoot);
  check(res.ok, ("real archive failed: " + path.string() + " -> " + res.error).c_str());
  if (!res.ok) return;

  check(res.archive.format == expectedFormat, "real archive format matches");
  if (!expectedAlbumPrefix.empty()) {
    check(res.archive.albumTitle.rfind(expectedAlbumPrefix, 0) == 0,
          ("albumTitle mismatch for " + path.string() + ": got '" + res.archive.albumTitle + "'")
              .c_str());
  }
  check(res.archive.songFiles.size() >= minSongs,
        ("songFiles count too low for " + path.string()).c_str());

  if (verifySpcLoad && !res.archive.songFiles.empty()) {
    std::size_t validSpcs = 0;
    for (const auto& spcPath : res.archive.songFiles) {
      std::ifstream f(spcPath, std::ios::binary);
      std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
      if (akseq::codec::snes::loadSpc(bytes).ok()) {
        ++validSpcs;
      }
    }
    check(validSpcs == res.archive.songFiles.size(),
          ("all extracted SPCs failed loadSpc in " + path.string()).c_str());
    const auto firstTag = akseq::archive::readSpcTagInfo(res.archive.songFiles.front());
    check(!firstTag.songTitle.empty(),
          ("first SPC ID666 title empty in " + path.string()).c_str());
    std::printf("fixture ok: %s -> album='%s', songs=%zu, first='%s' (%ds)\n",
                path.filename().string().c_str(), res.archive.albumTitle.c_str(),
                res.archive.songFiles.size(), firstTag.songTitle.c_str(), firstTag.lengthSeconds);
  } else {
    std::printf("fixture ok: %s -> album='%s', songs=%zu\n",
                path.filename().string().c_str(), res.archive.albumTitle.c_str(),
                res.archive.songFiles.size());
  }
}

}  // namespace

int main() {
  const std::filesystem::path testRoot = writableTestRoot();
  std::error_code ec;
  std::filesystem::remove_all(testRoot, ec);
  std::filesystem::create_directories(testRoot, ec);

  testSyntheticZipAndTags(testRoot);

  testRealFixture(testRoot, R"(I:\Music Work\SPC\ff4\ff4.rsn)", akseq::archive::ArchiveFormat::Rsn,
                  "Final Fantasy 4", 65, true);
  testRealFixture(testRoot, R"(I:\Music Work\SPC\sd3.rsn)", akseq::archive::ArchiveFormat::Rsn,
                  "Seiken Densetsu 3", 70, true);
  testRealFixture(testRoot, R"(I:\Music Work\SPC\chrono-trigger-snes-[SPC-ID6132].rar)",
                  akseq::archive::ArchiveFormat::Rar, "Chrono Trigger", 90, true);
  testRealFixture(testRoot, R"(I:\Music Work\SPC\ff4_extracted\ff4_extracted.rar)",
                  akseq::archive::ArchiveFormat::Rar, "", 10, false);
  testRealFixture(testRoot, R"(I:\Music Work\SPC\f-zero\F-Zero (EMU).zophar.zip)",
                  akseq::archive::ArchiveFormat::Zip, "", 17, true);
  testRealFixture(testRoot, R"(I:\Music Work\SPC\classics\nes_snes_classicedition_spc.zip)",
                  akseq::archive::ArchiveFormat::Zip, "", 2, true);

  std::filesystem::remove_all(testRoot, ec);

  if (gFailures > 0) {
    std::fprintf(stderr, "archive_reader: %d failure(s)\n", gFailures);
    return 1;
  }
  std::printf("archive_reader: PASS\n");
  return 0;
}
