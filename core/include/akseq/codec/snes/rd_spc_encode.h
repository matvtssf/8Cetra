// Akao Sequencer — the RADICAL DREAMERS (AKAO SNES V4 **BSGAME**) `.spc` output driver.
//
// =============================================================================================
// WHY THIS EXISTS, AND WHY IT IS A THIN LAYER OVER THE V4 WRITER
// =============================================================================================
//
// The user's rule for every SNES output driver is `snes_spc.h`'s: an exported `.spc` is the USER'S OWN
// UNEDITED SNAPSHOT with the song's bytes replaced, so the file runs the game's own unmodified driver.
// Radical Dreamers runs an AKAO SNES V4 variant that VGMTrans calls `AKAO_SNES_V4_BSGAME`: the same note
// ladder, the same 14-value duration table (divisor 14, index 12 = tie / 13 = rest), the same `$C4-$F3`
// commands, but different static-table positions, a different song location and seven different
// `$F4-$FF` commands (docs/137; `akako`-free references: `akao_snes_v4.h`'s BsGame block).
//
// THE PRECEDENT IS `ct` (docs/94 §6E): a new V4 game target is NOT a second encoder — it is the shared,
// variant-aware `exportFf6Spc` bound to `Ff6Variant::BsGame`, with the variant guard REQUIREd so a base of
// the wrong game is refused by name instead of booting another driver and misreading its command
// lengths. `exportRdSpc` below is therefore the ct-shaped entry point: it validates the base as RD's own
// snapshot with the structural probe in this file, sets the required variant, calls the shared encoder,
// and then adds the RD-specific provenance/report lines (base tables, instrument pages, region rule,
// start-state and sample trade) that the shared encoder cannot know.
//
// =============================================================================================
// THE ARAM LAYOUT THIS FILE MEASURED (all 24 `RDSNES/*.spc` snapshots, 2026-10-24)
// =============================================================================================
//
//   ARAM $0200   the driver's load base (`kFf6DriverAramBase`); its four tables are at
//                $1864 command lengths (driver+$1664, == VGMTrans' BSGAME_VCMD_LEN_TABLE byte for byte),
//                $17EC command-handler addresses, $1FF5 the shared 12-word V4 pitch table and
//                $203B the shared 14-byte V4 note ladder. The driver's own sequence-init block
//                (`e5 00 24 c4 00 e5 01 24 c4 01 e8 24 8d 24 9a 00 da 00`) is at ARAM $0E14.
//   ARAM $2200   the S-DSP sample directory page (DSP register `$5D` = $22 in all 24): 64 entries of
//                4 bytes — START at +0, LOOP at +2.
//   ARAM $2300   the per-slot tuning page (the driver's instrument loader at $1D33 names it).
//   ARAM $2380   the per-program envelope page (u16 pairs; $FFE0 for the used slots).
//   ARAM $2400   the song's 36-byte V4 header {D, E, eight pointers, second pointer set}.
//   ARAM $2424   the track region the driver's init immediate relocates to ((ptr - D) + $2424).
//
// THE REGION CAPACITY RULE IS THE DIR, NOT AN `$FF` FILL SCAN (see `rdSpcSongRegionCapacity`): RD
// captures leave other data after the base song and the first non-`$FF` byte after E is routinely not the
// sample bank, so the only boundary the writer may not cross is the first USED sample start above the
// region. MEASURED 24/24: first used START $3F00 -> capacity $3F00 - $2424 = 6,876 bytes.
//
// =============================================================================================
// THE SONG START IS THE DRIVER'S OWN RELOAD PATH (reported by the shared encoder's BsGame branch)
// =============================================================================================
//
// A `.spc` resumes the SPC700 at the captured PC; the RD captures sit mid-song ($1760 in nine of the 24,
// other driver sites in the rest), so the writer redirects the container's PC to ARAM `$0D4C`, the CALL
// site of the driver's own song-load routine (`$0DE2`). That routine clears the per-track state, copies
// the exported header's sixteen pointer bytes from `$2403 + dp $C2` into `dp $02..$11`, sets
// `dp $00/$01 = $2424 - D`, relocates each non-NULL pointer and clears its runtime cells; it returns to
// `$0D4F`, the start tail, which writes the song's start parameters, resets `SP` and jumps to the main
// loop `$02A5`. The start STATE this writer forces is in `exportFf6Spc`'s BsGame branch (dp `$C2`,
// dp `$C4/$C5`, and the DSP KON/KOFF registers, which the container restores); this file only reports it.
//
// THE END OPCODE IS `$EC`, not FF6's `$EB`: the corpus's only track terminator is `$EC` (32 sites);
// `$EB/$ED/$EE/$EF/$FF` occur zero times.
#pragma once

#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/snes_spc.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::snes {

// WHERE THE RD DRIVER AND ITS SONG LIVE IN ARAM. These are the measured numbers the probe checks; the
// driver-RELATIVE table offsets come from `akao_snes_v4.h`'s BsGame block so this file cannot disagree
// with the decoder/probe about where a table is.
inline constexpr std::uint16_t kRdDriverAramBase = kFf6DriverAramBase;               // $0200
inline constexpr std::uint16_t kRdCommandLengthsAram =
    static_cast<std::uint16_t>(kRdDriverAramBase + kBsGameCommandLengthsInDriver);     // $1864
inline constexpr std::uint16_t kRdCommandAddressesAram =
    static_cast<std::uint16_t>(kRdDriverAramBase + kBsGameCommandAddressesInDriver);   // $17EC
