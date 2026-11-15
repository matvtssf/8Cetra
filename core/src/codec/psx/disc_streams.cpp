#include "akseq/codec/psx/disc_streams.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/psx/sntp_iso.h"
#include "akseq/codec/psx/sony_seq_import.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::psx {

namespace {

namespace fs = std::filesystem;

// The overlap between two raw chunks: the largest AKAO V1_0 sequence is 0xFFFF + 0x10 bytes, so a
// 64 KiB + 16 B overlap makes every stream that starts in the previous chunk fully present in the next.
constexpr std::size_t kRawOverlap = 0x10000u + 0x10u;
// A Sony pack window: enough for a complete VAB (tables + sample bodies) plus its SEQ. A pack larger
// than this still lists its header, it is just not claimed playable.
constexpr std::size_t kSonyWindowBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMaxSonyCandidates = 256;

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

std::uint16_t read16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[at]) |
                                    (static_cast<std::uint16_t>(bytes[at + 1]) << 8));
}

std::uint32_t read32(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}

std::string hexText(std::uint64_t value) {
  char buffer[24];
  std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
  return buffer;
}

// A VERSION_3_x header, the two numbers `akao_ff9_import.cpp:243-256` validates: the 32-bit track mask at
// +0x20 and an `instrRel` at +0x30 that lands inside the block (block end = start + 4 + size at +6). The
// FF8 importer reads the same offsets (akao_ff8_import.cpp:288/322). DETECTION only: the instrument
// collection is a separate structure, so no decode is attempted here.
bool validAkaoV3Header(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 0x40 > bytes.size()) return false;
  const std::uint32_t size = read16(bytes, at + 6);
  if (size < 0x40) return false;
  const std::uint64_t end = static_cast<std::uint64_t>(at) + 4u + size;
  if (end > bytes.size()) return false;
  const std::uint32_t mask = read32(bytes, at + 0x20);
  if (mask == 0) return false;  // every measured V3 document carries a non-empty track mask
  const std::uint32_t instrRel = read32(bytes, at + 0x30);
  if (instrRel == 0) return false;
  const std::uint64_t instr = static_cast<std::uint64_t>(at) + 0x30u + instrRel;
  if (instr < at || instr + 0x20u > end) return false;
  const std::uint32_t drumRel = read32(bytes, at + 0x34);
  if (drumRel != 0) {
    const std::uint64_t drum = static_cast<std::uint64_t>(at) + 0x34u + drumRel;
    if (drum < at || drum >= end) return false;
  }
  return true;
}

// The image's 2048-byte user-data length, so the raw walk stops at the last sector's last byte.
std::uint64_t userSpaceBytes(const DiscImage& disc) {
  if (disc.imageBytes <= disc.trackBaseOffset) return 0;
  const std::uint64_t body = disc.imageBytes - disc.trackBaseOffset;
  if (disc.sectorBytes == 0 || disc.userBytes == 0) return body;
  return (body / disc.sectorBytes) * disc.userBytes;
}

const char* formatName(DiscImageFormat format) {
  switch (format) {
    case DiscImageFormat::Iso9660: return "ISO9660 (2048-byte sectors)";
    case DiscImageFormat::Raw2352: return "raw 2352-byte sectors";
    case DiscImageFormat::Unknown: break;
  }
  return "unknown";
}

struct ScanState {
  const DiscStreamOptions* options = nullptr;
  DiscStreamScan scan;
  std::set<std::uint64_t> seenIds;     // (family << 32) | id, for streams that carry an id
  std::set<std::uint64_t> seenOffsets;  // streams without an id, keyed by their absolute offset
  std::set<std::uint64_t> v1Offsets;    // absolute offsets already listed as AKAO V1_0
};

bool roomForStream(const ScanState& state) {
  return state.options == nullptr || state.scan.streams.size() < state.options->maxStreams;
}

