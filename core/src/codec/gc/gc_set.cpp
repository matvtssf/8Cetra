// Akao Sequencer — GameCube JAudio set image and loader (implementation). Contract: gc_set.h.
// The loader is the only part of the GC codec that touches the filesystem (the N64 loader precedent); the
// envelope writer/reader are pure functions of bytes.

#include "akseq/codec/gc/gc_set.h"

#include "akseq/codec/gc/gc_container.h"
#include "akseq/codec/gc/gc_disc_image.h"
#include "akseq/codec/gc/gc_jai.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <fstream>
#include <map>
#include <system_error>
#include <utility>

namespace akseq::codec::gc {
namespace {

constexpr std::uint32_t kSetVersion = 3;
constexpr std::uint32_t kMaxDocuments = 4096;
constexpr std::uint32_t kMaxWaveArchives = 2048;
constexpr std::uint32_t kMaxNameLength = 260;
constexpr std::uint64_t kMaxBlobBytes = 512ull * 1024ull * 1024ull;

[[nodiscard]] bool inBounds(std::span<const std::uint8_t> data, std::uint64_t offset, std::uint64_t length) {
  return offset <= data.size() && length <= data.size() - offset;
}

[[nodiscard]] bool inBoundsSize(std::uint64_t size, std::uint64_t offset, std::uint64_t length) {
  return offset <= size && length <= size - offset;
}

[[nodiscard]] std::uint32_t readU32(std::span<const std::uint8_t> data, std::size_t at) {
  return (static_cast<std::uint32_t>(data[at]) << 24) | (static_cast<std::uint32_t>(data[at + 1]) << 16) |
         (static_cast<std::uint32_t>(data[at + 2]) << 8) | static_cast<std::uint32_t>(data[at + 3]);
}

void appendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
}

void appendName(std::vector<std::uint8_t>& out, const std::string& name) {
  appendU32(out, static_cast<std::uint32_t>(name.size()));
  out.insert(out.end(), name.begin(), name.end());
}

void appendBlob(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& bytes) {
  appendU32(out, static_cast<std::uint32_t>(bytes.size()));
  out.insert(out.end(), bytes.begin(), bytes.end());
}

[[nodiscard]] Error fail(Code code, std::string detail) {
  return {.code = code, .detail = std::move(detail), .offset = 0};
}

[[nodiscard]] std::vector<std::uint8_t> readFileBytes(const std::filesystem::path& path, std::string* error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error != nullptr) *error = "cannot open " + path.string();
    return {};
  }
  return std::vector<std::uint8_t>{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

[[nodiscard]] bool endsWith(const std::string& text, std::string_view suffix) {
  return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

[[nodiscard]] std::string baseName(const std::filesystem::path& path) { return path.filename().string(); }


// The files the loader actually reads (the progress bar's denominator): BMS documents, the sequence RARC,
// the audio archive and the wave archives. Everything else in a disc/tree is skipped without reporting.
[[nodiscard]] bool isGcAudioFile(const std::string& lowerNameU8) {
  if (endsWith(lowerNameU8, ".bms") || endsWith(lowerNameU8, ".baa") || endsWith(lowerNameU8, ".aw") ||
      endsWith(lowerNameU8, ".ast") || endsWith(lowerNameU8, ".afc") || endsWith(lowerNameU8, ".aaf")) {
    return true;
  }
  return endsWith(lowerNameU8, ".arc") && lowerNameU8.find("seq") != std::string::npos;
}

[[nodiscard]] std::string lowerAscii(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return text;
}

// A SeqBank IS NOT A RARC (2026-11-19, docs/194 §194.16). The early JAudio discs — Super Mario Sunshine, Luigi's
// Mansion — store every BMS body back to back in ONE raw archive (`AudioRes/Seqs/sequence.arc`), and the index
// that says where each body starts and ends is the audio archive's own sequence table (the AAF type-4 `BARC`
// chunk parsed into `JaiAaf::sequences`). `cutSeqBank` turns that table plus the raw bytes into catalogue
// documents. It returns false, without touching `out`, when the table names a different file: a stray `.arc`
// must not be cut with another archive's offsets.
[[nodiscard]] bool cutSeqBank(const std::string& archiveFileName, std::span<const std::uint8_t> bank,
                              const JaiAaf& jai, std::vector<GcSequenceDocument>& out,
                              std::vector<std::string>& notes) {
  if (jai.sequences.empty() || jai.sequenceArchive.empty()) return false;
  if (lowerAscii(baseName(std::filesystem::path(jai.sequenceArchive))) != lowerAscii(archiveFileName)) return false;
  std::size_t cut = 0;
  for (const JaiSequenceEntry& entry : jai.sequences) {
    if (entry.size == 0 || !inBounds(bank, entry.offset, entry.size)) {
      notes.push_back("sequence table row " + entry.name + " is outside " + archiveFileName + " and was skipped");
      continue;
    }
    GcSequenceDocument document;
    document.name = entry.name;
    const auto first = bank.begin() + static_cast<std::ptrdiff_t>(entry.offset);
    document.bytes.assign(first, first + static_cast<std::ptrdiff_t>(entry.size));
    out.push_back(std::move(document));
    ++cut;
  }
  if (cut != 0) {
    notes.push_back("sequence bank " + archiveFileName + ": " + std::to_string(cut) + " document(s) cut with the " +
                    "audio archive's own sequence table");
  }
  return cut != 0;
}

// THE AUDIO ARCHIVE OF A DISC THAT KEEPS IT IN A SCENE FILE (Super Mario Sunshine): Super Mario Sunshine's
// `mSound.aaf` lives inside `data/nintendo.szs` (a Yaz0-compressed JKRArchive) as the member `audi/msound.aaf`.
// The disc also has a raw SeqBank whose index is inside that AAF, so the AAF has to be found BEFORE the SeqBank
// can be cut. `findAafInArchives` walks the disc's `.szs` files in filesystem order, decompresses and lists each
// one, and returns the first member whose name ends in `.aaf`. Only the archives up to the hit are read.
template <class Reader>
[[nodiscard]] bool findAafInArchives(const std::vector<GcFileEntry>& files, Reader&& readRange,
                                     std::vector<std::uint8_t>& out, std::string& provenance) {
  for (const GcFileEntry& entry : files) {
    if (entry.directory) continue;
    const std::string lower = lowerAscii(entry.path);
    if (lower.size() < 4 || lower.compare(lower.size() - 4, 4, ".szs") != 0) continue;
    std::vector<std::uint8_t> bytes;
    if (!readRange(entry.offset, entry.size, bytes)) continue;
    if (bytes.size() >= 4 && std::memcmp(bytes.data(), "Yaz0", 4) == 0) {
      auto unpacked = decompressYaz0(bytes, 64u * 1024u * 1024u);
      if (!unpacked.ok()) continue;
      bytes = std::move(unpacked.value);
    }
    auto members = readRarc(bytes, /*maxFiles=*/512, /*maxMemberBytes=*/64u * 1024u * 1024u);
    if (!members.ok()) continue;
    for (auto& member : members.value) {
      const std::string memberLower = lowerAscii(member.path);
      if (memberLower.size() < 4 || memberLower.compare(memberLower.size() - 4, 4, ".aaf") != 0) continue;
      provenance = entry.path + " -> " + member.path;
      out = std::move(member.bytes);
      return true;
    }
  }
  return false;
}

}  // namespace

Result<std::vector<std::uint8_t>> serialiseSetImage(const GcSetImage& image) {
  if (image.sequences.size() > kMaxDocuments || image.streams.size() > kMaxDocuments ||
      image.waveArchives.size() > kMaxWaveArchives) {
    return {.error = fail(Code::CorruptHeader, "set image has too many documents or wave archives")};
  }
  std::vector<std::uint8_t> out = {'G', 'C', 'J', '1'};
  appendU32(out, kSetVersion);
  appendU32(out, static_cast<std::uint32_t>(image.sequences.size()));
  for (const GcSequenceDocument& document : image.sequences) {
    if (document.name.size() > kMaxNameLength || document.bytes.size() > kMaxBlobBytes) {
      return {.error = fail(Code::CorruptHeader, "set image document is too large: " + document.name)};
    }
    appendName(out, document.name);
    appendBlob(out, document.bytes);
  }
  appendBlob(out, image.audioArchive);
  appendU32(out, static_cast<std::uint32_t>(image.waveArchives.size()));
  for (const GcWaveArchiveBlob& archive : image.waveArchives) {
    if (archive.name.size() > kMaxNameLength || archive.bytes.size() > kMaxBlobBytes) {
      return {.error = fail(Code::CorruptHeader, "set image wave archive is too large: " + archive.name)};
    }
    appendName(out, archive.name);
    appendBlob(out, archive.bytes);
  }
  // VERSION 2: the streamed-audio rows. Appended last so a version-1 image stays parseable.
  appendU32(out, static_cast<std::uint32_t>(image.streams.size()));
  for (const GcSequenceDocument& stream : image.streams) {
    if (stream.name.size() > kMaxNameLength || stream.bytes.size() > kMaxBlobBytes) {
      return {.error = fail(Code::CorruptHeader, "set image stream is too large: " + stream.name)};
    }
    appendName(out, stream.name);
    appendBlob(out, stream.bytes);
  }
  appendBlob(out, image.jaiInit);
  return {.value = std::move(out)};
}

Result<GcSetImage> parseSetImage(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 12 || std::memcmp(bytes.data(), "GCJ1", 4) != 0) {
    return {.error = fail(Code::BadSignature, "not a GameCube JAudio set image (the \"GCJ1\" magic is missing)")};
  }
  const std::uint32_t version = readU32(bytes, 4);
  if (version < 1 || version > kSetVersion) {
    return {.error = fail(Code::UnsupportedVersion, "unsupported GameCube JAudio set image version")};
  }
  GcSetImage image;
  std::size_t pos = 12;  // past "GCJ1", the version and the sequence count
  const auto readName = [&](std::string& out) -> bool {
    if (!inBounds(bytes, pos, 4)) return false;
    const std::uint32_t length = readU32(bytes, pos);
    pos += 4;
    if (length > kMaxNameLength || !inBounds(bytes, pos, length)) return false;
    out.assign(reinterpret_cast<const char*>(bytes.data() + pos), length);
    pos += length;
    return true;
  };
  const auto readBlob = [&](std::vector<std::uint8_t>& out) -> bool {
    if (!inBounds(bytes, pos, 4)) return false;
    const std::uint32_t length = readU32(bytes, pos);
    pos += 4;
    if (length > kMaxBlobBytes || !inBounds(bytes, pos, length)) return false;
    out.assign(bytes.begin() + static_cast<std::ptrdiff_t>(pos),
               bytes.begin() + static_cast<std::ptrdiff_t>(pos + length));
    pos += length;
    return true;
  };
  const std::uint32_t sequenceCount = readU32(bytes, 8);
  if (sequenceCount > kMaxDocuments) return {.error = fail(Code::CorruptHeader, "set image sequence count is implausible")};
  for (std::uint32_t i = 0; i < sequenceCount; ++i) {
    GcSequenceDocument document;
    if (!readName(document.name) || !readBlob(document.bytes)) {
      return {.error = fail(Code::CorruptHeader, "set image document " + std::to_string(i) + " is truncated")};
    }
    image.sequences.push_back(std::move(document));
  }
  if (!readBlob(image.audioArchive)) return {.error = fail(Code::CorruptHeader, "set image audio archive is truncated")};
  if (!inBounds(bytes, pos, 4)) return {.error = fail(Code::CorruptHeader, "set image wave-archive count is missing")};
  const std::uint32_t waveCount = readU32(bytes, pos);
  pos += 4;
  if (waveCount > kMaxWaveArchives) return {.error = fail(Code::CorruptHeader, "set image wave-archive count is implausible")};
  for (std::uint32_t i = 0; i < waveCount; ++i) {
    GcWaveArchiveBlob archive;
    if (!readName(archive.name) || !readBlob(archive.bytes)) {
      return {.error = fail(Code::CorruptHeader, "set image wave archive " + std::to_string(i) + " is truncated")};
    }
    image.waveArchives.push_back(std::move(archive));
  }
  if (version >= 2) {
    if (!inBounds(bytes, pos, 4)) return {.error = fail(Code::CorruptHeader, "set image stream count is missing")};
    const std::uint32_t streamCount = readU32(bytes, pos);
    pos += 4;
    if (streamCount > kMaxDocuments) {
      return {.error = fail(Code::CorruptHeader, "set image stream count is implausible")};
    }
    for (std::uint32_t i = 0; i < streamCount; ++i) {
      GcSequenceDocument stream;
      if (!readName(stream.name) || !readBlob(stream.bytes)) {
        return {.error = fail(Code::CorruptHeader, "set image stream " + std::to_string(i) + " is truncated")};
      }
      image.streams.push_back(std::move(stream));
    }
  }
  if (version >= 3) {
    if (!readBlob(image.jaiInit)) return {.error = fail(Code::CorruptHeader, "set image JAI init is truncated")};
  }
  if (pos != bytes.size()) return {.error = fail(Code::CorruptHeader, "set image has trailing bytes")};
  return {.value = std::move(image)};
}

