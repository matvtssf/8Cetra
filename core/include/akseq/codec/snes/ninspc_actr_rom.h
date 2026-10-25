// Akao Sequencer — the N-SPC `.spc` reader: ActRaiser / ActRaiser 2 cartridge music support.
//
// THE USER'S REQUEST (2026-10-25): "make the N-SPC drivers be able to load music and sound effects
// from the roms". The Super Mario World half already shipped (`ninspc_rom.h`, docs/132 §9.1); this
// file is the Quintet half — ActRaiser (USA) and ActRaiser 2 (USA) — and it works the same way for
// the same measured reason: THE GAME'S UPLOADS ARE VERBATIM COPIES. A song is a block of bytes the
// SNES CPU copies from the cartridge into ARAM unchanged, so the song can be decoded FROM THE ROM by
// assembling the ARAM image the driver would run and handing it to the ordinary `.spc` reader
// (`decodeNinSpcSpc`).
//
// THE MEASURED MAP (2026-10-25, `scratch/nspc_rom/actr_music/gen_table.py`; every byte of the table
// in the .cpp was replayed against the fixtures before it shipped):
//
//   BOTH GAMES USE ONE UPLOAD PROTOCOL: a descriptor list of
//       u16 length, u16 ARAM destination, length bytes of payload ... until a zero-length entry.
//   ActRaiser 1's sound-id -> list pointer table is a run of 3-byte long pointers at stock file
//   0x147E5 (indexed 3*(id-1)); the per-sound lists are five entries each. ActRaiser 2's table was
//   not located, but its per-song lists were found from the music block and are seven entries each.
//   THIS FILE'S TABLE IS THOSE LISTS, byte for byte (plus the per-song sample banks, which the lists
//   do not carry -- see below), rebased by the driver anchor.
//
//   ActRaiser 1 (USA), LoROM 1 MiB (`ActRaiser1and2/1/ActRaiser (USA).sfc`)
//     ARAM $0400-$0EFF+  driver code              ROM $011AD1 + (delta $0116D1, verbatim; boot list
//                        uploads 0xB4D bytes)
//     ARAM $1200+        the per-song music block: playlist at $1202 (block start + 2), then the
//                        song's sections and streams. "01 Opening" is ROM 0x0D1506, length 0x639
//                        (NOT page-aligned -- it ends at $1838).
//     ARAM $2400-$2AFF   the resident SOUND-EFFECT bank   ROM $032C6C (delta $03086C)
//     ARAM $2C00-$2C2F   the DSP DIR page's shared head   (DSP $5D = $2C)
//     ARAM $2C30-$2Cxx   the per-song DIR entries the game patches in (its own sample bank's
//                        directory rows; from the song's own block region, not the shared head)
//     ARAM $2E00-$2E47   the instrument table's shared head; $2E48+ the per-song slots
//     ARAM $2F00-$2F17   the driver's note/pan tables (the per-song descriptor rewrites them)
//     ARAM $2F00-$78FF   the resident sample bank (per-sample ROM sources, not one block)
//     ARAM $795F-$D6B6   the per-song sample bank (the DIR entries above point into it; the region
//                        is per song, this is the measured span over the 19). The list's $11FD write
//                        is that bank's END address -- measured: it equals the highest byte the
//                        song's own samples occupy (e.g. "01 Opening" $C480, "12 All over the
//                        World" $D6B6), which is what makes the per-song sample region provable.
//     ARAM $11FF         the fixed BGM program base byte (boot list, docs/132 §2.4)
//
//   ActRaiser 2 (USA), LoROM 1.5 MiB (`ActRaiser1and2/2/ActRaiser 2 (USA).sfc`)
//     ARAM $0400-$0EFF+  driver code                    ROM $000D17B (delta $00CD7B, verbatim)
//     ARAM $1000-$102F   the DSP DIR page's shared head (DSP $5D = $10); $1030+ per song
//     ARAM $1200-$1247   the instrument table's shared head; $1248+ per song
//     ARAM $1300-$1317   the note/pan tables (per-song descriptor)
//     ARAM $1300-$63F0   the resident sample bank (its own blocks; odd sample addresses legal)
//     ARAM $63F1-$6B8C   the per-song music block: playlist at $63F3 (block start + 2) -- every
//                        song's music starts at $63F1, odd addresses legal, and its length runs
//                        from "03 Descent"'s 0x173 to "01 Title"'s 0x79C (docs/132 §2.1)
//     ARAM $6770-$EBBB   the per-song sample bank (the DIR entries the song patches in point here)
//     ARAM $0FE0/$0FFC/$0FFE  the per-song program lookup table (the decoder's QuintetActR2
//                        resolver reads it) and the sample bank's start/end words
//
// THE MODEL IS NOT "PAGE-SIZED BLOCKS": a block boundary can fall anywhere, and one ARAM page can
// hold the tail of one upload and the head of another (A1's song 1 ends at $1838; A2's music block
// starts at $63F1). The table therefore carries byte-precise (source, destination, length) rows.
// The per-song uploads are SEVERAL blocks (descriptor patches + music + sample bank); a song row's
// `romOffset`/`length` name its PRIMARY block -- the one that lands the playlist.
//
// WHAT THIS FILE MUST NOT DO. It must never hardcode a song's ROM offset from one dump: the stock
// table is REBASED by the driver anchor the probe finds in the image in hand, and every block is
// validated against that image (SMW's route learned the rest the hard way -- a base a few bytes off
// "validated" and then decoded garbage; docs/132 §9.1). An image whose layout is not one this reader
// can prove is refused BY NAME, never decoded by a near miss.
//
// SONG TITLES come from the `.spc` fixture set's file names (`ActRaiser1and2/1/*.spc`,
// `ActRaiser1and2/2/*.spc`) exactly as FF5's generated table does — the cartridge names no songs.
// A title here is PROVENANCE, not a guess from the ROM.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/ninspc_spc.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// Everything the probe learned about an ActRaiser cartridge image.
struct NinSpcActrRomProbe {
    bool isActRaiserRom = false;
    // Which game, and therefore which music layout: QuintetActR (ActRaiser 1) or QuintetActR2.
    NinSpcProfile profile = NinSpcProfile::Unknown;
    std::string reason;  // why not, when isActRaiserRom is false

