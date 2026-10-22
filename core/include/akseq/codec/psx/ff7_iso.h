// FF7 on a PlayStation disc image: detect the disc, list its music and sound effects, decode one.
//
// ============================================================================
// WHY THIS IS A DISCOVERY MODULE, NOT A PATH TABLE
// ============================================================================
//
// The user, 2026-10-22: "Please add for detecing and extracting music from ISOs. Start with FF7's ISO and we
// will work on FF8 and 9 later ... Once FF7's ISO is supported, please add sound effect detection."
//
// FF7 does not keep its music in one named file. Its AKAO sequences are embedded in the game modules (field,
// battle, world, minigames) and a few `.SND` files (ff7-flat-wiki, `FF7/PSX/Sound/AKAO_sequence`), each with
// the 16-byte `AKAO` header that carries the game's music number. So this module finds songs THE WAY THE GAME
// DOES NOT HAVE TO: it walks the ISO9660 filesystem, scans each file for a structurally valid AKAO sequence,
// validates it by decoding, and deduplicates by the header's own song id. That is layout-independent and
// therefore survives a disc revision, a regional file-order difference, or a repack that no sector-number
// table would have survived. tests/ff7_iso.cpp builds synthetic discs to prove each rule instead of trusting
// a hard-coded offset.
//
// THE CARRIERS ON A RETAIL DISC. The FF7 PSX disc keeps its big code/data modules (FIELD/FIELD.BIN,
// BATTLE/BATTLE.X, WORLD/WORLD.BIN, MINI/*.BIN, ...) as an 8-byte header followed by a gzip stream — the
// ff7-decomp project's own disc extraction is `tail --bytes=+9 | gzip -cd` for exactly those files — and the
// per-field `.DAT` files with FF7's LZSS. The scan therefore looks at a file's own bytes, and, when the file
// is a compressed carrier, at its decompressed payload: a sequence found in a payload is re-found by the same
// decompression at decode time (`Ff7SequenceSource` records which carrier it was).
//
// THE PLAYBACK IMAGE. A PSF song plays from "the flattened program": a PS-X EXE text whose load VMA the
// player uses, containing the sequence AND the sample set the driver uploaded. FF7's retail rips put the
// sequence at VMA `0x801d0000` over a `Final Fantasy 7.psflib` whose sample/instrument tables sit at fixed
// image offsets — measured this round from the fixture: load VMA `0x80010000`, image `0x1e0000` bytes,
// `INSTR.ALL` at `+0xe0000`, `INSTR.DAT` at `+0x156000`, `INSTR2.ALL` at `+0x158000`, `INSTR2.DAT` at
// `+0x196000`. A disc image carries the same four files in `SOUND/`, so this module BUILDS THE SAME IMAGE
// FROM THE USER'S OWN DISC: sequence in the `0x801d0000` slot, the disc's INSTR files at those offsets.
// Everything downstream — `AkaoBank::find`, the player, the hex view, the editors — then sees an ordinary FF7
// program image and needs no disc branch. (No copyrighted byte is shipped: the image is assembled at open
// time from the user's disc.)
//
// THE 0x801d0000 SLOT, MEASURED. The round's brief counted the same slot in two coordinate systems
// ("+0x1d0000 slot (VMA 0x801d0000)"); they cannot both hold with load VMA 0x80010000. The fixture settles
// it: every `FF7PSF/*.minipsf` program has text VMA 0x801d0000 (One-Winged Angel's text starts at 0x801c0000
// with the sequence 0x10000 bytes in), so the sequence's IMAGE OFFSET is 0x801d0000 - 0x80010000 = `0x1c0000`
// in an image whose load VMA is 0x80010000. `kFf7DiscSequenceVma` and `kFf7DiscSequenceOffset` below name both
// numbers so no caller has to redo the subtraction; the assembled image places the sequence at the offset,
// and `decodeAt` therefore reports VMA 0x801d0000, exactly like decoding the fixture program directly.
//
// THE SOUND-EFFECT SIDE IS THE SAME SHAPE. A detected effect is a `CatalogSong` row with
// `kind = SoundEffect` and a decode that returns the same `Ff7DecodedSong` a song does, so a one-shot can be
// opened in the sequencer, played, edited and previewed through the existing path.
//
// WHERE FF7'S EFFECTS ARE, AND WHY THE DECODE IS HONEST. They are not AKAO sequences: they are the
// `SOUND/EFFECT.ALL` one-shot command streams. The layout comes from the game's own driver, reversed in
// SCUS_941_akao.cpp (`system_akao_load_effect` copies 0xC800 bytes, `system_akao_sound_get_sequence` indexes
// a 1024-entry table of TWO u16 stream offsets per sound id at the buffer base and addresses stream bytes at
// base + 0x1000). The command bytes are played by the SAME opcode dispatch table as music (Akari1982's
// reversal; Phanoo's 2018 thread read them empirically as MIDI-like running status, which the driver source
// contradicts), and each sound is one or two complete single-channel streams ending in 0xA0 Finish Channel or
// 0xCA Loop Return. This module therefore REBUILDS A MINIMAL AKAO SEQUENCE AROUND THE DISC'S OWN STREAM BYTES:
// a 16-byte header (id = effect number, reverb 0, zero timestamp), a channel mask with one bit per stream, the
// relative track pointers the AKAO format requires, then the untouched stream bytes. `decodeAt` then decodes
// the game's own commands with the game's own semantics. Only that structural header is synthesised; the
// stream is the disc's. (tests/ff7_iso.cpp proves the wrapper on the documented menu-beep bytes and on the
// offset-table layout; a retail EFFECT.ALL has not been seen in this workspace, so the docs say which half of
// the claim a real disc would confirm.)

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/collection/song_catalog.h"
#include "akseq/psf/psf_file.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::psx {

