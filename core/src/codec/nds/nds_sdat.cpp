// Akao Sequencer — Nintendo DS "Nitro" sound: the SDAT archive (container half).
//
// WHAT THIS IS. One Android-era DS game's entire sound set lives in one SDAT file: a block table, a
// symbol table (names), three INFO record arrays (sequences, banks, wave archives), a FAT and the file
// bodies. `nds_sdat.h` states the contract; this file is the whole parser.
//
// THE LAYOUT IS MEASURED, NOT ASSUMED (docs/121 §3, scratch/nds/research/sseq/sseq.md §2). Every field
// this parser reads was verified against all three fixture archives (CT, FF3, FF4):
//
//   0x00  "SDAT" 0xFF 0xFE 0x00 0x01     the eight-byte signature (byte order + version in it)
//   0x08  u32 fileSize                    the archive's own size; in these rips it ends the image
//   0x0C  u16 headerSize (0x40)     0x0E  u16 numBlocks (4..6)
//   0x10  numBlocks x (u32 blockOffset, u32 blockSize), both relative to the SDAT base, in block order
//         SYMB, INFO, FAT, FILE
//
//   SYMB  +0x08 u32 seqNameTable   +0x0C sequence-archive names (unused)   +0x10 bank   +0x14 wave
//         a name table is `u32 count` then `count` u32 offsets (rel SYMB); offset 0 is the empty name
//         and each other offset names a NUL-terminated string inside SYMB. The name bytes are kept
//         VERBATIM: CT/FF3/FF4 sequence names are ASCII, but the field is a byte string, not text.
//   INFO  +0x08 u32 seqTable       +0x0C sequence-archive records (unused)  +0x10 bank  +0x14 wave
//         a record table is `u32 count` then `count` u32 record offsets (rel INFO); offset 0 is an
//         EMPTY RECORD (measured: CT 3 / FF4 10 empty sequence slots; FF4 also has empty bank/wave
//         slots). The record bodies are:
//           SEQ: u16 fileId, u16 unknown, u16 bankId, u8 volume, u8 channelPriority, u8 playerPriority,
//                u8 player        (10 bytes; fileId 0xFFFF is the other spelling of "no file")
//           BNK: u16 fileId, u16 unknown, u16 waveArchiveId[4]                                  (12)
//           WAR: u16 fileId, u16 unknown                                                        (4)
//   FAT   +0x08 u32 numFiles, entries at +0x0C.
//         THE ENTRY STRIDE IS DERIVED, NEVER HARDCODED. The Nitro spec's entry is 8 bytes
//         (u32 fileOffset rel SDAT, u32 fileSize); these three rips use 16 (the same two words plus
//         eight unused bytes). So `(fatBlockSize - 12) / numFiles` must divide exactly and come out 8
//         or 16; anything else is refused by name (docs/121 §3). Measured: 16 in all three.
//   FILE  "FILE" + u32 blockSize + u32 numFiles, then the file bodies at their FAT offsets.
//
// LOCATING THE ARCHIVE IS SIGNATURE + VALIDATION, NEVER A FIXED OFFSET. In these rips the SDAT is
// appended to a shared ARM7 host image at 0xE919C, but that offset is a property of ONE rip template
// (docs/121 §2) and is not used here: `parse()` scans for the signature and accepts the first candidate
// whose header, block table, block signatures, record-array bounds, derived FAT stride, FILE count and
// (for name tables) NUL-terminated strings all validate. `looksLikeSdatImage()` runs exactly the same
// validation, so a PS1 image that happens to contain "SDAT" somewhere cannot be claimed for NDS.
//
// A record lookup returns the record for every IN-RANGE index — an empty slot is a real record and its
// `hasFile()` says so — and null only for an index outside the array. `fileBytes()`/`sequenceFile()`/
// `bankFile()`/`waveArchiveFile()` answer an empty span for every state that cannot produce a body
// (out of range, empty slot, entry outside the archive, wrong file type), so a caller never decodes
// garbage: `fileType()` names what the FAT entry carries.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#include "akseq/codec/nds/nds_sdat.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

