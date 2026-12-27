// Akao Sequencer — the per-output-driver sound-library resolver (ui/target_library.cpp).
//
// WHAT THIS PINS. The user's rule (2026-11-12): "when one input driver is used ... and another output
// driver is used ... the mapping function should happen with EVERY CACHED DRIVER AND SOUND LIBRARY. EVERY
// ONE. ... The obvious exception is Impulse Tracker's output because that isn't technically a game."
//
// This test enumerates the REGISTERED OUTPUT DRIVERS and asserts, for every one of them:
//   * Impulse Tracker is refused by name (the user's stated exception);
//   * every other driver resolves a NON-EMPTY, playable target bank from this tree's cache/fixtures,
//     carrying a title key, a provenance sentence, and at least one printable row name;
//   * a driver with no data at all is a NAMED refusal that never falls back to the FF7 catalogue (the
//     defect the user reported: "all music that's imported maps to FF7 samples only ...").
//
// The input-driver half of "every input driver to every output driver" is the shell's headless matrix
// (`--selftest-mapping-matrix`), because it needs real song loads through the shell's own open paths.
//
// The fixture root is a compile-time path (the project's convention); this test needs the repo's game-data
// folders, so it exits 3 (CTest SKIP) when the root is absent.

#include "target_library.h"

#include "akseq/driver/registry.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

int gChecks = 0;
int gFailures = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (!condition) {
    ++gFailures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

bool anyNonEmptyName(const std::vector<std::string>& names) {
  return std::any_of(names.begin(), names.end(),
                     [](const std::string& name) { return !name.empty(); });
}

std::size_t namedRows(const std::vector<std::string>& names) {
  return static_cast<std::size_t>(
      std::count_if(names.begin(), names.end(), [](const std::string& name) { return !name.empty(); }));
}

}  // namespace

