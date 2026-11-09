// Akao Sequencer — Nintendo 64 ROM container: byte order, header probe, Yaz0.
//
// WHAT THIS IS. Before a user's `.z64`/`.v64`/`.n64` can be located as an audio source it has to be
// (a) identified structurally, (b) normalised to the console's big-endian order in a NEW buffer (the user's
// bytes are the native anchor and are never mutated), and for Zelda64 titles (c) decompressed, because their
// retail ROM is a dmadata table pointing at Yaz0-compressed segments (docs/166 §2.2). This unit is the
// container half of N5: the ABI-specific locator (`n64_rom.cpp`'s later half / a separate increment) walks
// the game's own tables through these helpers; every fact here is docs/166 §2.1-§2.4 and docs/165 §2.
//
// THE MAGIC TABLE IS MEASURED [docs/166 §2.1]:
//   80 37 12 40 = .z64 (big-endian, the console's own)
//   37 80 40 12 = .v64 (16-bit byteswapped)   <-- the local OoT fixture is this one
//   40 12 37 80 = .n64 (32-bit word-little-endian)
// Identification is by the header's own bytes, never the file name.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 §2).

#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The three dump orders that ship in the wild (docs/166 §2.1).
enum class N64RomOrder : std::uint8_t { Unknown = 0, Z64 = 1, V64 = 2, N64 = 3 };

// The header fields the product needs before it can trust a ROM: enough to name the file and to refuse a
// non-N64 image, and nothing that requires decoding. `.z64` field offsets (a normalised image):
//   0x04 clock rate u32, 0x08 entry point u32, 0x20..0x33 title (20 bytes, NUL-padded), 0x3B..0x3E game code,
//   0x3F version byte [docs/166 §2.1; docs/165 §2].
struct N64RomProbe {
  N64RomOrder order = N64RomOrder::Unknown;
  std::string gameCode;  // "CZLE", "NSME", ...
  std::string title;     // the header's title text, trimmed of NUL/space padding
  std::uint32_t clockRate = 0;
  std::uint32_t entryPoint = 0;
  std::uint8_t version = 0;  // header 0x3F: 0 = 1.0, 1 = 1.1, ...
};

// Cheap structural probe: the 4 magic bytes of the documented orders, then the header fields. Never scans.
[[nodiscard]] N64RomProbe probeN64Rom(std::span<const std::uint8_t> image) noexcept;

// Normalise to the console's big-endian order in a NEW buffer; the caller keeps the original bytes (the
// native anchor). `.v64` swaps adjacent byte pairs; `.n64` reverses each 4-byte word; `.z64` copies.
[[nodiscard]] std::vector<std::uint8_t> normaliseN64Rom(std::span<const std::uint8_t> image,
                                                        N64RomOrder order);

// Yaz0 statistics for the report ("N segments decompressed, X bytes out").
struct Yaz0Stats {
  std::uint32_t decompressedBytes = 0;
  int copies = 0;
  int literals = 0;
};

// Decompress one Yaz0 blob (docs/166 §2.2's documented algorithm). Total: bad magic, a truncated stream, a
// short back-reference, an output longer than the declared size, or a declared size beyond `maxBytes` is a
// named Result error, never an over-read or an allocation blow-up.
[[nodiscard]] Result<std::vector<std::uint8_t>> yaz0Decompress(std::span<const std::uint8_t> blob,
                                                              Yaz0Stats* stats = nullptr,
                                                              std::uint32_t maxBytes = 64u * 1024u * 1024u);

}  // namespace akseq::codec::n64
