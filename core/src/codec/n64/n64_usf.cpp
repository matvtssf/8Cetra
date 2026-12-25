// Akao Sequencer — Nintendo 64 USF / miniUSF input: implementation.
//
// The container law and the extraction/refusal contract are in n64_usf.h; the measured corpus facts and
// citations are in scratch/n64/work/usf/NOTES.md. Layout of this file:
//   1. PSF/USF container + sparse SR64 sections (read-only)
//   2. sparse images: reconstruct ROM (dword-swapped) and save-state RDRAM (hardware order)
//   3. Super Mario 64 ABI: locate gMusicData/.ctl/.tbl/gBankSetsData by structure
//   4. Zelda64 ABI: locate the three AudioTables + gSequenceFontTable in save-state RDRAM
//   5. the per-song selector (the save-state code-immediate override) and sequence resolution
//   6. descriptor payloads, the set image, the folder catalogue
//
// This module is a pure function of the files it reads: no globals, no UI, writes nothing.

#include "akseq/codec/n64/n64_usf.h"

#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/goldeneye.h"
#include "akseq/codec/n64/mml_seq.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kPsfHeaderBytes = 16;
constexpr std::uint32_t kSm64SequenceRevision = 3;
constexpr std::uint32_t kOotSequenceFirstCommand = 0xD3;   // seq_setmutebhv (docs/165 §2.3 / docs/166 §5)
constexpr std::uint32_t kAlSeqFileMagicCtl = 1;
constexpr std::uint32_t kAlSeqFileMagicTbl = 2;
constexpr std::uint32_t kSaveStateIdentifier = 0x23D8A6C8u;
constexpr std::uint32_t kSaveStateRdramOffset = 0x75Cu;
constexpr std::uint32_t kMaxStateBytes = 64u * 1024u * 1024u;
constexpr std::uint32_t kMaxSm64TableBytes = 0x400000u;    // .tbl is 2,216,704 B (docs/165 §2.3)
constexpr std::uint32_t kMaxBankSetsBytes = 0x1000u;
constexpr std::uint32_t kMaxAudioTables = 256;
constexpr std::uint32_t kSelectorWordHigh = 0x24050000u;  // addiu a1,zero,imm (see n64_usf.h)
// MM selector (measured 2026-11-12 on the 118-track local set and cross-checked against the oracle's rendered
// SequencePlayer.seqId for every song): a save-state DWORD at file offset 0x2004C4 (RDRAM 0x1FFD68, VA
// 0x801FFD68) whose value is 0x00008000 | gSequenceTable id. The P64 v1.4 state stores dwords in the order a
// little-endian u32 read returns the CPU value, so `readLe32` is exact. The library's base value is
// 0x0000807F (id 127 — the capture the .usflib was taken from), so the one mini that does not override the
// word names 127 and that is its real song. The u32 at 0x1FA280 the oracle measured FIRST agrees with this on
// 102 minis but holds a heap pointer on the 16 ocarina-interface captures, so 0x2004C4 is the parser rule.
constexpr std::uint32_t kMmSelectorStateOffset = 0x2004C4;
constexpr std::uint32_t kMmSelectorWordHigh = 0x00008000u;  // measured flag bits above the id byte
constexpr std::uint32_t kMmSelectorIdMask = 0xFFu;
// MM's sequence table also carries three 16-byte CONTROL STUBS (seq 103/104/122) that begin with another legal
// SEQ command and `runseq` a real song. Selecting one is not selecting a song; the sparse ROM of the local set
// does not carry them, so such a selection is refused BY NAME rather than imported empty. The discriminator is
// the sequence table entry's own size (measured stubs: 16 B), not an id list.
constexpr std::uint32_t kMmControlStubBytes = 0x20u;

// ---- tiny helpers ------------------------------------------------------------------------------

template <class T>
Result<T> fail(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> result;
  result.error = Error{code, std::move(detail), offset};
  return result;
}

template <class T>
Result<T> ok(T value) {
  Result<T> result;
  result.value = std::move(value);
  return result;
}

std::string hexText(std::uint64_t value) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
  return buffer;
}

std::string hexByte(std::uint8_t value) {
  char buffer[8];
  std::snprintf(buffer, sizeof(buffer), "0x%02X", static_cast<unsigned>(value));
  return buffer;
}

std::uint16_t readBe16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[at]) << 8) | bytes[at + 1]);
}
std::uint32_t readBe32(std::span<const std::uint8_t> bytes, std::size_t at) {
  return (static_cast<std::uint32_t>(bytes[at]) << 24) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 8) | bytes[at + 3];
}
std::uint32_t readLe32(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) |
         (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}
void writeBe32(Bytes& out, std::size_t at, std::uint32_t value) {
  out[at] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
  out[at + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  out[at + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  out[at + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}
std::uint32_t align16(std::uint32_t value) { return (value + 15u) & ~15u; }

Bytes swapDwords(std::span<const std::uint8_t> bytes) {
  Bytes out(bytes.begin(), bytes.end());
  for (std::size_t i = 0; i + 3 < out.size(); i += 4) std::swap(out[i], out[i + 3]), std::swap(out[i + 1], out[i + 2]);
  return out;
}

bool readWholeFile(const std::filesystem::path& path, Bytes* out, std::string* why) {
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec) {
    *why = "cannot stat " + path.string() + ": " + ec.message();
    return false;
  }
  if (size > kUsfMaxSparseBytes + kUsfMaxReservedBytes) {
    *why = "file is implausibly large (" + std::to_string(size) + " bytes)";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *why = "cannot open " + path.string();
    return false;
  }
  out->resize(static_cast<std::size_t>(size));
  if (size > 0) in.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(size));
  if (!in) {
    *why = "cannot read " + path.string();
    return false;
  }
  return true;
}

// ---- 1. the PSF/USF container ------------------------------------------------------------------

struct Tag {
  std::string key;
  std::string value;
};

struct TagList {
  std::vector<Tag> items;

  [[nodiscard]] const std::string* find(std::string_view key) const {
    for (const Tag& tag : items)
      if (tag.key == key) return &tag.value;
    return nullptr;
  }
};

struct Container {
  std::filesystem::path path;
  std::uint8_t version = 0;
  std::uint32_t reservedSize = 0;
  std::uint32_t programSize = 0;
  Bytes reserved;
  TagList tags;
};

void parseTags(std::span<const std::uint8_t> tail, TagList* tags) {
  static constexpr char kTagMarker[] = "[TAG]";
  const auto found = std::search(tail.begin(), tail.end(), std::begin(kTagMarker), std::end(kTagMarker) - 1);
  if (found == tail.end()) return;
  std::size_t pos = static_cast<std::size_t>(found - tail.begin()) + (sizeof(kTagMarker) - 1);
  while (pos < tail.size()) {
    std::size_t end = pos;
    while (end < tail.size() && tail[end] != '\n' && tail[end] != '\r') ++end;
    std::string line(reinterpret_cast<const char*>(tail.data() + pos), end - pos);
    pos = end;
    while (pos < tail.size() && (tail[pos] == '\n' || tail[pos] == '\r')) ++pos;
    if (line.empty()) continue;
    const std::size_t eq = line.find('=');
    if (eq == std::string::npos || eq == 0) continue;
    Tag tag;
    tag.key = line.substr(0, eq);
    tag.value = line.substr(eq + 1);
    tags->items.push_back(std::move(tag));
  }
}

Result<Container> parseContainer(std::span<const std::uint8_t> bytes, const std::filesystem::path& path) {
  if (bytes.size() < kPsfHeaderBytes)
    return fail<Container>(Code::TooSmall,
                           "USF: " + path.string() + " is shorter than the 16-byte PSF header");
  if (bytes[0] != 'P' || bytes[1] != 'S' || bytes[2] != 'F')
    return fail<Container>(Code::BadSignature,
                           "USF: " + path.string() + " is not a PSF-family file (magic is not \"PSF\")");
  Container out;
  out.path = path;
  out.version = bytes[3];
  if (out.version != kUsfContainerVersion)
    return fail<Container>(
        Code::UnsupportedVersion,
        "USF: " + path.string() + " has PSF version " + hexByte(out.version) +
            "; only 0x21 (Ultra Sound Format) can carry an SR64 reserved area (2SF/PSF1 bodies are not USF)",
        kPsfHeaderBytes - 1);
  out.reservedSize = readLe32(bytes, 4);
  out.programSize = readLe32(bytes, 8);
  if (out.reservedSize > kUsfMaxReservedBytes)
    return fail<Container>(Code::CorruptHeader,
                           "USF: " + path.string() + " reserved area is " + hexText(out.reservedSize) +
                               ", beyond the " + hexText(kUsfMaxReservedBytes) + " bound");
  if (out.programSize != 0)
    return fail<Container>(
        Code::CorruptHeader,
        "USF: " + path.string() + " declares program size " + hexText(out.programSize) +
            "; USF keeps its payload in the reserved area and the program section must be empty");
  const std::uint64_t need =
      static_cast<std::uint64_t>(kPsfHeaderBytes) + out.reservedSize + out.programSize;
  if (need > bytes.size())
    return fail<Container>(Code::CorruptHeader,
                           "USF: " + path.string() + " reserved area runs " + hexText(need - bytes.size()) +
                               " bytes past the file end");
  out.reserved.assign(bytes.begin() + static_cast<std::ptrdiff_t>(kPsfHeaderBytes),
                      bytes.begin() + static_cast<std::ptrdiff_t>(kPsfHeaderBytes + out.reservedSize));
  parseTags(bytes.subspan(static_cast<std::size_t>(need)), &out.tags);
  return ok(std::move(out));
}

Result<Container> readContainer(const std::filesystem::path& path) {
  Bytes bytes;
  std::string why;
  if (!readWholeFile(path, &bytes, &why)) return fail<Container>(Code::Io, "USF: " + why);
  return parseContainer(bytes, path);
}

struct Chunk {
  std::uint32_t offset = 0;
  Bytes bytes;
};

struct Sections {
  std::vector<Chunk> rom;
  std::vector<Chunk> state;
  bool romPresent = false;
  bool statePresent = false;
};

Result<Sections> parseSections(std::span<const std::uint8_t> reserved) {
  Sections out;
  std::size_t pos = 0;  // one token: present flag + chunks
  const auto parseToken = [&](std::vector<Chunk>* chunks) -> Result<bool> {
    if (pos == reserved.size())
      return fail<bool>(Code::CorruptHeader, "USF: reserved area ends where a section token was expected");
    if (reserved.size() - pos >= 4 && reserved[pos] == 'S' && reserved[pos + 1] == 'R' &&
        reserved[pos + 2] == '6' && reserved[pos + 3] == '4') {
      pos += 4;
      while (true) {
        if (pos + 4 > reserved.size())
          return fail<bool>(Code::CorruptHeader, "USF: SR64 section ends inside a chunk length");
        const std::uint32_t length = readLe32(reserved, pos);
        pos += 4;
        if (length == 0) break;
        if (pos + 4 > reserved.size())
          return fail<bool>(Code::CorruptHeader, "USF: SR64 chunk ends inside its offset word");
        const std::uint32_t offset = readLe32(reserved, pos);
        pos += 4;
        if (length > reserved.size() - pos)
          return fail<bool>(Code::CorruptHeader,
                            "USF: SR64 chunk of " + std::to_string(length) + " bytes runs past the reserved area");
        if (offset > kUsfMaxSparseBytes ||
            static_cast<std::uint64_t>(offset) + length > kUsfMaxSparseBytes)
          return fail<bool>(Code::CorruptHeader,
                            "USF: SR64 chunk at " + hexText(offset) + " leaves the sparse-image bound");
        Chunk chunk;
        chunk.offset = offset;
        chunk.bytes.assign(reserved.begin() + static_cast<std::ptrdiff_t>(pos),
                           reserved.begin() + static_cast<std::ptrdiff_t>(pos + length));
        pos += length;
        chunks->push_back(std::move(chunk));
        if (chunks->size() > 1024 * 1024)
          return fail<bool>(Code::CorruptHeader, "USF: SR64 section has an implausible chunk count");
      }
      return ok(true);
    }
    const std::uint32_t token = readLe32(reserved, pos);
    if (token != 0)
      return fail<bool>(Code::CorruptHeader,
                        "USF: unexpected reserved-area token " + hexText(token) + " at " +
                            hexText(pos) + " (expected SR64 or four zero bytes)");
    pos += 4;
    return ok(false);
  };

  if (reserved.empty()) return ok(std::move(out));
  {
    Result<bool> present = parseToken(&out.rom);
    if (!present.ok()) {
      present.error.detail.insert(0, "USF reserved area (ROM section): ");
      return fail<Sections>(present.error.code, present.error.detail, present.error.offset);
    }
    out.romPresent = present.value;
    if (!out.romPresent && out.rom.empty()) {
      // fine: 4 zero bytes mean "no ROM in this member"
    }
  }
  if (pos < reserved.size()) {
    Result<bool> present = parseToken(&out.state);
    if (!present.ok()) {
      present.error.detail.insert(0, "USF reserved area (save-state section): ");
      return fail<Sections>(present.error.code, present.error.detail, present.error.offset);
    }
    out.statePresent = present.value;
  }
  if (pos != reserved.size())
    return fail<Sections>(Code::CorruptHeader,
                          "USF: reserved area has trailing bytes after the save-state section (" +
                              std::to_string(reserved.size() - pos) + " byte(s))");
  return ok(std::move(out));
}

// The _lib chain and its sparse sections, in application order (deepest library first, song last).
struct Payload {
  std::filesystem::path miniPath;
  std::filesystem::path libraryPath;
  Container mini;
  std::vector<Chunk> romChunks;
  std::vector<Chunk> stateChunks;
};

bool isSafeSiblingLibName(std::string_view lib) noexcept {
  if (lib.empty() || lib == "." || lib == "..") return false;
  if (lib.find("..") != std::string_view::npos) return false;
  for (const char c : lib) {
    if (static_cast<unsigned char>(c) < 0x20u || c == '/' || c == '\\' || c == ':') return false;
  }
  return true;
}

Result<Container> readContainerChain(const std::filesystem::path& path, int maxDepth, int depth,
                                     std::vector<Container>* order) {
  if (depth > maxDepth)
    return fail<Container>(Code::LibDepthExceeded,
                           "USF: _lib recursion exceeded " + std::to_string(maxDepth) + " at " + path.string());
  Result<Container> container = readContainer(path);
  if (!container.ok()) return container;
  const std::string* lib = container.value.tags.find("_lib");
  if (lib != nullptr) {
    if (!isSafeSiblingLibName(*lib))
      return fail<Container>(Code::BadSignature,
                             "USF: " + path.string() + " has _lib=" + *lib +
                                 "; a _lib value must be a bare sibling file name");
    const std::filesystem::path libPath = path.parent_path() / *lib;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(libPath, ec))
      return fail<Container>(Code::LibMissing,
                             "USF: " + path.string() + " references _lib=" + *lib + " but " +
                                 libPath.string() + " is not a file");
    Result<Container> nested = readContainerChain(libPath, maxDepth, depth + 1, order);
    if (!nested.ok()) return nested;
  }
  order->push_back(std::move(container.value));
  return ok(order->back());
}

Result<Payload> loadPayload(const std::filesystem::path& miniPath, int maxLibDepth) {
  std::vector<Container> order;
  Result<Container> mini = readContainerChain(miniPath, maxLibDepth, 0, &order);
  if (!mini.ok()) return fail<Payload>(mini.error.code, mini.error.detail, mini.error.offset);

  Payload payload;
  payload.miniPath = miniPath;
  payload.mini = order.back();
  for (const Container& container : order) {
    Result<Sections> sections = parseSections(container.reserved);
    if (!sections.ok()) {
      return fail<Payload>(sections.error.code,
                           sections.error.detail + " (" + container.path.string() + ")",
                           sections.error.offset);
    }
    payload.romChunks.insert(payload.romChunks.end(), sections.value.rom.begin(),
                             sections.value.rom.end());
    payload.stateChunks.insert(payload.stateChunks.end(), sections.value.state.begin(),
                               sections.value.state.end());
  }
  if (order.size() >= 2)
    payload.libraryPath = order[order.size() - 2].path;
  return ok(std::move(payload));
}

// ---- 2. sparse images --------------------------------------------------------------------------

struct SparseImage {
  Bytes bytes;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;  // merged [start,end)
  std::uint64_t carried = 0;                                     // bytes actually carried
  std::size_t chunkCount = 0;
};

Result<SparseImage> reconstructRom(const std::vector<Chunk>& chunks) {
  if (chunks.empty())
    return fail<SparseImage>(Code::BadSignature,
                             "USF: the resolved ROM section carries no sparse chunks (nothing to extract "
                             "from; a library must carry the game's ROM ranges)");
  std::uint32_t size = 0;
  for (const Chunk& chunk : chunks)
    size = std::max(size, chunk.offset + static_cast<std::uint32_t>(chunk.bytes.size()));
  if (size > kUsfMaxSparseBytes)
    return fail<SparseImage>(Code::CorruptHeader, "USF: ROM image would exceed the sparse-image bound");
  SparseImage image;
  image.bytes.assign(size, 0);
  std::vector<std::pair<std::uint32_t, std::uint32_t>> spans;
  spans.reserve(chunks.size());
  for (const Chunk& chunk : chunks) {
    const Bytes swapped = swapDwords(chunk.bytes);
    std::copy(swapped.begin(), swapped.end(), image.bytes.begin() + chunk.offset);
    spans.emplace_back(chunk.offset, chunk.offset + static_cast<std::uint32_t>(chunk.bytes.size()));
  }
  std::sort(spans.begin(), spans.end());
  for (const auto& span : spans) {
    if (!image.ranges.empty() && span.first <= image.ranges.back().second)
      image.ranges.back().second = std::max(image.ranges.back().second, span.second);
    else
      image.ranges.push_back(span);
  }
  image.chunkCount = chunks.size();
  std::uint64_t carried = 0;
  for (const auto& range : image.ranges) carried += range.second - range.first;
  image.carried = carried;
  return ok(std::move(image));
}

Bytes reconstructState(const std::vector<Chunk>& chunks) {
  std::uint32_t size = 0;
  for (const Chunk& chunk : chunks)
    size = std::max(size, chunk.offset + static_cast<std::uint32_t>(chunk.bytes.size()));
  Bytes image(size, 0);
  for (const Chunk& chunk : chunks)
    std::copy(chunk.bytes.begin(), chunk.bytes.end(), image.begin() + chunk.offset);
  return image;
}

