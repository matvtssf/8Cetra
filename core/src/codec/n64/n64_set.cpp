// Akao Sequencer — Nintendo 64 "Audioseq" family: the set image (implementation).
//
// See n64_set.h for the wire format, the descriptor payload, the extracted-directory role table and the
// evidence references. The two halves here are deliberately small and separate:
//
//   1. THE ENVELOPE (buildSetImage / parseSetImage): a deterministic packer and a total validator for the
//      "N64S" bundle (docs/167 §167.2.8). Every refusal path checks a bound BEFORE it reads or allocates, so
//      a mutated offset table (the deliberate-break test) produces a named error rather than an over-read.
//   2. THE EXTRACTED-DIRECTORY LOADER (buildSetFromExtractedFiles): role recognition for the two games'
//      extraction layouts, then the same builder. It reads files read-only and writes nothing
//      (docs/167 §167.8.3: no temp files, no committed game data; docs/170 §2/§3 are the extraction outputs
//      whose file names this loader recognises).
//
// No game bytes live in the product: this file holds only format rules and file *names*. Everything it
// copies into a set image at run time comes from the caller's directory (or the caller's spans).

#include "akseq/codec/n64/n64_set.h"

#include "akseq/base/path_text.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

namespace akseq::codec::n64 {
namespace {

using base::pathText;

// ---- small result helpers (the same shape other core parsers use) ------------------------

template <class T>
Result<T> failResult(Code code, std::string detail, std::uint64_t offset = 0) {
  Result<T> result{};
  result.error = Error{code, std::move(detail), offset};
  return result;
}

template <class T>
Result<T> okResult(T value) {
  Result<T> result{};
  result.value = std::move(value);
  return result;
}

// ---- byte readers/writers (explicit endianness; no memcpy of structs) ---------------------

[[nodiscard]] std::size_t align4(std::size_t value) noexcept { return (value + 3u) & ~std::size_t{3u}; }

[[nodiscard]] std::size_t align16(std::size_t value) noexcept { return (value + 15u) & ~std::size_t{15u}; }

[[nodiscard]] std::uint32_t readU32LE(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

[[nodiscard]] std::uint16_t readU16LE(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset]) |
                                    (static_cast<std::uint16_t>(bytes[offset + 1]) << 8));
}

[[nodiscard]] std::uint32_t readU32BE(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
         static_cast<std::uint32_t>(bytes[offset + 3]);
}

[[nodiscard]] std::uint16_t readU16BE(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) |
                                    static_cast<std::uint16_t>(bytes[offset + 1]));
}

void writeU32LE(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFFu);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
  bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
  bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void writeU16LE(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFFu);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void writeI8(std::vector<std::uint8_t>& bytes, std::size_t offset, std::int8_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value);
}

void writeI16LE(std::vector<std::uint8_t>& bytes, std::size_t offset, std::int16_t value) {
  writeU16LE(bytes, offset, static_cast<std::uint16_t>(value));
}

// ---- enum <-> wire helpers (validated, never a blind cast) -------------------------------

[[nodiscard]] bool isKnownAbi(MmlAbiId abi) noexcept {
  switch (abi) {
    case MmlAbiId::Unknown:
    case MmlAbiId::Sm64:
    case MmlAbiId::Oot:
    case MmlAbiId::Mm:
    case MmlAbiId::Conker:
    case MmlAbiId::GoldenEye:
    case MmlAbiId::BanjoKazooie:
    case MmlAbiId::Dk64:
    case MmlAbiId::BanjoTooie: return true;
  }
  return false;
}

[[nodiscard]] std::optional<MmlAbiId> abiFromWire(std::uint32_t raw) noexcept {
  switch (raw) {
    case 0: return MmlAbiId::Unknown;
    case 1: return MmlAbiId::Sm64;
    case 2: return MmlAbiId::Oot;
    case 3: return MmlAbiId::Mm;
    case 4: return MmlAbiId::Conker;
    case 5: return MmlAbiId::GoldenEye;
    case 6: return MmlAbiId::BanjoKazooie;
    case 7: return MmlAbiId::Dk64;
    case 8: return MmlAbiId::BanjoTooie;
    default: return std::nullopt;
  }
}

[[nodiscard]] const char* abiName(MmlAbiId abi) noexcept {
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

[[nodiscard]] bool isKnownBlobKind(std::uint32_t raw) noexcept {
  return raw < kN64BlobKindCount;
}

[[nodiscard]] bool isKnownDescriptorKind(std::uint32_t raw) noexcept {
  return raw < kN64DescriptorKindCount;
}

[[nodiscard]] std::string asciiLower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(c);
    }
  }
  return out;
}

[[nodiscard]] bool equalsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
    const char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
    if (ca != cb) return false;
  }
  return true;
}

// Hex formatting for the report lines that name a code-segment offset ("code+0x102860").
[[nodiscard]] std::string hexText(std::uint64_t value) {
  static const char kDigits[] = "0123456789abcdef";
  if (value == 0) return "0x0";
  char buffer[16];
  int count = 0;
  while (value != 0) {
    buffer[count] = kDigits[value & 0xFu];
    ++count;
    value >>= 4;
  }
  std::string out = "0x";
  for (int i = count - 1; i >= 0; --i) out.push_back(buffer[i]);
  return out;
}

// ---- read-only directory helpers ---------------------------------------------------------

struct NamedEntry {
  std::string name;  // the file name relative to the listed directory (native text, UTF-8)
  std::filesystem::path path;
};

[[nodiscard]] Result<std::vector<NamedEntry>> listDirectory(const std::filesystem::path& directory) {
  std::error_code ec;
  std::filesystem::directory_iterator iterator(directory,
                                               std::filesystem::directory_options::skip_permission_denied,
                                               ec);
  if (ec) {
    return failResult<std::vector<NamedEntry>>(Code::Io,
                                               "cannot list " + pathText(directory) + ": " + ec.message());
  }
  std::vector<NamedEntry> entries;
  for (const std::filesystem::directory_entry& entry : iterator) {
    entries.push_back(NamedEntry{pathText(entry.path().filename()), entry.path()});
  }
  std::sort(entries.begin(), entries.end(),
            [](const NamedEntry& a, const NamedEntry& b) { return a.name < b.name; });
  return okResult(std::move(entries));
}

[[nodiscard]] bool isDirectory(const std::filesystem::path& path) {
  std::error_code ec;
  const bool result = std::filesystem::is_directory(path, ec);
  return !ec && result;
}

// Find a child by any of `wanted` (ASCII-case-insensitive), optionally requiring a directory. The listing is
// sorted, so the choice is deterministic; on a case-insensitive file system a duplicated role name is
// impossible, and on a case-sensitive one the lowest name wins.
[[nodiscard]] std::optional<std::filesystem::path> findChild(
    const std::vector<NamedEntry>& entries, std::initializer_list<std::string_view> wanted,
    bool wantDirectory) {
  for (const NamedEntry& entry : entries) {
    for (const std::string_view name : wanted) {
      if (!equalsIgnoreCase(entry.name, name)) continue;
      std::error_code ec;
      const bool isDir = std::filesystem::is_directory(entry.path, ec);
      if (ec) continue;
      if (isDir == wantDirectory) return entry.path;
    }
  }
  return std::nullopt;
}

[[nodiscard]] Result<std::vector<std::uint8_t>> readWholeFile(const std::filesystem::path& path) {
  std::error_code ec;
  const std::uintmax_t fileSize = std::filesystem::file_size(path, ec);
  if (ec) {
    return failResult<std::vector<std::uint8_t>>(Code::Io,
                                                 "cannot size " + pathText(path) + ": " + ec.message());
  }
  if (fileSize > kN64SetMaxBytes) {
    return failResult<std::vector<std::uint8_t>>(
        Code::Io, "file exceeds the set-image size cap (" + std::to_string(kN64SetMaxBytes) + " bytes): " +
                      pathText(path));
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) return failResult<std::vector<std::uint8_t>>(Code::Io, "cannot open " + pathText(path));
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(fileSize));
  if (fileSize > 0 &&
      !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(fileSize))) {
    return failResult<std::vector<std::uint8_t>>(Code::Io, "short read on " + pathText(path));
  }
  return okResult(std::move(bytes));
}

// ---- descriptor records ------------------------------------------------------------------

[[nodiscard]] N64DescriptorEntry readAudioTableEntry(std::span<const std::uint8_t> bytes, std::size_t offset) {
  N64DescriptorEntry entry{};
  entry.romAddr = readU32BE(bytes, offset);
  entry.size = readU32BE(bytes, offset + 4);
  entry.medium = static_cast<std::int8_t>(bytes[offset + 8]);
  entry.cachePolicy = static_cast<std::int8_t>(bytes[offset + 9]);
  entry.shortData1 = static_cast<std::int16_t>(readU16BE(bytes, offset + 10));
  entry.shortData2 = static_cast<std::int16_t>(readU16BE(bytes, offset + 12));
  entry.shortData3 = static_cast<std::int16_t>(readU16BE(bytes, offset + 14));
  return entry;
}

[[nodiscard]] std::size_t descriptorEntryOffset(std::span<const N64DescriptorTable> tables,
                                                std::size_t tableIndex, std::size_t entryIndex) {
  std::size_t offset = kN64AudioTablesHeaderBytes +
                       kN64AudioTablesTableRecordBytes * static_cast<std::uint32_t>(tables.size());
  for (std::size_t i = 0; i < tableIndex; ++i) {
    offset += static_cast<std::size_t>(tables[i].entries.size()) * sizeof(N64DescriptorEntry);
  }
  offset += entryIndex * sizeof(N64DescriptorEntry);
  return offset;
}

}  // namespace