// ============================================================================
// THE PLAYBACK IMAGE'S OWN NUMBERS, measured from `FF7PSF/Final Fantasy 7.psflib`
// ============================================================================
// These are the offsets the fixture's flattened program already uses, so the bank scanner, the hex view's
// addresses and this module's assembly all mean the same thing. Do not "tidy" them into arbitrary values:
// `play::AkaoBank::find` locates the tables structurally, but the info column and every offset in the docs
// are read in these terms.
inline constexpr std::uint32_t kFf7DiscImageLoadVma = 0x80010000u;
inline constexpr std::uint32_t kFf7DiscImageBytes = 0x1e0000u;  // the fixture's flattened text size
// The PSF song slot's absolute address (what every FF7 minipsf program states in its PS-X EXE header) ...
inline constexpr std::uint32_t kFf7DiscSequenceVma = 0x801d0000u;
// ... and where that address lands in an image loaded at kFf7DiscImageLoadVma: 0x1c0000, measured, not 0x1d0000.
inline constexpr std::uint32_t kFf7DiscSequenceOffset = kFf7DiscSequenceVma - kFf7DiscImageLoadVma;
inline constexpr std::uint32_t kFf7DiscInstrAllOffset = 0x0e0000u;
inline constexpr std::uint32_t kFf7DiscInstrDatOffset = 0x156000u;
inline constexpr std::uint32_t kFf7DiscInstr2AllOffset = 0x158000u;
inline constexpr std::uint32_t kFf7DiscInstr2DatOffset = 0x196000u;

// ============================================================================
// SOUND/EFFECT.ALL, measured from the FF7 driver's own loader
// ============================================================================
// `system_akao_load_effect` copies 0xC800 bytes of the file to its buffer; `system_akao_sound_get_sequence`
// reads `u16 table[(sound_id & 0x3ff) * 2 + layer]` as a BYTE offset from base + 0x1000, with 0xFFFF meaning
// "this layer is absent", and a sound exists when either layer exists. The file is therefore exactly
// 0xC800 bytes on a retail disc (25 CD sectors).
inline constexpr std::uint32_t kFf7DiscEffectSlotCount = 0x400u;   // sound ids are masked to 10 bits
inline constexpr std::uint32_t kFf7DiscEffectStreamBase = 0x1000u;  // stream offsets are relative to here
inline constexpr std::uint32_t kFf7DiscEffectAllBytes = 0xC800u;    // what the driver loads

// What kind of image the file is. Both are read; the raw form needs its user-data sector offset resolved
// (2048-byte ISO sectors vs 2352-byte raw sectors with a 16-byte header / 288-byte tail, mode 1 or mode 2).
enum class DiscImageFormat : std::uint8_t {
  Unknown = 0,
  Iso9660 = 1,   // 2048-byte user-data sectors
  Raw2352 = 2,   // a raw `.bin`/`.img` track with 2352-byte sectors
};

