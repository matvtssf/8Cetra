// Akao Sequencer — Nintendo DS "Nitro" sound: the SDAT archive (container half).
//
// WHAT THIS IS. A DS game's sound data lives in one SDAT archive: a small header, a symbol table, three
// record arrays (sequences, banks, wave archives), a file-allocation table and the files themselves. The
// 2SF rips in this repository put that SDAT inside a `.2sflib` (the PSF-family container's program), and
// each `.mini2sf` song is a two-byte patch that selects one SDAT sequence. `nds_seq.h` decodes the
// sequences, `nds_bank.h` the instruments/samples, and `nds_import.h` turns both into the FF7-shaped
// model this project plays.
//
// THE LAYOUT IS MEASURED, NOT ASSUMED (docs/121 §2/§3 has the derivation, the [M]/[C] tags and the
// per-game block table). Measured over DS/CT, DS/FF3 and DS/FF4:
//
//   SDAT:  0x00 "SDAT" 0xFFFE 0x0100     (the version word in the signature)
//          0x08 u32 fileSize             (the SDAT's own size; the merged image may carry more before it)
//          0x0C u16 headerSize (0x40)   0x0E u16 numBlocks (4)
//          0x10 four x (u32 blockOffset, u32 blockSize), relative to the SDAT base, in block order
//          SYMB, INFO, FAT, FILE
//   SYMB:  +0x08 u32 seqNameTable (rel SYMB), +0x10 bankNameTable, +0x14 waveArchiveNameTable
//          a name table is `u32 count` then `count` x u32 offsets (rel SYMB) to NUL-terminated strings
//   INFO:  +0x08 u32 seqTable (rel INFO), +0x10 bankTable, +0x14 waveArchiveTable
//          a table is `u32 count` then `count` x u32 record offsets (rel INFO)
//          SEQ record:  u16 fileId, u16 unknown, u16 bankId, u8 volume, u8 channelPriority,
//                       u8 playerPriority, u8 player        (fileId 0xFFFF = an empty record)
//          BNK record:  u16 fileId, u16 unknown, u16 waveArchiveId[4]
//          WAR record:  u16 fileId, u16 unknown
//   FAT:   +0x08 u32 numFiles, entries at +0x0C, SIXTEEN bytes each:
//          u32 fileOffset (rel SDAT), u32 fileSize, 8 unused bytes
//          THE 16-BYTE ENTRY IS A PROPERTY OF THESE RIP TEMPLATES, NOT THE NITRO SPEC: the spec's entry
//          is 8 bytes. The stride is therefore DERIVED from the FAT block size and the file count and
//          validated (8 or 16 accepted, anything else is a refusal), so a standard 8-byte SDAT parses
//          too and a malformed one cannot be read out of bounds.
//   FILE:  "FILE" + u32 size + u32 numFiles, then the file bodies, 4-byte aligned
//   SEQ:   a fat file whose body is the SSEQ chunk (`nds_seq.h`)
//
// THE SONG SELECTION. A `.mini2sf` program is `u32 loadAddress=0x000D0FC0, u32 dataSize=2, u16 index`.
// THE u16 IS THE ZERO-BASED INFO/SEQ RECORD INDEX (the Nitro "sequence number"), and the record's
// `fileId` selects the FAT file. It is NOT the FAT ordinal: FF4's 66 record slots include 10 empty ones
// (fileId 0xFFFF) and those are EXACTLY the 10 missing `.mini2sf` indices; FF3's 59 records are fully
// used and its indices are exactly 0..58; CT's 70 unique indices are a subset of its 97 BGM records.
// All 186 fixture songs resolve under this law and no other (the FAT-ordinal reading matches 1 of 56 FF4
// SYMB titles against the tag titles, against 38 exact for the record-index reading).
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::nds {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// Every length below is in bytes, and every offset a caller sees is an offset into the IMAGE the SDAT
// was found in (so it can be compared with `Program::image` and reported to a user).
inline constexpr std::size_t kSdatSignatureSize = 8;  // "SDAT" 0xFF 0xFE 0x00 0x01
inline constexpr std::uint32_t kNoFile = 0xFFFFu;     // a record's "no file" fileId

// One INFO/SEQ record: the thing a `.mini2sf`'s u16 indexes.
struct SdatSequenceRecord {
  int index = 0;              // the record's own position (the mini2sf index)
  std::uint16_t fileId = kNoFile;
  std::uint16_t bankId = 0;   // the SBNK record this sequence plays through
  int volume = 127;           // 0..127, the player volume the record asks for (not used by the import)
  std::string name;           // SYMB name ("BGM_0D", "Prelude"), empty when the archive carries none
  [[nodiscard]] bool hasFile() const noexcept { return fileId != kNoFile; }
};

// One INFO/BNK record.
struct SdatBankRecord {
  int index = 0;
  std::uint16_t fileId = kNoFile;
  std::uint16_t waveArchiveIds[4] = {kNoFile, kNoFile, kNoFile, kNoFile};
  [[nodiscard]] bool hasFile() const noexcept { return fileId != kNoFile; }
};

// One INFO/WAR record.
struct SdatWaveArchiveRecord {
  int index = 0;
  std::uint16_t fileId = kNoFile;
  [[nodiscard]] bool hasFile() const noexcept { return fileId != kNoFile; }
};

// WHAT KIND OF FILE A FAT ENTRY CARRIES, from its first four bytes. Useful for census/reporting and for
// refusing a mis-typed reference by name instead of decoding garbage.
enum class SdatFileType : std::uint8_t {
  Unknown = 0,
  Sequence,      // "SSEQ"
  Bank,          // "SBNK"
  WaveArchive,   // "SWAR"
  Empty,         // a zero-filled FAT slot (CT has 24)
};

// The parsed archive. It is a VIEW over the image bytes it was parsed from (no copies), so a caller must
// keep the image alive for as long as it uses the archive — the importer does exactly that.
class Sdat {
 public:
  Sdat() = default;
  Sdat(std::span<const std::uint8_t> image, std::uint32_t imageVma, std::uint32_t sdatOffset);

  // Locate the archive in an image by SIGNATURE + VALIDATION (never by a hard-coded offset): the
  // signature, the header size (0x40), the four block minimum, the symbol/INFO/FAT/FILE signatures,
  // the SDAT's own file-size word and the record arrays' bounds. Returns the archive, or an error that
  // names the first failed check. An SDAT that is not at offset 0 is normal: in these rips the archive
  // is appended to a shared host image at 0xE919C (954,780) in all three sets, and that offset is a
  // property of one rip template, not of the format.
  [[nodiscard]] static Result<Sdat> parse(std::span<const std::uint8_t> image,
                                          std::uint32_t imageVma);

  [[nodiscard]] bool valid() const noexcept { return valid_; }
  [[nodiscard]] std::uint32_t offset() const noexcept { return sdatOffset_; }        // image offset
  [[nodiscard]] std::uint32_t imageVma() const noexcept { return imageVma_; }
  [[nodiscard]] std::uint32_t sizeWord() const noexcept { return sizeWord_; }
  [[nodiscard]] std::uint32_t fatFileCount() const noexcept { return fatFileCount_; }

  [[nodiscard]] std::span<const SdatSequenceRecord> sequences() const noexcept { return sequences_; }
  [[nodiscard]] std::span<const SdatBankRecord> banks() const noexcept { return banks_; }
  [[nodiscard]] std::span<const SdatWaveArchiveRecord> waveArchives() const noexcept {
    return waveArchives_;
  }

  // A record lookup that answers null rather than pretending: an index outside the array or a record
  // with no file is a real state (CT has 3 empty sequence slots, FF4 has 10).
  [[nodiscard]] const SdatSequenceRecord* sequence(int index) const noexcept;
  [[nodiscard]] const SdatBankRecord* bank(int index) const noexcept;
  [[nodiscard]] const SdatWaveArchiveRecord* waveArchive(int index) const noexcept;

  // A FAT file's body, empty when the index is out of range, the entry is empty, or the entry's range
  // does not fit the archive. The returned span points into the image.
  [[nodiscard]] std::span<const std::uint8_t> fileBytes(int fileId) const noexcept;
  [[nodiscard]] SdatFileType fileType(int fileId) const noexcept;

  // The SSEQ bytes a sequence record selects (empty when the record has no file or the file is not a
  // sequence). `sequenceFile()` is what `decodeSseq()` consumes.
  [[nodiscard]] std::span<const std::uint8_t> sequenceFile(int recordIndex) const noexcept;

  // The SBNK bytes a bank record selects / the SWAR bytes a wave-archive record selects.
  [[nodiscard]] std::span<const std::uint8_t> bankFile(int bankRecordIndex) const noexcept;
  [[nodiscard]] std::span<const std::uint8_t> waveArchiveFile(int waveRecordIndex) const noexcept;

  // THE GAME'S IDENTITY, from the archive's own SYMB names: "ctds" (names `BGM_00`..`BGM_60` then
  // `SE_000`..), "ff3ds" (`BGM00_MID`, `BGM01`..), "ff4ds` (game titles such as `Prelude`, `Redwings`),
  // empty when the names match none of the three. The names ARE part of the image, so this is structural
  // and not a file-name check; docs/121 §3 records the three fingerprints and why a different DS game
  // gets no id here (other DS games are out of scope for this round).
  [[nodiscard]] std::string gameId() const;
  // The display name for a game id ("Chrono Trigger DS"), or empty. Untranslated: this labels a
  // provenance field, like a format identifier.
  [[nodiscard]] static std::string_view gameDisplayName(std::string_view gameId) noexcept;

  // A one-line census for the import report: records/files per type. Deterministic.
  [[nodiscard]] std::string censusText() const;

 private:
  std::span<const std::uint8_t> image_{};
  std::uint32_t imageVma_ = 0;
  std::uint32_t sdatOffset_ = 0;
  std::uint32_t sizeWord_ = 0;
  std::uint32_t fatFileCount_ = 0;
  std::uint32_t fatStride_ = 0;
  std::uint32_t symbOffset_ = 0;
  std::uint32_t infoOffset_ = 0;
  std::uint32_t fatOffset_ = 0;
  std::uint32_t fileOffset_ = 0;
  std::vector<SdatSequenceRecord> sequences_;
  std::vector<SdatBankRecord> banks_;
  std::vector<SdatWaveArchiveRecord> waveArchives_;
  bool valid_ = false;
};

// Cheap structural detection for a driver's `canRead`: a VALIDATED SDAT (not just the signature — a
// false positive would claim an FF7/FF9 image). Never decodes a sequence.
[[nodiscard]] bool looksLikeSdatImage(std::span<const std::uint8_t> image) noexcept;

}  // namespace akseq::codec::nds
