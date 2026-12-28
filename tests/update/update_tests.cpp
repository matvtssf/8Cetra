// THE SELF-UPDATER'S UNIT SUITE (docs/146).
//
// Everything here runs in a temporary folder with no network and no window. The install tests perform REAL swaps
// on throwaway directories: the rollback path is the part of self-updating that must never be written on faith,
// and a test that only exercised the JSON parser would let a half-moved installation ship.
//
// The archive tests live in zip_reader_tests.cpp (same executable) and are called at the end.

#include "akseq/base/sha256.h"
#include "akseq/update/http_client.h"
#include "akseq/update/json.h"
#include "akseq/update/update_feed.h"
#include "akseq/update/update_install.h"
#include "akseq/update/update_state.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef AKSEQ_UPDATE_HAVE_ZIP_TESTS
int runZipReaderTests();
#endif

namespace {

namespace fs = std::filesystem;

int failures = 0;

void check(bool condition, std::string_view what) {
  if (condition) {
    std::printf("update: PASS - %s\n", std::string(what).c_str());
  } else {
    ++failures;
    std::printf("update: FAIL - %s\n", std::string(what).c_str());
  }
}

std::string readText(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::string();
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeText(const fs::path& path, std::string_view text) {
  std::error_code ec;
  if (!path.parent_path().empty()) (void)fs::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// A fresh directory per test group, under the repository's scratch tree (the same convention the archive tests
// use). %TEMP% was the first choice and is what the running application uses, but the test process on a build
// machine is not always the interactive user: a %TEMP% that this process cannot write makes every filesystem
// check fail for a reason that has nothing to do with the updater, so the tests anchor on a tree they own.
fs::path repositoryRoot() {
  std::error_code ec;
  fs::path probe = fs::current_path(ec);
  if (ec) return fs::path();
  for (int depth = 0; depth < 6; ++depth) {
    if (fs::exists(probe / "core/include/akseq/update/update_install.h", ec)) return probe;
    const fs::path parent = probe.parent_path();
    if (parent.empty() || parent == probe) break;
    probe = parent;
  }
  return fs::path();
}

fs::path makeRoot(std::string_view name) {
  fs::path base = repositoryRoot();
  if (base.empty()) base = fs::temp_directory_path();
  base /= "scratch/update/tests";
  const fs::path root = base / (std::string("run-") + std::to_string(std::time(nullptr)) + "-" +
                                std::to_string(static_cast<unsigned>(std::rand())) + "-" + std::string(name));
  std::error_code ec;
  fs::remove_all(root, ec);
  fs::create_directories(root, ec);
  return root;
}

constexpr std::string_view kReleaseGithubJson = R"({
  "tag_name": "v0.8.0",
  "name": "8Cetra 0.8.0",
  "body": "The first public release.",
  "html_url": "https://example.invalid/8Cetra/releases/tag/v0.8.0",
  "prerelease": false,
  "published_at": "2026-10-25T12:00:00Z",
  "assets": [
    {"name": "8Cetra-0.8.0-win64.zip",
     "browser_download_url": "https://example.invalid/8Cetra-0.8.0-win64.zip",
     "size": 18158415,
     "digest": "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
    {"name": "8Cetra-0.8.0-win64.zip.sha256",
     "browser_download_url": "https://example.invalid/8Cetra-0.8.0-win64.zip.sha256"},
    {"name": "files.json",
     "browser_download_url": "https://example.invalid/files.json"}
  ]
})";

void testJson() {
  akseq::update::JsonValue value;
  std::string error;
  check(akseq::update::parseJson(R"({"version":"0.8.0","count":3,"ok":true,"list":[1,2]})", &value, &error),
        "json: a simple object parses");
  std::string text;
  check(value.findString("version", &text) && text == "0.8.0", "json: string field");
  double number = 0.0;
  check(value.findNumber("count", &number) && number == 3.0, "json: number field");
  bool flag = false;
  check(value.findBool("ok", &flag) && flag, "json: bool field");
  const std::vector<akseq::update::JsonValue>* array = nullptr;
  check(value.findArray("list", &array) && array != nullptr && array->size() == 2, "json: array field");

  akseq::update::JsonValue escaped;
  check(akseq::update::parseJson(R"({"s":"a\"b\\c\u00e9"})", &escaped, &error), "json: escapes parse");
  std::string escapedText;
  (void)escaped.findString("s", &escapedText);
  check(escapedText == "a\"b\\c\xc3\xa9", "json: escaped string decodes to UTF-8");

  akseq::update::JsonValue bad;
  check(!akseq::update::parseJson("{", &bad, &error) && !error.empty(), "json: truncated object is rejected");
  check(!akseq::update::parseJson("{\"a\":1} trailing", &bad, &error), "json: trailing characters are rejected");
  check(!akseq::update::parseJson("{\"a\":01}", &bad, &error), "json: leading zero is rejected");
  std::string bom = "\xef\xbb\xbf{\"a\":1}";
  check(akseq::update::parseJson(bom, &bad, &error), "json: a UTF-8 BOM is tolerated");
}

void testVersions() {
  akseq::update::Version version;
  check(akseq::update::parseVersion("v1.2.3", &version) && version.major == 1 && version.minor == 2 &&
            version.patch == 3 && version.stage.empty(),
        "version: v1.2.3");
  check(akseq::update::parseVersion("0.7.2 (pre-preview)", &version) && version.stage == "pre-preview" &&
            version.prerelease,
        "version: stage in parentheses");
  check(akseq::update::parseVersion("0.8.0-beta.1", &version) && version.prerelease, "version: dash prerelease");
  check(akseq::update::parseVersion("1.2", &version) && version.patch == 0, "version: missing patch is 0");
  check(!akseq::update::parseVersion("nightly", &version), "version: a non-version tag is rejected");
  check(!akseq::update::parseVersion("1.2.3.4", &version), "version: four parts are rejected");

  akseq::update::Version a;
  akseq::update::Version b;
  akseq::update::parseVersion("0.8.0", &a);
  akseq::update::parseVersion("0.7.2", &b);
  check(akseq::update::compareVersions(a, b) > 0, "version: 0.8.0 > 0.7.2");
  akseq::update::parseVersion("0.8.0", &a);
  akseq::update::parseVersion("0.8.0-beta.1", &b);
  check(akseq::update::compareVersions(a, b) > 0, "version: stable 0.8.0 > 0.8.0-beta.1");
}

void testFeed() {
  // THE FIXTURES ARE RELATIVE TO THIS BUILD'S VERSION. Hard-coded tags made every decision test fail the moment
  // the version was bumped for the 0.8.0 release; "the next version" is computed here instead, so the tests
  // describe the rule rather than one release's number.
  const akseq::update::Version current = akseq::update::currentVersion();
  const std::string newerVersion =
      std::to_string(current.major) + "." + std::to_string(current.minor + 1) + ".0";
  std::string github(kReleaseGithubJson);
  for (std::size_t at = github.find("0.8.0"); at != std::string::npos; at = github.find("0.8.0", at)) {
    github.replace(at, 5, newerVersion);
    at += newerVersion.size();
  }

  akseq::update::ReleaseInfo release;
  std::string error;
  check(akseq::update::parseReleaseFeed(github, &release, &error), "feed: GitHub release parses");
  check(release.version.string() == newerVersion, "feed: tag becomes a version");
  check(release.notes == "The first public release.", "feed: body becomes the notes");
  check(release.prerelease == false, "feed: prerelease flag");
  check(release.publishedUnix > 0, "feed: published_at is parsed");
  const akseq::update::ReleaseAsset* zip = release.zipAsset();
  check(zip != nullptr && zip->size == 18158415, "feed: zip asset with its size");
  check(zip != nullptr && zip->sha256 == std::string(64, 'a'), "feed: sha256 digest is extracted");
  check(release.checksumAsset() != nullptr, "feed: checksum asset is found");
  check(release.manifestAsset() != nullptr, "feed: files.json asset is found");

  std::string staticFeed = R"({
    "version": "9.9.9",
    "notes": "fixture",
    "release_url": "https://example.invalid/releases/v9.9.9",
    "zip_url": "https://example.invalid/8Cetra-9.9.9-win64.zip",
    "zip_sha256": "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
  })";
  for (std::size_t at = staticFeed.find("9.9.9"); at != std::string::npos; at = staticFeed.find("9.9.9", at)) {
    staticFeed.replace(at, 5, newerVersion);
    at += newerVersion.size();
  }
  akseq::update::ReleaseInfo staticRelease;
  check(akseq::update::parseReleaseFeed(staticFeed, &staticRelease, &error), "feed: static feed parses");
  check(staticRelease.zipAsset() != nullptr, "feed: static feed synthesises the package asset");