void addAkaoV1(ScanState& state, std::string carrier, std::uint64_t absolute, std::uint16_t id,
               std::uint32_t bytes) {
  const std::uint64_t key = (static_cast<std::uint64_t>(DiscStreamFamily::AkaoV1) << 32) | id;
  if (id != 0) {
    if (!state.seenIds.insert(key).second) {
      ++state.scan.duplicates;
      return;
    }
  } else if (!state.seenOffsets.insert(absolute * 4u + 1u).second) {
    ++state.scan.duplicates;
    return;
  }
  state.v1Offsets.insert(absolute);
  ++state.scan.akaoV1Count;
  DiscStream stream;
  stream.family = DiscStreamFamily::AkaoV1;
  stream.kind = DiscStreamKind::Music;
  stream.carrier = std::move(carrier);
  stream.offset = absolute;
  stream.bytes = bytes;
  stream.id = id;
  stream.label = "AKAO id " + std::to_string(id);
  stream.note = "the sequence is detected; this game's instrument bank is not located by the disc scanner";
  if (roomForStream(state)) state.scan.streams.push_back(std::move(stream));
}

void addAkaoV3(ScanState& state, std::string carrier, std::uint64_t absolute, std::uint16_t id,
               std::uint32_t bytes) {
  const std::uint64_t key = (static_cast<std::uint64_t>(DiscStreamFamily::AkaoV3) << 32) | id;
  if (id != 0) {
    if (!state.seenIds.insert(key).second) {
      ++state.scan.duplicates;
      return;
    }
  } else if (!state.seenOffsets.insert(absolute * 4u + 2u).second) {
    ++state.scan.duplicates;
    return;
  }
  ++state.scan.akaoV3Count;
  DiscStream stream;
  stream.family = DiscStreamFamily::AkaoV3;
  stream.kind = DiscStreamKind::Music;
  stream.carrier = std::move(carrier);
  stream.offset = absolute;
  stream.bytes = bytes;
  stream.id = id;
  stream.label = "AKAO V3.x id " + std::to_string(id);
  stream.note =
      "AKAO VERSION_3_x detected; its instrument collection is not located by the disc scanner";
  if (roomForStream(state)) state.scan.streams.push_back(std::move(stream));
}

void addSntp(ScanState& state, std::string carrier, std::uint64_t absolute, std::uint8_t version) {
  if (!state.seenOffsets.insert(absolute * 4u + 3u).second) {
    ++state.scan.duplicates;
    return;
  }
  ++state.scan.sntpCount;
  DiscStream stream;
  stream.family = DiscStreamFamily::ToseSntp;
  stream.kind = DiscStreamKind::Music;
  stream.carrier = std::move(carrier);
  stream.offset = absolute;
  stream.label = "TOSE SNTp overlay (version " + hexText(version) + ")";
  stream.note = "an SNTp overlay; the SNTp disc scanner (sntp_iso) is the path that lists and decodes it";
  if (roomForStream(state)) state.scan.streams.push_back(std::move(stream));
}

void addSony(ScanState& state, const std::string& carrier, std::uint64_t absolute, std::uint32_t bytes,
             const std::string& game) {
  if (!state.seenOffsets.insert(absolute * 4u + 4u).second) {
    ++state.scan.duplicates;
    return;
  }
  ++state.scan.sonyCount;
  DiscStream stream;
  stream.family = DiscStreamFamily::SonySeqVab;
  stream.kind = DiscStreamKind::Music;
  stream.carrier = carrier;
  stream.offset = absolute;
  stream.bytes = bytes;
  stream.label = "Sony SEQ+VAB pack" + (game.empty() ? std::string() : " (" + game + ")");
  // The FF1 Origins shape is a COMPLETE VAB (tables plus sample bodies, total_size == tables + the size
  // table's sum), so `importSonySeq` can build the bank from the pack alone. The FF5 PSX shape's sample
  // bodies live in a separate shared bank that this scan does not own.
  stream.playable = (game == "ff1psx");
  stream.note = stream.playable ? "a self-contained VAB pack: the bank is inside the pack"
                                : "the pack's samples live in a shared bank outside it";
  if (roomForStream(state)) state.scan.streams.push_back(std::move(stream));
}

