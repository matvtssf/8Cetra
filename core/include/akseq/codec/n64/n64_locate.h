// Akao Sequencer — Nintendo 64 ROM audio locator: Super Mario 64 (increment N5b-SM64).
//
// WHAT THIS IS. Turns a NORMALISED `.z64` image (n64_rom.h's `normaliseN64Rom` output) into the same
// `N64SetImage` the extracted-set loader builds (`buildSetFromExtractedFiles`, n64_set.h), by locating the
// four sound blobs of the SM64 build from STRUCTURE ONLY (docs/165 §2, docs/167 §167.8.2). No retail ROM
// offset appears in this module and no single signature is trusted: candidates are found by scanning, scored,
// and every one is validated (ALSeqFile envelope, 16-aligned tiling, record headers, sequence first command,
// sequence decode) before a set is accepted. A set that cannot be completed is refused BY NAME — never half
// a set (docs/167 §167.8.2, docs/168 N5 acceptance 2).
//
// THE LAW THIS IMPLEMENTS [docs/165 §2, measured on the US build; counts are version data, not offsets]:
//   * `.ctl`      ALSeqFile: s16 magic 1, s16 count 38; header padded to align16(4+8*count) = 320; 38 bank
//                 records tiling the blob from the header to the end, each starting with the 16-byte bank
//                 header {u32 numInstruments; u32 numDrums; u32 sharedSampleBank; u32 BCD date}
//                 (docs/165 §10.2). Asset size 97,856 B in the US build.
//   * `.tbl`      ALSeqFile: s16 magic 2, s16 count 38; header 320; 38 sample-bank entries, offsets and
//                 sizes 16-aligned, SHARED entries may repeat and need not be sorted; asset 2,216,704 B.
//   * sequences   `gMusicData` ALSeqFile: s16 magic 3, s16 count 35; header align16(4+8*35) = 288; entries
//                 tile the blob exactly (last end == blob size, 114,112 B); every blob's first byte is 0xD3
//                 (`seq_setmutebhv`, docs/165 §2.3/§6.1). Sequence 0 is entry 0.
//   * bank sets   `gBankSetsData` immediately after `gMusicData`: 35 u16 offsets (table first, so offsets
//                 start at 70), then per sequence {u8 count; u8 bankIds[count]}, 46 assignments in the US
//                 build, zero-padded to align16(maxEnd) (the decomp's own writer: assemble_sound.py's
//                 `ser.align(16)`). No magic — its validity is the record structure itself.
//   * THE CONTIGUOUS CHAIN: the four arrays are consecutive in `sound/sound_data.c`, so
//     `ctl_end == tbl_start`, `tbl_end == gMusicData_start` and `gBankSetsData` follows gMusicData
//     (docs/165 §2.3). This gives the exact blob sizes (the ALSeqFile headers do not carry them), so the
//     locator PREFERS adjacent candidates; a set assembled from independently located blobs is accepted only
//     as a lower-scored fallback, and only within `N64Sm64LocateOptions::maxBlobPadding`.
//
// REFUSALS (named; the tests pin both code and detail):
//   TooSmall          the image is smaller than the shortest possible validated table;
//   BadSignature      the image is not a normalised N64 ROM, or no `.ctl`/`.tbl`/sequence-table candidate
//                     of the expected shape exists at all ("no SM64 audio set located: ...");
//   CorruptHeader     candidates exist but no complete set validates (a named candidate/gap/bank-sets
//                     failure is in the detail; "no SM64 audio set located: ...");
//   NoSequence        a complete set of tables was located but it carries no sequence blob.
//
// This module is a pure function of its bytes: no file I/O, no filesystem, no UI, no globals (docs/83 §2).
// The caller reads the user's ROM, probes/normalises it with n64_rom.h, and keeps those bytes as the native
// anchor (docs/167 §167.8.3).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/n64_set.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The structural expectations of an SM64 build. These are COUNTS and tolerances, never ROM offsets: the
// locator finds the blobs and these decide whether a find is credible (docs/165 §2/§10; docs/170 §7).
struct N64Sm64LocateOptions {
  // ALSeqFile entry counts of the measured US build: 38 ctl / 38 tbl / 35 sequences (docs/165 §2.3).
  int bankTableEntries = 38;
  int sequenceTableEntries = 35;
  // gBankSetsData assignments (46 in the US build: 33 one-bank sequences + sequence 0's 11 + 0x0A's 2).
  int bankSetAssignments = 46;
  // How far past a blob's last used byte the next blob may start (the linker pads the arrays: the US build
  // has ctl +64 and tbl +16; sequences/bank sets are exact). 0x100 accepts that and rejects unrelated
  // candidates that happen to look alike, without hardcoding the per-blob pad values.
  std::uint32_t maxBlobPadding = 0x100;
  // Validation of the located sequences (docs/167 §167.8.2, "validated by decoding it"):
  //   * `validateSequenceFirstCommand`: every sequence blob must start with 0xD3 (seq_setmutebhv);
  //   * `validateByDecode`: every located sequence is decoded through the N1 walker
  //     (`decodeMmlSequence`). Sequence 0 (the always-resident SFX program) must decode, and at least one
  //     sequence must; a refusal on another sequence is counted and reported in the provenance instead of
  //     rejecting the whole game's audio set, because the import contract is per song ("every located song
  //     imports or is named", docs/168 §168.8 acceptance 4). A candidate that decodes cleanly outranks one
  //     with per-sequence refusals.
  // Both are ON for the product; the tests turn them off to prove that the decoy set is rejected by exactly
  // these checks (a break there must fail a named check).
  bool validateSequenceFirstCommand = true;
  bool validateByDecode = true;
  // Bounds on selection work so a garbage image cannot make the locator quadratic or allocate without end.
  int maxCandidatesPerKind = 16;
  // Upper bound on the gBankSetsData blob considered valid (its own records decide the real size).
  std::uint32_t maxBankSetsBytes = 0x1000;
  // When exact SM64 counts (38/35/46) find no complete chain, fall back to structural ALSeqFile +
  // gBankSetsData discovery across arbitrary table counts (supports SM64 ROM hacks and other EAD games).
  bool allowVariableCounts = true;
};