  // A LOCAL FEED NAMES A WINDOWS PATH. The asset name must be the basename, or the installer joins the whole
  // path onto the download folder and ends up copying the package onto itself (the end-to-end test's bug).
  std::string windowsStatic = R"({"version": "1.2.3", "zip_url": "C:\\downloads\\payload.zip", )"
                              R"("zip_sha256": "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"})";
  akseq::update::ReleaseInfo windowsRelease;
  check(akseq::update::parseReleaseFeed(windowsStatic, &windowsRelease, &error),
        "feed: a static feed with a Windows path parses");
  const akseq::update::ReleaseAsset* windowsZip = windowsRelease.zipAsset();
  check(windowsZip != nullptr && windowsZip->name == "payload.zip",
        "feed: a Windows path asset is named by its basename");

  // A PUBLISHED RELEASE CARRIES BOTH PLATFORMS. GitHub returned the macOS archive first for v0.8.23, so a
  // Windows updater that took the first `.zip` downloaded 8Cetra.app and failed unpacking a Qt framework
  // symlink. The chosen package must be this platform's, and its checksum must be the matching `.sha256`.
  const std::string multiPlatform = R"({
    "tag_name": "v9.9.9",
    "assets": [
      {"name": "8Cetra-9.9.9-macos-x86_64.zip",
       "browser_download_url": "https://example.invalid/8Cetra-9.9.9-macos-x86_64.zip",
       "digest": "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
      {"name": "8Cetra-9.9.9-macos-x86_64.zip.sha256",
       "browser_download_url": "https://example.invalid/8Cetra-9.9.9-macos-x86_64.zip.sha256"},
      {"name": "8Cetra-9.9.9-win64.zip",
       "browser_download_url": "https://example.invalid/8Cetra-9.9.9-win64.zip",
       "digest": "sha256:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"},
      {"name": "8Cetra-9.9.9-win64.zip.sha256",
       "browser_download_url": "https://example.invalid/8Cetra-9.9.9-win64.zip.sha256"},
      {"name": "files.json",
       "browser_download_url": "https://example.invalid/files.json"}
    ]
  })";
  akseq::update::ReleaseInfo mixed;
  check(akseq::update::parseReleaseFeed(multiPlatform, &mixed, &error),
        "feed: a multi-platform release parses");
  const akseq::update::ReleaseAsset* picked = mixed.zipAsset();
  check(picked != nullptr, "feed: a platform package is chosen from both archives");