namespace akseq::codec::nds {
namespace {

// The signature is "SDAT" + the byte-order mark 0xFEFF + version 0x0100, stored little-endian.
constexpr std::uint8_t kSignature[kSdatSignatureSize] = {'S', 'D', 'A', 'T', 0xFF, 0xFE, 0x00, 0x01};
constexpr std::uint32_t kHeaderBytes = 0x40;
constexpr std::uint32_t kMinBlocks = 4;
// The four/more block descriptors live inside the 0x40-byte header: (0x40 - 0x10) / 8 = 6.
constexpr std::uint32_t kMaxBlocks = 6;
// SYMB and INFO keep their table offsets in the first 0x18 bytes (4 magic/size words + 4 table words).
constexpr std::uint32_t kBlockHeaderBytes = 0x18;
// Bounds that make a malformed header refuse before any record vector can grow. The corpus maximum is
// 1439 FAT files and 612 sequence records.
constexpr std::uint32_t kMaxTableRecords = 65536;
constexpr std::uint32_t kMaxFatFiles = 1u << 20;
// A name is NUL-terminated inside its block; this bound stops a malformed offset from scanning forever.
constexpr std::size_t kMaxNameBytes = 256;
constexpr std::uint32_t kFatHeaderBytes = 12;
constexpr std::uint32_t kFileHeaderBytes = 12;
// The record body sizes measured above.
constexpr std::uint32_t kSeqRecordBytes = 12;  // docs/121 §3.2: fileId..player, then a zero u16
constexpr std::uint32_t kBankRecordBytes = 12;
constexpr std::uint32_t kWaveRecordBytes = 4;

struct Block {
  std::uint32_t offset = 0;  // relative to the SDAT base
  std::uint32_t size = 0;
};

// Everything validation reads and the parse then consumes.
struct Layout {
  std::uint32_t base = 0;  // the signature's offset inside the image
  std::uint32_t sizeWord = 0;
  std::uint32_t headerSize = 0;
  std::uint32_t numBlocks = 0;
  Block symb;
  Block info;
  Block fat;
  Block file;
  std::uint32_t fatFileCount = 0;
  std::uint32_t fatStride = 0;
};

std::string hex32(std::uint32_t value) {
  char text[16];
  std::snprintf(text, sizeof(text), "0x%08X", value);
  return text;
}

Error fail(Code code, std::string detail, std::uint64_t offset) {
  return Error{code, std::move(detail), offset};
}

[[nodiscard]] bool fits(std::span<const std::uint8_t> image, std::size_t at, std::size_t length) noexcept {
  return at <= image.size() && length <= image.size() - at;
}

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> image, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(static_cast<std::uint32_t>(image[at]) |
                                    (static_cast<std::uint32_t>(image[at + 1]) << 8));
}

[[nodiscard]] std::uint32_t readU32(std::span<const std::uint8_t> image, std::size_t at) noexcept {
  return static_cast<std::uint32_t>(image[at]) | (static_cast<std::uint32_t>(image[at + 1]) << 8) |
         (static_cast<std::uint32_t>(image[at + 2]) << 16) |
         (static_cast<std::uint32_t>(image[at + 3]) << 24);
}

// Four ASCII characters at `at` (`"SYMB"`, `"INFO"`, `"FAT "`, `"FILE"`). Never reads out of bounds.
[[nodiscard]] bool matches(std::span<const std::uint8_t> image, std::size_t at, const char* text) noexcept {
  if (!fits(image, at, 4)) return false;
  for (std::size_t i = 0; i < 4; ++i) {
    if (image[at + i] != static_cast<std::uint8_t>(text[i])) return false;
  }
  return true;
}

[[nodiscard]] bool matchesSignature(std::span<const std::uint8_t> image, std::size_t at) noexcept {
  if (!fits(image, at, kSdatSignatureSize)) return false;
  for (std::size_t i = 0; i < kSdatSignatureSize; ++i) {
    if (image[at + i] != kSignature[i]) return false;
  }
  return true;
}

// Validate an INFO/SYMB record table: `u32 count` at `blockAt + rel`, then `count` u32 offsets relative
// to the block base. Offset 0 means "empty record" and is skipped; every other offset must name a
// recordSize-byte body inside the block. Returns the count through `countOut`.
bool validateRecordTable(std::span<const std::uint8_t> image, std::size_t blockAt, std::uint32_t blockSize,
                         std::uint32_t fieldAt, std::uint32_t recordSize, const char* what, Error& err,
                         std::uint32_t& countOut) {
  countOut = 0;
  if (blockSize < kBlockHeaderBytes) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " block is " + std::to_string(blockSize) + " bytes, shorter than its " +
                   std::to_string(kBlockHeaderBytes) + "-byte header",
               blockAt);
    return false;
  }
  const std::uint32_t rel = readU32(image, blockAt + fieldAt);
  if (rel == 0) return true;  // the table is absent: a valid empty array
  if (rel < kBlockHeaderBytes || rel > blockSize || blockSize - rel < 4) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " table offset " + hex32(rel) + " is outside its " +
                   std::to_string(blockSize) + "-byte block",
               blockAt);
    return false;
  }
  const std::uint32_t count = readU32(image, blockAt + rel);
  if (count > kMaxTableRecords) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " table names " + std::to_string(count) + " records (the bound is " +
                   std::to_string(kMaxTableRecords) + ")",
               blockAt + rel);
    return false;
  }
  if (count > (blockSize - rel - 4) / 4) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " table (" + std::to_string(count) + " entries) does not fit its block",
               blockAt + rel);
    return false;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t entry = blockAt + rel + 4 + 4 * static_cast<std::size_t>(i);
    const std::uint32_t record = readU32(image, entry);
    if (record == 0) continue;  // the empty-record convention
    if (record < 4 || record > blockSize || blockSize - record < recordSize) {
      err = fail(Code::CorruptHeader,
                 std::string(what) + " record " + std::to_string(i) + " at " + hex32(record) +
                     " does not fit its " + std::to_string(blockSize) + "-byte block",
                 entry);
      return false;
    }
  }
  countOut = count;
  return true;
}

