// Akao Sequencer -- TOSE "SNTp" songs on a PlayStation disc image. SEE sntp_iso.h FOR THE CONTRACT.
//
// THE SHAPE OF THIS FILE:
//   1. overlay detection on a file's bytes (descriptor + SNTp bank + sequence header, the same predicate
//      the PSF driver uses);
//   2. the per-song sample-offset table (which also says whether a song needs the shared library table);
//   3. the payload search: the file whose bytes make every overlay's table starts resolve to a PSDPCM
//      block chain ending in END is the sample payload (content, not a file name);
//   4. embedded SNES cartridge detection, only on a complete cartridge header;
//   5. the catalogue build (titles are the sequence SHA-256 lookup) and the evidence line;
//   6. decode: re-assemble the flattened image the ordinary importSntp understands.
//
// Everything is read from the user's own disc through the shared DiscImage layer; nothing is copied into
// the repository.
#include "akseq/codec/psx/sntp_iso.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "akseq/base/sha256.h"
#include "akseq/base/path_text.h"
#include "akseq/codec/psx/psx_song_titles_generated.h"
#include "akseq/codec/psx/sntp_import.h"

namespace akseq::codec::psx {
namespace {

using ByteVec = std::vector<std::uint8_t>;
constexpr std::size_t kMaxScanBytes = 16u * 1024u * 1024u;   // a carrier / payload file cap
constexpr std::size_t kProbeHeadBytes = 256u * 1024u;        // probe: enough for the first overlays + ROM header
constexpr std::size_t kMaxPayloadBytes = 0xFFFFu * 8u;       // the synthetic library table's last entry is u16
constexpr std::size_t kMaxSampleBytes = 0x40000u;            // one sample body's cap (importer rule)
constexpr std::uint32_t kPayloadVma = 0x80180000u;
constexpr std::uint32_t kGlobalBankVma = 0x801F8000u;
constexpr std::uint32_t kMinPayloadFileBytes = 64u * 1024u;

template <class T>
base::Result<T> fail(base::Code code, std::string detail, std::uint64_t offset = 0) {
  return base::Result<T>{T{}, base::Error{code, std::move(detail), offset}};
}

std::uint8_t u8(std::span<const std::uint8_t> bytes, std::size_t at) {
  return at < bytes.size() ? bytes[at] : 0;
}
std::uint16_t u16(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 2 > bytes.size()) return 0;
  return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}
std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t at) {
  if (at + 4 > bytes.size()) return 0;
  return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[at + 3]) << 24);
}
void put16(ByteVec& bytes, std::size_t at, std::uint16_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>(value >> 8);
}
void put32(ByteVec& bytes, std::size_t at, std::uint32_t value) {
  bytes[at] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[at + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[at + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[at + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

// ---- 1. one overlay: descriptor at magic-12, SNTp bank, sequence header -----------------------------
struct Overlay {
  std::uint32_t offset = 0;       // the 12-byte descriptor's offset in the file
  std::uint32_t sequenceOffset = 0;  // the sequence's offset in the file
  std::uint8_t version = 0;
  std::uint8_t ppqn = 0;
  std::uint8_t tempo = 0;
  std::uint8_t tracks = 0;
};

std::optional<Overlay> overlayAt(std::span<const std::uint8_t> bytes, std::size_t magicAt) {
  if (magicAt < 12 || magicAt + 0x10 > bytes.size()) return std::nullopt;
  if (std::memcmp(bytes.data() + magicAt, "SNTp", 4) != 0) return std::nullopt;
  const std::size_t descriptor = magicAt - 12;
  if (u32(bytes, descriptor) != 2) return std::nullopt;
  if (u32(bytes, descriptor + 4) != 0x0C) return std::nullopt;
  const std::uint32_t sequenceOffset = u32(bytes, descriptor + 8);
  if (sequenceOffset < 0x10) return std::nullopt;
  const std::size_t seq = descriptor + sequenceOffset;
  if (seq + 4 > bytes.size()) return std::nullopt;
  Overlay overlay;
  overlay.offset = static_cast<std::uint32_t>(descriptor);
  overlay.sequenceOffset = static_cast<std::uint32_t>(seq);
  overlay.version = bytes[seq];
  overlay.ppqn = bytes[seq + 1];
  overlay.tempo = bytes[seq + 2];
  overlay.tracks = bytes[seq + 3];
  if (overlay.version != 0x22 && overlay.version != 0x23) return std::nullopt;
  if (overlay.ppqn != 0x30) return std::nullopt;  // 48 ppqn in every measured document
  if (overlay.tracks == 0 || overlay.tracks > 64) return std::nullopt;
  if (seq + 4 + 4u * overlay.tracks > bytes.size()) return std::nullopt;
  const std::uint16_t records = u16(bytes, magicAt + 8);
  if (records == 0 || records > 64) return std::nullopt;
  if (magicAt + 0x10 + 16u * records > descriptor + sequenceOffset) return std::nullopt;
  return overlay;
}

std::vector<Overlay> overlaysIn(std::span<const std::uint8_t> bytes) {
  std::vector<Overlay> overlays;
  std::size_t at = 0;
  const std::uint8_t needle[4] = {'S', 'N', 'T', 'p'};
  while (at + 4 <= bytes.size()) {
    const auto pos = std::search(bytes.begin() + static_cast<std::ptrdiff_t>(at), bytes.end(),
                                 needle, needle + 4);
    if (pos == bytes.end()) break;
    const std::size_t magicAt = static_cast<std::size_t>(pos - bytes.begin());
    if (auto overlay = overlayAt(bytes, magicAt); overlay.has_value()) {
      overlays.push_back(*overlay);
    }
    at = magicAt + 1;
  }
  return overlays;
}

// ---- 2. the per-song sample table: which payload offsets this song names ----------------------------
void collectStarts(std::span<const std::uint8_t> bytes, const Overlay& overlay,
                   std::vector<std::uint32_t>& starts, std::set<std::uint32_t>& seen, bool& needsGlobal) {
  const std::size_t bank = overlay.offset + 12;
  const std::uint16_t records = u16(bytes, bank + 8);
  const std::size_t recordEnd = bank + 0x10 + 16u * records;
  const std::size_t bankEnd = overlay.offset + overlay.sequenceOffset;
  if (recordEnd > bankEnd) return;
  const std::size_t tableLength = (bankEnd - recordEnd) / 2;
  for (std::uint16_t r = 0; r < records; ++r) {
    const std::uint8_t sampleId = u8(bytes, bank + 0x10 + 16u * r + 1);
    if (sampleId < tableLength) {
      const std::uint32_t start = u16(bytes, recordEnd + 2u * sampleId);
      if (seen.insert(start).second && starts.size() < 512) starts.push_back(start);
    } else {
      needsGlobal = true;
    }
  }
}

// ---- 3. the payload: whose bytes make every table start a PSDPCM chain ending in END? --------------
int payloadScore(std::span<const std::uint8_t> bytes, const std::vector<std::uint32_t>& starts) {
  if (starts.size() < 4) return -1;
  std::vector<std::uint32_t> sorted = starts;
  std::sort(sorted.begin(), sorted.end());
  std::uint64_t covered = 0;
  std::uint64_t spanStart = 0;
  std::uint64_t spanEnd = 0;
  std::uint64_t previousEnd = 0;
  int tried = 0;
  for (const std::uint32_t start : sorted) {
    if (tried >= 128) break;
    const std::uint64_t begin = static_cast<std::uint64_t>(start) * 8u;
    if (begin + 16 > bytes.size()) return -1;
    // A divergent per-song table entry can point inside an already-counted body; skip it, do not
    // reject the file (the CT payload has two such starts and still scores 81%).
    if (tried > 0 && begin < previousEnd) continue;
    std::uint64_t at = begin;
    bool ended = false;
    while (at + 16 <= bytes.size() && at - begin <= kMaxSampleBytes) {
      const std::uint8_t flags = bytes[static_cast<std::size_t>(at) + 1];
      at += 16;
      if ((flags & 0x01u) != 0) {
        ended = true;
        break;
      }
    }
    if (!ended) return -1;
    if (tried == 0) spanStart = begin;
    spanEnd = at;
    covered += at - begin;
    previousEnd = at;
    ++tried;
  }
  if (tried < 4 || spanEnd <= spanStart) return -1;
  const std::uint64_t ratio = (covered * 100u) / (spanEnd - spanStart);
  return static_cast<int>(std::min<std::uint64_t>(ratio, 100u));
}
// ---- 4. an embedded SNES cartridge, only on a complete header --------------------------------------
bool printableTitle(std::span<const std::uint8_t> title) {
  int letters = 0;
  for (const std::uint8_t c : title) {
    if (c == 0x20) continue;
    if (c < 0x20 || c > 0x7E) return false;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) ++letters;
  }
  return letters >= 3;
}

std::optional<SntpIsoCartridge> cartridgeIn(std::span<const std::uint8_t> bytes, const std::string& path,
                                            std::uint64_t fileOffset) {
  struct Candidate {
    std::uint32_t dataOffset;
    std::uint32_t headerOffset;
  };
  const Candidate candidates[] = {{0, 0x7FC0}, {0, 0xFFC0}, {512, 0x7FC0}, {512, 0xFFC0}};
  for (const Candidate& candidate : candidates) {
    const std::size_t data = candidate.dataOffset;
    const std::size_t header = data + candidate.headerOffset;
    if (header + 0x40 > bytes.size()) continue;
    if (!printableTitle(bytes.subspan(header, 21))) continue;
    const std::uint8_t mapMode = bytes[header + 0x15];
    switch (mapMode) {
      case 0x20: case 0x21: case 0x22: case 0x23: case 0x25: case 0x30: case 0x31: case 0x32:
      case 0x35: case 0x02: case 0x03:
        break;
      default:
        continue;
    }
    const std::uint8_t romSizeCode = bytes[header + 0x17];
    if (romSizeCode < 8 || romSizeCode > 0x0D) continue;
    const std::uint64_t declared = static_cast<std::uint64_t>(0x400u) << romSizeCode;
    if (data + declared > bytes.size()) continue;
    const std::uint16_t complement = u16(bytes, header + 0x1C);
    const std::uint16_t checksum = u16(bytes, header + 0x1E);
    if (static_cast<std::uint16_t>(complement ^ checksum) != 0xFFFF) continue;
    const std::uint16_t reset = u16(bytes, header + 0x3C);
    if (reset == 0x0000 || reset == 0xFFFF) continue;
    SntpIsoCartridge cartridge;
    cartridge.path = path;
    cartridge.offset = fileOffset + data;
    cartridge.size = declared;
    cartridge.headerOffset = candidate.headerOffset;
    cartridge.title.assign(reinterpret_cast<const char*>(bytes.data() + header), 21);
    while (!cartridge.title.empty() &&
           (cartridge.title.back() == ' ' || cartridge.title.back() == '\0')) {
      cartridge.title.pop_back();
    }
    cartridge.mapMode = mapMode;
    cartridge.region = bytes[header + 0x19];
    cartridge.checksum = checksum;
    return cartridge;
  }
  return std::nullopt;
}

// ---- titles ----------------------------------------------------------------------------------------
const char* lookupTitle(const PsxSongTitle* rows, std::size_t count, std::string_view sha256) {
  for (std::size_t i = 0; i < count; ++i) {
    if (sha256 == rows[i].sha256) return rows[i].title;
  }
  return nullptr;
}

std::string displayTitle(const SntpIsoSong& song, std::size_t index) {
  if (song.titled) return song.row.title;
  return "SNTp song " + std::to_string(index + 1) + " (untitled)";
}

// A pending discovery, before the catalogue order is fixed.
struct PendingSong {
  SntpIsoSong song;
  std::string title;  // the table's title, empty when untitled
};

struct ScanState {
  SntpIsoScan scan;
  std::vector<PendingSong> pending;
  std::set<std::string> seenSequences;
  std::set<std::string> carrierPaths;
  std::vector<std::uint32_t> starts;
  std::set<std::uint32_t> seenStarts;
  std::size_t ctTitleHits = 0;
  std::size_t ff6TitleHits = 0;
  std::size_t needsGlobal = 0;
};

void scanFileBytes(const DiscFile& file, std::span<const std::uint8_t> bytes, bool truncated,
                   ScanState& state) {
  state.scan.filesScanned += 1;
  if (const auto cartridge = cartridgeIn(bytes, file.path, file.offset); cartridge.has_value()) {
    state.scan.cartridges.push_back(*cartridge);
  }
  auto overlays = overlaysIn(bytes);
  if (overlays.empty()) return;
  state.scan.filesWithOverlays += 1;
  state.carrierPaths.insert(file.path);
  std::sort(overlays.begin(), overlays.end(),
            [](const Overlay& a, const Overlay& b) { return a.offset < b.offset; });
  for (std::size_t i = 0; i < overlays.size(); ++i) {
    const Overlay& overlay = overlays[i];
    ++state.scan.overlayBlocks;
    const std::size_t seqBegin = overlay.sequenceOffset;
    const std::size_t seqEnd = i + 1 < overlays.size() ? overlays[i + 1].offset : bytes.size();
    if (seqEnd <= seqBegin || seqBegin >= bytes.size()) continue;
    std::size_t trimmedEnd = seqEnd;
    while (trimmedEnd > seqBegin && bytes[trimmedEnd - 1] == 0x00) --trimmedEnd;
    if (trimmedEnd - seqBegin < 8) continue;
    if (truncated && seqEnd == bytes.size()) {
      // A probe reads only the head; a sequence running to the head's end cannot be hashed honestly, so it
      // is listed without a title (the full scan reads the whole carrier).
      PendingSong pending;
      pending.song.filePath = file.path;
      pending.song.fileOffset = file.offset;
      pending.song.overlayOffset = overlay.offset;
      pending.song.sequenceOffset = static_cast<std::uint32_t>(seqBegin);
      pending.song.sequenceBytes = 0;
      pending.song.version = overlay.version;
      pending.song.ppqn = overlay.ppqn;
      pending.song.tempo = overlay.tempo;
      pending.song.tracks = overlay.tracks;
      pending.song.row.kind = collection::SongKind::Music;
      state.pending.push_back(std::move(pending));
      continue;
    }
    const auto sequenceBytes = bytes.subspan(seqBegin, trimmedEnd - seqBegin);
    const std::string sha = akseq::base::Sha256::hexOf(sequenceBytes);
    if (!state.seenSequences.insert(sha).second) {
      ++state.scan.duplicateSequences;
      continue;
    }
    PendingSong pending;
    pending.song.filePath = file.path;
    pending.song.fileOffset = file.offset;
    pending.song.overlayOffset = overlay.offset;
    pending.song.sequenceOffset = static_cast<std::uint32_t>(seqBegin);
    pending.song.sequenceBytes = static_cast<std::uint32_t>(sequenceBytes.size());
    pending.song.sha256 = sha;
    pending.song.version = overlay.version;
    pending.song.ppqn = overlay.ppqn;
    pending.song.tempo = overlay.tempo;
    pending.song.tracks = overlay.tracks;
    pending.song.row.kind = collection::SongKind::Music;
    pending.song.row.length = sequenceBytes.size();
    pending.song.row.address = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(file.offset + seqBegin, 0xFFFFFFFFu));
    pending.song.row.addressIsAram = false;
    if (const char* ct = lookupTitle(kCtPsxSongTitles, kCtPsxSongTitlesCount, sha)) {
      pending.title = ct;
      ++state.ctTitleHits;
    } else if (const char* ff6 = lookupTitle(kFf6PsxSongTitles, kFf6PsxSongTitlesCount, sha)) {
      pending.title = ff6;
      ++state.ff6TitleHits;
    }
    bool needsGlobal = false;
    collectStarts(bytes, overlay, state.starts, state.seenStarts, needsGlobal);
    if (needsGlobal) {
      pending.song.needsGlobalTable = true;
      ++state.needsGlobal;
    }
    state.pending.push_back(std::move(pending));
  }
}

void finaliseCatalogue(ScanState& state, bool fullScan, bool payloadFound) {
  SntpIsoScan& scan = state.scan;
  scan.game = state.ctTitleHits > state.ff6TitleHits
                  ? "ctpsx"
                  : (state.ff6TitleHits > 0 ? "ff6psx" : std::string());
  const char* game = scan.game.c_str();
  std::sort(state.pending.begin(), state.pending.end(), [](const PendingSong& a, const PendingSong& b) {
    if (a.song.filePath != b.song.filePath) return a.song.filePath < b.song.filePath;
    return a.song.overlayOffset < b.song.overlayOffset;
  });
  scan.songs.reserve(state.pending.size());
  for (std::size_t i = 0; i < state.pending.size(); ++i) {
    SntpIsoSong song = std::move(state.pending[i].song);
    const std::string& title = state.pending[i].title;
    song.titled = !title.empty();
    song.row.title = song.titled ? title : displayTitle(song, i);
    song.row.sourceIndex = static_cast<int>(i);
    song.row.verified = fullScan && payloadFound && !song.needsGlobalTable;
    if (song.titled) ++scan.titledSongs;
    if (!payloadFound) song.row.verified = false;
    (void)game;
    scan.songs.push_back(std::move(song));
  }
  scan.songsNeedingGlobalTable = state.needsGlobal;
}

// THE PAYLOAD SEARCH. Every overlay's per-song table names sample start units; the payload is the file
// (measured: the CT payload scores 81% -- its referenced bodies cover 320,384 of a 394,144-byte span --
// while the best non-payload file on the disc scores 16%, because a stream's random ADPCM blocks stop
// at an END flag immediately; the 60% gate separates them with a wide margin.)
// whose bytes make those starts resolve to a PSDPCM block chain that reaches an END block. That is content,
// not a file name, and it is the same rule the importer uses on the PSF library image -- so a disc revision
// that renames or reorders its files still resolves.
bool scanImagePayload(const DiscImage& disc, ScanState& state) {
  if (state.starts.empty()) return false;
  std::uint32_t maxStart = 0;
  for (const std::uint32_t start : state.starts) maxStart = std::max(maxStart, start);
  const std::uint64_t needed = static_cast<std::uint64_t>(maxStart) * 8u + 16u;
  int bestScore = -1;
  std::size_t bestIndex = disc.files.size();
  for (std::size_t index = 0; index < disc.files.size(); ++index) {
    const DiscFile& file = disc.files[index];
    if (file.size > kMaxPayloadBytes || file.size < kMinPayloadFileBytes) continue;
    if (file.size < needed) continue;
    if (state.carrierPaths.count(file.path) != 0) continue;
    auto bytes = readDiscFile(disc, index, kMaxPayloadBytes);
    if (!bytes.ok()) continue;
    const int score = payloadScore(bytes.value, state.starts);
    if (score > bestScore) {
      bestScore = score;
      bestIndex = index;
    }
  }
  if (bestScore < 60 || bestIndex >= disc.files.size()) return false;
  state.scan.payloadPath = disc.files[bestIndex].path;
  state.scan.payloadOffset = disc.files[bestIndex].offset;
  state.scan.payloadBytes = disc.files[bestIndex].size;
  return true;
}

base::Result<SntpIsoScan> scanImage(const std::filesystem::path& imagePath, bool fullScan) {
  auto opened = openDiscImage(imagePath);
  if (!opened.ok()) return fail<SntpIsoScan>(opened.error.code, opened.error.detail);
  DiscImage disc = std::move(opened.value);
  ScanState state;
  state.scan.format = disc.format;
  state.scan.imageBytes = disc.imageBytes;
  state.scan.volumeLabel = disc.volumeLabel;
  state.scan.files = disc.files;

  for (std::size_t index = 0; index < disc.files.size(); ++index) {
    const DiscFile& file = disc.files[index];
    if (file.size > kMaxScanBytes) {
      if (fullScan) ++state.scan.filesTooLarge;
      continue;
    }
    const bool probeTruncated = !fullScan && file.size > kProbeHeadBytes;
    const std::size_t want = probeTruncated ? kProbeHeadBytes : static_cast<std::size_t>(file.size);
    auto bytes = readDiscRange(disc, file.offset, want, want);
    if (!bytes.ok()) {
      if (fullScan) ++state.scan.filesTooLarge;
      continue;
    }
    scanFileBytes(file, bytes.value, probeTruncated, state);
    if (!fullScan && !state.pending.empty()) break;  // a probe stops at the first carrier
  }

  if (state.pending.empty()) {
    std::string detail = "no valid SNTp song overlay was found in " +
                         std::to_string(state.scan.filesScanned) + " file(s) of " +
                         akseq::base::pathText(imagePath) +
                         " (this build reads the TOSE SNTp engine's overlay/bank/sequence layout; an AKAO "
                         "or other disc is a different family)";
    return fail<SntpIsoScan>(base::Code::BadSignature, std::move(detail));
  }

  const bool payloadFound = fullScan && scanImagePayload(disc, state);
  finaliseCatalogue(state, fullScan, payloadFound);
  state.scan.isSntp = true;
  if (state.scan.detail.empty()) {
    state.scan.detail = "SNTp disc: " + (state.scan.game.empty() ? std::string("engine (unidentified game)")
                                                               : state.scan.game) +
                        "; " + std::to_string(state.scan.songs.size()) + " unique sequence(s) from " +
                        std::to_string(state.scan.filesWithOverlays) + " carrier file(s), " +
                        std::to_string(state.scan.titledSongs) + " titled; " +
                        std::to_string(state.scan.duplicateSequences) + " duplicate block(s) dropped";
    if (!state.scan.payloadPath.empty()) {
      state.scan.detail += "; payload " + state.scan.payloadPath + " (" +
                           std::to_string(state.scan.payloadBytes) + " B)";
    } else {
      state.scan.detail += "; NO sample payload identified (songs are listed unverified)";
    }
    if (!state.scan.cartridges.empty()) {
      state.scan.detail += "; embedded cartridge " + state.scan.cartridges.front().title + " (" +
                           std::to_string(state.scan.cartridges.front().size) + " B)";
    }
  }
  return base::Result<SntpIsoScan>{std::move(state.scan), base::Error{}};
}

}  // namespace

base::Result<SntpIsoScan> probeSntpDisc(const std::filesystem::path& imagePath) {
  return scanImage(imagePath, false);
}

base::Result<SntpIsoScan> scanSntpDisc(const std::filesystem::path& imagePath) {
  return scanImage(imagePath, true);
}

std::vector<SntpOverlayRef> findSntpOverlays(std::span<const std::uint8_t> bytes) {
  std::vector<SntpOverlayRef> refs;
  for (const Overlay& overlay : overlaysIn(bytes)) {
    SntpOverlayRef ref;
    ref.offset = overlay.offset;
    ref.sequenceOffset = overlay.sequenceOffset;
    ref.version = overlay.version;
    ref.ppqn = overlay.ppqn;
    ref.tempo = overlay.tempo;
    ref.tracks = overlay.tracks;
    refs.push_back(ref);
  }
  return refs;
}

base::Result<SntpIsoDecodedSong> decodeSntpDiscSong(const std::filesystem::path& imagePath,
                                                    const SntpIsoScan& scan,
                                                    std::size_t songIndex) {
  if (songIndex >= scan.songs.size()) {
    return fail<SntpIsoDecodedSong>(base::Code::Io, "disc song index out of range");
  }
  const SntpIsoSong& song = scan.songs[songIndex];
  if (scan.payloadPath.empty()) {
    return fail<SntpIsoDecodedSong>(
        base::Code::UnsupportedVersion,
        "the disc's SNTp sample payload was not identified during the scan, so this song's samples cannot "
        "be read (the rows are listed unverified)");
  }
  auto opened = openDiscImage(imagePath);
  if (!opened.ok()) return fail<SntpIsoDecodedSong>(opened.error.code, opened.error.detail);
  const auto payloadIndex = findDiscFile(opened.value.files, scan.payloadPath);
  const auto carrierIndex = findDiscFile(opened.value.files, song.filePath);
  if (!payloadIndex.has_value() || !carrierIndex.has_value()) {
    return fail<SntpIsoDecodedSong>(base::Code::Io, "the disc image no longer contains " + song.filePath +
                                                       " / " + scan.payloadPath);
  }
  auto payload = readDiscFile(opened.value, *payloadIndex, kMaxPayloadBytes);
  if (!payload.ok()) return fail<SntpIsoDecodedSong>(payload.error.code, payload.error.detail);
  auto carrier = readDiscFile(opened.value, *carrierIndex, kMaxScanBytes);
  if (!carrier.ok()) return fail<SntpIsoDecodedSong>(carrier.error.code, carrier.error.detail);
  if (payload.value.size() != scan.payloadBytes) {
    return fail<SntpIsoDecodedSong>(base::Code::CorruptHeader,
                                    "the payload file's size changed since the scan");
  }
  if (song.overlayOffset >= carrier.value.size()) {
    return fail<SntpIsoDecodedSong>(base::Code::CorruptHeader, "the song's overlay offset is outside its carrier");
  }
  // The overlay's own end: the next overlay in the SAME carrier (duplicates included -- the decoder must
  // bound the sequence by what the file really holds, not by the deduplicated catalogue).
  std::size_t overlayEnd = carrier.value.size();
  for (const Overlay& other : overlaysIn(carrier.value)) {
    if (other.offset > song.overlayOffset && other.offset < overlayEnd) overlayEnd = other.offset;
  }
  if (overlayEnd <= song.overlayOffset) {
    return fail<SntpIsoDecodedSong>(base::Code::CorruptHeader, "the song's overlay has no bytes");
  }
  std::size_t trimmedEnd = overlayEnd;
  while (trimmedEnd > song.sequenceOffset && carrier.value[trimmedEnd - 1] == 0x00) --trimmedEnd;
  if (trimmedEnd <= song.sequenceOffset) {
    return fail<SntpIsoDecodedSong>(base::Code::CorruptHeader, "the song's sequence is empty");
  }
  const auto sequenceSpan = std::span<const std::uint8_t>(carrier.value)
                                .subspan(song.sequenceOffset, trimmedEnd - song.sequenceOffset);
  if (!song.sha256.empty() && akseq::base::Sha256::hexOf(sequenceSpan) != song.sha256) {
    return fail<SntpIsoDecodedSong>(
        base::Code::CorruptHeader,
        "the sequence bytes no longer hash to the scanned title (the disc changed since the scan?)");
  }
  const auto overlaySpan = std::span<const std::uint8_t>(carrier.value)
                               .subspan(song.overlayOffset, overlayEnd - song.overlayOffset);
  const ByteVec& payloadBytes = payload.value;
  const std::uint64_t payloadSize = payloadBytes.size();
  if (payloadSize == 0 || payloadSize % 8 != 0 || payloadSize > kMaxPayloadBytes ||
      payloadSize > 0x400000u) {
    return fail<SntpIsoDecodedSong>(base::Code::CorruptHeader,
                                    "the payload is not a usable SNTp sample payload (" +
                                        std::to_string(payloadSize) + " bytes)");
  }

  // ASSEMBLE THE FLATTENED IMAGE the ordinary PSF importer reads: the disc's own overlay at the game's
  // overlay VMA, the disc's own payload at 0x80180000, and a minimal SNTp library bank at 0x801F8000 whose
  // table covers exactly the payload (the per-song tables address it, as measured: no CT song needs the
  // shared table). The importer then detects the game from the overlay address and produces the same
  // PsxImport a PSF song does.
  struct Assembled {
    std::uint32_t baseVma = 0;
    ByteVec image;
    PsxImport import;
  };
  const auto assemble = [&](std::uint32_t baseVma) -> base::Result<Assembled> {
    const std::uint64_t payloadAt = static_cast<std::uint64_t>(kPayloadVma - baseVma);
    const std::uint64_t bankAt = static_cast<std::uint64_t>(kGlobalBankVma - baseVma);
    const std::uint64_t end = std::max(payloadAt + payloadSize, bankAt + 0x30u);
    if (end > 8u * 1024u * 1024u) {
      return fail<Assembled>(base::Code::UnsupportedVersion, "the assembled image would exceed 8 MB");
    }
    Assembled out;
    out.baseVma = baseVma;
    out.image.assign(static_cast<std::size_t>(end), 0);
    if (overlaySpan.size() > out.image.size()) {
      return fail<Assembled>(base::Code::UnsupportedVersion, "the overlay is larger than the assembled image");
    }
    std::memcpy(out.image.data(), overlaySpan.data(), overlaySpan.size());
    std::memcpy(out.image.data() + static_cast<std::size_t>(payloadAt), payloadBytes.data(),
                payloadBytes.size());
    std::memcpy(out.image.data() + static_cast<std::size_t>(bankAt), "SNTp", 4);
    put32(out.image, static_cast<std::size_t>(bankAt) + 4, static_cast<std::uint32_t>(payloadSize));
    put16(out.image, static_cast<std::size_t>(bankAt) + 8, 1);       // one placeholder record
    put16(out.image, static_cast<std::size_t>(bankAt) + 0x0A, 2);    // two table entries
    put32(out.image, static_cast<std::size_t>(bankAt) + 0x0C, 0);
    put16(out.image, static_cast<std::size_t>(bankAt) + 0x20, 0);    // table[0]
    put16(out.image, static_cast<std::size_t>(bankAt) + 0x22,
          static_cast<std::uint16_t>(payloadSize / 8u));             // table[-1] * 8 == size
    PsxImportOptions options;
    auto imported = importSntp(std::span<const std::uint8_t>(out.image.data(), out.image.size()),
                               baseVma, options);
    if (!imported.ok()) {
      return fail<Assembled>(imported.error.code, imported.error.detail, imported.error.offset);
    }
    out.import = std::move(imported.value);
    return base::Result<Assembled>{std::move(out), base::Error{}};
  };

  std::vector<std::uint32_t> bases;
  if (scan.game == "ff6psx") {
    bases = {kSntpFf6OverlayVma};
  } else if (scan.game == "ctpsx") {
    bases = {kSntpCtOverlayVma};
  } else {
    bases = {kSntpCtOverlayVma, kSntpFf6OverlayVma};  // unidentified game: try both measured bases
  }
  base::Error lastError{base::Code::UnsupportedVersion, "no SNTp overlay base accepted the song", 0};
  for (const std::uint32_t baseVma : bases) {
    auto assembled = assemble(baseVma);
    if (!assembled.ok()) {
      lastError = assembled.error;
      continue;
    }
    SntpIsoDecodedSong decoded;
    decoded.song = song;
    decoded.program.loadVma = baseVma;
    decoded.program.endVma = baseVma + static_cast<std::uint32_t>(assembled.value.image.size());
    decoded.program.image = std::move(assembled.value.image);
    decoded.import = std::move(assembled.value.import);
    decoded.detail = "SNTp disc: " + song.filePath + " overlay +0x" +
                     [&song] {
                       std::string text;
                       const char digits[] = "0123456789ABCDEF";
                       for (int shift = 28; shift >= 0; shift -= 4) {
                         text.push_back(digits[(song.overlayOffset >> shift) & 0xF]);
                       }
                       return text;
                     }() +
                     ", payload " + scan.payloadPath + " (" + std::to_string(payloadSize) + " B)";
    return base::Result<SntpIsoDecodedSong>{std::move(decoded), base::Error{}};
  }
  return fail<SntpIsoDecodedSong>(lastError.code, lastError.detail, lastError.offset);
}

}  // namespace akseq::codec::psx