#if defined(_WIN32)
  check(picked != nullptr && picked->name == "8Cetra-9.9.9-win64.zip",
        "feed: Windows picks the win64 archive even when macOS is listed first");
#elif defined(__APPLE__)
  check(picked != nullptr && picked->name == "8Cetra-9.9.9-macos-x86_64.zip",
        "feed: macOS picks the macOS archive even when win64 is listed first");
#endif
  const akseq::update::ReleaseAsset* pickedChecksum = mixed.checksumAsset();
  check(picked != nullptr && pickedChecksum != nullptr &&
            pickedChecksum->name == picked->name + ".sha256",
        "feed: the checksum belongs to the chosen package");

#if defined(_WIN32)
  const std::string macOnly = R"({
    "tag_name": "v9.9.9",
    "assets": [
      {"name": "8Cetra-9.9.9-macos-x86_64.zip",
       "browser_download_url": "https://example.invalid/8Cetra-9.9.9-macos-x86_64.zip"}
    ]
  })";
  akseq::update::ReleaseInfo foreign;
  check(akseq::update::parseReleaseFeed(macOnly, &foreign, &error),
        "feed: a macOS-only release parses");
  check(foreign.zipAsset() == nullptr, "feed: Windows refuses a macOS-only release package");
#endif

  akseq::update::ReleaseInfo newer;
  check(akseq::update::parseReleaseFeed(github, &newer, &error), "feed: newer release re-parses");
  check(akseq::update::decideUpdate(current, newer, false, "") == akseq::update::UpdateDecision::Newer,
        "decision: the next version is newer than this build");
  check(akseq::update::decideUpdate(current, newer, false, newerVersion) == akseq::update::UpdateDecision::Skipped,
        "decision: a skipped version is not offered again");
  check(akseq::update::decideUpdate(current, newer, false, "v" + newerVersion) == akseq::update::UpdateDecision::Skipped,
        "decision: the tag form also counts as skipped");

  akseq::update::ReleaseInfo beta;
  std::string betaError;
  const std::string betaTag = "v" + newerVersion + "-beta.1";
  check(akseq::update::parseReleaseFeed(R"({"tag_name":")" + betaTag + R"(","prerelease":true})", &beta, &betaError),
        "feed: prerelease parses");
  check(akseq::update::decideUpdate(current, beta, false, "") == akseq::update::UpdateDecision::Prerelease,
        "decision: a prerelease is withheld on the stable channel");
  check(akseq::update::decideUpdate(current, beta, true, "") == akseq::update::UpdateDecision::Newer,
        "decision: a prerelease is offered on the beta channel");

  akseq::update::ReleaseInfo same;
  check(akseq::update::parseReleaseFeed(R"({"tag_name":"v)" + std::string(current.string()) + R"("})", &same, &error),
        "feed: the current version parses");
  check(akseq::update::decideUpdate(current, same, false, "") == akseq::update::UpdateDecision::UpToDate,
        "decision: the same version is up to date");

  akseq::update::ReleaseInfo malformed;
  check(!akseq::update::parseReleaseFeed("{ not json", &malformed, &error), "feed: malformed JSON is rejected");
  check(!akseq::update::parseReleaseFeed(R"({"tag_name":"nightly"})", &malformed, &error),
        "feed: a non-version tag is rejected");

  check(akseq::update::parseIso8601Unix("2026-10-25T12:00:00Z") > 1700000000u, "time: ISO-8601 parses");
  check(akseq::update::parseIso8601Unix("not a date") == 0, "time: invalid instant is 0");
}

