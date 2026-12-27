// Akao Sequencer -- Konami SNES LZSS decompressor and ROM upload script runner.
//
// Shared by the Konami N-SPC cartridge readers (Super Castlevania IV, TMNT IV: Turtles in Time)
// and the Konami Proprietary SPC700 cartridge reader (Contra III: The Alien Wars).
// See docs/252-konami-snes-driver.md section 252.2.
//
// Compressor format (100% byte-exact across all three USA LoROM images):
//   * 16-bit LE compressed size header (includes the 2-byte header itself);
//   * 1024-byte zero-initialised ring buffer, write cursor starts at 0x3DF;
//   * command byte `b`:
//       0x00..0x7F  LZ copy: len = (b >> 2) + 2, src = ((b & 3) << 8) | nextByte
//       0x80..0x9F  literal copy: (b - 0x80) bytes
//       0xA0..0xBF  zero-interleaved pairs: (b - 0xA0) + 2 pairs of (0x00, nextByte)
//       0xC0..0xDF  RLE fill: (b - 0xC0) + 2 copies of nextByte
//       0xE0..0xFE  zero fill: (b - 0xE0) + 2 zeroes
//       0xFF        end of stream

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::snes {

// Convert a LoROM SNES address (bank:addr, addr >= $8000) to a file offset.
// High bank bit ($80) is masked off.
[[nodiscard]] std::size_t konamiLoRomToFileOffset(std::uint16_t addr,
                                                  std::uint8_t bank) noexcept;

// Decompress one Konami LZSS block starting at `offset` in `rom`.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> konamiDecompressLzss(
    std::span<const std::uint8_t> rom, std::size_t offset,
    std::size_t maxOut = 0x10000);

struct KonamiUploadResult {
  std::size_t endOffset = 0;  // byte offset immediately after the 0xFFFF terminator
  int ops = 0;                // number of upload commands executed
};

// Execute a Contra III / SCIV style upload script into `aram` (must be 64 KiB):
//   0xFFFF  end
//   0xFFFE  RAW copy:  [dest:u16 LE][srcAddr:u16 LE][srcBank:u8][len:u16 LE]
//   other   LZSS copy: [dest:u16 LE][srcAddr:u16 LE][srcBank:u8]
[[nodiscard]] base::Result<KonamiUploadResult> runKonamiUploadScript(
    std::span<const std::uint8_t> rom, std::size_t scriptOffset,
    std::span<std::uint8_t> aram, int maxOps = 64);

// Execute a TMNT IV style 5-byte upload script into `aram` (must be 64 KiB):
//   0xFFFF  end
//   other   [dest:u16 LE][srcAddr:u16 LE][srcBank:u8]
//           If (srcBank & 0x80) != 0: length-prefixed RAW copy (u16 LE total size incl. header).
//           Else: Konami LZSS block.
[[nodiscard]] base::Result<KonamiUploadResult> runKonamiTmnt4UploadScript(
    std::span<const std::uint8_t> rom, std::size_t scriptOffset,
    std::span<std::uint8_t> aram, int maxOps = 64);

}  // namespace akseq::codec::snes