// ---- public: names -----------------------------------------------------------------------

const char* n64BlobKindName(N64BlobKind kind) noexcept {
  switch (kind) {
    case N64BlobKind::AudioTables: return "AudioTables";
    case N64BlobKind::Sequence: return "Sequence";
    case N64BlobKind::Soundfont: return "Soundfont";
    case N64BlobKind::SampleBank: return "SampleBank";
    case N64BlobKind::SfxTable: return "SfxTable";
    case N64BlobKind::EngineTable: return "EngineTable";
    case N64BlobKind::ConkerControl: return "ConkerControl";
    case N64BlobKind::ConkerMp3: return "ConkerMp3";
  }
  return "Unknown";
}

const char* n64DescriptorKindName(N64DescriptorKind kind) noexcept {
  switch (kind) {
    case N64DescriptorKind::SoundfontTable: return "SoundfontTable";
    case N64DescriptorKind::SequenceTable: return "SequenceTable";
    case N64DescriptorKind::SampleBankTable: return "SampleBankTable";
    case N64DescriptorKind::SequenceFontList: return "SequenceFontList";
    case N64DescriptorKind::Sm64CtlTable: return "Sm64CtlTable";
    case N64DescriptorKind::Sm64TblTable: return "Sm64TblTable";
    case N64DescriptorKind::Sm64SequenceTable: return "Sm64SequenceTable";
    case N64DescriptorKind::Sm64BankSets: return "Sm64BankSets";
  }
  return "Unknown";
}

// ---- public: N64SetImage accessors -------------------------------------------------------

std::span<const std::uint8_t> N64SetImage::blob(N64BlobKind kind, int index) const {
  if (index < 0) return {};
  int seen = 0;
  for (const N64SetBlob& blobDesc : blobs) {
    if (blobDesc.kind != kind) continue;
    if (seen == index) {
      // The bounds are re-checked against `bytes` here as well, so a hand-edited `blobs` vector can never
      // make the accessor read outside the image (defence in depth for the bounds-checked accessor).
      if (blobDesc.offset > bytes.size() || blobDesc.size > bytes.size() - blobDesc.offset) return {};
      return std::span<const std::uint8_t>(bytes).subspan(blobDesc.offset, blobDesc.size);
    }
    ++seen;
  }
  return {};
}

std::size_t N64SetImage::blobCount(N64BlobKind kind) const {
  std::size_t count = 0;
  for (const N64SetBlob& blobDesc : blobs) {
    if (blobDesc.kind == kind) ++count;
  }
  return count;
}

// ---- public: buildSetImage ---------------------------------------------------------------

Result<N64SetImage> buildSetImage(std::span<const N64SetInput> inputs, MmlAbiId abiHint,
                                  std::string sourceName, std::string locatorNote) {
  if (!isKnownAbi(abiHint)) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   std::string("abi hint is not a known MmlAbiId: ") +
                                       std::to_string(static_cast<unsigned>(abiHint)));
  }
  if (inputs.size() > kN64SetMaxBlobs) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "set image carries " + std::to_string(inputs.size()) +
                                       " blobs (cap " + std::to_string(kN64SetMaxBlobs) + ")");
  }

  // Validate the inputs and put them in the canonical order: blob kind value first, caller order inside a
  // kind (the documented determinism rule).
  std::vector<std::uint32_t> order(inputs.size());
  for (std::size_t i = 0; i < inputs.size(); ++i) order[i] = static_cast<std::uint32_t>(i);
  const auto kindRank = [&inputs](std::uint32_t index) {
    return static_cast<std::uint32_t>(inputs[index].kind);
  };
  for (const N64SetInput& input : inputs) {
    if (!isKnownBlobKind(static_cast<std::uint32_t>(input.kind))) {
      return failResult<N64SetImage>(Code::CorruptHeader, "input has an unknown blob kind");
    }
  }
  std::stable_sort(order.begin(), order.end(), [&kindRank](std::uint32_t a, std::uint32_t b) {
    return kindRank(a) < kindRank(b);
  });

  std::uint64_t total = kN64SetHeaderBytes + kN64SetBlobRecordBytes * static_cast<std::uint64_t>(inputs.size());
  std::vector<std::uint32_t> payloadOffsets(inputs.size(), 0);
  for (const std::uint32_t index : order) {
    const N64SetInput& input = inputs[index];
    total = align4(static_cast<std::size_t>(total));
    if (total > kN64SetMaxBytes) {
      return failResult<N64SetImage>(Code::CorruptHeader,
                                     "set image exceeds the size cap (" + std::to_string(kN64SetMaxBytes) +
                                         " bytes)");
    }
    payloadOffsets[index] = static_cast<std::uint32_t>(total);
    total += input.bytes.size();
  }
  if (total > kN64SetMaxBytes) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "set image exceeds the size cap (" + std::to_string(kN64SetMaxBytes) +
                                       " bytes)");
  }

  N64SetImage image;
  image.bytes.assign(static_cast<std::size_t>(total), 0u);
  image.abiHint = abiHint;
  image.flags = 0;
  // A REBUILT-FROM-USF BANK has a shape of its own: the ConkerControl graph plus its VADPCM store and no
  // external B1 blob. That is the plain-offset SDK layout the rebuild emits, so the pointer vocabulary is
  // derived from the blobs themselves and survives the bytes (the wire flags field is reserved).
  {
    bool control = false;
    bool samples = false;
    bool external = false;
    for (const N64SetInput& input : inputs) {
      control = control || input.kind == N64BlobKind::ConkerControl;
      samples = samples || input.kind == N64BlobKind::SampleBank;
      external = external || input.kind == N64BlobKind::Soundfont;
    }
    if (abiHint == MmlAbiId::Conker && control && samples && !external) image.compactBankPointers = 2;
  }
  image.sourceName = std::move(sourceName);
  image.locatorNote = std::move(locatorNote);

  writeU32LE(image.bytes, 0, kN64SetMagic);
  writeU32LE(image.bytes, 4, kN64SetVersion);
  writeU32LE(image.bytes, 8, static_cast<std::uint32_t>(inputs.size()));
  writeU32LE(image.bytes, 12, static_cast<std::uint32_t>(abiHint));
  writeU32LE(image.bytes, 16, 0u);  // flags

  image.blobs.reserve(inputs.size());
  std::size_t recordOffset = kN64SetHeaderBytes;
  for (const std::uint32_t index : order) {
    const N64SetInput& input = inputs[index];
    writeU32LE(image.bytes, recordOffset, static_cast<std::uint32_t>(input.kind));
    writeU32LE(image.bytes, recordOffset + 4, payloadOffsets[index]);
    writeU32LE(image.bytes, recordOffset + 8, static_cast<std::uint32_t>(input.bytes.size()));
    writeU32LE(image.bytes, recordOffset + 12, 0u);  // reserved
    std::copy(input.bytes.begin(), input.bytes.end(),
              image.bytes.begin() + static_cast<std::ptrdiff_t>(payloadOffsets[index]));
    image.blobs.push_back(N64SetBlob{input.kind, payloadOffsets[index],
                                     static_cast<std::uint32_t>(input.bytes.size()), input.name});
    recordOffset += kN64SetBlobRecordBytes;
  }
  return okResult(std::move(image));
}

// ---- public: parseSetImage ---------------------------------------------------------------

