#pragma once

#include "akseq/codec/genesis/sonic1_driver.h"

namespace akseq::codec::genesis {

[[nodiscard]] bool isSonic3Rom(std::span<const std::uint8_t> rom) noexcept;

// Sonic 3's 68k boot code copies its original Z80 SMPS Type 2 DAC driver
// literally from ROM 0xE6000 (0x1BFF bytes) into Z80 RAM and resets the Z80.
// This path performs the same image load into private Z80 RAM, executes the
// real entry at 0, and delivers the IM1 handler at 0x0038 once per 60 Hz
// frame.  Music is queued in the driver's zMusicNumber byte (Z80 0x1C0A);
// native music ids are 0x01..0x32, SFX 0x33..0xDB.
[[nodiscard]] base::Result<driver::ImportedSong> importSonic3DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    Sonic1DriverRunReport* report = nullptr);

[[nodiscard]] std::vector<int> sonic3DriverMusicIds();
[[nodiscard]] std::vector<int> sonic3DriverSfxIds();

}  // namespace akseq::codec::genesis
