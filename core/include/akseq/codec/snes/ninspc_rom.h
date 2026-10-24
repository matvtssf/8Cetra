// Akao Sequencer — the N-SPC `.spc` reader: Super Mario World cartridge support.
//
// THE USER'S REQUEST (2026-10-24): "loading Super Mario World roms does not search for the music
// nor display a sound effect list". The SMW driver runs in ARAM — the game uploads the driver,
// the song list tree, every song's blocks and the sample bank from the cartridge — and every
// upload is a VERBATIM copy, which this file exploits: a snapshot's ARAM content appears in the
// ROM at a constant per-region offset, so a song can be decoded FROM THE ROM by assembling the
// ARAM image the driver would run and handing it to the ordinary `.spc` reader
// (`decodeNinSpcSpc`).
//
// THE MEASURED CARTRIDGE MAP (stock USA ROM, `SMW/Super Mario World (USA).sfc`, 2026-10-24; each
// region was derived by correlating a snapshot's ARAM bytes against the ROM and validated by
// decoding every song the fixtures cover — 36 of 36 named songs validate):
//
//   ARAM $0400-$135F   driver code and data      (one upload)
//   ARAM $1360-$13FF   the song-list tree        (the game's runtime list, uploaded verbatim)
//   ARAM $1400-$7FFF   the song blocks           (THREE upload regions; a song lives in one)
//   ARAM $8000-$BFFF   the DSP directory + BRR sample bank (DSP $5D = $80)
//
// The three song regions' offsets are NOT hardcoded: the list tree's own ROM position comes from
// a byte pattern (the stock list content), and each song's region is found at open time by
// locating that song's playlist bytes in the ROM and validating the playlist structure against
// the candidate offset — so a differently-laid-out dump (All-Stars, a region variant) still
// reads as long as its uploads are verbatim.
//
// SOUND EFFECTS: SMW's effects do NOT use the N-SPC vcmd space this file serves — the driver's
// sound-effect engine has its own command set, uploaded per effect. The `.spc` fixture set the
// corpus was built from contains SFX-only captures, and their region was correlated (the SFX
// library block), but the command space itself is undecoded: the sound-effect list this round
// deliberately DOES NOT fake — see docs/132 §9 for the measured starting line.

#pragma once

#include "akseq/base/error.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// Everything the probe learned about an SMW cartridge image.
struct NinSpcRomProbe {
    bool isSmwRom = false;
    std::string reason;  // why not, when isSmwRom is false

    // The ROM offset of ARAM $1360 — the song-list tree's root. Every list-tree read goes
    // through this base; the song regions are per-song and derived on demand.
    std::uint32_t listRomBase = 0;
};

// Probe a cartridge image for the SMW music layout. Pure: the same bytes always answer the same.
[[nodiscard]] NinSpcRomProbe probeNinSpcSmwRom(std::span<const std::uint8_t> rom);

// One song of the stock Super Mario World soundtrack. The playlist address is where the game's
// own list names it (the `.spc` fixtures' decode anchored these); the title is the fixture set's
// name for it (the ROM carries no titles — the provenance is the same as FF5's generated table).
struct NinSpcRomSong {
    std::uint16_t playlistAram;
    const char* title;
};

// The stock soundtrack's table, in the game's own order. Generated 2026-10-24 from the
// `SMW/*.spc` fixture set: every row's playlist was located by the fixtures' decode and
// validated against the ROM (docs/132 §9).
[[nodiscard]] std::size_t ninSpcSmwRomSongCount();
[[nodiscard]] const NinSpcRomSong& ninSpcSmwRomSong(std::size_t index);

// Assemble the ARAM image the driver runs for ONE song and return it as a synthetic `.spc`
// (header + ARAM + DSP registers) that `decodeNinSpcSpc` and the bank builder read unchanged.
// The song's playlist address is written into the zero-page cursor, so the reader's own song
// locator finds it — no reader changes for the ROM path.
// Fails with a named reason when the song's region cannot be located or validated.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcSmwRomSpc(
    std::span<const std::uint8_t> rom, std::uint32_t listRomBase, std::uint16_t playlistAram);

}  // namespace akseq::codec::snes
