// Akao Sequencer — FF5 songs loaded FROM THE ROM rather than from a `.spc` snapshot.
//
// =============================================================================
// WHY THE ROM PATH IS BUILT FROM ARAM STATE
// =============================================================================
//
// The SPC700 driver executes INSIDE ARAM and cannot read the cartridge. Every byte a song needs is
// already in ARAM before it plays, put there by the SNES main CPU. So "what plays a song" IS an ARAM
// state — and the 67 `.spc` snapshots are exactly that, each captured while its song was loaded.
//
// Reading song bytes straight out of the ROM therefore cannot work on its own, and measurement proved
// it rather than assuming it: an image assembled from ROM offsets plus inferred lengths decoded 19 of
// 67 songs correctly, the rest running away at note counts in the hundreds of thousands, because the
// cartridge does not record the runtime state. The eight track pointers at `dp $0C` are written by the
// GAME, and songs load OVER each other in ARAM, so a single global mapping does not exist.
//
// =============================================================================
// THE ROM HAS NO SONG TABLE
// =============================================================================
//
// Tested at BOTH byte alignments, and each test is a real check rather than a guess:
//
//   * the 67 known song offsets do not appear as 16-bit values anywhere in the image;
//   * no ordered table satisfies `stored[k] - offset[k] == constant` — the invariant a base-relative
//     table must obey — at any position;
//   * no dense run of those offsets exists;
//   * no SNES CPU-address form matches either (bank:address, LoROM, HiROM, flat 24-bit);
//   * there is no song-title string table, and none of FF5's English titles appear at all.
//
// So the table is OURS, generated from the snapshots by `tools/make_ff5_table.py`, and its standing is
// the same as the title list's: the Japanese ROM stores no titles either, so both come from research.
// Each song is verified to reproduce its snapshot's note counts exactly.
//
// =============================================================================
// HOW A ROM SONG BECOMES DECODABLE
// =============================================================================
//
// `buildFf5SpcFromRom` synthesises a real, well-formed `.spc` buffer — signature and all — and feeds it
// through the SAME loader and decoder the snapshot path uses, so there is one decode implementation
// rather than two that can drift apart:
//
//   * the DRIVER IMAGE comes from the shared table (identical for every song: it is code and tables);
//   * the SONG's data goes to the ARAM address it occupied, which matters because the eight track
//     pointers inside it are absolute ARAM addresses;
//   * the TRACK POINTERS are written to `dp $0C + 2t`, which the ROM does not contain at all;
//   * the SAMPLE DIRECTORY goes to `$1B00`, per song, because slots 32-41 are reloaded per song;
//   * the ROM itself is validated first, by title and driver presence, and the table's own provenance
//     is recorded in the generated header.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/ff5_rom_songs_generated.h"
#include "akseq/codec/snes/ff5_rom_verified_generated.h"

namespace akseq::codec::snes {

// The ROM this table is valid for, named for the record. It is NOT the probe's test: `probeFf5Rom`
// identifies the image by the DRIVER IMAGE's own bytes at `kFf5RomDriverBase` (ARAM $0200-$18FF, compared
// against the generated `kFf5DriverImage`), so a renamed, translated or differently-dumped image of the
// same music system is accepted, and a different game is refused by that driver comparison rather than by
// its cartridge name.
inline constexpr const char* kFf5RomSha1 = "e937b54fff99838e2e853697e4f559359aa91fd6";

// ROM offset of the driver copy for ARAM $0000, from docs/44 section 2.5, confirmed here by content:
// a 64-byte window from each of twelve ARAM addresses maps to this base plus that address with the
// SAME implied base every time.
inline constexpr std::uint32_t kFf5RomDriverBase = 0x4044Fu;

// ARAM address of the eight track pointers, one u16 each: the song header. `kFf5TrackPointerDp`
// already exists in akhao_snes_v3.h as the zero-page offset, so this alias keeps the loader's reads
// self-describing without redefining it.

// ARAM address of the 42-entry sample directory (docs/44 section 4).
inline constexpr std::uint16_t kFf5SampleDirectory = 0x1B00;

struct Ff5RomProbe {
  bool isFf5Rom = false;
  std::size_t songCount = 0;
  std::string reason;
};

// Is this an image the generated song table describes? Checks the DRIVER IMAGE, byte for byte, at the
// offset the addressing assumes -- never the cartridge's internal title, which is a game name rather than
// a fact about the music system (see the probe's own comment).
[[nodiscard]] Ff5RomProbe probeFf5Rom(std::span<const std::uint8_t> rom);

// Synthesise the `.spc` image for one table entry, or an error naming the check that failed.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildFf5SpcFromRom(
    std::span<const std::uint8_t> rom, const Ff5RomSong& song);

// The whole way: ROM + table index -> a Sequence `akao::encode()` accepts, through the same converter
// and options as the snapshot path.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeFf5RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex,
    const Ff5ConvertOptions& options = {});

}  // namespace akseq::codec::snes