// ---- AKAO (V1_0 and V3_x) ----------------------------------------------------------------------

void scanAkaoInBuffer(ScanState& state, std::span<const std::uint8_t> bytes,
                      std::uint64_t absoluteBase, const std::string& carrier) {
  // VERSION_1_0: `findSequences` is the structural filter, `decodeAt` the validation -- exactly what the
  // FF7 scan uses. A candidate that does not decode is retried as V3 below.
  for (const std::uint32_t at : akseq::codec::akao::findSequences(bytes)) {
    auto decoded = akseq::codec::akao::decodeAt(bytes, 0, at);
    if (decoded.ok()) {
      addAkaoV1(state, carrier, absoluteBase + at, decoded.value.id,
                static_cast<std::uint32_t>(0x10u + decoded.value.size));
      continue;
    }
    if (validAkaoV3Header(bytes, at)) {
      addAkaoV3(state, carrier, absoluteBase + at, read16(bytes, at + 4),
                static_cast<std::uint32_t>(0x10u + read16(bytes, at + 6)));
    }
  }
  // VERSION_3_x headers that `findSequences` rejects (its track-bit and pointer rules are V1's) get their
  // own cheap pass. Offsets already listed as V1_0 are skipped.
  for (std::size_t i = 0; i + 4 <= bytes.size();) {
    const void* hit = std::memchr(bytes.data() + i, 'A', bytes.size() - i);
    if (hit == nullptr) break;
    const auto* at = static_cast<const std::uint8_t*>(hit);
    const std::size_t offset = static_cast<std::size_t>(at - bytes.data());
    if (offset + 4 <= bytes.size() && std::memcmp(at, "AKAO", 4) == 0) {
      const bool alreadyV1 = state.v1Offsets.count(absoluteBase + offset) != 0;
      if (!alreadyV1 && validAkaoV3Header(bytes, offset)) {
        addAkaoV3(state, carrier, absoluteBase + offset, read16(bytes, offset + 4),
                  static_cast<std::uint32_t>(0x10u + read16(bytes, offset + 6)));
      }
    }
    i = offset + 1;
  }
}

// ---- TOSE SNTp ---------------------------------------------------------------------------------

void scanSntpInBuffer(ScanState& state, std::span<const std::uint8_t> bytes,
                      std::uint64_t absoluteBase, const std::string& carrier) {
  for (const SntpOverlayRef& overlay : findSntpOverlays(bytes)) {
    addSntp(state, carrier, absoluteBase + overlay.offset, overlay.version);
  }
}

// ---- Sony SEQ+VAB ------------------------------------------------------------------------------