// Where the winning candidate's blobs sit in the IMAGE (absolute bytes), plus the counts a report prints.
// Filled only on success; kept separate from N64SetImage because set blobs are copied into the image and the
// image records its own offsets.
struct N64Sm64LocatedBlobs {
  std::uint32_t ctlOffset = 0;
  std::uint32_t ctlSize = 0;
  std::uint32_t tblOffset = 0;
  std::uint32_t tblSize = 0;
  std::uint32_t sequenceTableOffset = 0;
  std::uint32_t sequenceTableSize = 0;  // the sequences blob's own size (== last entry end)
  std::uint32_t bankSetsOffset = 0;
  std::uint32_t bankSetsSize = 0;
  int bankCount = 0;            // .ctl/.tbl ALSeqFile entries
  int sequenceCount = 0;        // gMusicData entries
  int bankSetAssignments = 0;   // total u8 bank ids over the 35 records
  std::uint32_t ctlPadding = 0;  // bytes between the last .ctl record and the tbl start
  std::uint32_t tblPadding = 0;  // bytes between the last .tbl record and gMusicData start
  bool contiguousChain = false;  // both pads are inside maxBlobPadding (the linker's consecutive-array law)
  int score = 0;                 // the winning candidate's validation score (report/tests only)
};

// Locate SM64's audio in a NORMALISED `.z64` image and build the extracted-path-compatible `N64SetImage`.
//
// Output on success: the AudioTables blob (Sm64CtlTable + Sm64TblTable + Sm64SequenceTable records and the
// raw gBankSetsData as the Sm64BankSets aux, exactly the tables `buildSm64Set` builds), one Sequence blob per
// gMusicData entry, the `.ctl` as the Soundfont blob, the `.tbl` as the SampleBank blob, and an EngineTable
// provenance text. Everything is copied: nothing in the image points back into `normalisedRom`.
//
// `detail`, when non-null, receives the deterministic English locator report (also stored in
// `N64SetImage::locatorNote`); `blobs`, when non-null, receives the winning blob offsets/counts. `options`
// may be adjusted for a variant build; the defaults are the measured US structural expectations.
[[nodiscard]] Result<N64SetImage> locateSm64Set(std::span<const std::uint8_t> normalisedRom,
                                                const N64Sm64LocateOptions& options,
                                                std::string* detail = nullptr,
                                                N64Sm64LocatedBlobs* blobs = nullptr);