Result<N64SetImage> parseSetImage(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kN64SetHeaderBytes) {
    return failResult<N64SetImage>(Code::TooSmall,
                                   "set image is " + std::to_string(bytes.size()) +
                                       " bytes, shorter than the 20-byte header",
                                   bytes.size());
  }
  if (bytes.size() > kN64SetMaxBytes) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "set image exceeds the size cap (" + std::to_string(kN64SetMaxBytes) +
                                       " bytes)");
  }
  if (readU32LE(bytes, 0) != kN64SetMagic) {
    return failResult<N64SetImage>(Code::BadSignature, "not an N64 set image (the \"N64S\" magic is missing)", 0);
  }
  const std::uint32_t version = readU32LE(bytes, 4);
  if (version != kN64SetVersion) {
    return failResult<N64SetImage>(Code::UnsupportedVersion,
                                   "set image version " + std::to_string(version) + " (this build knows " +
                                       std::to_string(kN64SetVersion) + ")",
                                   4);
  }
  const std::uint32_t blobCount = readU32LE(bytes, 8);
  if (blobCount > kN64SetMaxBlobs ||
      static_cast<std::uint64_t>(kN64SetHeaderBytes) + kN64SetBlobRecordBytes * blobCount > bytes.size()) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "blob table out of range: " + std::to_string(blobCount) +
                                       " records do not fit the image",
                                   8);
  }
  const std::optional<MmlAbiId> abiHint = abiFromWire(readU32LE(bytes, 12));
  if (!abiHint.has_value()) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "unknown abi hint " + std::to_string(readU32LE(bytes, 12)) +
                                       " (known: 0 unknown, 1 sm64, 2 oot, 3 mm)",
                                   12);
  }
  const std::uint32_t flags = readU32LE(bytes, 16);
  if (flags != 0) {
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "unknown set-image flags 0x" + std::to_string(flags) +
                                       " (version 1 defines none)",
                                   16);
  }

  const std::size_t tableEnd =
      kN64SetHeaderBytes + kN64SetBlobRecordBytes * static_cast<std::size_t>(blobCount);
  std::vector<N64SetBlob> blobs;
  blobs.reserve(blobCount);
  for (std::uint32_t i = 0; i < blobCount; ++i) {
    const std::size_t record = kN64SetHeaderBytes + kN64SetBlobRecordBytes * static_cast<std::size_t>(i);
    const std::uint32_t kindRaw = readU32LE(bytes, record);
    const std::uint32_t offset = readU32LE(bytes, record + 4);
    const std::uint32_t size = readU32LE(bytes, record + 8);
    const std::uint32_t reserved = readU32LE(bytes, record + 12);
    if (!isKnownBlobKind(kindRaw)) {
      return failResult<N64SetImage>(Code::CorruptHeader,
                                     "blob " + std::to_string(i) + " has unknown kind " +
                                         std::to_string(kindRaw),
                                     record);
    }
    if (reserved != 0) {
      return failResult<N64SetImage>(Code::CorruptHeader,
                                     "blob " + std::to_string(i) + " reserved field is not 0",
                                     record + 12);
    }
    if ((offset % 4u) != 0u) {
      return failResult<N64SetImage>(Code::CorruptHeader,
                                     "blob " + std::to_string(i) + " offset " + std::to_string(offset) +
                                         " is not 4-byte aligned",
                                     record + 4);
    }
    if (offset < tableEnd) {
      return failResult<N64SetImage>(Code::CorruptHeader,
                                     "blob " + std::to_string(i) + " offset " + std::to_string(offset) +
                                         " overlaps the header/blob table (payloads start at " +
                                         std::to_string(tableEnd) + ")",
                                     record + 4);
    }
    if (static_cast<std::uint64_t>(offset) + size > bytes.size()) {
      return failResult<N64SetImage>(Code::CorruptHeader,
                                     "blob " + std::to_string(i) + " is truncated: offset " +
                                         std::to_string(offset) + " size " + std::to_string(size) +
                                         " beyond image size " + std::to_string(bytes.size()),
                                     record + 8);
    }
    blobs.push_back(
        N64SetBlob{static_cast<N64BlobKind>(kindRaw), offset, size, std::string()});
  }

  // Overlap check: sort by offset and compare each payload with the furthest end seen so far. Done on the
  // validated [offset, offset+size) ranges only, so the arithmetic above cannot overflow.
  std::vector<std::uint32_t> byOffset(blobs.size());
  for (std::size_t i = 0; i < blobs.size(); ++i) byOffset[i] = static_cast<std::uint32_t>(i);
  std::stable_sort(byOffset.begin(), byOffset.end(),
                   [&blobs](std::uint32_t a, std::uint32_t b) { return blobs[a].offset < blobs[b].offset; });
  std::uint64_t furthestEnd = 0;
  std::size_t furthestBlob = 0;
  bool haveEnd = false;
  for (const std::uint32_t index : byOffset) {
    const N64SetBlob& blobDesc = blobs[index];
    if (blobDesc.size == 0) continue;
    if (haveEnd && static_cast<std::uint64_t>(blobDesc.offset) < furthestEnd) {
      return failResult<N64SetImage>(
          Code::CorruptHeader,
          "blob " + std::to_string(furthestBlob) + " and blob " + std::to_string(index) +
              " overlap (the former ends at " + std::to_string(furthestEnd) + ", the latter starts at " +
              std::to_string(blobDesc.offset) + ")",
          blobDesc.offset);
    }
    furthestEnd = static_cast<std::uint64_t>(blobDesc.offset) + blobDesc.size;
    furthestBlob = index;
    haveEnd = true;
  }

  bool hasSequence = false;
  for (const N64SetBlob& blobDesc : blobs) {
    if (blobDesc.kind == N64BlobKind::Sequence) hasSequence = true;
  }
  if (!hasSequence) {
    return failResult<N64SetImage>(Code::NoSequence,
                                   "set image carries no Sequence blob (an importer cannot work)");
  }

  N64SetImage image;
  image.bytes.assign(bytes.begin(), bytes.end());
  image.abiHint = *abiHint;
  image.flags = 0;
  image.blobs = std::move(blobs);
  if (image.abiHint == MmlAbiId::Conker && image.blobCount(N64BlobKind::ConkerControl) > 0 &&
      image.blobCount(N64BlobKind::SampleBank) > 0 && image.blobCount(N64BlobKind::Soundfont) == 0) {
    image.compactBankPointers = 2;  // the rebuilt-from-USF shape (see buildSetImage)
  }
  image.locatorNote = "parsed set image: " + std::to_string(blobCount) + " blob(s), " +
                      std::to_string(bytes.size()) + " bytes";
  return okResult(std::move(image));
}

// ---- public: AudioTables descriptor payload ---------------------------------------------

Result<std::vector<std::uint8_t>> serializeAudioTables(std::span<const N64DescriptorTable> tables,
                                                       MmlAbiId abiHint) {
  if (!isKnownAbi(abiHint)) {
    return failResult<std::vector<std::uint8_t>>(Code::CorruptHeader, "descriptor payload abi hint is invalid");
  }
  if (tables.size() > kN64AudioTablesMaxTables) {
    return failResult<std::vector<std::uint8_t>>(Code::CorruptHeader,
                                                 "descriptor payload carries " + std::to_string(tables.size()) +
                                                     " tables (cap " +
                                                     std::to_string(kN64AudioTablesMaxTables) + ")");
  }
  std::uint64_t total = kN64AudioTablesHeaderBytes +
                        kN64AudioTablesTableRecordBytes * static_cast<std::uint64_t>(tables.size());
  for (const N64DescriptorTable& table : tables) {
    if (!isKnownDescriptorKind(static_cast<std::uint32_t>(table.kind))) {
      return failResult<std::vector<std::uint8_t>>(Code::CorruptHeader,
                                                   "descriptor table has an unknown kind");
    }
    if (table.entries.size() > kN64AudioTablesMaxEntries) {
      return failResult<std::vector<std::uint8_t>>(Code::CorruptHeader,
                                                   "descriptor table carries " +
                                                       std::to_string(table.entries.size()) +
                                                       " entries (cap " +
                                                       std::to_string(kN64AudioTablesMaxEntries) + ")");
    }
    total += static_cast<std::uint64_t>(table.entries.size()) * sizeof(N64DescriptorEntry);
    total += table.aux.size();
    if (total > kN64SetMaxBytes) {
      return failResult<std::vector<std::uint8_t>>(Code::CorruptHeader,
                                                   "descriptor payload exceeds the set-image size cap");
    }
  }

  std::vector<std::uint8_t> payload(static_cast<std::size_t>(total), 0u);
  payload[0] = 'N';
  payload[1] = '6';
  payload[2] = '4';
  payload[3] = 'D';
  writeU32LE(payload, 4, kN64AudioTablesVersion);
  writeU32LE(payload, 8, static_cast<std::uint32_t>(abiHint));
  writeU32LE(payload, 12, static_cast<std::uint32_t>(tables.size()));

  std::size_t cursor =
      kN64AudioTablesHeaderBytes + kN64AudioTablesTableRecordBytes * tables.size();
  std::size_t recordOffset = kN64AudioTablesHeaderBytes;
  for (const N64DescriptorTable& table : tables) {
    const std::uint32_t entryOffset = table.entries.empty() ? 0u : static_cast<std::uint32_t>(cursor);
    cursor += table.entries.size() * sizeof(N64DescriptorEntry);
    const std::uint32_t auxOffset = table.aux.empty() ? 0u : static_cast<std::uint32_t>(cursor);
    cursor += table.aux.size();
    writeU32LE(payload, recordOffset, static_cast<std::uint32_t>(table.kind));
    writeU32LE(payload, recordOffset + 4, static_cast<std::uint32_t>(table.entries.size()));
    writeU32LE(payload, recordOffset + 8, entryOffset);
    writeU32LE(payload, recordOffset + 12, auxOffset);
    writeU32LE(payload, recordOffset + 16, static_cast<std::uint32_t>(table.aux.size()));
    writeU32LE(payload, recordOffset + 20, 0u);
    recordOffset += kN64AudioTablesTableRecordBytes;
  }
  for (std::size_t tableIndex = 0; tableIndex < tables.size(); ++tableIndex) {
    const N64DescriptorTable& table = tables[tableIndex];
    for (std::size_t entryIndex = 0; entryIndex < table.entries.size(); ++entryIndex) {
      const N64DescriptorEntry& entry = table.entries[entryIndex];
      const std::size_t offset = descriptorEntryOffset(tables, tableIndex, entryIndex);
      writeU32LE(payload, offset, entry.romAddr);
      writeU32LE(payload, offset + 4, entry.size);
      writeI8(payload, offset + 8, entry.medium);
      writeI8(payload, offset + 9, entry.cachePolicy);
      writeI16LE(payload, offset + 10, entry.shortData1);
      writeI16LE(payload, offset + 12, entry.shortData2);
      writeI16LE(payload, offset + 14, entry.shortData3);
    }
  }
  cursor = kN64AudioTablesHeaderBytes + kN64AudioTablesTableRecordBytes * tables.size();
  for (const N64DescriptorTable& table : tables) {
    cursor += table.entries.size() * sizeof(N64DescriptorEntry);
    if (!table.aux.empty()) {
      std::copy(table.aux.begin(), table.aux.end(),
                payload.begin() + static_cast<std::ptrdiff_t>(cursor));
      cursor += table.aux.size();
    }
  }
  return okResult(std::move(payload));
}