// A pack is recognised by the importer's own predicate on a window that starts at the VAB (plus the 12
// bytes a possible FF5 descriptor sits in). The window is read through the disc layer, so it is correct
// for a raw-2352 image and for a pack that straddles a chunk boundary.
void scanSonyInBuffer(ScanState& state, const DiscImage& disc, std::span<const std::uint8_t> bytes,
                      std::uint64_t absoluteBase, const std::string& carrier, std::uint64_t userBytes,
                      std::size_t& candidates) {
  for (std::size_t i = 0; i + 4 <= bytes.size();) {
    const void* hit = std::memchr(bytes.data() + i, 'p', bytes.size() - i);
    if (hit == nullptr) break;
    const auto* at = static_cast<const std::uint8_t*>(hit);
    const std::size_t offset = static_cast<std::size_t>(at - bytes.data());
    if (std::memcmp(at, "pBAV", 4) != 0) {
      i = offset + 1;
      continue;
    }
    // A CHEAP PREFILTER ON THE BYTES ALREADY IN HAND, so a crafted image with thousands of `pBAV`
    // strings cannot turn into thousands of 4 MiB window reads. This is `validVabHeader`'s first test.
    if (offset + 0x18 > bytes.size()) {
      i = offset + 1;
      continue;
    }
    const std::uint32_t version = read32(bytes, offset + 4);
    const std::uint16_t programs = read16(bytes, offset + 0x12);
    if (version < 3 || version > 8 || programs == 0 || programs > 128) {
      i = offset + 1;
      continue;
    }
    if (candidates >= kMaxSonyCandidates) return;
    ++candidates;
    const std::uint64_t absolute = absoluteBase + offset;
    const std::uint64_t start = absolute >= 16 ? absolute - 16 : 0;
    const std::uint64_t remaining = userBytes > start ? userBytes - start : 0;
    const std::uint64_t windowBytes = std::min<std::uint64_t>(kSonyWindowBytes, remaining);
    if (windowBytes < 0x20) return;
    auto window = readDiscRange(disc, start, static_cast<std::size_t>(windowBytes),
                                static_cast<std::size_t>(windowBytes));
    if (!window.ok() || window.value.size() < 0x20) {
      i = offset + 1;
      continue;
    }
    const std::span<const std::uint8_t> windowBytesSpan(window.value);
    if (looksLikeSonySeqImage(windowBytesSpan, 0)) {
      addSony(state, carrier, start, static_cast<std::uint32_t>(window.value.size()),
              sonySeqGameId(windowBytesSpan, 0));
    }
    i = offset + 4;
  }
}

// ---- The two walks -----------------------------------------------------------------------------

void scanBuffer(ScanState& state, const DiscImage& disc, std::span<const std::uint8_t> bytes,
                std::uint64_t absoluteBase, const std::string& carrier, std::uint64_t userBytes,
                std::size_t& sonyCandidates) {
  if (bytes.empty()) return;
  scanAkaoInBuffer(state, bytes, absoluteBase, carrier);
  scanSntpInBuffer(state, bytes, absoluteBase, carrier);
  scanSonyInBuffer(state, disc, bytes, absoluteBase, carrier, userBytes, sonyCandidates);
}

void scanFiles(ScanState& state, const DiscImage& disc, std::uint64_t userBytes,
               std::size_t& sonyCandidates) {
  for (std::size_t index = 0; index < disc.files.size(); ++index) {
    const DiscFile& file = disc.files[index];
    if (file.size == 0) continue;
    if (state.options != nullptr && file.size > state.options->maxFileBytes) continue;
    auto bytes = readDiscFile(disc, index, state.options != nullptr ? state.options->maxFileBytes
                                                                    : file.size);
    if (!bytes.ok()) continue;
    ++state.scan.filesScanned;
    scanBuffer(state, disc, bytes.value, file.offset, file.path, userBytes, sonyCandidates);
  }
}

// The complement of the ISO9660 extents: Chrono Cross's music is exactly here (no extent covers it).
void scanRawSpace(ScanState& state, const DiscImage& disc, std::uint64_t userBytes,
                  std::size_t& sonyCandidates) {
  if (state.options == nullptr || !state.options->scanRawSpace || userBytes == 0) return;
  std::vector<std::pair<std::uint64_t, std::uint64_t>> covered;  // [start, end)
  covered.reserve(disc.files.size());
  for (const DiscFile& file : disc.files) {
    if (file.size == 0) continue;
    covered.emplace_back(file.offset, file.offset + file.size);
  }
  std::sort(covered.begin(), covered.end());
  const std::size_t chunkBytes = std::max<std::size_t>(state.options->chunkBytes, kRawOverlap * 2u);
  std::uint64_t cursor = 0;
  const auto scanGap = [&](std::uint64_t begin, std::uint64_t end) {
    std::uint64_t position = begin;
    while (position < end) {
      const std::uint64_t remaining = end - position;
      const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(chunkBytes, remaining));
      auto bytes = readDiscRange(disc, position, want, want);
      if (bytes.ok()) {
        state.scan.rawBytes += bytes.value.size();
        scanBuffer(state, disc, bytes.value, position, std::string(), userBytes, sonyCandidates);
      }
      if (want <= kRawOverlap) break;
      position += want - kRawOverlap;
    }
  };
  for (const auto& [begin, finish] : covered) {
    if (begin > cursor) scanGap(cursor, std::min(begin, userBytes));
    cursor = std::max(cursor, finish);
    if (cursor >= userBytes) break;
  }
  if (cursor < userBytes) scanGap(cursor, userBytes);
}

}  // namespace

