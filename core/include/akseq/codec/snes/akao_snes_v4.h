// Akao Sequencer - SNES AKAO Version 4 (Final Fantasy VI) decoder.
//
// This module decodes an FF6 song INTO FF6's OWN note/event model, read FROM THE CARTRIDGE. It is the V4
// twin of `akao_snes_v3.h` (FF5) and `akao_snes_v1.h` (FF4), and it mirrors their shape deliberately: the
// same "nothing is dropped silently" contract, the same named uncertainties, and diagnostics for
// everything that could not be established.
//
// =============================================================================================
// IT READS THE ROM AND IT DOES NOT SYNTHESISE A `.spc`
// =============================================================================================
//
// FF5's ROM path had to SYNTHESISE a snapshot, because FF5's song bytes are not reachable from the ROM
// alone: the eight track pointers at `dp $0C` are written by the GAME and songs load OVER each other in
// ARAM, so no global mapping exists and `buildFf5SpcFromRom` had to replay per-song state.
//
// FF6 DOES NOT NEED THAT, and inventing it anyway would have been the wrong shape. Its V4 header is IN
// THE ROM — 36 bytes at `W + D - 0x24`, holding the ROM base, the end address and eight track pointers,
// all as offset values that become absolute with `+ W` — and every one of the driver's static tables
// (the note ladder, the operand lengths, the handler addresses, the pitch table) lives in the driver
// image at a FIXED, PROVEN ROM offset. So an ARAM image can be assembled directly:
//
//     the DRIVER IMAGE   ROM 0x050710 .. 0x051EB6  ->  ARAM $0200 ..
//     the SONG           ROM W + D    .. W + D + span  ->  ARAM $1C24 ..
//
// and the decoder is fed THAT, with no container format and no per-song patches. The user's own words for
// the model: "replay the ROM's song bytes as ARAM with the delta that maps ROM to ARAM; every pointer in a
// V4 song header is an absolute ARAM address, so the image is driven by the pointers alone."
//
// =============================================================================================
// THE FOUR FACTS EVERY LINE BELOW DEPENDS ON (docs/49, each independently verified)
// =============================================================================================
//
// 1. THE MAPPING IS `ROM = ARAM + 0x050510` FOR THE DRIVER IMAGE, and it is proved by tables whose
//    content is independently known — `FF6_VCMD_LEN_TABLE` (60 bytes) occurs EXACTLY ONCE in the 3 MiB
//    ROM, and the handler table (120 bytes) likewise. A 5,888-byte window is byte-exact in 165 of 166
//    snapshots, and the base is a SHARP MAXIMUM (the next-best base agrees on 46 of 736 bytes against
//    this one's 736 of 736). Everything above ARAM $19B6 is runtime-built and NOT in the ROM.
//
// 2. THE NOTE/COMMAND SPLIT IS DIVISOR 14, and the tie is index 12. `$00-$A7` note (indices 0-11),
//    `$A8-$B5` index 12, `$B6-$C3` index 13. FF6's own key-off gate at ARAM $049D tests `$B6` then `$A8`
//    and marks the middle class, which is the same assignment FF5 has and the OPPOSITE of FF4's —
//    carrying FF4's across swaps every rest and tie in the score.
//
// 3. THE LADDER IS NOT MONOTONE. ARAM $17D1 = `C0 60 40 48 30 20 24 18 10 0C 08 06 04 03`, i.e. 192 96
//    64 72 48 32 36 24 16 12 8 6 4 3 ticks at PPQN 48. It ascends at indices 4 and 7. `48` follows `64`
//    and `36` follows `32`, so **the INDEX is the thing to model, not a "shorter/longer" sort** — a
//    decoder that sorts its ladder produces wrong lengths for those two rows.
//
// 4. GAIN IS NEVER USED. ADSR1 bit 7 is set on every voice, so the hardware ignores GAIN, and the driver
//    names it once at boot and writes `$A0` to all eight voices and never again. Measured over 356,616
//    voice-frames. **Do not emit a GAIN envelope for FF6** — Rule A-1.
//
// =============================================================================================
// WHAT THIS MODULE DOES *NOT* DO
// =============================================================================================
//
// It does not convert to FF7. That is `akao_snes_v4_convert.h`, and it is separate for the same reason
// FF5's is: a converter built on an unverified walk would be built on sand. This module's job is to
// establish what the FF6 stream SAYS, with every uncertainty named.
//
// AND IT DOES NOT CLAIM THE FOUR SONG THAT HIT `$FC CpuControlledJump` ARE COMPLETE. docs/49 section 11
// records that `116 The Phantom Train`, `314a Dancing Mad part 1`, `105 Battle Theme` and `315b` could
// not be walked to a terminator because their tracks end in a jump whose DESTINATION THE GAME CPU WRITES.
// This decoder follows an `$FC` only when its destination lands inside the song's own region, and
// otherwise STOPS THE TRACK AND SAYS SO. It never guesses a destination, and it never claims a truncated
// walk is a complete one: `Ff6Track::stoppedOnCpuJump` is the flag, and the converter reports it.
#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/ff6_rom_songs_generated.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// --- AKAO SNES V4 constants (docs/49 sections 2, 4, 5, 6, 7) ---------------------------------

// Ticks per quarter note, the tree's convention and what `akao::kBpmPerPeriod` assumes.
inline constexpr int kFf6Ppqn = 48;
inline constexpr int kFf6TrackCount = 8;

// WHERE THE DRIVER IMAGE IS. ROM 0x050710 == ARAM $0200, so the delta is 0x050510 for the driver and
// only for the driver — see trap 1 below for why that distinction has teeth.
inline constexpr std::uint32_t kFf6DriverRomBase = 0x050710;
inline constexpr std::uint16_t kFf6DriverAramBase = 0x0200;
inline constexpr std::uint32_t kFf6RomAramDelta = 0x050510;

// 6,070 bytes (0x17B6): the window that is byte-for-byte equal in ARAM and in the ROM, ARAM $0200
// through $19B5. (The comment here used to say 5,888, which is 0x1700 -- the FF5 driver's window -- and
// not this expression's value; the expression was right and the sentence was wrong.)
inline constexpr std::uint32_t kFf6DriverImageBytes = 0x19B6 - 0x0200;

// The driver's own static tables, each read from the ROM at an address the round proved rather than
// inferred. Named here because every one of them is a place where an off-by-one changes the music
// silently: a wrong ladder address still yields plausible lengths, and a wrong length-table address
// desynchronises the whole walk at the first command it crosses.
//
// THE ABSOLUTE ADDRESSES ARE THE FF6 IMAGE'S, AND THEY ARE DERIVED RATHER THAN TRANSCRIBED. The driver
// image is uploaded to ARAM `$0200`, so every table's place in the cartridge is `driverRomBase + (aram -
// $0200)`. The `...InDriver` constants below are that difference, and the absolute constants the rest of
// the tree already uses are built from them -- which is what lets the SAME decode work for an image whose
// driver sits somewhere else, once the driver's own base has been found in it.
inline constexpr std::uint32_t kFf6NoteLadderInDriver = 0x17D1 - kFf6DriverAramBase;      // ARAM $17D1
inline constexpr std::uint32_t kFf6PitchTableInDriver = 0x178F - kFf6DriverAramBase;      // ARAM $178F
inline constexpr std::uint32_t kFf6CommandLengthsInDriver = 0x18F9 - kFf6DriverAramBase;  // ARAM $18F9

inline constexpr std::uint32_t kFf6RomNoteLadder = kFf6DriverRomBase + kFf6NoteLadderInDriver;
inline constexpr std::uint32_t kFf6RomPitchTable = kFf6DriverRomBase + kFf6PitchTableInDriver;
inline constexpr std::uint32_t kFf6RomCommandLengths = kFf6DriverRomBase + kFf6CommandLengthsInDriver;

// WHERE NO DRIVER IMAGE WAS LOCATED. `buildFf6AramImage` and `decodeFf6RomSong` read the driver's own
// tables when they can and fall back to the documented ones when they cannot; this is the value that says
// "not located", so the reads are skipped rather than pointed at an unrelated stretch of the cartridge.
inline constexpr std::uint32_t kFf6DriverBaseUnknown = 0;

