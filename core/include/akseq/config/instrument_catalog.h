// Akao Sequencer -- where the per-game instrument catalogues live, and how they are found.
//
// WHY THIS EXISTS. An instrument catalogue (names, General MIDI numbers, the drum flag, the sample
// library's measured metadata) is PER-GAME data, because a game's sample numbering is a property of its
// own bank. Until this module existed every reader opened a hard-coded path relative to the process
// working directory -- `FF7PSF/instruments.json`, `FF4SNES/names.json`, `FF5SNES/sample_library.json`,
// `CTSNES/sample_library.json` -- which meant the definitions only existed inside this working tree.
// The portable package carries no game directories by design (dossier D9: no third-party content ships),
// so a tester with their own PSF/ROM set got every instrument unnamed: measured on the packaged build,
// `[0] 000 Program 0` instead of `[0] 000 Sine Wave Mid`.
//
// The definitions now live in ONE folder inside the portable library repository -- `library/banks/` --
// with the file named by the game id the input detector itself emits (`config/driver.h`, `codec/snes/akao_snes_import_driver.h`, and the PSX input
// drivers). The app never looks at the user's file name to decide which catalogue applies: it detects
// the game from the file's CONTENT, then asks this module for that game's catalogue.
//
// SEARCH ORDER (the first existing file wins):
//   1. `$AKSEQ_INSTRUMENT_DIR` -- a semicolon-separated list, for a check or a user override.
//   2. Directories registered by the caller (`setInstrumentCatalogSearchDirs`). The Qt shell registers
//      `<dir>/library/banks` for the executable's own directory and its parents, so a portable copy
//      finds the definitions shipped beside `8Cetra.exe` no matter what the current directory is.
//   3. `<working directory>/library/banks` and the same under each parent -- development runs,
//      `ctest` (whose working directory is the build tree), and the command-line tools. The old top-level
//      `<working directory>/instruments` is still tried after it for checkouts from before the 2026-11-13
//      move (the top-level `instruments/` folder is no longer shipped or packaged).
//   4. The pre-migration locations (`FF7PSF/instruments.json`, `FF5SNES/sample_library.json`, ...), so
//      an older checkout or a user's existing files keep working after the move.
//
// A MISS IS A NORMAL ANSWER. An empty path means "no catalogue for this game", and every caller already
// has a placeholder fallback. Nothing invents a name, and one game's list is never applied to another
// game's data: the file name is the detected game id, and the detector is content-based.
//
// THREADING. The registered directories are set once at startup, before any song is opened and before
// the audio thread can ask for a bank. No locking is provided or needed for that contract.

#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::config {

// Directories tried before the working-directory walk. The caller registers them in priority order.
void setInstrumentCatalogSearchDirs(std::vector<std::filesystem::path> dirs);

// What the caller registered, in order (empty until set).
[[nodiscard]] std::vector<std::filesystem::path> instrumentCatalogSearchDirs();

// The first existing `<game>.<kind>.json` in the search order, or an empty path when none exists.
//
// `game` is a detected game id from this build's drivers ("ff7", "ff4", "ff5", "ff6", "ct", "ff6psx",
// "ctpsx", ...). `kind` is one of the catalogue kinds the readers use: "instruments", "names",
// "sample_library", "sample_names".
[[nodiscard]] std::filesystem::path instrumentCatalogPath(std::string_view game, std::string_view kind);

// The catalogue file's bytes, or an empty string when no catalogue for (game, kind) exists.
[[nodiscard]] std::string readInstrumentCatalog(std::string_view game, std::string_view kind);

// The pre-migration location of a (game, kind) pair, or nullptr when this pair never had one. Exposed so
// a caller can REPORT which legacy file a run fell back to instead of leaving the fallback invisible.
[[nodiscard]] const char* legacyInstrumentCatalogPath(std::string_view game, std::string_view kind);

}  // namespace akseq::config