Result<GcSetImage> buildSetFromDirectory(const std::filesystem::path& directory, std::string* detail,
                                         const GcSetLoadProgressFn& progress) {
  const auto refuse = [&](Code code, std::string text) -> Result<GcSetImage> {
    if (detail != nullptr) *detail = text;
    return {.error = {.code = code, .detail = std::move(text), .offset = 0}};
  };
  std::error_code ec;
  if (!std::filesystem::is_directory(directory, ec)) return refuse(Code::Io, "not a directory: " + directory.string());
  std::vector<std::filesystem::path> files;
  // DOT-DIRECTORIES ARE NOT PART OF THE SET. The extraction convention (docs/194, gc/windwakerdemo) quarantines
  // superseded files under a `.misaligned-*` directory rather than deleting them; a loader that walked into it
  // would list every superseded document a second time (measured: the Wind Waker demo reported 186 sequences for
  // 93 real ones). Quarantine/backup directories are hidden by convention, so they are skipped here, while a
  // hidden FILE still contributes (nothing hides a real document as `.foo`).
  for (auto it = std::filesystem::recursive_directory_iterator(directory, ec);
       it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    const std::filesystem::path& path = it->path();
    if (it->is_directory(ec)) {
      const std::string name = path.filename().string();
      if (!name.empty() && name.front() == '.') it.disable_recursion_pending();
      continue;
    }
    if (!it->is_regular_file(ec)) continue;
    files.push_back(path);
  }
  if (files.empty()) return refuse(Code::TooSmall, "the directory tree has no files: " + directory.string());
  // COUNT THE AUDIO FILES FIRST, so the progress bar is determinate from the first tick rather than
  // "n of unknown" (the loader skips every other file in the tree).
  GcSetLoadProgress report;
  report.phase = "scanning folder";
  for (const auto& candidate : files) {
    if (!isGcAudioFile(lowerAscii(baseName(candidate)))) continue;
    ++report.filesTotal;
    std::error_code sizeError;
    report.bytesTotal += std::filesystem::file_size(candidate, sizeError);
  }
  if (progress) progress(report);
  std::sort(files.begin(), files.end());
  GcSetImage image;
  image.provenance = "directory: " + directory.string();
  std::string ignoredArchiveNote;
  // A `.arc` that is not a RARC/Yaz0 archive is held here until the whole tree is walked: it may be a SeqBank
  // whose index lives in the tree's `.aaf` (which is not necessarily read before it).
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> rawArchives;
  for (const auto& path : files) {
    const std::string name = baseName(path);
    const std::string lower = lowerAscii(name);
    const bool audioFile = isGcAudioFile(lower);
    if (endsWith(lower, ".bms")) {
      auto bytes = readFileBytes(path, &ignoredArchiveNote);
      if (bytes.empty()) continue;
      image.sequences.push_back({.name = name, .bytes = std::move(bytes)});
    } else if (endsWith(lower, ".arc")) {
      // Only sequence archives: a wave/UI archive is a RARC too, and treating it as a catalogue row would
      // invent documents. The measured sequence archives are named *seq* (ZeldaPakSeqs.arc, Z2SoundSeqs.arc).
      if (lower.find("seq") == std::string::npos) {
        image.loaderNotes.push_back("archive " + name + " is not a sequence archive (name has no \"seq\")");
        continue;
      }
      auto bytes = readFileBytes(path, &ignoredArchiveNote);
      if (bytes.empty()) continue;
      auto members = readRarc(bytes);
      if (!members.ok()) {
        // NOT A RARC: a SeqBank, cut below once the tree's audio archive is known.
        rawArchives.emplace_back(name, std::move(bytes));
        continue;
      }
      for (auto& member : members.value) {
        if (!endsWith(member.path, ".bms")) continue;
        const auto slash = member.path.find_last_of('/');
        const std::string memberName = slash == std::string::npos ? member.path : member.path.substr(slash + 1);
        image.sequences.push_back({.name = memberName, .bytes = std::move(member.bytes)});
      }
    } else if (endsWith(lower, ".baa")) {
      if (!image.audioArchive.empty()) {
        image.loaderNotes.push_back("additional .baa ignored: " + name);
        continue;
      }
      image.audioArchive = readFileBytes(path, &ignoredArchiveNote);
    } else if (endsWith(lower, ".aw")) {
      auto bytes = readFileBytes(path, &ignoredArchiveNote);
      if (bytes.empty()) continue;
      image.waveArchives.push_back({.name = name, .bytes = std::move(bytes)});
    } else if (endsWith(lower, ".ast") || endsWith(lower, ".afc")) {
      auto bytes = readFileBytes(path, &ignoredArchiveNote);
      if (bytes.empty()) continue;
      image.streams.push_back({.name = name, .bytes = std::move(bytes)});
    } else if (endsWith(lower, ".aaf")) {
      auto bytes = readFileBytes(path, &ignoredArchiveNote);
      if (bytes.empty()) continue;
      image.jaiInit = std::move(bytes);
    }
    if (audioFile) {
      ++report.filesDone;
      report.file = name;
      std::error_code sizeError;
      report.bytesDone += std::filesystem::file_size(path, sizeError);
      if (progress) progress(report);
    }
  }
  // THE SEQBANK HALF, once the tree's `.aaf` is known (Super Mario Sunshine's `sequence.arc`).
  if (!rawArchives.empty()) {
    if (image.jaiInit.empty()) {
      for (const auto& archive : rawArchives) {
        image.loaderNotes.push_back("sequence archive " + archive.first +
                                    " is not a RARC and the tree has no .aaf to index it");
      }
    } else {
      auto jai = parseJaiAaf(image.jaiInit);
      if (!jai.ok()) {
        for (const auto& archive : rawArchives) {
          image.loaderNotes.push_back("sequence archive " + archive.first + " did not parse: " + jai.error.detail);
        }
      } else {
        for (const auto& archive : rawArchives) {
          if (cutSeqBank(archive.first, archive.second, jai.value, image.sequences, image.loaderNotes)) continue;
          image.loaderNotes.push_back("sequence archive " + archive.first +
                                      " is not a RARC and the .aaf indexes no such sequence bank");
        }
      }
    }
  }
  // A tree can hold an archive AND an already-extracted copy of the same BMS; the catalogue must not show the
  // same document twice. Identical (name, bytes) pairs are deduplicated with a report line.
  std::vector<GcSequenceDocument> unique;
  for (auto& document : image.sequences) {
    const bool duplicate = std::any_of(unique.begin(), unique.end(), [&](const GcSequenceDocument& kept) {
      return kept.name == document.name && kept.bytes == document.bytes;
    });
    if (duplicate) {
      image.loaderNotes.push_back("duplicate sequence document ignored: " + document.name);
      continue;
    }
    unique.push_back(std::move(document));
  }
  image.sequences = std::move(unique);
  std::sort(image.sequences.begin(), image.sequences.end(),
            [](const GcSequenceDocument& left, const GcSequenceDocument& right) { return left.name < right.name; });
  std::sort(image.waveArchives.begin(), image.waveArchives.end(),
            [](const GcWaveArchiveBlob& left, const GcWaveArchiveBlob& right) { return left.name < right.name; });
  if (image.sequences.empty()) {
    return refuse(Code::NoSequence,
                  "no BMS sequences found under " + directory.string() +
                      " (expected *.bms files or a JAudio sequence archive)");
  }
  if (image.audioArchive.empty() && image.jaiInit.empty()) {
    image.loaderNotes.push_back("no JAudio v2 .baa audio archive found in the tree; a driver import will "
                                "refuse the bank by name (the Wind Waker demo uses the older JAI init "
                                "container, which is a separate format)");
  }
  return {.value = std::move(image)};
}


