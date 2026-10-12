// Akao Sequencer — FF5 songs loaded FROM THE ROM rather than from a `.spc` snapshot.
//
// =============================================================================
// WHY THIS FILE EXISTS: THE ROM HAS NO SONG TABLE
// =============================================================================
//
// FF5's ROM does not store a song list. That is not an assumption; it was tested four ways, each at
// BOTH byte alignments, using the 67 song offsets recovered from the `.spc` snapshots as ground
// truth:
//
//   * the offsets appear NOWHERE in the ROM as 16-bit values;
//   * no ordered table satisfies `stored[k] - offset[k] == constant` at any position (the invariant a
//     base-relative table must obey), so a base-relative table is ruled out too;
//   * no dense run of the offsets exists anywhere in the image;
//   * there is no song-title string table, and none of FF5's known English titles appear at all.
//
// Earlier rounds reached the same conclusion from other angles (65 distinct gaps refuting
// `base + index x stride`, and the longest consecutive pointer run being 1).
//
// SO THE TABLE IS OURS, AND THAT IS THE HONEST DESCRIPTION. `ff5_rom_songs_generated.h` is generated
// from the snapshots by `tools/make_ff5_rom_songs.py`, exactly as the title list already was: the
// Japanese ROM holds no titles either, so this project's soundtrack order has always come from our
// own research rather than from the cartridge. The offsets are exact for the ROM whose SHA-1 the
// loader checks, and any other revision is REFUSED rather than decoded into wrong songs.
//
// =============================================================================
// HOW A ROM SONG BECOMES DECODABLE
// =============================================================================
//
// A `.spc` is a snapshot: 64 KiB of ARAM plus the DSP's register file. A ROM song is just bytes in the
// image, so the loader SYNTHESISES the snapshot the decoder expects:
//
//   * the DRIVER IMAGE is copied from the ROM. docs/44 section 2.5 gives `ROM = 0x4044F + ARAM` for
//     ARAM `$0000-$18FF`, which is where the driver and its tables live.
//   * the SONG DATA is copied to the ARAM address the driver itself used, recorded per song in the
//     generated table. This matters because the eight track pointers inside the sequence are ABSOLUTE
//     ARAM addresses: place the data at the wrong address and every pointer is wrong, which is a
//     silent failure that produces plausible-looking nonsense rather than an error.
//
// The result is a real, well-formed `.spc` buffer fed through the SAME decoder the snapshot path uses,
// so there is one decode implementation rather than two that can drift.

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v3.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/ff5_rom_songs_generated.h"

namespace akseq::codec::snes {

// The ROM this table's offsets are exact for. `probeFf5Rom` refuses anything else, because the offsets
// are file positions and a different revision would put different songs at them.
inline constexpr const char* kFf5RomSha1 = "e937b54fff99838e2e853697e4f559359aa91fd6";

// ROM offset of the driver copy for ARAM $0000, from docs/44 section 2.5, verified here by requiring
// that the bytes at this offset match a snapshot's ARAM $0000 (see `ff5RomDriverMatches`).
inline constexpr std::uint32_t kFf5RomDriverBase = 0x4044Fu;

struct Ff5RomProbe {
  bool isFf5Rom = false;
  std::size_t songCount = 0;
  std::string reason;
};

// Is this the FF5 ROM the song table is valid for? Checks the internal title AND that the driver image
// is where the table's addressing assumes it is.
[[nodiscard]] Ff5RomProbe probeFf5Rom(std::span<const std::uint8_t> rom);

// Build the synthetic `.spc` for one table entry, or an error explaining which check failed.
[[nodiscard]] base::Result<std::vector<std::uint8_t>> buildFf5SpcFromRom(
    std::span<const std::uint8_t> rom, const Ff5RomSong& song);

// The whole way: ROM + table index -> a Sequence `akao::encode()` accepts, using the same converter as
// the snapshot path and the same options.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeFf5RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex,
    const Ff5ConvertOptions& options = {});

}  // namespace akseq::codec::snes