// Validate a SYMB name table (same table shape, but each non-zero entry names a NUL-terminated string
// inside the block). A name offset of 0 is the empty name.
bool validateNameTable(std::span<const std::uint8_t> image, std::size_t blockAt, std::uint32_t blockSize,
                       std::uint32_t fieldAt, const char* what, Error& err) {
  if (blockSize < kBlockHeaderBytes) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " name block is " + std::to_string(blockSize) + " bytes, shorter than "
                   "its header",
               blockAt);
    return false;
  }
  const std::uint32_t rel = readU32(image, blockAt + fieldAt);
  if (rel == 0) return true;  // no names of this kind: valid
  if (rel < kBlockHeaderBytes || rel > blockSize || blockSize - rel < 4) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " name-table offset " + hex32(rel) + " is outside its block", blockAt);
    return false;
  }
  const std::uint32_t count = readU32(image, blockAt + rel);
  if (count > kMaxTableRecords) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " name table names " + std::to_string(count) + " strings", blockAt + rel);
    return false;
  }
  if (count > (blockSize - rel - 4) / 4) {
    err = fail(Code::CorruptHeader,
               std::string(what) + " name table (" + std::to_string(count) + " entries) does not fit its "
                   "block",
               blockAt + rel);
    return false;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t entry = blockAt + rel + 4 + 4 * static_cast<std::size_t>(i);
    const std::uint32_t nameAt = readU32(image, entry);
    if (nameAt == 0) continue;  // the empty-name convention
    if (nameAt < 4 || nameAt >= blockSize) {
      err = fail(Code::CorruptHeader,
                 std::string(what) + " name " + std::to_string(i) + " starts at " + hex32(nameAt) +
                     ", outside its block",
                 entry);
      return false;
    }
    const std::size_t limit = std::min<std::size_t>(kMaxNameBytes, blockSize - nameAt);
    bool terminated = false;
    for (std::size_t n = 0; n < limit; ++n) {
      if (image[blockAt + nameAt + n] == 0) {
        terminated = true;
        break;
      }
    }
    if (!terminated) {
      err = fail(Code::CorruptHeader,
                 std::string(what) + " name " + std::to_string(i) + " at " + hex32(nameAt) +
                     " is not NUL-terminated inside its block",
                 entry);
      return false;
    }
  }
  return true;
}

// Derive the FAT stride from the block size and the file count. Nitro's entry is 8 bytes; these rips
// carry 16. Accepting only those two values is what makes a standard archive parse and a malformed one
// refuse instead of reading file bodies out of bounds.
bool validateFat(std::span<const std::uint8_t> image, std::size_t blockAt, std::uint32_t blockSize,
                 Error& err, Layout& lay) {
  if (blockSize < kFatHeaderBytes) {
    err = fail(Code::CorruptHeader,
               "FAT block is " + std::to_string(blockSize) + " bytes, shorter than its header", blockAt);
    return false;
  }
  const std::uint32_t numFiles = readU32(image, blockAt + 8);
  if (numFiles > kMaxFatFiles) {
    err = fail(Code::CorruptHeader,
               "FAT names " + std::to_string(numFiles) + " files (the bound is " + std::to_string(kMaxFatFiles) +
                   ")",
               blockAt + 8);
    return false;
  }
  const std::uint32_t contentBytes = blockSize - kFatHeaderBytes;
  std::uint32_t stride = 8;
  if (numFiles > 0) {
    if (contentBytes % numFiles != 0) {
      err = fail(Code::CorruptHeader,
                 "FAT block is " + std::to_string(contentBytes) + " content bytes for " +
                     std::to_string(numFiles) + " files (" + hex32(contentBytes / numFiles) +
                     " bytes each, not a whole stride)",
                 blockAt);
      return false;
    }
    stride = contentBytes / numFiles;
    if (stride != 8 && stride != 16) {
      err = fail(Code::CorruptHeader,
                 "FAT entry stride derived as " + std::to_string(stride) + " bytes (" +
                     std::to_string(contentBytes) + " / " + std::to_string(numFiles) +
                     "); the Nitro entry is 8 and these rips use 16, so this archive is refused",
                 blockAt);
      return false;
    }
  } else if (contentBytes != 0) {
    err = fail(Code::CorruptHeader,
               "FAT block carries " + std::to_string(contentBytes) + " entry bytes for 0 files", blockAt);
    return false;
  }
  lay.fatFileCount = numFiles;
  lay.fatStride = stride;
  return true;
}

