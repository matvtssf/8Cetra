// INSTALLING AN UPDATE IN PLACE: STAGE, VALIDATE, SWAP, ROLL BACK (docs/146).
//
// Windows keeps a running executable and every loaded DLL mapped, so the process that swaps the files cannot
// be the process that is using them. The design that follows from that is the standard one:
//
//   1. the application downloads the package and extracts it into a STAGING directory that is a sibling of
//      its own folder, so the final move is a rename on one volume (never a cross-disk copy that can
//      half-finish);
//   2. the running application launches a throwaway copy of itself, from %TEMP%, with `--apply-update`;
//   3. that copy waits for the application's process to exit, renames the old folder aside, renames the
//      staging directory into place, and starts the new executable;
//   4. if the new executable dies immediately the swap is undone (the old folder is still there), and the
//      next launch after a successful start deletes the backup.
//
// Everything here is in core/ and Qt-free so the whole thing is exercised by a test binary in a temporary
// folder, with no network and no GUI: the swap is the part of self-updating that must not be written on
// faith.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::update {

// The packaged executable's name. One constant, because the swap, the version probe and the relaunch all
// name the same file and a second spelling is how an update "succeeds" and then starts nothing.
inline constexpr char kAppExeName[] = "8Cetra.exe";
// The manifest the release script publishes inside the package and as a separate asset:
// {"version":"0.8.0","files":[{"path":"8Cetra.exe","sha256":"..."}, ...]}
inline constexpr char kPackageManifestName[] = "files.json";

// Where a new payload is staged for `appDir`: a sibling, so the swap is a rename.
[[nodiscard]] std::filesystem::path stagingDirFor(const std::filesystem::path& appDir, std::string_view version);

// Whether this installation can replace itself: the application folder and its parent must both accept a
// new directory. A Program Files install fails here and the UI falls back to the download page, which is
// the honest answer until the project grows an installer that can elevate.
[[nodiscard]] bool appDirIsWritable(const std::filesystem::path& appDir, std::string* why);

// Streaming SHA-256 of a file, compared case-insensitively against a published lowercase hex digest.
[[nodiscard]] bool verifyFileSha256(const std::filesystem::path& file, std::string_view expectedHex, std::string* detail);
// The `.sha256` asset's own text: "<hex>  <filename>", whitespace-tolerant.
[[nodiscard]] bool verifyFileSha256Text(const std::filesystem::path& file, std::string_view checksumFileBody,
                                        std::string* detail);

struct PackageManifest {
  struct File {
    std::string path;    // '/'-separated, relative to the package root
    std::string sha256;  // lowercase hex; empty when the manifest does not carry one
  };
  std::string version;
  std::vector<File> files;

  [[nodiscard]] bool contains(std::string_view relativePath) const;
};

// Missing manifest is not an error at the type level (older packages shipped none); an unreadable one is.
bool loadPackageManifest(const std::filesystem::path& manifestPath, PackageManifest* out, std::string* error);

// Remove any previous staging directory and extract the package into it. The staging directory is created
// fresh: extracting over leftovers is how a file deleted in the new version survives from the old one.
[[nodiscard]] bool extractPackage(const std::filesystem::path& packagePath, const std::filesystem::path& stagingDir,
                                  std::string* detail);

// THE SHIPPED ZIP WRAPS THE FOLDER. `tools/package_dist.ps1` archives the `8Cetra` directory itself, so a real
// release's entries are `8Cetra/8Cetra.exe` rather than `8Cetra.exe`; the installer works on a payload root.
// This unwraps exactly one leading directory when it is the only entry and contains the executable, and leaves
// a flat archive alone. It is idempotent, and it is what makes the archive this project actually publishes
// installable -- the first real end-to-end update refused the wrapped zip until this existed.
[[nodiscard]] bool normalizeStagedPayload(const std::filesystem::path& stagingDir, std::string* detail);

// The payload is not trusted until it proves what it is: the executable exists, running `<staged>\8Cetra.exe
// --version` answers the version the release advertises, and (when a manifest is available) every shipped
// file's SHA-256 matches. This catches a truncated download, a wrong architecture and a malicious mirror
// before the swap, while the old build is still intact.
[[nodiscard]] bool validateStagedPayload(const std::filesystem::path& stagingDir, std::string_view expectedVersion,
                                         const PackageManifest* manifest, std::string* detail);

// The package replaces only the files it ships. Anything the user created beside the exe -- theme.qss, a
// portable settings file, their own presets -- is copied from the old folder into the staging folder first.
// `oldManifest` (the currently installed package's files.json) tells us which old files were shipped and
// therefore must NOT be carried over when the new version drops them.
[[nodiscard]] bool preserveUserFiles(const std::filesystem::path& appDir, const std::filesystem::path& stagingDir,
                                     const PackageManifest* oldManifest, std::string* detail);

struct ApplyRequest {
  std::filesystem::path appDir;     // folder to replace
  std::filesystem::path stagingDir; // already validated payload
  std::filesystem::path logFile;    // empty disables logging
  std::uint32_t waitPid = 0;        // process that must exit first (the running application)
  bool relaunch = true;             // start the new executable after the swap
  bool dryRun = false;              // validate the plan and log it; change nothing (install tests use this)
};

struct ApplyResult {
  bool ok = false;
  bool rolledBack = false;
  bool relaunched = false;
  std::filesystem::path backupDir;
  std::string detail;
};

// The swapper's whole job. Blocks until done (it is a short-lived process).
[[nodiscard]] ApplyResult applyUpdate(const ApplyRequest& request);

// "<major>.<minor>.<patch>" printed by an executable's `--version`, or empty when it cannot be run or the
// output is not a version. Runs the exe with redirected stdout and a timeout; never through a shell.
[[nodiscard]] std::string probeExeVersion(const std::filesystem::path& exePath);

// Copy the running executable to a temporary folder and start that copy with `--apply-update ...`. The copy
// must live outside `appDir`: the swapper renames the folder that contains the original, and a process
// running from inside a folder it is moving is exactly the case Windows refuses.
[[nodiscard]] bool spawnSwapper(const std::filesystem::path& currentExe, const ApplyRequest& request, std::string* detail);

// THE SWAPPER'S HAND-OFF. Command-line paths would have to pass through CreateProcess's narrow argv, which
// mangles a non-ASCII user folder (the very folder %TEMP% is under). The copied updater therefore finds a UTF-8
// JSON file beside itself and is told only `--apply-update`, which is pure ASCII.
inline constexpr char kSwapperConfigName[] = "apply-update.json";
[[nodiscard]] bool writeSwapperConfig(const std::filesystem::path& configPath, const ApplyRequest& request,
                                      std::string* detail);
[[nodiscard]] bool readSwapperConfig(const std::filesystem::path& configPath, ApplyRequest* request, std::string* detail);
// Beside the running executable: what the copied updater reads at startup.
[[nodiscard]] std::filesystem::path swapperConfigPathForCurrentExe();

// After the new build's main window is up: delete "<app>-old-*" backups and stale "<app>.update-*" staging
// directories. If the new build never gets this far, the backup stays on disk and a human can restore it.
void confirmInstallation(const std::filesystem::path& appDir);

[[nodiscard]] bool waitForProcessExit(std::uint32_t pid, std::uint32_t timeoutMs);

}  // namespace akseq::update
