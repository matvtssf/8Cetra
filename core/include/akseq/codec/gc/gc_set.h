// Akao Sequencer — GameCube JAudio: the set image and its loader (the driver's whole input).
//
// WHY A SET IMAGE. A GameCube song is not one file: it is a BMS sequence (inside the game's sequence archive),
// a bank (inside the `.baa` audio archive) and the `.aw` wave archives the bank's wave systems name. The
// driver contract hands an input driver ONE byte span (`InputKind::SetImage`), so the loader assembles those
// files into a `GcSetImage` envelope and the driver parses it — the same shape the N64 driver uses
// (docs/167 §167.2.8), which keeps the input "the whole input is these bytes" and keeps the driver a pure
// function of the span.
//
// SOURCES THE LOADER ACCEPTS (docs/194 §194.7 item 3):
//   * an EXTRACTED DIRECTORY tree — a disc's `Audiores/` (TP) or `AudioRes/` (the Collector's Edition shells),
//     or an arbitrary tree containing the files. The loader walks it for: sequence archives
//     (`*.arc`, Yaz0/RARC, whose `.bms` members become the catalogue rows), plain `*.bms` files (the Wind
//     Waker demo extraction), the `*.baa` audio archive, and every `*.aw` wave archive.
//   * the set image itself (serialise here, parse in the driver).
//
// WIRE FORMAT ("GCJ1", deterministic, big-endian):
//   0x00 "GCJ1"; 0x04 u32 version (1); 0x08 u32 sequenceCount;
//   then per sequence: u32 nameLength, name bytes, u32 byteLength, BMS bytes;
//   then: u32 audioArchiveLength, bytes (0 when the tree has no JAudio v2 `.baa` — the Wind Waker demo's JAI
//   init container is a separate format, reported rather than fabricated);
//   then: u32 waveArchiveCount; per wave archive: u32 nameLength, name bytes, u32 byteLength, bytes.
//   Every count/size is bounded and every overrun is a named CorruptHeader/TooSmall — never a partial read.
//
// The loader does file I/O because it is the loader (the N64 `buildSetFromExtractedFiles` precedent); the
// codec's decoders stay pure functions of their bytes (docs/83 §2). The raw `.bms` documents and the bank
// are carried verbatim: the input side does not convert samples (docs/189 D189-4 — see gc_hub_material.h).

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// PROGRESS FOR A LONG LOAD (2026-11-14, the user's "we also need a progress bar for when the isos are
// loading"): a 1.4 GiB disc image, or Twilight Princess' 232 wave archives, can take seconds; the loader
// reports which file it is reading and how many of the AUDIO files it still has to read. `phase` is a
// diagnostic English line (the caller localises its own chrome and can show the file name as-is). Purely
// optional: an empty callback costs one branch per file.
struct GcSetLoadProgress {
  std::string phase;              // "opening disc image", "scanning folder", "reading disc image"
  std::string file;               // the audio file being read (empty for the phase-only reports)
  std::size_t filesDone = 0;
  std::size_t filesTotal = 0;
  std::uint64_t bytesDone = 0;
  std::uint64_t bytesTotal = 0;
};
using GcSetLoadProgressFn = std::function<void(const GcSetLoadProgress&)>;

struct GcSequenceDocument {
  std::string name;                 // the BMS member's own name ("zeldamain.bms", "dungeon.bms", ...)
  std::vector<std::uint8_t> bytes;  // the BMS bytecode, verbatim
};

struct GcWaveArchiveBlob {
  std::string name;                 // the `.aw` base name the wave system uses ("ZeldaPakSE_0.aw", ...)
  std::vector<std::uint8_t> bytes;  // the archive bytes, verbatim
};

struct GcSetImage {
  std::string provenance;                     // what the loader read ("directory: ..."), report only
  std::vector<GcSequenceDocument> sequences;  // the catalogue rows, in a deterministic order
  // Streamed music files (`AudioRes/Stream/*.ast`). Set-image version 2 appends this section; a version-1 image
  // reads as an empty list. These are rows the catalogue can list for discs whose music is streamed.
  std::vector<GcSequenceDocument> streams;
  // JAI v1 (Wind Waker) init container (`Audiores/Banks/JaiInit.aaf`). Present instead of `audioArchive` on a
  // JAI disc; the import parses it as the bank. Set-image version 3 appends it as a blob.
  std::vector<std::uint8_t> jaiInit;
  std::vector<std::uint8_t> audioArchive;     // the `.baa` bytes; empty = no JAudio v2 bank in the tree
  std::vector<GcWaveArchiveBlob> waveArchives;
  std::vector<std::string> loaderNotes;  // what the loader could not find (report lines)
};

[[nodiscard]] Result<std::vector<std::uint8_t>> serialiseSetImage(const GcSetImage& image);

[[nodiscard]] Result<GcSetImage> parseSetImage(std::span<const std::uint8_t> bytes);

// List every FILE on a GameCube disc image (read-only diagnostic). The JAI v1 discs (Wind Waker) keep their bank
// in an init container that is neither `.baa` nor `.aw`, so the set's audio-file filter never sees it; this returns
// the full FST list by name so that container can be found and parsed.
[[nodiscard]] Result<std::vector<std::string>> listGcDiscFiles(const std::filesystem::path& imagePath);

// Read one file from a GameCube disc image by its FST path (read-only diagnostic). Refuses a path that is not a
// file on the disc by name.
[[nodiscard]] Result<std::vector<std::uint8_t>> readGcDiscFile(const std::filesystem::path& imagePath,
                                                               const std::string& discPath);

// Build the set from a GameCube disc image FILE: a raw ISO/GCM or an RVZ (zstd-compressed, Dolphin WIA-v2;
// `gc_disc_image.h`). Streams the 0x440-byte boot header and the FST region, then reads ONLY the audio files
// it needs (the sequence archive inside `.../Seqs/`, the `.baa` and every `.aw`); a 1.4 GiB image is never
// held whole in either container. `detail` as above.
[[nodiscard]] Result<GcSetImage> buildSetFromDiscImageFile(const std::filesystem::path& image,
                                                          std::string* detail = nullptr,
                                                          const GcSetLoadProgressFn& progress = {});

// Build the set from an extracted directory tree. `detail` (optional) receives the first refusal sentence
// for a caller that wants to show it; the Result's Error carries it too.
[[nodiscard]] Result<GcSetImage> buildSetFromDirectory(const std::filesystem::path& directory,
                                                       std::string* detail = nullptr,
                                                       const GcSetLoadProgressFn& progress = {});

}  // namespace akseq::codec::gc
