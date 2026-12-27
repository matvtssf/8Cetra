#pragma once

#include "akseq/codec/genesis/sonic1_driver.h"

namespace akseq::codec::genesis {

[[nodiscard]] bool isSonic2Rom(std::span<const std::uint8_t> rom) noexcept;

// Sonic the Hedgehog 2's cartridge sound driver is a Z80 program, compressed
// in the 68k ROM and uploaded to Z80 RAM by the game.  This path performs the
// same sax decompression into a private 8 KiB Z80 RAM image and executes the
// original code: entry 0x0000 initialises it, then its IM1 handler at 0x0038
// runs once per 60 Hz VBlank.  YM2612 latch/data writes (0x4000..0x4003),
// SN76489 writes (0x7F11), the bank register (0x6000..0x6008) and the ROM
// window at 0x8000 are mapped; register writes feed the same capture pipeline.
//
// soundId uses the native Sonic 2 queue byte: music 0x81..0x9F, SFX 0xA0..0xF0.
// Original-driver execution covers FM/PSG sequencing; Z80 DAC output is not
// yet rendered by this path.
[[nodiscard]] base::Result<driver::ImportedSong> importSonic2DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    Sonic1DriverRunReport* report = nullptr);

[[nodiscard]] std::vector<int> sonic2DriverMusicIds();
[[nodiscard]] std::vector<int> sonic2DriverSfxIds();

}  // namespace akseq::codec::genesis