// The save state is stored the way Project64 writes it (native dwords); RDRAM is put back into the
// console's big-endian byte order so the game structures can be read. Empty + `why` on a malformed state.
Bytes stateRdram(std::span<const std::uint8_t> state, std::string* why) {
  if (state.size() < kSaveStateRdramOffset + 8) {
    *why = "save state is shorter than the documented Project64 v1.4 header";
    return {};
  }
  if (readLe32(state, 0) != kSaveStateIdentifier) {
    *why = "save state identifier is " + hexText(readLe32(state, 0)) + ", not the Project64 v1.4 value " +
           hexText(kSaveStateIdentifier);
    return {};
  }
  const std::uint32_t rdramSize = readLe32(state, 4);
  if (rdramSize != 0x400000u && rdramSize != 0x800000u && rdramSize != 0x200000u) {
    *why = "save state RDRAM size " + hexText(rdramSize) + " is not 2/4/8 MiB";
    return {};
  }
  const std::size_t available = state.size() - kSaveStateRdramOffset;
  const std::size_t copyBytes = std::min<std::size_t>(rdramSize, available);
  Bytes raw(rdramSize, 0);
  std::copy(state.begin() + static_cast<std::ptrdiff_t>(kSaveStateRdramOffset),
            state.begin() + static_cast<std::ptrdiff_t>(kSaveStateRdramOffset + copyBytes), raw.begin());
  return swapDwords(raw);
}

std::uint32_t gapBytesIn(const SparseImage& image, std::uint32_t start, std::uint32_t end,
                         int* gapCount) {
  std::uint32_t covered = 0;
  int gaps = 0;
  std::uint32_t cursor = start;
  for (const auto& range : image.ranges) {
    if (range.second <= start || range.first >= end) continue;
    const std::uint32_t lo = std::max(range.first, start);
    const std::uint32_t hi = std::min(range.second, end);
    if (lo > cursor) ++gaps;
    covered += hi - lo;
    cursor = std::max(cursor, hi);
  }
  if (cursor < end) ++gaps;
  if (gapCount != nullptr) *gapCount = gaps;
  return (end - start) - covered;
}

// ---- 3. Super Mario 64 ABI structures ----------------------------------------------------------

struct AlEntry {
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

struct AlSeqFile {
  bool found = false;
  std::uint32_t base = 0;
  int count = 0;
  std::vector<AlEntry> entries;
  std::uint32_t neededEnd = 0;
  int carriedStarts = 0;
};

// gMusicData: s16 revision 3, s16 count, then {s32 offset, u32 stored length} entries tiling the blob
// (docs/165 §2.3). Candidates are scored by how many sequences actually start with the mutebhv command.
AlSeqFile findSm64SequenceTable(const Bytes& rom) {
  AlSeqFile best;
  const auto romSpan = std::span<const std::uint8_t>(rom);
  for (std::uint32_t base = 0; base + 4 <= rom.size(); base += 2) {
    if (readBe16(romSpan, base) != kSm64SequenceRevision) continue;
    const int count = readBe16(romSpan, base + 2);
    if (count < 2 || count > 256) continue;
    const std::uint32_t header = align16(static_cast<std::uint32_t>(4 + 8 * count));
    if (static_cast<std::uint64_t>(base) + header > rom.size()) continue;
    std::vector<AlEntry> entries(static_cast<std::size_t>(count));
    bool valid = true;
    std::uint32_t run = header;
    for (int i = 0; i < count && valid; ++i) {
      AlEntry entry;
      entry.offset = readBe32(romSpan, base + 4 + static_cast<std::size_t>(8 * i));
      entry.size = readBe32(romSpan, base + 8 + static_cast<std::size_t>(8 * i));
      if (entry.offset != run || entry.size == 0 || entry.size > 0x40000) {
        valid = false;
        break;
      }
      run += entry.size;
      entries[static_cast<std::size_t>(i)] = entry;
    }
    if (!valid || run > 0x40000 || static_cast<std::uint64_t>(base) + run > rom.size()) continue;
    int carried = 0;
    int missing = 0;
    for (const AlEntry& entry : entries) {
      const std::uint8_t first = rom[base + entry.offset];
      if (first == kOotSequenceFirstCommand)
        ++carried;
      else if (first == 0x00)
        ++missing;
      else {
        valid = false;
        break;
      }
    }
    if (!valid || carried * 4 < count * 3) continue;
    if (carried > best.carriedStarts) {
      best.found = true;
      best.base = base;
      best.count = count;
      best.entries = std::move(entries);
      best.neededEnd = run;
      best.carriedStarts = carried;
    }
    (void)missing;
  }
  return best;
}

// SM64 .ctl/.tbl are ALSeqFiles too: magic 1 / magic 2, s16 count, {s32 offset, u32 length} records. The
// .ctl records tile contiguously from the padded header; the .tbl records are 16-aligned sample-bank spans
// that may be shared and need not be sorted (docs/165 §2.3/§10.2).
struct AlTable {
  bool found = false;
  std::uint32_t base = 0;
  int count = 0;
  std::vector<AlEntry> entries;
  std::uint32_t lastEnd = 0;
};

AlTable findSm64Ctl(const Bytes& rom) {
  AlTable best;
  const auto romSpan = std::span<const std::uint8_t>(rom);
  for (std::uint32_t base = 0; base + 4 <= rom.size(); base += 2) {
    if (readBe16(romSpan, base) != kAlSeqFileMagicCtl) continue;
    const int count = readBe16(romSpan, base + 2);
    if (count < 2 || count > 256) continue;
    const std::uint32_t header = align16(static_cast<std::uint32_t>(4 + 8 * count));
    if (static_cast<std::uint64_t>(base) + header > rom.size()) continue;
    std::vector<AlEntry> entries(static_cast<std::size_t>(count));
    bool valid = true;
    std::uint32_t run = header;
    for (int i = 0; i < count && valid; ++i) {
      AlEntry entry;
      entry.offset = readBe32(romSpan, base + 4 + static_cast<std::size_t>(8 * i));
      entry.size = readBe32(romSpan, base + 8 + static_cast<std::size_t>(8 * i));
      if (entry.offset != run || entry.size == 0 || (entry.size & 15u) != 0 || entry.size > 0x10000) {
        valid = false;
        break;
      }
      run += entry.size;
      entries[static_cast<std::size_t>(i)] = entry;
    }
    if (!valid || run > kMaxSm64TableBytes || static_cast<std::uint64_t>(base) + run > rom.size()) continue;
    if (!best.found || count > best.count) {
      best.found = true;
      best.base = base;
      best.count = count;
      best.entries = std::move(entries);
      best.lastEnd = run;
    }
  }
  return best;
}

AlTable findSm64Tbl(const Bytes& rom, int expectedCount) {
  AlTable best;
  const auto romSpan = std::span<const std::uint8_t>(rom);
  for (std::uint32_t base = 0; base + 4 <= rom.size(); base += 2) {
    if (readBe16(romSpan, base) != kAlSeqFileMagicTbl) continue;
    const int count = readBe16(romSpan, base + 2);
    if (count < 2 || count > 256) continue;
    if (expectedCount > 0 && count != expectedCount) continue;
    const std::uint32_t header = align16(static_cast<std::uint32_t>(4 + 8 * count));
    if (static_cast<std::uint64_t>(base) + header > rom.size()) continue;
    std::vector<AlEntry> entries(static_cast<std::size_t>(count));
    bool valid = true;
    std::uint32_t lastEnd = header;
    for (int i = 0; i < count && valid; ++i) {
      AlEntry entry;
      entry.offset = readBe32(romSpan, base + 4 + static_cast<std::size_t>(8 * i));
      entry.size = readBe32(romSpan, base + 8 + static_cast<std::size_t>(8 * i));
      if ((entry.offset & 15u) != 0 || (entry.size & 15u) != 0 || entry.size == 0 ||
          entry.offset < header || entry.offset + entry.size > kMaxSm64TableBytes ||
          static_cast<std::uint64_t>(base) + entry.offset + entry.size > rom.size()) {
        valid = false;
        break;
      }
      lastEnd = std::max(lastEnd, entry.offset + entry.size);
      entries[static_cast<std::size_t>(i)] = entry;
    }
    if (!valid) continue;
    if (!best.found || lastEnd > best.lastEnd) {
      best.found = true;
      best.base = base;
      best.count = count;
      best.entries = std::move(entries);
      best.lastEnd = lastEnd;
    }
  }
  return best;
}

struct BankSets {
  bool found = false;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  int assignments = 0;
  Bytes aux;
};

// gBankSetsData follows gMusicData: count u16 offsets (the first is 2*count), then per sequence a
// {u8 count, u8 bankIds[]} record, zero-padded to align16(max record end) (docs/165 §2.4).
BankSets findSm64BankSets(const Bytes& rom, const AlSeqFile& sequences, int bankCount) {
  BankSets out;
  if (!sequences.found || bankCount <= 0) return out;
  const std::uint32_t at = sequences.base + sequences.neededEnd;
  const std::uint32_t tableBytes = static_cast<std::uint32_t>(2 * sequences.count);
  if (static_cast<std::uint64_t>(at) + tableBytes > rom.size()) return out;
  const auto romSpan = std::span<const std::uint8_t>(rom);
  std::vector<std::uint32_t> offsets(static_cast<std::size_t>(sequences.count));
  for (int i = 0; i < sequences.count; ++i) {
    const std::uint32_t offset = readBe16(romSpan, at + static_cast<std::size_t>(2 * i));
    if (i == 0 && offset != tableBytes) return out;
    if (i > 0 && offset <= offsets[static_cast<std::size_t>(i - 1)]) return out;
    if (offset >= kMaxBankSetsBytes) return out;
    offsets[static_cast<std::size_t>(i)] = offset;
  }
  int assignments = 0;
  std::uint32_t maxEnd = tableBytes;
  for (int i = 0; i < sequences.count; ++i) {
    const std::uint32_t offset = offsets[static_cast<std::size_t>(i)];
    if (static_cast<std::uint64_t>(at) + offset + 1 > rom.size()) return out;
    const std::uint32_t count = rom[at + offset];
    if (count == 0 || count > static_cast<std::uint32_t>(bankCount)) return out;
    const std::uint32_t recordEnd = offset + 1 + count;
    if (static_cast<std::uint64_t>(at) + recordEnd > rom.size()) return out;
    for (std::uint32_t k = 1; k <= count; ++k) {
      if (rom[at + offset + k] >= bankCount) return out;
    }
    assignments += static_cast<int>(count);
    maxEnd = std::max(maxEnd, recordEnd);
  }
  const std::uint32_t size = align16(maxEnd);
  if (size > kMaxBankSetsBytes || static_cast<std::uint64_t>(at) + size > rom.size()) return out;
  for (std::uint32_t k = maxEnd; k < size; ++k)
    if (rom[at + k] != 0) return out;
  out.found = true;
  out.offset = at;
  out.size = size;
  out.assignments = assignments;
  out.aux.assign(rom.begin() + at, rom.begin() + at + size);
  return out;
}

// ---- 4. Zelda64 ABI structures (located in save-state RDRAM) -----------------------------------

struct AudioEntry {
  std::uint32_t romAddr = 0;
  std::uint32_t size = 0;
  std::int8_t medium = 0;
  std::int8_t cache = 0;
  std::int16_t sd1 = 0;
  std::int16_t sd2 = 0;
  std::int16_t sd3 = 0;
};

struct AudioTable {
  bool found = false;
  std::uint32_t offset = 0;  // in RDRAM
  std::uint32_t base = 0;    // header.romAddr (segment VROM base; 0 on the Rev A tables)
  int count = 0;
  int realEntries = 0;
  int pointerEntries = 0;
  std::uint32_t realSizeSum = 0;
  std::vector<AudioEntry> entries;
};

// One AudioTable: header {s16 count, s16 unkMediumParam, u32 romAddr, 8 zero}, then 16-byte entries
// (docs/166 §3.1/§3.2). Real entries tile the segment from header.romAddr; an entry with size 0 is a
// pointer to another entry (its romAddr field is a table index).
bool parseAudioTableAt(std::span<const std::uint8_t> rdram, std::uint32_t at, AudioTable* out) {
  const int count = readBe16(rdram, at);
  const std::int16_t unk = static_cast<std::int16_t>(readBe16(rdram, at + 2));
  const std::uint32_t base = readBe32(rdram, at + 4);
  if (count < 1 || count > 512 || unk != 0) return false;
  for (int i = 0; i < 8; ++i)
    if (rdram[at + 8 + static_cast<std::size_t>(i)] != 0) return false;
  if (base == 0 || base > 0x2000000 || (base & 15u) != 0) return false;
  if (static_cast<std::uint64_t>(at) + 16 + static_cast<std::uint64_t>(16) * static_cast<std::uint32_t>(count) >
      rdram.size())
    return false;
  AudioTable table;
  table.offset = at;
  table.base = base;
  table.count = count;
  table.entries.resize(static_cast<std::size_t>(count));
  std::uint32_t run = 0;
  for (int i = 0; i < count; ++i) {
    const std::size_t record = at + 16 + static_cast<std::size_t>(16) * static_cast<std::size_t>(i);
    AudioEntry entry;
    entry.romAddr = readBe32(rdram, record);
    entry.size = readBe32(rdram, record + 4);
    entry.medium = static_cast<std::int8_t>(rdram[record + 8]);
    entry.cache = static_cast<std::int8_t>(rdram[record + 9]);
    entry.sd1 = static_cast<std::int16_t>(readBe16(rdram, record + 10));
    entry.sd2 = static_cast<std::int16_t>(readBe16(rdram, record + 12));
    entry.sd3 = static_cast<std::int16_t>(readBe16(rdram, record + 14));
    if (entry.size == 0) {
      if (entry.romAddr >= static_cast<std::uint32_t>(count) || entry.romAddr == static_cast<std::uint32_t>(i))
        return false;
      ++table.pointerEntries;
    } else {
      if (entry.medium != 2) return false;
      if (entry.romAddr != base + run) return false;
      if ((entry.size & 15u) != 0 || entry.size > 0x800000) return false;
      run += entry.size;
      if (run > 0x800000) return false;
      ++table.realEntries;
    }
    table.entries[static_cast<std::size_t>(i)] = entry;
  }
  if (table.realEntries < 1 || table.pointerEntries > 8) return false;
  table.realSizeSum = run;
  table.found = true;
  *out = std::move(table);
  return true;
}

std::vector<AudioTable> findAudioTableCandidates(std::span<const std::uint8_t> rdram) {
  std::vector<AudioTable> tables;
  if (rdram.size() < 32) return tables;
  for (std::size_t at = 0; at + 16 <= rdram.size(); at += 2) {
    const std::uint16_t count = readBe16(rdram, at);
    if (count < 1 || count > 512) continue;
    if (readBe16(rdram, at + 2) != 0) continue;
    bool padZero = true;
    for (int i = 0; i < 8; ++i)
      if (rdram[at + 8 + static_cast<std::size_t>(i)] != 0) padZero = false;
    if (!padZero) continue;
    const std::uint32_t base = readBe32(rdram, at + 4);
    if (base == 0 || base > 0x2000000 || (base & 15u) != 0) continue;
    AudioTable table;
    if (!parseAudioTableAt(rdram, static_cast<std::uint32_t>(at), &table)) continue;
    tables.push_back(std::move(table));
    if (tables.size() >= kMaxAudioTables) break;
  }
  return tables;
}

bool isSequenceCache(const AudioTable& table) {
  if (table.realEntries < 2) return false;
  for (const AudioEntry& entry : table.entries) {
    if (entry.size == 0) continue;
    if (entry.cache == 4) return false;
    if (entry.sd1 != 0 || entry.sd2 != 0 || entry.sd3 != 0) return false;
  }
  return true;
}

bool isSoundfontTable(const AudioTable& table) {
  if (table.realEntries < 2) return false;
  int withCounts = 0;
  for (const AudioEntry& entry : table.entries) {
    if (entry.size == 0) continue;
    if (entry.cache == 4) return false;
    if (entry.sd2 != 0) ++withCounts;
  }
  return withCounts * 2 >= table.realEntries;
}

bool isSampleBankTable(const AudioTable& table) {
  if (table.realEntries < 1) return false;
  for (const AudioEntry& entry : table.entries) {
    if (entry.size == 0) continue;
    if (entry.cache != 4) return false;
    if (entry.sd1 != 0 || entry.sd2 != 0 || entry.sd3 != 0) return false;
  }
  return true;
}

struct OotTables {
  bool found = false;
  AudioTable soundfont;
  AudioTable sequences;
  AudioTable samplebank;
  int sequenceCarriedStarts = 0;
  std::vector<std::uint8_t> fontList;
  std::string why;
};

// Sequence start in ROM: the measured 64th Note v1.0 save states write ABSOLUTE segment-VROM values into
// the entries (header.romAddr = the segment base), while the retail Rev A tables use header.romAddr = 0 and
// relative entries. Both forms are handled by one rule: if the entry value already looks absolute (>= the
// header base), use it; otherwise add the base. The 0xD3 first byte validates the answer.
std::uint32_t sequenceRomOffset(const AudioTable& table, const AudioEntry& entry) {
  return entry.romAddr >= table.base ? entry.romAddr : table.base + entry.romAddr;
}

OotTables findOotTables(const Bytes& rdramBytes, const Bytes& rom) {
  OotTables out;
  const auto rdram = std::span<const std::uint8_t>(rdramBytes);
  const std::vector<AudioTable> candidates = findAudioTableCandidates(rdram);

  // Sequence table: every real entry's romAddr, read as a ROM offset, must start with the mutebhv command.
  const AudioTable* bestSequence = nullptr;
  int bestScore = 0;
  for (const AudioTable& table : candidates) {
    if (!isSequenceCache(table)) continue;
    int score = 0;
    bool usable = true;
    for (const AudioEntry& entry : table.entries) {
      if (entry.size == 0) continue;
      const std::uint32_t start = sequenceRomOffset(table, entry);
      if (static_cast<std::uint64_t>(start) + entry.size > rom.size()) {
        usable = false;
        break;
      }
      if (rom[start] == kOotSequenceFirstCommand) ++score;
    }
    if (!usable) continue;
    if (score > bestScore) {
      bestScore = score;
      bestSequence = &table;
    }
  }
  if (bestSequence == nullptr || bestScore * 4 < bestSequence->realEntries * 3) {
    out.why = "no Zelda64 sequence table found in the save-state RDRAM (candidates: " +
              std::to_string(candidates.size()) + ")";
    return out;
  }
  out.sequences = *bestSequence;
  out.sequenceCarriedStarts = bestScore;

  // Soundfont / sample-bank tables: distinguishable by their entry aux fields (docs/166 §3.5: soundfont
  // entries carry instrument/drum counts in shortData2 and sample-bank ids in shortData1; sample-bank
  // entries carry zero aux and cache 4).
  int bestFontScore = -1;
  int bestSampleScore = -1;
  for (const AudioTable& table : candidates) {
    if (table.offset == out.sequences.offset) continue;
    if (isSoundfontTable(table)) {
      int score = 0;
      for (const AudioEntry& entry : table.entries)
        if (entry.size != 0 && entry.sd2 != 0) ++score;
      if (score > bestFontScore) {
        bestFontScore = score;
        out.soundfont = table;
      }
    } else if (isSampleBankTable(table)) {
      if (table.realEntries > bestSampleScore) {
        bestSampleScore = table.realEntries;
        out.samplebank = table;
      }
    }
  }
  if (!out.soundfont.found || !out.samplebank.found) {
    out.why = "found the sequence table at RDRAM " + hexText(out.sequences.offset) + " (count " +
              std::to_string(out.sequences.count) + ", " + std::to_string(bestScore) + " carried starts) but " +
              (out.soundfont.found ? "" : "no soundfont table; ") +
              (out.samplebank.found ? "" : "no sample-bank table");
    return out;
  }

  // gSequenceFontTable is the flat code gap between the soundfont table and the sequence table
  // (docs/166 §3.4): 110 u16 offsets followed by the per-sequence {u8 count, u8 ids[]} lists.
  const std::uint64_t fontStart = static_cast<std::uint64_t>(out.soundfont.offset) + 16 +
                                  static_cast<std::uint64_t>(16) * static_cast<std::uint32_t>(out.soundfont.count);
  const std::uint64_t fontEnd = out.sequences.offset;
  if (fontEnd > fontStart && fontEnd - fontStart <= 0x1000 && fontEnd <= rdramBytes.size()) {
    const std::uint32_t length = static_cast<std::uint32_t>(fontEnd - fontStart);
    bool valid = length >= static_cast<std::uint32_t>(2 * out.sequences.count);
    if (valid) {
      for (int i = 0; i < out.sequences.count && valid; ++i) {
        const std::uint32_t offset =
            readBe16(rdram, static_cast<std::size_t>(fontStart) + static_cast<std::size_t>(2 * i));
        if (offset + 1 > length) {
          valid = false;
          break;
        }
        const std::uint32_t fonts = rdram[static_cast<std::size_t>(fontStart) + offset];
        if (fonts == 0 || fonts > static_cast<std::uint32_t>(out.soundfont.count) || offset + 1 + fonts > length) {
          valid = false;
          break;
        }
        for (std::uint32_t k = 0; k < fonts; ++k) {
          if (rdram[static_cast<std::size_t>(fontStart) + offset + 1 + k] >=
              static_cast<std::uint32_t>(out.soundfont.count)) {
            valid = false;
            break;
          }
        }
      }
    }
    if (valid) {
      out.fontList.assign(rdram.begin() + static_cast<std::ptrdiff_t>(fontStart),
                          rdram.begin() + static_cast<std::ptrdiff_t>(fontEnd));
    }
  }
  out.found = true;
  return out;
}

// ---- 5. the per-song selector and sequence resolution ------------------------------------------

struct Selector {
  int sequenceId = -1;
  std::uint32_t stateOffset = 0;
  std::array<std::uint8_t, 4> raw{};
  bool fromBaseState = false;
  std::string evidence;
};

// A miniUSF's selector is a 4-byte save-state override of the form [id, 0x00, 0x05, 0x24] — the little-
// endian storage of the big-endian word 0x24050000|id, the MIPS `addiu a1,zero,imm` immediate of the
// sequence-play call (measured on all 147 local songs; scratch/n64/work/usf/NOTES.md).
bool isSelectorPatch(const Chunk& chunk) {
  return chunk.bytes.size() == 4 && chunk.bytes[1] == 0x00 && chunk.bytes[2] == 0x05 &&
         chunk.bytes[3] == 0x24;
}

Selector findSelectorInMini(const Container& mini, int sequenceCount, std::string* why) {
  Selector selector;
  Result<Sections> sections = parseSections(mini.reserved);
  if (!sections.ok()) {
    *why = sections.error.detail;
    return selector;
  }
  for (const Chunk& chunk : sections.value.state) {
    if (!isSelectorPatch(chunk)) continue;
    const int id = chunk.bytes[0];
    if (id < 0 || id >= sequenceCount) continue;
    selector.sequenceId = id;
    selector.stateOffset = chunk.offset;
    std::copy(chunk.bytes.begin(), chunk.bytes.end(), selector.raw.begin());
    selector.evidence = "save-state override at state offset " + hexText(chunk.offset) + " = " +
                        hexByte(selector.raw[0]) + " " + hexByte(selector.raw[1]) + " " +
                        hexByte(selector.raw[2]) + " " + hexByte(selector.raw[3]) +
                        " (word " + hexText(kSelectorWordHigh | static_cast<std::uint32_t>(id)) + ")";
    return selector;
  }
  *why = "no selector override found";
  return selector;
}

// A miniUSF with no override (SM64 "16 Powerful Mario") names the song by the BASE save state's immediate.
// Its address is the offset every sibling song of the same library overrides, so find that majority offset
// and read the base value there.
bool readBaseStateSelector(const Payload& payload, int sequenceCount, Selector* selector, std::string* why) {
  if (payload.libraryPath.empty()) {
    *why = "the miniUSF has no selector override and no _lib library to read a base selector from";
    return false;
  }
  // Majority selector offset among sibling miniUSFs of the same library.
  std::error_code ec;
  const std::filesystem::path dir = payload.miniPath.parent_path();
  const std::string libName = payload.libraryPath.filename().string();
  std::vector<std::uint32_t> offsets;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec) break;
    if (!entry.is_regular_file()) continue;
    std::string name = entry.path().filename().string();
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (name.size() < 8 || name.compare(name.size() - 8, 8, ".miniusf") != 0) continue;
    Result<Container> sibling = readContainer(entry.path());
    if (!sibling.ok()) continue;
    const std::string* lib = sibling.value.tags.find("_lib");
    if (lib == nullptr || *lib != libName) continue;
    Result<Sections> sections = parseSections(sibling.value.reserved);
    if (!sections.ok()) continue;
    for (const Chunk& chunk : sections.value.state) {
      if (isSelectorPatch(chunk) && chunk.bytes[0] < sequenceCount) offsets.push_back(chunk.offset);
    }
  }
  if (offsets.empty()) {
    *why = "the miniUSF has no selector override and the folder has no sibling songs to locate the base "
           "save-state selector";
    return false;
  }
  std::sort(offsets.begin(), offsets.end());
  std::uint32_t bestOffset = offsets.front();
  std::size_t bestCount = 0;
  for (std::size_t i = 0; i < offsets.size();) {
    std::size_t j = i;
    while (j < offsets.size() && offsets[j] == offsets[i]) ++j;
    if (j - i > bestCount) {
      bestCount = j - i;
      bestOffset = offsets[i];
    }
    i = j;
  }
  // Read that 4-byte word from the library's base save state (raw stored order -> hardware word).
  Result<Payload> libraryPayload = loadPayload(payload.libraryPath, kUsfMaxLibDepth);
  if (!libraryPayload.ok()) {
    *why = libraryPayload.error.detail;
    return false;
  }
  Chunk patch;
  patch.offset = bestOffset;
  // Find the bytes at that offset in the reconstructed state image.
  Bytes state = reconstructState(libraryPayload.value.stateChunks);
  if (static_cast<std::uint64_t>(bestOffset) + 4 > state.size()) {
    *why = "base save state is too short to hold the selector offset " + hexText(bestOffset);
    return false;
  }
  patch.bytes.assign(state.begin() + bestOffset, state.begin() + bestOffset + 4);
  const std::uint32_t word = (static_cast<std::uint32_t>(patch.bytes[3]) << 24) |
                             (static_cast<std::uint32_t>(patch.bytes[2]) << 16) |
                             (static_cast<std::uint32_t>(patch.bytes[1]) << 8) | patch.bytes[0];
  if ((word & 0xFFFFFF00u) != kSelectorWordHigh) {
    *why = "base save state word at " + hexText(bestOffset) + " is " + hexText(word) +
           ", not the expected addiu immediate";
    return false;
  }
  const int id = static_cast<int>(word & 0xFFu);
  if (id < 0 || id >= sequenceCount) {
    *why = "base save-state sequence id " + std::to_string(id) + " is outside the table's " +
           std::to_string(sequenceCount) + " entries";
    return false;
  }
  selector->sequenceId = id;
  selector->stateOffset = bestOffset;
  selector->fromBaseState = true;
  selector->raw = {patch.bytes[0], patch.bytes[1], patch.bytes[2], patch.bytes[3]};
  selector->evidence = "no override in this miniUSF; base save state at offset " + hexText(bestOffset) +
                       " holds word " + hexText(word) + " -> sequence id " + hexText(static_cast<std::uint32_t>(id)) +
                       " (majority override offset of " + std::to_string(bestCount) + " sibling song(s))";
  return true;
}