// THE WHOLE VALIDATION. Everything a candidate SDAT must satisfy to be believed; `parse` and
// `looksLikeSdatImage` both come through here, so detection can never accept something parsing refuses.
bool validateAt(std::span<const std::uint8_t> image, std::uint32_t base, Layout& lay, Error& err) {
  const std::size_t at = base;
  if (!fits(image, at, kHeaderBytes)) {
    err = fail(Code::TooSmall,
               "SDAT at image offset " + hex32(base) + " is truncated (" + std::to_string(image.size() - at) +
                   " bytes, the header needs " + std::to_string(kHeaderBytes) + ")",
               base);
    return false;
  }
  if (!matchesSignature(image, at)) {
    err = fail(Code::BadSignature, "no SDAT signature at image offset " + hex32(base), base);
    return false;
  }
  lay.base = base;
  lay.sizeWord = readU32(image, at + 0x08);
  lay.headerSize = readU16(image, at + 0x0C);
  lay.numBlocks = readU16(image, at + 0x0E);
  if (lay.sizeWord < kHeaderBytes ||
      static_cast<std::uint64_t>(base) + lay.sizeWord > static_cast<std::uint64_t>(image.size())) {
    err = fail(Code::CorruptHeader,
               "SDAT size word " + hex32(lay.sizeWord) + " (at " + hex32(base) +
                   ") does not fit an image of " + std::to_string(image.size()) + " bytes",
               at + 0x08);
    return false;
  }
  if (lay.headerSize != kHeaderBytes) {
    err = fail(Code::CorruptHeader,
               "SDAT header size is " + hex32(lay.headerSize) + ", expected " + hex32(kHeaderBytes), at + 0x0C);
    return false;
  }
  if (lay.numBlocks < kMinBlocks || lay.numBlocks > kMaxBlocks ||
      0x10 + 8 * lay.numBlocks > lay.headerSize) {
    err = fail(Code::CorruptHeader,
               "SDAT block count is " + std::to_string(lay.numBlocks) + " (expected " +
                   std::to_string(kMinBlocks) + ".." + std::to_string(kMaxBlocks) + " inside a " +
                   hex32(lay.headerSize) + " header)",
               at + 0x0E);
    return false;
  }
  Block blocks[4];
  for (std::uint32_t i = 0; i < 4; ++i) {
    const std::size_t descriptor = at + 0x10 + 8 * static_cast<std::size_t>(i);
    blocks[i].offset = readU32(image, descriptor);
    blocks[i].size = readU32(image, descriptor + 4);
    if (blocks[i].size == 0 || blocks[i].offset < lay.headerSize) {
      err = fail(Code::CorruptHeader,
                 "SDAT block " + std::to_string(i) + " (offset " + hex32(blocks[i].offset) + ", size " +
                     hex32(blocks[i].size) + ") is empty or overlaps the header",
                 descriptor);
      return false;
    }
    if (blocks[i].offset > lay.sizeWord || lay.sizeWord - blocks[i].offset < blocks[i].size) {
      err = fail(Code::CorruptHeader,
                 "SDAT block " + std::to_string(i) + " (" + hex32(blocks[i].offset) + " + " +
                     hex32(blocks[i].size) + ") runs past the archive's " + hex32(lay.sizeWord) + " bytes",
                 descriptor);
      return false;
    }
  }
  // The block order is fixed (SYMB, INFO, FAT, FILE), the blocks do not overlap, and FILE is last and
  // ends the archive. Every conforming Nitro SDAT satisfies this.
  for (std::uint32_t i = 0; i < 3; ++i) {
    if (blocks[i].offset + blocks[i].size > blocks[i + 1].offset) {
      err = fail(Code::CorruptHeader,
                 "SDAT blocks " + std::to_string(i) + " and " + std::to_string(i + 1) +
                     " overlap or are out of order",
                 at + 0x10);
      return false;
    }
  }
  if (blocks[3].offset + blocks[3].size != lay.sizeWord) {
    err = fail(Code::CorruptHeader,
               "the FILE block does not end the archive (FILE ends at " +
                   hex32(blocks[3].offset + blocks[3].size) + ", size word is " + hex32(lay.sizeWord) + ")",
               at + 0x10);
    return false;
  }
  lay.symb = blocks[0];
  lay.info = blocks[1];
  lay.fat = blocks[2];
  lay.file = blocks[3];
  const char* const labels[4] = {"SYMB", "INFO", "FAT ", "FILE"};
  for (std::uint32_t i = 0; i < 4; ++i) {
    if (!matches(image, at + blocks[i].offset, labels[i])) {
      err = fail(Code::BadSignature,
                 std::string("SDAT block ") + std::to_string(i) + " does not start with \"" + labels[i] +
                     "\"",
                 at + blocks[i].offset);
      return false;
    }
  }
  // INFO: the three record arrays and their bounds.
  std::uint32_t seqRecords = 0;
  std::uint32_t bankRecords = 0;
  std::uint32_t waveRecords = 0;
  if (!validateRecordTable(image, at + lay.info.offset, lay.info.size, 0x08, kSeqRecordBytes, "sequence",
                           err, seqRecords) ||
      !validateRecordTable(image, at + lay.info.offset, lay.info.size, 0x10, kBankRecordBytes, "bank", err,
                           bankRecords) ||
      !validateRecordTable(image, at + lay.info.offset, lay.info.size, 0x14, kWaveRecordBytes,
                           "wave-archive", err, waveRecords)) {
    return false;
  }
  // The SEQ archive's count is the one number a false-positive candidate is unlikely to get right; the
  // reference records its plausible window as 0 < n < 20000 (docs/121 §1.5). The bank/wave archives are
  // allowed to be absent or empty (a sound set with no instruments still decodes its sequences).
  if (seqRecords == 0 || seqRecords >= 20000) {
    err = fail(Code::CorruptHeader,
               "INFO sequence record count " + std::to_string(seqRecords) +
                   " is outside the plausible 1..19999 window",
               at + lay.info.offset);
    return false;
  }
  (void)bankRecords;
  (void)waveRecords;
  // SYMB: the name tables (the sequence names are what `gameId()` fingerprints).
  if (!validateNameTable(image, at + lay.symb.offset, lay.symb.size, 0x08, "sequence", err) ||
      !validateNameTable(image, at + lay.symb.offset, lay.symb.size, 0x10, "bank", err) ||
      !validateNameTable(image, at + lay.symb.offset, lay.symb.size, 0x14, "wave-archive", err)) {
    return false;
  }
  // FAT: the entry stride is derived and validated; FILE: the two file counts must agree.
  if (!validateFat(image, at + lay.fat.offset, lay.fat.size, err, lay)) return false;
  if (lay.file.size < kFileHeaderBytes) {
    err = fail(Code::CorruptHeader, "FILE block is shorter than its header", at + lay.file.offset);
    return false;
  }
  const std::uint32_t fileBlockCount = readU32(image, at + lay.file.offset + 8);
  if (fileBlockCount != lay.fatFileCount) {
    err = fail(Code::CorruptHeader,
               "FILE block names " + std::to_string(fileBlockCount) + " files but the FAT names " +
                   std::to_string(lay.fatFileCount),
               at + lay.file.offset + 8);
    return false;
  }
  return true;
}