// =========================================================================================================
// THE LEGEND OF ZELDA: OCARINA OF TIME / MAJORA'S MASK (the Zelda64 "Audioseq" family) — increment N5b-Zelda64
// =========================================================================================================
//
// WHAT THIS IS. `locateOotSet` turns the same normalised `.z64` image `locateSm64Set` accepts into the same
// `N64SetImage`, for the two Zelda64 titles, from STRUCTURE ONLY. No retail offset, no per-version symbol
// address and no table count is hardcoded into the search (the counts in the options are version data used
// for ranking/reporting, never for finding); every candidate span is validated by tiling AND by decoding
// before a set is returned, and a set that cannot be completed is refused BY NAME.
//
// THE LAW THIS IMPLEMENTS [docs/166 §2.2/§2.3/§2.4/§2.5, §3.1-§3.5, §7; docs/168 §168.8 N5, §168.11.1]:
//   * dmadata (§2.2): a big-endian array of 16-byte entries {vromStart, vromEnd, romStart, romEnd}. The
//     list ends at the first all-zero entry. A normal entry's decompressed image range is
//     [vromStart, vromEnd); its ROM bytes are [romStart, romEnd) when romEnd != 0 (a Yaz0 stream that
//     decompresses to vromEnd-vromStart bytes) or [romStart, romStart + vromEnd-vromStart) when it is raw.
//     romStart == romEnd == 0xFFFFFFFF is a ZERO-FILL ("SYMS") row: it owns no ROM bytes and its real VROM
//     range is zeros in the decompressed image. Such rows may appear in the MIDDLE of the table, more than
//     one of them, and their VROM range is not compared against the previous entry's end (the decomp
//     describes them as subfile boundaries inside other compressed files) — docs/166 §2.2, docs/170's MM
//     deltas. Measured tables (version data): OoT ntsc-1.1 at 0x7430, 1510 entries, 1456 Yaz0, decompressed
//     image 0x347F000 bytes, NO zero-fill row; MM n64-us (USA) at 0x1A500, 1552 entries, 1513 Yaz0, 22 raw,
//     17 zero-fill (idx 8/9/21 and 14 small subfile markers), decompressed image 0x2EE8000, last VROM end
//     0x2EE7040. The compressed span is [romStart, romEnd), so the entry's DECOMPRESSED size is
//     vromEnd-vromStart (the task text's "romEnd-romStart" would be the compressed size; the doc is the
//     authority and the OoT code segment measures 645,168 compressed -> 1,064,688 decompressed = its
//     vromEnd-vromStart). MM: dmadata at 0x1A500 / 0x1C050 (§2.4).
//   * the four audio segments (§2.3): `Audiobank`, `Audioseq`, `Audiotable` (the three data segments) and
//     `code` (executable + the AudioTables). Measured OoT ntsc-1.1 sizes 117,328 / 325,264 / 4,590,288 /
//     1,064,688; measured MM n64-us sizes 156,656 (idx 3, vrom 0x020700) / 332,928 (idx 4, vrom 0x046AF0) /
//     5,539,696 (idx 5, vrom 0x097F70) / 1,303,776 (idx 31, vrom 0xB3C000, code VRAM 0x800A5AC0); in both
//     titles the three AudioTables' real record sizes tile the three data segments EXACTLY (the cheapest
//     extraction sanity check there is, §3.5). The locator does not trust segment ORDER, name or index: it
//     discovers the AudioTables first, then reads which dmadata entry each table's record sizes tile exactly.
//   * the three AudioTables live in the code segment (§2.4): each is a 16-byte header {s16 numEntries;
//     s16 unkMediumParam; u32 romAddr; 8 zero pad bytes} followed by 16-byte entries {u32 romAddr; u32 size;
//     s8 medium; s8 cachePolicy; s16 shortData1; s16 shortData2; s16 shortData3} (§3.1/§3.2). Every real
//     entry is MEDIUM_CART (2), the real entries' romAddr values tile the target segment from 0, and a
//     size == 0 entry is a POINTER whose romAddr is an INDEX of another entry in the same table (§3.3).
//     The fourth table, `gSequenceFontTable`, is not an AudioTable: it is the flat per-sequence font list in
//     the code gap between the end of the soundfont table and the start of the sequence table (§3.4), and
//     its length is defined by that gap (448 bytes on the measured OoT build, 528 on MM n64-us). The locator
//     therefore identifies a QUAD: the three AudioTables + a validated font list between the soundfont and
//     sequence tables.
//   * measured per-table counts (version data, §3.5; MM from the same §2.4 symbol table + measured tables):
//     sequence OoT 110 entries (109 real + one pointer alias at 87 -> 40), MM 128 (123 real + 5 pointer
//     aliases at 35/40/86/96/97); soundfont OoT 38, MM 41; sample bank OoT 7 (entry 1 pointer -> 0), MM 3
//     (entry 1 pointer -> 0); font list OoT 448 B, MM 528 B. MM's tables are at code+0x13B6C0 (soundfont) /
//     code+0x13B960 (font list) / code+0x13BB70 (sequence) / code+0x13C380 (sample bank) — version data that
//     is printed by the report and pinned by the fixture test, never used to find the tables.
//   * all real OoT sequences start with the SEQ command byte 0xD3 (`mutebhv`, §1/§10.6) and so do all MM
//     sequences a song selector names (1,295 of the measured MM corpus's real entries begin 0xD3; the three
//     exceptions are MM's two 16-byte New Wave Bossa Nova variant control stubs and NA_BGM_SEQ_122, which are
//     control scripts that `runseq` the real song — they are sequences, just not songs). Every located
//     sequence is decoded through the N1 walker before the set is accepted (§168.8 acceptance 2). A sequence
//     that does not decode is counted and reported, never silently dropped; a candidate whose sequences decode
//     is preferred, and at least one real sequence must decode (unless the table has no real entries at all,
//     which is a `NoSequence` refusal).
//
// OUTPUT ON SUCCESS (exactly the shape `buildSetFromExtractedFiles` builds for a Zelda64 extraction, so the
// importer sees one input type — docs/167 §167.2.8, §168.11.1):
//   * AudioTables descriptor blob: SoundfontTable + SequenceTable + SampleBankTable entries (verbatim
//     AudioTableEntry records, pointer entries included) + the SequenceFontList aux;
//   * one Sequence blob per REAL sequence-table entry (the size-0 alias/pointer entries are NOT fabricated
//     into an empty song; the report names them), in sequence-table order;
//   * the whole Audiobank segment as the Soundfont blob, the whole Audiotable segment as the SampleBank blob
//     (Yaz0-decompressed when the dmadata entry is compressed; these blobs are the target's own coordinates,
//     which is what the soundfont/sample readers expect — docs/166 §7);
//   * an EngineTable provenance text (`layout=oot`, `abi=`, dmadata offset/counts, the four audio segment
//     ids/VROM ranges/compressed flags, the four table code offsets/counts + font-list size, the real/alias
//     sequence counts, the Yaz0 segment ids and the decode tally). The `gSequenceFontTable` aux is the code
//     gap's raw bytes, like the extracted loader's.
//
// REFUSALS (named; the tests pin both code and detail):
//   TooSmall        the image is smaller than the 0x40-byte cartridge header;
//   BadSignature    a non-normalised image, or a cartridge that is neither a Zelda64 title by game code nor
//                   carries a plausible dmadata table ("not an OoT/MM cartridge: ...");
//   CorruptHeader   a truncated/corrupt dmadata table (the failing entry is named), a segment that fails
//                   Yaz0 or whose decompressed size disagrees with dmadata, or a code-segment AudioTable
//                   walk that finds no consistent quad / whose missing data segment is named;
//   NoSequence      a consistent quad was located but its sequence table has zero real entries (never
//                   return a set of fabricated empty songs).
//
// The measured OoT ntsc-1.1 and MM n64-us numbers above are VERSION DATA (the ROM is a shipped artifact, not
// a format constant): the tests pin them for the local fixtures and explicitly print/pin the measured values
// when the fixture's build is the measured one, so a different revision shows up as a named delta rather than
// a wrong answer (docs/166 §2.4's version table; docs/168 §168.11.1's acceptance). Both measured builds are
// fixture-gated in tests/n64_locate.cpp; the locator itself finds the dmadata table and the AudioTable QUAD by
// structure, so a cartridge it has never seen locates as long as it carries the same format (no retail offset
// and no per-game table address appears in this module).
//
// This is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2). The caller reads the
// user's ROM, probes/normalises it with n64_rom.h, and keeps those bytes as the native anchor.
struct N64OotLocateOptions {
  // WHERE THE DMADATA TABLE MAY START (a scan bound, not an offset): OoT ntsc-1.1 0x7430, MM n64-us 0x1A500,
  // MM n64-jp-1.1 0x1C050 (docs/166 §2.4). 0x20000 covers every documented Zelda64 build.
  std::uint32_t maxDmadataOffset = 0x20000;
  // A candidate chain must describe at least this many files; a real Zelda64 retail table has hundreds
  // (1510 measured). This is what rejects a 16-byte coincidental "table" in unrelated data.
  int minDmadataEntries = 64;
  // Hard bounds so a corrupt count cannot drive an allocation or an unbounded decompression.
  std::uint32_t maxDmadataEntries = 8192;
  std::uint32_t maxSegmentBytes = 64u * 1024u * 1024u;
  std::uint32_t maxDecompressedImageBytes = 128u * 1024u * 1024u;
  // The largest allowed gap between consecutive VROM ranges. Gaps are real (linker/alignment padding: the
  // measured fixture has 0xDC0 between two files); a huge gap means this is not the game's own table.
  std::uint32_t maxVromGapBytes = 0x10000;
  // THE ABI CLAIM. Unknown = resolve from the cartridge's game code (`CZL*` = OoT, `NZS*` = MM); a game code
  // that names neither but still locates structurally defaults to Oot and the report says so.
  MmlAbiId abi = MmlAbiId::Unknown;
  // Location validation (the tests turn these off to prove the walk is what rejects a decoy):
  //   * every real sequence starts with 0xD3 (`mutebhv`, docs/166 §1);
  //   * every real sequence decodes through the N1 walker with the resolved ABI (docs/166 §168.8 acc. 2).
  bool validateSequenceFirstCommand = true;
  bool validateByDecode = true;
  // The fourth table: the font list is the code gap [soundfont-table end, sequence-table start) and must
  // validate as a font list for the located sequence/soundfont counts (docs/166 §3.4). Its length on the
  // measured build is 448 B; the bound stops an unrelated code gap being mistaken for it.
  std::uint32_t maxFontListBytes = 4096;
  // EXPECTED COUNTS ARE VERSION DATA AND ONLY RANK/REPORT, NEVER LOCATE. 0 = infer from the tiling. The
  // measured OoT ntsc-1.1 values are 110 sequence / 38 soundfont / 7 sample-bank entries (docs/166 §3.5).
  int expectedSequenceEntries = 0;
  int expectedSoundfontEntries = 0;
  int expectedSampleBankEntries = 0;
  // Bounds on selection work: at most this many AudioTable candidates are kept per code-like segment.
  int maxTableCandidatesPerSegment = 64;
};