// =============================================================================================
// THE V4 VARIANTS: FF6'S DRIVER AND CHRONO TRIGGER'S MODIFIED COPY OF IT
// =============================================================================================
//
// Chrono Trigger (SNES, 1995) runs a driver that is a MODIFIED AKAO SNES V4: the same note ladder,
// the same note/command split (divisor 14, index 12 = tie, index 13 = rest), the same pitch table,
// and a command-length table that differs from FF6's in exactly four entries -- `$F9`..`$FD`, which
// are different commands on CT. Its static tables sit at different offsets inside the driver image,
// and its tempo law uses timer 0 `$2A` with a +20/256 operand scale.
//
// MEASURED (2026-10-19, this round; docs/94 records the commands and the fixtures):
//
//   CT ROM `Chrono Trigger (USA).sfc`: ladder at 0x74078, driver base 0x0724C5 == ARAM $0200,
//        pitch table at base+0x1B6D, command lengths at base+0x13CC, and the driver's song-init
//        immediate reads `e8 24 8d 20` (song base ARAM $2024) at ARAM $0C96/$0C99.
//   CT `.spc` rips (92 files in `CTSNES/`): the same tables at the same driver-relative offsets; the
//        driver is at ARAM $0200 and the song at ARAM $2000 (header) / $2024 (track region).
//
// WHY THIS IS A VARIANT AND NOT A SECOND DECODER. The walk, the note classes, the loop rules, the
// slur/legato gates and the converter's 20-rule model are the V4 ones; only three facts differ
// (table offsets, four command meanings, the timer). A second walk would be a second thing to keep
// in step, which is exactly the class of defect docs/44 section 5A is about.
enum class Ff6Variant : std::uint8_t {
  // Final Fantasy VI's V4 (the reference driver this project's V4 model was measured on).
  FinalFantasy6 = 0,
  // Chrono Trigger's modified V4. Same notes, different tables and four different commands.
  ChronoTrigger = 1,
  // RADICAL DREAMERS' V4, VGMTrans' `AKAOSNES_V4_BSGAME` minor version (the "BS Satellite games"
  // driver; `BS Radical Dreamers - Le Tresor Interdit` is the corpus this build was measured on).
  // APPENDED, never renumbered: FF6 is the model every existing decode/test was pinned against and CT
  // is a value callers already write into `Ff6DecodeOptions::variant`, so their values are frozen.
  //
  // IT IS A V4 WITH DIFFERENT TABLES, DIFFERENT SONG LOCATIONS AND SEVEN DIFFERENT COMMANDS. Measured
  // on all 24 `RDSNES/*.spc` snapshots (2026-10-24) and cross-read against VGMTrans'
  // `AkaoSnesScanner.cpp` BSGAME minor-version table:
  //   * the note ladder is at ARAM **$203B** (driver base $0200 + $1E3B), not FF6's $17D1;
  //   * the 12-word pitch table is at **$1FF5** (+$1DF5) and is byte-identical to FF6's;
  //   * the 60-byte command-length table is at **$1864** (+$1664) and equals VGMTrans'
  //     `BSGAME_VCMD_LEN_TABLE` byte for byte;
  //   * the driver's command-HANDLER address table is at **$17EC** (+$15EC), the table VGMTrans'
  //     scanner reads as `addrVCmdAddrTable`;
  //   * the sequence-init routine's immediate sets the track region to **$2424** (`e8 24 8d 24 9a 00`
  //     at ARAM $0E1E in every snapshot), so the 36-byte V4 song header sits at **$2400**;
  //   * seven `$F4-$FF` commands differ from FF6's (see the BSGAME block below), and `$EB` carries ONE
  //     operand byte in BSGAME's length table where FF6's `$EB` is a zero-operand terminator.
  BsGame = 2,
};

// The CT driver's static-table offsets, relative to its ARAM load address ($0200). Measured, not
// transcribed: every CT `.spc` in the tree carries the ladder at ARAM $1DB3, the pitch table at
// $1D6D and the command-length table at $15CC, i.e. exactly these offsets from $0200.
inline constexpr std::uint32_t kCtNoteLadderInDriver = 0x1BB3;
inline constexpr std::uint32_t kCtPitchTableInDriver = 0x1B6D;
inline constexpr std::uint32_t kCtCommandLengthsInDriver = 0x13CC;

// How much of the driver image a CT decode may read: the last table byte is the ladder's end at
// $0200+$1BB3+14 = $1DC1, and a CT snapshot's DSP directory begins at $1E00 -- so the driver image
// window is $0200..$1E00 (0x1C00 bytes). Only used for bounds checks; the ARAM decode does not copy
// the driver.
inline constexpr std::uint32_t kCtDriverImageBytes = 0x1E00 - 0x0200;

// THE CT DRIVER'S SONG BASE, from its own sequence-init immediate `e8 24 8d 20` (A = #$24,
// Y = #$20 -> ARAM $2024). FF6's is $1C24; the difference is why the SPC reader cannot reuse
// FF6's fixed $1C00 header address for a CT snapshot.
inline constexpr std::uint16_t kCtSongAramBase = 0x2024;

// ARAM base the FF6 song's own bytes relocate TO. The sequence-init routine at ARAM $0AC3 hard-codes
// `#$24`/`#$1c` as the ARAM base, so this is the driver's own number and not a choice of ours.
inline constexpr std::uint16_t kFf6SongAramBase = 0x1C24;

// Chrono Trigger's SPC700 timer-0 target. FF6's is $27 (36.8664 Hz); CT's driver starts timer 0
// with $2A (8000/(256-$2A) = 37.3832 Hz) and scales the tempo operand by +20/256 inside the driver
// (VGMTrans' `EVENT_TEMPO` branch for AKAOSNES_V4_CT). The two together are why a CT tempo operand
// of 130 is 130.21 BPM rather than 130.21*(39/42): measured against VGMTrans on
// `CTSNES/102 Chrono Trigger.spc`, whose MIDI says 130.21 BPM.
inline constexpr double kCtTimer0Hz = 8000.0 / (256.0 - 0x2A);
inline constexpr int kCtTempoOperandScaleNumerator = 0x14;  // newTempo += (newTempo * 0x14) >> 8

// =============================================================================================
// THE THIRD VARIANT: RADICAL DREAMERS' V4 ("BSGAME")
// =============================================================================================
//
// `BS Radical Dreamers - Le Tresor Interdit` (Japan, the DemiForce translation build supplied as
// `RDSNES/`) runs a modified AKAO SNES V4 that VGMTrans calls `AKAOSNES_V4_BSGAME`. It keeps the whole V4
// model -- PPQN 48, the non-monotone 14-value ladder, divisor 14 with index 12 = tie / 13 = rest, the
// absolute octave, the measured LFO operand roles, `$C4-$F3` with FF6's meanings -- and differs in its
// STATIC TABLE POSITIONS, its SONG LOCATIONS and the seven `$F4..$FF` commands below.
//
// EVERY ADDRESS BELOW WAS MEASURED, NOT TRANSCRIBED, on all 24 `RDSNES/*.spc` snapshots (the .spc's
// 64 KiB ARAM is the driver's own image at the addresses the SPC700 executes from):
//
//   ARAM $0200  the driver's load base (same convention as FF6/CT; VGMTrans' `addrAPURelocBase` is $0200
//               in the BSGAME scanner's convention). The ROM's copy is at file 0x0D0BFC in the supplied
//               2 MiB cartridge (rd-rom-sfx measured that; ARAM $0200 + 0x0D09FC = ROM).
//   +$1664 ($1864)  the 60-byte command-length table, == VGMTrans' `BSGAME_VCMD_LEN_TABLE`
//               (AkaoSnesScanner.cpp lines 476-480) byte for byte in 24/24; also the table VGMTrans'
//               `ptnVCmdExecRS3` read as `addrVCmdLenTable`.
//   +$15EC ($17EC)  the command-HANDLER address table (`addrVCmdAddrTable`): 60 u16 handler addresses.
//   +$1DF5 ($1FF5)  the 12-entry u16 pitch table; byte-identical to FF6's (and CT's) copy.
//   +$1E3B ($203B)  the 14-byte note ladder; byte-identical to FF6's, and a SINGLE occurrence in the
//               snapshot's 64 KiB in every one of the 24 files.
//   +$1B33 ($1D33)  the instrument loader, whose immediates name the per-slot tuning page ARAM $2300 and
//               the per-slot ADSR page ARAM $2380 (the same loader shape FF6/CT carry).
//
// The driver image window `$0200..$21C0` is the rd-rom-sfx-measured ROM block (0x0D0BFC, 0x1FC0 bytes);
// only its tail above the ladder is unused by the decode. Its bound is used to refuse a "song" region
// that is really the driver's own bytes.
inline constexpr std::uint32_t kBsGameNoteLadderInDriver = 0x203B - kFf6DriverAramBase;      // +$1E3B
inline constexpr std::uint32_t kBsGamePitchTableInDriver = 0x1FF5 - kFf6DriverAramBase;      // +$1DF5
inline constexpr std::uint32_t kBsGameCommandLengthsInDriver = 0x1864 - kFf6DriverAramBase;  // +$1664
inline constexpr std::uint32_t kBsGameCommandAddressesInDriver = 0x17EC - kFf6DriverAramBase;  // +$15EC
inline constexpr std::uint32_t kBsGameDriverImageBytes = 0x21C0 - kFf6DriverAramBase;        // $0200..$21C0