// MM (the Zelda64 sibling): the selector is a save-state DWORD, not an instruction immediate. See
// kMmSelectorStateOffset for the measured address/shape and the 117/118 oracle cross-check.
bool findMmSelector(const Payload& payload, int sequenceCount, Selector* selector, std::string* why) {
  constexpr std::uint32_t kNeeded = kMmSelectorStateOffset + 4;
  const Bytes state = reconstructState(payload.stateChunks);
  if (state.size() < kNeeded) {
    *why = "MM: the save state is " + std::to_string(state.size()) +
           " bytes, shorter than the selector dword at offset " + hexText(kMmSelectorStateOffset);
    return false;
  }
  const std::uint32_t word = readLe32(state, kMmSelectorStateOffset);
  if ((word & 0xFFFFFF00u) != kMmSelectorWordHigh) {
    *why = "MM: the save-state dword at offset " + hexText(kMmSelectorStateOffset) + " is " + hexText(word) +
           ", not the measured 0x00008000|sequence-id shape (a miniUSF that is not a Zelda64 MM capture?)";
    return false;
  }
  const int id = static_cast<int>(word & kMmSelectorIdMask);
  if (id < 0 || id >= sequenceCount) {
    *why = "MM: the save-state sequence id " + std::to_string(id) + " is outside the located table's " +
           std::to_string(sequenceCount) + " entries";
    return false;
  }
  // Did the miniUSF itself override the word, or is this the library's base value?
  bool fromMini = false;
  Result<Sections> sections = parseSections(payload.mini.reserved);
  if (sections.ok()) {
    for (const Chunk& chunk : sections.value.state) {
      if (chunk.offset <= kMmSelectorStateOffset &&
          kMmSelectorStateOffset < static_cast<std::uint64_t>(chunk.offset) + chunk.bytes.size()) {
        fromMini = true;
        break;
      }
    }
  }
  selector->sequenceId = id;
  selector->stateOffset = kMmSelectorStateOffset;
  selector->raw = {state[kMmSelectorStateOffset], state[kMmSelectorStateOffset + 1],
                   state[kMmSelectorStateOffset + 2], state[kMmSelectorStateOffset + 3]};
  selector->fromBaseState = !fromMini;
  selector->evidence = "MM save-state dword at offset " + hexText(kMmSelectorStateOffset) + " = " +
                       hexText(word) + " -> sequence id " + std::to_string(id) +
                       (fromMini ? " (the miniUSF's own override)"
                                 : " (not overridden: the base save state's value; the library was captured on "
                                   "id 127 = NA_BGM_END_CREDITS_SECOND_HALF)");
  return true;
}


// ---- 5b. compact-MIDI / generic N64 USF selectors and live RDRAM ALCSeq reconstruction ---------

constexpr std::uint32_t kDk64SelectorStateOffset = 0x70u;
constexpr int kDk64MusicSlots = 175;  // Table 0: 0=Silence, 1..174 real songs
constexpr int kMaxCompactSequenceId = 2048;

bool isCompactMidiAbi(MmlAbiId abi) noexcept {
  return abi == MmlAbiId::Conker || abi == MmlAbiId::GoldenEye || abi == MmlAbiId::BanjoKazooie ||
         abi == MmlAbiId::Dk64 || abi == MmlAbiId::BanjoTooie;
}

const char* abiLabel(MmlAbiId abi) noexcept {
  switch (abi) {
    case MmlAbiId::Sm64: return "sm64";
    case MmlAbiId::Oot: return "oot";
    case MmlAbiId::Mm: return "mm";
    case MmlAbiId::Conker: return "conker";
    case MmlAbiId::GoldenEye: return "goldeneye";
    case MmlAbiId::BanjoKazooie: return "banjo-kazooie";
    case MmlAbiId::Dk64: return "dk64";
    case MmlAbiId::BanjoTooie: return "banjo-tooie";
    case MmlAbiId::Unknown: break;
  }
  return "unknown";
}

