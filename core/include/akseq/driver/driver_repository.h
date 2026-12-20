// Akao Sequencer — the PORTABLE DRIVER & SOUND LIBRARY REPOSITORY (v1).
//
// In 8Cetra, drivers and sound libraries live relative to the executable in `library/` to ensure full
// portability across systems and prevent confusing "please locate base PSF" export errors.
#pragma once

#include "akseq/base/error.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::driver {

// Root folder for the library repository. Resolves `library/` relative to the running binary or working dir.
[[nodiscard]] std::filesystem::path libraryRootPath();

// Folder where extracted executable drivers live: `<root>/library/drivers/<driverId>/`
[[nodiscard]] std::filesystem::path driverDirectory(std::string_view driverId);

// Folder where sound bank instruments and samples live: `<root>/library/banks/<gameId>/`
[[nodiscard]] std::filesystem::path soundBankDirectory(std::string_view gameId);

// Folder where centralized audio samples (noise, kick, etc.) live: `<root>/library/samples/`
[[nodiscard]] std::filesystem::path sampleDirectory();

// Resolves a specific sample file under `<root>/library/samples/<name>` if it exists.
[[nodiscard]] std::filesystem::path samplePath(std::string_view name);

// Checks if an executable driver engine is already stored locally for this driver.
[[nodiscard]] bool hasDriverEngine(std::string_view driverId);

// Checks if a local cache (driver engine or sound bank) has been saved locally for this game/driver.
[[nodiscard]] bool hasGameCache(std::string_view gameId);

// Removes the local cached library / driver for `gameId` so it can be cleanly re-extracted/re-saved.
// Deletes `<root>/library/drivers/<gameId>/` and `<root>/library/banks/<gameId>/`.
[[nodiscard]] bool clearGameCache(std::string_view gameId);

// Resolves a stored driver container/engine file path if one exists under `library/drivers/<driverId>/`.
[[nodiscard]] std::filesystem::path driverEnginePath(std::string_view driverId);

// Reads the raw driver engine bytes for `driverId` (e.g. from `<root>/library/drivers/<driverId>/driver.bin`).
[[nodiscard]] base::Result<std::vector<std::uint8_t>> loadDriverEngine(std::string_view driverId);

// Passively stores / updates the extracted driver engine for `driverId`.
[[nodiscard]] bool storeDriverEngine(std::string_view driverId, std::span<const std::uint8_t> bytes);

// Stores / updates sound bank data or metadata for `gameId` in `library/banks/<gameId>/`.
[[nodiscard]] bool storeSoundBank(std::string_view gameId, std::span<const std::uint8_t> data,
                                  std::string_view filename = "bank.bin");

// Checks whether an output driver is unlocked (ready for playback/export without needing user prompts).
// A driver is unlocked if:
//   - It requires no base (e.g. IT, N64 sequence export); OR
//   - It has embedded reference data (e.g. SNES supplied reference base); OR
//   - It has a driver engine stored in `library/drivers/<driverId>/`.
[[nodiscard]] bool isDriverUnlocked(std::string_view driverId);

// Human-readable requirement explanation when a driver is locked (e.g. "Requires FF8 driver (open an FF8 PSF)").
[[nodiscard]] std::string driverRequirementDescription(std::string_view driverId);

// True when the output driver is a read-only / playback-only target: this build registers no native
// writer for it, so it can never encode a file. The UI hides its native PSF/SPC/IT tab and states
// read-only in Song Info and the driver information surfaces.
[[nodiscard]] bool driverIsReadOnly(std::string_view driverId);

}  // namespace akseq::driver