// THE SONG'S TWO LOCATIONS. The BSGAME driver's sequence-init immediate is `e8 24 8d 24 9a 00` at ARAM
// $0E1E in every one of the 24 snapshots: `A = #$24`, `Y = #$24` => the region relocates to **$2424**, so
// the 36-byte V4 header sits 0x24 bytes before it at **$2400** (the same `header, then region` layout
// FF6's $1C00/$1C24 and CT's $2000/$2024 use; the region base is the driver's own number, not a choice).
inline constexpr std::uint16_t kBsGameSongHeaderAram = 0x2400;
inline constexpr std::uint16_t kBsGameSongAramBase = 0x2424;

// THE BSGAME TIMER IS FF6's. VGMTrans' `LoadEventMap` starts timer 0 with `$27` for every V4 minor
// version that is not RS2/LAL ($24) or FM/CT ($2A) -- BSGAME falls through to the FF6 branch -- and its
// `EVENT_TEMPO` branch applies the +20/256 operand scale ONLY to FM/CT. So the tempo law is FF6's
// unchanged: BPM = 6e7/(48*125*0x27) * (operand/256) = operand * 1.0016026. VERIFIED against VGMTrans'
// exported MIDI for song 01: its first `$F0` operand is $48 and its tempo is 72.12 BPM.
inline constexpr std::uint8_t kBsGameTimer0Frequency = 0x27;
inline constexpr double kBsGameBpmPerTempoOperand =
    60000000.0 / (kFf6Ppqn * (125.0 * kBsGameTimer0Frequency)) / 256.0;  // 1.0016026...

// =============================================================================================
// THE VARIANT-AWARE LAYOUTS, IN ONE PLACE SO NO CONSUMER RE-DERIVES THEM
// =============================================================================================
//
// Every table's address is `driverBase + inDriver(variant)`; a caller that has located a driver in an
// image (the `.spc` probe, the ROM probe, a test) must use THESE, not the FF6 constants, or it will read
// another variant's bytes at a plausible-looking address. The FF6 and CT constants above stay as they
// are -- `akao_snes_v4_rom.cpp` and its tests are pinned to them -- and the functions below are the
// single dispatch every variant-aware caller uses.
[[nodiscard]] constexpr const char* ff6VariantName(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return "FF6 (V4)";
    case Ff6Variant::ChronoTrigger: return "Chrono Trigger (V4-CT)";
    case Ff6Variant::BsGame: return "BSGAME (V4, Radical Dreamers)";
  }
  return "?";
}

[[nodiscard]] constexpr std::uint32_t ff6NoteLadderInDriver(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return kFf6NoteLadderInDriver;
    case Ff6Variant::ChronoTrigger: return kCtNoteLadderInDriver;
    case Ff6Variant::BsGame: return kBsGameNoteLadderInDriver;
  }
  return kFf6NoteLadderInDriver;
}

[[nodiscard]] constexpr std::uint32_t ff6PitchTableInDriver(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return kFf6PitchTableInDriver;
    case Ff6Variant::ChronoTrigger: return kCtPitchTableInDriver;
    case Ff6Variant::BsGame: return kBsGamePitchTableInDriver;
  }
  return kFf6PitchTableInDriver;
}

[[nodiscard]] constexpr std::uint32_t ff6CommandLengthsInDriver(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return kFf6CommandLengthsInDriver;
    case Ff6Variant::ChronoTrigger: return kCtCommandLengthsInDriver;
    case Ff6Variant::BsGame: return kBsGameCommandLengthsInDriver;
  }
  return kFf6CommandLengthsInDriver;
}

// The BSGAME layout is the only one this build identifies by a command-HANDLER address table; the FF6/CT
// probes do not read their own copy, so these return 0 for them ("not checked"). Kept in the same
// dispatch so a report can print the address without a variant `if` chain of its own.
[[nodiscard]] constexpr std::uint32_t ff6CommandAddressesInDriver(Ff6Variant variant) noexcept {
  return variant == Ff6Variant::BsGame ? kBsGameCommandAddressesInDriver : 0;
}

// How many bytes of the image a decode may treat as the driver's own. It is what the song-region
// overlap test uses, so a "song" that points into the driver is refused by name.
[[nodiscard]] constexpr std::uint32_t ff6DriverImageBytes(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return kFf6DriverImageBytes;
    case Ff6Variant::ChronoTrigger: return kCtDriverImageBytes;
    case Ff6Variant::BsGame: return kBsGameDriverImageBytes;
  }
  return kFf6DriverImageBytes;
}

// The ARAM address a song's track REGION relocates to. This is the driver's own sequence-init immediate:
// FF6 $1C24, CT $2024, BSGAME $2424. A caller must not use `kFf6SongAramBase` for a non-FF6 song.
[[nodiscard]] constexpr std::uint16_t ff6SongAramBase(Ff6Variant variant) noexcept {
  switch (variant) {
    case Ff6Variant::FinalFantasy6: return kFf6SongAramBase;
    case Ff6Variant::ChronoTrigger: return kCtSongAramBase;
    case Ff6Variant::BsGame: return kBsGameSongAramBase;
  }
  return kFf6SongAramBase;
}

static_assert(kBsGameNoteLadderInDriver == 0x1E3B, "the BSGAME ladder's driver-relative offset moved");
static_assert(kBsGamePitchTableInDriver == 0x1DF5, "the BSGAME pitch table's offset moved");
static_assert(kBsGameCommandLengthsInDriver == 0x1664, "the BSGAME command table's offset moved");
static_assert(kBsGameCommandAddressesInDriver == 0x15EC, "the BSGAME handler table's offset moved");
static_assert(kBsGameSongAramBase == 0x2424, "the BSGAME song region's ARAM base moved");
static_assert(kBsGameSongHeaderAram == kBsGameSongAramBase - 0x24, "the BSGAME header is region - 0x24");
static_assert(kBsGameBpmPerTempoOperand > 1.0 && kBsGameBpmPerTempoOperand < 1.01,
              "the BSGAME tempo law is FF6's operand * 1.0016 (timer $27)");

// THE FF6 IMAGE'S OWN ADDRESSES ARE THE DERIVED ONES, and this is where a transcription error would be
// caught: these are the numbers docs/49 section 2.1 records, written once, so moving a base without moving
// a table cannot pass unnoticed.
static_assert(kFf6RomNoteLadder == 0x051CE1, "the note ladder's derived address moved");
static_assert(kFf6RomPitchTable == 0x051C9F, "the pitch table's derived address moved");
static_assert(kFf6RomCommandLengths == 0x051E09, "the command-length table's derived address moved");