Result<std::vector<N64DescriptorTable>> parseAudioTables(std::span<const std::uint8_t> payload) {
  if (payload.size() < kN64AudioTablesHeaderBytes) {
    return failResult<std::vector<N64DescriptorTable>>(
        Code::TooSmall, "descriptor payload is shorter than its 16-byte header", payload.size());
  }
  if (payload[0] != 'N' || payload[1] != '6' || payload[2] != '4' || payload[3] != 'D') {
    return failResult<std::vector<N64DescriptorTable>>(
        Code::BadSignature, "not an AudioTables descriptor payload (the \"N64D\" magic is missing)", 0);
  }
  const std::uint32_t version = readU32LE(payload, 4);
  if (version != kN64AudioTablesVersion) {
    return failResult<std::vector<N64DescriptorTable>>(
        Code::UnsupportedVersion,
        "descriptor payload version " + std::to_string(version) + " (this build knows " +
            std::to_string(kN64AudioTablesVersion) + ")",
        4);
  }
  if (!abiFromWire(readU32LE(payload, 8)).has_value()) {
    return failResult<std::vector<N64DescriptorTable>>(
        Code::CorruptHeader,
        "descriptor payload abi hint " + std::to_string(readU32LE(payload, 8)) + " is not a known MmlAbiId", 8);
  }
  const std::uint32_t tableCount = readU32LE(payload, 12);
  if (tableCount > kN64AudioTablesMaxTables ||
      static_cast<std::uint64_t>(kN64AudioTablesHeaderBytes) +
              kN64AudioTablesTableRecordBytes * static_cast<std::uint64_t>(tableCount) >
          payload.size()) {
    return failResult<std::vector<N64DescriptorTable>>(
        Code::CorruptHeader,
        "descriptor table records out of range: " + std::to_string(tableCount) + " tables", 12);
  }

  struct RawTable {
    std::uint32_t kind = 0;
    std::uint32_t entryCount = 0;
    std::uint32_t entryOffset = 0;
    std::uint32_t auxOffset = 0;
    std::uint32_t auxSize = 0;
  };
  const std::size_t arraysStart =
      kN64AudioTablesHeaderBytes + kN64AudioTablesTableRecordBytes * static_cast<std::size_t>(tableCount);
  std::vector<RawTable> raw(tableCount);
  std::vector<std::pair<std::size_t, std::size_t>> ranges;  // (begin, end) of every non-empty array
  for (std::uint32_t i = 0; i < tableCount; ++i) {
    const std::size_t record = kN64AudioTablesHeaderBytes + kN64AudioTablesTableRecordBytes * static_cast<std::size_t>(i);
    RawTable& table = raw[i];
    table.kind = readU32LE(payload, record);
    table.entryCount = readU32LE(payload, record + 4);
    table.entryOffset = readU32LE(payload, record + 8);
    table.auxOffset = readU32LE(payload, record + 12);
    table.auxSize = readU32LE(payload, record + 16);
    if (readU32LE(payload, record + 20) != 0) {
      return failResult<std::vector<N64DescriptorTable>>(
          Code::CorruptHeader, "descriptor table " + std::to_string(i) + " reserved field is not 0",
          record + 20);
    }
    if (!isKnownDescriptorKind(table.kind)) {
      return failResult<std::vector<N64DescriptorTable>>(
          Code::CorruptHeader,
          "descriptor table " + std::to_string(i) + " has unknown kind " + std::to_string(table.kind),
          record);
    }
    if (table.entryCount > kN64AudioTablesMaxEntries) {
      return failResult<std::vector<N64DescriptorTable>>(
          Code::CorruptHeader,
          "descriptor table " + std::to_string(i) + " carries " + std::to_string(table.entryCount) +
              " entries (cap " + std::to_string(kN64AudioTablesMaxEntries) + ")",
          record + 4);
    }
    if (table.entryCount != 0) {
      const std::uint64_t begin = table.entryOffset;
      const std::uint64_t end = begin + static_cast<std::uint64_t>(table.entryCount) * sizeof(N64DescriptorEntry);
      if (begin < arraysStart || end > payload.size()) {
        return failResult<std::vector<N64DescriptorTable>>(
            Code::CorruptHeader,
            "descriptor table " + std::to_string(i) + " entry array outside the payload", record + 8);
      }
      ranges.emplace_back(static_cast<std::size_t>(begin), static_cast<std::size_t>(end));
    }
    if (table.auxSize != 0) {
      const std::uint64_t begin = table.auxOffset;
      const std::uint64_t end = begin + table.auxSize;
      if (begin < arraysStart || end > payload.size()) {
        return failResult<std::vector<N64DescriptorTable>>(
            Code::CorruptHeader,
            "descriptor table " + std::to_string(i) + " aux array outside the payload", record + 12);
      }
      ranges.emplace_back(static_cast<std::size_t>(begin), static_cast<std::size_t>(end));
    }
  }
  std::sort(ranges.begin(), ranges.end());
  for (std::size_t i = 1; i < ranges.size(); ++i) {
    if (ranges[i].first < ranges[i - 1].second) {
      return failResult<std::vector<N64DescriptorTable>>(
          Code::CorruptHeader, "descriptor payload arrays overlap (offsets " +
                                   std::to_string(ranges[i - 1].first) + " and " +
                                   std::to_string(ranges[i].first) + ")");
    }
  }

  std::vector<N64DescriptorTable> tables;
  tables.reserve(tableCount);
  for (const RawTable& table : raw) {
    N64DescriptorTable out;
    out.kind = static_cast<N64DescriptorKind>(table.kind);
    out.entries.resize(table.entryCount);
    for (std::uint32_t i = 0; i < table.entryCount; ++i) {
      const std::size_t offset = table.entryOffset + sizeof(N64DescriptorEntry) * static_cast<std::size_t>(i);
      N64DescriptorEntry& entry = out.entries[i];
      entry.romAddr = readU32LE(payload, offset);
      entry.size = readU32LE(payload, offset + 4);
      entry.medium = static_cast<std::int8_t>(payload[offset + 8]);
      entry.cachePolicy = static_cast<std::int8_t>(payload[offset + 9]);
      entry.shortData1 = static_cast<std::int16_t>(readU16LE(payload, offset + 10));
      entry.shortData2 = static_cast<std::int16_t>(readU16LE(payload, offset + 12));
      entry.shortData3 = static_cast<std::int16_t>(readU16LE(payload, offset + 14));
    }
    if (table.auxSize != 0) {
      out.aux.assign(payload.begin() + static_cast<std::ptrdiff_t>(table.auxOffset),
                     payload.begin() + static_cast<std::ptrdiff_t>(table.auxOffset + table.auxSize));
    }
    tables.push_back(std::move(out));
  }
  return okResult(std::move(tables));
}

// ---- extracted-directory loader ----------------------------------------------------------

namespace {

struct LoaderReport {
  std::vector<std::string> lines;   // deterministic "key=value" report lines
  std::vector<std::string> notes;   // tolerant decisions / deviations

  void line(std::string text) { lines.push_back(std::move(text)); }
  void note(std::string text) { notes.push_back(std::move(text)); }

  [[nodiscard]] std::string text() const {
    std::string out;
    for (const std::string& l : lines) {
      out += l;
      out += '\n';
    }
    for (const std::string& n : notes) {
      out += "note=";
      out += n;
      out += '\n';
    }
    return out;
  }
};

[[nodiscard]] std::string directoryLabel(const std::filesystem::path& directory) {
  const std::string name = pathText(directory.filename());
  return name.empty() ? std::string("extracted set") : name;
}

// A Zelda64 AudioTable discovered in the code segment: its record offset/count and which segment it tiles.
struct ZeldaTable {
  std::size_t codeOffset = 0;
  std::uint32_t count = 0;
  std::uint32_t entriesSum = 0;
  int segment = -1;  // 0 = Audiobank (soundfonts), 1 = Audioseq (sequences), 2 = Audiotable (sample banks)
};

constexpr int kBankSegment = 0;
constexpr int kSeqSegment = 1;
constexpr int kTableSegment = 2;

// Discover the three Zelda64 AudioTables by their exact tiling of the three data segments (docs/166 §3):
// the soundfont table's record sizes sum to the Audiobank size, the sequence table's to the Audioseq size,
// the sample-bank table's to the Audiotable size — and each table's real records are contiguous from 0. That
// is a version-independent rule: it needs no symbol addresses and no per-version table count.
Result<std::vector<ZeldaTable>> discoverZeldaTables(std::span<const std::uint8_t> code,
                                                    std::uint32_t bankSize, std::uint32_t seqSize,
                                                    std::uint32_t tableSize, LoaderReport* report) {
  std::vector<std::uint32_t> sizes = {bankSize, seqSize, tableSize};
  std::vector<std::optional<ZeldaTable>> found(3);
  for (std::size_t offset = 0; offset + 16u <= code.size(); offset += 4) {
    const std::uint32_t count = readU16BE(code, offset);
    if (count == 0 || count > 4096u) continue;
    if (readU16BE(code, offset + 2) != 0u) continue;                 // unkMediumParam
    if (readU32BE(code, offset + 4) != 0u) continue;                 // romAddr (0 in the retail ROM)
    if (readU32BE(code, offset + 8) != 0u) continue;                 // pad[0]
    if (readU32BE(code, offset + 12) != 0u) continue;                // pad[1]
    const std::uint64_t tableEnd = static_cast<std::uint64_t>(offset) + 16u + 16u * count;
    if (tableEnd > code.size()) continue;
    // Every record must be a cart-medium AudioTableEntry, and the real records must be contiguous from 0.
    bool plausible = true;
    std::uint32_t sum = 0;
    std::uint32_t run = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t record = offset + 16 + 16u * static_cast<std::size_t>(i);
      if (static_cast<std::int8_t>(code[record + 8]) != 2) {  // MEDIUM_CART
        plausible = false;
        break;
      }
      const std::uint32_t romAddr = readU32BE(code, record);
      const std::uint32_t size = readU32BE(code, record + 4);
      if (size == 0) continue;  // a size-0 entry is a "pointer to another entry" (its romAddr is an index)
      if (romAddr != run) {
        plausible = false;
        break;
      }
      run += size;
      sum += size;
    }
    if (!plausible) continue;
    int segment = -1;
    for (int candidate = 0; candidate < 3; ++candidate) {
      if (sum == sizes[static_cast<std::size_t>(candidate)]) {
        segment = candidate;
        break;
      }
    }
    if (segment < 0) continue;
    if (found[static_cast<std::size_t>(segment)].has_value()) {
      const ZeldaTable& previous = *found[static_cast<std::size_t>(segment)];
      return failResult<std::vector<ZeldaTable>>(
          Code::CorruptHeader,
          std::string("ambiguous AudioTable discovery: two tables tile ") +
              (segment == kBankSegment ? "Audiobank" : segment == kSeqSegment ? "Audioseq" : "Audiotable") +
              " (code+" + hexText(previous.codeOffset) + ", code+" + hexText(offset) + ")");
    }
    ZeldaTable table;
    table.codeOffset = offset;
    table.count = count;
    table.entriesSum = sum;
    table.segment = segment;
    found[static_cast<std::size_t>(segment)] = table;
  }
  std::vector<ZeldaTable> tables;
  for (int segment = 0; segment < 3; ++segment) {
    if (!found[static_cast<std::size_t>(segment)].has_value()) {
      return failResult<std::vector<ZeldaTable>>(
          Code::BadSignature,
          "segments/code does not contain all three Zelda64 AudioTables by exact tiling: missing " +
              std::string(segment == kBankSegment ? "the soundfont table (Audiobank)"
                          : segment == kSeqSegment ? "the sequence table (Audioseq)"
                                                   : "the sample-bank table (Audiotable)"));
    }
    tables.push_back(*found[static_cast<std::size_t>(segment)]);
  }
  if (report != nullptr) {
    report->line("audio_tables=discovered by exact segment tiling: soundfont code+" +
                 hexText(tables[0].codeOffset) + " [" + std::to_string(tables[0].count) +
                 "], sequence code+" + hexText(tables[1].codeOffset) + " [" +
                 std::to_string(tables[1].count) + "], samplebank code+" +
                 hexText(tables[2].codeOffset) + " [" + std::to_string(tables[2].count) + "]");
  }
  return okResult(std::move(tables));
}

