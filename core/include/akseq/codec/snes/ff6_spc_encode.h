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
// image and nowhere in FF4's or FF5's), then CHECKS that the driver's command-length and pitch tables
// sit where the ladder implies under ONE OF THE THREE KNOWN V4 LAYOUTS: FF6's (base + $16F9/$158F),
// Chrono Trigger's rearranged copy (base + $13CC/$1B6D, docs/94), or BSGAME's (base + $1664/$1DF5, the
// Radical Dreamers driver; docs/137). FF6's sequence-init immediate must still read `$1C24`; CT's and
// BSGAME's are located by their own patterns (`e8 24 8d 20 9a 00 da 00`, song base $2024, measured in
// all 92 CT `.spc` rips in this tree; and `e8 24 8d 24 9a 00`, song base $2424, measured in all 24
// `RDSNES/*.spc` snapshots). An FF5 (V3) or FF4 (V1) snapshot fails the ladder search or every table
// check, and the probe reports which. Nothing here looks at the ID666 title: a renamed dump is still
// FF6, CT or BSGAME.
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
  // WHICH V4 DRIVER THIS SNAPSHOT'S ARAM HOLDS: FF6's, Chrono Trigger's modified copy, or Radical
  // Dreamers' BSGAME revision. The three are told apart by their tables' POSITIONS AND CONTENT (CT's are
  // at +$1B6D/$13CC where FF6's are at +$158F/+$16F9 and BSGAME's at +$1DF5/+$1664), never by the ID666
  // title. docs/94 and docs/137 record the measurements.
  Ff6Variant variant = Ff6Variant::FinalFantasy6;
  // THE V4 DRIVER'S BASE IN ARAM, found by the note-ladder search. The driver executes from ARAM
  // `$0200` in FF6's own snapshots (`kFf6DriverAramBase`); this field is where THIS image's copy was
  // found, so a caller can print it. A CT snapshot's ladder is at $1DB3 (base $0200) in 91 of the 92
  // rips in the tree and at $1D9B (base $01E8) in one, so the field is genuinely read rather than
  // assumed.
  std::uint16_t driverAramBase = 0;
  // The song's 36-byte V4 header and its track region. FF6's driver hard-codes `$1C00`/`$1C24`; these
  // are read from the driver's own init immediate rather than assumed, and reported. A CT snapshot's
  // sequence-init immediate reads song base $2024 (header $2000), measured in all 92 rips.
  std::uint16_t headerAram = 0;
  std::uint16_t trackRegionAram = 0;
  // WHERE THE DRIVER'S PER-SLOT TUNING TABLE IS (0 when the instrument loader could not be located).
  //
  // A V4 driver loads one two-byte tuning word per sample slot and multiplies the note's pitch by
  // `1 + word/65536`; the bank's unity key follows from that word (`snesTuningKeyForWord`, base key 69).
  // FF6's table is at ARAM `$1A00` and the project already knows its contents from the cartridge's
  // snapshot corpus (`ff6_tuning_generated.h`); CT's is at ARAM `$1F00`. Both are read from the same
  // instrument-loader shape (they differ only in destination pages), and the address is READ from the
  // loader's immediate rather than hard-coded, because one CT rip's driver image sits `$18` lower.
  std::uint16_t tuningTableAram = 0;

  // WHERE THE DRIVER'S PER-PROGRAM ENVELOPE TABLE IS (0 when the instrument loader could not be located).
  //
  // The same instrument loader that names the tuning page also names the envelope page: its third
  // `mov a,page+y` pair reads `$XX80` (FF6: ARAM `$1A80`, CT: `$1F80`) and the fourth `$XX81`, into the
  // voice's runtime ADSR cells. CT's song programs are 32+, and the page carries one S-DSP (ADSR1, ADSR2)
  // pair per program at `table + 2*program`; the unused tail holds `00/00`, `FF/FF` or a repeated `C2/1F`
  // pointer filler. The `.spc` decode fills `Ff6ConvertOptions::ctSlotEnvelopes` from this page, which is
  // what gives a CT song its cartridge envelopes (the defect this field was added for).
  std::uint16_t adsrTableAram = 0;
  // WHERE THE DRIVER'S STATIC TABLES WERE FOUND, in ARAM. The probe already proves the tables' CONTENT
  // by matching the documented copies; these fields report the ADDRESSES it matched at, so a caller can
  // read the very bytes the driver executes instead of re-deriving the position from the variant (which is
  // how a wrong layout silently reads another stretch of ARAM). 0 = not checked/not present.
  //
  //   FF6     ladder $17D1, vcmd lengths $18F9, pitch table $178F, no handler table checked
  //   CT      ladder $1DB3, vcmd lengths $15CC, pitch table $1D6D, no handler table checked
  //   BSGAME  ladder $203B, vcmd lengths $1864, pitch table $1FF5, handler table $17EC
  //
  // `commandAddressTableAram` is VGMTrans' `addrVCmdAddrTable` (the 60 u16 handler addresses). BSGAME is
  // the only layout this build identifies by it, so it stays 0 for FF6/CT.
  std::uint16_t noteLadderAram = 0;
  std::uint16_t commandLengthTableAram = 0;
  std::uint16_t pitchTableAram = 0;
  std::uint16_t commandAddressTableAram = 0;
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

