// WHERE THE UPDATER KEEPS ITS STATE, AND WHETHER THIS BUILD MAY UPDATE AT ALL (docs/146).
//
// Two separate questions live here because conflating them is how a development build starts phoning home:
//
//   * `ReleaseGate` answers "is this a packaged public release?". It is read from `release.json`, which only
//     `tools/publish_release.ps1` writes into the package. A build run from a build tree has no such file,
//     so it never checks for updates and never shows a prompt. That is deliberate: the check must not
//     disturb the screenshot/selftest runs, and a tester's build should not replace itself with a release.
//
//   * `UpdatePreferences` answers "when did we last check, and which version did the user skip?". It lives
//     under %LOCALAPPDATA%, NOT beside the exe: the updater renames the application folder, and a state file
//     that moved with it would be lost or duplicated on every update.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace akseq::update {

// The feed for the public releases of the shipped project. A release published from a private repository is
// not readable by a client, so this URL only starts answering truthfully once the repository is public --
// which is the plan; until then `--update-source` points the flow at a local feed for testing.
inline constexpr char kDefaultFeedUrl[] = "https://api.github.com/repos/matvtssf/8Cetra/releases/latest";

// One automatic check per day is plenty for a program this size, and it keeps the request invisible.
inline constexpr std::int64_t kAutoCheckIntervalSeconds = 24 * 60 * 60;

struct UpdatePreferences {
  std::int64_t lastCheckUnix = 0;
  std::string skippedVersion;
  std::string channel;  // "" = follow the release gate; "stable" / "beta" otherwise
};

struct UpdatePaths {
  std::filesystem::path appDir;     // the folder holding 8Cetra.exe
  std::filesystem::path updatesDir; // %LOCALAPPDATA%\8Cetra\updates
  std::filesystem::path stateFile;  // %LOCALAPPDATA%\8Cetra\update-state.txt
  std::filesystem::path logFile;    // %LOCALAPPDATA%\8Cetra\update.log
};

// `AKSEQ_UPDATE_STATE_DIR`, when set, replaces the state root above. It exists for verification and support: a
// locked-down profile (or the end-to-end update test, which runs under this repository's sandbox) can point the
// updater's state at a folder it can actually write. Unset, the platform location applies and nothing changes.
inline constexpr char kUpdateStateDirEnv[] = "AKSEQ_UPDATE_STATE_DIR";

// The directory of the running executable. This is the folder the updater swaps; it is NOT the working
// directory, which a shortcut or a check can set elsewhere.
[[nodiscard]] std::filesystem::path appDirectory();
[[nodiscard]] UpdatePaths resolveUpdatePaths();

bool loadUpdatePreferences(const std::filesystem::path& file, UpdatePreferences* out, std::string* error);
// Atomic (temp file + rename) so a crash mid-write cannot leave a half state file that then suppresses or
// repeats a check.
bool saveUpdatePreferences(const std::filesystem::path& file, const UpdatePreferences& prefs, std::string* error);

// The gate file, written by the release script into the package root:
//   {"version":"0.8.0","channel":"stable","feed":"https://api.github.com/..."}
struct ReleaseGate {
  bool enabled = false;
  std::string version;
  std::string channel = "stable";
  std::string feed;
};

// `error` receives why the gate is disabled only when a gate file exists but is unusable; a missing file is
// the ordinary development-build case and is not an error.
[[nodiscard]] ReleaseGate readReleaseGate(const std::filesystem::path& appDir, std::string* error);
[[nodiscard]] std::string effectiveFeedUrl(const ReleaseGate& gate);

// Append one line to the update log, rotating a single .old copy past 256 KiB. The log is the only way a
// failed install can be diagnosed after the fact: the swapper may run with no console and no UI.
void appendUpdateLog(const std::filesystem::path& logFile, std::string_view line);

[[nodiscard]] std::int64_t nowUnixSeconds();
[[nodiscard]] bool autoCheckDue(const UpdatePreferences& prefs, std::int64_t now);
[[nodiscard]] std::string formatBytes(std::uint64_t bytes);  // "18.2 MB"
[[nodiscard]] std::string utcStamp();                        // "2026-10-24T22:30:00Z"

}  // namespace akseq::update