// The flat per-sequence font list sits between the soundfont table's end and the sequence table's start in
// the code segment (docs/166 §3.4); validate its structure for `sequenceCount` ids of `fontCount` fonts.
[[nodiscard]] bool validSequenceFontList(std::span<const std::uint8_t> list, std::uint32_t sequenceCount,
                                         std::uint32_t fontCount) {
  if (list.size() % 2u != 0u || list.empty()) return false;
  if (static_cast<std::uint64_t>(sequenceCount) * 2u > list.size()) return false;
  for (std::uint32_t i = 0; i < sequenceCount; ++i) {
    const std::uint32_t offset = readU16BE(list, 2u * static_cast<std::size_t>(i));
    if (offset + 1u > list.size()) return false;
    const std::uint32_t count = list[offset];
    if (static_cast<std::uint64_t>(offset) + 1u + count > list.size()) return false;
    for (std::uint32_t k = 0; k < count; ++k) {
      if (list[offset + 1u + k] >= fontCount) return false;
    }
  }
  return true;
}

[[nodiscard]] std::vector<N64DescriptorTable> buildZeldaDescriptorTables(
    std::span<const std::uint8_t> code, const std::vector<ZeldaTable>& discovered,
    std::span<const std::uint8_t> extractedFontList, LoaderReport* report) {
  std::vector<N64DescriptorTable> tables;
  const auto segmentTable = [&discovered](int segment) -> const ZeldaTable& {
    return discovered[static_cast<std::size_t>(segment)];
  };
  for (int segment = 0; segment < 3; ++segment) {
    const ZeldaTable& source = segmentTable(segment);
    N64DescriptorTable table;
    table.kind = segment == kBankSegment ? N64DescriptorKind::SoundfontTable
                 : segment == kSeqSegment ? N64DescriptorKind::SequenceTable
                                          : N64DescriptorKind::SampleBankTable;
    table.entries.reserve(source.count);
    for (std::uint32_t i = 0; i < source.count; ++i) {
      table.entries.push_back(
          readAudioTableEntry(code, source.codeOffset + 16u + 16u * static_cast<std::size_t>(i)));
    }
    tables.push_back(std::move(table));
  }

  // gSequenceFontTable: the extracted file is authoritative when it is present and structurally valid;
  // otherwise derive it from the code gap and validate the same way. Absent/unvalidatable => omit and note
  // (an importer can still resolve fonts from the AudioTables; this is a tolerant-loader note, not a refusal).
  const ZeldaTable& bankTable = segmentTable(kBankSegment);
  const ZeldaTable& sequenceTable = segmentTable(kSeqSegment);
  const std::size_t soundfontTableEnd =
      bankTable.codeOffset + 16u + 16u * static_cast<std::size_t>(bankTable.count);
  std::vector<std::uint8_t> fontList;
  bool haveFontList = false;
  if (!extractedFontList.empty()) {
    fontList.assign(extractedFontList.begin(), extractedFontList.end());
    if (validSequenceFontList(std::span<const std::uint8_t>(fontList), sequenceTable.count, bankTable.count)) {
      haveFontList = true;
      report->line("sequence_font_table=segments/sequence_font_table.bin (" +
                   std::to_string(fontList.size()) + " bytes)");
    } else {
      report->note("segments/sequence_font_table.bin does not validate as a font list; falling back to the "
                   "code gap");
      fontList.clear();
    }
  }
  if (!haveFontList && soundfontTableEnd <= sequenceTable.codeOffset &&
      sequenceTable.codeOffset - soundfontTableEnd <= 4096u) {
    std::vector<std::uint8_t> candidate(code.begin() + static_cast<std::ptrdiff_t>(soundfontTableEnd),
                                        code.begin() + static_cast<std::ptrdiff_t>(sequenceTable.codeOffset));
    if (validSequenceFontList(std::span<const std::uint8_t>(candidate), sequenceTable.count,
                              bankTable.count)) {
      fontList = std::move(candidate);
      haveFontList = true;
      report->line("sequence_font_table=derived from the code gap (" + std::to_string(fontList.size()) +
                   " bytes)");
    }
  }
  if (haveFontList && !extractedFontList.empty() && fontList.size() == extractedFontList.size() &&
      !std::equal(fontList.begin(), fontList.end(), extractedFontList.begin())) {
    report->note("segments/sequence_font_table.bin differs from the code-gap derivation; using the "
                 "extracted file");
  }
  if (haveFontList) {
    N64DescriptorTable table;
    table.kind = N64DescriptorKind::SequenceFontList;
    table.aux = std::move(fontList);
    tables.push_back(std::move(table));
  } else {
    report->note("gSequenceFontTable not found (no usable segments/sequence_font_table.bin and no valid "
                 "code gap); AudioTables blob carries no font list");
  }
  return tables;
}

// ---- SM64 ---------------------------------------------------------------------------------

struct Sm64SoundHeader {
  std::uint16_t versionWord = 0;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> entries;  // (offset, length)
  std::uint64_t trailingPadding = 0;                              // bytes after the last record
  bool trailingNonZero = false;
};

Result<Sm64SoundHeader> parseSm64SoundHeader(std::span<const std::uint8_t> bytes,
                                             std::uint16_t expectedVersionWord, const char* what,
                                             bool requireContiguous) {
  if (bytes.size() < 4) {
    return failResult<Sm64SoundHeader>(Code::TooSmall, std::string(what) + ": shorter than its 4-byte header");
  }
  const std::uint16_t versionWord = readU16BE(bytes, 0);
  if (versionWord != expectedVersionWord) {
    return failResult<Sm64SoundHeader>(Code::BadSignature,
                                       std::string(what) + ": version word " +
                                           std::to_string(versionWord) + " (expected " +
                                           std::to_string(expectedVersionWord) + ")",
                                       0);
  }
  const std::uint32_t count = readU16BE(bytes, 2);
  if (count == 0 || count > 4096u) {
    return failResult<Sm64SoundHeader>(Code::CorruptHeader,
                                       std::string(what) + ": entry count " + std::to_string(count) +
                                           " is implausible",
                                       2);
  }
  const std::uint64_t headerEnd = align16(4u + 8u * static_cast<std::uint64_t>(count));
  if (headerEnd > bytes.size()) {
    return failResult<Sm64SoundHeader>(Code::TooSmall,
                                       std::string(what) + ": entry table is truncated", 2);
  }
  Sm64SoundHeader header;
  header.versionWord = versionWord;
  header.entries.reserve(count);
  std::uint64_t previousEnd = headerEnd;
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t offset = readU32BE(bytes, 4u + 8u * static_cast<std::size_t>(i));
    const std::uint32_t length = readU32BE(bytes, 8u + 8u * static_cast<std::size_t>(i));
    if (static_cast<std::uint64_t>(offset) + length > bytes.size()) {
      return failResult<Sm64SoundHeader>(Code::CorruptHeader,
                                         std::string(what) + ": entry " + std::to_string(i) +
                                             " (offset " + std::to_string(offset) + " size " +
                                             std::to_string(length) + ") is outside the file",
                                         4u + 8u * static_cast<std::size_t>(i));
    }
    if (i == 0 && offset != headerEnd) {
      return failResult<Sm64SoundHeader>(Code::CorruptHeader,
                                         std::string(what) + ": entry 0 offset " + std::to_string(offset) +
                                             " does not follow the header (" + std::to_string(headerEnd) + ")",
                                         4);
    }
    // The ctl bank records are contiguous in the ROM (docs/165 §2: each bank starts where the previous
    // ended). The tbl sample banks are NOT: a bank may reference an earlier sample-bank range (measured on
    // the real US tbl: 24 of its 38 records share an offset with another record), so the sample table only
    // has to stay inside the file and start after the header.
    if (requireContiguous) {
      if (offset != previousEnd) {
        return failResult<Sm64SoundHeader>(Code::CorruptHeader,
                                           std::string(what) + ": entry " + std::to_string(i) +
                                               " is not contiguous with the previous record",
                                           4u + 8u * static_cast<std::size_t>(i));
      }
      previousEnd = static_cast<std::uint64_t>(offset) + length;
    } else if (static_cast<std::uint64_t>(offset) + length > previousEnd) {
      previousEnd = static_cast<std::uint64_t>(offset) + length;
    }
    header.entries.emplace_back(offset, length);
  }
  header.trailingPadding = bytes.size() - previousEnd;
  for (std::size_t i = static_cast<std::size_t>(previousEnd); i < bytes.size(); ++i) {
    if (bytes[i] != 0) {
      header.trailingNonZero = true;
      break;
    }
  }
  return okResult(std::move(header));
}

