// Akao Sequencer — Nintendo 64 USF / miniUSF input: the sparse-ROM container and the sequence it names.
//
// WHAT THIS IS. A `.miniusf` (song) + its `_lib` `.usflib` (shared library) are PSF-family containers
// (magic "PSF!", version byte 0x21) whose reserved area holds two SR64 sparse sections: a sparse ROM image
// and a Project64 v1.4 save state (scratch/n64/usf_spec.txt:6-69; docs/169 §1). 64th Note's ripper stored
// only the ROM ranges the running game actually read, with each ROM range stored as little-endian 4-byte
// words, so a USF set carries the game's own sequence/bank bytes without the cartridge: an input this
// project can turn into the same `N64SetImage` the extracted-directory loader and the ROM locator produce
// (n64_set.h, docs/167 §167.2.8), which the existing `importN64Set`/kN64 driver chain already consumes.
//
// HOW A SONG IS IDENTIFIED. A miniUSF's own save-state section is a small override written on top of the
// library's state. In the measured 64th Note sets that override is ONE 4-byte code patch: the MIPS
// immediate of `addiu a1,zero,imm` in the sequence-play call, where `imm` is the sequence-table id of the
// track (SM64: 0x02 = Title Theme, 0x1D = Peach's Message, ..., matching `sound/sequences.json`; OoT:
// 0x1E = Title Theme, 0x23 = Enter Ganondorf, ..., matching `include/tables/sequence_table.h`). For the one
// miniUSF with no override (SM64 "16 Powerful Mario") the base state's immediate names the track. `imm`
// values are [V] measured from the local fixture sets 2026-11-09 (scratch/n64/work/usf/registry.json).
//
// MAJORA'S MASK IS DIFFERENT, AND MEASURED (2026-11-12, the 118-track local set, every value cross-checked
// against the oracle player's rendered SequencePlayer.seqId): an MM miniUSF's save-state section is a
// 2-6 KB override, not a 4-byte code patch, and the selector is a save-state DWORD at file offset 0x2004C4
// (RDRAM 0x1FFD68 / VA 0x801FFD68) of the shape 0x00008000 | gSequenceTable id. 117 of the 118 minis carry
// it; the base .usflib's value is 0x0000807F (id 127) and the one mini that does not override it
// ("905 Staff Roll (alternate)") really is id 127, so the base value is used and the report says so. This
// word covers the 16 "ocarina-interface" captures that the earlier-candidate word at 0x1FA280 (an oracle
// FIRST measurement) misses — that one holds a heap pointer in those captures. ONE measured limitation:
// "903 New Wave Bossa Nova with Lulu" selects id 104, one of MM's three 16-byte CONTROL STUB sequences
// (`ldi`/`stio`/`runseq <song>`) — a sequence variant switch, not a song, and the local sparse ROM does not
// carry it, so that song is refused BY NAME (Code::NoSequence) rather than imported empty and never silently
// substituted with another id. 117 of 118 MM songs therefore resolve; the ROM route is unaffected.
//
// WHERE THE BYTES COME FROM. The sparse ROM is reconstructed by dword-swapping every stored range back into
// the console's big-endian order (min/max/other ranges are zero — that is legal: zero is the real value).
// Then:
//   * SM64: gMusicData is an ALSeqFile (s16 revision 3, s16 count 35; 8-byte {offset,length} entries tiling
//     the blob, docs/165 §2.3) located by structure, and the selected entry's bytes are the song's sequence.
//     The `.ctl`/`.tbl` ALSeqFile headers and gBankSetsData (docs/165 §2.3/§2.4) are recoverable too, so a
//     genuine AudioTables descriptor blob is attached; the `.ctl`/`.tbl` PAYLOADS are NOT (the local USF
//     carries 56 %/42 % of those ranges), so no Soundfont/SampleBank blob is fabricated and the importer's
//     bank path degrades with its own named line.
//   * OoT/MM: the three Zelda64 AudioTables live inside the code segment (docs/166 §2.4, §3), which the
//     USF does not carry, but the game's save state has the code segment in RDRAM: the tables are located
//     there by their own header+entry structure (header = {s16 count, s16 0, u32 segment VROM, 8 zero}
//     followed by tiling 16-byte AudioTableEntry records, docs/166 §3.1/§3.2), giving sequence id ->
//     (offset,size) into the raw Audioseq segment, which the sparse ROM does carry. gSequenceFontTable's
//     raw bytes are the code gap between the soundfont table and the sequence table (docs/166 §3.4), also
//     present in RDRAM. Soundfont/sample payload blobs are again NOT fabricated (the local USF carries
//     57 %/40 % of Audiobank/Audiotable).
//
// THE ONE HONEST REFUSAL IN THE LOCAL CORPUS. Sequence 60 (OoT "Kokiri Forest") is absent from the local
// USF's sparse ROM (measured: 0 of its 3,984 bytes carried), so it is refused by name (Code::NoSequence)
// with the reason in the report; it is never filled with zeros and called a song.
//
// PACKED SEQUENCES AND THE RUNTIME BANK (2026-11-30). A USF set whose game tags match no known family can
// still carry its whole soundtrack. Super Smash Bros. 64 stores 47 bare compact-MIDI blobs head-to-tail in
// its sparse ROM (68-byte header: 16 track offsets, division at 0x40) and nothing in the file names their
// ids; the miniUSF selector's immediate is the only ordering the container offers, so id N is the N-th blob
// of the longest contiguous run. The run is found by structure alone (a header whose track-0 offset is the
// 68-byte header size, whose other offsets ascend, whose division is plausible, and whose last track reaches
// a 0xFF 0x2F terminator). The measured corpus: 47 blobs from ROM 0xB2792C to 0xB4E250, and the non-looping
// songs' decoded lengths match their `length` tags (Intro 78.5 s vs 1:17.123; Continue 7.12 s vs 0:07), which
// is the id-order proof. The sample tables are not in the sparse ROM (the game read them at boot, before the
// rip recorded), but the driver's loaded libultra ALBank is in the save state: `buildLoadedAlBank` rebuilds
// the SDK bank file (one 'B1' header, plain file offsets, the percussion instrument at +8 and inst[] at +12)
// plus the VADPCM sample blob its wave tables index. Attaching it as `ConkerControl` + `SampleBank` and
// marking the image with the plain-offset-direct hint makes the existing bank reader sound the sequences.
//
// DELIBERATELY OUT OF SCOPE. Recognising USF sets whose save state does not carry the code segment (the
// resulting ABI cannot be validated structurally), PSF versions other than 0x21, `_libN` numbered
// libraries, and rebuilding a *Zelda64/SM64* soundfont/sample bank from the save state's audio cache
// (measured present for the base song; resolving cache-buffer addresses is a later increment, docs/169's
// oracle is the reference for it). The compact-MIDI runtime ALBank above is the exception: its records are
// self-describing in RDRAM and its sample bytes are carried. None of the remaining gaps is guessed: each is
// a named refusal or a reported gap.
//
// Everything here is a pure function of the files it reads: read-only I/O, no UI, no globals, writes
// nothing (docs/83 §2, docs/167 §167.8.3). The user's bytes stay the native anchor.
//
// EVIDENCE. Container: scratch/n64/usf_spec.txt; docs/169 §1/§6. SM64 tables: docs/165 §2.3/§2.4.
// OoT tables/font list: docs/166 §2.4/§3.1-§3.5. Measured local corpus numbers and the selector law:
// scratch/n64/work/usf/NOTES.md (this increment's research record). Extraction pipelines and counts:
// docs/170 §2/§3/§10.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/mml_abi.h"
#include "akseq/codec/n64/n64_set.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The PSF-family version byte a USF carries in its magic ("PSF!" + 0x21). Other PSF versions are refused
// by name (UnsupportedVersion): a 2SF/PSF1 body is not a USF reserved area.
inline constexpr std::uint8_t kUsfContainerVersion = 0x21;