// =============================================================================================
// THE V4 SONG-REGION VALIDITY RULE (item 2: the CT ROM's 13 non-song headers)
// =============================================================================================
//
// A V4 song header describes a track REGION the driver copies into ARAM at `kFf6SongAramBase`, and the
// format's own scan predicate is permissive enough to accept bytes that are not a song at all. MEASURED
// on `CTSNES/Chrono Trigger (USA).sfc`: the scan finds 95 headers for 82 real songs. Index 0 and indices
// 83..94 are false positives; the twelve in 83..94 have track-region spans of 49088..65532 bytes, from
// an end address that wrapped below the region address, and opening one of them used to write the region
// past the end of a 64 KiB ARAM image (STATUS_HEAP_CORRUPTION, exit 0xC0000374). The rule below is what
// refuses them; `ff6RomSongRegionProblem` states it in one place, and `decodeFf6RomSong` turns it into a
// named error BEFORE any byte is copied.
//
// IT IS NOT A LIST OF OFFSETS. Both bounds are measured properties of the format this build reads:
//   * the ARAM capacity: the driver's own sequence-init routine puts the song at $1C24 in a 64 KiB ARAM,
//     so no region longer than `kFf6SongRegionCapacity` can be a song it loads;
//   * the plausibility bound: across the two verified V4 corpora this build decodes by ROM -- FF6's 77
//     songs and Chrono Trigger's 82 -- the largest track region is 9248 bytes (FF6) and 4782 (CT). A
//     region of 32 KiB or more is half the entire ARAM and 3.5x the largest real one; every one of the
//     twelve CT false positives is at least 49088 bytes, so the bound refuses them by a wide margin and
//     still leaves a real V4 image more than three times the headroom of the largest song known.
// The third test is content rather than size: a region that overlaps the located driver image is the
// driver's own code and tables, not song data.
inline constexpr std::uint32_t kFf6SongRegionCapacity = 0x10000u - kFf6SongAramBase;  // 0xE3DC = 58332
inline constexpr std::uint32_t kV4MaxTrackRegionSpan = 0x8000u;                        // 32768 bytes

// The command space. `$00-$C3` is note/rest/tie; `$C4-$FF` is 60 commands.
inline constexpr std::uint8_t kFf6NoteMaxOpcode = 0xC3;
inline constexpr std::uint8_t kFf6FirstCommand = 0xC4;
inline constexpr int kFf6CommandCount = 60;

// DIVISOR 14, and the class boundaries FF6's own gate tests (`$A8`/`$B6`).
inline constexpr int kFf6NoteDivisor = 14;
inline constexpr int kFf6NoteIndexCount = 12;      // indices 0..11 are real pitches
inline constexpr int kFf6NoteLengthCount = 14;
inline constexpr std::uint8_t kFf6Index12MinOpcode = 0xA8;
inline constexpr std::uint8_t kFf6Index12MaxOpcode = 0xB5;
inline constexpr std::uint8_t kFf6Index13MinOpcode = 0xB6;

// THE ONE NAMED ASSUMPTION, named in exactly one place. index 12 covers `$A8-$B5` and its BEHAVIOUR is
// verified — the class sets the bit that gates the key-off at ARAM $034C, so it EXTENDS the note before
// it, which is what a tie means on both sides of the conversion. What is *not* independently observed is
// the author's word for that class; VGMTrans' V4 constants call it the tie and FF5's identical assignment
// (`kFf5Index12IsTie`) is the same call. **If this ever flips, one line moves and nothing else.** Every
// consumer reads `Ff6Note::cls`, never a raw opcode.
inline constexpr bool kFf6Index12IsTie = true;

// FF6's octave origin. V4 stores an ABSOLUTE octave number at `$F600+x` (docs/49 section 3: `$D6` sets
// it absolutely, `$D7`/`$D8` step it) and the driver multiplies it by 12. The starting value is not
// nailed down by the research, so it is an overridable default recorded in diagnostics rather than a
// silent carry-over from FF4 — a wrong octave origin transposes every track by whole octaves.
inline constexpr int kFf6OctaveStartDefault = 6;

// THE DRIVER'S OWN NOTE-INDEX OFFSET, measured: the note-on path at ARAM `$0547` computes
// `$F3A1+X = note + transpose + cell - 10` (`SETC; SBC A,#$0A` at `$0552`), and the decoded model's absolute
// note key is `note + transpose`, so the driver's pitch-table index for a model key `K` is `K - 10`. This is
// what the `$C8` slide target routine (`$06BD`) receives as its virtual note. Verified on Voice of Lavos:
// decoded key 69 -> driver virtual note 59 -> measured pitch position 5056 (docs/94 section 6C2).
inline constexpr int kFf6DriverNoteOffset = 10;

// Loop nesting, per track. docs/49 section 4 gives `$E2`/`$E3` a counted loop, and VGMTrans' V4 model
// nests it four deep; the depth is used as a BOUND rather than as a claim.
inline constexpr int kFf6LoopLevelMax = 4;

// --- note classification ---------------------------------------------------------------------

enum class Ff6NoteClass : std::uint8_t {
  Note,      // index 0..11, a real pitch
  Index12,   // $A8-$B5 — see kFf6Index12IsTie; the class that suppresses key-off
  Index13,   // $B6-$C3
};

// Classify by the driver's own boundaries. Pure, and the only place they appear.
[[nodiscard]] Ff6NoteClass ff6ClassifyNoteOpcode(std::uint8_t opcode) noexcept;

// What the class is CALLED, following `kFf6Index12IsTie`. Kept separate from the enum so the naming
// assumption is visible where a caller prints it and not only in the constant.
[[nodiscard]] const char* ff6NoteClassName(Ff6NoteClass cls) noexcept;

// True when the class is the one that suppresses key-off — the behaviour, which is verified,
// independent of what it is called.
[[nodiscard]] bool ff6SuppressesKeyOff(Ff6NoteClass cls) noexcept;

// The documented tables, used ONLY when the driver's own copy cannot be read. Exposed so a test can
// compare the driver's table against the document.
[[nodiscard]] std::span<const std::uint8_t> ff6DocumentedNoteLengths() noexcept;
[[nodiscard]] std::span<const std::uint8_t> ff6DocumentedCommandLengths() noexcept;
[[nodiscard]] std::span<const std::uint16_t> ff6DocumentedPitchTable() noexcept;

// =============================================================================================
// THE PITCH-SLIDE TARGET ARITHMETIC (`$C8` -> the driver's routine at ARAM $06BD), MEASURED
// =============================================================================================
//
// THIS IS THE FUNCTION THE `$C8` RAMP USES, and it was settled the hard way rather than read off a
// comment. Two live Mesen 2 MCP captures of `CTSNES/999 Voice of Lavos.spc` read the driver's own
// pitch-engine cells (see docs/94 section 6C2), and a small SPC700 interpreter (`scratch/lead/
// spc700_mini.py`, built from the emulator's opcode tables) was run against the captured ARAM so the
// routine's operand flow could not be mis-read. It produces, for the captured cells:
//
//     A=59  (Lavos' note-on base)      -> $13C0 (5056)   == the measured base pitch register
//     A=137 (after `C8 0D 4E`, +78)    -> $FB00 (64256)  == the measured slide-A end accumulator
//     A=121 (after `C8 84 F0`, -16)    -> $C500 (50432)  == the measured slide-B target
//
// and those three numbers are what makes the model falsifiable: the hardware PITCH writes
// (9136, 13513, 5586, 13895, 1887, 10345, ...) are this value's low 14 bits as the accumulator ramps
// between them. The routine's SHAPE (measured, not assumed):
//
//   octave = virtualNote / 12, note = virtualNote % 12, entry = pitchTable[note]
//   $B5 = scale*entryHigh + high(scale*entryLow)             (8-bit products, 16-bit sums)
//   if scaleHigh != 0: $B5 = high($B5_high * scaleHigh) + $B5
//   if !(scale & 0x80): $B5 += entry
//   $B5 <<= (octave - 4)   or   $B5 >>= (4 - octave), in SIXTEEN BITS (the shift WRAPS)
//
// `virtualNote` is the driver's per-track note cell `$F3A1+X` (X = 2*track): the decoded note's key
// minus the driver's fixed -10 offset, plus every `$C8` semitone operand applied since the note-on.
// `scaleLow`/`scaleHigh` are the two bytes the driver copies from the song's PER-PROGRAM tuning table
// (ARAM `$1F00 + 2*program`) into `$F380+X`/`$F381+X`; `scaleAddend` is the separate byte at `$F3A0+X`
// the routine adds to the low byte first. The result is the driver's 16-bit pitch position: values above
// $3FFF are legal here (the accumulator picks them up) and only the S-DSP write masks them (0x3FFF).
[[nodiscard]] std::uint16_t ff6PitchTargetRoutine(int virtualNote, std::uint8_t scaleLow,
                                                  std::uint8_t scaleHigh,
                                                  std::uint8_t scaleAddend = 0,
                                                  std::span<const std::uint16_t> pitchTable = {}) noexcept;