inline constexpr std::uint16_t kRdPitchTableAram =
    static_cast<std::uint16_t>(kRdDriverAramBase + kBsGamePitchTableInDriver);         // $1FF5
inline constexpr std::uint16_t kRdNoteLadderAram =
    static_cast<std::uint16_t>(kRdDriverAramBase + kBsGameNoteLadderInDriver);         // $203B
inline constexpr std::uint16_t kRdSongHeaderAram = kBsGameSongHeaderAram;             // $2400
inline constexpr std::uint16_t kRdSongRegionAram = kBsGameSongAramBase;               // $2424
// The driver's own sequence-init block, at ARAM $0E14: `mov a,$2400 / mov dp $00,a / ... /
// mov a,#$24 / mov y,#$24 / subw ya,dp $00 / movw dp $00,ya`. Located by its bytes rather than trusted
// at the address, so a revision that moves the loader is refused by name.
inline constexpr std::uint16_t kRdSequenceInitAram = 0x0E14;
inline constexpr std::array<std::uint8_t, 17> kRdSequenceInitBytes = {
    0xE5, 0x00, 0x24, 0xC4, 0x00, 0xE5, 0x01, 0x24, 0xC4, 0x01, 0xE8, 0x24, 0x8D, 0x24, 0x9A, 0x00, 0xDA};
// The per-song instrument pages the driver's instrument loader (ARAM $1D33) names; the writer KEEPS them
// byte-identical and the report says so. Not checked for content here: they are the capture's data, and a
// same-game export must not rewrite them.
inline constexpr std::uint16_t kRdTuningPageAram = 0x2300;
inline constexpr std::uint16_t kRdEnvelopePageAram = 0x2380;
// The RD corpus's own track terminator (the shared encoder's BsGame branch emits it).
inline constexpr std::uint8_t kRdEndOpcode = 0xEC;
// The S-DSP's DIR page register and its table size: 64 four-byte entries fit the 256-byte page slot.
inline constexpr std::uint8_t kRdDirPageDsp = 0x5D;
inline constexpr int kRdDirSlots = 64;

// THE BSGAME COMMAND-WIDTH TABLE, as the writer's own operand table: `widths[opcode - 0xC4]` is the
// number of operand BYTES the driver's dispatcher consumes for that opcode (VGMTrans'
// `BSGAME_VCMD_LEN_TABLE`, verified byte-identical to the driver's ARAM $1864 in 24/24 snapshots).
// A NULL span would mean this build has no BSGAME table (it always has: `akao_snes_v4.cpp`).
[[nodiscard]] std::span<const std::uint8_t> rdSpcCommandWidths() noexcept;
// The BSGAME command's own name ("VolumeAlt", "PercussionOn", ...), or "?" below $C4. Used by the
// diagnostics and by the fixture-free table test so a dropped command is always named.
[[nodiscard]] const char* rdSpcCommandName(std::uint8_t opcode) noexcept;

// WHAT THE STRUCTURAL PROBE FOUND IN A BASE SNAPSHOT, reported as facts: a foreign snapshot names which
// test failed, and a good one reports every address the writer/report uses.
struct RdSpcProbe {
  bool isRd = false;
  std::uint16_t driverAramBase = 0;
  std::uint16_t commandLengthsAram = 0;
  std::uint16_t commandAddressesAram = 0;
  std::uint16_t pitchTableAram = 0;
  std::uint16_t noteLadderAram = 0;
  std::uint16_t songHeaderAram = 0;
  std::uint16_t songRegionAram = 0;
  // The V4 header's fields, read from the snapshot's own $2400.
  std::uint16_t trackRegionAddr = 0;  // D (window-relative)
  std::uint16_t endAddr = 0;          // E (window-relative)
  std::uint16_t span = 0;             // (E - D) mod 0x10000
  std::array<std::uint16_t, kFf6TrackCount> trackPointers{};
  int tracksPresent = 0;
  // The sample-directory boundary and the resulting writable capacity.
  std::uint16_t dirPage = 0;
  std::uint16_t firstSampleStart = 0;
  std::uint32_t capacity = 0;
  std::string reason;
};

// Find the BSGAME driver and the loaded song's header in a snapshot's ARAM, and measure the song region.
// Never touches a file: the caller has already parsed the `.spc` into `SpcSnapshot`. A non-RD image comes
// back with `isRd == false` and a reason naming the test that failed.
[[nodiscard]] RdSpcProbe probeRdSpc(const SpcSnapshot& snapshot);

// THE WRITABLE SONG-REGION CAPACITY, in bytes, from the S-DSP directory alone. `dirPage` is the value of
// the DIR register ($5D, the table's page); `regionStart` is ARAM $2424 for RD. The limit is the smallest
// used DIR entry START above `regionStart` (START = the entry's first u16; the second is the LOOP point
// and is NOT a boundary). With no used start above the region, everything to the end of ARAM is free.
[[nodiscard]] std::uint32_t rdSpcSongRegionCapacityBytes(
    std::span<const std::uint8_t> aram, std::uint8_t dirPage, std::uint16_t regionStart) noexcept;
// The same rule against a parsed snapshot/probe (0 when the probe is not an RD image).
[[nodiscard]] std::uint32_t rdSpcSongRegionCapacity(const SpcSnapshot& snapshot,
                                                    const RdSpcProbe& probe) noexcept;

}  // namespace akseq::codec::snes