// Bounds: a crafted file must not drive an unbounded allocation or a recursive _lib walk.
inline constexpr int kUsfMaxLibDepth = 10;
inline constexpr std::uint32_t kUsfMaxReservedBytes = 64u * 1024u * 1024u;
inline constexpr std::uint32_t kUsfMaxSparseBytes = 128u * 1024u * 1024u;  // reconstructed ROM/state image
inline constexpr int kUsfMaxSongs = 1024;

// What a folder scan reports about one song. Everything except `note` is stable data from the container
// and the recovered sequence table; `sequenceExtractable` is the measured truth (the sequence bytes were
// carried by the sparse ROM, and, when the caller asked for validation, decode cleanly through the N1
// walker). A true value is what `buildUsfSet` will deliver for the song; false means it is refused by name
// and `note` says why.
struct UsfSongInfo {
  std::filesystem::path path;         // the .miniusf
  std::filesystem::path libraryPath;  // its resolved .usflib
  std::string title;                  // USF tag
  std::string game;                   // USF tag
  std::string artist;                 // USF tag
  std::string track;                  // USF tag (set ordering label, not the sequence id)
  std::string lengthText;             // USF tag, verbatim ("3:41")
  MmlAbiId abi = MmlAbiId::Unknown;   // structural ABI of the library
  int sequenceId = -1;                // id recovered from the save-state selector (-1 = not recoverable)
  // The ordinal of this song's Sequence blob in the set the ROM locators build, i.e. the index an app uses
  // to map a USF title onto `locateSm64Set`/`locateOotSet`'s Sequence blobs (and the one `importN64Set`'s
  // `sequenceIndex` would select in a set whose blob order is the locator's). SM64: the gMusicData entry
  // index (locateSm64Set adds every entry, sequence 0 included). Zelda64: the ordinal among the table's REAL
  // entries (locateOotSet skips the zero-size pointer entry at table index 87), so ids after that pointer are
  // one lower than the table id; an aliased USF id resolves to its target entry's ordinal.
  int sequenceTableIndex = -1;
  bool sequenceExtractable = false;   // see above
  std::string note;                   // one-line extraction outcome for the report
  // Non-zero track-body slice recovered from live RDRAM `ALCSeq` when present, so a companion ROM can
  // match the exact song even without a known selector table.
  std::vector<std::uint8_t> sequenceFingerprint;
  // Active 32-bit channel mask recovered from RDRAM for multi-variation rips (e.g. Banjo-Tooie).
  std::uint32_t channelMask = 0xFFFFFFFFu;
};

