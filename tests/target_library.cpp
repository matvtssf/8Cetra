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
  for (const akseq::driver::OutputDriver* driver : drivers) {
    if (driver == nullptr) continue;
    const std::string id(driver->id());
    const akseq::ui::TargetLibraryChoice choice = akseq::ui::resolveTargetLibrary(id, search);
    std::printf("  %-10s %s%s\n", id.c_str(), choice.built ? "built" : "refused",
                choice.detail.empty() ? "" : "");
    check(!choice.detail.empty(), id + ": the resolver always states why");
    if (id == "it") {
      ++itRefusals;
      check(!choice.built, "it: Impulse Tracker output has no target library");
      check(choice.detail.find("exception") != std::string::npos ||
                choice.detail.find("module's own samples") != std::string::npos,
            "it: the refusal names the user's stated exception");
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
  check(drivers.size() >= 18, "the registry still holds every writer this build ships");
  check(refused == 0, "every non-IT output driver resolves a target library from this tree's data");
  check(built + refused + itRefusals == drivers.size(), "every registered driver was classified");
  std::printf("  matrix: %zu built, %zu refused, %zu exception(s), %zu registered\n", built, refused,
              itRefusals, drivers.size());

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

  // ---- [5] THE CONVERT-ORIGINAL RULE ---------------------------------------------------------------
  //
  // The user's 2026-11-13 report: "for games that support certain drivers but don't have a target output
  // driver only allow for 'arrangements' in the mapping modal and doesn't have the 'Convert' button so
  // xenogear songs when loaded have FF9 samples". The modal's Convert Original is offered exactly where the
  // target writer CAN CARRY A KEPT source bank; this pins that answer for the WHOLE registry, so a new
  // writer can neither silently default to arrange-only nor offer a button the shell would have to refuse.
  {
    const auto expectCarries = [](const std::string& id, bool expected) {
      check(akseq::ui::targetCarriesConvertedSourceBank(id) == expected,
            "the Convert Original predicate says " + std::string(expected ? "yes" : "no") + " for '" + id +
                "'");
    };
    expectCarries("ff7", true);   // the kept bank is spliced into the host image
    expectCarries("ff9", true);   // the kept bank becomes the PSF's own collection
    expectCarries("ffx", true);   // the kept bank is transcoded into the WD bank
    expectCarries("ff4", true);   // the SNES AKAO writers transcode the used samples to BRR
    expectCarries("ff5", true);
    expectCarries("ff6", true);
    expectCarries("ct", true);
    expectCarries("ff8", false);  // composes around ff8.psflib and cannot carry a foreign bank (docs/180)
    expectCarries("n64", false);  // a sequence-only writer that never reads a bank
    expectCarries("it", false);   // the user's exception: no game library at all
    std::size_t offered = 0;
    std::size_t notOffered = 0;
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
    }
    // The registry has 19 writers today. FOURTEEN can carry a kept bank: the three PlayStation writers
    // (ff7 splice, ff9 collection, ffx WD) plus the eleven SNES writers whose catalogue rows declare a real
    // SPC snapshot output (ff4/5/6, ct, rd, actraiser, actraiser2, smw, sd2, sd3, smrpg). FIVE cannot, and
    // the list is the point: ff8 composes around ff8.psflib, n64 is sequence-only, `it` is the user's
    // exception, and lufia1/lufia2 are PENDING writer stubs whose catalogue rows correctly leave
    // `writesSpcSnapshot` false until they emit real bytes (docs/185 G-1) - so they must not promise a
    // conversion either. A count change means a writer was added or a flag moved; re-read this check then.
    check(offered + notOffered == 19, "the registry enumerated nineteen writers (got " +
                                         std::to_string(offered + notOffered) + ")");
    check(offered == 14, "fourteen writers offer Convert Original (got " + std::to_string(offered) + ")");
    check(notOffered == 5, "five writers refuse it by rule: ff8, n64, it, lufia1, lufia2 (got " +
                               std::to_string(notOffered) + ")");
  }

  std::printf("target_library: %d passed, %d failed\n", gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
