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

// THE FF6 IMAGE'S INTERNAL TITLE, kept as a fact about that cartridge and NOT as the probe's test.
// `probeFf6Rom` identifies the image by the DRIVER (its note ladder, and the V4 song headers the format
// puts in the cartridge), so a renamed, translated or differently-dumped image of the same music system is
// accepted -- and so is another V4 cartridge whose driver sits at a different address.
inline constexpr const char* kFf6RomTitle = "FINAL FANTASY 6";

// WHAT THE PROBE FOUND, reported as facts rather than as a bool, because "not a V4 image at all" and "a V4
// image whose driver moved" are different problems with different answers.
struct Ff6RomProbe {
  bool isFf6Rom = false;
  // WHICH V4 DRIVER THIS IMAGE CARRIES. FF6 by default; `ChronoTrigger` when the ladder's position and
  // the driver-relative table checks match CT's REARRANGED driver layout (docs/94). This is a fact about
  // the bytes, established here once, and the decode and the converter both take it from the song.
  Ff6Variant variant = Ff6Variant::FinalFantasy6;
  // TRUE WHEN THIS IS THE VERY IMAGE THE GENERATED TABLE DESCRIBES: all 77 of its headers are where the
  // table says, with the table's own window and addresses. Only then are the table's TITLES meaningful.
  bool tableMatches = false;
  // WHERE THIS IMAGE'S COPY OF THE DRIVER WINDOW SITS, or `kFf6DriverBaseUnknown` when the driver's own
  // note ladder was not found. The decode reads the driver's three static tables from here, which is the
  // one number that makes the same decode work for a cartridge that is not FF6.
  std::uint32_t driverRomBase = kFf6DriverBaseUnknown;
  std::size_t songCount = 0;
  // The internal title is read out so a caller can say WHAT it found rather than only that it failed.
  std::string title;
  std::string reason;
};

// Can this build read the music in this image? IDENTITY IS THE DRIVER, NOT THE GAME'S NAME: the image must
// contain the driver's own note ladder (the fingerprint `findFf6DriverRomBase` searches for) AND at least
// one song header in the V4 format. Neither test mentions the cartridge's title.
[[nodiscard]] Ff6RomProbe probeFf6Rom(std::span<const std::uint8_t> rom);

// WHERE THIS IMAGE'S DRIVER WINDOW IS, found by searching for the driver's own note ladder rather than by
// assuming FF6's address. `kFf6DriverBaseUnknown` means the ladder is not in the image at all.
[[nodiscard]] std::uint32_t findFf6DriverRomBase(std::span<const std::uint8_t> rom);

// THE V4 SONG HEADERS THIS IMAGE HOLDS, found by the format's own predicate (the one
// `tools/make_ff6_rom_songs.py` used to build the FF6 table, restated in
// `ff6_rom_songs_generated.h`) rather than by a table. Ascending by ROM offset, so an index is stable
// across calls. Each entry's `title` is EMPTY: the cartridge names none of them, and inventing a name here
// would be putting words in the game's mouth.
[[nodiscard]] std::vector<Ff6RomSong> discoverFf6Songs(std::span<const std::uint8_t> rom);

// THE SONGS THIS IMAGE OFFERS, in the order the song list shows them: the generated table when the image
// IS FF6, whose titles and verified flags are real, and the discovered headers otherwise. `isGeneratedTable`
// receives which of the two answered.
[[nodiscard]] std::vector<Ff6RomSong> ff6SongsForImage(std::span<const std::uint8_t> rom,
                                                       bool* isGeneratedTable = nullptr);

// The song at `index` in that order. False when the index is outside the list, so a caller cannot walk off
// the end of a foreign image's song set.
[[nodiscard]] bool ff6RomSongAt(std::span<const std::uint8_t> rom, int index, Ff6RomSong* out);

// The whole way: ROM + list index -> a Sequence `akao::encode()` accepts, through the same converter and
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
