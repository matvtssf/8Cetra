// Akao Sequencer - the FF6 (AKAO SNES V4) .spc probe/reader, and the shared declaration of its output
// encoder.
//
// =============================================================================================
// WHY A SNAPSHOT READER EXISTS AT ALL, AND WHY IT LIVES BESIDE THE ENCODER
// =============================================================================================
//
// The FF6 import path reads the CARTRIDGE (`akao_snes_v4_rom.h`; docs/49 section 11 records why: the
// sample library must be game-wide and "SPC support comes later"). The OUTPUT path is the other way
// round - `snes_spc.h`'s rule is that an exported `.spc` is the user's own unedited snapshot with the
// song's bytes replaced - so the exporter needs to READ the snapshot it is about to patch, and a
// round-trip test needs to read the exported bytes back.
//
// There is no reader for a `.spc` in the tree, and `decodeFf6RomSong` is ROM-shaped: its track
// pointers are resolved against a 32-bit ROM window and the song lives at `window + D`. In a snapshot
// the same song lives at ARAM `$1C24`, and its header at ARAM `$1C00` (the driver's own sequence-init
// routine at ARAM `$0AC3` hard-codes `#$24`/`#$1c` as the ARAM base - docs/49 sections 3 and 14.5ad).
//
// THIS FILE ADDS THE ARAM VIEW WITHOUT FORKING THE WALK. The snapshot's song bytes ARE the ROM's song
// bytes (docs/49 section 3: `track data at ROM W+D equals ARAM $1C24`, measured for 216 uh and
// re-measured here for 316 The Prelude), and the format's own pointer arithmetic is
// `region + ((pointer - D) mod 0x10000)` in BOTH views. So `decodeFf6AramSongToFf7` assembles a
// synthetic image whose layout satisfies the existing decoder's contract - the 36-byte header followed
// by `span` bytes of track region, at an offset chosen so `header + 0x24 - D` is non-negative - and
// hands it to `decodeFf6RomSong` and `convertFf6SongToFf7`. One walk, one converter, two containers;
// a second copy of the walk would be a second thing to keep in step (which is exactly the class of
// defect docs/44 section 5A is about).
//
// THE ROM-SIDE ADDRESSES IN THE RESULT ARE THEREFORE SYNTHETIC, AND THAT IS SAID RATHER THAN HIDDEN.
// `Ff6Song::romHeader`/`title` are empty/meaningless for an ARAM decode, and the decoded `Ff6Track`
// addresses are offsets inside the synthetic image. Nothing in the converter reads them: it works in
// ticks and per-note flags (checked, not assumed - `akao_snes_v4_convert.cpp` contains no use of
// `Ff6Track::loopRomAddress`, `headerAltRomAddress` or `Ff6Song::romHeader`). The returned
// `akao::Sequence` carries no addresses at all.
//
// =============================================================================================
// IDENTITY IS THE DRIVER, AND IT IS PROBED FROM CONTENT
// =============================================================================================
//
// `probeFf6SpcAram` finds the V4 driver's own note ladder (`findFf6DriverRomBase`'s fingerprint,
// searched over ARAM - the same 14 bytes docs/49 section 2.1 proves occur exactly once in the FF6
// image and nowhere in FF4's or FF5's), then CHECKS that the driver's own command-length table and
// pitch table sit at the three addresses the ladder implies, and that the sequence-init routine's
// ARAM-base immediate still reads `$1C24`. An FF5 (V3) or FF4 (V1) snapshot fails the ladder search or
// one of the table checks, and the probe reports which. Nothing here looks at the ID666 title: a
// renamed dump is still FF6.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/snes_spc.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::snes {

// --- the ARAM view of an FF6 snapshot -----------------------------------------------------------

// The 64 KiB of ARAM as the SPC700 sees it. `SpcSnapshot::aram()` already returns this; this type
// exists so a caller cannot pass the whole `.spc` file (header + ARAM + DSP) by mistake - the probe is
// defined over the SPC700's address space and nothing else.
[[nodiscard]] inline std::span<const std::uint8_t> ff6AramOf(const SpcSnapshot& snapshot) noexcept {
  return snapshot.aram();
}

// WHAT THE PROBE FOUND, reported as facts rather than a bool: "the ladder is absent" and "the ladder is
// there but the driver's tables are not where the ladder says" are different answers, and a caller
// that only has a bool cannot tell a foreign snapshot from an FF6 one whose driver moved.
struct Ff6AramProbe {
  bool isFf6 = false;
  // THE V4 DRIVER'S BASE IN ARAM, found by the note-ladder search. The driver executes from ARAM
  // `$0200` in FF6's own snapshots (`kFf6DriverAramBase`); this field is where THIS image's copy was
  // found, so a caller can print it.
  std::uint16_t driverAramBase = 0;
  // The song's 36-byte V4 header and its track region. FF6's driver hard-codes `$1C00`/`$1C24`; these
  // are read from the driver's own init immediate rather than assumed, and reported.
  std::uint16_t headerAram = 0;
  std::uint16_t trackRegionAram = 0;
  // The header's own fields: D (the track region address), E (the end address), and the eight pointers.
  std::uint16_t trackRegionAddr = 0;
  std::uint16_t endAddr = 0;
  std::uint16_t span = 0;
  std::array<std::uint16_t, kFf6TrackCount> trackPointers{};
  // The header's SECOND pointer set (`header+20`), carried for completeness only: docs/49 section
  // 14.5as measured it and REFUTED "it is the per-track loop point", so nothing may read a meaning into
  // it. The writer mirrors the first set here; the reader reports it.
  std::array<std::uint16_t, kFf6TrackCount> altPointers{};
  int tracksPresent = 0;
  std::string reason;
};

// Find the V4 driver and the loaded song's header in a snapshot's ARAM. Never throws; a foreign
// snapshot comes back with `isFf6 == false` and a reason naming which test failed.
[[nodiscard]] Ff6AramProbe probeFf6SpcAram(std::span<const std::uint8_t> aram);

// Decode the song an FF6 snapshot holds to the FF7-shaped model every output driver consumes.
// `options.cpuJumpBranch` is honoured (it is passed through to the ROM decoder); the per-song tables
// (`songOrdinal`) are NOT, because an ARAM snapshot does not say which ROM song it came from - a caller
// that knows must fill `options.songOrdinal` itself, and a caller that does not gets the converter's
// "no per-slot envelope" path, which is its documented behaviour for an unknown ordinal.
[[nodiscard]] base::Result<akao::Sequence> decodeFf6AramSongToFf7(
    std::span<const std::uint8_t> aram, const Ff6ConvertOptions& options = {});

// The whole `.spc` in, the model out: `probeFf6SpcAram` then `decodeFf6AramSongToFf7`.
[[nodiscard]] base::Result<akao::Sequence> decodeFf6SpcToFf7(
    const SpcSnapshot& snapshot, const Ff6ConvertOptions& options = {});

// THE SONG REGION'S CAPACITY, in bytes: how much room the snapshot has for a rewritten track region
// before it would run into data that is not the song's. The song's region begins at `trackRegionAram`;
// the bytes between its ORIGINAL end and the next non-`$FF` byte are free (they are the ROM's
// two-byte inter-song gap followed by `$FF` fill - measured: most snapshots begin their uploaded
// samples two bytes after E, a few have a longer fill run). 0 when the region is not available.
[[nodiscard]] std::uint16_t ff6SpcSongRegionCapacity(const SpcSnapshot& snapshot,
                                                     const Ff6AramProbe& probe) noexcept;

}  // namespace akseq::codec::snes