struct Sm64SequenceHeader {
  std::uint16_t revision = 0;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> entries;  // (offset, length), 16-aligned lengths
};

Result<Sm64SequenceHeader> parseSm64SequenceHeader(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 4) {
    return failResult<Sm64SequenceHeader>(Code::TooSmall, "sequences.bin header: shorter than its 4-byte header");
  }
  const std::uint32_t count = readU16BE(bytes, 2);
  if (count == 0 || count > 4096u || 4u + 8u * static_cast<std::size_t>(count) > bytes.size()) {
    return failResult<Sm64SequenceHeader>(Code::CorruptHeader,
                                          "sequences.bin header: entry count " + std::to_string(count) +
                                              " does not fit the file",
                                          2);
  }
  Sm64SequenceHeader header;
  header.revision = readU16BE(bytes, 0);
  header.entries.reserve(count);
  const std::uint32_t headerEnd = static_cast<std::uint32_t>(align16(4u + 8u * count));
  std::uint32_t previousEnd = headerEnd;
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::int32_t offset = static_cast<std::int32_t>(readU32BE(bytes, 4u + 8u * static_cast<std::size_t>(i)));
    const std::uint32_t length = readU32BE(bytes, 8u + 8u * static_cast<std::size_t>(i));
    if (offset < 0 || (length % 16u) != 0u) {
      return failResult<Sm64SequenceHeader>(Code::CorruptHeader,
                                            "sequences.bin header: entry " + std::to_string(i) +
                                                " has a negative offset or a non-16-aligned length",
                                            4u + 8u * static_cast<std::size_t>(i));
    }
    if (static_cast<std::uint32_t>(offset) != previousEnd) {
      return failResult<Sm64SequenceHeader>(Code::CorruptHeader,
                                            "sequences.bin header: entry " + std::to_string(i) +
                                                " is not contiguous with the previous entry",
                                            4u + 8u * static_cast<std::size_t>(i));
    }
    previousEnd = static_cast<std::uint32_t>(offset) + length;
    header.entries.emplace_back(static_cast<std::uint32_t>(offset), length);
  }
  return okResult(std::move(header));
}

// A sequence file recognised in the SM64 `sequences/` directory.
struct Sm64SequenceFile {
  std::uint32_t id = 0;
  std::string name;  // the file stem (source's own name)
  std::filesystem::path path;
  std::vector<std::uint8_t> bytes;
};

[[nodiscard]] bool hasExtension(const std::string& name, std::string_view extension) {
  return name.size() > extension.size() &&
         equalsIgnoreCase(std::string_view(name).substr(name.size() - extension.size()), extension);
}

// (parseSm64SequenceId and parseOotSequenceId are declared in n64_set.h and defined at the end of this file)

// ---- the two layout builders ---------------------------------------------------------------

Result<N64SetImage> buildZeldaSet(const std::filesystem::path& directory,
                                  const std::vector<NamedEntry>& rootEntries, MmlAbiId abiHint) {
  MmlAbiId abi = abiHint;
  if (abi == MmlAbiId::Unknown) {
    abi = MmlAbiId::Oot;  // a Zelda64 extraction layout with no hint: OoT is the local/default ABI
  } else if (abi == MmlAbiId::Sm64) {
    return failResult<N64SetImage>(
        Code::BadSignature,
        "extracted layout is Zelda64 (segments/Audioseq + Audiobank + Audiotable) but the abi hint is sm64");
  }

  const std::optional<std::filesystem::path> segmentsDir =
      findChild(rootEntries, {"segments"}, true);
  if (!segmentsDir.has_value()) {
    return failResult<N64SetImage>(Code::BadSignature,
                                   "Zelda64 extraction layout is missing its segments/ directory");
  }
  auto segments = listDirectory(*segmentsDir);
  if (!segments.ok()) return failResult<N64SetImage>(segments.error.code, segments.error.detail);
  const std::optional<std::filesystem::path> audiobankPath =
      findChild(*segments, {"Audiobank"}, false);
  const std::optional<std::filesystem::path> audioseqPath =
      findChild(*segments, {"Audioseq"}, false);
  const std::optional<std::filesystem::path> audiotablePath =
      findChild(*segments, {"Audiotable"}, false);
  if (!audiobankPath.has_value() || !audioseqPath.has_value() || !audiotablePath.has_value()) {
    return failResult<N64SetImage>(
        Code::BadSignature,
        "Zelda64 extraction layout is missing " +
            std::string(!audiobankPath.has_value() ? "segments/Audiobank "
                        : !audioseqPath.has_value() ? "segments/Audioseq "
                                                     : "segments/Audiotable"));
  }
  LoaderReport report;
  report.line("layout=zelda64");
  report.line(std::string("abi=") + abiName(abi));

  // The sequence files are the unit the importer takes; the Audioseq segment itself is only a tiling check.
  const std::optional<std::filesystem::path> seqDir = findChild(rootEntries, {"seq"}, true);
  if (!seqDir.has_value()) {
    return failResult<N64SetImage>(Code::NoSequence,
                                   "Zelda64 extraction layout has no seq/ directory of seq_<id>.aseq files");
  }
  auto seqEntries = listDirectory(*seqDir);
  if (!seqEntries.ok()) return failResult<N64SetImage>(seqEntries.error.code, seqEntries.error.detail);
  struct OotSequenceFile {
    std::uint32_t id = 0;
    std::string name;
    std::filesystem::path path;
    std::vector<std::uint8_t> bytes;
  };
  std::vector<OotSequenceFile> sequences;
  std::uint64_t sequenceBytes = 0;
  for (const NamedEntry& entry : *seqEntries) {
    const std::optional<std::uint32_t> id = parseOotSequenceId(entry.name);
    if (!id.has_value()) {
      report.note("ignored seq/ entry that is not a seq_<id>[.prg].aseq file: " + entry.name);
      continue;
    }
    for (const OotSequenceFile& other : sequences) {
      if (other.id == *id) {
        return failResult<N64SetImage>(Code::CorruptHeader,
                                       "duplicate sequence id " + std::to_string(*id) + " (" +
                                           other.name + " and " + entry.name + ")");
      }
    }
    auto bytes = readWholeFile(entry.path);
    if (!bytes.ok()) return failResult<N64SetImage>(bytes.error.code, bytes.error.detail);
    sequenceBytes += bytes->size();
    sequences.push_back(OotSequenceFile{*id, entry.name, entry.path, std::move(*bytes)});
  }
  if (sequences.empty()) {
    return failResult<N64SetImage>(Code::NoSequence,
                                   "Zelda64 extraction layout has no seq_<id>.aseq files under seq/");
  }
  std::sort(sequences.begin(), sequences.end(),
            [](const OotSequenceFile& a, const OotSequenceFile& b) { return a.id < b.id; });
  report.line("sequences=" + std::to_string(sequences.size()) + " (" + std::to_string(sequenceBytes) +
              " bytes, ids " + std::to_string(sequences.front().id) + ".." +
              std::to_string(sequences.back().id) + ")");

  // Audioseq tiling: the extracted sequences should exactly fill the sequence segment (docs/170 §3). A
  // mismatch is a tolerance note (the loader still returns the set), not a refusal.
  std::error_code ec;
  const std::uintmax_t audioseqSize = std::filesystem::file_size(*audioseqPath, ec);
  if (ec) return failResult<N64SetImage>(Code::Io, "cannot size " + pathText(*audioseqPath));
  report.line("audioseq=" + std::to_string(audioseqSize) + " bytes (sequence files sum " +
              std::to_string(sequenceBytes) + ")");
  if (static_cast<std::uint64_t>(audioseqSize) != sequenceBytes) {
    report.note("sequence files do not exactly tile segments/Audioseq (" + std::to_string(sequenceBytes) +
                " != " + std::to_string(audioseqSize) + " bytes)");
  }

  auto bankBytes = readWholeFile(*audiobankPath);
  if (!bankBytes.ok()) return failResult<N64SetImage>(bankBytes.error.code, bankBytes.error.detail);
  auto tableBytes = readWholeFile(*audiotablePath);
  if (!tableBytes.ok()) return failResult<N64SetImage>(tableBytes.error.code, tableBytes.error.detail);
  report.line("soundfont=Audiobank (" + std::to_string(bankBytes->size()) + " bytes)");
  report.line("samplebank=Audiotable (" + std::to_string(tableBytes->size()) + " bytes)");

  // The AudioTables: a pre-built descriptor payload wins; otherwise discover the three tables in the code
  // segment and derive the font list. The code segment itself is NOT packed (the descriptor blob replaces it).
  std::vector<N64DescriptorTable> descriptorTables;
  const std::optional<std::filesystem::path> tablesDir = findChild(rootEntries, {"tables"}, true);
  std::optional<std::filesystem::path> prebuiltTables;
  if (tablesDir.has_value()) {
    auto tableList = listDirectory(*tablesDir);
    if (!tableList.ok()) return failResult<N64SetImage>(tableList.error.code, tableList.error.detail);
    prebuiltTables = findChild(*tableList, {"audio_tables.bin"}, false);
  }
  if (prebuiltTables.has_value()) {
    auto payload = readWholeFile(*prebuiltTables);
    if (!payload.ok()) return failResult<N64SetImage>(payload.error.code, payload.error.detail);
    auto parsed = parseAudioTables(*payload);
    if (!parsed.ok()) {
      return failResult<N64SetImage>(parsed.error.code,
                                     "tables/audio_tables.bin: " + parsed.error.detail, parsed.error.offset);
    }
    descriptorTables = std::move(*parsed);
    report.line("audio_tables=tables/audio_tables.bin (" + std::to_string(payload->size()) + " bytes)");
  } else {
    const std::optional<std::filesystem::path> codePath = findChild(*segments, {"code"}, false);
    if (!codePath.has_value()) {
      return failResult<N64SetImage>(
          Code::BadSignature,
          "Zelda64 extraction layout has neither segments/code (for AudioTable discovery) nor "
          "tables/audio_tables.bin");
    }
    auto codeBytes = readWholeFile(*codePath);
    if (!codeBytes.ok()) return failResult<N64SetImage>(codeBytes.error.code, codeBytes.error.detail);
    const std::uint32_t bankSize = static_cast<std::uint32_t>(bankBytes->size());
    const std::uint32_t seqSize = static_cast<std::uint32_t>(audioseqSize);
    const std::uint32_t tableSize = static_cast<std::uint32_t>(tableBytes->size());
    auto discovered = discoverZeldaTables(*codeBytes, bankSize, seqSize, tableSize, &report);
    if (!discovered.ok()) return failResult<N64SetImage>(discovered.error.code, discovered.error.detail);
    std::vector<std::uint8_t> extractedFontList;
    const std::optional<std::filesystem::path> fontListPath =
        findChild(*segments, {"sequence_font_table.bin"}, false);
    if (fontListPath.has_value()) {
      auto fontList = readWholeFile(*fontListPath);
      if (!fontList.ok()) return failResult<N64SetImage>(fontList.error.code, fontList.error.detail);
      extractedFontList = std::move(*fontList);
    }
    descriptorTables = buildZeldaDescriptorTables(*codeBytes, *discovered, extractedFontList, &report);
    report.line("engine_source=segments/code " + std::to_string(codeBytes->size()) +
                " bytes (read for table discovery, not packed)");
  }
  auto descriptorPayload = serializeAudioTables(descriptorTables, abi);
  if (!descriptorPayload.ok()) {
    return failResult<N64SetImage>(descriptorPayload.error.code, descriptorPayload.error.detail);
  }
  report.line("descriptor_tables=" + std::to_string(descriptorTables.size()) + " table(s), " +
              std::to_string(descriptorPayload->size()) + " bytes");

  std::vector<N64SetInput> inputs;
  inputs.push_back(N64SetInput{N64BlobKind::AudioTables, "audio_tables", *descriptorPayload});
  for (const OotSequenceFile& sequence : sequences) {
    inputs.push_back(N64SetInput{N64BlobKind::Sequence, sequence.name, sequence.bytes});
  }
  inputs.push_back(N64SetInput{N64BlobKind::Soundfont, "Audiobank", *bankBytes});
  inputs.push_back(N64SetInput{N64BlobKind::SampleBank, "Audiotable", *tableBytes});
  const std::string provenance = report.text();
  const std::vector<std::uint8_t> provenanceBytes(provenance.begin(), provenance.end());
  inputs.push_back(N64SetInput{N64BlobKind::EngineTable, "provenance", provenanceBytes});

  return buildSetImage(inputs, abi, "extracted: " + directoryLabel(directory), provenance);
}

