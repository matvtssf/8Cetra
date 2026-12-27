#pragma once

#include "akseq/codec/genesis/sonic1_driver.h"

namespace akseq::codec::genesis {

[[nodiscard]] bool isChaotixRom(std::span<const std::uint8_t> rom) noexcept;

// Knuckles' Chaotix (Sega 32X) stores its original SMPS Z80 Type 2 driver image
// literally at ROM 0x075B6A (0x1000 bytes) and a second 0x1000-byte block at
// 0x076AAE, both copied to Z80 RAM at 0 and 0x1000 before the Z80 is released.
// The driver's own three request slots are at Z80 0x1C0A; music ids are
// 0x01..0x29 and SFX ids are 0x2A..0x6E.
[[nodiscard]] base::Result<driver::ImportedSong> importChaotixDriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    Sonic1DriverRunReport* report = nullptr);

[[nodiscard]] std::vector<int> chaotixDriverMusicIds();
[[nodiscard]] std::vector<int> chaotixDriverSfxIds();

}  // namespace akseq::codec::genesis
