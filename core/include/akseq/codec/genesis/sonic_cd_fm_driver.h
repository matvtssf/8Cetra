#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::genesis {

struct SonicCdFmRunReport {
  int updates = 0;
  int ymRegisterWrites = 0;
  int tracks = 0;
  int patches = 0;
  int notes = 0;
  bool completed = false;
  bool activity = false;
  bool ended = false;
  int capturedSamples = 0;
};

// Sonic CD's main-CPU programs carry the game's SMPS FM sound-effect driver
// as a Z80 image built into a 68000 program file (MDINIT.MMD on the supplied
// disc).  The driver is located through its own load sequence and must start
// with the original DI/DI/IM1 prologue.
[[nodiscard]] bool isSonicCdFmMmd(std::span<const std::uint8_t> mmd) noexcept;

// The non-blank FM sound-effect ids (90h..DFh minus the empty rows in this
// driver image).  The supplied disc has 78: A9h and ABh are immediate-stop
// placeholders.
[[nodiscard]] std::vector<int> sonicCdFmSfxIds(std::span<const std::uint8_t> mmd);

// Execute the literal SMPS FM Z80 driver embedded in the MDINIT.MMD program
// image, inject the game's sound id into its queue and import its YM2612
// register traffic.  Every used FM channel becomes a normal sequence track,
// carrying the driver's own notes, pitch bends and patch rows.
[[nodiscard]] base::Result<driver::ImportedSong> importSonicCdFmSound(
    std::span<const std::uint8_t> mmd, int soundId, double maxSeconds = 4.0,
    SonicCdFmRunReport* report = nullptr);

}  // namespace akseq::codec::genesis