namespace {

// THE SET LOADER, ONCE, OVER ANY DISC-IMAGE CONTAINER (raw ISO/GCM or RVZ): the boot header, the FST region and
// the audio files are read through `GcDiscImage::read`, so the RVZ decompression layer is invisible here and a
// 1.4 GiB image is never held whole.
[[nodiscard]] Result<GcSetImage> buildSetFromDiscImage(GcDiscImage& image, const std::filesystem::path& imagePath,
                                                       std::string* detail,
                                                       const GcSetLoadProgressFn& progress) {
  const auto refuse = [&](Code code, std::string text) -> Result<GcSetImage> {
    if (detail != nullptr) *detail = text;
    return {.error = {.code = code, .detail = std::move(text), .offset = 0}};
  };
  std::vector<std::uint8_t> header(0x440);
  if (!image.read(0, header)) return refuse(Code::Io, "could not read the disc image's boot header");
  auto geometry = readDiscGeometry(header);
  if (!geometry.ok()) return refuse(geometry.error.code, geometry.error.detail);
  if (geometry.value.fileSystemSize < 12 || geometry.value.fileSystemSize > (64u * 1024u * 1024u) ||
      !inBoundsSize(image.size(), geometry.value.fileSystemOffset, geometry.value.fileSystemSize)) {
    return refuse(Code::CorruptHeader, "the disc image's FST region is out of range");
  }
  std::vector<std::uint8_t> fst(geometry.value.fileSystemSize);
  if (!image.read(geometry.value.fileSystemOffset, fst)) {
    return refuse(Code::Io, "could not read the disc image's FST");
  }
  auto files = parseFstTable(fst, image.size());
  if (!files.ok()) return refuse(files.error.code, files.error.detail);
  GcSetImage set;
  set.provenance = "disc: " + imagePath.string() + " (" + std::string(image.formatName()) + ")";
  const auto readRange = [&](std::uint32_t offset, std::uint32_t size, std::vector<std::uint8_t>& out) -> bool {
    if (size == 0 || !inBoundsSize(image.size(), offset, size)) return false;
    out.resize(size);
    return image.read(offset, out);
  };
  // THE AUDIO ARCHIVE, BEFORE THE SEQUENCES (2026-11-19, docs/194 §194.16). Early JAudio discs (Super Mario
  // Sunshine, Luigi's Mansion) keep their BMS bodies in a raw SeqBank whose index is the AAF's sequence table, so
  // the AAF must be known before a `.arc` can be cut. Super Mario Sunshine does not even have an `.aaf` FILE: its
  // `mSound.aaf` is the member `audi/msound.aaf` of `data/nintendo.szs`. So: a `.aaf` file when the disc has one,
  // else — and only when a raw SeqBank `.arc` is actually present, which is what needs it — the first `.szs`
  // archive that carries an `.aaf` member.
  bool seqBankOnDisc = false;
  for (const GcFileEntry& entry : files.value) {
    if (entry.directory) continue;
    const std::string path = lowerAscii(entry.path);
    if (!isGcAudioFile(path) || !endsWith(path, ".arc") || entry.size < 4) continue;
    std::vector<std::uint8_t> magicBytes;
    if (!readRange(entry.offset, 4, magicBytes)) continue;
    const bool compressed = std::memcmp(magicBytes.data(), "Yaz0", 4) == 0;
    const bool rarc = std::memcmp(magicBytes.data(), "RARC", 4) == 0;
    if (!compressed && !rarc) {
      seqBankOnDisc = true;
      break;
    }
  }
  bool haveAafFile = false;
  for (const GcFileEntry& entry : files.value) {
    if (entry.directory) continue;
    const std::string path = lowerAscii(entry.path);
    if (!isGcAudioFile(path) || !endsWith(path, ".aaf")) continue;
    if (!readRange(entry.offset, entry.size, set.jaiInit)) continue;
    haveAafFile = true;
    set.loaderNotes.push_back("JAI v1 init container: " + entry.path);
  }
  if (!haveAafFile && seqBankOnDisc) {
    std::string provenance;
    if (findAafInArchives(files.value, readRange, set.jaiInit, provenance)) {
      set.loaderNotes.push_back("JAI v1 init container: " + provenance);
    }
  }
  GcSetLoadProgress report;
  report.phase = "reading disc image";
  for (const GcFileEntry& entry : files.value) {
    if (entry.directory) continue;
    if (!isGcAudioFile(lowerAscii(entry.path))) continue;
    ++report.filesTotal;
    report.bytesTotal += entry.size;
  }
  if (progress) progress(report);
  // A `.arc` that is not a RARC/Yaz0 archive is a SeqBank: held until the loop ends, then cut with the AAF's
  // sequence table (the same rule the directory loader applies).
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> rawArchives;
  for (const GcFileEntry& entry : files.value) {
    if (entry.directory) continue;
    const std::string path = lowerAscii(entry.path);
    if (!isGcAudioFile(path)) continue;
    const std::string name = baseName(std::filesystem::path(entry.path));
    std::vector<std::uint8_t> bytes;
    if (endsWith(path, ".bms")) {
      if (!readRange(entry.offset, entry.size, bytes)) continue;
      set.sequences.push_back({.name = name, .bytes = std::move(bytes)});
    } else if (endsWith(path, ".arc")) {
      if (path.find("seq") == std::string::npos) continue;  // a wave/UI archive, not the sequence archive
      if (!readRange(entry.offset, entry.size, bytes)) continue;
      auto members = readRarc(bytes);
      if (!members.ok()) {
        // NOT A RARC: a SeqBank, cut below once the disc's audio archive is known.
        rawArchives.emplace_back(name, std::move(bytes));
      } else {
        for (auto& member : members.value) {
          if (!endsWith(member.path, ".bms")) continue;
          const auto slash = member.path.find_last_of('/');
          const std::string memberName = slash == std::string::npos ? member.path : member.path.substr(slash + 1);
          set.sequences.push_back({.name = memberName, .bytes = std::move(member.bytes)});
        }
      }
    } else if (endsWith(path, ".baa")) {
      if (!set.audioArchive.empty()) {
        set.loaderNotes.push_back("additional .baa ignored: " + name);
        continue;
      }
      readRange(entry.offset, entry.size, set.audioArchive);
    } else if (endsWith(path, ".aw")) {
      if (!readRange(entry.offset, entry.size, bytes)) continue;
      set.waveArchives.push_back({.name = name, .bytes = std::move(bytes)});
    } else if (endsWith(path, ".ast") || endsWith(path, ".afc")) {
      // Streams: AST (Zelda) and the bare AFC stream (Super Mario Sunshine's title.afc, gc_stream.h).
      if (!readRange(entry.offset, entry.size, bytes)) continue;
      set.streams.push_back({.name = name, .bytes = std::move(bytes)});
    } else if (endsWith(path, ".aaf")) {
      // Already located by the discovery pass above; the file still counts towards the progress denominator.
      if (set.jaiInit.empty()) {
        if (!readRange(entry.offset, entry.size, bytes)) continue;
        set.jaiInit = std::move(bytes);
      }
    }
    ++report.filesDone;
    report.file = name;
    report.bytesDone += entry.size;
    if (progress) progress(report);
  }
  // THE SEQBANK HALF, once the disc's `.aaf` (a file, or a scene archive's member) is known.
  if (!rawArchives.empty()) {
    if (set.jaiInit.empty()) {
      for (const auto& archive : rawArchives) {
        set.loaderNotes.push_back("sequence archive " + archive.first +
                                  " is not a RARC and the disc image has no .aaf to index it");
      }
    } else {
      auto jai = parseJaiAaf(set.jaiInit);
      if (!jai.ok()) {
        for (const auto& archive : rawArchives) {
          set.loaderNotes.push_back("sequence archive " + archive.first + " did not parse: " + jai.error.detail);
        }
      } else {
        for (const auto& archive : rawArchives) {
          if (cutSeqBank(archive.first, archive.second, jai.value, set.sequences, set.loaderNotes)) continue;
          set.loaderNotes.push_back("sequence archive " + archive.first +
                                    " is not a RARC and the .aaf indexes no such sequence bank");
        }
      }
    }
  }
  std::vector<GcSequenceDocument> unique;
  for (auto& document : set.sequences) {
    const bool duplicate = std::any_of(unique.begin(), unique.end(), [&](const GcSequenceDocument& kept) {
      return kept.name == document.name && kept.bytes == document.bytes;
    });
    if (duplicate) {
      set.loaderNotes.push_back("duplicate sequence document ignored: " + document.name);
      continue;
    }
    unique.push_back(std::move(document));
  }
  set.sequences = std::move(unique);
  std::sort(set.sequences.begin(), set.sequences.end(),
            [](const GcSequenceDocument& left, const GcSequenceDocument& right) { return left.name < right.name; });
  std::sort(set.waveArchives.begin(), set.waveArchives.end(),
            [](const GcWaveArchiveBlob& left, const GcWaveArchiveBlob& right) { return left.name < right.name; });
  if (set.sequences.empty()) {
    return refuse(Code::NoSequence, "no BMS sequences found in " + imagePath.string());
  }
  if (set.audioArchive.empty() && set.jaiInit.empty()) {
    set.loaderNotes.push_back("no JAudio v2 .baa audio archive found on the disc image");
  }
  return {.value = std::move(set)};
}

}  // namespace

