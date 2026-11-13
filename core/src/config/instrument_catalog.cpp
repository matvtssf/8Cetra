#include "akseq/config/instrument_catalog.h"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace akseq::config {
namespace {

// HOW DEEP THE WORKING-DIRECTORY WALK GOES. A `ctest` run starts in `build-<tree>/tests` (two levels
// below the repository root) and a packaged copy starts in its own folder; eight is far past both and
// stops at the filesystem root anyway.
constexpr int kWalkDepth = 8;

struct LegacyEntry {
  std::string_view game;
  std::string_view kind;
  const char* path;
};

// THE PRE-MIGRATION PATHS, in one table. These were each hard-coded in a different reader; keeping them
// here means the fallback is one decision rather than seven, and `legacyInstrumentCatalogPath` can name
// the file a run actually used.
constexpr LegacyEntry kLegacy[] = {
    {"ff7", "instruments", "FF7PSF/instruments.json"},
    {"ff7", "names", "FF7PSF/names.json"},
    {"ff4", "instruments", "FF4SNES/instruments.json"},
    {"ff4", "names", "FF4SNES/names.json"},
    {"ff5", "instruments", "FF5SNES/instruments.json"},
    {"ff5", "names", "FF5SNES/names.json"},
    {"ff5", "sample_library", "FF5SNES/sample_library.json"},
    {"ff6", "sample_library", "FF6SNES/sample_library.json"},
    {"ct", "sample_library", "CTSNES/sample_library.json"},
    {"ctpsx", "sample_names", "CTPSX/sample_names.json"},
    {"ff6psx", "sample_names", "FFAPSX/FF6/sample_names.json"},
};

std::vector<std::filesystem::path>& registeredDirs() {
  static std::vector<std::filesystem::path> dirs;
  return dirs;
}

std::filesystem::path fileFor(const std::filesystem::path& dir, std::string_view game,
                              std::string_view kind) {
  std::string name;
  name.reserve(game.size() + kind.size() + 6);
  name.append(game);
  name.push_back('.');
  name.append(kind);
  name.append(".json");
  return dir / name;
}

// The scriptable override. ';' separated so a check can order two synthetic directories; an empty
// segment is ignored rather than meaning the current directory.
std::vector<std::filesystem::path> environmentDirs() {
  std::vector<std::filesystem::path> out;
  // `_dupenv_s` rather than `getenv`: MSVC deprecates the latter (C4996) and the returned pointer is into
  // a buffer another thread could invalidate via `putenv`. The same rule the shell's settings path follows.
  std::string value;
#if defined(_MSC_VER)
  char* raw = nullptr;
  std::size_t rawLen = 0;
  if (_dupenv_s(&raw, &rawLen, "AKSEQ_INSTRUMENT_DIR") == 0 && raw != nullptr) {
    value.assign(raw);
    std::free(raw);
  }
#else
  const char* raw = std::getenv("AKSEQ_INSTRUMENT_DIR");
  if (raw != nullptr) value.assign(raw);
#endif
  if (value.empty()) return out;
  std::size_t start = 0;
  while (start <= value.size()) {
    const std::size_t end = value.find(';', start);
    const std::string piece =
        value.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (!piece.empty()) out.emplace_back(piece);
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return out;
}

bool isReadableFile(const std::filesystem::path& path) {
  std::error_code ec;
  return !path.empty() && std::filesystem::is_regular_file(path, ec);
}

}  // namespace

void setInstrumentCatalogSearchDirs(std::vector<std::filesystem::path> dirs) {
  registeredDirs() = std::move(dirs);
}

std::vector<std::filesystem::path> instrumentCatalogSearchDirs() { return registeredDirs(); }

const char* legacyInstrumentCatalogPath(std::string_view game, std::string_view kind) {
  for (const LegacyEntry& entry : kLegacy) {
    if (entry.game == game && entry.kind == kind) return entry.path;
  }
  return nullptr;
}

std::filesystem::path instrumentCatalogPath(std::string_view game, std::string_view kind) {
  // 1-2. The explicit override, then whatever the caller registered.
  for (const std::filesystem::path& dir : environmentDirs()) {
    const std::filesystem::path candidate = fileFor(dir, game, kind);
    if (isReadableFile(candidate)) return candidate;
  }
  for (const std::filesystem::path& dir : registeredDirs()) {
    const std::filesystem::path candidate = fileFor(dir, game, kind);
    if (isReadableFile(candidate)) return candidate;
  }
  // 3. The portable library repository's `library/banks/` in the working directory and its parents,
  //    then the pre-2026-11-13 top-level `instruments/` (a legacy fallback, no longer shipped).
  std::error_code ec;
  std::filesystem::path here = std::filesystem::current_path(ec);
  for (int depth = 0; depth < kWalkDepth && !ec && !here.empty(); ++depth) {
    const std::filesystem::path libBank = fileFor(here / "library" / "banks", game, kind);
    if (isReadableFile(libBank)) return libBank;
    const std::filesystem::path candidate = fileFor(here / "instruments", game, kind);
    if (isReadableFile(candidate)) return candidate;
    const std::filesystem::path parent = here.parent_path();
    if (parent == here) break;
    here = parent;
  }
  // 4. The pre-migration location, resolved the way it always was: against the working directory.
  if (const char* legacy = legacyInstrumentCatalogPath(game, kind); legacy != nullptr) {
    const std::filesystem::path candidate = std::filesystem::current_path(ec) / legacy;
    if (isReadableFile(candidate)) return candidate;
  }
  return {};
}

std::string readInstrumentCatalog(std::string_view game, std::string_view kind) {
  const std::filesystem::path path = instrumentCatalogPath(game, kind);
  if (path.empty()) return {};
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace akseq::config
