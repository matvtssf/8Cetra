// Akao Sequencer -- TOSE "SNTp" songs on a PlayStation disc image (FF6 PSX, Chrono Trigger PSX).
//
// WHY THIS EXISTS. The SNTp input driver (sntp_import.h, docs/102/103) reads the flattened PSF image: one
// song overlay at 0x80150000 / 0x80170000, the shared `SNTp` library bank at 0x801F8000 and its sample
// payload at 0x80180000. A disc image carries the same three things, just not as one "song file": the
//   2026-10-25 probe of `CTPSX/iso/Chrono Trigger (Japan).bin` found
//     * `SND/CROBGM.BIN` (2.2 MB): 102 song overlays, each a 12-byte descriptor + `SNTp` bank + sequence;
//     * `SND/OMKBGM.BIN` (3.6 MB): 97 more overlays;
//     * `SND/CHRONO.VB` (407,584 B): the sample payload, byte-identical to the `ct.psflib` payload;
//     * root `ROM.BIN` (4,194,304 B): the Chrono Trigger SNES cartridge itself, left on the disc.
// and all 75 `CTPSX/*.psf` sequences are byte-identical to overlays inside CROBGM.BIN. So this module
// finds songs THE WAY THE GAME DOES NOT HAVE TO: walk the shared DiscImage (disc_image.h), validate each
// SNTp overlay structurally, name it by the SHA-256 of its sequence bytes (the generated table is
// psx_song_titles_generated.h), and find the sample payload by validating the overlays' own table starts
// against each candidate file. Nothing is hard-coded to a disc revision or a file name.
//
// DECODE re-assembles the flattened image the ordinary importer already understands: the overlay bytes at
// the game's own overlay VMA, a synthetic `SNTp` library bank at 0x801F8000 whose table covers the payload
// size, and the payload at 0x80180000. `importSntp` then produces the same `PsxImport` a PSF song does, so
// the shell's PSF path applies unchanged (and the user's sample-body names join by SHA-256 there).
//
// THE EMBEDDED CARTRIDGE. `SntpIsoScan::cartridges` lists SNES images found inside the disc, accepted ONLY
// on a complete cartridge header (printable title, known map mode, checksum/complement XOR 0xFFFF, ROM
// size byte consistent with the file). A random file cannot pass; the handler that opens the rows is the
// existing SNES driver, from the disc's own bytes at open time -- no copyrighted byte is shipped or copied
// into the repository.
//
// A NON-SNTP DISC IS A NAMED ERROR (a normal answer for the router that tries FF7 first), never an empty
// song list that looks like a successfully opened disc with no music.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "akseq/base/error.h"
#include "akseq/codec/psx/disc_image.h"
#include "akseq/codec/psx/psx_common.h"
#include "akseq/collection/song_catalog.h"
#include "akseq/psf/psf_file.h"