// Find EVERY candidate signature in the image whose validation passes. `firstError` is the first failing
// candidate's error (so a near-miss is named precisely); `sawSignature` says whether any candidate byte
// pattern was found at all.
void scanCandidates(std::span<const std::uint8_t> image, std::vector<Layout>& candidates,
                    bool& sawSignature, Error& firstError) {
  candidates.clear();
  sawSignature = false;
  if (image.size() < kSdatSignatureSize) {
    firstError = fail(Code::TooSmall,
                      "image is " + std::to_string(image.size()) + " bytes, shorter than the " +
                          std::to_string(kSdatSignatureSize) + "-byte SDAT signature",
                      0);
    return;
  }
  bool haveError = false;
  std::size_t pos = 0;
  while (pos + kSdatSignatureSize <= image.size()) {
    const void* found = std::memchr(image.data() + pos, 'S', image.size() - pos);
    if (found == nullptr) break;
    const auto* byteAt = static_cast<const std::uint8_t*>(found);
    const std::size_t candidate = static_cast<std::size_t>(byteAt - image.data());
    if (candidate + kSdatSignatureSize > image.size()) break;
    if (candidate <= 0xFFFFFFFFu && matchesSignature(image, candidate)) {
      sawSignature = true;
      Layout candidateLayout;
      Error candidateError;
      if (validateAt(image, static_cast<std::uint32_t>(candidate), candidateLayout, candidateError)) {
        candidates.push_back(candidateLayout);
      } else if (!haveError) {
        firstError = std::move(candidateError);
        haveError = true;
      }
    }
    pos = candidate + 1;
  }
}

// Pick the archive a caller means. Exactly one validated candidate is the archive; several are resolved by
// the documented law (docs/121 §1.5): prefer the one that ends the image (these rips append the game's SDAT
// to a shared host image), otherwise report the candidates instead of guessing.
bool locate(std::span<const std::uint8_t> image, Layout& lay, Error& err) {
  std::vector<Layout> candidates;
  bool sawSignature = false;
  Error firstError;
  scanCandidates(image, candidates, sawSignature, firstError);
  if (candidates.empty()) {
    if (sawSignature) {
      err = std::move(firstError);
    } else {
      err = fail(Code::BadSignature,
                 "no SDAT signature (\"SDAT\" + 0xFFFE + version 0x0100) in an image of " +
                     std::to_string(image.size()) + " bytes",
                 0);
    }
    return false;
  }
  if (candidates.size() == 1) {
    lay = candidates.front();
    return true;
  }
  std::vector<const Layout*> endingAtImageEnd;
  for (const Layout& candidate : candidates) {
    if (static_cast<std::uint64_t>(candidate.base) + candidate.sizeWord == image.size()) {
      endingAtImageEnd.push_back(&candidate);
    }
  }
  if (endingAtImageEnd.size() == 1) {
    lay = *endingAtImageEnd.front();
    return true;
  }
  std::string list;
  for (const Layout& candidate : candidates) {
    if (!list.empty()) list += ", ";
    list += hex32(candidate.base);
    if (static_cast<std::uint64_t>(candidate.base) + candidate.sizeWord == image.size()) {
      list += " (ends the image)";
    }
  }
  err = fail(Code::CorruptHeader,
             std::to_string(candidates.size()) + " SDAT candidates validate (" + list +
                 ") and the selection law cannot choose one",
             candidates.front().base);
  return false;
}

