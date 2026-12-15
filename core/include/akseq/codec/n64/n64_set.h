// Akao Sequencer — Nintendo 64 "Audioseq" family: the set image (one in-memory container).
//
// WHAT THIS IS. An extracted N64 audio set is several kinds of blob: the sequence(s), the game's descriptor
// tables, one or more soundfonts, one or two sample banks, and — on the SM64 ABI — its sample-bank sets. The
// driver contract hands a driver ONE byte span, so this module packs those blobs into one deterministic,
// in-memory bundle (`N64SetImage`), and parses such a bundle back. It is the container the extracted-set
// route (docs/167 §167.8.3, docs/168 N4a) and the raw-ROM locator (docs/167 §167.2.9, N5) both produce, so
// the importer sees ONE input type (docs/167 §167.2.8, decision D-2/Q1).
//
// WHAT IT IS NOT. `n64_set` deliberately does no game-format parsing: it copies spans and validates its own
// envelope. Every sequence/opcode/ADPCM fact stays in `mml_seq`/`mml_abi`/`n64_bank` (docs/167 §167.2.8).
// The descriptor payload below is this container's own sub-format (AudioTable records + the flat sequence
// font list), not the games' runtime structures.
//
// WIRE FORMAT (little-endian; 4-byte aligned; docs/167 §167.2.8):
//
//   offset 0   "N64S" (4 bytes)         magic
//   offset 4   u32 version             kN64SetVersion (1)
//   offset 8   u32 blobCount
//   offset 12  u32 abiHint             MmlAbiId value (Unknown/Sm64/Oot/Mm)
//   offset 16  u32 flags               version 1 defines no flags; must be 0
//   offset 20  blobCount × 16-byte records, in the image's own (canonical) order:
//              u32 kind               N64BlobKind
//              u32 offset             from the image start; 4-byte aligned; >= end of the blob table
//              u32 size
//              u32 reserved           must be 0
//   then the blob payloads, in table order, each 4-byte aligned with zero padding between them.
//
// The builder is CANONICAL: blobs are ordered by `N64BlobKind` value (AudioTables, Sequence, Soundfont,
// SampleBank, SfxTable, EngineTable) and, inside one kind, by caller order. Two callers handing the same
// content in different kind orders therefore produce byte-identical images; `parseSetImage` accepts any
// table order (a `.8CT` anchor or another writer's bytes), the builder's order is only for determinism.
//
// THE DESCRIPTOR BLOB (kind AudioTables). Its payload carries the game's decoded table descriptors plus the
// flat per-sequence font list; it is what `n64_bank` uses for record counts and what resolves a sequence's
// fonts without the ROM (docs/167 §167.2.5/§167.2.8, docs/166 §3). Payload layout (little-endian):
//
//   offset 0   "N64D" (4 bytes)         magic
//   offset 4   u32 version             kN64AudioTablesVersion (1)
//   offset 8   u32 abiHint             mirrors the set's abiHint
//   offset 12  u32 tableCount
//   then tableCount × 24-byte records:
//              u32 kind               N64DescriptorKind
//              u32 entryCount
//              u32 entryOffset        from the payload start; 0 when entryCount == 0
//              u32 auxOffset          from the payload start; 0 when auxSize == 0
//              u32 auxSize
//              u32 reserved           must be 0
//   then entryCount × 16-byte N64DescriptorEntry records (grouped per table, in record order)
//   then aux byte arrays (8-bit, no alignment requirement).
//
// One N64DescriptorEntry is the decoded form of a Zelda64 AudioTableEntry (docs/166 §3.1/§3.2) or an
// SM64 `(offset, length)` pair (`sound_data.ctl`/`.tbl` headers, `sequences.bin` ALSeqFile entries):
//
//   u32 romAddr        AudioTable record offset, or the pair's offset
//   u32 size
//   s8  medium         AudioStorageMedium (2 = cart); 0 on the SM64 tables where it has no meaning
//   s8  cachePolicy
//   s16 shortData1     sample-bank ids, or 0
//   s16 shortData2     numInstruments<<8 | numDrums, or 0
//   s16 shortData3     numSfx, or 0
//
// THE EXTRACTED-DIRECTORY ROLES this loader recognises (docs/167 §167.8.3, docs/168 N4a). It accepts the
// research/census extraction layouts of BOTH games, which are the layouts the project's own extractors write
// (`scratch/n64/work/census/{sm64,oot}`, documented in docs/170 §2/§3 as file names + sizes only; no game
// bytes live in this product):
//
//   Zelda64 (OoT/MM, ABI Oot/Mm)          role
//     segments/Audioseq                   required; sequence segment bytes (tiling check against seq/*.aseq)
//     segments/Audiobank                  required; Soundfont blob (all soundfonts, one blob)
//     segments/Audiotable                 required; SampleBank blob (all sample banks, one blob)
//     seq/seq_<id>[.prg].aseq             one Sequence blob per file, ordered by numeric <id>
//     segments/code                       optional; only used to discover the three AudioTables by their
//                                         exact tiling of the three segment sizes, and to derive the
//                                         gSequenceFontTable between soundfont table and sequence table
//     segments/sequence_font_table.bin    optional; authoritative font-list bytes (checked against derived)
//     tables/audio_tables.bin             optional; a pre-built descriptor payload overrides discovery
//
//   SM64 (ABI Sm64)                       role
//     sound_data.ctl                      required; Soundfont blob (bank descriptors + envelopes/ADSR)
//     sound_data.tbl                      required; SampleBank blob (VADPCM samples)
//     sequences/*.m64, sequences/*.bin    one Sequence blob per file; id = leading hex digits of the name
//     sequences.bin.header.bin            optional; ALSeqFile header (revision, count, {offset,len})
//     bank_sets.bin                       optional; raw gBankSetsData bytes (Sm64BankSets aux)
//     tables/audio_tables.bin             optional; a pre-built descriptor payload overrides the header work
//
// The loader is tolerant about *what else* a directory holds (manifests, ROM copies, logs): it reads only the
// named roles and reports what it took in `detail`. It is strict about what it reads: a malformed header, a
// sequence id gap, a duplicate id, a truncated record, or a requested ABI that contradicts the recognised
// layout is a named `base::Result` error, never a silent half-set.
//
// EVIDENCE. Wire/descriptor layouts: docs/167 §167.2.8 (decided). Extracted layouts and table formats:
// docs/166 §2/§3 (Zelda64 AudioTables + gSequenceFontTable), docs/165 §2/§10 (SM64 ctl/tbl/sequences.bin/
// bank_sets chain), verified against the local census extractions (docs/170 §10) — the discovery rule in
// `buildSetFromExtractedFiles` was validated on the real OoT code segment (three tables found, each tiling
// exactly one segment, gSequenceFontTable = 448 bytes) and on the real SM64 headers (ctl/tbl version words
// 1/2, 38 entries each; sequences.bin header revision 3 / 35 entries matching the 35 files).
//
// This module reads user-provided directories read-only, writes no files, has no UI and no globals
// (docs/83 §2; docs/167 §167.8.3 "no temp files, no committed game data").

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// ---- the set envelope (docs/167 §167.2.8) ------------------------------------------------