// A folder of miniUSFs that share a library (or several libraries: each song carries its own resolved
// paths/ABI, and the catalogue records the common one when it is unambiguous).
struct UsfCatalogue {
  std::filesystem::path directory;
  MmlAbiId abi = MmlAbiId::Unknown;  // the common ABI, Unknown when the folder mixes libraries
  std::string game;                  // the common game tag, empty when mixed
  std::string detail;                // human-readable library-level report (read-only facts)
  std::vector<UsfSongInfo> songs;    // ordered by file name (the rips' own track order)
};

// Options. `abi` is the caller's claim: Unknown = infer structurally from the library's own tables, a
// matching claim is honoured, a contradicting claim is refused by name. `includeAudioTables` attaches the
// recovered AudioTables descriptor blob (docs/167 §167.2.8) when every table it needs was recovered;
// `validateByDecode` runs the N1 walker over the selected sequence and refuses a stream that does not
// decode, which is the extractor's proof that the sparse ROM carried a real sequence rather than zeros.
struct UsfLoadOptions {
  MmlAbiId abi = MmlAbiId::Unknown;
  int maxLibDepth = kUsfMaxLibDepth;
  bool includeAudioTables = true;
  bool validateByDecode = true;
};

// Scan a folder's `*.miniusf` files and report them in file-name order. Each song's `_lib` is resolved
// read-only from the same directory; the library's sparse ROM / save-state RDRAM is parsed once per
// distinct library and the sequence table is located structurally (so this is cheap enough for a 109-track
// folder). A folder with no `.miniusf` files is a BadSignature refusal (nothing recognised), not an empty
// PASS. Never writes.
[[nodiscard]] Result<UsfCatalogue> scanUsfFolder(const std::filesystem::path& folder,
                                                 const UsfLoadOptions& options = {},
                                                 std::string* detail = nullptr);

// Inspect one `.miniusf` (same work the catalogue does for a single song). Useful for a UI that opens one
// file; the returned note says whether `buildUsfSet` will deliver it.
[[nodiscard]] Result<UsfSongInfo> inspectUsfSong(const std::filesystem::path& miniUsf,
                                                 const UsfLoadOptions& options = {},
                                                 std::string* detail = nullptr);

// Build the importable set image for one miniUSF: the sequence bytes the file/its library carry, an
// AudioTables descriptor when recoverable (see options), an EngineTable provenance text, and the structural
// ABI hint. Blobs that would need bytes the USF does not carry (SM64/ Zelda soundfont/sample payloads) are
// ABSENT rather than zero-filled, so `importN64Set` reports its own named bank degradation.
//
// `detail`, when non-null, receives the deterministic extraction report (also stored in the image's
// locatorNote): library/container facts, selector evidence, sequence id/table index/size, decode tally, and
// what was and was not recoverable.
[[nodiscard]] Result<N64SetImage> buildUsfSet(const std::filesystem::path& miniUsf,
                                              const UsfLoadOptions& options = {},
                                              std::string* detail = nullptr);

}  // namespace akseq::codec::n64
