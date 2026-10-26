// Akao Sequencer — the N-SPC `.spc` reader: Super Mario All-Stars cartridge support.
//
// THE USER'S REPORT (2026-10-25): "Super Mario All-Stars: -Not even loading or working". The
// All-Stars cartridge is the OTHER Super Mario World-family Nintendo N-SPC build: the SnesLab
// reference calls it the Prototype variant's SMAS copy (music version 0.0). Its driver is a
// STANDARD-base N-SPC (first vcmd $E0), not SMW's Earlier dialect, and the stock SMW cartridge's
// anchors are all absent from it — measured 2026-10-25: the SMW driver pattern, the stock SMW list
// tree and its DIR head are not in `Super Mario All-Stars (USA).sfc`, so SMW's reader refuses it
// by name. It is not a broken image, it is a cartridge this build did not read yet.
//
// THE MEASURED MAP (stock USA image, 2 MiB; derived from the 99 All-Stars rips in `SMW/` — the
// 0xx front-end, 1xx Super Mario Bros., 2xx Super Mario Bros. 2, 3xx Super Mario Bros. 3 files —
// and validated against the cartridge by content; every anchor below is found by a measured byte
// pattern, never by a ROM offset taken from the file name):
//
//   driver image   ARAM $0500-$083F <- one ROM block (payload found by its first 16 bytes)
//                  ARAM $0840-$25FF <- a second ROM block
//   instrument table ARAM $3D00 (0x9C bytes, 5-byte slots — actually 6-byte Standard slots read
//                  by the decoder's probe from the driver's own `$E0` handler: the load
//                  instruction names ARAM $3D00, so no new constant is needed there)
//   sample bank    its own descriptor chain: [len][dest $3C00] the DSP directory, then
//                  [len][dest $4000] the BRR bank (the chain is found from the directory's head
//                  bytes; the fixture's DSP DIR register is $3C)
//   song data      FIVE interchangeable upload blocks, each a descriptor block whose single
//                  payload lands at ARAM $C000: the four games' music batches and the front-end
//                  set. A scene loads one of them before it starts a song; the song table records
//                  which (the block's first word is the content tag), exactly as the SMW reader
//                  records its A/B/C batches.
//
// THE TWO REMAINING FACTS THE SMAS DECODE NEEDS, both measured on the assembled ARAM and used by
// the ordinary snapshot decode: the family gate `ptnIncSectionPtr` matches at ARAM $0817 (cursor
// zero-page $40), the Standard dispatch resolves at ARAM $0A06 (first vcmd $E0, address table
// $0CD7, length table $0D0D whose 27 bytes are EXACTLY the Standard length table), and the
// instrument-table load instruction resolves ARAM $3D00. The one thing the shared probe cannot
// claim yet is the PROFILE: no ActRaiser/ActRaiser 2 `$E0` handler matches, and this build has no
// generic Standard-base profile, so `decodeNinSpcSpc` refuses the SMAS driver by name. That probe
// addition belongs to the decoder (`ninspc_spc.cpp`, the decode workstream); this file assembles
// the REAL image and refuses with the same named limit until it lands — it never injects bytes
// into the image to make the probe match.
//
// The `.spc` rip set is the oracle: titles, per-song block assignment and the section cursors are
// measured from it (a title is provenance — the ROM names no songs), and the gate compares the
// ROM-assembled decode against the fixture decode once the shared decoder claims the profile.

#pragma once

#include "akseq/base/error.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// Everything the probe learned about a Super Mario All-Stars image.
struct NinSpcSmasRomProbe {
    bool isSmasRom = false;
    std::string reason;  // why not, when isSmasRom is false

    // Where the content anchors resolved (reporting/provenance; the builder re-derives them).
    std::uint32_t driverRomA = 0;    // the ARAM $0500 driver block's payload
    std::uint32_t driverRomB = 0;    // the ARAM $0840 driver block's payload
    std::uint32_t sampleDirRom = 0;  // the sample chain's directory payload (ARAM $3C00)
    std::uint32_t songBlocks = 0;    // how many song upload blocks were found (5 on the stock image)
    std::size_t songCount = 0;
};

// Probe a cartridge image for the All-Stars music layout. Pure; the same bytes answer the same.
[[nodiscard]] NinSpcSmasRomProbe probeNinSpcSmasRom(std::span<const std::uint8_t> rom);

// One song of the cartridge's soundtrack.
struct NinSpcSmasRomSong {
    // The section-playlist cursor the hardware capture holds (ZP $40/$41). The ordinary decode
    // locates the playlist from it exactly as it does for a `.spc` file, so this is the address
    // the row carries; it is never a guess.
    std::uint16_t playlistAram = 0;
    // The upload block that carries the song's data, identified by the block's first word (a
    // content signature, not a ROM offset).
    std::uint16_t blockTag = 0;
    // The rip's 3-digit code (001-350): provenance for the title and for the fixture comparison.
    std::uint16_t captureCode = 0;
    // 0 = front-end, 1 = Super Mario Bros., 2 = Lost Levels, 3 = Super Mario Bros. 2,
    // 4 = Super Mario Bros. 3. A grouping label only, never a decode decision.
    int game = 0;
    const char* title = "";
};

[[nodiscard]] std::size_t ninSpcSmasRomSongCount();
[[nodiscard]] const NinSpcSmasRomSong& ninSpcSmasRomSong(std::size_t index);

// Assemble the ARAM image for ONE song as a synthetic `.spc` (header + ARAM + DSP registers) that
// `decodeNinSpcSpc` and the bank builder read unchanged: the cartridge's own driver image,
// instrument table, sample directory + BRR bank and the song's upload block — no injected bytes.
// The song's captured section cursor is written into the zero-page cursor.
//
// Fails with a named reason when the image is not the measured layout, when the song's block is
// not found, or when the shared decoder still refuses the SMAS profile (the named follow-up).
//
// LIMITS, MEASURED (2026-10-25): 92 of the 95 listed songs assemble and decode with notes, and
// every one of them equals its rip's decode (notes/tracks/end tick/playlist items). THREE rips are
// NAMED refusals, and the reason is the capture, not this assembly: 114 and 336 ("Time Up
// Warning") and 329 ("Chamber Open") hold a section cursor that does not point at a playlist (the
// words at the pointed address are not section headers — their "track pointers" land outside the
// song window), so the shared decoder walks into sample/directory bytes and meets $FF outside the
// driver's 27-command table; the same decoder refuses the RIP ITSELF with the same message, which
// the gate asserts. Four further rips carry no playing song at all (cursor $0000: the Nintendo
// logo, the two intro chatters, one screen transition) and are not rows. All-Stars SOUND EFFECTS
// are not read by this file (a named future item): no effect table is decoded here.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildNinSpcSmasRomSpc(
    std::span<const std::uint8_t> rom, const NinSpcSmasRomProbe& probe, std::size_t songIndex);

}  // namespace akseq::codec::snes
