// Akao Sequencer -- Konami N-SPC cartridge readers (Super Castlevania IV & TMNT IV).
//
// Both games run Konami's derivative of Nintendo's Standard N-SPC driver (`NinSpcProfile::Konami`),
// upload their driver/BRR/songs using Konami's LZSS compressor (`konami_lzss.h`), and carry
// resident sound-effect pointer tables inside ARAM (SCIV `$116B`, 109 entries; TMNT IV `$1100`,
// 48 entries). See docs/252-konami-snes-driver.md §252.2-252.3.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct NinSpcKonamiRomSong {
    int index = 0;
    std::string title;
    std::uint32_t romOffset = 0;   // script entry offset (or ARAM address if resident)
    std::uint16_t destAram = 0;    // $3C00 (SCIV) or $3000 (TMNT IV)
    std::uint16_t srcAddr = 0;     // LoROM source address
    std::uint8_t srcBank = 0;      // LoROM source bank (TMNT IV bit7 = RAW)
    bool addressIsAram = false;
};

struct NinSpcKonamiRomProbe {
    bool isScivRom = false;
    bool isTmnt4Rom = false;
    std::string reason;
    std::uint32_t bootScriptOffset = 0;
    std::uint32_t songTableOffset = 0;
    std::uint16_t sfxTableAram = 0;
    std::vector<NinSpcKonamiRomSong> songs;
    std::vector<NinSpcKonamiSfx> sfx;
};

// Structurally probe a LoROM cartridge image for Super Castlevania IV or TMNT IV.
// Never relies on filename; decompresses candidate boot scripts and verifies via `probeNinSpcSpc`.
[[nodiscard]] NinSpcKonamiRomProbe probeNinSpcKonamiRom(std::span<const std::uint8_t> rom);

// Assemble a complete 66,048-byte `.spc` snapshot for one SCIV or TMNT IV song.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcKonamiRomSongSpc(
    std::span<const std::uint8_t> rom, const NinSpcKonamiRomProbe& probe, int songIndex);

// Assemble a complete 66,048-byte `.spc` snapshot for one resident SFX entry.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcKonamiRomSfxSpc(
    std::span<const std::uint8_t> rom, const NinSpcKonamiRomProbe& probe, int sfxIndex);

}  // namespace akseq::codec::snes