    // The stock-image-to-image-in-hand rebase: a table source plus this delta is this image's
    // source. Derived from the driver's act-handler pattern, the route's ONE image anchor.
    std::int32_t romDelta = 0;

    // The stock anchors, as ROM file offsets derived from this image at probe time.
    std::uint32_t driverRom = 0;   // the driver's upload source (ARAM $0400)
    std::uint32_t sfxRom = 0;      // the resident sound-effect bank (ActRaiser 1 only; 0 = none found)
    std::uint32_t dirRom = 0;      // the DSP DIR page's shared-head upload source
    std::uint32_t instrRom = 0;    // the instrument table's shared-head upload source
    std::uint32_t samplesRom = 0;  // the first resident sample's upload source (0 = not found)

    // The game's own sound-id -> upload-descriptor-list pointer table, rebased onto this image.
    // ActRaiser 1's was located (stock file 0x147E5, 3-byte long pointers); ActRaiser 2's was not,
    // and 0 names that honestly. The reader itself ships the decoded lists as the generated table,
    // so a zero here is NOT a refusal -- the field is what a dump-independent re-derivation reads.
    std::uint32_t musicTableRom = 0;
    std::size_t songCount = 0;
};

// Probe a cartridge image for the ActRaiser music layout. Pure: the same bytes always answer the same.
[[nodiscard]] NinSpcActrRomProbe probeNinSpcActrRom(std::span<const std::uint8_t> rom);

// One song of the stock soundtrack (ActRaiser 1: 19 songs, ActRaiser 2: 15), in the game's own
// fixture order. A song's image is SEVERAL upload blocks (its music streams, the DIR / instrument
// patches the game applies for it, and its own BRR sample bank); `romOffset`/`length` name the
// PRIMARY block -- the one that lands the playlist -- because a row of the shell's song list carries
// one address. `buildNinSpcActrRomSpc` assembles all of them.
struct NinSpcActrRomSong {
    std::uint32_t romOffset = 0;     // the primary block's source offset (STOCK image)
    std::size_t length = 0;          // the primary block's byte length as uploaded
    std::uint16_t playlistAram = 0;  // the song's playlist address once loaded
    const char* title = "";
};

[[nodiscard]] std::size_t ninSpcActrRomSongCount(NinSpcProfile profile);
[[nodiscard]] const NinSpcActrRomSong& ninSpcActrRomSong(NinSpcProfile profile, std::size_t index);

// Assemble the ARAM image the driver runs for ONE song (the shared blocks, then the song's own
// blocks -- its music, its DIR/instrument patches and its sample bank) and return it as a synthetic
// `.spc` (header + ARAM + DSP registers) that `decodeNinSpcSpc` and the bank builder read unchanged.
// Fails with a named reason when the song cannot be assembled or does not decode to notes.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcActrRomSpc(
    std::span<const std::uint8_t> rom, const NinSpcActrRomProbe& probe, std::size_t songIndex);

}  // namespace akseq::codec::snes