// Where the winning locator's spans sit in the image/decompressed image, plus every count the report
// prints. Filled only on success. The per-segment VROM values are what the report and the tests pin; the
// table code offsets are relative to the code SEGMENT (never to the ROM).
struct N64OotLocatedBlobs {
  // ---- dmadata (docs/166 §2.2) ----
  std::uint32_t dmadataOffset = 0;   // ROM offset of the table
  int dmadataEntries = 0;            // real entries (zero-fill markers included)
  int dmadataYaz0Entries = 0;        // compressed entries (romEnd != 0)
  int dmadataRawEntries = 0;
  int dmadataZeroFillEntries = 0;   // romStart == romEnd == 0xFFFFFFFF: VROM-only zero-fill rows (MM: 17)
  std::uint32_t decompressedImageBytes = 0;  // the decompressed-image buffer: last VROM end rounded up to
                                             // the next 0x1000 (docs/166 §2.2/§2.5; 0x347F000 measured for
                                             // OoT, 0x2EE8000 for MM n64-us)

  // ---- the four audio segments, by dmadata entry id and VROM range (docs/166 §2.3) ----
  int audiobankId = -1;
  int audioseqId = -1;
  int audiotableId = -1;
  int codeId = -1;
  std::uint32_t audiobankVromStart = 0;
  std::uint32_t audiobankSize = 0;
  std::uint32_t audioseqVromStart = 0;
  std::uint32_t audioseqSize = 0;
  std::uint32_t audiotableVromStart = 0;
  std::uint32_t audiotableSize = 0;
  std::uint32_t codeVromStart = 0;
  std::uint32_t codeSize = 0;
  std::uint32_t codeRomStart = 0;  // compressed span start when the code entry is Yaz0, else == codeVromStart
  bool codeIsYaz0 = false;

