#include "akseq/codec/psx/disc_image.h"

#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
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


// THE SHARED DISC LAYER (see disc_image.h for the contract and why it is shared). The code below was the
// generic half of ff7_iso.cpp -- the file I/O, the sector layer, `.cue` resolution and the ISO9660 walk --
// lifted out unchanged so the SNTp detector (FF6 PSX / Chrono Trigger PSX) and embedded-cartridge detection
// walk the same filesystem the FF7 scan does instead of each writing its own reader. It reads no game data
// and knows nothing about FF7.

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
      if (name.empty() || name == "." || name == ".." ||
          name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
          name.find(':') != std::string::npos || name.find("..") != std::string::npos) {
        return fail<CueChoice>(base::Code::CorruptHeader,
                               "unsafe FILE name in " + akseq::base::pathText(cuePath) +
                                   " (must be a bare sibling filename)");
      }
      const fs::path candidateFile(name);
      if (candidateFile.is_absolute() || candidateFile.has_root_name() ||
          candidateFile.has_root_directory()) {
        return fail<CueChoice>(base::Code::CorruptHeader,
                               "unsafe FILE path in " + akseq::base::pathText(cuePath) +
                                   " (must be a bare sibling filename)");
      }
      currentFile = cuePath.parent_path() / candidateFile;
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
  disc.format = layout.format;
  disc.trackBaseOffset = layout.baseOffset;
  disc.sectorBytes = layout.sectorBytes;
  disc.userOffset = layout.userOffset;
  disc.userBytes = layout.userBytes;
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
      DiscFile file;
      file.path = task.prefix + name;
      file.offset = static_cast<std::uint64_t>(extent) * kIsoSector;
      file.size = bytes;
      disc.files.push_back(std::move(file));
    }
  }

  std::sort(disc.files.begin(), disc.files.end(),
            [](const DiscFile& a, const DiscFile& b) { return a.path < b.path; });

  // SYSTEM.CNF's BOOT line names the game's own executable; it is cheap identification evidence and the only
  // "which disc program" fact a SYSTEM.CNF carries (FF7 does not state a disc number there).
  for (const DiscFile& file : disc.files) {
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

}  // namespace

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

std::optional<std::size_t> findDiscFile(const std::vector<DiscFile>& files, std::string_view path) {
  const std::string wanted = upperAscii(std::string(path));
  for (std::size_t i = 0; i < files.size(); ++i) {
    if (files[i].path == wanted) return i;
  }
  return std::nullopt;
}

base::Result<ByteVec> readDiscFile(const DiscImage& disc, std::size_t index, std::size_t cap) {
  if (index >= disc.files.size()) return fail<ByteVec>(base::Code::Io, "disc file index out of range");
  const DiscFile& file = disc.files[index];
  const SectorLayout layout{disc.format, disc.trackBaseOffset, disc.sectorBytes,
                             disc.userOffset, disc.userBytes};
  return readUserRange(disc.openedPath, layout, file.offset, file.size, cap);
}

base::Result<ByteVec> readDiscRange(const DiscImage& disc, std::uint64_t userByteOffset,
                                    std::size_t size, std::size_t cap) {
  const SectorLayout layout{disc.format, disc.trackBaseOffset, disc.sectorBytes,
                            disc.userOffset, disc.userBytes};
  return readUserRange(disc.openedPath, layout, userByteOffset, size, cap);
}

}  // namespace akseq::codec::psx