// =============================================================================================
// THE COMMAND-LENGTH TABLES, ONE PER VARIANT (60 entries for `$C4..$FF`)
// =============================================================================================
//
// A LENGTH IS NOT A NAME, AND BOTH ARE VARIANT FACTS. The note ladder and pitch table are shared by all
// three variants (byte-identical in all three corpora); the command-length tables are NOT:
//
//   FF6     60 bytes, measured from the cartridge at ROM 0x051E09 (ARAM $18F9).
//   CT      differs in four entries (`$F9`..`$FD`); measured at ROM 0x73891 / ARAM $15CC, 92/92 rips.
//           FF6 `$F9` 0, `$FA` 0, `$FB` 0, `$FC` 2, `$FD` 0
//           CT  `$F9` 1, `$FA` 3, `$FB` 0, `$FC` 0, `$FD` 1
//   BSGAME  differs from FF6 in EIGHT entries ($F7-$FD): transcribed byte-exact from VGMTrans'
//           `BSGAME_VCMD_LEN_TABLE` (AkaoSnesScanner.cpp lines 476-480) and verified equal to the bytes at
//           ARAM $1864 in all 24 `RDSNES/*.spc` snapshots. FF6 vs BSGAME:
//           FF6     `$F7` 2, `$F8` 2, `$F9` 0, `$FA` 0, `$FB` 0, `$FC` 2, `$FD` 0, `$EB` 0
//           BSGAME  `$F7` 1, `$F8` 1, `$F9` 1, `$FA` 3, `$FB` 0, `$FC` 0, `$FD` 1, `$EB` 1
//           (`$EB` is the interesting one: VGMTrans' BSGAME EVENT MAP still calls it a zero-operand END,
//           while the BSGAME LENGTH TABLE gives it one operand. THE TABLE IS THE DRIVER'S OWN DATA and the
//           walk must consume what the driver consumes, so this build takes the width from the table: `$EB`
//           eats one operand byte then ends the track. The 24-file corpus contains ZERO `$EB` occurrences
//           (every track ends on `$EC`, `$FF` or a loop), so no fixture decides between the two readings;
//           the discrepancy is documented here and pinned by a synthetic-stream test instead of guessed.)
//
// The meanings behind the widths are `ff6CommandNameForVariant`'s business; they are CT's own for the four
// CT entries and BSGAME's own for the eight BSGAME entries, and FF6's otherwise.
[[nodiscard]] std::span<const std::uint8_t> ff6CtDocumentedCommandLengths() noexcept;
[[nodiscard]] std::span<const std::uint8_t> ff6BsGameDocumentedCommandLengths() noexcept;
[[nodiscard]] std::span<const std::uint8_t> ff6DocumentedCommandLengthsForVariant(
    Ff6Variant variant) noexcept;

// The mnemonic for an opcode under a variant. The CT/BSGAME commands carry their own names; every other
// opcode is the FF6 name. Kept as one function so the decoder's diagnostic vocabulary cannot disagree with
// the table it walked. BSGAME's names (AkaoSnesSeq.cpp lines 531-543, the BSGAME minor-version map):
//
//   $F4 VolumeAlt (1 byte, driver masks it to $7F -- NOT FF6's MasterVolume)
//   $F5 LoopBreak (count + u16 destination, same shape as FF6's)
//   $F6 Goto (u16 destination, same shape)
//   $F7 EchoFeedback (ONE byte; FF6's `$F7` is a two-byte echo feedback FADE)
//   $F8 EchoFir (ONE byte, a filter-table index; FF6's `$F8` is a two-byte FIR FADE)
//   $F9 CpuControlledSetValue (one byte; FF6's is IncCpuSharedCounter with none)
//   $FA CpuControlledJumpV2 (selector byte & $0F + u16 destination; FF6's is ZeroCpuSharedCounter)
//   $FB PercussionOn (none; FF6's is IgnoreMasterVolume)
//   $FC PercussionOff (none; FF6's is a two-byte CpuControlledJump)
//   $FD Unknown1 (one byte; FF6's is a zero-operand End)
//   $FE Unknown0 (none; FF6's is a zero-operand End)
//   $FF End (none)
//   `$EB..$EF` keep the FF6 names (End, End, End, End, End); `$EB`'s extra operand width is the table's.
[[nodiscard]] const char* ff6CommandNameForVariant(std::uint8_t opcode, Ff6Variant variant) noexcept;

// --- the decoded FF6 side --------------------------------------------------------------------

// One note, rest or tie. `cls` is authoritative; `opcode` is kept so a consumer can print the raw byte
// and so a flipped `kFf6Index12IsTie` can be seen against what the stream said.
struct Ff6Note {
  std::int32_t tick = 0;       // FF6 ticks, PPQN 48
  std::uint32_t address = 0;   // ROM address of this note's own byte (the walk's pointer)
  // WHERE THIS EVENT SITS IN THE TRACK'S EXECUTION ORDER, counted from 0 as the decoder walks the stream.
  //
  // WHY THE ADDRESS IS NOT ENOUGH, measured: the converter merges a track's notes and commands into one
  // timeline, and it used to order items sharing a tick by ROM ADDRESS. That is only the execution order when
  // a track's bytes are contiguous -- and FF6's are NOT: in `303 The Fierce Battle` track 5, the notes of one
  // phrase sit at 0x093DD8..0x093DDF while the commands beside them sit at 0x093E08..0x093E0D, so a `$C7
  // PanFade` that the driver executes BEFORE the note at its tick was emitted AFTER it and stamped at the
  // note's end instead of its own tick. The user heard exactly that: "when a note plays, the pan plays for a
  // few ticks in the original panning position it was in before the note plays and changes the pan".
  std::uint32_t order = 0;
  std::int32_t key = 0;        // octave * 12 + noteIndex + transpose, for Ff6NoteClass::Note
  std::int32_t duration = 0;   // ticks from the ladder; NOT the sounding length
  // WHETHER `duration` CAME FROM `$E8 OnetimeDuration` RATHER THAN THE LADDER. Only BSGAME sets it (the FF6
  // and CT walks deliberately keep their pinned behaviour; see the `$E8` note in the decoder). It is on the
  // note because a writer that re-encodes the note must know whether the ladder index is the duration's
  // source or whether the source overrode it.
  bool durationOverridden = false;
  std::uint8_t opcode = 0;
  Ff6NoteClass cls = Ff6NoteClass::Note;
  // The PROGRAM in force when this note was emitted: the `$DC` operand of the most recent ProgramChange
  // on the track, or -1 if the track has issued none. FF6 writes it straight into SRCN, so this IS the
  // sample number — there is no drum table and no KEY_BIAS to translate it through (docs/49 section 10A).
  int program = -1;
  int noteIndex = 0;
  int durationIndex = 0;
  // THE SLUR/LEGATO STATE THIS NOTE WAS PLAYED UNDER, captured at the note rather than left to be
  // reconstructed: the flag is cleared by the next REST and by nothing else, and `$E5`/`$E7` are no-ops,
  // so the state at the note is the only faithful record of it (docs/49 section 8, docs/50 Rule S-1).
  bool slur = false;
  bool legato = false;
  // WHETHER THIS NOTE OPENS AN FF6 SLUR FIGURE -- the note written immediately after an `$E4 SlurOn`.
  //
  // THE FIGURE IS THE DRIVER'S ONE-SHOT GATE, and the user's reference MIDI
  // (`awakening_flute_whatitssupposedtobe.mid`, 28 notes, 15 attacks / 13 retunes) is the measurement that
  // says so: the note the `$E4` precedes SOUNDS, the note after that is BENT into it, and the gate is then
  // spent -- the next `$E4` is what arms another. `$E4` clears the gate (`$15BD tclr1 !$005d`) and the
  // note that consumes it (`$0475 or $8f,$5d`) is the one that is retuned.
  //
  // WHY ONE-SHOT AND NOT "THE FLAG RUNS UNTIL A REST": the flag is a per-VOICE BITMASK -- the handler reads
  // `dp[$8F]`, the active-voice mask, and ORs THAT into `$005B` -- so a whole flagged run is not one figure.
  // Measured with a live Mesen watch (`scratch/lead/ff6_live_slur_rekey.py`): the flag bytes are set in 1,552
  // of 2,500 sampled frames on `119 The Serpent Trench` (an `$E4` every four notes re-arms constantly) but in
  // only 288 of 5,999 on `103 Awakening` (an `$E4` every eight notes), and the user hears Awakening's strings
  // and Gau's theme re-attacking where a sticky flag retuned them. The gate model reproduces both.
  bool slurArmed = false;
  // The note the gate is SPENT on: the one after the armed note, which is retuned instead of attacked.
  bool slurRetune = false;
};

