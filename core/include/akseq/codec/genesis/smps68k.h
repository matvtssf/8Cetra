#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

// Sonic the Hedgehog 1 (Rev00/01)'s SMPS 68k Type 1b sound driver.
// This increment covers its 48 ordinary + 1 special sound effects.  The same
// pointer tables also hold the 19 music songs; ROM music is intentionally a
// later increment so a scanned SFX is never confused with a misparsed song.
struct Sonic1SfxEntry {
  int index = 0;                // 0..47 ordinary, 48 special
  std::string title;
  std::uint32_t address = 0;
  int tracks = 0;               // track headers in the SFX block
  int fmTracks = 0;
  int psgTracks = 0;
  int notes = 0;
  int durationTicks = 0;        // source duration ticks (60 Hz; player maps x4 to our 240 Hz model)
  bool valid = false;
};

[[nodiscard]] bool isSonic1Rom(std::span<const std::uint8_t> rom) noexcept;

// The scan is a pure function of ROM bytes.  An invalid/unwalkable stream is
// kept as a row with valid=false and a report-able place, never silently
// dropped from the list.
[[nodiscard]] std::vector<Sonic1SfxEntry> scanSonic1Sfx(std::span<const std::uint8_t> rom);

// Decode the indexed SFX into the normal hub-shaped ImportedSong: FM notes
// use the SFX's own 25-byte SMPS voice table, PSG notes use tone/noise rows,
// and the raw SFX tick (one driver tick = 1/60 s) maps to 4 AKAO ticks at the
// same 240 ticks/s the VGM importer uses.
[[nodiscard]] base::Result<driver::ImportedSong> importSonic1Sfx(
    std::span<const std::uint8_t> rom, int index);

}  // namespace akseq::codec::genesis