Result<std::vector<std::string>> listGcDiscFiles(const std::filesystem::path& imagePath) {
  auto opened = openGcDiscImage(imagePath);
  if (!opened.ok()) return {.error = opened.error};
  GcDiscImage& image = *opened.value;
  std::vector<std::uint8_t> header(0x440);
  if (!image.read(0, header)) {
    return {.error = fail(Code::Io, "could not read the disc image's boot header")};
  }
  auto geometry = readDiscGeometry(header);
  if (!geometry.ok()) return {.error = geometry.error};
  if (geometry.value.fileSystemSize < 12 || geometry.value.fileSystemSize > (64u * 1024u * 1024u) ||
      !inBoundsSize(image.size(), geometry.value.fileSystemOffset, geometry.value.fileSystemSize)) {
    return {.error = fail(Code::CorruptHeader, "the disc image's filesystem bounds are implausible")};
  }
  std::vector<std::uint8_t> fst(geometry.value.fileSystemSize);
  if (!image.read(geometry.value.fileSystemOffset, fst)) {
    return {.error = fail(Code::Io, "could not read the disc image's FST")};
  }
  auto files = parseFstTable(fst, image.size());
  if (!files.ok()) return {.error = files.error};
  std::vector<std::string> out;
  out.reserve(files.value.size());
  for (const GcFileEntry& entry : files.value) {
    if (!entry.directory) out.push_back(entry.path);
  }
  return {.value = std::move(out)};
}