struct Ff6Event {
  std::uint32_t address = 0;   // ROM address of the opcode byte
  // Execution order, shared with the notes: see `Ff6Note::order` for why the address is not a substitute.
  std::uint32_t order = 0;
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  std::uint8_t operandBytes = 0;
  std::array<std::uint8_t, 3> raw{};
  const char* mnemonic = "?";
};

// =============================================================================================
// THE BSGAME-ONLY COMMANDS' TYPED RECORDS
// =============================================================================================
//
// `$F4`/`$F7`/`$F8` are one-byte BSGAME commands whose FF6 namesakes are different commands with different
// widths. They are always present in `Ff6Track::events` with their raw operands; these typed vectors exist
// so the converter can map them without re-walking the event list, and so a test can pin the operand role.
//
//   `$F4 VolumeAlt` -- VGMTrans' `EVENT_VOLUME_ALT` reads `vol & 0x7F` and calls `addExpression`. It is a
//   SECOND volume cell (the one CT's `$FD` is), not FF6's `$F4 MasterVolume`; the raw operand is kept
//   exactly as the stream carried it (the mask is the driver's, so every consumer can see both).
//   `$F7 EchoFeedback` -- one byte, signed in the driver's EFB register sense (VGMTrans reads it as
//   `int8_t`), the S-DSP echo feedback coefficient the source asked for.
//   `$F8 EchoFir` -- one byte, an INDEX into the driver's FIR filter table (that table is not located;
//   the index is what the stream carries and cannot be resolved to coefficients here).
struct Ff6VolumeAlt {
  std::int32_t tick = 0;
  std::uint32_t address = 0;
  std::uint8_t operand = 0;   // raw; the driver masks $7F when it applies it
};

struct Ff6EchoSetting {
  std::int32_t tick = 0;
  std::uint32_t address = 0;
  std::uint8_t value = 0;
};

// A pitch slide, decoded but NOT interpreted. `semitoneOperand` is the raw signed byte; no scaling is
// applied here, and both numbers are exposed so the discrepancy is inspectable per event.
struct Ff6PitchSlide {
  std::int32_t tick = 0;
  std::uint32_t address = 0;
  std::uint8_t lengthOperand = 0;
  std::int8_t semitoneOperand = 0;
  bool hardwareDisagrees = true;  // docs/49 Q-9: the mechanism is unread; constant until it is
};

// WHAT A TRACK DID, in the vocabulary the census uses, so a decode can be compared against it without
// translation. The census's words are `END`, `goto loop`, `break cycle`, `cpu jump`, `NULL`,
// `LoopEnd unbalanced`, `out of range`; each is reproduced here by the condition that produces it.
enum class Ff6TrackEnd : std::uint8_t {
  NotStarted,       // the pointer was NULL (== E)
  End,              // an end opcode ($EB-$EF, $FD-$FF)
  GotoLoop,         // $F6 reached a destination already visited: the song's loop
  BreakCycle,       // $F5 LoopBreak exhausted its count and fell through
  CpuJump,          // $FC, whose destination the GAME writes: the walk STOPPED rather than guess
  LoopEndUnbalanced,  // an $E3 with no matching $E2
  OutOfRange,       // the walk left its own track region
  BudgetExhausted,  // the event budget ran out; NOT the same as a loop
};

// One V4 LFO setting (`$C9` vibrato, `$CB` tremolo), exactly as the stream carries it. THE FIELDS ARE
// NAMED FOR WHAT A DIRECT CARTRIDGE MEASUREMENT (2026-10-19, docs/82 section 3) SHOWED EACH OPERAND DOES,
// which is NOT what this header claimed before:
//
//   * `frequencyOperand` = **operand 2 (`$C9+2`)** - the FREQUENCY knob. The driver reloads its per-voice
//     countdown `$F6C1` from it and flips the triangle each time the countdown wraps, giving
//     `f = kFf6LfoHalfClockHz / frequencyOperand` (102.63 / op2 Hz). Frequency is independent of the other
//     operand and of tempo (sweep: 5.70 Hz at op2=18 for tempo 46/70/140; 12.83 at 8, 3.21 at 32, 2.15 at 48).
//   * `amplitudeOperand` = **operand 3 (`$C9+3`), masked to 0..63 the way the driver masks it** - the
//     AMPLITUDE knob. It sets a pitch-relative p-p excursion of kFf6LfoAmpCentsPerStep cents per step
//     (34 register units ~ 36.6 cents at the corpus mode 47), NOT the rate. raw2=127 measures the same
//     p-p as raw2=63, which is where the 6-bit mask is confirmed.
//   * `delay` = operand 1, an 8-bit MUSIC-TICK count (24/48/96 -> 26/51/103 frames at 56.1 ticks/s).
//
// The old reading - operand 2 = "depth", operand 3 = "rate", both coupled through
// `increment = ((rate+1)*256/depth)` and converted with 2359.45 - was internally consistent but
// measured wrong on all three counts. docs/82 section 3.1 records the traces; tests/ff6_lfo_measured_law
// pins each law at a known fixture.
struct Ff6LfoSetting {
  std::int32_t tick = 0;
  std::uint32_t address = 0;
  std::uint8_t delay = 0;
  std::uint8_t frequencyOperand = 0;  // operand 2: f = kFf6LfoHalfClockHz / this
  std::uint8_t amplitudeOperand = 0;  // operand 3, ALREADY masked to $3F: cents p-p ~= 0.783 * this
};

struct Ff6SectionLoop {
  std::int32_t startTick = 0;
  std::int32_t endTick = 0;
  std::uint32_t targetRomAddress = 0;
  bool continuedAfter = false;
};

struct Ff6Track {
  int index = 0;
  std::uint16_t startPointer = 0;   // the raw u16 from the header (ROM-side)
  std::uint32_t startRomAddress = 0;
  std::vector<Ff6Note> notes;
  std::vector<Ff6Event> events;
  std::vector<Ff6PitchSlide> pitchSlides;
  std::vector<Ff6LfoSetting> vibrato;   // `$C9`
  std::vector<Ff6LfoSetting> tremolo;   // `$CB`

  Ff6TrackEnd end = Ff6TrackEnd::NotStarted;
  std::uint32_t endRomAddress = 0;
  std::int32_t endTick = 0;

  // The loop the track took, when it took one: the `$F6` destination it returned to.
  std::uint32_t loopRomAddress = 0;
  std::int32_t loopTick = 0;

  // THE HEADER'S SECOND POINTER SET: MEASURED, BUT ITS MEANING IS **NOT** ESTABLISHED.
  //
  // The 36-byte V4 header holds a u16 block at `header+4` and ANOTHER u16 block at `header+20`. Our reader
  // only ever read the first. The second is recorded here as a FACT and deliberately NOT named after a
  // semantic, because one was proposed and MEASURED FALSE:
  //
  //   * the two sets are IDENTICAL for 75 of the 77 songs and DIFFER for exactly TWO -- `103 Awakening`
  //     (all 8 entries) and `312 Fanatics` (tracks 6, 7, 8; the last two point at the song's END address,
  //     this format's encoding for NULL, docs/49 section 11);
  //   * **"the second set is the per-track LOOP POINT" is REFUTED.** The sequence's own `$F6` loop
  //     destination does NOT equal the second set on ANY track of ANY of the three songs measured
  //     (`scratch/ff6/loop_compare.cpp`): on `107 Edgar and Sabin` it is 7-11 bytes LATER on all eight
  //     tracks, and on `Awakening`/`Fanatics` it differs too. Whatever the second set is, it is not where the
  //     track loops to.
  //
  // So it is carried as a measured unknown: the raw u16, its window-relative address, and whether it is
  // interior to the track's span. A future round can name it; nothing may use it as a loop point until then.
  std::uint16_t headerAltPointer = 0;
  std::uint32_t headerAltRomAddress = 0;
  bool headerAltIsInterior = false;

