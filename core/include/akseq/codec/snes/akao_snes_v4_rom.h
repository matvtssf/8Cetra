// Akao Sequencer - FF6 songs loaded FROM THE ROM, with no snapshot in the path.
//
// =============================================================================================
// WHY THIS IS SHORTER THAN FF5'S ROM LOADER, AND WHY THAT IS THE POINT
// =============================================================================================
//
// `akao_snes_v3_rom.h` is a long file whose header explains why a `.spc` must be SYNTHESISED: FF5's song
// bytes cannot be reached from the cartridge, because the eight track pointers live at `dp $0C` and are
// written by the GAME, songs load over each other in ARAM, and a single global mapping does not exist.
// Measured there: an image assembled from ROM offsets plus inferred lengths decoded 19 of 67 songs.
//
// FF6 has none of those problems, and this file is the evidence rather than the assertion:
//
//   * THE SONG HEADER IS IN THE ROM. A V4 header is 36 bytes at `W + D - 0x24` holding the ROM base, the
//     end address and eight track pointers, all window-relative, and one of the round's four traps is
//     that a pointer equal to the end address is NULL rather than invalid;
//   * THE DRIVER'S STATIC TABLES ARE IN THE ROM at fixed, proven offsets (docs/49 section 2.1), so the
//     note ladder, the operand widths and the pitch table are read from the cartridge rather than
//     carried as a transcription;
//   * SO THE ARAM IMAGE IS AN ASSEMBLY, NOT A RECONSTRUCTION: driver image to `$0200`, song to `$1C24`,
//     and the delta between the two views is one number.
//
// There is therefore no snapshot loader, no per-song low-region patch, no zero-page capture and no
// sample-directory injection in this path. What FF6's ARAM holds that the ROM does not is runtime state
// the decode does not need, because the sequence's own pointers address everything it reads.
//
// =============================================================================================
// THE `.spc` FILES ARE AN ORACLE AND NEVER AN INPUT
// =============================================================================================
//
// `FF6SNES/*.spc` exist in this tree as the independent witness the research census was confirmed
// against, and the user's constraint on them is explicit: the import reads the ROM, because the whole
// sample library must be supported for the output library that is coming, and "SPC support comes later".
// NOTHING in this file opens a snapshot, and `probeFf6Rom` deliberately does not either -- it identifies
// the cartridge by its internal title and by the driver image being where the addressing assumes.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"

namespace akseq::codec::snes {

// The ROM this table is valid for. `probeFf6Rom` checks the internal title AND the driver image, so a
// different revision is REFUSED rather than decoded into the wrong songs.
inline constexpr const char* kFf6RomTitle = "FINAL FANTASY 6";

// WHAT THE PROBE FOUND, reported as facts rather than as a bool, because "not an FF6 ROM" and "an FF6 ROM
// whose driver has moved" are different problems with different answers.
struct Ff6RomProbe {
  bool isFf6Rom = false;
  std::size_t songCount = 0;
  // The internal title is read out so a caller can say WHAT it found rather than only that it failed.
  std::string title;
  std::string reason;
};

// Is this the FF6 ROM the table is valid for? Checks the internal title at 0xFFC0 and that the driver
// image is present where the addressing assumes -- a stretch of zeroes at 0x050710 means this is not the
// image the table was built against, and every ARAM address in it would then be wrong.
[[nodiscard]] Ff6RomProbe probeFf6Rom(std::span<const std::uint8_t> rom);

// The whole way: ROM + table index -> a Sequence `akao::encode()` accepts, through the same converter and
// options as the direct path.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeFf6RomSongToFf7(
    std::span<const std::uint8_t> rom, std::size_t songIndex, const Ff6ConvertOptions& options = {});

// WHICH SONGS PROVABLY DECODE TO A TERMINATOR ON EVERY TRACK. The analogue of FF5's
// `ff5RomSongIsVerified`, and it exists for the same reason: docs/49 section 11 records four songs whose
// tracks all end at an `$FC CpuControlledJump`, which the sequence alone cannot resolve. Those songs are
// still OFFERED -- a song that opens with a stated caveat is more useful than one that is withheld -- and
// this is what lets the caller say which is which without decoding first.
[[nodiscard]] bool ff6RomSongIsComplete(std::size_t songIndex) noexcept;

}  // namespace akseq::codec::snes