// "N64S" read as a little-endian u32.
inline constexpr std::uint32_t kN64SetMagic = 0x5334364Eu;
inline constexpr std::uint32_t kN64SetVersion = 1u;
inline constexpr std::uint32_t kN64SetHeaderBytes = 20u;
inline constexpr std::uint32_t kN64SetBlobRecordBytes = 16u;
// Envelope sanity bounds: a malformed count must be refused by name before it can drive an allocation.
inline constexpr std::uint32_t kN64SetMaxBlobs = 4096u;
inline constexpr std::uint32_t kN64SetMaxBytes = 256u * 1024u * 1024u;

// The blob kinds of the set image (docs/167 §167.2.8). The numeric values are the WIRE values; do not
// renumber without bumping kN64SetVersion.
enum class N64BlobKind : std::uint32_t {
  AudioTables = 0,  // the game's decoded descriptor tables + flat sequence font list (the N64D payload)
  Sequence = 1,     // one sequence binary (.m64 / .aseq)
  Soundfont = 2,    // one soundfont container (Zelda64: one Audiobank; SM64: sound_data.ctl)
  SampleBank = 3,   // sample data (Zelda64: one Audiotable; SM64: sound_data.tbl)
  SfxTable = 4,     // a separate SFX table; empty/absent on the Zelda64 ABI (SFX lives in the soundfonts)
  EngineTable = 5,  // provenance text; never parsed for music
  // CONKER's inflated `B1` control graph (bank 0x17 entry 0 after its RZIP step). It rides as a blob of its
  // own because it is the bank's pointer vocabulary: the external bank data travels in `Soundfont` and the
  // VADPCM store in `SampleBank`, exactly as the other two models carry theirs.
  ConkerControl = 6,
  // CONKER'S STREAMED MP3 VOICES (2026-12-14): one blob per stream a sequence's CC26/27 pair names,
  // payload = 4-byte big-endian resource id + the original bank-0x16 stream bytes. `conker_mp3.h` owns
  // the payload; the import decodes each triggered stream to PCM once. Kept as its own kind so a set
  // built from the cartridge is portable without the 23 MB stream bank.
  ConkerMp3 = 7,
};

