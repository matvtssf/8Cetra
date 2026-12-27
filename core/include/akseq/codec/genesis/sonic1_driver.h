#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::genesis {

// Result of running Sonic 1's own SMPS 68k sound driver.
struct Sonic1DriverRunReport {
  int updates = 0;
  int fmRegisterWrites = 0;
  int psgRegisterWrites = 0;
  int dacTriggers = 0;
  int dacSamples = 0;
  int pwmTriggers = 0;
  int pwmSamples = 0;
  bool looped = false;
  bool ended = false;
  int loopStartSample = 0;
  int loopEndSample = 0;
  int updatesPerSecond = 60;
  int capturedSamples = 0;
  bool completed = false;
};

// Execute the unmodified M68K sound driver code in the Sonic 1 ROM at its
// native entry points (StopAllSound at 0x7259E, UpdateMusic at 0x71B4C),
// seeding only the hardware it expects: 64 KiB work RAM, YM2612 latch/data
// ports and the SN76489 data port.  The original code decides notes, voices,
// tempo, loops and register writes; no VGM input is involved.
//
// The resulting hardware write trace is then fed to the same register-capture
// pipeline the VGM reader uses, producing the ordinary ImportedSong/hub model
// so the editor can display and render what the ROM driver did.
//
// `soundId` is the game's own queue byte: 0x81..0x93 music, 0xA0..0xCF SFX
// and 0xD0..0xDF special SFX.  0x80 is silence.
[[nodiscard]] base::Result<driver::ImportedSong> importSonic1DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    Sonic1DriverRunReport* report = nullptr);

// The 19 music ids (0x81..0x93) in ROM pointer-table order, or the 49
// sound-effect ids (48 ordinary 0xA0..0xCF plus special 0xD0).  These are the
// game's real sound-test ranges, not a hand-written Sonic-1-only whitelist.
[[nodiscard]] std::vector<int> sonic1DriverMusicIds();
[[nodiscard]] std::vector<int> sonic1DriverSfxIds();

}  // namespace akseq::codec::genesis