std::string lowerAscii(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

// Read a little-endian dword at `offset` in the merged state image (mini chunks override base state).
bool readStateLe32WithOverlay(std::span<const std::uint8_t> baseState, std::span<const Chunk> miniChunks,
                              std::uint32_t offset, std::uint32_t* outWord) {
  std::array<std::uint8_t, 4> bytes{};
  std::array<bool, 4> have{};
  for (std::size_t i = 0; i < 4; ++i) {
    const std::uint32_t target = offset + static_cast<std::uint32_t>(i);
    if (target < baseState.size()) {
      bytes[i] = baseState[target];
      have[i] = true;
    }
  }
  for (const Chunk& chunk : miniChunks) {
    const std::uint64_t end = static_cast<std::uint64_t>(chunk.offset) + chunk.bytes.size();
    for (std::size_t i = 0; i < 4; ++i) {
      const std::uint32_t target = offset + static_cast<std::uint32_t>(i);
      if (target >= chunk.offset && target < end) {
        bytes[i] = chunk.bytes[target - chunk.offset];
        have[i] = true;
      }
    }
  }
  if (!have[0] || !have[1] || !have[2] || !have[3]) return false;
  *outWord = static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
             (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
  return true;
}

struct RdramUndoGuard {
  Bytes* rdram = nullptr;
  std::vector<std::pair<std::uint32_t, Bytes>> undo;

  ~RdramUndoGuard() {
    if (rdram == nullptr) return;
    for (auto it = undo.rbegin(); it != undo.rend(); ++it) {
      std::copy(it->second.begin(), it->second.end(), rdram->begin() + it->first);
    }
  }
};

void patchMiniStateToRdram(Bytes* rdram, std::span<const Chunk> miniStateChunks,
                           std::vector<std::pair<std::uint32_t, std::uint32_t>>* touchedRanges,
                           RdramUndoGuard* undoGuard) {
  if (rdram == nullptr || rdram->empty() || miniStateChunks.empty()) return;
  if (undoGuard != nullptr) undoGuard->rdram = rdram;
  const std::uint32_t rdramSize = static_cast<std::uint32_t>(rdram->size());
  for (const Chunk& chunk : miniStateChunks) {
    const std::uint64_t end = static_cast<std::uint64_t>(chunk.offset) + chunk.bytes.size();
    if (end <= kSaveStateRdramOffset || chunk.offset >= static_cast<std::uint64_t>(kSaveStateRdramOffset) + rdramSize)
      continue;
    const std::uint32_t rLo = chunk.offset > kSaveStateRdramOffset ? chunk.offset - kSaveStateRdramOffset : 0u;
    const std::uint32_t rHi =
        static_cast<std::uint32_t>(std::min<std::uint64_t>(end - kSaveStateRdramOffset, rdramSize));
    if (rLo >= rHi) continue;
    if (undoGuard != nullptr) {
      const std::uint32_t aLo = rLo & ~3u;
      const std::uint32_t aHi = std::min<std::uint32_t>(rdramSize, (rHi + 3u) & ~3u);
      undoGuard->undo.emplace_back(aLo, Bytes(rdram->begin() + aLo, rdram->begin() + aHi));
    }
    for (std::uint32_t r = rLo; r < rHi; ++r) {
      (*rdram)[r ^ 3u] = chunk.bytes[(kSaveStateRdramOffset + r) - chunk.offset];
    }
    if (touchedRanges != nullptr) touchedRanges->emplace_back(rLo, rHi);
  }
}

struct AlcSeqCandidate {
  std::uint32_t structOffset = 0;
  std::uint32_t baseOffset = 0;
  std::uint32_t validTracks = 0;
  std::uint32_t division = 0;
  bool isBanjoTooie32 = false;
  std::uint32_t trackCount = 16;
  std::array<std::uint32_t, 32> curLocs{};
  std::uint32_t channelMask = 0xFFFFFFFFu;
  int touchedBytes = 0;
};

int rangeOverlap(std::span<const std::pair<std::uint32_t, std::uint32_t>> ranges, std::uint32_t lo,
                 std::uint32_t hi) {
  int sum = 0;
  for (const auto& [rLo, rHi] : ranges) {
    if (rHi <= lo || rLo >= hi) continue;
    sum += static_cast<int>(std::min(hi, rHi) - std::max(lo, rLo));
  }
  return sum;
}

bool tryParseAlcSeqAt(std::span<const std::uint8_t> rdram, std::uint32_t qnptOff,
                      std::span<const std::pair<std::uint32_t, std::uint32_t>> touched, AlcSeqCandidate* out) {
  static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 10> kQnptTable{{
      {24u, 0x3D2AAAABu},
      {48u, 0x3CAAAAABu},
      {96u, 0x3C2AAAABu},
      {120u, 0x3C088889u},
      {192u, 0x3BAAAAABu},
      {240u, 0x3B888889u},
      {384u, 0x3B2AAAABu},
      {480u, 0x3B088889u},
      {768u, 0x3AAAAAAAu},
      {960u, 0x3A888889u},
  }};
  if (qnptOff < 8u || (qnptOff & 3u) != 0u || static_cast<std::uint64_t>(qnptOff) + 0x50u > rdram.size())
    return false;
  const std::uint32_t qnptWord = readBe32(rdram, qnptOff);
  std::uint32_t division = 0;
  for (const auto& [div, bits] : kQnptTable) {
    if (qnptWord == bits) {
      division = div;
      break;
    }
  }
  if (division == 0) return false;

  const std::uint32_t structOffset = qnptOff - 8u;
  const std::uint32_t baseVA = readBe32(rdram, structOffset);
  const std::uint32_t validTracks = readBe32(rdram, structOffset + 4u);
  if (validTracks == 0u || baseVA < 0x80000000u) return false;
  const std::uint32_t baseOffset = baseVA - 0x80000000u;
  if (static_cast<std::uint64_t>(baseOffset) + 68u > rdram.size()) return false;

  bool isBt32 = (validTracks > 0xFFFFu);
  std::uint32_t tc = 16u;
  if (static_cast<std::uint64_t>(baseOffset) + 16u <= rdram.size() && readBe32(rdram, baseOffset) == division) {
    const std::uint32_t candidateTc = readBe32(rdram, baseOffset + 4u);
    if (candidateTc >= 1u && candidateTc <= 32u &&
        static_cast<std::uint64_t>(baseOffset) + 8u + 4u * candidateTc <= rdram.size() &&
        readBe32(rdram, baseOffset + 8u) == 8u + 4u * candidateTc) {
      isBt32 = true;
      tc = candidateTc;
    }
  } else if (isBt32) {
    tc = 32u;
  }

  const std::uint32_t maxPtr = static_cast<std::uint32_t>(std::min<std::uint64_t>(0x80000000ull + rdram.size(),
                                                                                   baseVA + 0x80000ull));
  int validPtrs = 0;
  std::array<std::uint32_t, 32> curLocs{};
  const std::uint32_t maxCheckTracks = isBt32 ? 32u : 16u;
  for (std::uint32_t t = 0; t < maxCheckTracks; ++t) {
    if (((validTracks >> t) & 1u) == 0u) continue;
    const std::uint64_t fieldOff = static_cast<std::uint64_t>(structOffset) + 0x18u + 4u * t;
    if (fieldOff + 4u > rdram.size()) break;
    const std::uint32_t ptr = readBe32(rdram, static_cast<std::size_t>(fieldOff));
    if (ptr == 0u) continue;
    if (ptr < baseVA + 16u || ptr >= maxPtr) return false;
    curLocs[t] = ptr;
    ++validPtrs;
  }
  if (validPtrs == 0) return false;

  out->structOffset = structOffset;
  out->baseOffset = baseOffset;
  out->validTracks = validTracks;
  out->division = division;
  out->isBanjoTooie32 = isBt32;
  out->trackCount = tc;
  out->curLocs = curLocs;
  out->channelMask = 0xFFFFFFFFu;
  if (isBt32 && static_cast<std::uint64_t>(structOffset) + 0x20Cu <= rdram.size()) {
    const std::uint32_t mask = readBe32(rdram, structOffset + 0x208u);
    if (mask != 0u && mask != 0xFFFFFFFFu && (mask & validTracks) != 0u) {
      out->channelMask = mask;
    }
  }
  out->touchedBytes = rangeOverlap(touched, baseOffset, baseOffset + 0x20000u) +
                      rangeOverlap(touched, structOffset, structOffset + 0x100u);
  return true;
}

std::vector<AlcSeqCandidate> findAlcSeqCandidates(
    std::span<const std::uint8_t> rdram, std::span<const AlcSeqCandidate> seeds,
    std::span<const std::pair<std::uint32_t, std::uint32_t>> touched, bool allowFullScan) {
  std::vector<AlcSeqCandidate> found;
  if (rdram.size() < 0x60u) return found;

  const auto addIfValid = [&](std::uint32_t qnptOff) {
    for (const AlcSeqCandidate& existing : found) {
      if (existing.structOffset + 8u == qnptOff) return;
    }
    AlcSeqCandidate cand;
    if (tryParseAlcSeqAt(rdram, qnptOff, touched, &cand)) found.push_back(std::move(cand));
  };

  for (const AlcSeqCandidate& seed : seeds) addIfValid(seed.structOffset + 8u);

  for (const auto& [rLo, rHi] : touched) {
    const std::uint32_t scanLo = (rLo >= 0x60u ? rLo - 0x60u : 8u) & ~3u;
    const std::uint32_t scanHi =
        std::min<std::uint32_t>(static_cast<std::uint32_t>(rdram.size() - 0x50u), (rHi + 0x60u) & ~3u);
    for (std::uint32_t off = std::max(8u, scanLo); off <= scanHi; off += 4u) {
      const std::uint8_t top = rdram[off];
      if (top < 0x3Au || top > 0x3Du) continue;
      addIfValid(off);
    }
  }

  if (found.empty() && allowFullScan) {
    const std::uint32_t limit = static_cast<std::uint32_t>(rdram.size() - 0x50u);
    for (std::uint32_t off = 8u; off <= limit; off += 4u) {
      const std::uint8_t top = rdram[off];
      if (top < 0x3Au || top > 0x3Du) continue;
      addIfValid(off);
    }
  }

  std::stable_sort(found.begin(), found.end(), [](const AlcSeqCandidate& a, const AlcSeqCandidate& b) {
    if ((a.touchedBytes > 0) != (b.touchedBytes > 0)) return a.touchedBytes > b.touchedBytes;
    if (a.touchedBytes != b.touchedBytes) return a.touchedBytes > b.touchedBytes;
    return a.structOffset < b.structOffset;
  });
  return found;
}

// Advance from the start of the last track to its EndOfTrack (0xFF 0x2F), skipping `FE` back-references
// and `FF` meta operands so random operand bytes cannot trigger an early stop.
std::uint32_t scanCompactSeqEnd(std::span<const std::uint8_t> rdram, std::uint32_t baseOffset,
                                std::uint32_t lastTrackStart) {
  const std::uint32_t cap =
      static_cast<std::uint32_t>(std::min<std::uint64_t>(rdram.size() - baseOffset, 0x40000u));
  std::uint32_t p = lastTrackStart;
  while (p < cap) {
    const std::uint8_t b = rdram[baseOffset + p];
    if (b == 0xFEu) {
      if (p + 1u < cap && rdram[baseOffset + p + 1u] == 0xFEu) {
        p += 2u;
      } else {
        p += 4u;
      }
      continue;
    }
    if (b == 0xFFu && p + 1u < cap) {
      const std::uint8_t meta = rdram[baseOffset + p + 1u];
      if (meta == 0x2Fu) return p + 2u;
      if (meta == 0x51u) {
        p += 5u;
        continue;
      }
      if (meta == 0x2Eu) {
        p += 4u;
        continue;
      }
      if (meta == 0x2Du) {
        p += 8u;
        continue;
      }
    }
    ++p;
  }
  return 0u;
}

bool extractNonZeroSlice(std::span<const std::uint8_t> rdram, std::uint32_t offset, std::size_t length,
                         Bytes* out) {
  if (static_cast<std::uint64_t>(offset) + length > rdram.size()) return false;
  int nonZero = 0;
  for (std::size_t i = 0; i < length; ++i) {
    if (rdram[offset + i] != 0) ++nonZero;
  }
  if (nonZero < 6) return false;
  out->assign(rdram.begin() + static_cast<std::ptrdiff_t>(offset),
              rdram.begin() + static_cast<std::ptrdiff_t>(offset + length));
  return true;
}

void extractAlcSeqFromRdram(std::span<const std::uint8_t> rdram, const AlcSeqCandidate& cand,
                            bool reconstructSequence, Bytes* outSequence, Bytes* outFingerprint) {
  outSequence->clear();
  outFingerprint->clear();
  const std::uint32_t hdrSize = cand.isBanjoTooie32 ? (8u + 4u * cand.trackCount) : 68u;
  const std::uint32_t baseVA = 0x80000000u | cand.baseOffset;

  // 1. Fingerprint from track body at header end, else from the earliest active `curLoc`.
  if (!extractNonZeroSlice(rdram, cand.baseOffset + hdrSize, 24u, outFingerprint)) {
    for (std::uint32_t t = 0; t < (cand.isBanjoTooie32 ? 32u : 16u); ++t) {
      if (cand.curLocs[t] <= baseVA) continue;
      const std::uint32_t rel = cand.curLocs[t] - baseVA;
      if (extractNonZeroSlice(rdram, cand.baseOffset + rel, 24u, outFingerprint)) break;
    }
  }
  if (!reconstructSequence) return;

  if (cand.isBanjoTooie32) {
    if (static_cast<std::uint64_t>(cand.baseOffset) + hdrSize >= rdram.size()) return;
    if (readBe32(rdram, cand.baseOffset) != cand.division) return;
    const std::uint32_t tc = readBe32(rdram, cand.baseOffset + 4u);
    if (tc == 0 || tc > 32u) return;
    const std::uint32_t realHdr = 8u + 4u * tc;
    std::uint32_t maxOff = 0u;
    for (std::uint32_t t = 0; t < tc; ++t) {
      const std::uint32_t o = readBe32(rdram, cand.baseOffset + 8u + 4u * t);
      if (o == 0u) continue;
      if (o < realHdr || o >= 0x40000u || static_cast<std::uint64_t>(cand.baseOffset) + o >= rdram.size())
        return;
      maxOff = std::max(maxOff, o);
    }
    if (maxOff == 0u) return;
    const std::uint32_t seqEnd = scanCompactSeqEnd(rdram, cand.baseOffset, maxOff);
    if (seqEnd <= realHdr) return;
    Bytes seq(rdram.begin() + static_cast<std::ptrdiff_t>(cand.baseOffset),
              rdram.begin() + static_cast<std::ptrdiff_t>(cand.baseOffset + seqEnd));
    if (decodeConkerSequence(seq, 100000, ConkerSequenceLayout::BanjoTooie32).ok()) {
      *outSequence = std::move(seq);
    }
    return;
  }

  // Standard16 (`ALCMidiHdr`): rebuild header offsets from `curLoc` + `FF 2F` track terminators so stale
  // header bytes left by previously loaded songs in shared RAM buffers never corrupt the sequence.
  std::array<std::uint32_t, 16> trackOff{};
  std::uint32_t maxOff = 0u;
  int activeCount = 0;
  for (std::uint32_t t = 0; t < 16u; ++t) {
    if (((cand.validTracks >> t) & 1u) == 0u || cand.curLocs[t] < baseVA) continue;
    const std::uint32_t curRel = cand.curLocs[t] - baseVA;
    if (curRel >= 0x40000u || static_cast<std::uint64_t>(cand.baseOffset) + curRel >= rdram.size()) continue;
    std::uint32_t start = 0u;
    if (t == 0u && curRel >= 68u && curRel <= 128u) {
      start = 68u;
    } else {
      for (std::uint32_t back = 2u; back <= 6u && curRel >= back + 2u; ++back) {
        if (rdram[cand.baseOffset + curRel - back] == 0x2Fu &&
            rdram[cand.baseOffset + curRel - back - 1u] == 0xFFu) {
          start = curRel - back + 1u;
          break;
        }
      }
      if (start == 0u && curRel > 68u && rdram[cand.baseOffset + curRel - 1u] < 0x80u) {
        start = curRel - 1u;
      }
      if (start == 0u) {
        const std::uint32_t hdrOff = readBe32(rdram, cand.baseOffset + 4u * t);
        if (hdrOff >= 68u && hdrOff <= curRel && hdrOff > maxOff) start = hdrOff;
      }
    }
    if (start >= 68u) {
      trackOff[t] = start;
      maxOff = std::max(maxOff, start);
      ++activeCount;
    }
  }
  if (activeCount == 0 || maxOff < 68u) return;

  const std::uint32_t seqEnd = scanCompactSeqEnd(rdram, cand.baseOffset, maxOff);
  if (seqEnd <= 68u) return;
  Bytes seq(rdram.begin() + static_cast<std::ptrdiff_t>(cand.baseOffset),
            rdram.begin() + static_cast<std::ptrdiff_t>(cand.baseOffset + seqEnd));
  for (std::uint32_t t = 0; t < 16u; ++t) writeBe32(seq, 4u * t, trackOff[t]);
  writeBe32(seq, 64u, cand.division);
  if (decodeConkerSequence(seq, 100000, ConkerSequenceLayout::Standard16).ok()) {
    *outSequence = std::move(seq);
  }
}

bool findDataSelectorInMini(const Container& mini, int sequenceCount, Selector* selector, std::string* why) {
  Result<Sections> sections = parseSections(mini.reserved);
  if (!sections.ok()) {
    *why = sections.error.detail;
    return false;
  }
  for (const Chunk& chunk : sections.value.state) {
    if (chunk.bytes.size() != 4 || chunk.offset < kSaveStateRdramOffset) continue;
    const std::uint32_t word = readLe32(chunk.bytes, 0);
    if ((word & 0xFFFFFF00u) == kSelectorWordHigh) continue;
    if (word > 0 && word < static_cast<std::uint32_t>(sequenceCount)) {
      selector->sequenceId = static_cast<int>(word);
      selector->stateOffset = chunk.offset;
      std::copy(chunk.bytes.begin(), chunk.bytes.end(), selector->raw.begin());
      selector->fromBaseState = false;
      selector->evidence = "save-state data dword at offset " + hexText(chunk.offset) + " = " +
                           hexText(word) + " -> sequence id " + std::to_string(selector->sequenceId);
      return true;
    }
  }
  *why = "no 4-byte RDRAM selector override found";
  return false;
}

bool readBaseDataSelector(const Payload& payload, int sequenceCount, Selector* selector, std::string* why) {
  if (payload.libraryPath.empty() || payload.libraryPath == payload.miniPath) {
    *why = "no _lib library to read a base data selector from";
    return false;
  }
  std::error_code ec;
  const std::filesystem::path dir = payload.miniPath.parent_path();
  const std::string libName = payload.libraryPath.filename().string();
  std::vector<std::uint32_t> offsets;
  int scanned = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (ec || scanned >= 64) break;
    if (!entry.is_regular_file()) continue;
    const std::string name = lowerAscii(entry.path().filename().string());
    if ((name.size() < 8 || name.compare(name.size() - 8, 8, ".miniusf") != 0) &&
        (name.size() < 4 || name.compare(name.size() - 4, 4, ".usf") != 0))
      continue;
    Result<Container> sibling = readContainer(entry.path());
    if (!sibling.ok()) continue;
    const std::string* lib = sibling.value.tags.find("_lib");
    if (lib == nullptr || *lib != libName) continue;
    ++scanned;
    Result<Sections> sections = parseSections(sibling.value.reserved);
    if (!sections.ok()) continue;
    for (const Chunk& chunk : sections.value.state) {
      if (chunk.bytes.size() != 4 || chunk.offset < kSaveStateRdramOffset) continue;
      const std::uint32_t word = readLe32(chunk.bytes, 0);
      if ((word & 0xFFFFFF00u) == kSelectorWordHigh) continue;
      if (word > 0 && word < static_cast<std::uint32_t>(sequenceCount)) offsets.push_back(chunk.offset);
    }
  }
  if (offsets.empty()) {
    *why = "no sibling songs with a 4-byte data selector override";
    return false;
  }
  std::sort(offsets.begin(), offsets.end());
  std::uint32_t bestOffset = offsets.front();
  std::size_t bestCount = 0;
  for (std::size_t i = 0; i < offsets.size();) {
    std::size_t j = i;
    while (j < offsets.size() && offsets[j] == offsets[i]) ++j;
    if (j - i > bestCount) {
      bestCount = j - i;
      bestOffset = offsets[i];
    }
    i = j;
  }
  Result<Payload> libraryPayload = loadPayload(payload.libraryPath, kUsfMaxLibDepth);
  if (!libraryPayload.ok()) {
    *why = libraryPayload.error.detail;
    return false;
  }
  const Bytes state = reconstructState(libraryPayload.value.stateChunks);
  if (static_cast<std::uint64_t>(bestOffset) + 4u > state.size()) {
    *why = "base save state is too short to hold selector offset " + hexText(bestOffset);
    return false;
  }
  const std::uint32_t word = readLe32(state, bestOffset);
  if (word >= static_cast<std::uint32_t>(sequenceCount)) {
    *why = "base data selector value " + std::to_string(word) + " exceeds " + std::to_string(sequenceCount);
    return false;
  }
  selector->sequenceId = static_cast<int>(word);
  selector->stateOffset = bestOffset;
  selector->fromBaseState = true;
  std::copy_n(state.begin() + static_cast<std::ptrdiff_t>(bestOffset), 4, selector->raw.begin());
  selector->evidence = "no override in this miniUSF; base save state data dword at offset " +
                       hexText(bestOffset) + " = " + hexText(word) + " -> sequence id " +
                       std::to_string(selector->sequenceId) + " (majority of " +
                       std::to_string(bestCount) + " sibling(s))";
  return true;
}

// Sparse-ROM GoldenEye music table locator: unlike full-ROM `locateGoldenEyeMusicTable`, accepts
// zeroed/unripped table rows and marks only the entries whose `1172` payload was actually carried by the USF.
bool findSparseGoldenEyeMusicTable(std::span<const std::uint8_t> rom, GoldenEyeMusicTable* out) {
  if (rom.size() < 0x1010u) return false;
  for (std::size_t at = 0x1000u; at + 12u <= rom.size(); at += 2u) {
    const std::uint16_t count = readBe16(rom, at);
    const std::uint16_t pad = readBe16(rom, at + 2u);
    if (count < 4u || count > 1024u || pad != 0u) continue;
    const std::uint32_t tableBytes = readBe32(rom, at + 4u);
    if (tableBytes != 4u + 8u * static_cast<std::uint32_t>(count)) continue;
    if (static_cast<std::uint64_t>(at) + tableBytes > rom.size()) continue;

    std::vector<GoldenEyeMusicEntry> entries(count);
    bool valid = true;
    int carried1172 = 0;
    std::uint64_t prevEnd = tableBytes;
    for (std::uint16_t i = 0; i < count; ++i) {
      const std::size_t rec = at + 4u + 8u * static_cast<std::size_t>(i);
      const std::uint32_t rel = readBe32(rom, rec);
      const std::uint16_t dec = readBe16(rom, rec + 4u);
      const std::uint16_t comp = readBe16(rom, rec + 6u);
      GoldenEyeMusicEntry entry;
      const std::string listed = goldenEyeMusicName(i);
      entry.name = listed.empty() ? "Music " + std::to_string(i) : listed;
      if (dec == 0u && comp == 0u) {
        entries[i] = std::move(entry);
        continue;
      }
      if (comp == 0u || dec < 68u || rel < prevEnd ||
          static_cast<std::uint64_t>(at) + rel + comp > rom.size()) {
        valid = false;
        break;
      }
      const std::uint32_t absOff = static_cast<std::uint32_t>(at + rel);
      const std::uint16_t magic = readBe16(rom, absOff);
      if (magic == kGoldenEye1172Magic) {
        entry.romOffset = absOff;
        entry.decompressedBytes = dec;
        entry.compressedBytes = comp;
        ++carried1172;
      } else if (magic != 0u) {
        valid = false;
        break;
      }
      prevEnd = static_cast<std::uint64_t>(rel) + comp;
      entries[i] = std::move(entry);
    }
    if (!valid || carried1172 < 4) continue;

    int inflatedOk = 0;
    for (const GoldenEyeMusicEntry& entry : entries) {
      if (entry.compressedBytes == 0u) continue;
      const auto chunk = rom.subspan(entry.romOffset, entry.compressedBytes);
      const Result<Bytes> dec = inflateGoldenEye1172(chunk, entry.decompressedBytes);
      if (!dec.ok() || dec.value.size() < 68u) {
        inflatedOk = -1;
        break;
      }
      const std::uint32_t div = readBe32(dec.value, 64u);
      if (div == 0u || div > 0x10000u) {
        inflatedOk = -1;
        break;
      }
      if (++inflatedOk >= 3) break;
    }
    if (inflatedOk >= 3) {
      out->tableOffset = static_cast<std::uint32_t>(at);
      out->entries = std::move(entries);
      out->note = "sparse GoldenEye music table at " + hexText(at) + " (" +
                  std::to_string(carried1172) + "/" + std::to_string(count) + " 1172 entries carried)";
      return true;
    }
  }
  return false;
}

// ---- library context ---------------------------------------------------------------------------

// A compact-MIDI sequence stored in the sparse ROM as a bare 68-byte-header blob (16 track offsets,
// division at 0x40), packed head-to-tail with its neighbours. This is the shape a libultra game's music
// data takes when the sequence table itself lived in the code segment the USF does not carry: the songs
// are all present, but nothing in the file says which id is which. Games that pack the blobs in table
// order (measured on the Super Smash Bros. set: 47 consecutive headers, 0xB2792C..0xB4E250, and the
// fanfare ids 11-25 are the short 0.5-1.6 KB blobs) then let the pinned selector id be the run index.
struct PackedCompactSequence {
  std::uint32_t offset = 0;  // offset of the 68-byte header in the sparse ROM image
  std::uint32_t size = 0;    // header + tracks + end-of-track, i.e. the next header's offset minus this one
};

// Locate the longest run of contiguous packed compact-MIDI sequences. Structural only: no byte is read
// outside the sparse-ROM image, and a run needs at least four members so one chance header cannot become
// a "bank". Returns the run in ROM order (which is the table order for the games this supports).
std::vector<PackedCompactSequence> locatePackedCompactSequences(std::span<const std::uint8_t> rom) {
  struct Candidate {
    std::uint32_t offset = 0;
    std::uint32_t lastTrack = 0x44u;
    std::uint32_t end = 0;
  };
  std::vector<Candidate> candidates;
  for (std::size_t at = 0; at + 0x48u <= rom.size(); at += 4u) {
    if (readBe32(rom, at) != 0x44u) continue;  // every track-0 offset is the 68-byte header size
    const std::uint32_t division = readBe32(rom, at + 0x40u);
    if (division == 0u || division > 0x10000u) continue;
    std::uint32_t prev = 0x44u;
    std::uint32_t last = 0x44u;
    bool ok = true;
    for (int t = 1; t < 16; ++t) {
      const std::uint32_t trackOff = readBe32(rom, at + 4u * static_cast<std::size_t>(t));
      if (trackOff == 0u) continue;
      if (trackOff <= prev || trackOff > 0x100000u) {
        ok = false;
        break;
      }
      prev = trackOff;
      last = trackOff;
    }
    if (!ok) continue;
    // One-track sequences exist (the Hammer jingle is one), so zero extra tracks is legal; what makes a
    // header real is that a track terminator is reachable from its last track start.
    const std::uint32_t end = scanCompactSeqEnd(rom, static_cast<std::uint32_t>(at), last);
    if (end <= 0x44u) continue;
    candidates.push_back(Candidate{static_cast<std::uint32_t>(at), last, end});
  }

  std::size_t bestStart = 0;
  std::size_t bestCount = 0;
  for (std::size_t i = 0; i < candidates.size();) {
    std::size_t j = i + 1;
    while (j < candidates.size()) {
      const std::uint32_t gap = candidates[j].offset - candidates[j - 1].offset;
      // Packed neighbours: the next header sits past this sequence's last track start and within a
      // plausible single-sequence span.
      if (gap <= candidates[j - 1].lastTrack || gap > 0x100000u) break;
      ++j;
    }
    if (j - i > bestCount) {
      bestCount = j - i;
      bestStart = i;
    }
    i = j;
  }
  std::vector<PackedCompactSequence> out;
  if (bestCount < 4) return out;
  out.reserve(bestCount);
  for (std::size_t k = 0; k < bestCount; ++k) {
    PackedCompactSequence entry;
    entry.offset = candidates[bestStart + k].offset;
    if (k + 1 < bestCount) {
      entry.size = candidates[bestStart + k + 1].offset - entry.offset;
    } else {
      entry.size = candidates[bestStart + k].end;
    }
    if (entry.size <= 0x44u) break;
    out.push_back(entry);
  }
  return out;
}

// ---- the bank the game loaded into RDRAM ---------------------------------------------------------

// The bare USF carries the sequences (packed blobs, above) but not the game's id table, and the sample
// data alone is silent without the instrument/sound/wave records that name it. Those records are not in
// the sparse ROM: the game read them at boot, before the rip started recording. They ARE in the save
// state's RDRAM, because the driver had them loaded when the state was captured. The Smash Bros. set is
// the measured case: one libultra ALBank at RDRAM 0x4D930, 43 instruments at 32000 Hz, whose wave tables
// point straight into the carried ROM ranges. `buildLoadedAlBank` rebuilds the SDK bank file those in-RAM
// records describe (plain file offsets, one 'B1' header) plus the VADPCM sample blob the waves index, so
// the existing plain-offset bank reader attaches real instruments instead of playing notes with no sound.
struct LoadedAlBank {
  Bytes control;
  Bytes samples;
  int instruments = 0;
  int sounds = 0;
  int waves = 0;
  int books = 0;
  int loops = 0;
  int missingSamples = 0;
  std::uint32_t bankOffset = 0;
  std::string note;
};

bool buildLoadedAlBank(std::span<const std::uint8_t> rdram, std::span<const std::uint8_t> rom,
                       LoadedAlBank* out) {
  if (rdram.size() < 0x1000u || rom.empty()) return false;

  // 1. The ALBank: s16 instCount; u8 flags; u8 pad; s32 sampleRate; -> instrument pointers. The pointer
  //    table is what separates a real bank from a coincidental count/rate pair.
  std::uint32_t bankAt = 0;
  int instrumentCount = 0;
  for (std::uint32_t off = 0; off + 16u <= rdram.size(); off += 2u) {
    const int count = readBe16(rdram, off);
    if (count < 1 || count > 128) continue;
    if (rdram[off + 3u] != 0u) continue;
    const std::uint32_t rate = readBe32(rdram, off + 4u);
    if (rate < 8000u || rate > 48000u) continue;
    int valid = 0;
    for (int i = 0; i < count; ++i) {
      const std::uint32_t va = readBe32(rdram, off + 8u + 4u * static_cast<std::uint32_t>(i));
      if (va >= 0x80000000u && va - 0x80000000u < rdram.size()) ++valid;
    }
    if (valid >= 4 && valid * 2 >= count && count > instrumentCount) {
      instrumentCount = count;
      bankAt = off;
    }
  }
  if (instrumentCount == 0) return false;

  const auto rdramOffset = [&rdram](std::uint32_t va, std::uint32_t needed) -> std::uint32_t {
    if (va < 0x80000000u) return 0xFFFFFFFFu;
    const std::uint32_t at = va - 0x80000000u;
    if (static_cast<std::uint64_t>(at) + needed > rdram.size()) return 0xFFFFFFFFu;
    return at;
  };

  Bytes control;
  Bytes samples;
  const auto grow = [&control](std::size_t bytes) -> std::uint32_t {
    const std::uint32_t at = static_cast<std::uint32_t>(control.size());
    control.resize(control.size() + bytes, 0);
    return at;
  };
  const auto w8 = [&control](std::uint32_t at, std::uint8_t value) {
    if (at < control.size()) control[at] = value;
  };
  const auto w16 = [&control](std::uint32_t at, std::uint16_t value) {
    if (at + 2u <= control.size()) {
      control[at] = static_cast<std::uint8_t>(value >> 8);
      control[at + 1u] = static_cast<std::uint8_t>(value & 0xFFu);
    }
  };
  const auto w32 = [&control](std::uint32_t at, std::uint32_t value) {
    if (at + 4u <= control.size()) {
      control[at] = static_cast<std::uint8_t>(value >> 24);
      control[at + 1u] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
      control[at + 2u] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
      control[at + 3u] = static_cast<std::uint8_t>(value & 0xFFu);
    }
  };

  std::unordered_map<std::uint32_t, std::uint32_t> envelopes;
  std::unordered_map<std::uint32_t, std::uint32_t> keyMaps;
  std::unordered_map<std::uint32_t, std::uint32_t> waves;
  std::unordered_map<std::uint32_t, std::uint32_t> books;
  std::unordered_map<std::uint32_t, std::uint32_t> loops;
  std::unordered_map<std::uint32_t, std::uint32_t> sounds;
  int missing = 0;
  int soundsWritten = 0;

  const auto appendEnvelope = [&](std::uint32_t va) -> std::uint32_t {
    const auto found = envelopes.find(va);
    if (found != envelopes.end()) return found->second;
    const std::uint32_t at = grow(16);
    const std::uint32_t src = rdramOffset(va, 16);
    if (src != 0xFFFFFFFFu)
      std::copy_n(rdram.begin() + static_cast<std::ptrdiff_t>(src), 16,
                  control.begin() + static_cast<std::ptrdiff_t>(at));
    envelopes.emplace(va, at);
    return at;
  };
  const auto appendKeyMap = [&](std::uint32_t va) -> std::uint32_t {
    const auto found = keyMaps.find(va);
    if (found != keyMaps.end()) return found->second;
    const std::uint32_t at = grow(8);
    const std::uint32_t src = rdramOffset(va, 8);
    if (src != 0xFFFFFFFFu)
      std::copy_n(rdram.begin() + static_cast<std::ptrdiff_t>(src), 8,
                  control.begin() + static_cast<std::ptrdiff_t>(at));
    keyMaps.emplace(va, at);
    return at;
  };
  const auto appendBook = [&](std::uint32_t va) -> std::uint32_t {
    const auto found = books.find(va);
    if (found != books.end()) return found->second;
    const std::uint32_t src = rdramOffset(va, 8);
    if (src == 0xFFFFFFFFu) return 0;
    const std::uint32_t order = readBe32(rdram, src);
    const std::uint32_t npredictors = readBe32(rdram, src + 4u);
    if (order < 1u || order > 8u || npredictors < 1u || npredictors > 8u) return 0;
    const std::uint32_t coefficientBytes = order * npredictors * 8u * 2u;
    const std::uint32_t at = grow(8u + coefficientBytes);
    w32(at, order);
    w32(at + 4u, npredictors);
    if (static_cast<std::uint64_t>(src) + 8u + coefficientBytes <= rdram.size()) {
      std::copy_n(rdram.begin() + static_cast<std::ptrdiff_t>(src + 8u),
                  static_cast<std::ptrdiff_t>(coefficientBytes),
                  control.begin() + static_cast<std::ptrdiff_t>(at + 8u));
    }
    books.emplace(va, at);
    return at;
  };
  const auto appendLoop = [&](std::uint32_t va) -> std::uint32_t {
    const auto found = loops.find(va);
    if (found != loops.end()) return found->second;
    const std::uint32_t src = rdramOffset(va, 44);
    if (src == 0xFFFFFFFFu) return 0;
    const std::uint32_t at = grow(44);
    std::copy_n(rdram.begin() + static_cast<std::ptrdiff_t>(src), 44,
                control.begin() + static_cast<std::ptrdiff_t>(at));
    loops.emplace(va, at);
    return at;
  };
  const auto appendWave = [&](std::uint32_t va) -> std::uint32_t {
    const auto found = waves.find(va);
    if (found != waves.end()) return found->second;
    const std::uint32_t src = rdramOffset(va, 24);
    if (src == 0xFFFFFFFFu) return 0;
    const std::uint32_t at = grow(24);
    const std::uint32_t base = readBe32(rdram, src);
    std::uint32_t length = readBe32(rdram, src + 4u);
    const std::uint8_t type = rdram[src + 8u];
    const std::uint8_t flags = rdram[src + 9u];
    const std::uint8_t useFlag = rdram[src + 10u];
    const std::uint32_t loopVa = readBe32(rdram, src + 12u);
    const std::uint32_t bookVa = readBe32(rdram, src + 16u);
    const std::uint32_t field14 = readBe32(rdram, src + 20u);
    std::uint32_t sampleOffset = 0;
    if (length > 0 && static_cast<std::uint64_t>(base) + length <= rom.size()) {
      sampleOffset = static_cast<std::uint32_t>((samples.size() + 15u) & ~std::size_t(15u));
      samples.resize(sampleOffset);
      samples.insert(samples.end(), rom.begin() + static_cast<std::ptrdiff_t>(base),
                     rom.begin() + static_cast<std::ptrdiff_t>(base + length));
    } else {
      length = 0;
      ++missing;
    }
    const std::uint32_t bookOffset = bookVa != 0 ? appendBook(bookVa) : 0;
    const std::uint32_t loopOffset = loopVa != 0 ? appendLoop(loopVa) : 0;
    w32(at, sampleOffset);
    w32(at + 4u, length);
    w8(at + 8u, type);
    w8(at + 9u, flags);
    w8(at + 10u, useFlag);
    w32(at + 12u, loopOffset);
    w32(at + 16u, bookOffset);
    w32(at + 20u, field14);
    waves.emplace(va, at);
    return at;
  };
  const auto appendSound = [&](std::uint32_t va) -> std::uint32_t {
    const auto found = sounds.find(va);
    if (found != sounds.end()) return found->second;
    const std::uint32_t src = rdramOffset(va, 16);
    if (src == 0xFFFFFFFFu) return 0;
    const std::uint32_t at = grow(16);
    const std::uint32_t envelope = appendEnvelope(readBe32(rdram, src));
    const std::uint32_t keyMap = appendKeyMap(readBe32(rdram, src + 4u));
    const std::uint32_t wave = appendWave(readBe32(rdram, src + 8u));
    if (envelope == 0 || keyMap == 0 || wave == 0) return 0;
    w32(at, envelope);
    w32(at + 4u, keyMap);
    w32(at + 8u, wave);
    w8(at + 12u, rdram[src + 12u]);
    w8(at + 13u, rdram[src + 13u]);
    w8(at + 14u, rdram[src + 14u]);
    sounds.emplace(va, at);
    return at;
  };

  const auto appendInstrument = [&](std::uint32_t va) -> std::uint32_t {
    const std::uint32_t src = rdramOffset(va, 16);
    if (src == 0xFFFFFFFFu) return 0;
    const int soundCount = readBe16(rdram, src + 14u);
    if (soundCount < 0 || soundCount > 256) return 0;
    const std::uint32_t at = grow(16u + 4u * static_cast<std::uint32_t>(soundCount));
    for (int s = 0; s < soundCount; ++s) {
      const std::uint32_t soundVa = readBe32(rdram, src + 16u + 4u * static_cast<std::uint32_t>(s));
      const std::uint32_t soundAt = soundVa != 0 ? appendSound(soundVa) : 0;
      w32(at + 16u + 4u * static_cast<std::uint32_t>(s), soundAt);
      if (soundAt != 0) ++soundsWritten;
    }
    for (int b = 0; b < 12; ++b) w8(at + static_cast<std::uint32_t>(b), rdram[src + b]);
    w16(at + 12u, readBe16(rdram, src + 12u));
    w16(at + 14u, static_cast<std::uint16_t>(soundCount));
    return at;
  };

  control.resize(8, 0);
  w16(0, 0x4231u);  // 'B1': the plain-offset reader's bank-file magic
  w16(2, 1);        // one bank
  w32(4, 8);        // its record follows the header
  const std::uint32_t bankOffset = 8;
  control.resize(bankOffset + 12u, 0);
  w16(bankOffset, static_cast<std::uint16_t>(instrumentCount));
  w8(bankOffset + 2u, rdram[bankAt + 2u]);
  w8(bankOffset + 3u, 0);
  w32(bankOffset + 4u, readBe32(rdram, bankAt + 4u));
  const std::uint32_t instTable = bankOffset + 12u;
  control.resize(instTable + 4u * static_cast<std::size_t>(instrumentCount), 0);

  // LIBULTRA'S ALBank PUTS A PERCUSSION INSTRUMENT between `sampleRate` and `inst[]`: the word at +8 is a
  // pointer, and the instrument table starts at +12. Reading the table from +8 counted that pointer as
  // instrument 0, so every program played the NEXT instrument's sample (measured on Super Smash Bros.:
  // the old read put the 25-sound drum kit at instrument 0 and an unparseable nested-bank record at
  // instrument 1; the real table starts at +12 and its last entry is a valid instrument).
  const std::uint32_t percussionVa = readBe32(rdram, bankAt + 8u);
  w32(bankOffset + 8u, percussionVa != 0 ? appendInstrument(percussionVa) : 0);
  for (int i = 0; i < instrumentCount; ++i) {
    const std::uint32_t instVa = readBe32(rdram, bankAt + 12u + 4u * static_cast<std::uint32_t>(i));
    w32(instTable + 4u * static_cast<std::uint32_t>(i), appendInstrument(instVa));
  }

  if (samples.empty() || waves.empty() || soundsWritten == 0) return false;

  out->control = std::move(control);
  out->samples = std::move(samples);
  out->instruments = instrumentCount;
  out->sounds = soundsWritten;
  out->waves = static_cast<int>(waves.size());
  out->books = static_cast<int>(books.size());
  out->loops = static_cast<int>(loops.size());
  out->missingSamples = missing;
  out->bankOffset = bankAt;
  out->note = "runtime ALBank at RDRAM " + hexText(bankAt) + " (" + std::to_string(instrumentCount) +
              " instruments, " + std::to_string(soundsWritten) + " sounds, " + std::to_string(waves.size()) +
              " wave tables, " + std::to_string(books.size()) + " books, " + std::to_string(loops.size()) +
              " loops, " + std::to_string(out->samples.size()) + " B samples" +
              (missing > 0 ? ", " + std::to_string(missing) + " sample(s) outside the carried ROM" : "") + ")";
  return true;
}

struct LibraryContext {
  std::filesystem::path path;
  Container container;
  SparseImage rom;
  Bytes stateImage;
  Bytes rdram;  // hardware order; empty when the save state cannot be used
  bool sm64Ready = false;
  AlSeqFile sm64;
  AlTable ctl;
  AlTable tbl;
  BankSets bankSets;
  bool ootReady = false;
  OotTables oot;
  bool goldenEyeReady = false;
  GoldenEyeMusicTable goldenEye;
  bool hasAlcSeq = false;
  bool alcSeqIsBt32 = false;
  std::vector<AlcSeqCandidate> alcSeqCandidates;
  // Songs that exist only as packed bare blobs in the sparse ROM (see PackedCompactSequence). Empty for
  // every family whose own table locator already names its sequences.
  std::vector<PackedCompactSequence> packedSequences;
  // The bank the driver had loaded in RDRAM when the save state was captured, rebuilt as an SDK bank file
  // plus its VADPCM sample blob (see LoadedAlBank). Empty when no ALBank was recognised.
  std::optional<LoadedAlBank> loadedBank;
  std::string detail;
};

Result<LibraryContext> loadLibraryContext(const std::filesystem::path& libraryPath, const UsfLoadOptions& options) {
  LibraryContext context;
  context.path = libraryPath;
  std::vector<Container> order;
  Result<Container> chain = readContainerChain(libraryPath, options.maxLibDepth, 0, &order);
  if (!chain.ok()) return fail<LibraryContext>(chain.error.code, chain.error.detail, chain.error.offset);
  context.container = std::move(chain.value);
  std::vector<Chunk> romChunks;
  std::vector<Chunk> stateChunks;
  for (const Container& container : order) {
    Result<Sections> sections = parseSections(container.reserved);
    if (!sections.ok())
      return fail<LibraryContext>(sections.error.code,
                                  sections.error.detail + " (" + container.path.string() + ")",
                                  sections.error.offset);
    romChunks.insert(romChunks.end(), sections.value.rom.begin(), sections.value.rom.end());
    stateChunks.insert(stateChunks.end(), sections.value.state.begin(), sections.value.state.end());
  }
  if (romChunks.empty() && stateChunks.empty()) {
    return fail<LibraryContext>(
        Code::BadSignature,
        "USF: the resolved library carries neither ROM chunks nor save-state chunks");
  }
  if (!romChunks.empty()) {
    Result<SparseImage> rom = reconstructRom(romChunks);
    if (!rom.ok()) return fail<LibraryContext>(rom.error.code, rom.error.detail, rom.error.offset);
    context.rom = std::move(rom.value);
  }
  context.stateImage = reconstructState(stateChunks);
  std::string stateWhy;
  context.rdram = stateRdram(context.stateImage, &stateWhy);

  std::string detail = libraryPath.filename().string() + ": PSF 0x21, ROM chunks " +
                       std::to_string(context.rom.chunkCount) + " = " + std::to_string(context.rom.carried) +
                       " B carried of " + hexText(context.rom.bytes.size()) + " B sparse image";
  if (!context.rdram.empty()) detail += ", save-state RDRAM " + hexText(context.rdram.size()) + " B (" +
                                       std::to_string(context.stateImage.size() / 1024) + " KiB state)";
  else
    detail += ", save-state RDRAM unavailable (" + stateWhy + ")";

  context.sm64 = findSm64SequenceTable(context.rom.bytes);
  if (context.sm64.found) {
    context.sm64Ready = true;
    detail += "; SM64 gMusicData at ROM " + hexText(context.sm64.base) + " (" +
              std::to_string(context.sm64.count) + " entries, " +
              std::to_string(context.sm64.carriedStarts) + " carried first commands)";
    context.ctl = findSm64Ctl(context.rom.bytes);
    context.tbl = findSm64Tbl(context.rom.bytes, context.ctl.found ? context.ctl.count : 0);
    if (context.ctl.found) detail += ", .ctl at " + hexText(context.ctl.base) + " (" +
                                     std::to_string(context.ctl.count) + " entries)";
    if (context.tbl.found) detail += ", .tbl at " + hexText(context.tbl.base) + " (" +
                                     std::to_string(context.tbl.count) + " entries)";
    if (context.ctl.found) {
      context.bankSets = findSm64BankSets(context.rom.bytes, context.sm64, context.ctl.count);
      if (context.bankSets.found)
        detail += ", gBankSetsData at " + hexText(context.bankSets.offset) + " (" +
                  std::to_string(context.bankSets.size) + " B, " +
                  std::to_string(context.bankSets.assignments) + " assignments)";
    }
  }
  if (!context.rdram.empty()) {
    context.oot = findOotTables(context.rdram, context.rom.bytes);
    context.ootReady = context.oot.found;
    if (context.ootReady) {
      detail += "; OoT AudioTables at RDRAM " + hexText(context.oot.soundfont.offset) + "/" +
                hexText(context.oot.sequences.offset) + "/" + hexText(context.oot.samplebank.offset) +
                " (" + std::to_string(context.oot.soundfont.count) + "/" +
                std::to_string(context.oot.sequences.count) + "/" +
                std::to_string(context.oot.samplebank.count) + " entries), sequence starts carried " +
                std::to_string(context.oot.sequenceCarriedStarts);
      if (!context.oot.fontList.empty())
        detail += ", gSequenceFontTable " + std::to_string(context.oot.fontList.size()) + " B";
    } else {
      detail += "; OoT AudioTables not located (" + context.oot.why + ")";
    }
  }
  if (!context.sm64Ready && !context.ootReady && !context.rom.bytes.empty()) {
    const Result<GoldenEyeMusicTable> geTable = locateGoldenEyeMusicTable(context.rom.bytes);
    if (geTable.ok()) {
      context.goldenEyeReady = true;
      context.goldenEye = std::move(geTable.value);
      detail += "; GoldenEye music table at ROM " + hexText(context.goldenEye.tableOffset) + " (" +
                std::to_string(context.goldenEye.entries.size()) + " entries)";
    } else if (findSparseGoldenEyeMusicTable(context.rom.bytes, &context.goldenEye)) {
      context.goldenEyeReady = true;
      detail += "; " + context.goldenEye.note;
    }
  }
  if (!context.sm64Ready && !context.ootReady && !context.rdram.empty()) {
    context.alcSeqCandidates = findAlcSeqCandidates(context.rdram, {}, {}, true);
    if (!context.alcSeqCandidates.empty()) {
      context.hasAlcSeq = true;
      for (const AlcSeqCandidate& c : context.alcSeqCandidates) {
        if (c.isBanjoTooie32) context.alcSeqIsBt32 = true;
      }
      detail += "; compact-MIDI ALCSeq in RDRAM (" + std::to_string(context.alcSeqCandidates.size()) +
                " candidate(s), first struct " + hexText(context.alcSeqCandidates.front().structOffset) +
                ", division " + std::to_string(context.alcSeqCandidates.front().division) + ")";
    }
  }
  // THE PACKED-BLOB FALLBACK. Only when no family locator claimed the library: a bare run of compact-MIDI
  // sequences in the ROM means the songs survived the rip while the game's id table did not. The run's
  // position is the only id ordering the file offers, so it is used, and the report says so.
  if (!context.sm64Ready && !context.ootReady && !context.goldenEyeReady && !context.rom.bytes.empty()) {
    context.packedSequences = locatePackedCompactSequences(context.rom.bytes);
    if (!context.packedSequences.empty()) {
      detail += "; packed compact-MIDI sequences at ROM " + hexText(context.packedSequences.front().offset) +
                " (" + std::to_string(context.packedSequences.size()) + " blobs, run order used as the id order)";
      // The sample tables are not in the sparse ROM, but the driver's loaded ALBank is in the save state.
      LoadedAlBank bank;
      if (buildLoadedAlBank(context.rdram, context.rom.bytes, &bank)) {
        detail += "; " + bank.note;
        context.loadedBank = std::move(bank);
      } else {
        detail += "; no runtime ALBank found in the save state (the songs keep their notes, bank-less)";
      }
    }
  }
  context.detail = std::move(detail);
  return ok(std::move(context));
}

// ---- 6. per-song planning, descriptors, set image ----------------------------------------------

MmlAbiId resolveAbi(const Container& mini, const LibraryContext& library, MmlAbiId claim, std::string* why) {
  std::string sink;
  const std::string* game = mini.tags.find("game");
  const std::string gameText = game != nullptr ? lowerAscii(*game) : std::string();
  const bool tagSm64 = gameText.find("mario") != std::string::npos;
  const bool tagMm = gameText.find("majora") != std::string::npos;
  const bool tagOot = gameText.find("zelda") != std::string::npos || gameText.find("ocarina") != std::string::npos;
  const bool tagDk64 = gameText.find("donkey kong") != std::string::npos || gameText == "dk64";
  const bool tagGoldenEye = gameText.find("goldeneye") != std::string::npos || gameText.find("golden eye") != std::string::npos;
  const bool tagBanjoTooie = gameText.find("banjo-tooie") != std::string::npos || gameText.find("banjo tooie") != std::string::npos;
  const bool tagBanjoKazooie = gameText.find("banjo-kazooie") != std::string::npos || gameText.find("banjo kazooie") != std::string::npos;
  const bool tagConker = gameText.find("conker") != std::string::npos;

  std::string* const message = why != nullptr ? why : &sink;
  const auto pick = [&](MmlAbiId abi) {
    if (abi == MmlAbiId::Sm64 && !library.sm64Ready) {
      *message = "the request names the sm64 ABI, but no gMusicData ALSeqFile was located in the USF ROM";
      return MmlAbiId::Unknown;
    }
    if ((abi == MmlAbiId::Oot || abi == MmlAbiId::Mm) && !library.ootReady) {
      *message = "the request names the " + std::string(abi == MmlAbiId::Oot ? "oot" : "mm") +
                 " ABI, but no Zelda64 AudioTables were located in the save-state RDRAM";
      return MmlAbiId::Unknown;
    }
    return abi;
  };
  if (claim != MmlAbiId::Unknown) return pick(claim);
  if (tagSm64 && library.sm64Ready) return MmlAbiId::Sm64;
  if (tagMm && library.ootReady) return MmlAbiId::Mm;
  if (tagOot && library.ootReady) return MmlAbiId::Oot;
  if (library.sm64Ready && !library.ootReady) return MmlAbiId::Sm64;
  if (library.ootReady && !library.sm64Ready) return MmlAbiId::Oot;
  if (library.sm64Ready && library.ootReady) {
    *message = "the library carries both an SM64 gMusicData table and Zelda64 AudioTables and the USF tags do not "
               "name the game; refusing to guess the ABI";
    return MmlAbiId::Unknown;
  }
  if (!library.rdram.empty() || library.goldenEyeReady || !library.rom.ranges.empty()) {
    if (tagDk64) return MmlAbiId::Dk64;
    if (tagGoldenEye || library.goldenEyeReady) return MmlAbiId::GoldenEye;
    if (tagBanjoTooie || library.alcSeqIsBt32) return MmlAbiId::BanjoTooie;
    if (tagBanjoKazooie) return MmlAbiId::BanjoKazooie;
    if (tagConker || library.hasAlcSeq) return MmlAbiId::Conker;
    if (!library.rdram.empty()) return MmlAbiId::Conker;
  }
  *message = "no recognised N64 sequence table, live ALCSeq in RDRAM, or sparse ROM audio payload could be located";
  return MmlAbiId::Unknown;
}

struct SongPlan {
  MmlAbiId abi = MmlAbiId::Unknown;
  int sequenceId = -1;
  int tableIndex = -1;   // ordinal among the set's Sequence blobs (SM64/import order == its table index)
  int sourceIndex = -1;  // the game table entry the ordinal comes from (Zelda64 aliases already followed)
  Bytes sequenceBytes;
  Bytes sequenceFingerprint;
  std::uint32_t channelMask = 0xFFFFFFFFu;
  bool sequenceFromRdram = false;
  bool sequencePresent = false;
  bool decoded = false;
  int decodeCommands = 0;
  int decodeNotes = 0;
  std::uint32_t sequenceOffset = 0;
  std::uint32_t sparseGapBytes = 0;
  int sparseGapCount = 0;
  Selector selector;
  std::string note;
  Code failureCode = Code::NoSequence;
  std::string failureDetail;
};

struct SongSelection {
  MmlAbiId abi = MmlAbiId::Unknown;
  Selector selector;
  int sequenceId = -1;   // the id the save-state selector names (-1 if RDRAM-only song)
  int tableIndex = -1;   // ordinal among the set's Sequence blobs (-1 if RDRAM-only)
  int sourceIndex = -1;  // the game table entry (Zelda64 pointer aliases already followed)
  std::uint32_t sequenceOffset = 0;
  std::uint32_t expectedSize = 0;
  Bytes rdramSequence;
  Bytes sequenceFingerprint;
  std::uint32_t channelMask = 0xFFFFFFFFu;
  std::uint32_t alcSeqStructOffset = 0;
  bool fromGoldenEyeTable = false;
};

Result<SongSelection> resolveCompactOrGenericSelection(const Payload& payload, const LibraryContext& library,
                                                     MmlAbiId abi, Bytes* workRdram) {
  SongSelection selection;
  selection.abi = abi;
  Result<Sections> miniSections = parseSections(payload.mini.reserved);
  const std::vector<Chunk> emptyChunks;
  const std::span<const Chunk> miniState = miniSections.ok()
                                               ? std::span<const Chunk>(miniSections.value.state)
                                               : std::span<const Chunk>(emptyChunks);

  // 1. Live RDRAM ALCSeq inspection (captures sequence + fingerprint + Banjo-Tooie chanMask when present).
  if (!library.rdram.empty()) {
    Bytes localRdram;
    Bytes* rdramPtr = workRdram;
    if (rdramPtr == nullptr) {
      localRdram = library.rdram;
      rdramPtr = &localRdram;
    }
    RdramUndoGuard undoGuard;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> touched;
    patchMiniStateToRdram(rdramPtr, miniState, &touched, workRdram != nullptr ? &undoGuard : nullptr);
    const bool allowFull = (rdramPtr == &localRdram) && library.alcSeqCandidates.empty();
    const std::vector<AlcSeqCandidate> cands =
        findAlcSeqCandidates(*rdramPtr, library.alcSeqCandidates, touched, allowFull);
    if (!cands.empty()) {
      const AlcSeqCandidate& best = cands.front();
      selection.alcSeqStructOffset = best.structOffset;
      selection.channelMask = best.channelMask;
      const bool wantSeq = (abi != MmlAbiId::BanjoTooie && !best.isBanjoTooie32) || best.touchedBytes > 0 ||
                           miniState.empty() || abi == MmlAbiId::Conker || abi == MmlAbiId::Dk64;
      extractAlcSeqFromRdram(*rdramPtr, best, wantSeq, &selection.rdramSequence, &selection.sequenceFingerprint);
      selection.selector.evidence = "live RDRAM ALCSeq at " + hexText(best.structOffset) + " (data " +
                                    hexText(best.baseOffset) + ", div " + std::to_string(best.division) +
                                    (selection.rdramSequence.empty()
                                         ? ")"
                                         : ", " + std::to_string(selection.rdramSequence.size()) + " B)");
    }
  }

  // 2. Selector recovery when the family / container carries a known selector or ROM music table.
  std::string why;
  if (abi == MmlAbiId::GoldenEye && library.goldenEyeReady) {
    const int geCount = static_cast<int>(library.goldenEye.entries.size());
    if (findDataSelectorInMini(payload.mini, geCount, &selection.selector, &why) ||
        readBaseDataSelector(payload, geCount, &selection.selector, &why)) {
      selection.sequenceId = selection.selector.sequenceId;
      selection.sourceIndex = selection.sequenceId;
      selection.tableIndex = selection.sequenceId;
      const GoldenEyeMusicEntry& entry =
          library.goldenEye.entries[static_cast<std::size_t>(selection.sourceIndex)];
      selection.sequenceOffset = entry.romOffset;
      selection.expectedSize = entry.decompressedBytes;
      selection.fromGoldenEyeTable = true;
      return ok(std::move(selection));
    }
  }

  if (abi == MmlAbiId::Dk64) {
    std::uint32_t songWord = 0xFFFFFFFFu;
    if (readStateLe32WithOverlay(library.stateImage, miniState, kDk64SelectorStateOffset, &songWord) &&
        songWord >= 1u && songWord < static_cast<std::uint32_t>(kDk64MusicSlots)) {
      selection.sequenceId = static_cast<int>(songWord);
      selection.sourceIndex = selection.sequenceId;
      // buildDk64Set skips empty slot 0 (Silence).
      selection.tableIndex = selection.sequenceId - 1;
      selection.selector.sequenceId = selection.sequenceId;
      selection.selector.stateOffset = kDk64SelectorStateOffset;
      selection.selector.evidence = "DK64 state dword ST[0x70] = " + std::to_string(selection.sequenceId) +
                                    " -> blob ordinal " + std::to_string(selection.tableIndex);
      return ok(std::move(selection));
    }
  }

  // Banjo-Kazooie / MIPS addiu selector (or any data selector in a selector-only USF set).
  Selector addiu = findSelectorInMini(payload.mini, kMaxCompactSequenceId, &why);
  if (addiu.sequenceId < 0) readBaseStateSelector(payload, kMaxCompactSequenceId, &addiu, &why);
  if (addiu.sequenceId >= 0) {
    selection.selector = std::move(addiu);
    selection.sequenceId = selection.selector.sequenceId;
    selection.sourceIndex = selection.sequenceId;
    selection.tableIndex = selection.sequenceId;
    // A library whose only sequence data is the packed ROM run (see PackedCompactSequence): the pinned
    // id indexes that run directly, which is more trustworthy than the save state's resident copy (that
    // copy can hold the previous song, not the one this miniUSF selects).
    if (!library.packedSequences.empty() && selection.sequenceId >= 0 &&
        static_cast<std::size_t>(selection.sequenceId) < library.packedSequences.size()) {
      const PackedCompactSequence& packed =
          library.packedSequences[static_cast<std::size_t>(selection.sequenceId)];
      selection.sequenceOffset = packed.offset;
      selection.expectedSize = packed.size;
      selection.selector.evidence += " -> packed sequence " + std::to_string(selection.sequenceId) + " of " +
                                      std::to_string(library.packedSequences.size()) + " at ROM " +
                                      hexText(packed.offset) + " (" + std::to_string(packed.size) + " B)";
    }
    return ok(std::move(selection));
  }

  if (abi == MmlAbiId::GoldenEye) {
    if (findDataSelectorInMini(payload.mini, kMaxCompactSequenceId, &selection.selector, &why) ||
        readBaseDataSelector(payload, kMaxCompactSequenceId, &selection.selector, &why)) {
      selection.sequenceId = selection.selector.sequenceId;
      selection.sourceIndex = selection.sequenceId;
      selection.tableIndex = selection.sequenceId;
      return ok(std::move(selection));
    }
  }

  if (!selection.rdramSequence.empty() || !selection.sequenceFingerprint.empty()) {
    return ok(std::move(selection));
  }

  return fail<SongSelection>(Code::NoSequence,
                             "USF: " + payload.miniPath.string() +
                                 ": no ROM sequence table, selector override, or live RDRAM ALCSeq found");
}

Result<SongSelection> resolveSongSelectionImpl(const Payload& payload, const LibraryContext& library,
                                               const UsfLoadOptions& options, Bytes* workRdram) {
  SongSelection selection;
  std::string why;
  selection.abi = resolveAbi(payload.mini, library, options.abi, &why);
  if (selection.abi == MmlAbiId::Unknown)
    return fail<SongSelection>(options.abi != MmlAbiId::Unknown ? Code::UnsupportedValue : Code::BadSignature,
                               "USF: " + payload.miniPath.string() + ": " + why);

  if (isCompactMidiAbi(selection.abi)) {
    return resolveCompactOrGenericSelection(payload, library, selection.abi, workRdram);
  }

  const int sequenceCount =
      selection.abi == MmlAbiId::Sm64 ? library.sm64.count : library.oot.sequences.count;
  if (sequenceCount <= 0)
    return fail<SongSelection>(Code::CorruptHeader, "USF: the located sequence table is empty");

  if (selection.abi == MmlAbiId::Mm) {
    // MM's selector is a save-state DWORD (see kMmSelectorStateOffset), never the OoT 4-byte addiu override:
    // a mini that does not carry it (measured: the alternate Staff Roll) legitimately selects the base state's
    // sequence. Any unusable state is a NAMED refusal, never a guess.
    if (!findMmSelector(payload, sequenceCount, &selection.selector, &why))
      return fail<SongSelection>(Code::UnsupportedValue,
                                 "USF: " + payload.miniPath.string() + ": no sequence selector: " + why);
  } else {
    selection.selector = findSelectorInMini(payload.mini, sequenceCount, &why);
    if (selection.selector.sequenceId < 0) {
      Selector base;
      if (!readBaseStateSelector(payload, sequenceCount, &base, &why))
        return fail<SongSelection>(Code::UnsupportedValue,
                                   "USF: " + payload.miniPath.string() + ": no sequence selector: " + why);
      selection.selector = std::move(base);
    }
  }
  selection.sequenceId = selection.selector.sequenceId;
  if (selection.sequenceId < 0 || selection.sequenceId >= sequenceCount)
    return fail<SongSelection>(Code::UnsupportedValue,
                               "USF: sequence id " + std::to_string(selection.sequenceId) +
                                   " is outside the table's " + std::to_string(sequenceCount) + " entries");

  if (selection.abi == MmlAbiId::Sm64) {
    if (selection.sequenceId == 0)
      return fail<SongSelection>(Code::NoSequence,
                                 "USF: SM64 sequence 0 is the SFX sound-player program, not a song "
                                 "(docs/165 §8.4)");
    selection.sourceIndex = selection.sequenceId;
    selection.tableIndex = selection.sequenceId;  // locateSm64Set adds every gMusicData entry in order
    const AlEntry& entry = library.sm64.entries[static_cast<std::size_t>(selection.sourceIndex)];
    selection.sequenceOffset = library.sm64.base + entry.offset;
    selection.expectedSize = entry.size;
    return ok(std::move(selection));
  }

  int index = selection.sequenceId;
  for (int hop = 0; hop < 8; ++hop) {
    if (index < 0 || index >= library.oot.sequences.count)
      return fail<SongSelection>(Code::CorruptHeader,
                                 "USF: sequence pointer chain from id " +
                                     std::to_string(selection.sequenceId) + " leaves the table");
    const AudioEntry& entry = library.oot.sequences.entries[static_cast<std::size_t>(index)];
    if (entry.size != 0) break;
    index = static_cast<int>(entry.romAddr);
  }
  selection.sourceIndex = index;
  // locateOotSet adds one Sequence blob per REAL entry in table order, skipping zero-size pointer entries, so
  // the set's blob index is the ordinal among real entries - not the raw table index (the retail table has its
  // pointer at 87, which shifts every id after it down by one).
  selection.tableIndex = 0;
  for (int i = 0; i < index; ++i)
    if (library.oot.sequences.entries[static_cast<std::size_t>(i)].size != 0) ++selection.tableIndex;
  const AudioEntry& entry = library.oot.sequences.entries[static_cast<std::size_t>(index)];
  if (entry.size == 0)
    return fail<SongSelection>(Code::NoSequence,
                               "USF: sequence id " + std::to_string(selection.sequenceId) +
                                   " resolves to a table pointer with no real entry");
  if (selection.abi == MmlAbiId::Mm && entry.size <= kMmControlStubBytes) {
    // Measured MM delta: three 16-byte table rows are control stubs (New Wave Bossa Nova saxophone/vocal
    // variants, NA_BGM_SEQ_122) that `runseq` the real song; the local sparse ROM does not carry them, and
    // importing one would be an empty song. Refuse BY NAME — never guess a different id.
    return fail<SongSelection>(
        Code::NoSequence,
        "USF: sequence id " + std::to_string(selection.sequenceId) + " (table entry " +
            std::to_string(index) + ") is a " + std::to_string(entry.size) +
            "-byte MM control stub (a sequence variant switch that runseq's its real song), not a song; the "
            "sparse ROM does not carry it, so it is refused rather than imported empty");
  }
  selection.sequenceOffset = sequenceRomOffset(library.oot.sequences, entry);
  selection.expectedSize = entry.size;
  return ok(std::move(selection));
}

Result<SongSelection> resolveSongSelection(const Payload& payload, const LibraryContext& library,
                                           const UsfLoadOptions& options) {
  return resolveSongSelectionImpl(payload, library, options, nullptr);
}

Result<SongPlan> planSongImpl(const Payload& payload, const LibraryContext& library, const UsfLoadOptions& options,
                              std::span<const Chunk> miniRomChunks, Bytes* workRdram) {
  const Result<SongSelection> resolved = resolveSongSelectionImpl(payload, library, options, workRdram);
  if (!resolved.ok()) return fail<SongPlan>(resolved.error.code, resolved.error.detail);
  SongPlan plan;
  plan.abi = resolved.value.abi;
  plan.selector = resolved.value.selector;
  plan.sequenceId = resolved.value.sequenceId;
  plan.tableIndex = resolved.value.tableIndex;
  plan.sourceIndex = resolved.value.sourceIndex;
  plan.sequenceOffset = resolved.value.sequenceOffset;
  plan.sequenceFingerprint = resolved.value.sequenceFingerprint;
  plan.channelMask = resolved.value.channelMask;
  const std::uint32_t expectedSize = resolved.value.expectedSize;

  // Apply the miniUSF's own ROM overrides (some members of a set carry a per-song ROM delta) on top of the
  // library image for this song only. The copy is avoided for the common case (no per-song ROM chunks).
  SparseImage effective = library.rom;
  if (!miniRomChunks.empty()) {
    Bytes rom = library.rom.bytes;
    for (const Chunk& chunk : miniRomChunks) {
      const std::uint64_t end = static_cast<std::uint64_t>(chunk.offset) + chunk.bytes.size();
      if (end > rom.size()) rom.resize(static_cast<std::size_t>(end), 0);
      const Bytes swapped = swapDwords(chunk.bytes);
      std::copy(swapped.begin(), swapped.end(), rom.begin() + chunk.offset);
    }
    effective.bytes = std::move(rom);
  }

  if (isCompactMidiAbi(plan.abi)) {
    if (resolved.value.fromGoldenEyeTable && plan.sourceIndex >= 0 &&
        static_cast<std::size_t>(plan.sourceIndex) < library.goldenEye.entries.size()) {
      const GoldenEyeMusicEntry& entry =
          library.goldenEye.entries[static_cast<std::size_t>(plan.sourceIndex)];
      if (entry.compressedBytes == 0) {
        return fail<SongPlan>(Code::NoSequence,
                              "USF: GoldenEye music entry " + std::to_string(plan.sourceIndex) +
                                  " has empty compressed size");
      }
      if (static_cast<std::uint64_t>(entry.romOffset) + entry.compressedBytes <= effective.bytes.size()) {
        const auto chunk = std::span<const std::uint8_t>(effective.bytes)
                               .subspan(entry.romOffset, entry.compressedBytes);
        const Result<Bytes> inflated = inflateGoldenEye1172(chunk, entry.decompressedBytes);
        if (inflated.ok()) {
          plan.sequenceBytes = std::move(inflated.value);
          plan.sequencePresent = !plan.sequenceBytes.empty();
          plan.note = "GoldenEye sequence id " + std::to_string(plan.sequenceId) + " (1172 at ROM " +
                      hexText(entry.romOffset) + ", " + std::to_string(plan.sequenceBytes.size()) + " B)";
          return ok(std::move(plan));
        }
      }
    }
    if (!resolved.value.rdramSequence.empty()) {
      plan.sequenceBytes = resolved.value.rdramSequence;
      plan.sequenceFromRdram = true;
      plan.sequencePresent = true;
      if (options.validateByDecode) {
        const auto layout = plan.abi == MmlAbiId::BanjoTooie ? ConkerSequenceLayout::BanjoTooie32
                                                             : ConkerSequenceLayout::Standard16;
        const auto decoded = decodeConkerSequence(plan.sequenceBytes, 100000, layout);
        if (decoded.ok()) {
          plan.decoded = true;
          plan.decodeNotes = decoded->notes;
          plan.decodeCommands = decoded->activeTracks;
        }
      }
      plan.note = "live RDRAM ALCSeq at " + hexText(resolved.value.alcSeqStructOffset) + ", " +
                  std::to_string(plan.sequenceBytes.size()) + " B" +
                  (plan.decoded ? ", decoded " + std::to_string(plan.decodeNotes) + " note(s)" : "");
      return ok(std::move(plan));
    }
    if (expectedSize != 0u &&
        static_cast<std::uint64_t>(plan.sequenceOffset) + expectedSize <= effective.bytes.size()) {
      plan.sequenceBytes.assign(effective.bytes.begin() + static_cast<std::ptrdiff_t>(plan.sequenceOffset),
                                effective.bytes.begin() +
                                    static_cast<std::ptrdiff_t>(plan.sequenceOffset + expectedSize));
      plan.sequencePresent = true;
      if (options.validateByDecode) {
        const auto decoded =
            decodeConkerSequence(plan.sequenceBytes, 100000, ConkerSequenceLayout::Standard16);
        if (!decoded.ok()) {
          return fail<SongPlan>(decoded.error.code,
                                "USF: packed compact-MIDI sequence id " + std::to_string(plan.sequenceId) +
                                    " at ROM " + hexText(plan.sequenceOffset) + ": " + decoded.error.detail,
                                decoded.error.offset);
        }
        plan.decoded = true;
        plan.decodeNotes = decoded.value.notes;
        plan.decodeCommands = decoded.value.activeTracks;
      }
      plan.note = "packed compact-MIDI sequence id " + std::to_string(plan.sequenceId) + " at ROM " +
                  hexText(plan.sequenceOffset) + ", " + std::to_string(plan.sequenceBytes.size()) + " B" +
                  (plan.decoded ? ", decoded " + std::to_string(plan.decodeCommands) + " command(s)/" +
                                      std::to_string(plan.decodeNotes) + " note(s)"
                                : "");
      return ok(std::move(plan));
    }
    return fail<SongPlan>(
        Code::NoSequence,
        "USF: compact-MIDI rip names sequence id " + std::to_string(plan.sequenceId) +
            " (blob ordinal " + std::to_string(plan.tableIndex) +
            "), without a standalone extractable sequence in sparse ROM/RDRAM");
  }

  if (static_cast<std::uint64_t>(plan.sequenceOffset) + expectedSize <= effective.bytes.size())
    plan.sequenceBytes.assign(effective.bytes.begin() + plan.sequenceOffset,
                              effective.bytes.begin() + plan.sequenceOffset + expectedSize);

  if (plan.sequenceBytes.size() != expectedSize || plan.sequenceBytes.empty()) {
    plan.failureCode = Code::NoSequence;
    plan.failureDetail = "USF: sequence " + std::to_string(plan.sequenceId) + " bytes leave the ROM image (offset " +
                         hexText(plan.sequenceOffset) + ", " + std::to_string(expectedSize) + " B expected)";
    plan.note = plan.failureDetail;
    return fail<SongPlan>(plan.failureCode, plan.failureDetail);
  }
  plan.sparseGapBytes = gapBytesIn(effective, plan.sequenceOffset,
                                   plan.sequenceOffset + expectedSize, &plan.sparseGapCount);
  if (plan.sequenceBytes[0] != kOotSequenceFirstCommand) {
    plan.failureCode = Code::NoSequence;
    plan.failureDetail = "USF: sequence " + std::to_string(plan.sequenceId) + " (" + std::to_string(expectedSize) +
                         " B at ROM " + hexText(plan.sequenceOffset) +
                         ") is not carried by this USF's sparse ROM: its first byte is " +
                         hexByte(plan.sequenceBytes[0]) + ", not the mutebhv command " +
                         hexByte(kOotSequenceFirstCommand);
    plan.note = plan.failureDetail;
    return fail<SongPlan>(plan.failureCode, plan.failureDetail);
  }

  if (options.validateByDecode) {
    MmlDecodeOptions decodeOptions;
    decodeOptions.length = static_cast<std::uint32_t>(plan.sequenceBytes.size());
    MmlDecodeStats stats;
    const Result<MmlSequence> decoded =
        decodeMmlSequence(plan.sequenceBytes, plan.abi, decodeOptions, &stats);
    if (!decoded.ok()) {
      plan.failureCode = decoded.error.code;
      plan.failureDetail = "USF: sequence " + std::to_string(plan.sequenceId) +
                           " bytes were carried but do not decode with the " +
                           std::string(abiLabel(plan.abi)) +
                           " ABI: " + decoded.error.detail;
      plan.note = plan.failureDetail;
      return fail<SongPlan>(plan.failureCode, plan.failureDetail);
    }
    plan.decoded = true;
    plan.decodeCommands = stats.commands;
    plan.decodeNotes = stats.notes;
  }
  plan.sequencePresent = true;
  plan.note = "sequence id " + std::to_string(plan.sequenceId) + " (set blob index " +
              std::to_string(plan.tableIndex) + ", table entry " + std::to_string(plan.sourceIndex) + "), " +
              std::to_string(plan.sequenceBytes.size()) +
              " B at ROM " + hexText(plan.sequenceOffset) + ", first byte 0xD3" +
              (plan.decoded ? ", decoded " + std::to_string(plan.decodeCommands) + " command(s)/" +
                                  std::to_string(plan.decodeNotes) + " note(s)"
                            : ", not decode-validated") +
              (plan.sparseGapBytes ? ", " + std::to_string(plan.sparseGapBytes) + " uncovered byte(s) were zero" : "");
  return ok(std::move(plan));
}

Result<Bytes> buildSm64Descriptor(const LibraryContext& library, std::string* why) {
  if (!library.ctl.found || !library.tbl.found || !library.bankSets.found) {
    *why = ".ctl/.tbl/gBankSetsData incomplete";
    return fail<Bytes>(Code::CorruptHeader, "USF: " + *why);
  }
  std::vector<N64DescriptorTable> tables;
  const auto append = [&tables](N64DescriptorKind kind, const AlTable& source) {
    N64DescriptorTable table;
    table.kind = kind;
    table.entries.reserve(source.entries.size());
    for (const AlEntry& entry : source.entries) {
      N64DescriptorEntry record;
      record.romAddr = entry.offset;
      record.size = entry.size;
      table.entries.push_back(record);
    }
    tables.push_back(std::move(table));
  };
  append(N64DescriptorKind::Sm64CtlTable, library.ctl);
  append(N64DescriptorKind::Sm64TblTable, library.tbl);
  {
    N64DescriptorTable table;
    table.kind = N64DescriptorKind::Sm64SequenceTable;
    table.entries.reserve(library.sm64.entries.size());
    for (const AlEntry& entry : library.sm64.entries) {
      N64DescriptorEntry record;
      record.romAddr = entry.offset;
      record.size = entry.size;
      table.entries.push_back(record);
    }
    tables.push_back(std::move(table));
  }
  {
    N64DescriptorTable table;
    table.kind = N64DescriptorKind::Sm64BankSets;
    table.aux = library.bankSets.aux;
    tables.push_back(std::move(table));
  }
  return serializeAudioTables(tables, MmlAbiId::Sm64);
}

Result<Bytes> buildOotDescriptor(const LibraryContext& library, MmlAbiId abi, std::string* why) {
  if (!library.oot.found || library.oot.fontList.empty()) {
    *why = "Zelda64 AudioTables or gSequenceFontTable incomplete";
    return fail<Bytes>(Code::CorruptHeader, "USF: " + *why);
  }
  std::vector<N64DescriptorTable> tables;
  const auto append = [&tables](N64DescriptorKind kind, const AudioTable& source) {
    N64DescriptorTable table;
    table.kind = kind;
    table.entries.reserve(source.entries.size());
    for (const AudioEntry& entry : source.entries) {
      N64DescriptorEntry record;
      // The descriptor's entries are offsets inside the blob that owns them (docs/167 §167.2.8); the
      // measured v1.0 save states store absolute segment VROM values, so normalise to the relative form the
      // Rev A tables and the locator use. A pointer entry's romAddr is an entry index, never a byte address.
      record.romAddr = entry.size == 0 ? entry.romAddr
                                       : (entry.romAddr >= source.base ? entry.romAddr - source.base
                                                                       : entry.romAddr);
      record.size = entry.size;
      record.medium = entry.medium;
      record.cachePolicy = entry.cache;
      record.shortData1 = entry.sd1;
      record.shortData2 = entry.sd2;
      record.shortData3 = entry.sd3;
      table.entries.push_back(record);
    }
    tables.push_back(std::move(table));
  };
  append(N64DescriptorKind::SoundfontTable, library.oot.soundfont);
  append(N64DescriptorKind::SequenceTable, library.oot.sequences);
  append(N64DescriptorKind::SampleBankTable, library.oot.samplebank);
  {
    N64DescriptorTable table;
    table.kind = N64DescriptorKind::SequenceFontList;
    table.aux = library.oot.fontList;
    tables.push_back(std::move(table));
  }
  return serializeAudioTables(tables, abi);
}

std::string songSourceName(const Container& mini, const std::filesystem::path& path) {
  const std::string* game = mini.tags.find("game");
  const std::string* title = mini.tags.find("title");
  if (game != nullptr && !game->empty()) {
    if (title != nullptr && !title->empty()) return *game + " — USF: " + *title;
    return *game + " — USF: " + path.filename().string();
  }
  return "USF: " + path.filename().string();
}

// Compose the extraction report (deterministic English, no timestamps).
std::string songDetail(const Payload& payload, const LibraryContext& library, const SongPlan& plan,
                       const std::string& descriptorNote) {
  std::string text;
  text += "USF input: " + payload.miniPath.string() + "\n";
  text += "library: " + library.path.string() + "\n";
  text += "container: PSF version 0x21 (USF); tags: ";
  int tagCount = 0;
  for (const Tag& tag : payload.mini.tags.items) {
    if (tag.key == "_lib") continue;
    if (tagCount++ > 0) text += ", ";
    text += tag.key + "=" + tag.value;
  }
  text += "\n";
  text += "library facts: " + library.detail + "\n";
  text += "abi: " + std::string(abiLabel(plan.abi)) + " (structural)\n";
  text += "selector: " + plan.selector.evidence + "\n";
  text += "sequence: " + plan.note + "\n";
  text += "audio tables: " + descriptorNote + "\n";
  if (isCompactMidiAbi(plan.abi) && library.loadedBank.has_value()) {
    text += "bank: " + library.loadedBank->note + "\n";
  } else {
    text += "not recovered (no fake data emitted): ";
    if (plan.abi == MmlAbiId::Sm64) {
      const std::uint32_t ctlBytes = library.ctl.found ? library.ctl.lastEnd : 0;
      const std::uint32_t tblBytes = library.tbl.found ? library.tbl.lastEnd : 0;
      text += ".ctl/.tbl payload spans are only partly carried by the USF ROM (sparse ranges), so no "
              "Soundfont/SampleBank blob is attached; the importer will report the bank path degraded by name"
              " (ctl span " + std::to_string(ctlBytes) + " B, tbl span " + std::to_string(tblBytes) + " B)";
    } else if (isCompactMidiAbi(plan.abi)) {
      text += "compact-MIDI B1/flat bank payloads are not packaged inside the standalone USF container";
    } else {
      text += "Audiobank/Audiotable payloads are only partly carried by the USF ROM, so no "
              "Soundfont/SampleBank blob is attached (Audiobank " +
              std::to_string(library.oot.soundfont.realSizeSum) + " B, Audiotable " +
              std::to_string(library.oot.samplebank.realSizeSum) + " B intended by the tables); the importer "
              "will report the Zelda64 bank path degraded by name";
    }
    text += "\n";
  }
  return text;
}

Result<N64SetImage> buildImageFromPlan(const Payload& payload, const LibraryContext& library, const SongPlan& plan,
                                       const UsfLoadOptions& options) {
  std::string descriptorNote = isCompactMidiAbi(plan.abi) ? "not applicable (compact-MIDI format)"
                                                          : "not attached (no complete AudioTables)";
  std::vector<N64SetInput> inputs;
  Bytes descriptor;
  if (options.includeAudioTables && !isCompactMidiAbi(plan.abi)) {
    std::string why;
    Result<Bytes> built = plan.abi == MmlAbiId::Sm64 ? buildSm64Descriptor(library, &why)
                                                     : buildOotDescriptor(library, plan.abi, &why);
    if (built.ok()) {
      descriptor = std::move(built.value);
      descriptorNote = "attached (" + std::to_string(descriptor.size()) + " B AudioTables descriptor; " +
                       (plan.abi == MmlAbiId::Sm64 ? "ctl/tbl/sequence tables + gBankSetsData"
                                                   : "soundfont/sequence/sample-bank tables + gSequenceFontTable") +
                       ")";
      inputs.push_back(N64SetInput{N64BlobKind::AudioTables, "audio_tables", descriptor});
    } else {
      descriptorNote = "not attached: " + built.error.detail;
    }
  }
  const std::string sequenceName =
      plan.abi == MmlAbiId::Sm64 ? "sequence_" + hexByte(static_cast<std::uint8_t>(plan.tableIndex)).substr(2)
      : isCompactMidiAbi(plan.abi) ? payload.miniPath.stem().string()
                                   : "seq_" + std::to_string(plan.tableIndex) + ".aseq";
  inputs.push_back(N64SetInput{N64BlobKind::Sequence, sequenceName, plan.sequenceBytes});
  // THE PLAYABLE BANK. A packed-sequence USF has no B1 blob, but the save state's loaded ALBank names every
  // instrument and its samples live in the carried ROM, so the rebuilt control graph and sample store ride
  // with the set. `compactBankPointers` then tells the importer these are plain file offsets, not the
  // Rare-encoded B1 pointers a standalone Conker bank uses.
  if (isCompactMidiAbi(plan.abi) && library.loadedBank.has_value()) {
    const LoadedAlBank& bank = *library.loadedBank;
    inputs.push_back(N64SetInput{N64BlobKind::ConkerControl, "bank_control", bank.control});
    inputs.push_back(N64SetInput{N64BlobKind::SampleBank, "bank_samples", bank.samples});
    descriptorNote = "attached (" + std::to_string(bank.control.size()) + " B runtime ALBank control + " +
                     std::to_string(bank.samples.size()) + " B VADPCM samples; " +
                     std::to_string(bank.instruments) + " instruments, " + std::to_string(bank.sounds) +
                     " sounds, " + std::to_string(bank.waves) + " wave tables)";
  }
  const std::string detail = songDetail(payload, library, plan, descriptorNote);
  const Bytes provenance(detail.begin(), detail.end());
  inputs.push_back(N64SetInput{N64BlobKind::EngineTable, "provenance", provenance});
  Result<N64SetImage> image =
      buildSetImage(inputs, plan.abi, songSourceName(payload.mini, payload.miniPath), detail);
  if (!image.ok()) return image;
  if (isCompactMidiAbi(plan.abi) && library.loadedBank.has_value()) {
    // ConkerBankPointers::PlainOffsetsDirect: the rebuilt graph is the SDK's own file layout (every pointer
    // a plain offset, no 7-byte frame prefix), which is what the parser reads for DK64's bank files too.
    image.value.compactBankPointers = 2;
  }
  image.value.locatorNote = detail;
  return image;
}

// ---- 7. folder discovery ------------------------------------------------------------------------

std::vector<std::filesystem::path> listSongFiles(const std::filesystem::path& folder) {
  std::vector<std::filesystem::path> songs;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (ec) break;
    if (!entry.is_regular_file()) continue;
    const std::string lower = lowerAscii(entry.path().filename().string());
    if ((lower.size() >= 8 && lower.compare(lower.size() - 8, 8, ".miniusf") == 0) ||
        (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, ".usf") == 0))
      songs.push_back(entry.path());
  }
  std::sort(songs.begin(), songs.end());
  return songs;
}

