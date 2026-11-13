// Akao Sequencer — Lufia 1 / Lufia 2 (Estpolis Denki 1 & 2) SNES ROM loader (docs/179).
//
// Both USA ("Lufia") and Japan ("Estpolis Denki") LoROM images are detected by driver/table
// signatures (never by title or filename), decompressed with the game's 65816 LZSS routine,
// and assembled into a self-contained 66 KiB `.spc` snapshot for the unified `openLufiaSpc` path.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/lufia_spc.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct LufiaRomSongEntry {
  int index = 0;
  std::uint32_t romOffset = 0;
  std::string title;
};

struct LufiaRomSfxEntry {
  int index = 0;
  std::uint16_t aramAddress = 0;
};

struct LufiaRomInfo {
  LufiaVersion version = LufiaVersion::Unknown;
  std::size_t headerOffset = 0;
  std::uint32_t driverRomOffset = 0;
  std::uint32_t songTableOffset = 0;
  std::uint32_t sampleTableOffset = 0;
  bool isJapan = false;
};

[[nodiscard]] LufiaRomInfo probeLufiaRom(std::span<const std::uint8_t> romBytes);

[[nodiscard]] base::Result<std::vector<LufiaRomSongEntry>> listLufiaRomSongs(
    std::span<const std::uint8_t> romBytes);

[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildLufiaSpcFromRom(
    std::span<const std::uint8_t> romBytes, int songIndex);

[[nodiscard]] base::Result<std::vector<LufiaRomSfxEntry>> listLufiaRomSoundEffects(
    std::span<const std::uint8_t> romBytes);

[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildLufiaSfxSpcFromRom(
    std::span<const std::uint8_t> romBytes, int sfxIndex);

}  // namespace akseq::codec::snes