  // ---- the four AudioTables, code-relative (docs/166 §2.4/§3.4) ----
  std::uint32_t soundfontTableCodeOffset = 0;
  std::uint32_t sequenceTableCodeOffset = 0;
  std::uint32_t sampleBankTableCodeOffset = 0;
  std::uint32_t sequenceFontListCodeOffset = 0;
  int soundfontTableEntries = 0;
  int sequenceTableEntries = 0;
  int sampleBankTableEntries = 0;
  std::uint32_t sequenceFontListSize = 0;

  // ---- the sequence corpus (§3.3/§3.5) ----
  int sequenceRealEntries = 0;      // size != 0
  int sequencePointerEntries = 0;   // size == 0 alias entries (NOT packed)
  int sequenceBlobCount = 0;        // the set's Sequence blob count (== sequenceRealEntries)
  int sequenceDecoded = 0;          // real sequences the N1 walker accepted
  int sequenceDecodeFailed = 0;

  // ---- the Yaz0 work done by this locate (the ids of the dmadata entries decompressed) ----
  std::vector<int> yaz0SegmentIds;
  std::uint64_t yaz0BytesOut = 0;
  int score = 0;  // the winning quad's validation score (report/tests only)
};

// Locate a Zelda64 title's audio in a NORMALISED `.z64` image and build the extracted-path-compatible
// `N64SetImage`. `normalisedRom` is `normaliseN64Rom(...)` output (the user's bytes stay untouched).
//
// `detail`, when non-null, receives the deterministic English report (also stored in
// `N64SetImage::locatorNote`); `blobs`, when non-null, receives the winning spans/counts. `options` may be
// adjusted for a variant build; the defaults implement the measured laws above and impose no retail offset.
[[nodiscard]] Result<N64SetImage> locateOotSet(std::span<const std::uint8_t> normalisedRom,
                                               const N64OotLocateOptions& options,
                                               std::string* detail = nullptr,
                                               N64OotLocatedBlobs* blobs = nullptr);

}  // namespace akseq::codec::n64