Result<std::vector<std::uint8_t>> readGcDiscFile(const std::filesystem::path& imagePath,
                                                 const std::string& discPath) {
  auto opened = openGcDiscImage(imagePath);
  if (!opened.ok()) return {.error = opened.error};
  GcDiscImage& image = *opened.value;
  std::vector<std::uint8_t> header(0x440);
  if (!image.read(0, header)) return {.error = fail(Code::Io, "could not read the disc image's boot header")};
  auto geometry = readDiscGeometry(header);
  if (!geometry.ok()) return {.error = geometry.error};
  if (geometry.value.fileSystemSize < 12 || geometry.value.fileSystemSize > (64u * 1024u * 1024u) ||
      !inBoundsSize(image.size(), geometry.value.fileSystemOffset, geometry.value.fileSystemSize)) {
    return {.error = fail(Code::CorruptHeader, "the disc image's filesystem bounds are implausible")};
  }
  std::vector<std::uint8_t> fst(geometry.value.fileSystemSize);
  if (!image.read(geometry.value.fileSystemOffset, fst)) {
    return {.error = fail(Code::Io, "could not read the disc image's FST")};
  }
  auto files = parseFstTable(fst, image.size());
  if (!files.ok()) return {.error = files.error};
  const GcFileEntry* found = nullptr;
  for (const GcFileEntry& entry : files.value) {
    if (entry.directory) continue;
    if (entry.path == discPath || lowerAscii(entry.path) == lowerAscii(discPath)) {
      found = &entry;
      break;
    }
  }
  if (found == nullptr) {
    return {.error = fail(Code::Io, "not a file on the disc: " + discPath)};
  }
  std::vector<std::uint8_t> bytes(found->size);
  if (!image.read(found->offset, bytes)) return {.error = fail(Code::Io, "could not read " + discPath)};
  return {.value = std::move(bytes)};
}

Result<GcSetImage> buildSetFromDiscImageFile(const std::filesystem::path& imagePath, std::string* detail,
                                             const GcSetLoadProgressFn& progress) {
  GcSetLoadProgress opening;
  opening.phase = "opening disc image";
  if (progress) progress(opening);
  auto opened = openGcDiscImage(imagePath);
  if (!opened.ok()) {
    if (detail != nullptr) *detail = opened.error.detail;
    return {.error = opened.error};
  }
  return buildSetFromDiscImage(*opened.value, imagePath, detail, progress);
}

}  // namespace akseq::codec::gc