const char* discStreamFamilyId(DiscStreamFamily family) noexcept {
  switch (family) {
    case DiscStreamFamily::AkaoV1: return "akao-v1";
    case DiscStreamFamily::AkaoV3: return "akao-v3";
    case DiscStreamFamily::SonySeqVab: return "sony-seq";
    case DiscStreamFamily::ToseSntp: return "tose-sntp";
  }
  return "unknown";
}

const char* discStreamFamilyName(DiscStreamFamily family) noexcept {
  switch (family) {
    case DiscStreamFamily::AkaoV1: return "AKAO V1_0";
    case DiscStreamFamily::AkaoV3: return "AKAO V3.x";
    case DiscStreamFamily::SonySeqVab: return "Sony SEQ+VAB";
    case DiscStreamFamily::ToseSntp: return "TOSE SNTp";
  }
  return "unknown";
}

base::Result<DiscStreamScan> scanDiscStreams(const std::filesystem::path& imagePath,
                                             const DiscStreamOptions& options) {
  auto opened = openDiscImage(imagePath);
  if (!opened.ok()) return fail<DiscStreamScan>(opened.error.code, opened.error.detail, opened.error.offset);
  const DiscImage& disc = opened.value;

  ScanState state;
  state.options = &options;
  state.scan.format = disc.format;
  state.scan.imageBytes = disc.imageBytes;
  state.scan.volumeLabel = disc.volumeLabel;
  state.scan.bootExecutable = disc.bootExecutable;
  state.scan.fileCount = disc.files.size();

  const std::uint64_t userBytes = userSpaceBytes(disc);
  std::size_t sonyCandidates = 0;
  if (options.scanFiles) scanFiles(state, disc, userBytes, sonyCandidates);
  scanRawSpace(state, disc, userBytes, sonyCandidates);

  std::sort(state.scan.streams.begin(), state.scan.streams.end(),
            [](const DiscStream& a, const DiscStream& b) {
              if (a.family != b.family) return static_cast<int>(a.family) < static_cast<int>(b.family);
              if (a.offset != b.offset) return a.offset < b.offset;
              return a.id < b.id;
            });

  const std::string label =
      disc.volumeLabel.empty() ? std::string("(unlabelled)") : disc.volumeLabel;
  std::string detail = "disc \"" + label + "\" (" + formatName(disc.format) + "): " +
                       std::to_string(disc.files.size()) + " ISO9660 file(s), " +
                       std::to_string(state.scan.filesScanned) + " scanned, " +
                       std::to_string(state.scan.rawBytes) + " raw byte(s) read outside them; " +
                       std::to_string(state.scan.streams.size()) + " stream(s) -- AKAO V1_0 " +
                       std::to_string(state.scan.akaoV1Count) + ", AKAO V3.x " +
                       std::to_string(state.scan.akaoV3Count) + ", Sony SEQ+VAB " +
                       std::to_string(state.scan.sonyCount) + ", TOSE SNTp " +
                       std::to_string(state.scan.sntpCount);
  if (state.scan.duplicates != 0) detail += ", " + std::to_string(state.scan.duplicates) + " duplicate(s)";
  state.scan.detail = std::move(detail);
  return success(std::move(state.scan));
}

}  // namespace akseq::codec::psx