Result<N64SetImage> buildSm64Set(const std::filesystem::path& directory,
                                 const std::vector<NamedEntry>& rootEntries, MmlAbiId abiHint) {
  MmlAbiId abi = abiHint;
  if (abi == MmlAbiId::Unknown) {
    abi = MmlAbiId::Sm64;
  } else if (abi == MmlAbiId::Oot || abi == MmlAbiId::Mm) {
    return failResult<N64SetImage>(
        Code::BadSignature,
        std::string("extracted layout is SM64 (sound_data.ctl + sound_data.tbl) but the abi hint is ") +
            abiName(abi));
  }

  const std::optional<std::filesystem::path> ctlPath = findChild(rootEntries, {"sound_data.ctl"}, false);
  const std::optional<std::filesystem::path> tblPath = findChild(rootEntries, {"sound_data.tbl"}, false);
  if (!ctlPath.has_value() || !tblPath.has_value()) {
    return failResult<N64SetImage>(Code::BadSignature,
                                   std::string("SM64 extraction layout is missing ") +
                                       (!ctlPath.has_value() ? "sound_data.ctl" : "sound_data.tbl"));
  }
  auto ctlBytes = readWholeFile(*ctlPath);
  if (!ctlBytes.ok()) return failResult<N64SetImage>(ctlBytes.error.code, ctlBytes.error.detail);
  auto tblBytes = readWholeFile(*tblPath);
  if (!tblBytes.ok()) return failResult<N64SetImage>(tblBytes.error.code, tblBytes.error.detail);
  auto ctlHeader = parseSm64SoundHeader(*ctlBytes, 1, "sound_data.ctl", true);
  if (!ctlHeader.ok()) return failResult<N64SetImage>(ctlHeader.error.code, ctlHeader.error.detail);
  auto tblHeader = parseSm64SoundHeader(*tblBytes, 2, "sound_data.tbl", false);
  if (!tblHeader.ok()) return failResult<N64SetImage>(tblHeader.error.code, tblHeader.error.detail);

  LoaderReport report;
  report.line("layout=sm64");
  report.line(std::string("abi=") + abiName(abi));
  report.line("ctl=" + std::to_string(ctlBytes->size()) + " bytes, " +
              std::to_string(ctlHeader->entries.size()) + " bank records");
  report.line("tbl=" + std::to_string(tblBytes->size()) + " bytes, " +
              std::to_string(tblHeader->entries.size()) + " bank records");
  if (ctlHeader->trailingNonZero || tblHeader->trailingNonZero) {
    report.note("ctl/tbl carry non-zero trailing bytes after the last record; the descriptor table records "
                "the bank records only");
  }

  // sequence files
  const std::optional<std::filesystem::path> sequencesDir = findChild(rootEntries, {"sequences"}, true);
  if (!sequencesDir.has_value()) {
    return failResult<N64SetImage>(Code::NoSequence,
                                   "SM64 extraction layout has no sequences/ directory");
  }
  auto sequenceEntries = listDirectory(*sequencesDir);
  if (!sequenceEntries.ok()) return failResult<N64SetImage>(sequenceEntries.error.code, sequenceEntries.error.detail);
  std::vector<Sm64SequenceFile> sequences;
  std::uint64_t sequenceBytes = 0;
  for (const NamedEntry& entry : *sequenceEntries) {
    if (!hasExtension(entry.name, ".m64") && !hasExtension(entry.name, ".bin")) {
      report.note("ignored sequences/ entry that is not a .m64/.bin sequence: " + entry.name);
      continue;
    }
    const std::size_t dot = entry.name.rfind('.');
    const std::string stem = dot == std::string::npos ? entry.name : entry.name.substr(0, dot);
    const std::optional<std::uint32_t> id = parseSm64SequenceId(stem);
    if (!id.has_value()) {
      report.note("ignored sequences/ file whose name has no hex sequence id: " + entry.name);
      continue;
    }
    for (const Sm64SequenceFile& other : sequences) {
      if (other.id == *id) {
        return failResult<N64SetImage>(Code::CorruptHeader,
                                       "duplicate sequence id " + std::to_string(*id) + " (" +
                                           other.name + " and " + entry.name + ")");
      }
    }
    auto bytes = readWholeFile(entry.path);
    if (!bytes.ok()) return failResult<N64SetImage>(bytes.error.code, bytes.error.detail);
    sequenceBytes += bytes->size();
    sequences.push_back(Sm64SequenceFile{*id, stem, entry.path, std::move(*bytes)});
  }
  if (sequences.empty()) {
    return failResult<N64SetImage>(Code::NoSequence,
                                   "SM64 extraction layout has no sequence files under sequences/");
  }
  std::sort(sequences.begin(), sequences.end(),
            [](const Sm64SequenceFile& a, const Sm64SequenceFile& b) { return a.id < b.id; });
  const std::uint32_t maxId = sequences.back().id;
  if (sequences.size() != static_cast<std::size_t>(maxId) + 1u) {
    std::uint32_t missing = 0;
    std::size_t next = 0;
    for (std::uint32_t id = 0; id <= maxId; ++id) {
      if (next < sequences.size() && sequences[next].id == id) {
        ++next;
      } else {
        missing = id;
        break;
      }
    }
    return failResult<N64SetImage>(Code::CorruptHeader,
                                   "SM64 sequence ids are not contiguous: missing id " +
                                       std::to_string(missing) + " (cannot build an ALSeqFile table)");
  }
  report.line("sequences=" + std::to_string(sequences.size()) + " (" + std::to_string(sequenceBytes) +
              " bytes, ids 0.." + std::to_string(maxId) + ")");

  // The ALSeqFile header: the extracted header file wins when it agrees with the files; otherwise synthesise
  // the same (offset, 16-aligned-length) table from the files and say so in the report.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> alEntries;
  std::uint16_t alRevision = 0;
  const std::optional<std::filesystem::path> headerPath =
      findChild(rootEntries, {"sequences.bin.header.bin"}, false);
  bool headerUsable = false;
  if (headerPath.has_value()) {
    auto headerBytes = readWholeFile(*headerPath);
    if (!headerBytes.ok()) return failResult<N64SetImage>(headerBytes.error.code, headerBytes.error.detail);
    auto header = parseSm64SequenceHeader(*headerBytes);
    if (!header.ok()) {
      report.note("sequences.bin.header.bin is malformed (" + header.error.detail + "); synthesising");
    } else if (header->entries.size() != sequences.size()) {
      report.note("sequences.bin.header.bin has " + std::to_string(header->entries.size()) +
                  " entries but sequences/ has " + std::to_string(sequences.size()) + "; synthesising");
    } else {
      headerUsable = true;
      alEntries = header->entries;
      alRevision = header->revision;
      for (std::size_t i = 0; i < sequences.size(); ++i) {
        const std::uint32_t expected = static_cast<std::uint32_t>(align16(sequences[i].bytes.size()));
        if (alEntries[i].second != expected) {
          report.note("sequences.bin.header.bin entry " + std::to_string(i) + " length " +
                      std::to_string(alEntries[i].second) + " != aligned file size " +
                      std::to_string(expected) + "; synthesising");
          headerUsable = false;
          break;
        }
      }
    }
  }
  if (!headerUsable) {
    alRevision = 0;
    alEntries.clear();
    std::uint32_t cursor = static_cast<std::uint32_t>(align16(4u + 8u * sequences.size()));
    for (const Sm64SequenceFile& sequence : sequences) {
      const std::uint32_t length = static_cast<std::uint32_t>(align16(sequence.bytes.size()));
      alEntries.emplace_back(cursor, length);
      cursor += length;
    }
    report.line("sequences.bin.header=synthesized from the sequence files (revision unknown)");
  } else {
    report.line("sequences.bin.header=sequences.bin.header.bin revision " +
                std::to_string(alRevision) + ", " + std::to_string(alEntries.size()) + " entries");
  }

  std::vector<N64DescriptorTable> descriptorTables;
  N64DescriptorTable ctlTable;
  ctlTable.kind = N64DescriptorKind::Sm64CtlTable;
  for (const std::pair<std::uint32_t, std::uint32_t>& entry : ctlHeader->entries) {
    N64DescriptorEntry record;
    record.romAddr = entry.first;
    record.size = entry.second;
    ctlTable.entries.push_back(record);
  }
  descriptorTables.push_back(std::move(ctlTable));
  N64DescriptorTable tblTable;
  tblTable.kind = N64DescriptorKind::Sm64TblTable;
  for (const std::pair<std::uint32_t, std::uint32_t>& entry : tblHeader->entries) {
    N64DescriptorEntry record;
    record.romAddr = entry.first;
    record.size = entry.second;
    tblTable.entries.push_back(record);
  }
  descriptorTables.push_back(std::move(tblTable));
  N64DescriptorTable sequenceTable;
  sequenceTable.kind = N64DescriptorKind::Sm64SequenceTable;
  for (const std::pair<std::uint32_t, std::uint32_t>& entry : alEntries) {
    N64DescriptorEntry record;
    record.romAddr = entry.first;
    record.size = entry.second;
    sequenceTable.entries.push_back(record);
  }
  descriptorTables.push_back(std::move(sequenceTable));
  // Optional raw gBankSetsData (bank sets are not part of the census extraction layout; a caller that has
  // them can add the file, and the aux bytes are then available to n64_bank).
  const std::optional<std::filesystem::path> bankSetsPath = findChild(rootEntries, {"bank_sets.bin"}, false);
  if (bankSetsPath.has_value()) {
    auto bankSets = readWholeFile(*bankSetsPath);
    if (!bankSets.ok()) return failResult<N64SetImage>(bankSets.error.code, bankSets.error.detail);
    if (bankSets->size() > 64u * 1024u) {
      return failResult<N64SetImage>(Code::CorruptHeader, "bank_sets.bin is implausibly large (" +
                                                             std::to_string(bankSets->size()) + " bytes)");
    }
    N64DescriptorTable bankSetsTable;
    bankSetsTable.kind = N64DescriptorKind::Sm64BankSets;
    bankSetsTable.aux = std::move(*bankSets);
    descriptorTables.push_back(std::move(bankSetsTable));
    report.line("bank_sets=bank_sets.bin (" + std::to_string(bankSetsTable.aux.size()) + " bytes)");
  } else {
    report.note("no bank_sets.bin (SM64 extracted layouts do not carry gBankSetsData); the descriptor blob "
                "has no bank-sets aux");
  }
  auto descriptorPayload = serializeAudioTables(descriptorTables, abi);
  if (!descriptorPayload.ok()) {
    return failResult<N64SetImage>(descriptorPayload.error.code, descriptorPayload.error.detail);
  }
  report.line("descriptor_tables=" + std::to_string(descriptorTables.size()) + " table(s), " +
              std::to_string(descriptorPayload->size()) + " bytes");

  std::vector<N64SetInput> inputs;
  inputs.push_back(N64SetInput{N64BlobKind::AudioTables, "audio_tables", *descriptorPayload});
  for (const Sm64SequenceFile& sequence : sequences) {
    inputs.push_back(N64SetInput{N64BlobKind::Sequence, sequence.name, sequence.bytes});
  }
  inputs.push_back(N64SetInput{N64BlobKind::Soundfont, "sound_data.ctl", *ctlBytes});
  inputs.push_back(N64SetInput{N64BlobKind::SampleBank, "sound_data.tbl", *tblBytes});
  const std::string provenance = report.text();
  const std::vector<std::uint8_t> provenanceBytes(provenance.begin(), provenance.end());
  inputs.push_back(N64SetInput{N64BlobKind::EngineTable, "provenance", provenanceBytes});

  return buildSetImage(inputs, abi, "extracted: " + directoryLabel(directory), provenance);
}

}  // namespace