// HOW A ROW'S BYTES WERE FOUND — which `decodeFf7DiscSong` must reproduce to read the same bytes again.
enum class Ff7SequenceSource : std::uint8_t {
  AkaoDirect = 0,    // an AKAO header in the file's own bytes (a `.SND`, or any uncompressed carrier)
  AkaoGzip = 1,      // an AKAO header in the file's gzip payload (FF7's module overlays: 8-byte header + gzip)
  AkaoLzss = 2,      // an AKAO header in the file's FF7 LZSS payload (per-file data)
  EffectStream = 3,  // a SOUND/EFFECT.ALL one-shot stream, wrapped in a minimal AKAO header at decode time
};

[[nodiscard]] constexpr const char* sequenceSourceId(Ff7SequenceSource source) noexcept {
  switch (source) {
    case Ff7SequenceSource::AkaoDirect: return "akaodirect";
    case Ff7SequenceSource::AkaoGzip: return "gzip";
    case Ff7SequenceSource::AkaoLzss: return "lzss";
    case Ff7SequenceSource::EffectStream: return "effect";
  }
  return "unknown";
}

// One file found by the ISO9660 walk. `offset` is the file data's byte offset in the image's 2048-byte
// USER-DATA space: for a `.iso` that is the file's byte offset in the image; for a raw-2352 `.bin` it is the
// extent's LBA * 2048 (the reader resolves the raw sector headers every time it reads, because a raw file's
// data is not contiguous). `size` is the ISO directory record's size.
struct Ff7DiscFile {
  std::string path;  // ISO path, '/' separated, upper-case, no ";1" version suffix ("FIELD/FLEVEL.DAT")
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
};

// ONE DETECTED AKAO SEQUENCE / SOUND EFFECT. `row.sourceIndex` is this entry's index in Ff7DiscScan::songs;
// `kind` says which tab it belongs in.
//
// `sequenceOffset` is the offset of the sequence (or, for Ff7SequenceSource::EffectStream, of the first
// stream) inside the bytes the scan actually searched: the file's own bytes for AkaoDirect, the decompressed
// payload for the two compressed carriers. `layerFileOffsets`/`layerLengths` are set only for EffectStream
// rows and hold every stream of that sound (1 or 2), as absolute offsets into SOUND/EFFECT.ALL and lengths.
struct Ff7DiscSong {
  collection::CatalogSong row;
  Ff7SequenceSource source = Ff7SequenceSource::AkaoDirect;
  std::uint32_t fileIndex = 0;       // index into Ff7DiscScan::files
  std::uint32_t sequenceOffset = 0;  // offset of the "AKAO" header (or first effect stream) inside the carrier
  std::vector<std::uint32_t> layerFileOffsets;  // EffectStream only
  std::vector<std::uint32_t> layerLengths;      // EffectStream only
  std::uint16_t akaoId = 0;  // the header's own song id, or the effect number for an EffectStream row
};

// THE WHOLE OFFER, with the evidence. The shell builds a `collection::SongCatalog` from `songs`; tests pin
// counts, ids and the sample-side evidence. `instr*` and `effectAll` hold the SOUND/ files the disc itself
// supplied, because the playback image (and every effect wrapper) is assembled from them at decode time (and a
// synthetic ISO in the tests supplies the fixture's tables the same way).
//
// THE ADDRESS A CATALOGUE ROW CARRIES, for the info column: `address` is the byte offset, in the image as
// opened, of the FILE that carries the sequence (the exact sequence location for an AkaoDirect row; the
// container start for a compressed carrier), and `length` is the sequence's own 16+size bytes (for an
// EffectStream row, the sum of its stream bytes). `addressIsAram` is always false: a disc offset is not ARAM.
struct Ff7DiscScan {
  bool isFf7 = false;
  std::string detail;  // one-line probe/scan evidence, for the info column's file row and for error text
  std::string volumeLabel;
  std::string bootExecutable;  // SYSTEM.CNF's BOOT= target ("SCUS_941.63"), when the disc states it
  DiscImageFormat format = DiscImageFormat::Unknown;
  std::uint64_t imageBytes = 0;
  std::vector<Ff7DiscFile> files;
  std::vector<Ff7DiscSong> songs;  // music then sound effects by kind; sourceIndex indexes this vector
  std::vector<std::uint8_t> instrAll;
  std::vector<std::uint8_t> instrDat;
  std::vector<std::uint8_t> instr2All;
  std::vector<std::uint8_t> instr2Dat;
  std::vector<std::uint8_t> effectAll;
  bool hasSoundDirectory = false;
  bool hasEffectAll = false;