// The raw record offsets of a validated table, or an empty vector for an absent table.
std::vector<std::uint32_t> readRecordOffsets(std::span<const std::uint8_t> image, std::size_t blockAt,
                                             std::uint32_t blockSize, std::uint32_t fieldAt) {
  std::vector<std::uint32_t> offsets;
  const std::uint32_t rel = readU32(image, blockAt + fieldAt);
  if (rel == 0 || blockAt + rel + 4 > image.size()) return offsets;
  const std::uint32_t count = readU32(image, blockAt + rel);
  if (count > (blockSize - rel - 4) / 4) return offsets;
  offsets.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    offsets.push_back(readU32(image, blockAt + rel + 4 + 4 * static_cast<std::size_t>(i)));
  }
  return offsets;
}

// A validated name table as byte strings, in record order. Offset 0 (and any out-of-range slot that
// validation would have refused) is the empty name. Bytes are copied verbatim; no transcoding happens in
// this layer (a Shift-JIS name is still a byte string the UI layer may decode later).
std::vector<std::string> readNameTable(std::span<const std::uint8_t> image, std::size_t blockAt,
                                       std::uint32_t blockSize, std::uint32_t fieldAt) {
  std::vector<std::string> names;
  const auto offsets = readRecordOffsets(image, blockAt, blockSize, fieldAt);
  names.reserve(offsets.size());
  for (const std::uint32_t nameAt : offsets) {
    if (nameAt == 0 || nameAt >= blockSize) {
      names.emplace_back();
      continue;
    }
    const std::size_t limit = std::min<std::size_t>(kMaxNameBytes, blockSize - nameAt);
    std::size_t length = 0;
    while (length < limit && image[blockAt + nameAt + length] != 0) ++length;
    const char* text = reinterpret_cast<const char*>(image.data() + blockAt + nameAt);
    names.emplace_back(text, length);
  }
  return names;
}

}  // namespace

Sdat::Sdat(std::span<const std::uint8_t> image, std::uint32_t imageVma, std::uint32_t sdatOffset)
    : image_(image), imageVma_(imageVma), sdatOffset_(sdatOffset) {}

Result<Sdat> Sdat::parse(std::span<const std::uint8_t> image, std::uint32_t imageVma) {
  Result<Sdat> out{};
  Layout lay;
  Error err;
  if (!locate(image, lay, err)) {
    out.error = std::move(err);
    return out;
  }

  // The layout validated; build the record arrays the contract exposes. Every read below is inside a
  // range validation has already proven, so none of them can run off the image.
  Sdat sdat(image, imageVma, lay.base);
  sdat.sizeWord_ = lay.sizeWord;
  sdat.fatFileCount_ = lay.fatFileCount;
  sdat.fatStride_ = lay.fatStride;
  sdat.symbOffset_ = lay.symb.offset;
  sdat.infoOffset_ = lay.info.offset;
  sdat.fatOffset_ = lay.fat.offset;
  sdat.fileOffset_ = lay.file.offset;

  const std::size_t symbAt = static_cast<std::size_t>(lay.base) + lay.symb.offset;
  const std::size_t infoAt = static_cast<std::size_t>(lay.base) + lay.info.offset;

  const std::vector<std::string> seqNames = readNameTable(image, symbAt, lay.symb.size, 0x08);
  const auto seqOffsets = readRecordOffsets(image, infoAt, lay.info.size, 0x08);
  const auto bankOffsets = readRecordOffsets(image, infoAt, lay.info.size, 0x10);
  const auto waveOffsets = readRecordOffsets(image, infoAt, lay.info.size, 0x14);

  sdat.sequences_.reserve(seqOffsets.size());
  for (std::size_t i = 0; i < seqOffsets.size(); ++i) {
    SdatSequenceRecord record;
    record.index = static_cast<int>(i);
    if (seqOffsets[i] != 0) {
      const std::size_t at = infoAt + seqOffsets[i];
      record.fileId = readU16(image, at);
      record.bankId = readU16(image, at + 4);
      record.volume = static_cast<int>(image[at + 6]);
    }
    if (i < seqNames.size()) record.name = seqNames[i];
    sdat.sequences_.push_back(std::move(record));
  }

  sdat.banks_.reserve(bankOffsets.size());
  for (std::size_t i = 0; i < bankOffsets.size(); ++i) {
    SdatBankRecord record;
    record.index = static_cast<int>(i);
    if (bankOffsets[i] != 0) {
      const std::size_t at = infoAt + bankOffsets[i];
      record.fileId = readU16(image, at);
      for (std::size_t w = 0; w < 4; ++w) {
        record.waveArchiveIds[w] = readU16(image, at + 4 + 2 * w);
      }
    }
    sdat.banks_.push_back(record);
  }

  sdat.waveArchives_.reserve(waveOffsets.size());
  for (std::size_t i = 0; i < waveOffsets.size(); ++i) {
    SdatWaveArchiveRecord record;
    record.index = static_cast<int>(i);
    if (waveOffsets[i] != 0) {
      record.fileId = readU16(image, infoAt + waveOffsets[i]);
    }
    sdat.waveArchives_.push_back(record);
  }

  sdat.valid_ = true;
  out.value = std::move(sdat);
  return out;
}