  // The echo routing this track asks for, as the per-voice bitmaps the driver's own shadows hold.
  // `$D4`/`$D5` set and clear THIS GROUP's bit, and the group is the track's voice pair — so a track's
  // echo state is a fact about the track and not about the song. Rule E-1: a converter that emits one
  // global boolean reproduces the FF4 defect docs/31 records.
  bool echoOn = false;
  bool noiseOn = false;
  bool pitchModOn = false;

  int octaveAtEnd = kFf6OctaveStartDefault;
  int transpose = 0;
  int lastProgram = -1;
  // THE PROGRAM THE VOICE STARTS WITH, when the caller told the decode one (`Ff6DecodeOptions::
  // initialProgram`). -1 = the driver's "no program yet" state, which is every music decode and every
  // FF6 path. A V4-CT SOUND EFFECT is the measured exception: the driver's SFX start leaves the voice's
  // SRCN at 2, so a stream that never sends `$DC` still keys sample slot 2 (Mesen: effect 0x4B voice 0
  // and effect 0xFE play SRCN 2 with no `$DC` in their bytes; docs/130 section 5). The converter emits
  // this as the track's first `0xA1 ProgramChange`, which is what makes the bank play that slot.
  int initialProgram = -1;

  // True when the walk stopped because an `$FC` destination could not be resolved from the sequence.
  // THE TRACK IS INCOMPLETE AND SAYS SO; the caller must not present it as whole.
  bool stoppedOnCpuJump = false;
  bool budgetExhausted = false;
  int cpuJumpSites = 0;
  std::vector<std::uint32_t> cpuJumpDestinations;

  // CHRONO TRIGGER'S `$FA` EXITS, and the CONTINUATION the walk took when
  // `Ff6DecodeOptions::ctContinuation` was on (docs/175 WP-H). `ctExitDestinations` holds every CT `$FA
  // CpuControlledJumpV2` destination the walk passed (a runtime address, recorded whether or not the branch
  // is taken -- the condition is a GAME-CPU value). When an exit lands exactly on the byte after this
  // track's `$F6` back-edge, the walk CONTINUES there instead of ending the track:
  // `ctContinuationRomAddress` is that byte and `ctLoopEndTick` is the `$F6`'s tick -- the game's loop end,
  // which must stay the loop end even though the track's last decoded event is now in the coda.
  std::vector<std::uint32_t> ctExitDestinations;
  std::uint32_t ctContinuationRomAddress = 0;
  std::int32_t ctLoopEndTick = -1;
  // Multi-section / multi-loop metadata for songs whose tracks continue past an interior `$F6`
  // loop via a CPU-controlled jump (`$FC` in FF6, `$FA` in Chrono Trigger).
  std::vector<Ff6SectionLoop> sectionLoops;
  std::vector<std::uint32_t> ff6ExitDestinations;
  std::vector<std::int32_t> continuationTicks;

  // CHRONO TRIGGER'S PERCUSSION MODE, as it stands at the end of the track. CT's `$FB`/`$FC` switch
  // the driver's percussion interpretation on and off (VGMTrans' AKAOSNES_V4_CT map; FF6 has no such
  // pair -- its `$FB` is IgnoreMasterVolume and its `$FC` is CpuControlledJump). While it is on, a
  // note's key selects an entry of the driver's percussion table rather than a pitch on the current
  // sample, so the notes are EVENTS and their `key` is not a pitch. The model carries that as
  // `Track::voiceKind = Percussion`; the percussion TABLE itself is the "instrument definition" the
  // user said they would write later, so this round records the mode and does not invent a mapping.
  //
  // BSGAME's `$FB`/`$FC` are the SAME PAIR (VGMTrans' BSGAME map) and set this same flag, so the
  // converter's measured CT percussion path is reused for RD rather than a second one being written.
  bool percussion = false;

  // ---- BSGAME-ONLY FACTS -------------------------------------------------------------------------
  //
  // These are filled only when the song's variant is BsGame; every FF6/CT track leaves them at their
  // defaults, so their decodes are byte-identical. The EVENTS themselves are always in `events` (with
  // `raw` operands) -- these are the typed/last-value form the converter and the writer want, kept here
  // so neither has to re-walk the event list to find one command's sites.

  // `$F4 VolumeAlt` sites, in track order.
  std::vector<Ff6VolumeAlt> altVolume;
  // `$F7 EchoFeedback` / `$F8 EchoFir` sites, in track order.
  std::vector<Ff6EchoSetting> echoFeedback;
  std::vector<Ff6EchoSetting> echoFir;
  // The LAST value each of the three one-byte echo/volume commands left in the driver's shadow, at the
  // end of the track; -1 = the track issued none (which for `$F4` means "the `$C4` volume is the whole
  // volume", and for `$F7`/`$F8` means the song never named a feedback/FIR).
  int lastAltVolume = -1;
  int lastEchoFeedback = -1;
  int lastEchoFir = -1;

  // `$F9 CpuControlledSetValue` sites. The value is CPU/MEMORY state the sequence does not branch on;
  // the sites are counted here (and present in `events`) purely so a report can say what was seen.
  int cpuSetValueSites = 0;
};

struct Ff6Tables {
  // Where each table was FOUND in the ROM, and whether the read succeeded. `fromRom` false means the
  // documented copy was used, which is a fact a caller must be able to see.
  std::uint32_t noteLadderRomAddress = 0;
  std::uint32_t commandLengthRomAddress = 0;
  bool noteLadderFromRom = false;
  bool commandLengthsFromRom = false;

  std::vector<std::uint8_t> noteLengths;     // 14 entries, always populated
  std::vector<std::uint8_t> commandLengths;  // 60 entries for $C4..$FF, always populated
  std::vector<std::uint16_t> pitchTable;     // 12 entries, always populated
};

struct Ff6Song {
  // WHICH V4 DRIVER THIS SONG CAME FROM. FF6's by default; the decoder sets it from the variant it
  // was asked for, and the converter reads it to pick the tempo law and the four CT command
  // meanings. One field, because it is a property of the song the decode established -- not of an
  // option the converter happens to be handed.
  Ff6Variant variant = Ff6Variant::FinalFantasy6;
  // The ROM-side view, so a caller can say which song it holds without also holding the table.
  const Ff6RomSong* entry = nullptr;
  // THE DECODER'S EXECUTION COUNTER, one per song and shared by notes and commands, so a track's items can
  // be ordered as the driver reaches them rather than by their ROM address (see `Ff6Note::order`).
  std::uint32_t executionOrder = 0;
  std::string title;
  std::uint32_t romHeader = 0;
  std::uint32_t romTrackRegion = 0;
  // The WINDOW IS 32-BIT: it is 0x080000 or 0x090000, which does not fit a u16, while the header's `D`
  // and `E` are relative to it and do. Getting this width wrong truncates every ROM address in the song
  // to its low 16 bits, which lands inside the ROM at a plausible-looking but unrelated offset.
  std::uint32_t window = 0;
  std::uint16_t trackRegionAddr = 0;
  std::uint16_t endAddr = 0;
  std::uint16_t span = 0;

  // The V4 header's own fields, read from the ROM rather than recomputed.
  std::uint16_t headerBase = 0;
  std::uint16_t headerEnd = 0;
  std::array<std::uint16_t, kFf6TrackCount> headerTrackPointers{};

  std::vector<Ff6Track> tracks;

  Ff6Tables tables;

  // The samples this song actually names, ascending and de-duplicated: the `$DC` operands the walk saw.
  // THIS IS WHAT THE MAPPING MODAL LISTS, and it is per song because a song uses a subset of the library.
  std::vector<int> sampleIds;

