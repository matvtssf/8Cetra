// Akao Sequencer — Nintendo GameCube / Wii JAudio: the container layer (disc filesystem, Yaz0, RARC, TGC).
//
// WHAT THIS IS. A GameCube disc's audio lives in ordinary disc files: a sequence archive under
// `Audiores/Seqs/` (Yaz0-compressed JKRArchive holding BMS files), wave archives under
// `Audiores/Waves/*.aw`, and a bank/audio archive (`.baa`/`.aaf`). The disc itself is a GCM/ISO image: a
// boot header, a file-system table (FST) and the files. The Collector's Edition discs additionally embed
// whole GameCube images inside `tgc/*.tgc` containers (the Wind Waker shop demo), which is a second
// container layer this module unwraps.
//
// THE LAYOUTS ARE MEASURED, NOT ASSUMED (docs/194 §194.1; probes and corpus in tools/gc_jaudio_probe.py):
//
//   disc image (GCM/ISO):
//     0x00 boot header; magic 0xC2339F3D at 0x1C; game id p[0..6]; title p[0x20..]
//     0x1C FST offset (u32 BE) at 0x424; FST size at 0x428
//     FST, headerless GameCube layout (the layout these discs use):
//        entries are 12 bytes each: u32 {type:1|0 in the top byte, nameOffset in the low 24 bits},
//        u32 offset, u32 size. Entry 0 is the root DIRECTORY and its size field is the ENTRY COUNT.
//        A directory's offset is its PARENT DIRECTORY INDEX (entry 0's parent is itself, index 0).
//        A file's offset is its absolute offset in the image, relative to the image's start.
//        Names are NUL-terminated ASCII strings living at `entryCount * 12` + nameOffset.
//     (the documented layout — u32 count, u32 unknown, entries — is also accepted, because the format
//      exists in the wild in both shapes; docs/194 §194.1)
//   Yaz0:
//     0x00 "Yaz0"; 0x04 u32 decompressed size; 0x08..0x10 u32 x2 unused; 0x10 the stream:
//     a flag byte whose bits (from the top) say literal (1) or back-reference (0); a back reference is
//     two bytes: hi nibble = length-2 (or 0 -> a third byte is length-0x12), low 12 bits = distance-1.
//   RARC (JKRArchive):
//     0x00 "RARC"; 0x04 u32 fileSize; 0x08 u32 headerSize (0x20); 0x0C u32 dataOffset;
//     0x10 u32 dataSize; 0x14 u32 x2 unused; 0x20 u32 numDirs; 0x24 u32 dirTableOffset (+0x20);
//     0x28 u32 numFiles; 0x2C u32 fileTableOffset (+0x20); 0x30 u32 stringSize; 0x34 u32 stringOffset (+0x20)
//     dirs: 0x10 bytes: u32 nameOffset (4), u16 hash, u16 numEntries, u32 firstEntryIndex
//     files: 0x14 bytes: u16 id, u16 flags (0x0200 = directory), u16 nameOffset, u16 hash,
//            u32 dataOffset (relative to the data region), u32 dataSize, u32 x2 unused
//     the data region starts at fileSize - dataSize (the game's tool sets dataOffset accordingly).
//   TGC (the embedded-disc container; measured on ZL_WindWakerUSASHOP...tgc):
//     0x00 "AE0F38A2" magic; 0x08 = 0x8000; 0x0C = 0x100000; 0x10 = FST offset; 0x14 = FST size;
//     0x1C = main.dol offset; 0x24 = file data start; 0x34 = the first file's original disc offset.
//     0x8000 embedded boot header (magic 0xC2339F3D at 0x801C), then the embedded FST at `FST offset`,
//     then the embedded DOL, then the file bodies: sorted by their ORIGINAL disc offset, packed back to
//     back from `file data start`, each starting on a 4-byte boundary. Verified on the real container:
//     120/120 known-magic probes land, and the predicted end equals the container size byte-exactly.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2). Callers own
// the bytes (the loader reads a disc/extracted directory; RVZ decoding is a loader concern, docs/194 §194.7
// item 2).

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::gc {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// One entry of a GameCube filesystem. `offset` is relative to the image start (the FST's own convention).
struct GcFileEntry {
  std::string path;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  bool directory = false;
};

// One archive member, already extracted.
struct ExtractedFile {
  std::string path;
  std::vector<std::uint8_t> bytes;
};

// Yaz0 -> uncompressed bytes. `maxOutputBytes` refuses a decompression bomb by name (Code::CorruptHeader)
// instead of allocating whatever the header claims.
[[nodiscard]] Result<std::vector<std::uint8_t>> decompressYaz0(
    std::span<const std::uint8_t> data, std::size_t maxOutputBytes = 256u * 1024u * 1024u);

// The GameCube filesystem of one disc image. `image` begins at the boot header (a raw ISO/GCM, or a TGC's
// embedded image with its boot header at 0x8000 — the caller slices the span).
[[nodiscard]] Result<std::vector<GcFileEntry>> parseDiscFilesystem(std::span<const std::uint8_t> image);

// THE STREAMING HALF OF THE SAME FILESYSTEM (2026-11-14): a disc image is 1.4 GiB, so the loader reads the
// 0x440-byte boot header and the FST region only and then seeks to the audio files it needs. `parseFstTable`
// is the same walker `parseDiscFilesystem` uses, taking the FST bytes and the IMAGE SIZE so file bounds are
// still validated; `readDiscGeometry` validates the boot magic and returns the FST location.
struct GcDiscGeometry {
  std::uint32_t fileSystemOffset = 0;
  std::uint32_t fileSystemSize = 0;
};
[[nodiscard]] Result<GcDiscGeometry> readDiscGeometry(std::span<const std::uint8_t> bootHeader);
[[nodiscard]] Result<std::vector<GcFileEntry>> parseFstTable(std::span<const std::uint8_t> fstBytes,
                                                             std::uint64_t imageSize);

// A JKRArchive, accepting either a raw RARC or a Yaz0-compressed one (the discs store both shapes).
// Counts and sizes are bounded: a malformed archive is a named refusal, never an over-read.
[[nodiscard]] Result<std::vector<ExtractedFile>> readRarc(std::span<const std::uint8_t> data,
                                                          std::size_t maxFiles = 8192,
                                                          std::size_t maxMemberBytes = 64u * 1024u * 1024u);

// The TGC header fields this module uses, plus the embedded image's identity.
struct TgcHeader {
  std::uint32_t fileSystemOffset = 0;
  std::uint32_t fileSystemSize = 0;
  std::uint32_t dolOffset = 0;
  std::uint32_t dataStart = 0;
  std::uint32_t firstFileDiscOffset = 0;
  std::string gameId;
  std::string title;
};

[[nodiscard]] Result<TgcHeader> parseTgcHeader(std::span<const std::uint8_t> tgc);

// Every file of the embedded disc, extracted with the measured packing rule (order by original disc
// offset, 4-byte alignment from `dataStart`).
[[nodiscard]] Result<std::vector<ExtractedFile>> extractTgcFiles(std::span<const std::uint8_t> tgc);

}  // namespace akseq::codec::gc