inline constexpr std::uint32_t kN64BlobKindCount = 8u;

// The kind's wire name ("AudioTables", "Sequence", ...), or "Unknown".
[[nodiscard]] const char* n64BlobKindName(N64BlobKind kind) noexcept;

// A blob's description inside a built or parsed image. `offset`/`size` are the wire values (offsets are from
// the image start); `name` is out-of-band metadata (the source's own name when it has one) and is NOT
// serialised — a parsed image has empty names. `N64SetImage::blob()` is the accessor that reads payloads.
struct N64SetBlob {
  N64BlobKind kind = N64BlobKind::Sequence;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  std::string name;
};

// The built (or parsed) bundle. `bytes` is the whole image and the only thing a driver reads; `blobs`
// describes slices of it and never owns separate payloads.
struct N64SetImage {
  std::vector<std::uint8_t> bytes;  // the built bundle (wire format above)
  MmlAbiId abiHint = MmlAbiId::Unknown;
  std::uint32_t flags = 0;  // wire flags; version 1 defines none, so a built image has 0
  std::string sourceName;   // "Super Mario 64 (USA)", "extracted: <dir>", ... (report only, not serialised)
  std::string locatorNote;  // how the spans were found/validated (report only, not serialised)
  std::vector<N64SetBlob> blobs;

  // IN-MEMORY HINT, NOT PART OF THE WIRE FORMAT: how the compact-MIDI bank's pointers are written. The value
  // is the `ConkerBankPointers` enumerator (0 = RareEncoded, 1 = PlainOffsets, 2 = PlainOffsetsDirect,
  // 3 = PlainOffsetsAtBase, 4 = BanjoTooieFlat). A USF image whose bank was rebuilt from the save state's
  // loaded ALBank sets 2 (plain offsets, frames at +0); every other source leaves 0 so the importer's family
  // choice is unchanged. A parsed wire image carries no such field and takes the family default.
  std::uint8_t compactBankPointers = 0;

  // The `index`-th blob of `kind` in this image, or an EMPTY span when `index` is out of range for that kind
  // (bounds-checked: no pointer arithmetic on a bad index; docs/167 §167.2.8).
  [[nodiscard]] std::span<const std::uint8_t> blob(N64BlobKind kind, int index = 0) const;
  // How many blobs of `kind` this image carries.
  [[nodiscard]] std::size_t blobCount(N64BlobKind kind) const;
};

// One named input span for the builder. The bytes are copied into the image; the caller keeps ownership of
// its own buffer (the user's/extracted bytes stay the native anchor, docs/167 §167.8.3).
struct N64SetInput {
  N64BlobKind kind = N64BlobKind::Sequence;
  std::string name;
  std::span<const std::uint8_t> bytes;
};

// Build a set image from named input spans. Deterministic: canonical blob order (kind value, then caller
// order), 4-byte-aligned payloads, zero padding, flags 0. Returns a named refusal for an unknown blob kind or
// an invalid abi hint rather than writing an unparseable image.
[[nodiscard]] Result<N64SetImage> buildSetImage(std::span<const N64SetInput> inputs, MmlAbiId abiHint,
                                                std::string sourceName = {}, std::string locatorNote = {});

// Parse an already-built set image (a `.8CT` native anchor or another caller's bytes). Copies `bytes` into
// the returned image and validates the envelope; refusals are named:
//   TooSmall            fewer bytes than the 20-byte header
//   BadSignature        the "N64S" magic is absent (this is not a set image)
//   UnsupportedVersion  a wire version this build does not know
//   CorruptHeader       blob count/table out of range, unknown kind/flags/abiHint, misaligned offset, a blob
//                       past the end, a blob overlapping the header table, or two payloads overlapping
//   NoSequence          the envelope is valid but carries no Sequence blob (an importer cannot work)
[[nodiscard]] Result<N64SetImage> parseSetImage(std::span<const std::uint8_t> bytes);

// ---- the descriptor payload (the AudioTables blob's own sub-format) ----------------------

// "N64D" read as a little-endian u32.
inline constexpr std::uint32_t kN64AudioTablesMagic = 0x4434364Eu;
inline constexpr std::uint32_t kN64AudioTablesVersion = 1u;
inline constexpr std::uint32_t kN64AudioTablesHeaderBytes = 16u;
inline constexpr std::uint32_t kN64AudioTablesTableRecordBytes = 24u;
inline constexpr std::uint32_t kN64AudioTablesMaxTables = 64u;
inline constexpr std::uint32_t kN64AudioTablesMaxEntries = 1u << 20;  // per table, sanity bound

