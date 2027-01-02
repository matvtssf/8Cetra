#include "akseq/driver/driver_repository.h"
#include "akseq/driver/registry.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool cond, const char* label) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::printf("  FAIL: %s\n", label);
  }
}

struct TempLibraryScope {
  std::filesystem::path oldCwd;
  std::filesystem::path root;
  std::filesystem::path library;

  TempLibraryScope() {
    std::error_code ec;
    oldCwd = std::filesystem::current_path(ec);
    root = oldCwd / "_tmp_driver_repo";
    std::filesystem::remove_all(root, ec);
    ec.clear();
    library = root / "library";
    std::filesystem::create_directories(library / "banks", ec);
    std::filesystem::create_directories(library / "drivers", ec);
    std::filesystem::create_directories(library / "samples", ec);
    std::filesystem::current_path(root, ec);
    if (ec) {
      std::printf("  TempLibraryScope error: %s (root=%s)\n", ec.message().c_str(), root.string().c_str());
    }
  }

  ~TempLibraryScope() {
    std::error_code ec;
    if (!oldCwd.empty()) std::filesystem::current_path(oldCwd, ec);
    std::filesystem::remove_all(root, ec);
  }
};

}  // namespace

int main() {
  std::printf("driver_repository: path-traversal, cache-clear, atomic-write checks\n");
  std::fflush(stdout);
  TempLibraryScope scope;
  const std::filesystem::path detected = akseq::driver::libraryRootPath();
  std::error_code eqEc;
  const bool sameRoot = !eqEc && std::filesystem::equivalent(detected, scope.library, eqEc) && !eqEc;
  check(sameRoot, "libraryRootPath resolves to temp library");
  if (!sameRoot) {
    std::printf("  note: detected=%s expected=%s ec=%s\n",
                detected.string().c_str(), scope.library.string().c_str(), eqEc.message().c_str());
    return 1;
  }

  // B2: path traversal must fail closed and never delete library/
  const std::filesystem::path sentinel = scope.library / "banks" / "sentinel.txt";
  {
    std::ofstream out(sentinel, std::ios::binary);
    out << "keep";
  }
  const std::vector<std::uint8_t> payload = {1, 2, 3, 4};

  check(akseq::driver::driverDirectory("..").empty(), "driverDirectory('..') rejected");
  check(akseq::driver::driverDirectory("a/b").empty(), "driverDirectory('a/b') rejected");
  check(akseq::driver::driverDirectory("a\\b").empty(), "driverDirectory('a\\\\b') rejected");
  check(akseq::driver::driverDirectory("C:foo").empty(), "driverDirectory('C:foo') rejected");
  check(akseq::driver::soundBankDirectory("..").empty(), "soundBankDirectory('..') rejected");
  check(akseq::driver::samplePath("../banks/sentinel.txt").empty(), "samplePath traversal rejected");
  check(!akseq::driver::clearGameCache(".."), "clearGameCache('..') returns false");
  check(!akseq::driver::clearGameCache("."), "clearGameCache('.') returns false");
  check(!akseq::driver::clearGameCache("a/b"), "clearGameCache('a/b') returns false");
  check(std::filesystem::exists(sentinel), "sentinel survived traversal attempts");
  check(!akseq::driver::storeDriverEngine("..", payload), "storeDriverEngine('..') returns false");
  check(!akseq::driver::storeSoundBank("ff7", payload, "../../evil.bin"),
        "storeSoundBank traversal filename returns false");
  check(!std::filesystem::exists(scope.library / "evil.bin"), "evil.bin was not written");

  // B3: clearGameCache clears loose banks/<gameId>.* files too
  const std::filesystem::path looseFile = scope.library / "banks" / "testgame.json";
  {
    std::ofstream out(looseFile, std::ios::binary);
    out << "{}";
  }
  check(akseq::driver::hasGameCache("testgame"), "hasGameCache detects loose banks/testgame.json");
  check(akseq::driver::clearGameCache("testgame"), "clearGameCache returns true for loose file");
  check(!std::filesystem::exists(looseFile), "loose banks/testgame.json was removed");
  check(!akseq::driver::hasGameCache("testgame"), "hasGameCache is false after clearGameCache");

  // B3 + B4: storeSoundBank + clearGameCache round-trip
  check(akseq::driver::storeSoundBank("testgame2", payload, "bank.bin"),
        "storeSoundBank writes bank.bin");
  check(akseq::driver::hasGameCache("testgame2"), "hasGameCache is true after storeSoundBank");
  check(akseq::driver::clearGameCache("testgame2"), "clearGameCache removes testgame2 dir");
  check(!akseq::driver::hasGameCache("testgame2"), "hasGameCache is false after clear");

  // B4: atomic driver write + load round-trip
  check(akseq::driver::storeDriverEngine("ff9", payload), "storeDriverEngine succeeds");
  check(!std::filesystem::exists(scope.library / "drivers" / "ff9" / "driver.bin.tmp"),
        "no leftover .tmp file after storeDriverEngine");
  const auto loaded = akseq::driver::loadDriverEngine("ff9");
  check(loaded.ok() && loaded.value == payload, "loadDriverEngine round-trips exact bytes");

  // READ-ONLY OUTPUT DRIVERS (Export audit): the exact set whose native writer does not exist in this
  // build. A real writer that merely needs a base must never be classified read-only.
  for (const char* id : {"gc", "xgpsx", "capcomv3", "konaminspc", "konamisnes"}) {
    const std::string label = std::string("driverIsReadOnly(") + id + ") is true";
    check(akseq::driver::driverIsReadOnly(id), label.c_str());
  }
  for (const char* id : {"ff7", "ff8", "ff9", "ff4", "ff5", "ff6", "ct", "rd", "ffx", "actraiser",
                         "actraiser2", "smw", "sd2", "sd3", "smrpg", "lufia1", "lufia2", "it", "n64",
                         "genesis", "segacd", "genesis32x", "segacd32x"}) {
    const std::string label = std::string("driverIsReadOnly(") + id + ") is false";
    check(!akseq::driver::driverIsReadOnly(id), label.c_str());
  }
  check(!akseq::driver::driverIsReadOnly("not-a-driver"), "unknown driver is not read-only");

  std::printf("driver_repository: %d passed, %d failed\n", gPassed, gFailed);
  return gFailed == 0 ? 0 : 1;
}
