// Akao Sequencer — The Legend of Zelda: A Link to the Past (USA) cartridge reader.
//
// Music (33 unique songs across the three IPL upload banks) and sound effects (116 primary
// effects across the driver's three resident tables, with companion-voice chains merged into
// multi-track songs) assembled straight from the cartridge into synthetic `.spc` snapshots consumed
// by the single shared N-SPC reader (`decodeNinSpcSpc`).

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct NinSpcAlttpRomProbe {
    bool isAlttpRom = false;
    std::string reason;

    std::uint32_t bootChainRom = 0;   // Bank 1 (resident driver + SFX + samples + Overworld)
    std::uint32_t bank2ChainRom = 0;  // Bank 2 (Dungeon overlay)
    std::uint32_t bank3ChainRom = 0;  // Bank 3 (Ending/Credits overlay)
    std::uint32_t sfxBlockRom = 0;    // ROM offset of the ARAM $17C0 SFX block payload
    std::size_t songCount = 0;
};

struct NinSpcAlttpRomSong {
    std::uint8_t songId = 0;        // 1..34 (ID 24 duplicates 18 and is omitted)
    std::uint8_t bank = 0;          // 1 = Boot/Overworld, 2 = Dungeon, 3 = Ending/Credits
    std::uint16_t playlistAram = 0; // ARAM address read from $D000 + (songId - 1) * 2
    const char* title = "";
};

struct NinSpcAlttpRomSfx {
    int index = 0;                // setId * 256 + sfxId (1-based within each set)
    int setId = 0;                // 1 = $17C0 table, 2 = $1820 table, 3 = $191C table
    int sfxId = 0;                // 1-based table ID
    std::uint32_t romOffset = 0;  // cartridge offset of the stream's first byte
    std::size_t length = 0;       // walked stream length in bytes (terminator included)
    bool addressIsAram = false;   // false: romOffset is a cartridge offset
};

// Probe a cartridge image by content anchors (never file name or ROM offset).
[[nodiscard]] NinSpcAlttpRomProbe probeNinSpcAlttpRom(std::span<const std::uint8_t> rom);

// The 33 unique stock soundtrack rows (IDs 1..23, 25..34).
[[nodiscard]] std::size_t ninSpcAlttpRomSongCount();
[[nodiscard]] const NinSpcAlttpRomSong& ninSpcAlttpRomSong(std::size_t index);

// Assemble a synthetic `.spc` for one music row and verify via `decodeNinSpcSpc`.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcAlttpRomSpc(
    std::span<const std::uint8_t> rom, const NinSpcAlttpRomProbe& probe, std::size_t songIndex);

// List the 116 primary resident sound effects across the three SFX tables (companion sub-voices
// spawned via the driver's $17FF/$189D/$1999 chaining tables are merged into their primary SFX).
[[nodiscard]] std::vector<NinSpcAlttpRomSfx> listNinSpcAlttpRomSoundEffects(
    std::span<const std::uint8_t> rom);

// Assemble a synthetic `.spc` playing one sound effect through the Standard N-SPC path.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcAlttpRomSfxSpc(
    std::span<const std::uint8_t> rom, int sfxIndex);

}  // namespace akseq::codec::snes
