// Akao Sequencer -- the PlayStation disc-image layer shared by the per-engine ISO detectors.
//
// WHY THIS MODULE EXISTS. FF7's ISO support (ff7_iso.h, docs/124 W4) needed an ISO9660 reader, a sector
// reader that understands 2048-byte .iso images as well as raw 2352-byte .bin tracks (mode 1 and mode 2
// form 1) and a `.cue` resolver for a data track that is not at the file's start. None of that is FF7's:
// it is the disc's. The user, 2026-10-25: "I really don't think our ISO support should only work on FF7" --
// so the filesystem/sector half lives here, once, and every engine detector (FF7's AKAO scan, the SNTp scan
// for FF6 PSX / Chrono Trigger PSX, and embedded-cartridge detection) walks the SAME `DiscImage`.
//
// WHAT IT IS NOT. It does not identify a game, scan for music, decode anything or know what a song is. A
// caller opens the image once here, then walks `files` with its own rules; `readDiscFile` re-resolves the
// sector geometry on every read, because a raw track's user data is not contiguous in the file.
//
// A MALFORMED IMAGE IS A NAMED ERROR, never a silent empty tree: no primary volume descriptor, a malformed
// directory record, a file extent past the image end and an unsupported track type all say what failed.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "akseq/base/error.h"

namespace akseq::codec::psx {

using ByteVec = std::vector<std::uint8_t>;

// The ISO9660 user-data geometry of the opened track. Both forms are read; a raw form needs its user-data
// offset resolved (16 bytes into a mode-1 sector, 24 into a mode-2 form-1 sector).
enum class DiscImageFormat : std::uint8_t {
  Unknown = 0,
  Iso9660 = 1,   // 2048-byte user-data sectors
  Raw2352 = 2,   // a raw `.bin`/`.img` track with 2352-byte sectors
};

// One file found by the ISO9660 walk. `offset` is the file data's byte offset in the image's 2048-byte
// USER-DATA space: for a `.iso` that is the file's byte offset in the image; for a raw-2352 `.bin` it is the
// extent's LBA * 2048 (the reader resolves the raw sector headers every time it reads).
struct DiscFile {
  std::string path;  // ISO path, '/' separated, upper-case, no ";1" version suffix ("FIELD/FLEVEL.DAT")
  std::uint64_t offset = 0;
  std::uint64_t size = 0;
};

// THE OPENED DISC. `files` is the whole ISO9660 tree; the sector geometry is carried so `readDiscFile` can
// resolve a file's user bytes on every read (a raw track's data is not contiguous).
struct DiscImage {
  std::filesystem::path openedPath;  // the file actually read (the cue's image when a cue was opened)
  DiscImageFormat format = DiscImageFormat::Unknown;
  std::uint64_t imageBytes = 0;
  std::string volumeLabel;
  std::string systemIdentifier;
  std::string bootExecutable;  // SYSTEM.CNF's BOOT= target, when the disc states it
  std::vector<DiscFile> files;
  // SECTOR GEOMETRY -- internal to this layer; a detector reads files through readDiscFile, not these.
  std::uint64_t trackBaseOffset = 0;
  std::uint32_t sectorBytes = 2048;
  std::uint32_t userOffset = 0;
  std::uint32_t userBytes = 2048;
};

// Open an .iso / .bin / .img / .cue and walk its ISO9660 tree (or return a named error).
[[nodiscard]] base::Result<DiscImage> openDiscImage(const std::filesystem::path& imagePath);

// A file's index by ISO path (upper-case, no version suffix), or nullopt.
[[nodiscard]] std::optional<std::size_t> findDiscFile(const std::vector<DiscFile>& files,
                                                      std::string_view path);

// A file's bytes, with the read cap the caller accepts; a malformed extent is an error, not a short read.
[[nodiscard]] base::Result<ByteVec> readDiscFile(const DiscImage& disc, std::size_t index,
                                                 std::size_t cap);

// An arbitrary USER-DATA byte range of the image (a file's head, a sector run), with the same cap and
// extent checks. For a detector that wants a cheap probe of a large carrier without reading it whole.
[[nodiscard]] base::Result<ByteVec> readDiscRange(const DiscImage& disc, std::uint64_t userByteOffset,
                                                  std::size_t size, std::size_t cap);

}  // namespace akseq::codec::psx
