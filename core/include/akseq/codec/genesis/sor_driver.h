#pragma once

#include "akseq/base/error.h"
#include "akseq/driver/driver.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace akseq::codec::genesis {

// Streets of Rage 1-3 / Bare Knuckle 1-3 Mega Drive ROMs each carry their own
// 68000 sound driver.  These loaders execute the unmodified driver and its
// tables from the ROM; VGM files are never consulted.
enum class SorGame : std::uint8_t {
  Sor1 = 1,
  Sor2 = 2,
  Sor3 = 3,
};

struct SorDriverRunReport {
  SorGame game = SorGame::Sor1;
  int updates = 0;
  int fmRegisterWrites = 0;
  int psgRegisterWrites = 0;
  int dacTriggers = 0;
  int dacSamples = 0;
  int dacRegisterWrites = 0;
  int pcmTriggers = 0;
  bool looped = false;
  bool ended = false;
  int loopStartSample = 0;
  int loopEndSample = 0;
  int capturedSamples = 0;
  int lfoEvents = 0;
  bool completed = false;
};

[[nodiscard]] std::optional<SorGame> detectSorGame(std::span<const std::uint8_t> rom);

[[nodiscard]] std::vector<int> sorDriverMusicIds(SorGame game);
[[nodiscard]] std::vector<int> sorDriverSfxIds(SorGame game);

// Execute the game's own driver for one of its sound-test IDs.  `maxSeconds`
// is the listen/detection budget (300 s for music, 4 s for SFX from the UI).
[[nodiscard]] base::Result<driver::ImportedSong> importSorDriverSound(
    std::span<const std::uint8_t> rom, SorGame game, int soundId,
    double maxSeconds = 4.0, SorDriverRunReport* report = nullptr);

// The individual game helpers keep the UI dispatch explicit and testable.
[[nodiscard]] bool isSor1Rom(std::span<const std::uint8_t> rom);
[[nodiscard]] bool isSor2Rom(std::span<const std::uint8_t> rom);
[[nodiscard]] bool isSor3Rom(std::span<const std::uint8_t> rom);
[[nodiscard]] base::Result<driver::ImportedSong> importSor1DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    SorDriverRunReport* report = nullptr);
[[nodiscard]] base::Result<driver::ImportedSong> importSor2DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    SorDriverRunReport* report = nullptr);
[[nodiscard]] base::Result<driver::ImportedSong> importSor3DriverSound(
    std::span<const std::uint8_t> rom, int soundId, double maxSeconds = 4.0,
    SorDriverRunReport* report = nullptr);

}  // namespace akseq::codec::genesis