// The library a miniUSF resolves to: its `_lib` sibling, or the file itself (a self-contained USF).
std::filesystem::path resolvedLibraryPath(const Container& mini) {
  const std::string* lib = mini.tags.find("_lib");
  if (lib == nullptr || !isSafeSiblingLibName(*lib)) return mini.path;
  return mini.path.parent_path() / *lib;
}

void fillSongTags(const Container& mini, UsfSongInfo* info) {
  const auto setTag = [&mini](const char* name, std::string* out) {
    if (const std::string* value = mini.tags.find(name)) *out = *value;
  };
  setTag("title", &info->title);
  setTag("game", &info->game);
  setTag("artist", &info->artist);
  setTag("track", &info->track);
  setTag("length", &info->lengthText);
}

void applySelectionToInfo(const Result<SongSelection>& selection, UsfSongInfo* info) {
  if (!selection.ok()) {
    info->sequenceId = -1;
    return;
  }
  info->abi = selection.value.abi;
  info->sequenceId = selection.value.sequenceId;
  info->sequenceTableIndex = selection.value.tableIndex;
  info->sequenceFingerprint = selection.value.sequenceFingerprint;
  info->channelMask = selection.value.channelMask;
}

}  // namespace

// ---- public API ----------------------------------------------------------------------------------