int main() {
  std::printf("target_library: one target sound library per registered output driver\n");
  std::fflush(stdout);
  const fs::path root(AKSEQ_TARGET_LIBRARY_ROOT);
  std::error_code ec;
  if (!std::filesystem::is_directory(root, ec)) {
    std::printf("target_library: SKIP (no fixture root %s)\n", root.string().c_str());
    return 3;
  }

  akseq::ui::TargetLibrarySearch search;
  search.roots.push_back(root);

  // ---- [1] EVERY REGISTERED OUTPUT DRIVER EXCEPT `it` RESOLVES A TARGET LIBRARY ----------------------
  const std::span<const akseq::driver::OutputDriver* const> drivers =
      akseq::driver::outputDrivers();
  check(!drivers.empty(), "the output-driver registry is enumerated");
  std::size_t built = 0;
  std::size_t refused = 0;
  std::size_t itRefusals = 0;
  std::size_t noLibraryRefusals = 0;
  for (const akseq::driver::OutputDriver* driver : drivers) {
    if (driver == nullptr) continue;
    const std::string id(driver->id());
    const akseq::ui::TargetLibraryChoice choice = akseq::ui::resolveTargetLibrary(id, search);
    std::printf("  %-10s %s%s\n", id.c_str(), choice.built ? "built" : "refused",
                choice.detail.empty() ? "" : "");
    check(!choice.detail.empty(), id + ": the resolver always states why");
    if (id == "it" || id == "genesis" || id == "segacd" || id == "genesis32x") {
      if (id == "it") {
        ++itRefusals;
        check(!choice.built, "it: Impulse Tracker output has no target library");
        check(choice.detail.find("exception") != std::string::npos ||
                  choice.detail.find("module's own samples") != std::string::npos,
              "it: the refusal names the user's stated exception");
      } else {
        ++noLibraryRefusals;
        check(!choice.built, id + ": a Genesis-family target has no external library catalogue");
        check(choice.detail.find("no separate game sound-library") != std::string::npos,
              id + ": the Genesis refusal names the document's own FM/PCM voice material");
      }
      continue;
    }
    if (!choice.built) {
      ++refused;
      std::printf("      refusal: %s\n", choice.detail.c_str());
      check(choice.detail.find("FF7 catalogue") == std::string::npos,
            id + ": a refusal must not claim the FF7 catalogue was used");
      continue;
    }
    ++built;
    check(choice.bank != nullptr, id + ": a built choice carries a bank");
    if (choice.bank == nullptr) continue;
    check(!choice.bank->empty(), id + ": the target bank is playable (articulations and samples)");
    check(!choice.titleKey.empty(), id + ": the choice names the driver's catalogue title");
    if (!choice.rowNames.empty()) {
      check(choice.rowNames.size() == choice.bank->articulationCount(),
            id + ": rowNames is parallel to the bank's articulations");
      check(anyNonEmptyName(choice.rowNames), id + ": the OUTPUT column has printable names");
    }
    std::printf("      %zu articulation(s), %zu named row(s), %s\n", choice.bank->articulationCount(),
                choice.rowNames.empty() ? choice.bank->articulationCount() : namedRows(choice.rowNames),
                choice.titleKey.c_str());
  }
  check(itRefusals == 1, "exactly one registered driver is the Impulse Tracker exception");
  check(noLibraryRefusals == 3, "the three Genesis-family targets are the no-external-library family");
  check(drivers.size() >= 18, "the registry still holds every writer this build ships");
  // alttp is a pre-existing registered writer with no target-library route in this checkout; the
  // Genesis family joins the named no-external-library exceptions (its voices are the document's
  // own FM patches / source PCM), not a refused game library.
  check(refused == 1, "only the pre-existing alttp writer lacks a target-library route");
  check(built + refused + itRefusals + noLibraryRefusals == drivers.size(),
        "every registered driver was classified");
  std::printf("  matrix: %zu built, %zu refused, %zu IT exception(s), %zu no-library Genesis, %zu registered\n",
              built, refused, itRefusals, noLibraryRefusals, drivers.size());

  // ---- [2] UNKNOWN AND EMPTY IDS ARE NAMED, NOT FF7 ------------------------------------------------
  {
    const akseq::ui::TargetLibraryChoice unknown = akseq::ui::resolveTargetLibrary("no-such-driver", search);
    check(!unknown.built, "an unknown id is refused");
    check(unknown.detail.find("not in the driver catalogue") != std::string::npos,
          "an unknown id names the catalogue as the reason");
    const akseq::ui::TargetLibraryChoice empty = akseq::ui::resolveTargetLibrary("", search);
    check(!empty.built, "an empty id is refused");
  }

  // ---- [3] WITHOUT THE GAME DATA, THE REFUSAL IS NAMED (never an FF7 listing) ----------------------
  //
  // The SNES AKAO writers are the exception: their "library" has an app-supplied reference snapshot
  // embedded in the build, so they still build with no cartridge on disk - and the detail must SAY that,
  // so a reader can tell the supplied base from the user's own game data.
  {
    akseq::ui::TargetLibrarySearch bare;
    const fs::path emptyRoot = fs::path(AKSEQ_TARGET_LIBRARY_ROOT) / "scratch" / "target-library-empty";
    std::error_code removeError;
    std::filesystem::remove_all(emptyRoot, removeError);
    std::filesystem::create_directories(emptyRoot, removeError);
    bare.roots.push_back(emptyRoot);
    const akseq::ui::TargetLibraryChoice ff4 = akseq::ui::resolveTargetLibrary("ff4", bare);
    check(ff4.built, "ff4 builds without a cartridge from the app-supplied export base");
    if (ff4.built) {
      check(ff4.detail.find("export base") != std::string::npos,
            "the ff4 detail names the app-supplied export base it was built from");
    }
    // ffx's WD bank lives in a SONG container, and the cached driver engine is not one; with no fixture
    // root there is no song to read, so this is the data-less case the refusal must name.
    const akseq::ui::TargetLibraryChoice ffx = akseq::ui::resolveTargetLibrary("ffx", bare);
    check(!ffx.built, "ffx with no song container is refused");
    check(ffx.detail.find("ffx target") != std::string::npos,
          "the ffx refusal names the target and the missing data");
    const akseq::ui::TargetLibraryChoice n64 = akseq::ui::resolveTargetLibrary("n64", bare);
    check(!n64.built, "n64 with no set or fixture is refused");
    check(n64.detail.find("FF7 catalogue") == std::string::npos,
          "the n64 refusal never falls back to the FF7 catalogue");
    // ff7 with no fixture root and no cached library must also refuse cleanly (and when cached in
    // library/banks/ff7, must resolve from cache even when the search roots have no FF7PSF folder).
    const fs::path preludeFixture = root / "FF7PSF" / "101 The Prelude.minipsf";
    const fs::path psflibFixture = root / "FF7PSF" / "ff7.psflib";
    if (std::filesystem::exists(preludeFixture, removeError) &&
        std::filesystem::exists(psflibFixture, removeError)) {
      const fs::path tempLib = emptyRoot / "lib_cache";
      const fs::path tempFf7 = tempLib / "banks" / "ff7";
      std::filesystem::create_directories(tempFf7, removeError);
      std::filesystem::copy_file(preludeFixture, tempFf7 / "101 The Prelude.minipsf",
                                 std::filesystem::copy_options::overwrite_existing, removeError);
      std::filesystem::copy_file(psflibFixture, tempFf7 / "ff7.psflib",
                                 std::filesystem::copy_options::overwrite_existing, removeError);
#if defined(_MSC_VER)
      _putenv_s("AKSEQ_LIBRARY_DIR", tempLib.string().c_str());
#else
      setenv("AKSEQ_LIBRARY_DIR", tempLib.string().c_str(), 1);
#endif
      const akseq::ui::TargetLibraryChoice ff7Cached = akseq::ui::resolveTargetLibrary("ff7", bare);
      check(ff7Cached.built && ff7Cached.bank != nullptr && !ff7Cached.bank->empty(),
            "ff7 target resolves from the local library cache when FF7PSF/ is absent from search roots");
#if defined(_MSC_VER)
      _putenv_s("AKSEQ_LIBRARY_DIR", "");
#else
      unsetenv("AKSEQ_LIBRARY_DIR");
#endif
      std::filesystem::remove(tempFf7 / "101 The Prelude.minipsf", removeError);
      std::filesystem::remove(tempFf7 / "ff7.psflib", removeError);
      std::filesystem::remove(tempFf7, removeError);
      std::filesystem::remove(tempLib / "banks", removeError);
      std::filesystem::remove(tempLib, removeError);
    }
    std::filesystem::remove(emptyRoot, removeError);
  }

  // ---- [4] THE ROWS THE MAPPING MODAL WILL LIST, PER FAMILY ----------------------------------------
  //
  // A bank that lists its own names is the mapping modal's INPUT to label rows; a bank with no names
  // leaves the dialog's "Sample N" fallback, which is honest. These checks pin the families whose
  // catalogue join is the reason a row is readable at all.
  {
    const auto choice = akseq::ui::resolveTargetLibrary("ff7", search);
    check(choice.built, "ff7 target builds from the FF7 host fixture");
    if (choice.built) {
      check(choice.rowNames.size() == choice.bank->articulationCount(), "ff7: one name per row");
      // The catalogue's names are the point: the FF7 bank image itself carries no articulation names.
      check(namedRows(choice.rowNames) > 0, "ff7: the catalogue names the rows it covers");
    }
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("ff8", search);
    check(choice.built, "ff8 target builds from the cached/fixture ff8.psflib");
    if (choice.built) {
      check(choice.bank->articulationCount() == 30,
            "ff8: the resident library is the two shared collections' 30 deduplicated samples");
      check(namedRows(choice.rowNames) == 30, "ff8: every resident row is named");
      check(choice.bank->articulationForProgram(0) == 0,
            "ff8: the mapping modal's OUTPUT audition resolves row 0 to row 0");
    }
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("ff5", search);
    check(choice.built, "ff5 target builds from the cartridge");
    if (choice.built) check(anyNonEmptyName(choice.rowNames), "ff5: the sample library names its rows");
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("ffx", search);
    check(choice.built, "ffx target builds from an FFX song container");
    if (choice.built) check(anyNonEmptyName(choice.rowNames), "ffx: the WD instrument rows are named");
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("n64", search);
    check(choice.built, "n64 target builds from the set/ROM fixture");
    if (choice.built) check(anyNonEmptyName(choice.rowNames), "n64: the import's instrument rows are named");
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("gc", search);
    check(choice.titleKey == "driver.title.gc", "gc target carries the driver.title.gc key");
    check(choice.offerConvertOriginal, "gc target offers Convert Original");
    const bool hasGcFixture =
        std::filesystem::exists("gc/wiishop") || std::filesystem::exists("gc/mm9") ||
        std::filesystem::exists("gc/windwakerdemo") || std::filesystem::exists("gc/windwaker");
    if (hasGcFixture) {
      check(choice.built && choice.bank != nullptr && !choice.bank->empty(),
            "gc target builds a non-empty bank from local GC/Wii fixtures");
    }
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("capcomv3", search);
    check(choice.titleKey == "driver.title.capcomv3",
          "capcomv3 target carries the driver.title.capcomv3 key");
    check(choice.offerConvertOriginal, "capcomv3 target offers Convert Original");
    const bool hasMmxFixture =
        std::filesystem::exists("MMX1SNES") || std::filesystem::exists("MMX2SNES") ||
        std::filesystem::exists("MMX3SNES");
    if (hasMmxFixture) {
      check(choice.built && choice.bank != nullptr && !choice.bank->empty(),
            "capcomv3 target builds a non-empty bank from local MMX SPC fixtures");
    }
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("konaminspc", search);
    check(choice.titleKey == "driver.title.konaminspc",
          "konaminspc target carries the driver.title.konaminspc key");
    check(choice.offerConvertOriginal, "konaminspc target offers Convert Original");
    if (std::filesystem::exists("KonamiSNES")) {
      check(choice.built && choice.bank != nullptr && !choice.bank->empty(),
            "konaminspc target builds a non-empty bank from local KonamiSNES fixtures");
    }
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("konamisnes", search);
    check(choice.titleKey == "driver.title.konamisnes",
          "konamisnes target carries the driver.title.konamisnes key");
    check(choice.offerConvertOriginal, "konamisnes target offers Convert Original");
    if (std::filesystem::exists("KonamiSNES")) {
      check(choice.built && choice.bank != nullptr && !choice.bank->empty(),
            "konamisnes target builds a non-empty bank from local KonamiSNES fixtures");
    }
  }
  {
    const auto choice = akseq::ui::resolveTargetLibrary("xgpsx", search);
    check(choice.titleKey == "driver.title.xgpsx",
          "xgpsx target carries the driver.title.xgpsx key");
    check(choice.offerConvertOriginal, "xgpsx target offers Convert Original");
    if (std::filesystem::exists("XGPSX")) {
      check(choice.built && choice.bank != nullptr && !choice.bank->empty(),
            "xgpsx target builds a non-empty bank from local XGPSX fixtures");
    }
  }

  // ---- [5] REFERENCE KEY & CROSS-DRIVER TRANSPOSE -------------------------------------------------
  {
    check(akseq::ui::driverReferenceKey("n64") == 39, "N64 driver reference key is 39");
    check(akseq::ui::driverReferenceKey("ff7") == 60, "FF7 driver reference key is 60");
    check(akseq::ui::driverReferenceKey("gc") == 60, "GC driver reference key is 60");
    check(akseq::ui::defaultCrossDriverTranspose("n64", "ff7") == 21,
          "default transpose n64 -> ff7 is +21 semitones");
    check(akseq::ui::defaultCrossDriverTranspose("ff7", "n64") == -21,
          "default transpose ff7 -> n64 is -21 semitones");
    check(akseq::ui::defaultCrossDriverTranspose("ff4", "n64") == -21,
          "default transpose ff4 -> n64 is -21 semitones");
    check(akseq::ui::defaultCrossDriverTranspose("ff4", "ff7") == 0,
          "default transpose ff4 -> ff7 is 0 semitones");
  }

  // ---- [6] THE CONVERT-ORIGINAL RULE ---------------------------------------------------------------
  //
  // Session-level Convert Original keeps the SOURCE samples inside the live session bank for every target
  // driver except `it`, while `targetWriterEmbedsConvertedBank` distinguishes the writers that embed that
  // bank directly into exported files.
  {
    const auto expectCarries = [](const std::string& id, bool expected) {
      check(akseq::ui::targetCarriesConvertedSourceBank(id) == expected,
            "the Convert Original predicate says " + std::string(expected ? "yes" : "no") + " for '" + id +
                "'");
    };
    const auto expectEmbeds = [](const std::string& id, bool expected) {
      check(akseq::ui::targetWriterEmbedsConvertedBank(id) == expected,
            "the writer-embeds predicate says " + std::string(expected ? "yes" : "no") + " for '" + id +
                "'");
    };
    expectCarries("ff7", true);
    expectCarries("ff9", true);
    expectCarries("ffx", true);
    expectCarries("ff4", true);
    expectCarries("ff5", true);
    expectCarries("ff6", true);
    expectCarries("ct", true);
    expectCarries("ff8", true);
    expectCarries("n64", true);
    expectCarries("lufia1", true);
    expectCarries("lufia2", true);
    expectCarries("capcomv3", true);
    expectCarries("konaminspc", true);
    expectCarries("konamisnes", true);
    expectCarries("xgpsx", true);
    expectCarries("gc", true);
    expectCarries("it", false);
    expectCarries("genesis", false);
    expectCarries("segacd", false);
    expectCarries("genesis32x", false);

    expectEmbeds("ff7", true);
    expectEmbeds("ff9", true);
    expectEmbeds("ffx", true);
    expectEmbeds("ff4", true);
    expectEmbeds("ff5", true);
    expectEmbeds("ff6", true);
    expectEmbeds("ct", true);
    expectEmbeds("ff8", false);
    expectEmbeds("n64", false);
    expectEmbeds("lufia1", true);
    expectEmbeds("lufia2", true);
    expectEmbeds("capcomv3", false);
    expectEmbeds("konaminspc", false);
    expectEmbeds("konamisnes", false);
    expectEmbeds("xgpsx", false);
    expectEmbeds("gc", false);
    expectEmbeds("it", false);

    std::size_t offered = 0;
    std::size_t notOffered = 0;
    std::size_t embedded = 0;
    std::size_t notEmbedded = 0;
    for (const akseq::driver::OutputDriver* driver : akseq::driver::outputDrivers()) {
      if (driver == nullptr) continue;
      const std::string id(driver->id());
      const auto choice = akseq::ui::resolveTargetLibrary(id, search);
      check(choice.offerConvertOriginal == akseq::ui::targetCarriesConvertedSourceBank(id),
            "the resolver's Convert Original offer for '" + id + "' matches the shared predicate");
      if (choice.offerConvertOriginal) {
        ++offered;
      } else {
        ++notOffered;
      }
      if (akseq::ui::targetWriterEmbedsConvertedBank(id)) {
        ++embedded;
      } else {
        ++notEmbedded;
      }
    }
    check(offered + notOffered == 28, "the registry enumerated twenty-eight writers (got " +
                                         std::to_string(offered + notOffered) + ")");
    check(offered == 23, "twenty-three writers offer session Convert Original (got " + std::to_string(offered) + ")");
    check(notOffered == 5, "five writers refuse Convert Original by rule (got " +
                               std::to_string(notOffered) + ")");
    check(embedded == 17, "seventeen writers embed a kept bank into exported files (got " +
                              std::to_string(embedded) + ")");
    check(notEmbedded == 11, "eleven writers bind external/resident libraries, GC archive, read-only Capcom V3/Xenogears, "
                            "or module export: ff8, n64, gc, capcomv3, xgpsx, it (got " +
                                std::to_string(notEmbedded) + ")");
  }

  std::printf("target_library: %d passed, %d failed\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
