// Akao Sequencer -- the FF6 sample library's names, read from `FF6SNES/sample_library.json`.
//
// See the header for why this is a run-time read rather than a generated table, and for the 1-based /
// 0-based note that belongs at the call site doing the crossing.
#include "akseq/codec/snes/ff6_sample_names.h"

#include <fstream>
#include <iterator>

#include "akseq/codec/snes/ff6_sample_library_generated.h"
#include "akseq/config/instrument_catalog.h"

namespace akseq::codec::snes {
namespace {

// THE PARSE IS A SCAN, AND THE COUNT IS THE SAFETY.
//
// It reads `"name"` string values in order from the `"samples"` ARRAY onward. That is exact only because
// the manifest holds one `name` per row and no `name` key outside that array, and BOTH were MEASURED
// before this was written: the file has exactly 71 `"name":` occurrences and ZERO of them precede the
// `samples` key. A full JSON parser is not warranted for one key over a generated row count.
//
// The count is CHECKED ANYWAY. A manifest that gained a `name` elsewhere -- a new metadata field, say --
// would shift every instrument onto its neighbour's name, and a silent mis-join is far worse than no
// names at all: it would look like a successful mapping.
std::vector<std::string> readNames() {
  std::vector<std::string> names;
  // ONE RESOLUTION FOR EVERY CATALOGUE (config/instrument_catalog.h): the game id comes from the FF6
  // content probe, and the file is `library/banks/ff6.sample_library.json` in a published build.
  const std::string body = akseq::config::readInstrumentCatalog("ff6", "sample_library");
  if (body.empty()) return names;

  const std::size_t array = body.find("\"samples\"");
  std::size_t at = array == std::string::npos ? std::string::npos : array;
  while (at != std::string::npos && names.size() < kFf6LibrarySampleCount) {
    const std::size_t key = body.find("\"name\":", at);
    if (key == std::string::npos) break;
    const std::size_t openQuote = body.find('"', key + 7);
    if (openQuote == std::string::npos) break;
    const std::size_t closeQuote = body.find('"', openQuote + 1);
    if (closeQuote == std::string::npos) break;
    names.push_back(body.substr(openQuote + 1, closeQuote - openQuote - 1));
    at = closeQuote + 1;
  }

  if (names.size() != kFf6LibrarySampleCount) names.clear();
  return names;
}

}  // namespace

const std::vector<std::string>& ff6LibraryNames() {
  // FUNCTION-LOCAL STATIC: read once, thread-safe by the language's own initialisation guarantee, and no
  // global constructor ordering to reason about. The manifest does not change while the app runs -- the
  // namer is a separate process -- so there is nothing to invalidate.
  static const std::vector<std::string> names = readNames();
  return names;
}

const std::string& ff6LibraryNameAt(std::size_t index) {
  static const std::string empty;
  const std::vector<std::string>& names = ff6LibraryNames();
  if (index >= names.size()) return empty;
  return names[index];
}

}  // namespace akseq::codec::snes