// Which game table a descriptor table describes. The numeric values are the WIRE values.
enum class N64DescriptorKind : std::uint32_t {
  // Zelda64 AudioTables (docs/166 §3): entry = a 16-byte AudioTableEntry record.
  SoundfontTable = 0,
  SequenceTable = 1,
  SampleBankTable = 2,
  SequenceFontList = 3,  // aux-only: the flat gSequenceFontTable bytes (docs/166 §3.4)
  // SM64 header tables (docs/165 §2/§10): entry = a (offset, length) pair; medium/cachePolicy/shortData are 0.
  Sm64CtlTable = 4,
  Sm64TblTable = 5,
  Sm64SequenceTable = 6,
  Sm64BankSets = 7,  // aux-only: the raw gBankSetsData bytes
};

inline constexpr std::uint32_t kN64DescriptorKindCount = 8u;

[[nodiscard]] const char* n64DescriptorKindName(N64DescriptorKind kind) noexcept;

// One decoded descriptor record: 16 bytes on the wire, field-for-field the Zelda64 AudioTableEntry
// (docs/166 §3.1) plus the SM64 (offset, length) pair. `romAddr` is the record offset inside the blob that
// owns it (Audiobank/Audioseq/Audiotable for Zelda64; ctl/tbl/sequences.bin for SM64).
struct N64DescriptorEntry {
  std::uint32_t romAddr = 0;
  std::uint32_t size = 0;
  std::int8_t medium = 0;
  std::int8_t cachePolicy = 0;
  std::int16_t shortData1 = 0;
  std::int16_t shortData2 = 0;
  std::int16_t shortData3 = 0;
};

static_assert(sizeof(N64DescriptorEntry) == 16, "N64DescriptorEntry is a 16-byte wire record");

// One descriptor table: the record array plus an optional raw aux byte array (the sequence-font list, or the
// SM64 bank-sets blob). `aux` is empty when the source has none. Aux bytes are the SOURCE's raw bytes (the
// sequence-font table / bank-sets data as they appear in the code segment or a file), NOT endian-converted:
// their interpretation belongs to the consumer (`n64_bank`), like every other game-format fact.
struct N64DescriptorTable {
  N64DescriptorKind kind = N64DescriptorKind::SoundfontTable;
  std::vector<N64DescriptorEntry> entries;
  std::vector<std::uint8_t> aux;
};

// Serialise descriptor tables into the AudioTables blob payload (deterministic; see the header comment for
// the layout). The loader calls this; a ROM locator can too, and tests use it for payload round trips.
[[nodiscard]] Result<std::vector<std::uint8_t>> serializeAudioTables(
    std::span<const N64DescriptorTable> tables, MmlAbiId abiHint);

// Parse an AudioTables blob payload back into descriptor tables. Refusals by name: BadSignature (payload
// magic), UnsupportedVersion, CorruptHeader (counts/offsets outside the payload, unknown kind, overlapping
// arrays), TooSmall (shorter than the payload header).
[[nodiscard]] Result<std::vector<N64DescriptorTable>> parseAudioTables(std::span<const std::uint8_t> payload);

// ---- the extracted-directory loader ------------------------------------------------------

// Parse the numeric sequence id from an OoT sequence file or blob name ("seq_103.aseq", "seq_7.prg.aseq").
// Returns std::nullopt if the name does not match the seq_<id>[.prg].aseq pattern.
[[nodiscard]] std::optional<std::uint32_t> parseOotSequenceId(const std::string& name);

// Parse an SM64 sequence file stem's leading hex id ("01_cutscene_x" -> 1).
[[nodiscard]] std::optional<std::uint32_t> parseSm64SequenceId(const std::string& stem);

// Build a set image from an extracted directory (the role table in the header comment; docs/167 §167.8.3).
// `abiHint` is the caller's claim: Unknown means "take the layout's ABI", a matching ABI is honoured (Mm is
// accepted for the Zelda64 layout), and a claim that contradicts the recognised layout is refused by name
// rather than silently overridden. `detail`, when non-null, receives the human-readable report of what was
// recognised/taken (also stored in the image's `locatorNote`). Reads read-only; writes nothing.
[[nodiscard]] Result<N64SetImage> buildSetFromExtractedFiles(const std::filesystem::path& directory,
                                                            MmlAbiId abiHint, std::string* detail = nullptr);

}  // namespace akseq::codec::n64
