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
#include <span>
#include <string>
#include <string_view>
#include <system_error>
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

Result<Container> readContainerChain(const std::filesystem::path& path, int maxDepth, int depth,
                                     std::vector<Container>* order) {
  if (depth > maxDepth)
    return fail<Container>(Code::LibDepthExceeded,
                           "USF: _lib recursion exceeded " + std::to_string(maxDepth) + " at " + path.string());
  Result<Container> container = readContainer(path);
  if (!container.ok()) return container;
  const std::string* lib = container.value.tags.find("_lib");
  if (lib != nullptr) {
    if (lib->empty() || lib->find('/') != std::string::npos || lib->find('\\') != std::string::npos ||
        lib->find("..") != std::string::npos || (*lib)[0] == ':')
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
  if (static_cast<std::uint64_t>(kSaveStateRdramOffset) + rdramSize > state.size()) {
    *why = "save state is " + std::to_string(state.size()) + " bytes but declares " + hexText(rdramSize) +
           " of RDRAM at " + hexText(kSaveStateRdramOffset);
    return {};
  }
  const std::span<const std::uint8_t> raw =
      state.subspan(kSaveStateRdramOffset, static_cast<std::size_t>(rdramSize));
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


// ---- library context ---------------------------------------------------------------------------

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
  Result<SparseImage> rom = reconstructRom(romChunks);
  if (!rom.ok()) return fail<LibraryContext>(rom.error.code, rom.error.detail, rom.error.offset);
  context.rom = std::move(rom.value);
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
  context.detail = std::move(detail);
  return ok(std::move(context));
}

// ---- 6. per-song planning, descriptors, set image ----------------------------------------------

MmlAbiId resolveAbi(const Container& mini, const LibraryContext& library, MmlAbiId claim, std::string* why) {
  std::string sink;
  const std::string* game = mini.tags.find("game");
  std::string gameText = game != nullptr ? *game : std::string();
  std::transform(gameText.begin(), gameText.end(), gameText.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  const bool tagSm64 = gameText.find("mario") != std::string::npos;
  const bool tagMm = gameText.find("majora") != std::string::npos;
  const bool tagOot = gameText.find("zelda") != std::string::npos || gameText.find("ocarina") != std::string::npos;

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
  *message = "no SM64 gMusicData ALSeqFile and no Zelda64 AudioTables could be located; not a recognised USF set";
  return MmlAbiId::Unknown;
}

struct SongPlan {
  MmlAbiId abi = MmlAbiId::Unknown;
  int sequenceId = -1;
  int tableIndex = -1;   // ordinal among the set's Sequence blobs (SM64/import order == its table index)
  int sourceIndex = -1;  // the game table entry the ordinal comes from (Zelda64 aliases already followed)
  Bytes sequenceBytes;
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

// WHAT THE USF NAMES, BEFORE ANY BYTES ARE READ. A miniUSF's selector resolves to a sequence id, and the
// game's own tables turn that id into the set's Sequence-blob ordinal (the ordinal `locateOotSet` /
// `locateSm64Set` produce) and the ROM span. This is a measured fact even when the SPARSE ROM does not carry
// the song's bytes: "06 Kokiri Forest" names sequence 60 (measured) while its bytes are absent from the
// user's rip. It is a separate step from `planSong` because a failed Result carries no value, and the
// catalogue/app used to lose exactly this fact - the picked `.miniusf` loaded as "names sequence -1" (user
// report 2026-11-12: "why are the USFs relying on the N64 rom to play?"). Both callers now share ONE resolver,
// so the identity and the extractor cannot drift apart.
struct SongSelection {
  MmlAbiId abi = MmlAbiId::Unknown;
  Selector selector;
  int sequenceId = -1;   // the id the save-state selector names
  int tableIndex = -1;   // ordinal among the set's Sequence blobs
  int sourceIndex = -1;  // the game table entry (Zelda64 pointer aliases already followed)
  std::uint32_t sequenceOffset = 0;
  std::uint32_t expectedSize = 0;
};

Result<SongSelection> resolveSongSelection(const Payload& payload, const LibraryContext& library,
                                           const UsfLoadOptions& options) {
  SongSelection selection;
  std::string why;
  selection.abi = resolveAbi(payload.mini, library, options.abi, &why);
  if (selection.abi == MmlAbiId::Unknown)
    return fail<SongSelection>(options.abi != MmlAbiId::Unknown ? Code::UnsupportedValue : Code::BadSignature,
                               "USF: " + payload.miniPath.string() + ": " + why);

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

Result<SongPlan> planSong(const Payload& payload, const LibraryContext& library, const UsfLoadOptions& options,
                          std::span<const Chunk> miniRomChunks) {
  const Result<SongSelection> resolved = resolveSongSelection(payload, library, options);
  if (!resolved.ok()) return fail<SongPlan>(resolved.error.code, resolved.error.detail);
  SongPlan plan;
  plan.abi = resolved.value.abi;
  plan.selector = resolved.value.selector;
  plan.sequenceId = resolved.value.sequenceId;
  plan.tableIndex = resolved.value.tableIndex;
  plan.sourceIndex = resolved.value.sourceIndex;
  plan.sequenceOffset = resolved.value.sequenceOffset;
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
                           std::string(plan.abi == MmlAbiId::Sm64 ? "sm64" : plan.abi == MmlAbiId::Mm ? "mm" : "oot") +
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
  text += "abi: " + std::string(plan.abi == MmlAbiId::Sm64 ? "sm64"
                                                            : plan.abi == MmlAbiId::Mm ? "mm" : "oot") +
          " (structural)\n";
  text += "selector: " + plan.selector.evidence + "\n";
  text += "sequence: " + plan.note + "\n";
  text += "audio tables: " + descriptorNote + "\n";
  text += "not recovered (no fake data emitted): ";
  if (plan.abi == MmlAbiId::Sm64) {
    const std::uint32_t ctlBytes = library.ctl.found ? library.ctl.lastEnd : 0;
    const std::uint32_t tblBytes = library.tbl.found ? library.tbl.lastEnd : 0;
    text += ".ctl/.tbl payload spans are only partly carried by the USF ROM (sparse ranges), so no "
            "Soundfont/SampleBank blob is attached; the importer will report the bank path degraded by name"
            " (ctl span " + std::to_string(ctlBytes) + " B, tbl span " + std::to_string(tblBytes) + " B)";
  } else {
    text += "Audiobank/Audiotable payloads are only partly carried by the USF ROM, so no "
            "Soundfont/SampleBank blob is attached (Audiobank " +
            std::to_string(library.oot.soundfont.realSizeSum) + " B, Audiotable " +
            std::to_string(library.oot.samplebank.realSizeSum) + " B intended by the tables); the importer "
            "will report the Zelda64 bank path degraded by name";
  }
  text += "\n";
  (void)descriptorNote;
  return text;
}

Result<N64SetImage> buildImageFromPlan(const Payload& payload, const LibraryContext& library, const SongPlan& plan,
                                       const UsfLoadOptions& options) {
  std::string descriptorNote = "not attached (no complete AudioTables)";
  std::vector<N64SetInput> inputs;
  Bytes descriptor;
  if (options.includeAudioTables) {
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
                                 : "seq_" + std::to_string(plan.tableIndex) + ".aseq";
  inputs.push_back(N64SetInput{N64BlobKind::Sequence, sequenceName, plan.sequenceBytes});
  const std::string detail = songDetail(payload, library, plan, descriptorNote);
  const Bytes provenance(detail.begin(), detail.end());
  inputs.push_back(N64SetInput{N64BlobKind::EngineTable, "provenance", provenance});
  Result<N64SetImage> image =
      buildSetImage(inputs, plan.abi, songSourceName(payload.mini, payload.miniPath), detail);
  if (!image.ok()) return image;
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
    std::string name = entry.path().filename().string();
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower.size() >= 8 && lower.compare(lower.size() - 8, 8, ".miniusf") == 0) songs.push_back(entry.path());
  }
  std::sort(songs.begin(), songs.end());
  return songs;
}

// The library a miniUSF resolves to: its `_lib` sibling, or the file itself (a self-contained USF).
std::filesystem::path resolvedLibraryPath(const Container& mini) {
  const std::string* lib = mini.tags.find("_lib");
  if (lib == nullptr || lib->empty()) return mini.path;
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
  for (const std::filesystem::path& libraryPath : libraries) {
    Result<LibraryContext> context = loadLibraryContext(libraryPath, options);
    if (!context.ok())
      return fail<UsfCatalogue>(context.error.code, context.error.detail, context.error.offset);
    report += (contexts.empty() ? "" : "\n") + std::string("library ") + libraryPath.string() + ": " +
              context.value.detail;
    contexts.push_back(std::move(context.value));
  }

  int mixed = 0;
  for (Entry& entry : entries) {
    const auto it = std::find(libraries.begin(), libraries.end(), entry.libraryPath);
    const LibraryContext& context = contexts[static_cast<std::size_t>(std::distance(libraries.begin(), it))];
    // Split this song's own sparse sections from the shared chain: the song-specific overrides are the
    // miniUSF's own SR64 chunks.
    Result<Sections> miniSections = parseSections(entry.mini.reserved);
    if (!miniSections.ok())
      return fail<UsfCatalogue>(miniSections.error.code, miniSections.error.detail, miniSections.error.offset);

    UsfSongInfo info;
    info.path = entry.payload.miniPath;
    info.libraryPath = entry.libraryPath;
    fillSongTags(entry.mini, &info);
    if (entry.libraryPath == entry.payload.miniPath) {
      // A self-contained USF: the song IS its own library; plan from a context loaded from the same file.
      Result<LibraryContext> self = loadLibraryContext(entry.payload.miniPath, options);
      if (!self.ok()) return fail<UsfCatalogue>(self.error.code, self.error.detail, self.error.offset);
      Result<SongPlan> plan = planSong(entry.payload, self.value, options, miniSections.value.rom);
      if (!plan.ok()) {
        std::string ignored;
        info.abi = resolveAbi(entry.mini, self.value, options.abi, &ignored);
        info.sequenceExtractable = false;
        info.note = plan.error.detail;
        // THE SONG'S IDENTITY SURVIVES A MISSING-BYTES REFUSAL (user report 2026-11-12): the selector
        // resolution is measured before the sparse-ROM carry check, and the app's companion-ROM route picks
        // the song by this ordinal. Reporting -1 made a picked `.miniusf` fail as "names sequence -1".
        const Result<SongSelection> selection = resolveSongSelection(entry.payload, self.value, options);
        if (selection.ok()) {
          info.abi = selection.value.abi;
          info.sequenceId = selection.value.sequenceId;
          info.sequenceTableIndex = selection.value.tableIndex;
        } else {
          info.sequenceId = -1;
        }
      } else {
        info.abi = plan.value.abi;
        info.sequenceId = plan.value.sequenceId;
        info.sequenceTableIndex = plan.value.tableIndex;
        info.sequenceExtractable = plan.value.sequencePresent;
        info.note = plan.value.note;
      }
      catalogue.songs.push_back(std::move(info));
      continue;
    }
    Result<SongPlan> plan = planSong(entry.payload, context, options, miniSections.value.rom);
    if (!plan.ok()) {
      std::string ignored;
      info.abi = resolveAbi(entry.mini, context, options.abi, &ignored);
      info.sequenceExtractable = false;
      info.note = plan.error.detail;
      // THE IDENTITY SURVIVES THE MISSING-BYTES REFUSAL - see the self-contained branch above.
      const Result<SongSelection> selection = resolveSongSelection(entry.payload, context, options);
      if (selection.ok()) {
        info.abi = selection.value.abi;
        info.sequenceId = selection.value.sequenceId;
        info.sequenceTableIndex = selection.value.tableIndex;
      } else {
        info.sequenceId = -1;
      }
    } else {
      info.abi = plan.value.abi;
      info.sequenceId = plan.value.sequenceId;
      info.sequenceTableIndex = plan.value.tableIndex;
      info.sequenceExtractable = plan.value.sequencePresent;
      info.note = plan.value.note;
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
  Result<SongPlan> plan = planSong(payload.value, library.value, options, miniSections.value.rom);
  if (plan.ok()) {
    info.abi = plan.value.abi;
    info.sequenceId = plan.value.sequenceId;
    info.sequenceTableIndex = plan.value.tableIndex;
    info.sequenceExtractable = plan.value.sequencePresent;
    info.note = plan.value.note;
  } else {
    std::string ignored;
    info.abi = resolveAbi(payload.value.mini, library.value, options.abi, &ignored);
    info.note = plan.error.detail;
    // THE PICKED FILE KNOWS WHICH SEQUENCE IT NAMES EVEN WHEN ITS SPARSE BYTES ARE MISSING (user report
    // 2026-11-12): keep the resolved id/ordinal so the app's companion-ROM route can play the song instead of
    // failing with "names sequence -1".
    const Result<SongSelection> selection = resolveSongSelection(payload.value, library.value, options);
    if (selection.ok()) {
      info.abi = selection.value.abi;
      info.sequenceId = selection.value.sequenceId;
      info.sequenceTableIndex = selection.value.tableIndex;
    }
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
  Result<SongPlan> plan = planSong(payload.value, library.value, options, miniSections.value.rom);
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
