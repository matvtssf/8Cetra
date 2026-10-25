// FF7 disc-image reading — SEE ff7_iso.h FOR THE CONTRACT, THE PLAYBACK IMAGE AND THE EFFECTS' EVIDENCE.
//
// THE SHAPE OF THIS FILE, top to bottom:
//   1. file I/O and little-endian helpers;
//   2. the sector layer (.iso 2048 / raw 2352 mode 1 and mode 2) and `.cue` resolution;
//   3. the ISO9660 walk (primary volume descriptor, directory records, extents);
//   4. FF7 identification from the disc's own SOUND/ files;
//   5. AKAO discovery over the files' own bytes and over their gzip / LZSS payloads, validated by decoding;
//   6. SOUND/EFFECT.ALL: the driver's offset table, its one-shot streams, and the minimal AKAO wrapper;
//   7. the same flattened program image `FF7PSF` uses, assembled from the disc's INSTR files, and `decodeAt`.
//
// Everything is driven by structures the game itself carries (ISO directory records, the AKAO header, the
// EFFECT.ALL offset table) or by the fixture's measured image layout. No sector table of a particular disc
// revision is trusted, and the tests build synthetic discs to prove each rule.
//
// The project compiles with /W4 /permissive- (and -Wall -Wextra -Wpedantic elsewhere), so the code stays away
// from narrowing conversions and reads every field explicitly.

#include "akseq/codec/psx/ff7_iso.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::codec::psx {

namespace {

namespace fs = std::filesystem;
using ByteVec = std::vector<std::uint8_t>;

constexpr std::size_t kNoFile = std::numeric_limits<std::size_t>::max();

// Bounds. A crafted image must never ask for unbounded memory or unbounded work.
constexpr std::size_t kMaxSoundFileBytes = 16u * 1024u * 1024u;   // the four INSTR files are < 0.5 MB each
constexpr std::size_t kMaxCarrierBytes = 64u * 1024u * 1024u;     // per-file scan/decode cap
constexpr std::size_t kMaxInflateBytes = 64u * 1024u * 1024u;     // a gzip payload's output cap
constexpr std::size_t kMaxLzssBytes = 64u * 1024u * 1024u;        // an LZSS payload's output cap
constexpr std::size_t kMaxIsoFiles = 20000;
constexpr std::size_t kMaxIsoDirectoryBytes = 16u * 1024u * 1024u;
constexpr std::size_t kMaxBootFileBytes = 64u * 1024u;
constexpr int kMaxIsoDepth = 8;
constexpr std::size_t kIsoSector = 2048;
constexpr std::size_t kRawSector = 2352;
constexpr std::uint64_t kPrimaryVolumeDescriptorLba = 16;

// ---------------------------------------------------------------------------
// Result helpers and little-endian readers
// ---------------------------------------------------------------------------

template <class T>
base::Result<T> fail(base::Code code, std::string detail, std::uint64_t offset = 0) {
  base::Result<T> result;
  result.error.code = code;
  result.error.detail = std::move(detail);
  result.error.offset = offset;
  return result;
}

template <class T>
base::Result<T> success(T value) {
  base::Result<T> result;
  result.value = std::move(value);
  return result;
}

std::uint16_t read16(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[at]) |
                                    (static_cast<std::uint16_t>(data[at + 1]) << 8));
}

std::uint32_t read32(std::span<const std::uint8_t> data, std::size_t at) {
  return static_cast<std::uint32_t>(data[at]) | (static_cast<std::uint32_t>(data[at + 1]) << 8) |
         (static_cast<std::uint32_t>(data[at + 2]) << 16) |
         (static_cast<std::uint32_t>(data[at + 3]) << 24);
}