Result<UsfCatalogue> scanUsfFolder(const std::filesystem::path& folder, const UsfLoadOptions& options,
                                   std::string* detail) {
  std::error_code ec;
  if (!std::filesystem::is_directory(folder, ec))
    return fail<UsfCatalogue>(Code::Io, "USF: " + folder.string() + " is not a directory");
  const std::vector<std::filesystem::path> songFiles = listSongFiles(folder);
  if (songFiles.empty())
    return fail<UsfCatalogue>(Code::BadSignature,
                              "USF: " + folder.string() + " contains no *.miniusf files (nothing recognised)");

  struct Entry {
    std::filesystem::path libraryPath;
    Container mini;
    Payload payload;
  };
  std::vector<Entry> entries;
  entries.reserve(songFiles.size());
  std::vector<std::filesystem::path> libraries;
  std::string report;
  for (const std::filesystem::path& file : songFiles) {
    if (static_cast<int>(entries.size()) >= kUsfMaxSongs)
      return fail<UsfCatalogue>(Code::CorruptHeader,
                                "USF: folder has more than " + std::to_string(kUsfMaxSongs) + " songs");
    Result<Payload> payload = loadPayload(file, options.maxLibDepth);
    if (!payload.ok()) return fail<UsfCatalogue>(payload.error.code, payload.error.detail, payload.error.offset);
    Entry entry;
    entry.libraryPath = resolvedLibraryPath(payload.value.mini);
    entry.mini = payload.value.mini;
    entry.payload = std::move(payload.value);
    if (std::find(libraries.begin(), libraries.end(), entry.libraryPath) == libraries.end())
      libraries.push_back(entry.libraryPath);
    entries.push_back(std::move(entry));
  }

  UsfCatalogue catalogue;
  catalogue.directory = folder;
  std::vector<LibraryContext> contexts;
  contexts.reserve(libraries.size());
  std::vector<Bytes> workRdrams(libraries.size());
  for (std::size_t i = 0; i < libraries.size(); ++i) {
    Result<LibraryContext> context = loadLibraryContext(libraries[i], options);
    if (!context.ok())
      return fail<UsfCatalogue>(context.error.code, context.error.detail, context.error.offset);
    report += (contexts.empty() ? "" : "\n") + std::string("library ") + libraries[i].string() + ": " +
              context.value.detail;
    workRdrams[i] = context.value.rdram;
    contexts.push_back(std::move(context.value));
  }

  int mixed = 0;
  for (Entry& entry : entries) {
    const auto it = std::find(libraries.begin(), libraries.end(), entry.libraryPath);
    const std::size_t ctxIdx = static_cast<std::size_t>(std::distance(libraries.begin(), it));
    const LibraryContext& context = contexts[ctxIdx];
    Bytes* workRdramPtr = workRdrams[ctxIdx].empty() ? nullptr : &workRdrams[ctxIdx];
    Result<Sections> miniSections = parseSections(entry.mini.reserved);
    if (!miniSections.ok())
      return fail<UsfCatalogue>(miniSections.error.code, miniSections.error.detail, miniSections.error.offset);

    UsfSongInfo info;
    info.path = entry.payload.miniPath;
    info.libraryPath = entry.libraryPath;
    fillSongTags(entry.mini, &info);
    if (entry.libraryPath == entry.payload.miniPath) {
      Result<LibraryContext> self = loadLibraryContext(entry.payload.miniPath, options);
      if (!self.ok()) return fail<UsfCatalogue>(self.error.code, self.error.detail, self.error.offset);
      Bytes selfRdram = self.value.rdram;
      Bytes* selfPtr = selfRdram.empty() ? nullptr : &selfRdram;
      Result<SongPlan> plan = planSongImpl(entry.payload, self.value, options, miniSections.value.rom, selfPtr);
      if (!plan.ok()) {
        std::string ignored;
        info.abi = resolveAbi(entry.mini, self.value, options.abi, &ignored);
        info.sequenceExtractable = false;
        info.note = plan.error.detail;
        applySelectionToInfo(resolveSongSelectionImpl(entry.payload, self.value, options, selfPtr), &info);
      } else {
        info.abi = plan.value.abi;
        info.sequenceId = plan.value.sequenceId;
        info.sequenceTableIndex = plan.value.tableIndex;
        info.sequenceExtractable = plan.value.sequencePresent;
        info.sequenceFingerprint = std::move(plan.value.sequenceFingerprint);
        info.channelMask = plan.value.channelMask;
        info.note = plan.value.note;
      }
    } else {
      Result<SongPlan> plan =
          planSongImpl(entry.payload, context, options, miniSections.value.rom, workRdramPtr);
      if (!plan.ok()) {
        std::string ignored;
        info.abi = resolveAbi(entry.mini, context, options.abi, &ignored);
        info.sequenceExtractable = false;
        info.note = plan.error.detail;
        applySelectionToInfo(resolveSongSelectionImpl(entry.payload, context, options, workRdramPtr), &info);
      } else {
        info.abi = plan.value.abi;
        info.sequenceId = plan.value.sequenceId;
        info.sequenceTableIndex = plan.value.tableIndex;
        info.sequenceExtractable = plan.value.sequencePresent;
        info.sequenceFingerprint = std::move(plan.value.sequenceFingerprint);
        info.channelMask = plan.value.channelMask;
        info.note = plan.value.note;
      }
    }
    if (catalogue.songs.empty()) {
      catalogue.abi = info.abi;
      catalogue.game = info.game;
    } else if (catalogue.abi != info.abi || catalogue.game != info.game) {
      ++mixed;
    }
    catalogue.songs.push_back(std::move(info));
  }
  if (mixed > 0) {
    catalogue.abi = MmlAbiId::Unknown;
    catalogue.game.clear();
    report += "\nthe folder mixes libraries with different ABIs/games; each song's abi is reported individually";
  }
  catalogue.detail = report;
  if (detail != nullptr) *detail = report;
  return ok(std::move(catalogue));
}

