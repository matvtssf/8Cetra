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

}  // namespace akseq::codec::n64