Result<N64SetImage> buildSetFromExtractedFiles(const std::filesystem::path& directory,
                                               MmlAbiId abiHint, std::string* detail) {
  if (!isKnownAbi(abiHint)) {
    return failResult<N64SetImage>(Code::CorruptHeader, "abi hint is not a known MmlAbiId");
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(directory, ec) || ec) {
    return failResult<N64SetImage>(Code::Io, "not an extracted-set directory: " + pathText(directory));
  }
  auto entries = listDirectory(directory);
  if (!entries.ok()) return failResult<N64SetImage>(entries.error.code, entries.error.detail);

  Result<N64SetImage> result = [&]() -> Result<N64SetImage> {
    const std::optional<std::filesystem::path> segmentsDir = findChild(*entries, {"segments"}, true);
    if (segmentsDir.has_value()) {
      return buildZeldaSet(directory, *entries, abiHint);
    }
    const bool hasCtl = findChild(*entries, {"sound_data.ctl"}, false).has_value();
    const bool hasTbl = findChild(*entries, {"sound_data.tbl"}, false).has_value();
    if (hasCtl && hasTbl) {
      return buildSm64Set(directory, *entries, abiHint);
    }
    return failResult<N64SetImage>(
        Code::BadSignature,
        "unrecognised extracted N64 set layout in " + pathText(directory) +
            ": expected segments/{Audioseq,Audiobank,Audiotable} + seq/ (Zelda64) or "
            "sound_data.ctl + sound_data.tbl + sequences/ (SM64)");
  }();
  if (result.ok() && detail != nullptr) {
    *detail = result->locatorNote;
  } else if (!result.ok() && detail != nullptr) {
    *detail = result.error.detail;
  }
  return result;
}

std::optional<std::uint32_t> parseOotSequenceId(const std::string& name) {
  if (!equalsIgnoreCase(std::string_view(name).substr(0, 4), "seq_") || name.size() <= 4) return std::nullopt;
  std::uint32_t value = 0;
  std::size_t i = 4;
  std::size_t digits = 0;
  while (i < name.size() && name[i] >= '0' && name[i] <= '9') {
    value = value * 10u + static_cast<std::uint32_t>(name[i] - '0');
    if (value > 0xFFFFu) return std::nullopt;
    ++i;
    ++digits;
  }
  if (digits == 0) return std::nullopt;
  const std::string_view rest(name.data() + i, name.size() - i);
  if (!(equalsIgnoreCase(rest, ".aseq") || equalsIgnoreCase(rest, ".prg.aseq"))) return std::nullopt;
  return value;
}

std::optional<std::uint32_t> parseSm64SequenceId(const std::string& stem) {
  std::uint32_t value = 0;
  std::size_t digits = 0;
  while (digits < stem.size()) {
    const char c = stem[digits];
    std::uint32_t digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<std::uint32_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<std::uint32_t>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<std::uint32_t>(c - 'A' + 10);
    } else {
      break;
    }
    value = value * 16u + digit;
    if (value > 0xFFFFu) return std::nullopt;
    ++digits;
  }
  if (digits == 0) return std::nullopt;
  if (digits >= stem.size() || stem[digits] != '_') return std::nullopt;
  return value;
}

}  // namespace akseq::codec::n64