Result<UsfSongInfo> inspectUsfSong(const std::filesystem::path& miniUsf, const UsfLoadOptions& options,
                                   std::string* detail) {
  Result<Payload> payload = loadPayload(miniUsf, options.maxLibDepth);
  if (!payload.ok()) return fail<UsfSongInfo>(payload.error.code, payload.error.detail, payload.error.offset);
  const std::filesystem::path libraryPath = resolvedLibraryPath(payload.value.mini);
  Result<LibraryContext> library = loadLibraryContext(libraryPath, options);
  if (!library.ok())
    return fail<UsfSongInfo>(library.error.code, library.error.detail, library.error.offset);
  Result<Sections> miniSections = parseSections(payload.value.mini.reserved);
  if (!miniSections.ok())
    return fail<UsfSongInfo>(miniSections.error.code, miniSections.error.detail, miniSections.error.offset);

  UsfSongInfo info;
  info.path = payload.value.miniPath;
  info.libraryPath = libraryPath;
  fillSongTags(payload.value.mini, &info);
  Bytes workRdram = library.value.rdram;
  Bytes* workPtr = workRdram.empty() ? nullptr : &workRdram;
  Result<SongPlan> plan = planSongImpl(payload.value, library.value, options, miniSections.value.rom, workPtr);
  if (plan.ok()) {
    info.abi = plan.value.abi;
    info.sequenceId = plan.value.sequenceId;
    info.sequenceTableIndex = plan.value.tableIndex;
    info.sequenceExtractable = plan.value.sequencePresent;
    info.sequenceFingerprint = std::move(plan.value.sequenceFingerprint);
    info.channelMask = plan.value.channelMask;
    info.note = plan.value.note;
  } else {
    std::string ignored;
    info.abi = resolveAbi(payload.value.mini, library.value, options.abi, &ignored);
    info.note = plan.error.detail;
    applySelectionToInfo(resolveSongSelectionImpl(payload.value, library.value, options, workPtr), &info);
  }
  if (detail != nullptr) *detail = library.value.detail + "\n" + info.note;
  return ok(info);
}