namespace akseq::codec::psx {

// The overlay VMA of each game's driver. These are the two measured overlay bases (sntp_import.h); a disc's
// overlay is loaded there by the game, and the importer's game detector keys on the same numbers.
inline constexpr std::uint32_t kSntpFf6OverlayVma = 0x80150000u;
inline constexpr std::uint32_t kSntpCtOverlayVma = 0x80170000u;

// ONE SONG FOUND ON THE DISC. `row` is what the Song List renders; `sourceIndex` is this vector's index and
// what `decodeSntpDiscSong` takes back.
struct SntpIsoSong {
  collection::CatalogSong row;
  std::string filePath;       // ISO path of the carrier ("SND/CROBGM.BIN")
  std::uint64_t fileOffset = 0;   // the file's offset in the image's user-data space (row.address base)
  std::uint32_t overlayOffset = 0;   // offset of the 12-byte descriptor inside the file
  std::uint32_t sequenceOffset = 0;  // offset of the sequence inside the file
  std::uint32_t sequenceBytes = 0;   // trimmed sequence length
  std::string sha256;                // SHA-256 of the trimmed sequence (the title table's key)
  std::uint8_t version = 0;
  std::uint8_t ppqn = 0;
  std::uint8_t tempo = 0;
  std::uint8_t tracks = 0;
  bool titled = false;               // the generated PSF-title table named it
  bool needsGlobalTable = false;     // a record names a sample id past the per-song table
};

// A SNES cartridge image found inside the disc. Structured facts only; the shell probes/opens it with the
// existing SNES driver (this module never imports a cartridge itself).
struct SntpIsoCartridge {
  std::string path;             // ISO path ("ROM.BIN")
  std::uint64_t offset = 0;     // the file's offset in the image's user-data space
  std::uint64_t size = 0;       // the cartridge image's bytes (file size minus a copier header)
  std::uint32_t headerOffset = 0;  // 0x7FC0 or 0xFFC0 inside the cartridge image
  std::string title;            // the cartridge's own internal title, trimmed
  std::uint8_t mapMode = 0;
  std::uint8_t region = 0;
  std::uint16_t checksum = 0;
};

// THE WHOLE OFFER for one disc, with the evidence a report can print.
struct SntpIsoScan {
  bool isSntp = false;
  std::string game;        // "ff6psx", "ctpsx", or "" when the titles identify neither
  std::string detail;      // one-line evidence for the status bar / error text
  DiscImageFormat format = DiscImageFormat::Unknown;
  std::uint64_t imageBytes = 0;
  std::string volumeLabel;
  std::vector<DiscFile> files;         // the disc's ISO9660 tree
  std::vector<SntpIsoSong> songs;      // in carrier-path then overlay-offset order
  std::vector<SntpIsoCartridge> cartridges;
  // The sample payload every song indexes into. Empty path = no payload was identified, and every song
  // row is then `verified == false` (shown, with its caveat).
  std::string payloadPath;
  std::uint64_t payloadOffset = 0;
  std::uint64_t payloadBytes = 0;
  // Scan evidence, so a report can state what was walked and what was rejected.
  std::size_t filesScanned = 0;
  std::size_t filesTooLarge = 0;
  std::size_t filesWithOverlays = 0;
  std::size_t overlayBlocks = 0;
  std::size_t duplicateSequences = 0;
  std::size_t titledSongs = 0;
  std::size_t songsNeedingGlobalTable = 0;
};

// ONE OVERLAY a raw byte span carries. This is the cheap, allocation-light half of the SNTp scan, for a
// caller that surveys a disc WITHOUT wanting the whole SNTp catalogue (`disc_streams.h`). `offset` is the
// 12-byte descriptor's offset in the span, so `offset + 0x0C` is the `SNTp` bank, and `sequenceOffset` is
// the sequence header's offset. Nothing is decoded or validated beyond the overlay predicate itself.
struct SntpOverlayRef {
  std::uint32_t offset = 0;
  std::uint32_t sequenceOffset = 0;
  std::uint8_t version = 0;
  std::uint8_t ppqn = 0;
  std::uint8_t tempo = 0;
  std::uint8_t tracks = 0;
};

// Every validated overlay in `bytes`, in offset order.
[[nodiscard]] std::vector<SntpOverlayRef> findSntpOverlays(std::span<const std::uint8_t> bytes);

// A CHEAP PROBE for the Open flow: reads a handful of candidate files and stops at the first valid overlay
// (and a valid cartridge header). `songs` in the result is partial -- the full scan is what lists them.
[[nodiscard]] base::Result<SntpIsoScan> probeSntpDisc(const std::filesystem::path& imagePath);
// THE FULL SCAN: walk every file, find/validate/dedupe overlays, name them, identify the payload, and list
// embedded cartridges. A non-SNTp disc is a structured error (BadSignature with the walk evidence).
[[nodiscard]] base::Result<SntpIsoScan> scanSntpDisc(const std::filesystem::path& imagePath);

// A DECODED SONG, ready for the shell's PSF document path.
struct SntpIsoDecodedSong {
  SntpIsoSong song;
  psf::Program program;   // the flattened image (overlay + synthetic library bank + payload)
  PsxImport import;       // the ordinary SNTp import of that image (bank, sequence, rows, names)
  std::string detail;     // where it came from and what was assembled
};

// DECODE ONE ROW. `songIndex` indexes `scan.songs`. A disc that does not yield the song's bytes is an error
// result, never a half-filled song.
[[nodiscard]] base::Result<SntpIsoDecodedSong> decodeSntpDiscSong(const std::filesystem::path& imagePath,
                                                                  const SntpIsoScan& scan,
                                                                  std::size_t songIndex);

}  // namespace akseq::codec::psx