// =============================================================================================
// THE DECODER-LEVEL ENTRY POINTS: ARAM IMAGE IN, `Ff6Song` OUT (NO CONVERTER)
// =============================================================================================
//
// WHAT THEY ARE FOR. `decodeFf6SpcToFf7` / `decodeFf6AramSongToFf7` below are the CONVERTER'S path: they
// produce the FF7-shaped `akao::Sequence`. But three consumers need the decoder's own model instead, and
// before these entries existed each would have had to rebuild it:
//
//   * the native `.spc` WRITER (round-trip tests: decode the emitted bytes and compare track/note/event
//     counts and ticks against the source model);
//   * the RD ROM module (assemble one song's ARAM image from the cartridge and decode it with the same
//     walk the `.spc` route uses);
//   * `tests/rd_snes.cpp` (per-song census pins with no converter involved).
//
// THE VARIANT IS THE PROBE'S, NOT THE OPTIONS'. `Ff6DecodeOptions::variant` is IGNORED here: the entry
// point probes the image, so a caller cannot hand the decoder a variant that disagrees with the bytes.
// `Ff6Song::variant` is the variant the probe established. Everything else in the options
// (`cpuJumpBranch`, `initialProgram`, `maxEventsPerTrack`) is passed through.
//
// A caller that already has a `SpcSnapshot` uses `decodeFf6SpcSong`; a caller that assembled ARAM itself
// (the ROM route) uses `decodeFf6AramSong`. Both share one walk with the converter path.
[[nodiscard]] base::Result<Ff6Song> decodeFf6AramSong(
    std::span<const std::uint8_t> aram, const Ff6DecodeOptions& options = {});
[[nodiscard]] base::Result<Ff6Song> decodeFf6SpcSong(const SpcSnapshot& snapshot,
                                                    const Ff6DecodeOptions& options = {});

// Decode the song an FF6/CT/BSGAME snapshot holds to the FF7-shaped model every output driver consumes.
// `options.cpuJumpBranch` is honoured (it is passed through to the ROM decoder); the per-song tables
// (`songOrdinal`) are NOT, because an ARAM snapshot does not say which ROM song it came from - a caller
// that knows must fill `options.songOrdinal` itself, and a caller that does not gets the converter's
// "no per-slot envelope" path, which is its documented behaviour for an unknown ordinal.
//
// THE VARIANT-SPECIFIC ENVELOPE/TUNING PAGES COME FROM THE SNAPSHOT ITSELF: CT's from `$1F80`/`$1F00`
// (unchanged), and BSGAME's from the pages its own instrument loader names (measured: tuning $2300,
// ADSR $2380 in all 24 RDSNES snapshots) into `Ff6ConvertOptions::bsGameSlotEnvelopes`.
[[nodiscard]] base::Result<akao::Sequence> decodeFf6AramSongToFf7(
    std::span<const std::uint8_t> aram, const Ff6ConvertOptions& options = {});

// The whole `.spc` in, the model out: `probeFf6SpcAram` then `decodeFf6AramSongToFf7`.
[[nodiscard]] base::Result<akao::Sequence> decodeFf6SpcToFf7(
    const SpcSnapshot& snapshot, const Ff6ConvertOptions& options = {});

// THE SONG REGION'S CAPACITY, in bytes: how much room the snapshot has for a rewritten track region
// before it would run into data that is not the song's. The song's region begins at `trackRegionAram`.
// TWO RULES, because the two corpora's snapshots are different kinds of capture:
//   * FF6/CT (`.spc` rips): the bytes between the region's ORIGINAL end and the next non-`$FF` byte are
//     free (they are the ROM's two-byte inter-song gap followed by `$FF` fill - measured: most snapshots
//     begin their uploaded samples two bytes after E, a few have a longer fill run).
//   * BSGAME (RD `.spc` rips): the `$FF` fill rule is WRONG there (it under-reports and can even stop on a
//     pointer ladder). The RD rule is the driver's own sample directory: the S-DSP DIR page (DSP register
//     `$5D`) lists every sample's start, so the first used start after the region is the first byte the
//     driver will not read for the song. MEASURED on all 24 `RDSNES` snapshots: DIR page ARAM $2200,
//     first used start $3F00, capacity $3F00-$2424 = **6876** bytes.
// 0 when the region is not available.
[[nodiscard]] std::uint16_t ff6SpcSongRegionCapacity(const SpcSnapshot& snapshot,
                                                     const Ff6AramProbe& probe) noexcept;

}  // namespace akseq::codec::snes