Result<N64SetImage> buildUsfSet(const std::filesystem::path& miniUsf, const UsfLoadOptions& options,
                                std::string* detail) {
  Result<Payload> payload = loadPayload(miniUsf, options.maxLibDepth);
  if (!payload.ok()) return fail<N64SetImage>(payload.error.code, payload.error.detail, payload.error.offset);
  const std::filesystem::path libraryPath = resolvedLibraryPath(payload.value.mini);
  Result<LibraryContext> library = loadLibraryContext(libraryPath, options);
  if (!library.ok()) return fail<N64SetImage>(library.error.code, library.error.detail, library.error.offset);
  Result<Sections> miniSections = parseSections(payload.value.mini.reserved);
  if (!miniSections.ok())
    return fail<N64SetImage>(miniSections.error.code, miniSections.error.detail, miniSections.error.offset);
  Bytes workRdram = library.value.rdram;
  Bytes* workPtr = workRdram.empty() ? nullptr : &workRdram;
  Result<SongPlan> plan = planSongImpl(payload.value, library.value, options, miniSections.value.rom, workPtr);
  std::string report = library.value.detail;
  if (!plan.ok()) {
    if (detail != nullptr) *detail = "USF: " + miniUsf.string() + "\n" + report + "\nfailure: " + plan.error.detail;
    return fail<N64SetImage>(plan.error.code, plan.error.detail, plan.error.offset);
  }
  Result<N64SetImage> image = buildImageFromPlan(payload.value, library.value, plan.value, options);
  if (!image.ok()) return image;
  if (detail != nullptr) *detail = image.value.locatorNote;
  return image;
}

}  // namespace akseq::codec::n64
