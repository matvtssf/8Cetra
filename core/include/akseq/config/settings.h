// Akao Sequencer — persisted settings.
//
// Without this, everything the app lets you choose is forgotten when it closes: the interface language,
// the tag code page (which is how a Western user reads a Japanese file's title at all), the folder,
// the song, the window and the pane layout. docs/07 §7.2 asks for the locale override to be
// "user-visible, persisted" and this is the second half of that.
//
// Three decisions worth stating, because each is a way a settings file goes wrong:
//
//   * TEXT, not binary. A user can read it, edit it, and put it in a bug report. A settings file the
//     app writes but nobody can inspect means a bad value can only be fixed by deleting the file.
//   * A MALFORMED LINE IS A DIAGNOSTIC, NOT A FAILURE. One unreadable line must not discard every other
//     setting, or a stray character resets the whole application.
//   * VALUES ARE VALIDATED, NOT TRUSTED. A hand-edited or truncated file can contain a window position
//     off every monitor or a zoom of zero. Clamping here means a corrupt settings file cannot produce a
//     window the user cannot reach to fix it.
//
// Parsing and formatting live in core with no platform dependency, so they are testable without a
// window; the host supplies the path.

#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "akseq/base/error.h"

namespace akseq::config {

// Each module names the shared result types rather than reaching into `base` at every use.
template <class T>
using Result = base::Result<T>;
using base::Code;
using base::Error;

struct Settings {
  // "en" or "ja". Empty means the host default.
  std::string locale = "en";
  // "system", "shift-jis" or "utf-8" — how PSF tag bytes are interpreted (docs/07 §7.1).
  std::string tagCodePage = "system";
  // The folder last opened, so the app returns to the user's own collection.
  std::string songFolder;
  // Index of the song last shown, or -1.
  int lastSong = -1;

  // Window geometry. -1 means "no saved position", which is NOT the same as 0: 0 is a real screen
  // coordinate and treating it as absent would force the window to the default corner every launch.
  int windowX = -1;
  int windowY = -1;
  int windowW = 1440;
  int windowH = 900;
  bool windowMaximized = false;

  // The pane divider, as a percentage of the pane area so it survives a different window size.
  int dividerPercent = 42;
  int notationZoom = 0;  // 0 means "fit the pane"
  int arrangementZoom = 100;
  bool loop = true;

  // How loud the SPU reverb is, as a percentage of the level the driver's own 0xEA depth asks for.
  //
  // THIS EXISTS BECAUSE THE CORRECT VALUE IS AN INFERENCE, not a reading. docs/08 8.12 records that
  // the FF7 driver never writes the reverb output volume in the window the emulation can reach - it
  // configures the reverb when a song starts, and the driver idles before that - so the wet level is
  // built from 0xEA's observed 10240 treated as full wet. That is a guess, and the only instrument
  // that can settle it is a listener. Rather than pick a number and defend it, the number is editable.
  //
  // 100 is the current behaviour, so an existing settings file is unaffected.
  int reverbWet = 100;

  // THE MUSIC SYSTEM DRIVER, by its STABLE ID from `akseq::config::drivers()` - "ff7" for the driver
  // this build implements, and the ids of the ones that are on the roadmap.
  //
  // STORED AS AN ID AND NOT A NAME, because the name is a translated string: a settings file that held
  // "FINAL FANTASY VII" would stop matching the moment the interface switched to Japanese. The default
  // is the id of the current driver, and a file naming an driver this build does not have is left as it
  // is for the caller to resolve - core deliberately does not know the registry.
  std::string driver = "ff7";

  // Lines that could not be understood, for a status line. Empty in the normal case.
  std::vector<std::string> diagnostics;
};

// Parse a settings document. Never fails: an empty or unreadable document yields defaults, and a
// malformed line is recorded in `diagnostics` and skipped.
[[nodiscard]] Settings parseSettings(std::string_view text);

// Format a settings document. Deterministic: the same settings always produce the same bytes, so a
// file that has not changed does not show up as a diff.
[[nodiscard]] std::string formatSettings(const Settings& settings);

// Load, returning defaults when the file does not exist - which is the normal first run and is not an
// error. Only a file that exists and cannot be read is a failure.
[[nodiscard]] Result<Settings> loadSettings(const std::filesystem::path& path);

// Write atomically: to a temporary beside the target, then renamed over it. A half-written settings
// file is worse than no settings file, because it loads as a mixture of old and new.
[[nodiscard]] Result<bool> saveSettings(const std::filesystem::path& path, const Settings& settings);

// Clamp every value into a range the app can actually use. Called by both parse and load, so a
// hand-edited file and a generated one are held to the same rules.
void clampSettings(Settings& settings) noexcept;

// The range the zoom fields are clamped to, exposed so a test can assert the boundary rather than
// repeat the numbers.
inline constexpr int kMinZoom = 5;
inline constexpr int kMaxZoom = 800;
inline constexpr int kMinDividerPercent = 5;
inline constexpr int kMaxDividerPercent = 95;
inline constexpr int kMinWindowSize = 480;
inline constexpr int kMaxWindowSize = 32768;

}  // namespace akseq::config