void write16(ByteVec& out, std::size_t at, std::uint16_t value) {
  out[at + 0] = static_cast<std::uint8_t>(value & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void write32(ByteVec& out, std::size_t at, std::uint32_t value) {
  out[at + 0] = static_cast<std::uint8_t>(value & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  out[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

std::string hex32(std::uint32_t value) {
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%X", value);
  return buffer;
}

std::string sizeText(std::uint64_t bytes) {
  return std::to_string(bytes);
}

std::string upperAscii(std::string text) {
  for (char& c : text) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return text;
}

std::string lowerAscii(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return text;
}

bool startsWith(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

std::string trimSpaces(std::string text) {
  std::size_t begin = 0;
  while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r')) ++begin;
  std::size_t end = text.size();
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) --end;
  return text.substr(begin, end - begin);
}

// ---------------------------------------------------------------------------
// File I/O
// ---------------------------------------------------------------------------

base::Result<std::uint64_t> fileSizeOf(const fs::path& path) {
  std::error_code error;
  const std::uintmax_t bytes = fs::file_size(path, error);
  if (error) {
    return fail<std::uint64_t>(base::Code::Io, "cannot stat " + akseq::base::pathText(path) + ": " + error.message());
  }
  return success(static_cast<std::uint64_t>(bytes));
}

base::Result<ByteVec> readWholeFile(const fs::path& path, std::size_t cap) {
  auto bytes = fileSizeOf(path);
  if (!bytes.ok()) return fail<ByteVec>(bytes.error.code, bytes.error.detail);
  if (bytes.value > cap) {
    return fail<ByteVec>(base::Code::CorruptHeader,
                         akseq::base::pathText(path) + " is " + sizeText(bytes.value) + " bytes, beyond the " +
                             sizeText(cap) + "-byte cap this reader accepts");
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) return fail<ByteVec>(base::Code::Io, "cannot open " + akseq::base::pathText(path));
  ByteVec content(static_cast<std::size_t>(bytes.value));
  if (!content.empty()) {
    in.read(reinterpret_cast<char*>(content.data()), static_cast<std::streamsize>(content.size()));
    if (!in) return fail<ByteVec>(base::Code::Io, "cannot read " + akseq::base::pathText(path));
  }
  return success(std::move(content));
}

// ---------------------------------------------------------------------------
// The sector layer: 2048-byte user-data sectors, or a raw 2352-byte track
// ---------------------------------------------------------------------------

// How the opened file's sectors map to ISO user data. `baseOffset` lets a `.cue` name a data track that is not
// at the file's start. `userByteOffset` in every read below is in the image's 2048-byte USER-DATA space: LBA 0
// user byte 0 is offset 0 there, whatever the physical sector form.
struct SectorLayout {
  DiscImageFormat format = DiscImageFormat::Unknown;
  std::uint64_t baseOffset = 0;   // byte offset of the track inside the opened file
  std::uint32_t sectorBytes = kIsoSector;
  std::uint32_t userOffset = 0;   // within a 2352-byte raw sector (16 mode 1, 24 mode 2 form 1)
  std::uint32_t userBytes = kIsoSector;
};

base::Result<ByteVec> readUserRange(const fs::path& imagePath, const SectorLayout& layout,
                                    std::uint64_t userByteOffset, std::uint64_t size, std::size_t cap) {
  if (size > cap) {
    return fail<ByteVec>(base::Code::CorruptHeader,
                         "reading " + sizeText(size) + " bytes from " + akseq::base::pathText(imagePath) +
                             " exceeds the " + sizeText(cap) + "-byte read cap");
  }
  auto fileBytes = fileSizeOf(imagePath);
  if (!fileBytes.ok()) return fail<ByteVec>(fileBytes.error.code, fileBytes.error.detail);
  std::ifstream in(imagePath, std::ios::binary);
  if (!in) return fail<ByteVec>(base::Code::Io, "cannot open " + akseq::base::pathText(imagePath));

  ByteVec out(static_cast<std::size_t>(size));
  std::size_t done = 0;
  while (done < size) {
    const std::uint64_t position = userByteOffset + done;
    std::uint64_t absolute = 0;
    std::size_t take = 0;
    if (layout.sectorBytes == kIsoSector) {
      take = static_cast<std::size_t>(std::min<std::uint64_t>(size - done, 64u * 1024u));
      absolute = layout.baseOffset + position;
    } else {
      const std::uint64_t lba = position / layout.userBytes;
      const std::uint64_t within = position % layout.userBytes;
      take = static_cast<std::size_t>(
          std::min<std::uint64_t>(size - done, static_cast<std::uint64_t>(layout.userBytes) - within));
      absolute = layout.baseOffset + lba * layout.sectorBytes + layout.userOffset + within;
    }
    if (absolute + take > fileBytes.value) {
      return fail<ByteVec>(base::Code::CorruptHeader,
                           "a file extent runs past the end of " + akseq::base::pathText(imagePath) + " (" +
                               sizeText(fileBytes.value) + " bytes)",
                           position);
    }
    in.seekg(static_cast<std::streamoff>(absolute), std::ios::beg);
    if (!in) return fail<ByteVec>(base::Code::Io, "cannot seek in " + akseq::base::pathText(imagePath));
    in.read(reinterpret_cast<char*>(out.data() + done), static_cast<std::streamsize>(take));
    if (!in) return fail<ByteVec>(base::Code::Io, "cannot read " + akseq::base::pathText(imagePath));
    done += take;
  }
  return success(std::move(out));
}

bool looksLikePrimaryVolumeDescriptor(std::span<const std::uint8_t> sector) {
  return sector.size() >= 8 && sector[0] == 1 && std::memcmp(sector.data() + 1, "CD001", 5) == 0;
}

// A `.cue`'s first DATA track. A cue may name audio tracks before the data track, so the type is parsed
// rather than assumed.
struct CueChoice {
  fs::path imagePath;
  SectorLayout layout;
  bool valid = false;
};

std::optional<std::uint64_t> parseMsf(std::string_view text, std::uint32_t sectorBytes) {
  // "mm:ss:ff" into a byte offset, using the track's own sector size. Parsed by hand: the C library's sscanf is
  // flagged as unsafe by MSVC's CRT and there is nothing here it would buy.
  std::uint32_t parts[3] = {0, 0, 0};
  std::size_t part = 0;
  std::size_t digits = 0;
  for (const char c : text) {
    if (c >= '0' && c <= '9') {
      if (digits >= 6) return std::nullopt;
      parts[part] = parts[part] * 10u + static_cast<std::uint32_t>(c - '0');
      ++digits;
    } else if (c == ':') {
      if (digits == 0 || part >= 2) return std::nullopt;
      digits = 0;
      ++part;
    } else {
      return std::nullopt;
    }
  }
  if (part != 2 || digits == 0) return std::nullopt;
  if (parts[1] > 59 || parts[2] > 74) return std::nullopt;
  const std::uint64_t sectors =
      (static_cast<std::uint64_t>(parts[0]) * 60u + parts[1]) * 75u + parts[2];
  return sectors * sectorBytes;
}

base::Result<CueChoice> parseCue(const fs::path& cuePath) {
  auto text = readWholeFile(cuePath, 256u * 1024u);
  if (!text.ok()) return fail<CueChoice>(text.error.code, text.error.detail);

  const std::string body(reinterpret_cast<const char*>(text.value.data()), text.value.size());
  CueChoice choice;
  fs::path currentFile;
  SectorLayout trackLayout;
  bool haveTrack = false;

  std::size_t at = 0;
  while (at <= body.size()) {
    const std::size_t end = body.find('\n', at);
    const std::string line =
        trimSpaces(body.substr(at, end == std::string::npos ? std::string::npos : end - at));
    at = (end == std::string::npos) ? body.size() + 1 : end + 1;
    if (line.empty()) continue;
    const std::string upper = upperAscii(line);

    if (startsWith(upper, "FILE ")) {
      // FILE "name.bin" BINARY / FILE name.iso BINARY
      const std::string rest = trimSpaces(line.substr(5));
      std::string name;
      if (!rest.empty() && rest[0] == '"') {
        const std::size_t close = rest.find('"', 1);
        if (close == std::string::npos) {
          return fail<CueChoice>(base::Code::CorruptHeader,
                                 "unterminated quoted FILE name in " + akseq::base::pathText(cuePath));
        }
        name = rest.substr(1, close - 1);
      } else {
        const std::size_t space = rest.find(' ');
        name = (space == std::string::npos) ? rest : rest.substr(0, space);
      }
      currentFile = fs::path(name);
      if (currentFile.is_relative()) currentFile = cuePath.parent_path() / currentFile;
      haveTrack = false;
    } else if (startsWith(upper, "TRACK ")) {
      if (choice.valid) continue;  // only the first data track matters
      // TRACK nn TYPE
      const std::string rest = trimSpaces(line.substr(6));
      const std::size_t numberEnd = rest.find(' ');
      if (numberEnd == std::string::npos) continue;
      std::string type = trimSpaces(rest.substr(numberEnd + 1));
      const std::size_t typeEnd = type.find(' ');
      if (typeEnd != std::string::npos) type.resize(typeEnd);
      type = upperAscii(type);
      if (type == "AUDIO") {
        haveTrack = false;
        continue;
      }
      SectorLayout candidate;
      if (type == "MODE1/2352") {
        candidate = SectorLayout{DiscImageFormat::Raw2352, 0, kRawSector, 16, kIsoSector};
      } else if (type == "MODE2/2352") {
        candidate = SectorLayout{DiscImageFormat::Raw2352, 0, kRawSector, 24, kIsoSector};
      } else if (type == "MODE1/2048" || type == "MODE2/2048") {
        candidate = SectorLayout{DiscImageFormat::Iso9660, 0, kIsoSector, 0, kIsoSector};
      } else {
        return fail<CueChoice>(base::Code::UnsupportedVersion,
                               "the first data track of " + akseq::base::pathText(cuePath) + " is " + type +
                                   ", which this reader does not handle (expected MODE1/2352, MODE2/2352, "
                                   "MODE1/2048 or MODE2/2048)");
      }
      trackLayout = candidate;
      haveTrack = true;
    } else if (startsWith(upper, "INDEX ")) {
      if (!haveTrack || choice.valid) continue;
      // INDEX 01 mm:ss:ff
      const std::string rest = trimSpaces(line.substr(6));
      const std::size_t numberEnd = rest.find(' ');
      if (numberEnd == std::string::npos) continue;
      if (rest.substr(0, numberEnd) != "01") continue;
      const std::string time = trimSpaces(rest.substr(numberEnd + 1));
      auto offset = parseMsf(time, trackLayout.sectorBytes);
      if (!offset.has_value()) {
        return fail<CueChoice>(base::Code::CorruptHeader,
                               "cannot read INDEX 01 time \"" + time + "\" in " + akseq::base::pathText(cuePath));
      }
      trackLayout.baseOffset = *offset;
      choice.imagePath = currentFile;
      choice.layout = trackLayout;
      choice.valid = true;
    }
  }

  if (!choice.valid) {
    return fail<CueChoice>(base::Code::BadSignature, akseq::base::pathText(cuePath) + " names no data track");
  }
  std::error_code error;
  if (!fs::is_regular_file(choice.imagePath, error)) {
    return fail<CueChoice>(base::Code::Io,
                           "the cue's data track names " + akseq::base::pathText(choice.imagePath) + ", which does not exist");
  }
  return success(std::move(choice));
}

struct DiscImage {
  fs::path openedPath;  // the file actually read (the cue's image when a cue was opened)
  SectorLayout layout;
  std::uint64_t imageBytes = 0;
  std::string volumeLabel;
  std::string systemIdentifier;
  std::string bootExecutable;
  std::vector<Ff7DiscFile> files;
};

// Strip an ISO9660 version suffix (";1") and a trailing '.' from a directory-record name and upper-case it, so
// a lookup by the game's own path is stable across mastering tools.
std::string normalizeIsoName(std::string name) {
  const std::size_t semicolon = name.find(';');
  if (semicolon != std::string::npos) name.resize(semicolon);
  while (!name.empty() && name.back() == '.') name.pop_back();
  return upperAscii(name);
}

base::Result<DiscImage> walkIso(const fs::path& imagePath, const SectorLayout& layout, std::uint64_t fileBytes) {
  DiscImage disc;
  disc.openedPath = imagePath;
  disc.layout = layout;
  disc.imageBytes = fileBytes;

  auto pvd = readUserRange(imagePath, layout, kPrimaryVolumeDescriptorLba * kIsoSector, kIsoSector, kIsoSector);
  if (!pvd.ok()) return fail<DiscImage>(pvd.error.code, pvd.error.detail);
  if (!looksLikePrimaryVolumeDescriptor(pvd.value)) {
    return fail<DiscImage>(base::Code::BadSignature,
                           akseq::base::pathText(imagePath) + " does not hold an ISO9660 primary volume descriptor at LBA 16");
  }
  const std::span<const std::uint8_t> descriptor(pvd.value);
  disc.volumeLabel = trimSpaces(std::string(reinterpret_cast<const char*>(descriptor.data() + 40), 32));
  disc.systemIdentifier = trimSpaces(std::string(reinterpret_cast<const char*>(descriptor.data() + 8), 32));

  struct DirectoryTask {
    std::uint32_t extent = 0;
    std::uint32_t bytes = 0;
    std::string prefix;
    int depth = 0;
  };

  const std::uint32_t rootExtent = read32(descriptor, 156 + 2);
  const std::uint32_t rootBytes = read32(descriptor, 156 + 10);
  if ((descriptor[156 + 25] & 0x02u) == 0) {
    return fail<DiscImage>(base::Code::CorruptHeader,
                           "the ISO9660 primary volume descriptor has no root directory");
  }

  std::vector<DirectoryTask> tasks;
  tasks.push_back(DirectoryTask{rootExtent, rootBytes, std::string(), 0});
  std::set<std::uint32_t> visitedExtents;

  while (!tasks.empty()) {
    const DirectoryTask task = std::move(tasks.back());
    tasks.pop_back();
    if (!visitedExtents.insert(task.extent).second) continue;
    auto data = readUserRange(imagePath, layout, static_cast<std::uint64_t>(task.extent) * kIsoSector, task.bytes,
                              kMaxIsoDirectoryBytes);
    if (!data.ok()) return fail<DiscImage>(data.error.code, data.error.detail);

    std::size_t at = 0;
    while (at < data.value.size()) {
      if (data.value[at] == 0) {
        const std::size_t nextSector = (at / kIsoSector + 1) * kIsoSector;
        if (nextSector <= at) break;
        at = nextSector;
        continue;
      }
      const std::size_t recordBytes = data.value[at];
      if (recordBytes < 34 || at + recordBytes > data.value.size()) {
        return fail<DiscImage>(base::Code::CorruptHeader,
                               "malformed ISO9660 directory record in " + akseq::base::pathText(imagePath) + " at directory " +
                                   hex32(task.extent),
                               at);
      }
      const std::span<const std::uint8_t> record(data.value.data() + at, recordBytes);
      const std::uint32_t extent = read32(record, 2);
      const std::uint32_t bytes = read32(record, 10);
      const std::uint8_t flags = record[25];
      const std::uint8_t nameBytes = record[32];
      if (static_cast<std::size_t>(33) + nameBytes > recordBytes) {
        return fail<DiscImage>(base::Code::CorruptHeader,
                               "malformed ISO9660 file name in " + akseq::base::pathText(imagePath) + " at directory " +
                                   hex32(task.extent),
                               at);
      }
      std::string name(reinterpret_cast<const char*>(record.data() + 33), nameBytes);
      at += recordBytes;

      if (nameBytes == 1 && (static_cast<std::uint8_t>(name[0]) == 0 || static_cast<std::uint8_t>(name[0]) == 1)) {
        continue;  // "." and ".."
      }
      name = normalizeIsoName(std::move(name));
      if (name.empty()) continue;

      if ((flags & 0x02u) != 0) {
        if (task.depth + 1 > kMaxIsoDepth) continue;
        tasks.push_back(DirectoryTask{extent, bytes, task.prefix + name + "/", task.depth + 1});
        continue;
      }
      if ((flags & 0x80u) != 0) continue;  // multi-extent file: FF7 does not use it, so it is not guessed at

      if (disc.files.size() >= kMaxIsoFiles) {
        return fail<DiscImage>(base::Code::CorruptHeader,
                               "the ISO9660 walk found more than " + sizeText(kMaxIsoFiles) + " files");
      }
      Ff7DiscFile file;
      file.path = task.prefix + name;
      file.offset = static_cast<std::uint64_t>(extent) * kIsoSector;
      file.size = bytes;
      disc.files.push_back(std::move(file));
    }
  }

  std::sort(disc.files.begin(), disc.files.end(),
            [](const Ff7DiscFile& a, const Ff7DiscFile& b) { return a.path < b.path; });

  // SYSTEM.CNF's BOOT line names the game's own executable; it is cheap identification evidence and the only
  // "which disc program" fact a SYSTEM.CNF carries (FF7 does not state a disc number there).
  for (const Ff7DiscFile& file : disc.files) {
    if (file.path != "SYSTEM.CNF") continue;
    auto text = readUserRange(imagePath, layout, file.offset, file.size, kMaxBootFileBytes);
    if (!text.ok()) break;
    const std::string body(reinterpret_cast<const char*>(text.value.data()), text.value.size());
    std::size_t begin = 0;
    while (begin <= body.size()) {
      const std::size_t end = body.find('\n', begin);
      const std::string line =
          trimSpaces(body.substr(begin, end == std::string::npos ? std::string::npos : end - begin));
      const std::string upper = upperAscii(line);
      if (startsWith(upper, "BOOT")) {
        const std::size_t equals = line.find('=');
        if (equals != std::string::npos) {
          std::string target = trimSpaces(line.substr(equals + 1));
          const std::string targetUpper = upperAscii(target);
          if (startsWith(targetUpper, "CDROM0:\\")) {
            target = target.substr(8);
          } else if (startsWith(targetUpper, "CDROM:\\")) {
            target = target.substr(7);
          }
          const std::size_t semicolon = target.find(';');
          if (semicolon != std::string::npos) target.resize(semicolon);
          target = trimSpaces(target);
          for (char& c : target) {
            if (c == '\\') c = '/';
          }
          disc.bootExecutable = target;
        }
        break;
      }
      if (end == std::string::npos) break;
      begin = end + 1;
    }
    break;
  }
  return success(std::move(disc));
}

base::Result<DiscImage> openDiscImage(const fs::path& imagePath) {
  std::error_code error;
  if (!fs::is_regular_file(imagePath, error)) {
    return fail<DiscImage>(base::Code::Io, "cannot open " + akseq::base::pathText(imagePath) + ": not a regular file");
  }
  auto openedBytes = fileSizeOf(imagePath);
  if (!openedBytes.ok()) return fail<DiscImage>(openedBytes.error.code, openedBytes.error.detail);

  // A `.cue` resolves to the file holding its first data track; the track's mode fixes the sector layout.
  fs::path resolvedPath = imagePath;
  std::optional<SectorLayout> cueLayout;
  if (lowerAscii(akseq::base::pathText(imagePath.extension())) == ".cue") {
    auto cue = parseCue(imagePath);
    if (!cue.ok()) return fail<DiscImage>(cue.error.code, cue.error.detail);
    resolvedPath = cue.value.imagePath;
    cueLayout = cue.value.layout;
    auto trackBytes = fileSizeOf(resolvedPath);
    if (!trackBytes.ok()) return fail<DiscImage>(trackBytes.error.code, trackBytes.error.detail);
    openedBytes = trackBytes;
  }

  const auto pvdLooksValid = [&](const SectorLayout& layout) {
    auto pvd =
        readUserRange(resolvedPath, layout, kPrimaryVolumeDescriptorLba * kIsoSector, kIsoSector, kIsoSector);
    return pvd.ok() && looksLikePrimaryVolumeDescriptor(pvd.value);
  };

  std::optional<SectorLayout> layout = cueLayout;
  if (layout.has_value()) {
    if (!pvdLooksValid(*layout)) {
      return fail<DiscImage>(
          base::Code::BadSignature,
          akseq::base::pathText(imagePath) +
              " names a data track, but its LBA 16 is not an ISO9660 primary volume descriptor");
    }
  } else {
    if (openedBytes.value >= 17u * kIsoSector && openedBytes.value % kIsoSector == 0) {
      const SectorLayout candidate{DiscImageFormat::Iso9660, 0, kIsoSector, 0, kIsoSector};
      if (pvdLooksValid(candidate)) layout = candidate;
    }
    if (!layout.has_value() && openedBytes.value >= 17u * kRawSector) {
      for (const std::uint32_t userOffset : {std::uint32_t{16}, std::uint32_t{24}}) {
        const SectorLayout candidate{DiscImageFormat::Raw2352, 0, kRawSector, userOffset, kIsoSector};
        if (!pvdLooksValid(candidate)) continue;
        layout = candidate;
        break;
      }
    }
    if (!layout.has_value()) {
      return fail<DiscImage>(
          base::Code::BadSignature,
          akseq::base::pathText(imagePath) +
              " is not an ISO9660 disc image this reader recognises (no \"CD001\" primary volume descriptor at "
              "LBA 16 in either 2048-byte or raw-2352 form)");
    }
  }

  return walkIso(resolvedPath, *layout, openedBytes.value);
}

std::optional<std::size_t> findDiscFile(const std::vector<Ff7DiscFile>& files, std::string_view path) {
  const std::string wanted = upperAscii(std::string(path));
  for (std::size_t i = 0; i < files.size(); ++i) {
    if (files[i].path == wanted) return i;
  }
  return std::nullopt;
}

base::Result<ByteVec> readDiscFile(const DiscImage& disc, std::size_t index, std::size_t cap) {
  if (index >= disc.files.size()) return fail<ByteVec>(base::Code::Io, "disc file index out of range");
  const Ff7DiscFile& file = disc.files[index];
  return readUserRange(disc.openedPath, disc.layout, file.offset, file.size, cap);
}

// ---------------------------------------------------------------------------
// FF7 identification from the disc's own SOUND/ files
// ---------------------------------------------------------------------------

// The instrument collections, read and validated. The two collections' own headers and articulation tables have
// to agree — `INSTR.ALL`'s DMA destination is the first articulation's SPU start address, and `INSTR2.ALL`'s is
// INSTR2's — because that agreement is what says "this is an AKAO instrument set", not just "a file named
// INSTR.ALL". Anything that does not agree is a named refusal, never a partial load.
struct SoundContent {
  std::size_t instrAllFile = kNoFile;
  std::size_t instrDatFile = kNoFile;
  std::size_t instr2AllFile = kNoFile;
  std::size_t instr2DatFile = kNoFile;
  std::size_t effectAllFile = kNoFile;
  ByteVec instrAll;
  ByteVec instrDat;
  ByteVec instr2All;
  ByteVec instr2Dat;
  ByteVec effectAll;
  bool hasEffectAll = false;
  bool hasInstr2 = false;
  std::string evidence;
};

// A collection header is `u32 spuDest, u32 sampleBytes, 8 unknown bytes`, then the sample body. The body has to
// fit the file and the destination has to be inside SPU RAM; the articulation table is validated by the caller
// because its first record is what ties it to the destination.
bool validCollectionHeader(std::span<const std::uint8_t> collection, std::uint32_t* spuDest,
                           std::uint32_t* sampleBytes) {
  if (collection.size() < 0x10) return false;
  const std::uint32_t dest = read32(collection, 0);
  const std::uint32_t bytes = read32(collection, 4);
  if (dest < 0x1000 || dest >= 0x80000) return false;
  if (bytes < 0x1000 || bytes > 0x100000) return false;
  if (static_cast<std::uint64_t>(bytes) + 0x10 > collection.size()) return false;
  if (spuDest != nullptr) *spuDest = dest;
  if (sampleBytes != nullptr) *sampleBytes = bytes;
  return true;
}

bool articulationStartsAt(std::span<const std::uint8_t> table, std::uint32_t expectedStart) {
  if (table.size() < 0x40) return false;
  const std::uint32_t start = read32(table, 0);
  const std::uint32_t loop = read32(table, 4);
  if (start < 0x1000 || start >= 0x80000) return false;
  if (loop < start || loop >= 0x80000) return false;
  return start == expectedStart;
}

std::string soundDirectoryList(const std::vector<Ff7DiscFile>& files, std::size_t maxEntries) {
  std::string list;
  std::size_t shown = 0;
  for (const Ff7DiscFile& file : files) {
    if (!startsWith(file.path, "SOUND/")) continue;
    if (shown == maxEntries) {
      list += ", ...";
      break;
    }
    if (!list.empty()) list += ", ";
    list += file.path;
    ++shown;
  }
  return list.empty() ? std::string("(none)") : list;
}

base::Result<SoundContent> loadSoundContent(const DiscImage& disc) {
  SoundContent content;
  content.instrAllFile = findDiscFile(disc.files, "SOUND/INSTR.ALL").value_or(kNoFile);
  content.instrDatFile = findDiscFile(disc.files, "SOUND/INSTR.DAT").value_or(kNoFile);
  content.instr2AllFile = findDiscFile(disc.files, "SOUND/INSTR2.ALL").value_or(kNoFile);
  content.instr2DatFile = findDiscFile(disc.files, "SOUND/INSTR2.DAT").value_or(kNoFile);
  content.effectAllFile = findDiscFile(disc.files, "SOUND/EFFECT.ALL").value_or(kNoFile);

  if (content.instrAllFile == kNoFile) {
    return fail<SoundContent>(base::Code::BadSignature,
                              "not an FF7 disc: SOUND/INSTR.ALL is absent (SOUND/ holds: " +
                                  soundDirectoryList(disc.files, 8) + ")");
  }
  if (content.instrDatFile == kNoFile) {
    return fail<SoundContent>(base::Code::BadSignature,
                              "not an FF7 disc: SOUND/INSTR.DAT is absent (SOUND/ holds: " +
                                  soundDirectoryList(disc.files, 8) + ")");
  }

  auto instrAll = readDiscFile(disc, content.instrAllFile, kMaxSoundFileBytes);
  if (!instrAll.ok()) return fail<SoundContent>(instrAll.error.code, "SOUND/INSTR.ALL: " + instrAll.error.detail);
  auto instrDat = readDiscFile(disc, content.instrDatFile, kMaxSoundFileBytes);
  if (!instrDat.ok()) return fail<SoundContent>(instrDat.error.code, "SOUND/INSTR.DAT: " + instrDat.error.detail);

  std::uint32_t dest = 0;
  std::uint32_t sampleBytes = 0;
  if (!validCollectionHeader(instrAll.value, &dest, &sampleBytes)) {
    return fail<SoundContent>(base::Code::BadSignature,
                              "not an FF7 disc: SOUND/INSTR.ALL does not carry an AKAO sample-collection header "
                              "(a plausible SPU destination, sample size and sample body)");
  }
  if (instrDat.value.size() < 93u * 0x40u) {
    return fail<SoundContent>(base::Code::BadSignature,
                              "not an FF7 disc: SOUND/INSTR.DAT is " + sizeText(instrDat.value.size()) +
                                  " bytes; an FF7 articulation table carries 93 64-byte records (0x1740 bytes)");
  }
  if (!articulationStartsAt(instrDat.value, dest)) {
    return fail<SoundContent>(base::Code::BadSignature,
                              "not an FF7 disc: the first SOUND/INSTR.DAT articulation does not start at the "
                              "SOUND/INSTR.ALL destination SPU address " + hex32(dest));
  }

  content.instrAll = std::move(instrAll.value);
  content.instrDat = std::move(instrDat.value);

  content.evidence = "SOUND/INSTR.ALL " + sizeText(content.instrAll.size()) + " B (samples " +
                     sizeText(sampleBytes) + " at SPU " + hex32(dest) + "), SOUND/INSTR.DAT " +
                     sizeText(content.instrDat.size()) + " B (first articulation at " + hex32(dest) + ")";

  // The second collection is optional for identification (it exists for One-Winged Angel's choir), but when it
  // is present its own header/table agreement is checked the same way.
  if (content.instr2AllFile != kNoFile && content.instr2DatFile != kNoFile) {
    auto instr2All = readDiscFile(disc, content.instr2AllFile, kMaxSoundFileBytes);
    auto instr2Dat = readDiscFile(disc, content.instr2DatFile, kMaxSoundFileBytes);
    std::uint32_t dest2 = 0;
    std::uint32_t bytes2 = 0;
    if (instr2All.ok() && instr2Dat.ok() && validCollectionHeader(instr2All.value, &dest2, &bytes2) &&
        articulationStartsAt(instr2Dat.value, dest2)) {
      content.instr2All = std::move(instr2All.value);
      content.instr2Dat = std::move(instr2Dat.value);
      content.hasInstr2 = true;
      content.evidence += ", SOUND/INSTR2.ALL " + sizeText(content.instr2All.size()) + " B (samples " +
                          sizeText(bytes2) + " at SPU " + hex32(dest2) + "), SOUND/INSTR2.DAT " +
                          sizeText(content.instr2Dat.size()) + " B";
    } else {
      content.evidence += ", SOUND/INSTR2.ALL/DAT present but not a matching AKAO collection (ignored)";
    }
  }

  if (content.effectAllFile != kNoFile) {
    auto effectAll = readDiscFile(disc, content.effectAllFile, kMaxSoundFileBytes);
    if (effectAll.ok()) {
      content.hasEffectAll = true;
      content.effectAll = std::move(effectAll.value);
      content.evidence += ", SOUND/EFFECT.ALL " + sizeText(content.effectAll.size()) + " B";
    }
  }
  return success(std::move(content));
}

void fillProbeFromContent(Ff7DiscScan& scan, const DiscImage& disc, const SoundContent& content) {
  scan.isFf7 = true;
  scan.format = disc.layout.format;
  scan.imageBytes = disc.imageBytes;
  scan.volumeLabel = disc.volumeLabel;
  scan.bootExecutable = disc.bootExecutable;
  scan.files = disc.files;
  scan.instrAll = content.instrAll;
  scan.instrDat = content.instrDat;
  scan.instr2All = content.instr2All;
  scan.instr2Dat = content.instr2Dat;
  scan.effectAll = content.effectAll;
  scan.hasEffectAll = content.hasEffectAll;
  scan.hasSoundDirectory = false;
  for (const Ff7DiscFile& file : disc.files) {
    if (startsWith(file.path, "SOUND/")) {
      scan.hasSoundDirectory = true;
      break;
    }
  }
  scan.detail = "FF7 disc: volume \"" +
                (disc.volumeLabel.empty() ? std::string("(unlabelled)") : disc.volumeLabel) + "\"";
  if (!disc.bootExecutable.empty()) scan.detail += ", boot " + disc.bootExecutable;
  scan.detail += "; " + content.evidence + "; " + sizeText(disc.files.size()) + " files in the ISO9660 tree";
}

// ---------------------------------------------------------------------------
// Compressed carriers: FF7's module overlays are an 8-byte header + gzip;
// per-file data may be FF7's own LZSS
// ---------------------------------------------------------------------------

std::optional<ByteVec> inflateGzipPayload(std::span<const std::uint8_t> file, std::size_t offset) {
  if (file.size() < offset + 18) return std::nullopt;
  if (file[offset] != 0x1F || file[offset + 1] != 0x8B) return std::nullopt;

  z_stream stream{};
  if (inflateInit2(&stream, 15 + 16) != Z_OK) return std::nullopt;
  stream.next_in = const_cast<Bytef*>(file.data() + offset);
  stream.avail_in = static_cast<uInt>(file.size() - offset);

  ByteVec out;
  std::array<std::uint8_t, 64u * 1024u> chunk{};
  bool done = false;
  for (;;) {
    stream.next_out = chunk.data();
    stream.avail_out = static_cast<uInt>(chunk.size());
    const int status = inflate(&stream, Z_NO_FLUSH);
    const std::size_t produced = chunk.size() - stream.avail_out;
    if (produced > kMaxInflateBytes - out.size()) break;
    out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
    if (status == Z_STREAM_END) {
      done = true;
      break;
    }
    if (status != Z_OK || stream.avail_in == 0) break;
  }
  inflateEnd(&stream);
  if (!done || out.empty()) return std::nullopt;
  return out;
}

std::optional<ByteVec> decompressLzssPayload(std::span<const std::uint8_t> file) {
  // FF7 LZSS: `u32 uncompressed size`, then a control byte per block (LSB-first: 1 = literal, 0 = 12-bit
  // ring-buffer reference, length = low nibble + 3), ring buffer 4096, ring cursor starting at 0xFEE.
  if (file.size() < 8) return std::nullopt;
  const std::uint32_t declared = read32(file, 0);
  if (declared < 0x800) return std::nullopt;
  if (declared > kMaxLzssBytes) return std::nullopt;
  // FF7's LZSS cannot expand beyond about 9:1; a random first word must not buy a 64 MB decompression attempt.
  if (static_cast<std::uint64_t>(declared) > 9ull * (file.size() - 4u) + 0x1000u) return std::nullopt;

  ByteVec out;
  out.reserve(static_cast<std::size_t>(declared));
  std::array<std::uint8_t, 4096> ring{};
  std::size_t cursor = 0xFEE;
  std::size_t at = 4;
  while (out.size() < declared) {
    if (at >= file.size()) return std::nullopt;
    const std::uint8_t control = file[at++];
    for (int bit = 0; bit < 8 && out.size() < declared; ++bit) {
      if (((control >> bit) & 1u) != 0) {
        if (at >= file.size()) return std::nullopt;
        const std::uint8_t literal = file[at++];
        out.push_back(literal);
        ring[cursor] = literal;
        cursor = (cursor + 1u) & 0xFFFu;
      } else {
        if (at + 1 >= file.size()) return std::nullopt;
        const std::uint8_t low = file[at];
        const std::uint8_t high = file[at + 1];
        at += 2;
        const std::size_t offset =
            static_cast<std::size_t>(low) | ((static_cast<std::size_t>(high) & 0xF0u) << 4);
        const std::size_t length = static_cast<std::size_t>(high & 0x0Fu) + 3u;
        for (std::size_t i = 0; i < length && out.size() < declared; ++i) {
          const std::uint8_t value = ring[(offset + i) & 0xFFFu];
          out.push_back(value);
          ring[cursor] = value;
          cursor = (cursor + 1u) & 0xFFFu;
        }
      }
    }
  }
  // A real LZSS carrier's compressed stream is the whole file; a short random decode that happens to reach a
  // plausible declared size would otherwise be scanned as if it were data. Refuse one that leaves most of the
  // file unread (that is the signature of a false positive, not of FF7's encoder).
  if (static_cast<std::uint64_t>(at) * 10u < static_cast<std::uint64_t>(file.size() - 4u) * 9u) {
    return std::nullopt;
  }
  return out;
}

// A file's payload if it is a compressed FF7 carrier, else nothing. The 8-byte prefix is what FF7's module
// overlays actually have (ff7-decomp extracts them with `tail --bytes=+9 | gzip -cd`); the bare-gzip and LZSS
// forms are accepted for carriers that carry no prefix.
struct DecompressedCarrier {
  ByteVec bytes;
  Ff7SequenceSource source = Ff7SequenceSource::AkaoGzip;
};

std::optional<DecompressedCarrier> decompressedPayload(std::span<const std::uint8_t> file) {
  if (auto gzip = inflateGzipPayload(file, 8)) {
    return DecompressedCarrier{std::move(*gzip), Ff7SequenceSource::AkaoGzip};
  }
  if (auto gzip = inflateGzipPayload(file, 0)) {
    return DecompressedCarrier{std::move(*gzip), Ff7SequenceSource::AkaoGzip};
  }
  if (auto lzss = decompressLzssPayload(file)) {
    return DecompressedCarrier{std::move(*lzss), Ff7SequenceSource::AkaoLzss};
  }
  return std::nullopt;
}

// ---------------------------------------------------------------------------
// AKAO discovery
// ---------------------------------------------------------------------------

struct PendingAkao {
  std::uint32_t fileIndex = 0;
  std::uint32_t sequenceOffset = 0;
  Ff7SequenceSource source = Ff7SequenceSource::AkaoDirect;
  std::uint16_t akaoId = 0;
  std::uint32_t sequenceBytes = 0;  // the sequence's own span: 16 + header size
};

const char* titleForMusicId(std::uint16_t id) {
  for (const Ff7MusicTitle& title : ff7MusicTitles()) {
    if (title.id == id) return title.title;
  }
  return nullptr;
}

void scanPayloadForSequences(std::span<const std::uint8_t> payload, std::uint32_t fileIndex,
                             Ff7SequenceSource source, Ff7DiscScan& scan, std::vector<PendingAkao>& pending) {
  for (const std::uint32_t offset : akseq::codec::akao::findSequences(payload)) {
    auto decoded = akseq::codec::akao::decodeAt(payload, 0, offset);
    if (!decoded.ok()) {
      ++scan.invalidSequences;
      continue;
    }
    PendingAkao found;
    found.fileIndex = fileIndex;
    found.sequenceOffset = offset;
    found.source = source;
    found.akaoId = decoded.value.id;
    found.sequenceBytes = decoded.value.length;
    pending.push_back(found);
    ++scan.akaoSequencesFound;
  }
}

std::string carrierText(const Ff7DiscFile& file, Ff7SequenceSource source, std::uint32_t offset) {
  std::string text = file.path + " (";
  text += sequenceSourceId(source);
  text += ") at +" + hex32(offset);
  return text;
}

// ---------------------------------------------------------------------------
// SOUND/EFFECT.ALL: the driver's offset table and its one-shot streams
// ---------------------------------------------------------------------------

struct EffectLayer {
  std::uint32_t offset = 0;  // byte offset into the stream area (0 = kFf7DiscEffectStreamBase)
  std::uint32_t length = 0;
};

struct EffectEntry {
  std::uint16_t id = 0;
  std::vector<EffectLayer> layers;
};

struct EffectBank {
  std::vector<EffectEntry> entries;
  std::size_t absent = 0;
  std::string evidence;
};

EffectBank parseEffectAll(std::span<const std::uint8_t> effectAll) {
  EffectBank bank;
  if (effectAll.size() < kFf7DiscEffectAllBytes) {
    bank.evidence = "SOUND/EFFECT.ALL is " + sizeText(effectAll.size()) + " bytes; the FF7 driver loads " +
                    sizeText(kFf7DiscEffectAllBytes) +
                    " (0xC800), so the offset table is not complete and no effects are listed";
    return bank;
  }
  const std::uint32_t streamBytes = kFf7DiscEffectAllBytes - kFf7DiscEffectStreamBase;

  struct SlotOffsets {
    std::uint32_t first = 0xFFFFFFFFu;
    std::uint32_t second = 0xFFFFFFFFu;
  };
  std::vector<SlotOffsets> offsets(static_cast<std::size_t>(kFf7DiscEffectSlotCount));
  std::vector<std::uint32_t> streamStarts;
  for (std::uint32_t id = 0; id < kFf7DiscEffectSlotCount; ++id) {
    for (std::uint32_t layer = 0; layer < 2; ++layer) {
      const std::uint16_t raw =
          read16(effectAll, static_cast<std::size_t>(id) * 4u + static_cast<std::size_t>(layer) * 2u);
      const std::uint32_t offset = raw;
      if (raw == 0xFFFF || offset >= streamBytes) continue;
      if (layer == 0) {
        offsets[id].first = offset;
      } else {
        offsets[id].second = offset;
      }
      streamStarts.push_back(offset);
    }
  }
  std::sort(streamStarts.begin(), streamStarts.end());
  streamStarts.erase(std::unique(streamStarts.begin(), streamStarts.end()), streamStarts.end());

  const auto streamEnd = [&](std::uint32_t offset) {
    const auto next = std::upper_bound(streamStarts.begin(), streamStarts.end(), offset);
    return (next == streamStarts.end()) ? streamBytes : *next;
  };

  for (std::uint32_t id = 0; id < kFf7DiscEffectSlotCount; ++id) {
    EffectEntry entry;
    entry.id = static_cast<std::uint16_t>(id);
    const std::array<std::uint32_t, 2> slots{offsets[id].first, offsets[id].second};
    for (const std::uint32_t offset : slots) {
      if (offset == 0xFFFFFFFFu) continue;
      const std::uint32_t end = streamEnd(offset);
      if (end <= offset) continue;
      bool duplicateLayer = false;
      for (const EffectLayer& existing : entry.layers) {
        if (existing.offset == offset) duplicateLayer = true;
      }
      if (duplicateLayer) continue;
      entry.layers.push_back(EffectLayer{offset, end - offset});
    }
    if (entry.layers.empty()) {
      ++bank.absent;
      continue;
    }
    bank.entries.push_back(std::move(entry));
  }

  bank.evidence = "SOUND/EFFECT.ALL " + sizeText(effectAll.size()) +
                  " B (driver layout: 1024-slot table of two u16 stream offsets at 0, stream bytes at +0x1000): " +
                  sizeText(bank.entries.size()) + " sound effects (" + sizeText(bank.absent) +
                  " table slots absent)";
  return bank;
}

// Wrap one sound's stream(s) in the minimal AKAO sequence the decoder needs. Only this 0x14 + 2N-byte header is
// synthesised: every track byte is the disc's own EFFECT.ALL stream. The relative pointer rule is the AKAO one —
// each track's u16 pointer counts from the byte right after that pointer — so track i's relative value is
// (dataStart_i - (0x16 + 2i)).
std::optional<ByteVec> wrapEffectAsSequence(std::span<const std::uint8_t> effectAll, const EffectEntry& entry) {
  if (entry.layers.empty() || entry.layers.size() > 8) return std::nullopt;
  std::size_t streamBytes = 0;
  for (const EffectLayer& layer : entry.layers) streamBytes += layer.length;
  const std::size_t headerBytes = 0x14 + entry.layers.size() * 2;
  const std::size_t total = headerBytes + streamBytes;
  if (total - 0x10 > 0xFFFF) return std::nullopt;

  ByteVec wrapped(total, 0);
  std::memcpy(wrapped.data(), "AKAO", 4);
  write16(wrapped, 4, entry.id);
  write16(wrapped, 6, static_cast<std::uint16_t>(total - 0x10));
  write16(wrapped, 8, 0);  // reverb: an effect commands its own reverb (0xC2) inside the stream
  const std::uint32_t mask = (static_cast<std::uint32_t>(1) << entry.layers.size()) - 1u;
  write32(wrapped, 0x10, mask);

  std::size_t trackAt = headerBytes;
  for (std::size_t layer = 0; layer < entry.layers.size(); ++layer) {
    const std::size_t pointerAt = 0x14 + layer * 2;
    const std::size_t base = pointerAt + 2;
    const std::size_t relative = trackAt - base;
    if (relative > 0xFFFF) return std::nullopt;
    write16(wrapped, pointerAt, static_cast<std::uint16_t>(relative));
    const std::size_t sourceAt = kFf7DiscEffectStreamBase + entry.layers[layer].offset;
    if (sourceAt + entry.layers[layer].length > effectAll.size()) return std::nullopt;
    std::memcpy(wrapped.data() + trackAt, effectAll.data() + sourceAt, entry.layers[layer].length);
    trackAt += entry.layers[layer].length;
  }
  return wrapped;
}

bool effectWrappedDecodes(std::span<const std::uint8_t> effectAll, const EffectEntry& entry) {
  auto wrapped = wrapEffectAsSequence(effectAll, entry);
  if (!wrapped.has_value()) return false;
  return akseq::codec::akao::decodeAt(*wrapped, 0, 0).ok();
}

void appendSoundEffectRows(Ff7DiscScan& scan, std::size_t effectAllFile) {
  const EffectBank bank = parseEffectAll(scan.effectAll);
  scan.detail += "; " + bank.evidence;
  if (bank.entries.empty() || effectAllFile >= scan.files.size()) return;

  scan.soundEffectsInFile = bank.entries.size();
  const Ff7DiscFile& file = scan.files[effectAllFile];
  for (const EffectEntry& entry : bank.entries) {
    Ff7DiscSong song;
    song.source = Ff7SequenceSource::EffectStream;
    song.fileIndex = static_cast<std::uint32_t>(effectAllFile);
    song.akaoId = entry.id;
    song.sequenceOffset = kFf7DiscEffectStreamBase + entry.layers.front().offset;
    std::uint32_t totalBytes = 0;
    for (const EffectLayer& layer : entry.layers) {
      song.layerFileOffsets.push_back(kFf7DiscEffectStreamBase + layer.offset);
      song.layerLengths.push_back(layer.length);
      totalBytes += layer.length;
    }
    song.row.kind = collection::SongKind::SoundEffect;
    song.row.title = "Sound Effect " + std::to_string(entry.id);
    song.row.address = static_cast<std::uint32_t>(file.offset + song.sequenceOffset);
    song.row.length = totalBytes;
    song.row.addressIsAram = false;
    song.row.verified = effectWrappedDecodes(scan.effectAll, entry);
    if (!song.row.verified) ++scan.soundEffectsUndecodable;
    song.row.sourceIndex = static_cast<int>(scan.songs.size());
    scan.songs.push_back(std::move(song));
  }
}

// ---------------------------------------------------------------------------
// The playback image, assembled from the disc's own SOUND/ files
// ---------------------------------------------------------------------------

bool payloadForCarrier(const DiscImage& disc, std::size_t fileIndex, Ff7SequenceSource source, ByteVec& payload,
                       std::string& error) {
  if (fileIndex >= disc.files.size()) {
    error = "disc file index out of range";
    return false;
  }
  auto raw = readDiscFile(disc, fileIndex, kMaxCarrierBytes);
  if (!raw.ok()) {
    error = raw.error.detail;
    return false;
  }
  if (source == Ff7SequenceSource::AkaoDirect) {
    payload = std::move(raw.value);
    return true;
  }
  auto decompressed = decompressedPayload(raw.value);
  if (!decompressed.has_value()) {
    error = disc.files[fileIndex].path + " was recorded as " + sequenceSourceId(source) +
            " but its compressed payload no longer decompresses";
    return false;
  }
  payload = std::move(decompressed->bytes);
  return true;
}

}  // namespace

// ===========================================================================
// The title table: 90 (id, title) pairs measured from FF7PSF (provenance in the header)
// ===========================================================================

std::span<const Ff7MusicTitle> ff7MusicTitles() noexcept {
  static constexpr Ff7MusicTitle kTitles[] = {
      {2, "Opening ~ Bombing Mission"},
      {3, "Bombing Mission"},
      {4, "Chasing the Black-Caped Man"},
      {5, "On the Other Side of the Mountain"},
      {6, "The Special Pose!"},
      {7, "Mako Reactor"},
      {8, "Fighting"},
      {9, "Fiddle de Chocobo"},
      {10, "Anxious Heart"},
      {11, "Still More Fighting"},
      {12, "Cait Sith's Theme"},
      {13, "Aeris' Theme"},
      {14, "Main Theme of Final Fantasy VII"},
      {17, "Rufus' Welcoming Ceremony"},
      {19, "Who Are You?"},
      {20, "Ahead on Our Way"},
      {21, "It's Difficult to Stand on Both Feet, Isn't It?"},
      {22, "If You Open Your Heart..."},
      {23, "Waltz de Chocobo"},
      {24, "Don of the Slums"},
      {25, "Trail of Blood"},
      {26, "Cosmo Canyon"},
      {27, "Red XIII's Theme"},
      {28, "Great Warrior"},
      {29, "Lurking in the Darkness"},
      {30, "Shinra Corporation"},
      {31, "Infiltrating Shinra Tower"},
      {32, "Underneath the Rotting Pizza"},
      {33, "Farm Boy"},
      {34, "On That Day, 5 Years Ago"},
      {35, "Tifa's Theme"},
      {36, "Costa del Sol"},
      {37, "Oppressed People"},
      {38, "Flowers Blooming in the Church"},
      {39, "Crazy Motorcycle Chase"},
      {40, "Sandy Badlands"},
      {41, "Those Chosen By the Planet"},
      {42, "Barret's Theme"},
      {43, "Mining Town"},
      {44, "Life Stream"},
      {45, "Electric de Chocobo"},
      {46, "Turks' Theme"},
      {47, "Fanfare"},
      {48, "The Highwind Takes to the Skies"},
      {49, "The Mako Cannon Fires!"},
      {50, "Interrupted by Fireworks"},
      {52, "Cinco de Chocobo"},
      {53, "J-E-N-O-V-A"},
      {54, "Descendant of Shinobi"},
      {55, "Hurry!"},
      {56, "Gold Saucer"},
      {57, "Parochial Town"},
      {58, "Good Night, Until Tomorrow!"},
      {59, "Continue?"},
      {60, "A Great Success"},
      {61, "Tango of Tears"},
      {62, "Racing Chocobos ~ Place Your Bets!"},
      {63, "Debut"},
      {64, "Off the Edge of Despair"},
      {65, "Holding My Thoughts in My Heart"},
      {67, "The Nightmare's Beginning"},
      {68, "Honeybee Manor"},
      {69, "Forested Temple"},
      {70, "Mark of the Traitor"},
      {71, "Hurry, Faster!"},
      {72, "The Great Northern Cave"},
      {73, "Cid's Theme"},
      {74, "Sending a Dream into the Universe"},
      {75, "You Can Hear the Cry of the Planet"},
      {76, "Who Am I?"},
      {77, "Wutai"},
      {78, "Buried in the Snow"},
      {79, "Stolen Materia"},
      {80, "Reunion"},
      {81, "Fortress of the Condor"},
      {82, "One-Winged Angel"},
      {83, "Full-Scale Attack"},
      {84, "Weapon Raid"},
      {85, "Jenova Absolute"},
      {86, "A Secret Sleeping in the Deep Sea"},
      {87, "Judgement Day"},
      {88, "The Birth of God"},
      {90, "The Countdown Begins"},
      {91, "Steal the Tiny Bronco!"},
      {92, "Those Chosen By the Planet (No Intro)"},
      {93, "Attacking Weapon!"},
      {94, "Shinra Explodes"},
      {96, "The Prelude"},
      {97, "World Crisis"},
      {99, "Staff Roll"},
  };
  return std::span<const Ff7MusicTitle>(kTitles);
}

// ===========================================================================
// probe
// ===========================================================================

base::Result<Ff7DiscScan> probeFf7Disc(const std::filesystem::path& imagePath) {
  auto disc = openDiscImage(imagePath);
  if (!disc.ok()) return fail<Ff7DiscScan>(disc.error.code, disc.error.detail, disc.error.offset);
  auto content = loadSoundContent(disc.value);
  if (!content.ok()) return fail<Ff7DiscScan>(content.error.code, content.error.detail, content.error.offset);

  Ff7DiscScan scan;
  fillProbeFromContent(scan, disc.value, content.value);
  return success(std::move(scan));
}

// ===========================================================================
// scan
// ===========================================================================

base::Result<Ff7DiscScan> scanFf7Disc(const std::filesystem::path& imagePath, const Ff7ScanOptions& options) {
  auto probe = probeFf7Disc(imagePath);
  if (!probe.ok()) return fail<Ff7DiscScan>(probe.error.code, probe.error.detail, probe.error.offset);
  Ff7DiscScan scan = std::move(probe.value);

  auto disc = openDiscImage(imagePath);
  if (!disc.ok()) return fail<Ff7DiscScan>(disc.error.code, disc.error.detail, disc.error.offset);

  std::vector<Ff7DiscSong> music;
  if (options.collectMusic) {
    std::vector<PendingAkao> pending;
    for (std::size_t fileIndex = 0; fileIndex < disc.value.files.size(); ++fileIndex) {
      const Ff7DiscFile& file = disc.value.files[fileIndex];
      if (file.size == 0) continue;
      if (file.size > kMaxCarrierBytes) {
        ++scan.filesSkipped;
        continue;
      }
      auto bytes = readDiscFile(disc.value, fileIndex, kMaxCarrierBytes);
      if (!bytes.ok()) {
        ++scan.filesSkipped;
        continue;
      }
      ++scan.filesScanned;
      auto decompressed = decompressedPayload(bytes.value);
      if (decompressed.has_value()) {
        ++scan.filesDecompressed;
        scanPayloadForSequences(decompressed->bytes, static_cast<std::uint32_t>(fileIndex),
                                decompressed->source, scan, pending);
      } else {
        scanPayloadForSequences(bytes.value, static_cast<std::uint32_t>(fileIndex), Ff7SequenceSource::AkaoDirect,
                                scan, pending);
      }
    }

    // Dedupe by the header's own id: FF7's modules repeat the same song across scenes, and the list shows each
    // music number once. The first carrier in path order wins, which is deterministic across discs.
    std::set<std::uint16_t> seenIds;
    for (const PendingAkao& found : pending) {
      if (!seenIds.insert(found.akaoId).second) {
        ++scan.duplicateSequences;
        continue;
      }
      Ff7DiscSong song;
      song.source = found.source;
      song.fileIndex = found.fileIndex;
      song.sequenceOffset = found.sequenceOffset;
      song.akaoId = found.akaoId;
      song.row.kind = collection::SongKind::Music;
      const char* title = titleForMusicId(found.akaoId);
      song.row.title = (title != nullptr) ? title : ("AKAO id " + std::to_string(found.akaoId));
      const Ff7DiscFile& carrier = scan.files[found.fileIndex];
      song.row.address = static_cast<std::uint32_t>(
          found.source == Ff7SequenceSource::AkaoDirect ? carrier.offset + found.sequenceOffset : carrier.offset);
      song.row.length = found.sequenceBytes;
      song.row.addressIsAram = false;
      song.row.verified = true;
      music.push_back(std::move(song));
    }
    std::sort(music.begin(), music.end(), [](const Ff7DiscSong& a, const Ff7DiscSong& b) {
      return a.akaoId < b.akaoId;
    });
  }

  // Music rows come first, then the sound-effect tab; sourceIndex is the row's index in this one vector.
  for (Ff7DiscSong& song : music) {
    song.row.sourceIndex = static_cast<int>(scan.songs.size());
    scan.songs.push_back(std::move(song));
  }
  if (options.collectSoundEffects && scan.hasEffectAll && !scan.effectAll.empty()) {
    appendSoundEffectRows(scan, findDiscFile(scan.files, "SOUND/EFFECT.ALL").value_or(kNoFile));
  }

  std::size_t effectCount = 0;
  for (const Ff7DiscSong& song : scan.songs) {
    if (song.row.kind == collection::SongKind::SoundEffect) ++effectCount;
  }
  scan.detail += "; walked " + sizeText(scan.filesScanned) + " files (" + sizeText(scan.filesDecompressed) +
                 " compressed carriers, " + sizeText(scan.filesSkipped) + " skipped), " +
                 sizeText(scan.akaoSequencesFound) + " decodable AKAO sequences, " +
                 sizeText(scan.duplicateSequences) + " duplicates dropped, " + sizeText(scan.invalidSequences) +
                 " invalid; " + sizeText(scan.songs.size() - effectCount) + " music rows, " +
                 sizeText(effectCount) + " sound-effect rows";
  return success(std::move(scan));
}

// ===========================================================================
// decode
// ===========================================================================

base::Result<Ff7DecodedSong> decodeFf7DiscSong(const std::filesystem::path& imagePath, const Ff7DiscScan& scan,
                                               std::size_t songIndex) {
  if (!scan.isFf7) {
    return fail<Ff7DecodedSong>(base::Code::BadSignature,
                                "the scan is not an identified FF7 disc; nothing to decode");
  }
  if (songIndex >= scan.songs.size()) {
    return fail<Ff7DecodedSong>(base::Code::NoSequence,
                                "song index " + std::to_string(songIndex) + " is outside the scan's " +
                                    std::to_string(scan.songs.size()) + " rows");
  }
  if (scan.instrAll.empty() || scan.instrDat.empty()) {
    return fail<Ff7DecodedSong>(base::Code::BadSignature,
                                "the scan carries no SOUND/INSTR tables, so no playback image can be assembled");
  }
  const Ff7DiscSong& song = scan.songs[songIndex];
  if (song.fileIndex >= scan.files.size()) {
    return fail<Ff7DecodedSong>(base::Code::CorruptHeader, "the row's file index is outside the scan's file list");
  }
  const Ff7DiscFile& carrier = scan.files[song.fileIndex];

  ByteVec sequenceBytes;
  if (song.source == Ff7SequenceSource::EffectStream) {
    if (scan.effectAll.empty()) {
      return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                  "the row is a SOUND/EFFECT.ALL stream, but the scan carries no EFFECT.ALL bytes");
    }
    EffectEntry entry;
    entry.id = song.akaoId;
    for (std::size_t layer = 0; layer < song.layerFileOffsets.size(); ++layer) {
      if (layer >= song.layerLengths.size() || song.layerLengths[layer] == 0) {
        return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                    "the row's SOUND/EFFECT.ALL layer " + std::to_string(layer) + " has no length");
      }
      EffectLayer effectLayer;
      effectLayer.offset = song.layerFileOffsets[layer] >= kFf7DiscEffectStreamBase
                               ? song.layerFileOffsets[layer] - kFf7DiscEffectStreamBase
                               : 0;
      effectLayer.length = song.layerLengths[layer];
      entry.layers.push_back(effectLayer);
    }
    auto wrapped = wrapEffectAsSequence(scan.effectAll, entry);
    if (!wrapped.has_value()) {
      return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                  "the row's SOUND/EFFECT.ALL streams cannot be wrapped in an AKAO sequence");
    }
    sequenceBytes = std::move(*wrapped);
  } else {
    // The scan may have found the sequence in a compressed payload; re-derive that payload exactly as the scan
    // did, so a row can always be decoded again from the disc. The opened image has to be the one the scan saw.
    auto disc = openDiscImage(imagePath);
    if (!disc.ok()) return fail<Ff7DecodedSong>(disc.error.code, disc.error.detail);
    if (song.fileIndex >= disc.value.files.size() ||
        disc.value.files[song.fileIndex].path != carrier.path ||
        disc.value.files[song.fileIndex].offset != carrier.offset ||
        disc.value.files[song.fileIndex].size != carrier.size) {
      return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                  "the disc image no longer matches the scan (file " +
                                      std::to_string(song.fileIndex) + " was " + carrier.path + "); rescan it");
    }
    ByteVec payload;
    std::string error;
    if (!payloadForCarrier(disc.value, song.fileIndex, song.source, payload, error)) {
      return fail<Ff7DecodedSong>(base::Code::Io, error);
    }
    if (static_cast<std::size_t>(song.sequenceOffset) + 0x10 > payload.size()) {
      return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                  "the row's sequence offset runs past the carrier payload in " + carrier.path);
    }
    const std::uint32_t sequenceLength =
        0x10u + read16(payload, static_cast<std::size_t>(song.sequenceOffset) + 6);
    if (static_cast<std::size_t>(song.sequenceOffset) + sequenceLength > payload.size()) {
      return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                  "the row's declared sequence length runs past the carrier payload in " +
                                      carrier.path);
    }
    sequenceBytes.assign(payload.begin() + static_cast<std::ptrdiff_t>(song.sequenceOffset),
                         payload.begin() + static_cast<std::ptrdiff_t>(song.sequenceOffset + sequenceLength));
  }

  // Assemble the SAME flattened program image the FF7 PSF fixture plays from: the measured load VMA, the four
  // SOUND files at their measured offsets, and the sequence in the 0x801d0000 slot.
  psf::Program program;
  program.loadVma = kFf7DiscImageLoadVma;
  program.endVma = kFf7DiscImageLoadVma + kFf7DiscImageBytes;
  program.initialPc = 0;
  program.initialSp = 0;
  program.image.assign(kFf7DiscImageBytes, 0);
  const auto copyInto = [&program](std::uint32_t at, const std::vector<std::uint8_t>& source) {
    const std::size_t room = static_cast<std::size_t>(kFf7DiscImageBytes - at);
    const std::size_t bytes = std::min(room, source.size());
    if (bytes == 0) return;
    std::memcpy(program.image.data() + at, source.data(), bytes);
  };
  copyInto(kFf7DiscInstrAllOffset, scan.instrAll);
  copyInto(kFf7DiscInstrDatOffset, scan.instrDat);
  copyInto(kFf7DiscInstr2AllOffset, scan.instr2All);
  copyInto(kFf7DiscInstr2DatOffset, scan.instr2Dat);
  if (sequenceBytes.size() > static_cast<std::size_t>(kFf7DiscImageBytes - kFf7DiscSequenceOffset)) {
    return fail<Ff7DecodedSong>(base::Code::CorruptHeader,
                                "the sequence is " + sizeText(sequenceBytes.size()) +
                                    " bytes, larger than the playback image's sequence slot");
  }
  std::memcpy(program.image.data() + kFf7DiscSequenceOffset, sequenceBytes.data(), sequenceBytes.size());

  auto decoded = akseq::codec::akao::decodeAt(program.image, program.loadVma, kFf7DiscSequenceOffset);
  if (!decoded.ok()) {
    return fail<Ff7DecodedSong>(decoded.error.code,
                                "the disc's own bytes at " + carrierText(carrier, song.source, song.sequenceOffset) +
                                    " did not decode: " + decoded.error.detail,
                                decoded.error.offset);
  }

  Ff7DecodedSong out;
  out.song = song;
  out.program = std::move(program);
  out.sequence = std::move(decoded.value);
  if (song.source == Ff7SequenceSource::EffectStream) {
    out.detail = "SOUND/EFFECT.ALL sound " + std::to_string(song.akaoId) + " at +" + hex32(song.sequenceOffset) +
                 " (" + std::to_string(song.layerFileOffsets.size()) + " stream" +
                 (song.layerFileOffsets.size() == 1 ? "" : "s") +
                 " wrapped in a minimal AKAO header): " + std::to_string(out.sequence.tracks.size()) +
                 " tracks, " + std::to_string(out.sequence.noteCount) +
                 " notes; playback image assembled from the disc's SOUND/INSTR files";
  } else {
    out.detail = carrierText(carrier, song.source, song.sequenceOffset) + ", AKAO id " +
                 std::to_string(song.akaoId) + ", \"" + song.row.title + "\": " +
                 std::to_string(out.sequence.tracks.size()) + " tracks, " +
                 std::to_string(out.sequence.noteCount) +
                 " notes; playback image assembled from the disc's SOUND/INSTR files";
  }
  return success(std::move(out));
}

}  // namespace akseq::codec::psx
