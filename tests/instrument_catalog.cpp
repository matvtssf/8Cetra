// Akao Sequencer -- gate_instrument_catalog: the migrated instrument definitions resolve, and they
// resolve from ONE folder.
//
// WHY THIS IS A GATE. The definitions (names, GM numbers, the drum flag, the sample libraries) used to be
// seven hard-coded relative paths, and on a published build none of them existed: measured on the packaged
// exe, every FF7 instrument read `Program 0` ... `Program 127`. The migration moved them into one folder,
// `library/banks/` inside the portable library repository, keyed by the game id the content detectors
// emit. THIS TEST IS THAT MOVE'S OWN CHECK: it
// runs fixture-free (the catalogue is committed data, not a game fixture), so a file left behind in the old
// directory, a renamed kind, or a resolver that stops walking the source tree turns the suite red rather
// than silently shipping an app with unnamed instruments.
//
// It also pins the two properties the design rests on:
//   * a MISS is empty -- a game with no catalogue gets nothing, never another game's list;
//   * the caller's registered directories win over the working-directory walk, which is how a portable
//     copy finds `library/banks/` shipped beside `8Cetra.exe`.

#include "akseq/config/instrument_catalog.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "akseq/config/instrument_names.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

std::string readText(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct Catalogue {
  const char* game;
  const char* kind;
};

}  // namespace

int main() {
  namespace fs = std::filesystem;
  using akseq::config::instrumentCatalogPath;
  using akseq::config::instrumentCatalogSearchDirs;
  using akseq::config::legacyInstrumentCatalogPath;
  using akseq::config::readInstrumentCatalog;
  using akseq::config::setInstrumentCatalogSearchDirs;

  std::printf("instrument catalogue\n");

  // THE MIGRATED SET. Every pair here is a file the application reads at run time; if it is missing the
  // feature it feeds degrades to placeholders, which is why this gate exists rather than a skip.
  const Catalogue expected[] = {
      {"ff7", "instruments"},    {"ff7", "names"},          {"ff4", "instruments"},
      {"ff4", "names"},          {"ff5", "instruments"},    {"ff5", "names"},
      {"ff5", "sample_library"}, {"ff6", "sample_library"}, {"ct", "sample_library"},
      {"ctpsx", "sample_names"}, {"ff6psx", "sample_names"},
  };
  for (const Catalogue& entry : expected) {
    const std::string label = std::string(entry.game) + "." + entry.kind + ".json";
    const fs::path path = instrumentCatalogPath(entry.game, entry.kind);
    check(!path.empty(), "resolves " + label);
    const std::string text = readInstrumentCatalog(entry.game, entry.kind);
    check(!text.empty(), label + " is present and non-empty");
  }

  // THE FILE NAME IS THE DETECTED GAME ID, AND THE FOLDER IS `library/banks/` INSIDE THE PORTABLE LIBRARY
  // REPOSITORY. Both are the whole design: the id comes from the content detector, never from the user's
  // file name, and a published build finds the folder beside its own executable.
  {
    const fs::path path = instrumentCatalogPath("ff7", "instruments");
    check(path.filename() == "ff7.instruments.json", "the catalogue file is named by game id");
    const std::string parentName = path.parent_path().filename().string();
    const std::string grandParentName = path.parent_path().parent_path().filename().string();
    check(parentName == "banks" && grandParentName == "library",
          "the catalogue lives in library/banks/ inside the portable library repository");
    check(path != fs::path("FF7PSF/instruments.json"),
          "the resolved path is not the pre-migration location");
  }

  // CONTENT SANITY: the FF7 catalogue is the one the mapping modal scores into, so it must carry both the
  // program names and the GM column, and the articulation names must parse through the app's own loader.
  {
    const std::string instruments = readInstrumentCatalog("ff7", "instruments");
    check(instruments.find("\"name\"") != std::string::npos, "the FF7 catalogue carries program names");
    check(instruments.find("\"gm_patch\"") != std::string::npos, "the FF7 catalogue carries the GM column");

    akseq::config::InstrumentNames names;
    const fs::path namesPath = instrumentCatalogPath("ff7", "names");
    check(!namesPath.empty() && names.loadFile(namesPath), "library/banks/ff7.names.json loads");
    check(names.size() >= 90, "library/banks/ff7.names.json names at least 90 articulations (" +
                                  std::to_string(names.size()) + ")");
    check(!names.find(1).empty(), "articulation 1 has a name");
  }

  // THE PSX MANIFESTS NAME THE GAME THEY BELONG TO. They were already game-tagged before the move; the
  // check keeps the tag from drifting away from the file name the resolver looks for.
  for (const Catalogue& entry : expected) {
    if (std::string(entry.kind) != "sample_names") continue;
    const std::string text = readInstrumentCatalog(entry.game, entry.kind);
    const std::string gameTag = std::string("\"game\"");
    check(text.find(gameTag) != std::string::npos && text.find(entry.game) != std::string::npos,
          std::string(entry.game) + ".sample_names.json is tagged with its own game id");
  }

  // A MISS IS EMPTY, NEVER ANOTHER GAME'S LIST. This is the guarantee that keeps a foreign image from being
  // labelled with FF7's (or FF4's) vocabulary.
  {
    check(instrumentCatalogPath("zz9", "instruments").empty(), "an unknown game resolves to no path");
    check(readInstrumentCatalog("zz9", "instruments").empty(), "an unknown game reads no text");
  }

  // THE REGISTERED DIRECTORY WINS. A portable copy registers `<exe dir>/instruments`; the walk below it
  // would find nothing, so this is also the only shape in which the packaged build can work.
  //
  // THE SYNTHETIC FOLDER IS MADE UNDER THE WORKING DIRECTORY, not under %TEMP%: some check environments
  // run the test binaries with writes confined to the workspace, where `temp_directory_path()` exists but
  // is not writable, and a gate that fails because of its own scratch file would be a false red.
  {
    std::error_code ec;
    const fs::path dir = fs::current_path() / "akseq-catalog-gate-test";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (!ec) std::ofstream(dir / "ff9.names.json") << "{\n \"0\": \"synthetic\"\n}";
    const std::vector<fs::path> saved = instrumentCatalogSearchDirs();
    if (!ec) setInstrumentCatalogSearchDirs({dir});
    const fs::path found = instrumentCatalogPath("ff9", "names");
    check(!ec && fs::exists(dir / "ff9.names.json"),
          "the synthetic catalogue file was written beside the working directory (" + dir.string() + ")");
    check(!ec && found == dir / "ff9.names.json",
          "a registered search directory supplies the catalogue before the walk (found '" +
              found.string() + "', want '" + (dir / "ff9.names.json").string() + "', ec='" +
              ec.message() + "')");
    check(readInstrumentCatalog("ff9", "names").find("synthetic") != std::string::npos,
          "the registered directory's bytes are what are read");
    setInstrumentCatalogSearchDirs(saved);
    check(!instrumentCatalogPath("ff7", "instruments").empty(),
          "clearing the override returns the walk to the repository catalogue");
    std::filesystem::remove_all(dir, ec);
  }

  // THE PRE-MIGRATION PATH IS STILL KNOWN, so an older checkout keeps working and the fallback is not a
  // mystery to whoever reads a report.
  {
    const char* legacy = legacyInstrumentCatalogPath("ff7", "instruments");
    check(legacy != nullptr && std::string(legacy) == "FF7PSF/instruments.json",
          "the pre-migration path is documented in the one table");
    check(legacyInstrumentCatalogPath("zz9", "instruments") == nullptr,
          "a game that never had a legacy path says so");
  }

  std::printf("instrument catalogue: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
