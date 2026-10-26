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
// THE MEASURED CARTRIDGE MAP (stock USA ROM, `SMW/Super Mario World (USA).sfc`; the shape was
// re-measured 2026-10-25 from the fixtures' resident ARAM — the game uploads with the loader's
// own DESCRIPTOR CHAINS, `[u16 length][u16 ARAM destination][payload]` runs terminated by a zero
// length, and every block is a verbatim copy):
//
//   resident chain, ROM $70000:  $0500 driver image | $5570 sound-effect records (the music
//                                instrument table sits at ARAM $5F46 inside this block)
//                                | $1360 the song-list tree + song batch A
//   sample chain,   ROM $78000:  $8000 the DSP sample directory (20 entries)
//                                | $8100 the BRR sample bank (28448 bytes)
//   song batches (one per scene): A ROM $718B1 (len $161D), B ROM $72ED6 (len $41FD),
//                                C ROM $1E400 (len $19C6) — each uploads to ARAM $1360 and the
//                                song table says which batch carries which song
//
// Nothing is hardcoded: a chain is found by its own structure (a terminated run of blocks whose
// destinations and lengths are sane), the driver image and the sample directory by their own
// bytes, and a song is accepted only when the ordinary decoder reads it with notes. A truncated
// or foreign image therefore yields no chains and is refused by name.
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
// The upload batch is NOT part of the row: the three batches overwrite the same ARAM window, and
// the batch that carries a song is whichever one decodes it (the gate pins that against the
// fixtures' own song-region correlation).
struct NinSpcRomSong {
    std::uint16_t playlistAram;
    const char* title;
    // The upload batch that carries the song's data, identified by the FIRST WORD of the batch's
    // list tree (a content signature — a batch is not a ROM offset). A scene loads exactly one of
    // the cartridge's interchangeable batches before it starts a song, so this is a measured
    // property of the soundtrack (from the `.spc` fixture set's scene correlation), like the title.
    std::uint16_t batchTag;
};

// The stock soundtrack's table, in the game's own order. Generated 2026-10-24 from the
// `SMW/*.spc` fixture set: every row's playlist was located by the fixtures' decode and
// validated against the ROM (docs/132 §9).
[[nodiscard]] std::size_t ninSpcSmwRomSongCount();
[[nodiscard]] const NinSpcRomSong& ninSpcSmwRomSong(std::size_t index);

// Assemble the ARAM image the driver runs for ONE song and return it as a synthetic `.spc`
// (header + ARAM + DSP registers) that `decodeNinSpcSpc` and the bank builder read unchanged.
// The song's playlist address is written into the zero-page cursor, so the reader's own song
// locator finds it — no reader changes for the ROM path. Fails with a named reason when the
// cartridge's chains are not found or no batch decodes the song.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcSmwRomSpc(
    std::span<const std::uint8_t> rom, std::uint32_t listRomBase, std::uint16_t playlistAram);

}  // namespace akseq::codec::snes