// An IN-RANGE record is always returned, including an empty slot (fileId 0xFFFF): the slot is a real
// record and `hasFile()` answers whether it names a file. Only an index outside the array is null.
const SdatSequenceRecord* Sdat::sequence(int index) const noexcept {
  if (!valid_ || index < 0 || static_cast<std::size_t>(index) >= sequences_.size()) return nullptr;
  return &sequences_[static_cast<std::size_t>(index)];
}

const SdatBankRecord* Sdat::bank(int index) const noexcept {
  if (!valid_ || index < 0 || static_cast<std::size_t>(index) >= banks_.size()) return nullptr;
  return &banks_[static_cast<std::size_t>(index)];
}

const SdatWaveArchiveRecord* Sdat::waveArchive(int index) const noexcept {
  if (!valid_ || index < 0 || static_cast<std::size_t>(index) >= waveArchives_.size()) return nullptr;
  return &waveArchives_[static_cast<std::size_t>(index)];
}

// The FAT entry's body, exactly as the archive stores it: offset relative to the SDAT base, size in
// bytes. Empty for an out-of-range id, an empty entry, or an entry outside the archive's size word.
std::span<const std::uint8_t> Sdat::fileBytes(int fileId) const noexcept {
  if (!valid_ || fileId < 0 || static_cast<std::uint32_t>(fileId) >= fatFileCount_) return {};
  const std::size_t entry = static_cast<std::size_t>(sdatOffset_) + fatOffset_ + kFatHeaderBytes +
                            static_cast<std::size_t>(fatStride_) * static_cast<std::uint32_t>(fileId);
  if (!fits(image_, entry, 8)) return {};
  const std::uint32_t offset = readU32(image_, entry);
  const std::uint32_t size = readU32(image_, entry + 4);
  if (size == 0) return {};
  const std::size_t archiveEnd = std::min<std::size_t>(
      image_.size(), static_cast<std::size_t>(sdatOffset_) + static_cast<std::size_t>(sizeWord_));
  const std::size_t at = static_cast<std::size_t>(sdatOffset_) + offset;
  if (at >= archiveEnd || size > archiveEnd - at) return {};
  return image_.subspan(at, size);
}

SdatFileType Sdat::fileType(int fileId) const noexcept {
  if (!valid_ || fileId < 0 || static_cast<std::uint32_t>(fileId) >= fatFileCount_) {
    return SdatFileType::Unknown;
  }
  const std::size_t entry = static_cast<std::size_t>(sdatOffset_) + fatOffset_ + kFatHeaderBytes +
                            static_cast<std::size_t>(fatStride_) * static_cast<std::uint32_t>(fileId);
  if (!fits(image_, entry, 8)) return SdatFileType::Unknown;
  if (readU32(image_, entry + 4) == 0) return SdatFileType::Empty;  // a zero-size FAT slot
  const std::span<const std::uint8_t> body = fileBytes(fileId);
  if (body.empty()) return SdatFileType::Unknown;
  if (matches(body, 0, "SSEQ")) return SdatFileType::Sequence;
  if (matches(body, 0, "SBNK")) return SdatFileType::Bank;
  if (matches(body, 0, "SWAR")) return SdatFileType::WaveArchive;
  // The empty slots these rips carry are NOT zero-size: CT has 24 zero-FILLED bodies with real sizes
  // (measured 1.4 KB .. 107 KB), FF3 216, FF4 1. They are reported as Empty so a census can say how
  // many FAT entries carry no file even though the entry has a size.
  const std::size_t probe = std::min<std::size_t>(4, body.size());
  bool zeroFilled = true;
  for (std::size_t i = 0; i < probe; ++i) {
    if (body[i] != 0) {
      zeroFilled = false;
      break;
    }
  }
  return zeroFilled ? SdatFileType::Empty : SdatFileType::Unknown;
}

// The sequence record's SSEQ body. Empty when the record slot is empty, the FAT target is not a sequence,
// or the file body does not fit the archive — the importer reports that instead of decoding bytes.
std::span<const std::uint8_t> Sdat::sequenceFile(int recordIndex) const noexcept {
  const SdatSequenceRecord* record = sequence(recordIndex);
  if (record == nullptr || !record->hasFile()) return {};
  const std::span<const std::uint8_t> bytes = fileBytes(record->fileId);
  if (bytes.size() < 4 || !matches(bytes, 0, "SSEQ")) return {};
  return bytes;
}

std::span<const std::uint8_t> Sdat::bankFile(int bankRecordIndex) const noexcept {
  const SdatBankRecord* record = bank(bankRecordIndex);
  if (record == nullptr || !record->hasFile()) return {};
  const std::span<const std::uint8_t> bytes = fileBytes(record->fileId);
  if (bytes.size() < 4 || !matches(bytes, 0, "SBNK")) return {};
  return bytes;
}