void testState() {
  const fs::path root = makeRoot("state");
  const fs::path stateFile = root / "update-state.txt";
  akseq::update::UpdatePreferences prefs;
  prefs.lastCheckUnix = 1700000000;
  prefs.skippedVersion = "0.8.0";
  prefs.channel = "beta";
  std::string error;
  check(akseq::update::saveUpdatePreferences(stateFile, prefs, &error), "state: preferences save");
  akseq::update::UpdatePreferences loaded;
  check(akseq::update::loadUpdatePreferences(stateFile, &loaded, &error), "state: preferences load");
  check(loaded.lastCheckUnix == prefs.lastCheckUnix && loaded.skippedVersion == "0.8.0" &&
            loaded.channel == "beta",
        "state: preferences round trip");
  check(akseq::update::autoCheckDue(akseq::update::UpdatePreferences{}, 1000), "state: a fresh install checks");
  akseq::update::UpdatePreferences recent;
  recent.lastCheckUnix = 1000;
  check(!akseq::update::autoCheckDue(recent, 1000 + 3600), "state: a recent check is not repeated");
  check(akseq::update::autoCheckDue(recent, 1000 + akseq::update::kAutoCheckIntervalSeconds + 1),
        "state: a day-old check is due");

  akseq::update::ReleaseGate gate;
  check(!akseq::update::readReleaseGate(root, &error).enabled, "gate: a build without release.json is disabled");
  writeText(root / "release.json", R"({"version":"0.8.0","channel":"beta","feed":"https://example.invalid/feed"})");
  gate = akseq::update::readReleaseGate(root, &error);
  check(gate.enabled && gate.version == "0.8.0" && gate.channel == "beta", "gate: release.json enables updates");
  check(akseq::update::effectiveFeedUrl(gate) == "https://example.invalid/feed", "gate: feed override is used");
  check(akseq::update::effectiveFeedUrl(akseq::update::ReleaseGate{}) == akseq::update::kDefaultFeedUrl,
        "gate: the default feed applies when the gate names none");

  const fs::path logFile = root / "update.log";
  akseq::update::appendUpdateLog(logFile, "test line");
  check(readText(logFile).find("test line") != std::string::npos, "log: a line is appended");
  std::error_code ec;
  fs::remove_all(root, ec);
}

void testHashAndManifest() {
  const fs::path root = makeRoot("hash");
  const fs::path file = root / "payload.bin";
  writeText(file, "hello");
  const std::string expected = akseq::base::Sha256::hexOf(std::string_view("hello"));
  std::string detail;
  check(akseq::update::verifyFileSha256(file, expected, &detail), "hash: a matching file verifies");
  check(!akseq::update::verifyFileSha256(file, std::string(64, 'b'), &detail), "hash: a wrong digest fails");
  check(akseq::update::verifyFileSha256Text(file, expected + "  payload.bin\n", &detail),
        "hash: the .sha256 asset form verifies");
  check(!akseq::update::verifyFileSha256Text(file, "not-a-digest", &detail), "hash: a bad checksum file fails");

  const fs::path manifestPath = root / "files.json";
  writeText(manifestPath, R"({"version":"0.8.0","files":[{"path":"8Cetra.exe","sha256":"abc"},{"path":"instruments/a.json"}]})");
  akseq::update::PackageManifest manifest;
  check(akseq::update::loadPackageManifest(manifestPath, &manifest, &detail), "manifest: parses");
  check(manifest.version == "0.8.0" && manifest.files.size() == 2, "manifest: version and file list");
  check(manifest.contains("8Cetra.exe") && manifest.contains("INSTRUMENTS/A.JSON"),
        "manifest: containment is case-insensitive");
  writeText(manifestPath, R"({"version":"0.8.0","files":[{"path":"../evil.txt"}]})");
  akseq::update::PackageManifest unsafe;
  check(!akseq::update::loadPackageManifest(manifestPath, &unsafe, &detail),
        "manifest: a traversal path is refused");
  std::error_code ec;
  fs::remove_all(root, ec);
}

void testInstall() {
  const fs::path root = makeRoot("install");
  const fs::path appDir = root / "8Cetra";
  writeText(appDir / "8Cetra.exe", "old-exe");
  writeText(appDir / "theme.qss", "user-theme");  // the user's own file: not shipped, must survive
  writeText(appDir / "files.json", R"({"version":"0.7.2","files":[{"path":"8Cetra.exe"}]})");

  const fs::path staging = akseq::update::stagingDirFor(appDir, "0.8.0");
  writeText(staging / "8Cetra.exe", "new-exe");
  writeText(staging / "files.json", R"({"version":"0.8.0","files":[{"path":"8Cetra.exe"}]})");

  akseq::update::PackageManifest oldManifest;
  std::string detail;
  check(akseq::update::loadPackageManifest(appDir / "files.json", &oldManifest, &detail),
        "install: old manifest parses");
  check(akseq::update::preserveUserFiles(appDir, staging, &oldManifest, &detail),
        "install: user files are preserved");
  check(readText(staging / "theme.qss") == "user-theme", "install: theme.qss carried into the staging folder");
  check(readText(staging / "8Cetra.exe") == "new-exe", "install: preservation does not overwrite the package");
  check(readText(appDir / "8Cetra.exe") == "old-exe", "install: the old exe is untouched before the swap");

  // The staged payload of this test is not a real executable, so validation must refuse it.
  check(!akseq::update::validateStagedPayload(staging, "0.8.0", nullptr, &detail),
        "install: a payload whose exe cannot run is refused");

  akseq::update::ApplyRequest request;
  request.appDir = appDir;
  request.stagingDir = staging;
  request.relaunch = false;
  akseq::update::ApplyResult result = akseq::update::applyUpdate(request);
  check(result.ok, "install: the swap succeeds: " + result.detail);
  check(readText(appDir / "8Cetra.exe") == "new-exe", "install: the new exe is in place");
  check(readText(appDir / "theme.qss") == "user-theme", "install: the user's file survived the swap");
  check(!result.backupDir.empty() && fs::exists(result.backupDir / "8Cetra.exe"),
        "install: the old folder is kept as a backup");
  check(!fs::exists(staging), "install: the staging folder was moved, not copied");

  akseq::update::confirmInstallation(appDir);
  check(!fs::exists(result.backupDir), "install: confirmInstallation removes the backup after a good start");

  // A dry run must not change anything.
  const fs::path appDir2 = root / "8Cetra-dry";
  writeText(appDir2 / "8Cetra.exe", "old-two");
  const fs::path staging2 = akseq::update::stagingDirFor(appDir2, "0.8.0");
  writeText(staging2 / "8Cetra.exe", "new-two");
  akseq::update::ApplyRequest dry;
  dry.appDir = appDir2;
  dry.stagingDir = staging2;
  dry.dryRun = true;
  akseq::update::ApplyResult dryResult = akseq::update::applyUpdate(dry);
  check(dryResult.ok, "install: dry run reports success");
  check(readText(appDir2 / "8Cetra.exe") == "old-two", "install: dry run changed nothing");
  check(fs::exists(staging2 / "8Cetra.exe"), "install: dry run kept the staging folder");

  // RELAUNCH FAILURE -> ROLLBACK. The staged exe is not a runnable image, so the new build cannot start; the old
  // installation must come back, and that is the property this whole design exists for.
  const fs::path appDir3 = root / "8Cetra-rollback";
  writeText(appDir3 / "8Cetra.exe", "old-three");
  const fs::path staging3 = akseq::update::stagingDirFor(appDir3, "0.8.0");
  writeText(staging3 / "8Cetra.exe", "not-a-real-exe");
  akseq::update::ApplyRequest rollback;
  rollback.appDir = appDir3;
  rollback.stagingDir = staging3;
  rollback.relaunch = true;
  akseq::update::ApplyResult rollbackResult = akseq::update::applyUpdate(rollback);
  check(!rollbackResult.ok && rollbackResult.rolledBack, "install: a new build that cannot start rolls back");
  check(readText(appDir3 / "8Cetra.exe") == "old-three", "install: rollback restored the old exe");

  std::error_code ec;
  fs::remove_all(root, ec);
}

void testWrappedPayload() {
  const fs::path root = makeRoot("wrapped");
  // THE REAL RELEASE SHAPE. `tools/package_dist.ps1` archives the `8Cetra` directory itself, so a published
  // zip's entries are `8Cetra/8Cetra.exe`, not `8Cetra.exe`. The installer works on a payload root, so it must
  // unwrap exactly one such wrapper before validating -- this is the defect the first real end-to-end update
  // caught, and the test pins both the wrapped and the flat shapes.
  const fs::path wrapped = root / "staging";
  writeText(wrapped / "8Cetra" / "8Cetra.exe", "wrapped-exe");
  writeText(wrapped / "8Cetra" / "instruments" / "data.json", "data");
  std::string detail;
  check(akseq::update::normalizeStagedPayload(wrapped, &detail), "install: a wrapped payload unwraps");
  check(fs::is_regular_file(wrapped / "8Cetra.exe"), "install: unwrapped executable at the payload root");
  check(fs::is_regular_file(wrapped / "instruments" / "data.json"), "install: unwrapped subfolder kept");
  check(!fs::exists(wrapped / "8Cetra"), "install: wrapper folder removed");

  // Idempotent: a flat payload is left exactly as it is.
  const fs::path flat = root / "flat";
  writeText(flat / "8Cetra.exe", "flat-exe");
  check(akseq::update::normalizeStagedPayload(flat, &detail), "install: a flat payload is accepted");
  check(fs::is_regular_file(flat / "8Cetra.exe"), "install: flat payload untouched");

  // Two top-level directories are not the wrapped shape; nothing may be rewritten.
  const fs::path ambiguous = root / "ambiguous";
  writeText(ambiguous / "one" / "x.txt", "x");
  writeText(ambiguous / "two" / "y.txt", "y");
  check(akseq::update::normalizeStagedPayload(ambiguous, &detail), "install: an ambiguous payload is not rewritten");
  check(fs::exists(ambiguous / "one" / "x.txt") && fs::exists(ambiguous / "two" / "y.txt"),
        "install: ambiguous entries left alone");
  std::error_code ec;
  fs::remove_all(root, ec);
}

void testSecurityGuards() {
  // 1. Version stage traversal rejected.
  akseq::update::Version v;
  check(!akseq::update::parseVersion("1.2.3-../../evil", &v),
        "security: version stage containing path traversal is rejected");
  check(!akseq::update::parseVersion("1.2.3 (a/b)", &v),
        "security: version stage containing slash is rejected");

  // 2. Feed asset name traversal rejected.
  akseq::update::ReleaseInfo rel;
  std::string err;
  check(!akseq::update::parseReleaseFeed(
            R"({"tag_name":"v9.9.9","assets":[{"name":"../evil.zip","browser_download_url":"https://github.com/a/b/evil.zip"}]})",
            &rel, &err),
        "security: asset name containing ../ is rejected");
  check(!akseq::update::parseReleaseFeed(
            R"({"tag_name":"v9.9.9","assets":[{"name":"C:\\evil.zip","browser_download_url":"https://github.com/a/b/evil.zip"}]})",
            &rel, &err),
        "security: asset name containing drive letter is rejected");

  // 3. UNC paths are never treated as local paths.
  check(akseq::update::isUncOrNetworkPath(R"(\\server\share\pkg.zip)"),
        "security: UNC path detected");
  check(!akseq::update::sourceIsLocal(R"(\\server\share\pkg.zip)"),
        "security: UNC path is not treated as local");
  check(akseq::update::isUncOrNetworkPath("file://evil.example/share/pkg.zip"),
        "security: file:// remote host detected as network path");
  std::string body;
  check(akseq::update::fetchText(R"(\\server\share\feed.json)", 1024, &body, &err) ==
            akseq::update::HttpOutcome::Failed,
        "security: fetchText refuses UNC path");

  // 4. validateStagedPayload checks manifest SHA-256 BEFORE executing the exe.
  const fs::path root = makeRoot("manifest-before-exec");
  std::string peStub(128, '\0');
  peStub[0] = 'M';
  peStub[1] = 'Z';
  peStub[0x3C] = 64;  // PE header offset = 64
  peStub[64] = 'P';
  peStub[65] = 'E';
  peStub[66] = 0;
  peStub[67] = 0;
  peStub[68] = 0x64;  // IMAGE_FILE_MACHINE_AMD64 (0x8664)
  peStub[69] = static_cast<char>(0x86);
  writeText(root / "8Cetra.exe", peStub);
  akseq::update::PackageManifest manifest;
  manifest.version = "0.8.22";
  manifest.files.push_back({"8Cetra.exe", std::string(64, '0')});
  std::string detail;
  const bool valid = akseq::update::validateStagedPayload(root, "0.8.22", &manifest, &detail);
  check(!valid && detail.find("SHA-256 mismatch") != std::string::npos,
        "security: validateStagedPayload verifies manifest SHA-256 before executing exe");
  std::error_code ec;
  fs::remove_all(root, ec);
}

}  // namespace

int main() {
  testJson();
  testVersions();
  testFeed();
  testState();
  testHashAndManifest();
  testInstall();
  testWrappedPayload();
  testSecurityGuards();
#ifdef AKSEQ_UPDATE_HAVE_ZIP_TESTS
  failures += runZipReaderTests();
#endif
  if (failures == 0) {
    std::printf("update: all checks passed\n");
    return 0;
  }
  std::printf("update: %d check(s) FAILED\n", failures);
  return 1;
}