  // `$F0` operands in stream order. The LAST one is the song's tempo (the driver stores one tempo per
  // song and every track reads it), and the count is reported because a song with several tempo writes
  // is a song whose early sections the single-period header cannot reproduce.
  std::vector<int> tempoOperands;
  int tempoOperand = 0;            // 0 when the stream carried none
  int tempoChangeCount = 0;

  // ADSR values the stream writes, in the driver's own widths (docs/50 Rule A-1). GAIN is absent BY
  // CONSTRUCTION and `Ff6Song::gainSeen` is always false — it exists so a test can assert the absence
  // rather than trust a comment.
  int adsrWrites = 0;
  bool gainSeen = false;
  int cpuJumpSites = 0;

  std::size_t noteCount = 0;
  std::size_t restCount = 0;
  std::size_t tieCount = 0;
  std::int32_t maxTicks = 0;

  // opcode -> times seen, over every track. This is the census the conversion policy is written from,
  // and it is the decoder's own independent count rather than a second walker's.
  std::map<int, std::size_t> commandCounts;

  // ---- BSGAME SONG-LEVEL FACTS (zero/-1 for FF6 and CT, i.e. no change to their decodes) ----------
  //
  // The driver's echo/volume shadows are per song, so the LAST value each one-byte command left across
  // the whole decode is a song fact, not only a track fact. `-1` = "the stream never named it".
  int lastAltVolume = -1;
  int lastEchoFeedback = -1;
  int lastEchoFir = -1;
  // `$F9 CpuControlledSetValue` sites over the song; `$FA CpuControlledJumpV2` sites are counted in the
  // existing `cpuJumpSites` (they are the BSGAME form of the same CPU-controlled branch).
  int cpuSetValueSites = 0;

  // TRUE WHEN EVERY TRACK REACHED A TERMINATOR. False for the four songs docs/49 section 11 records as
  // unable to termininate, and the caller must present a false here as a LIMITATION rather than an error.
  bool complete = false;
  std::size_t tracksNotTerminated = 0;

  std::vector<std::string> diagnostics;
};

// --- the input image -------------------------------------------------------------------------

// AN ARAM IMAGE ASSEMBLED FROM THE ROM. `bytes` is 64 KiB of address space; the driver image is at
// `$0200` and the song at `$1C24`, exactly as the driver's own init routine lays them out.
struct Ff6AramImage {
  std::vector<std::uint8_t> bytes;
  // ROM address -> ARAM address for anything belonging to THIS song: `aram = rom - delta`.
  std::int32_t delta = 0;
};

// Build the image for one song from the ROM. Fails rather than assembling something partial: a song
// whose track region runs past the end of the ROM, or whose header does not sit where the table says,
// is an error the caller must see.
//
// `driverRomBase` IS WHERE THIS IMAGE'S COPY OF THE DRIVER SITS, and it is a parameter for the reason the
// whole round exists: the FF6 cartridge's own address (0x050710) is a fact about ONE cartridge. A caller
// that has FOUND the driver in its image passes the address it found; `kFf6DriverBaseUnknown` says the
// driver's ROM copy was not located, and then the copy is skipped and the documented tables are used.
[[nodiscard]] base::Result<Ff6AramImage> buildFf6AramImage(
    std::span<const std::uint8_t> rom, const Ff6RomSong& song,
    std::uint32_t driverRomBase = kFf6DriverRomBase,
    Ff6Variant variant = Ff6Variant::FinalFantasy6);

// THE SONG-REGION VALIDITY RULE, in one function so the decode and any test state it the same way.
//
// Returns an EMPTY string when `song`'s track region is a region a V4 song can have, and otherwise one
// sentence naming why it cannot be one. `decodeFf6RomSong` refuses such a header with `CorruptHeader`
// and this sentence BEFORE it copies a byte -- the rule exists because the old copy was an out-of-bounds
// write for exactly the shapes below (see the constants' comment for the measurements).
//
// `driverRomBase` is the located driver image (pass what the probe found); `kFf6DriverBaseUnknown` skips
// the driver-overlap test, which is what the `.spc`/ARAM route does -- there the song region's address is
// an ARAM address validated by `validateV4Song`, not a ROM range.
[[nodiscard]] std::string ff6RomSongRegionProblem(
    const Ff6RomSong& song, std::uint32_t driverRomBase = kFf6DriverBaseUnknown,
    Ff6Variant variant = Ff6Variant::FinalFantasy6);

// --- decoding --------------------------------------------------------------------------------

struct Ff6DecodeOptions {
  // An event budget per track. A desynchronised walk can run away, and a bound turned into a recorded
  // `BudgetExhausted` is honest where an unbounded one is a hang. Zero means "the default".
  std::size_t maxEventsPerTrack = 0;
  // Which CPU-controlled branch to take:
  // 0 = stop on first $FC and report (default / legacy)
  // 1 = fall through $FC (do not take jump; loops Tier 1)
  // 2 = take first $FC gate (branches into Tier 2)
  // 3 = take first and second $FC gate (branches into Tier 3)
  int cpuJumpBranch = 0;
  // TAKE CHRONO TRIGGER'S CAPTURED GAME-EXIT CONTINUATION (docs/175 WP-H, the "bridge and ending"). MEASURED
  // on `102 Chrono Trigger`: every track's `$F6 Goto` is the song loop, and a CT `$FA CpuControlledJumpV2`
  // names the byte immediately AFTER that `$F6` -- the game's own exit into the continuation. With this on,
  // the walk keeps the loop metadata, decodes the coda that the exit lands on (appending it after the loop
  // body) and records where the game's loop ends (`Ff6Track::ctLoopEndTick`), so playback can loop the
  // game's range and still reach the ending when it plays straight through. OFF by default: only
  // `decodeFf6AramSongToFf7` turns it on for a CT snapshot, so ROM decodes, FF6/BSGAME and every existing
  // caller are byte-identical.
  bool ctContinuation = false;
  // TAKE FF6'S CAPTURED `$FC CpuControlledJump` TIER CONTINUATIONS: fall through `$FC` (recording
  // its destination) and when the current tier reaches its `$F6` loop back-edge, record the loop in
  // `sectionLoops` and continue into the recorded `$FC` destination rather than stopping early.
  bool ff6Continuation = false;
  // THE SRCN A VOICE STARTS WITH, before its stream's first `$DC`. 0 (the default) means "the driver has
  // no program yet": `Ff6Track::lastProgram` and `initialProgram` stay -1 and every music decode is
  // byte-identical. A positive value is the CT SOUND-EFFECT law -- the SFX start leaves SRCN at 2
  // (measured from Mesen; docs/130 section 5), so effects 0x4B/0x88/0xFE start on sample slot 2 even
  // though their bytes carry no `$DC` at all. The decoder records it on each started track and the
  // converter emits it as that track's first `0xA1 ProgramChange`.
  int initialProgram = 0;
  // WHICH V4 DRIVER THE BYTES CAME FROM. FF6's by default; a Chrono Trigger song needs this to be
  // `ChronoTrigger`, which selects CT's command-length table and CT's four command meanings, and a
  // Radical Dreamers song needs `BsGame`, which selects the BSGAME table, the BSGAME seven commands and
  // BSGAME's `$E8` one-time-duration handling. The decoder records the variant on the `Ff6Song` it
  // returns, so the converter cannot be handed the wrong law separately from the song.
  Ff6Variant variant = Ff6Variant::FinalFantasy6;
};

// Decode one song from the ROM. The driver's own tables are read from the cartridge's copy when one has
// been located, and the documented values are used when it has not -- see `driverRomBase` above.
[[nodiscard]] base::Result<Ff6Song> decodeFf6RomSong(std::span<const std::uint8_t> rom,
                                                    const Ff6RomSong& song,
                                                    const Ff6DecodeOptions& options = {},
                                                    std::uint32_t driverRomBase = kFf6DriverRomBase);

// --- helpers exposed for tests ---------------------------------------------------------------

// True when `opcode` is a command ($C4..$FF).
[[nodiscard]] constexpr bool ff6IsCommand(std::uint8_t opcode) noexcept {
  return opcode >= kFf6FirstCommand;
}

// The tick count the ladder gives a note of this length index.
[[nodiscard]] int ff6LengthForIndex(std::span<const std::uint8_t> ladder, int index) noexcept;

}  // namespace akseq::codec::snes