std::span<const std::uint8_t> Sdat::waveArchiveFile(int waveRecordIndex) const noexcept {
  const SdatWaveArchiveRecord* record = waveArchive(waveRecordIndex);
  if (record == nullptr || !record->hasFile()) return {};
  const std::span<const std::uint8_t> bytes = fileBytes(record->fileId);
  if (bytes.size() < 4 || !matches(bytes, 0, "SWAR")) return {};
  return bytes;
}

// THE THREE FINGERPRINTS are the ones docs/121 §3.4 records, read off the sequence names inside the
// archive itself (so game identity is structural, not a file-name check):
//   ctds  — `BGM_00`..`BGM_60` followed by `SE_000`..  (BGM_ plus SE_ names)
//   ff3ds — `BGM00_MID`, then `BGM01`..               (BGM + two digits)
//   ff4ds — real track titles (`Prelude`, `Redwings`, ...)
// Any other DS game matches none and gets the empty id (the generic "nds" row).
std::string Sdat::gameId() const {
  if (!valid_) return {};
  bool ctBgm = false;
  bool ctSe = false;
  bool ff3Bgm = false;
  bool ff4Prelude = false;
  bool ff4Redwings = false;
  for (const SdatSequenceRecord& record : sequences_) {
    const std::string& name = record.name;
    if (name.empty()) continue;
    if (name.size() >= 4 && name.compare(0, 4, "BGM_") == 0) ctBgm = true;
    else if (name.size() >= 3 && name.compare(0, 3, "SE_") == 0) ctSe = true;
    else if (name.size() >= 5 && name.compare(0, 5, "BGM00") == 0) ff3Bgm = true;
    else if (name.size() >= 3 && name.compare(0, 3, "BGM") == 0 && name.size() >= 5 &&
             name[3] >= '0' && name[3] <= '9' && name[4] >= '0' && name[4] <= '9') {
      ff3Bgm = true;
    }
    if (name == "Prelude") ff4Prelude = true;
    if (name == "Redwings") ff4Redwings = true;
  }
  if (ctBgm && ctSe) return "ctds";
  if (ff3Bgm) return "ff3ds";
  if (ff4Prelude && ff4Redwings) return "ff4ds";
  return {};
}

std::string_view Sdat::gameDisplayName(std::string_view gameId) noexcept {
  if (gameId == "ctds") return "Chrono Trigger DS";
  if (gameId == "ff3ds") return "Final Fantasy III DS";
  if (gameId == "ff4ds") return "Final Fantasy IV DS";
  return {};
}

// One deterministic line for the import report: record counts per array and FAT file counts per type.
std::string Sdat::censusText() const {
  if (!valid_) return "no SDAT archive";
  std::size_t withFiles = 0;
  for (const SdatSequenceRecord& record : sequences_) {
    if (record.hasFile()) ++withFiles;
  }
  std::size_t banksWithFiles = 0;
  for (const SdatBankRecord& record : banks_) {
    if (record.hasFile()) ++banksWithFiles;
  }
  std::size_t wavesWithFiles = 0;
  for (const SdatWaveArchiveRecord& record : waveArchives_) {
    if (record.hasFile()) ++wavesWithFiles;
  }
  int seqFiles = 0;
  int bankFiles = 0;
  int waveFiles = 0;
  int emptyFiles = 0;
  int unknownFiles = 0;
  for (std::uint32_t fileId = 0; fileId < fatFileCount_; ++fileId) {
    switch (fileType(static_cast<int>(fileId))) {
      case SdatFileType::Sequence: ++seqFiles; break;
      case SdatFileType::Bank: ++bankFiles; break;
      case SdatFileType::WaveArchive: ++waveFiles; break;
      case SdatFileType::Empty: ++emptyFiles; break;
      case SdatFileType::Unknown: ++unknownFiles; break;
    }
  }
  return std::to_string(sequences_.size()) + " sequence records (" + std::to_string(withFiles) +
         " with files), " + std::to_string(banks_.size()) + " bank records (" +
         std::to_string(banksWithFiles) + " with files), " + std::to_string(waveArchives_.size()) +
         " wave-archive records (" + std::to_string(wavesWithFiles) + " with files); " +
         std::to_string(fatFileCount_) + " FAT files (" + std::to_string(seqFiles) + " SSEQ, " +
         std::to_string(bankFiles) + " SBNK, " + std::to_string(waveFiles) + " SWAR, " +
         std::to_string(emptyFiles) + " empty, " + std::to_string(unknownFiles) + " unknown)";
}

bool looksLikeSdatImage(std::span<const std::uint8_t> image) noexcept {
  try {
    // Detection is "does this image carry at least one archive whose header, block table, block
    // signatures, record arrays, derived FAT stride and name strings all validate?" — the ambiguity of
    // several candidates is a parse-time selection problem, not a reason to reject the image here.
    std::vector<Layout> candidates;
    bool sawSignature = false;
    Error firstError;
    scanCandidates(image, candidates, sawSignature, firstError);
    return !candidates.empty();
  } catch (...) {
    // A noexcept driver probe must answer false, never terminate: allocation failure inside validation is
    // the only way out of `scanCandidates`.
    return false;
  }
}

}  // namespace akseq::codec::nds