  // Scan evidence, so a report can state what was walked and what was rejected instead of only the survivors.
  std::size_t filesScanned = 0;        // files whose bytes (or decompressed payload) were searched
  std::size_t filesDecompressed = 0;   // of those, files that had a gzip/LZSS payload searched
  std::size_t filesSkipped = 0;        // files too large to scan or unreadable at scan time
  std::size_t akaoSequencesFound = 0;  // structurally valid AND decodable sequences, before dedupe
  std::size_t invalidSequences = 0;    // structurally valid headers whose decode failed (never listed)
  std::size_t duplicateSequences = 0;  // decodable sequences dropped because their id was already listed
  std::size_t soundEffectsInFile = 0;  // EFFECT.ALL entries with at least one stream
  std::size_t soundEffectsUndecodable = 0;  // entries listed with verified=false (wrapper did not decode)
};

// A DECODED SONG / SOUND EFFECT, ready for the shell's existing document path.
struct Ff7DecodedSong {
  Ff7DiscSong song;
  // The flattened program image (sequence in the 0x801d0000 slot, INSTR tables at the offsets above),
  // `loadVma = kFf7DiscImageLoadVma`. This is what `akao::decodeAt`, `AkaoBank::find`, the player and the hex
  // view all read; an ISO song therefore needs no separate playback path. initialPc/initialSp stay 0: an
  // assembled disc image is a data view, and nothing in the sequencer's playback path runs the MIPS core.
  psf::Program program;
  akseq::codec::akao::Sequence sequence;
  std::string detail;  // where it came from and what the decode cost, for the status bar
};

// SCAN OPTIONS. `collectSoundEffects` exists so the music-only answer can be asserted separately (the user's
// order: music extraction first, then effect detection) and so a UI that only wants the music tab does not
// pay for the effect research walk.
struct Ff7ScanOptions {
  bool collectSoundEffects = true;
  bool collectMusic = true;
};

// A CHEAP PROBE, for the Open flow and for the info column before a full walk: find the ISO9660 volume,
// identify FF7 from its own files, report what it found. Does not scan module files for sequences.
[[nodiscard]] base::Result<Ff7DiscScan> probeFf7Disc(const std::filesystem::path& imagePath);

// THE FULL SCAN: probe, walk every file, find and validate AKAO sequences, read the SOUND/INSTR tables, and
// build `songs`. A non-FF7 disc is a structured error (this build's ISO support is FF7 only, by the user's
// scope); a malformed or unsupported image is the same kind of answer, never a silent empty list.
[[nodiscard]] base::Result<Ff7DiscScan> scanFf7Disc(const std::filesystem::path& imagePath,
                                                    const Ff7ScanOptions& options = Ff7ScanOptions{});

// DECODE ONE ROW. `songIndex` indexes `scan.songs`. Returns the playback image, the decoded model and the
// evidence. A sequence that no longer decodes is an error result, not a partially-filled song.
[[nodiscard]] base::Result<Ff7DecodedSong> decodeFf7DiscSong(const std::filesystem::path& imagePath,
                                                             const Ff7DiscScan& scan,
                                                             std::size_t songIndex);

// THE TITLE TABLE the scan uses for the game's own music numbers, as (id, title). Built from the fixture set's
// AKAO headers and PSF tags (90 measured pairs: for each of the 90 `FF7PSF/*.minipsf` files the AKAO header at
// the 0x801d0000 slot gives the id and the file's `[TAG] title` gives the title; measured 2026-10-22, ids 2-99
// with the gaps the game has, 90 unique ids and 90 unique titles). Exposed so a test can pin that a disc id
// maps to the same title the PSF set uses; a title table that mentions track names is facts about the game,
// not copyrighted data, and no sequence bytes are carried.
struct Ff7MusicTitle {
  std::uint16_t id = 0;
  const char* title = "";
};
[[nodiscard]] std::span<const Ff7MusicTitle> ff7MusicTitles() noexcept;

}  // namespace akseq::codec::psx
