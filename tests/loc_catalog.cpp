// Akao Sequencer — catalog coverage checks (docs/07).
//
// This is the gate that makes localization a requirement rather than an intention. docs/07 §7.2 is
// explicit that a missing Japanese string must FAIL, never fall back to English, because a silent
// fallback is invisible in testing and ships.
//
// It reads the source-of-truth catalogs and compares them with the generated table, so the
// checked-in table cannot drift from the text a translator actually edits. Fixture-free: it runs on
// any machine with no song files.

#include "akseq/loc/loc.h"
#include "akseq/loc/loc_catalog_generated.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifndef AKSEQ_LOCALES_DIR
#define AKSEQ_LOCALES_DIR "locales"
#endif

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

std::string trim(const std::string& s) {
  const std::size_t first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const std::size_t last = s.find_last_not_of(" \t\r\n");
  return s.substr(first, last - first + 1);
}

// THE CATALOG'S `\n` ESCAPE, turned into a real newline. The generator does this for its own reasons
// (a multi-line entry such as `open.info` would otherwise be a newline inside a C string literal), and
// this parser has to do it for a different one: it COMPARES its reading of the file against the table
// the generator wrote, so an escape one side decodes and the other does not reads as a value mismatch —
// `FAIL: the table's English for 'open.info' matches en.txt` — even though both sides are correct.
// Deliberately a second implementation (the comment on `loadCatalog` below is the same rule): a test
// that shared the generator's parser could not catch a parser bug.
std::string unescape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 >= s.size()) {
      out.push_back(s[i]);
      continue;
    }
    switch (s[i + 1]) {
      case 'n': out.push_back('\n'); ++i; break;
      case '\\': out.push_back('\\'); ++i; break;
      default: out.push_back(s[i]); break;
    }
  }
  return out;
}

// The same minimal `key = value` format locgen reads. Duplicated on purpose: a test that shared the
// generator's parser could not catch a parser bug.
bool loadCatalog(const std::string& path, std::map<std::string, std::string>& out, int& duplicates) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  duplicates = 0;
  std::string line;
  while (std::getline(in, line)) {
    const std::string trimmed = trim(line);
    if (trimmed.empty() || trimmed[0] == '#') continue;
    const std::size_t equals = trimmed.find('=');
    if (equals == std::string::npos) continue;
    const std::string key = trim(trimmed.substr(0, equals));
    if (!out.emplace(key, unescape(trim(trimmed.substr(equals + 1)))).second) ++duplicates;
  }
  return true;
}

// Every {placeholder} in a string, sorted, so two strings can be compared for the same names
// regardless of the order they appear in.
std::vector<std::string> placeholders(const std::string& text) {
  std::vector<std::string> names;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '{') continue;
    const std::size_t close = text.find('}', i + 1);
    if (close == std::string::npos) break;
    names.push_back(text.substr(i + 1, close - i - 1));
    i = close;
  }
  std::sort(names.begin(), names.end());
  return names;
}

}  // namespace

int main() {
  std::printf("loc_catalog: English and Japanese catalog coverage\n");

  std::map<std::string, std::string> en;
  std::map<std::string, std::string> ja;
  int enDuplicates = 0;
  int jaDuplicates = 0;
  const std::string dir = AKSEQ_LOCALES_DIR;
  const bool haveEn = loadCatalog(dir + "/en.txt", en, enDuplicates);
  const bool haveJa = loadCatalog(dir + "/ja.txt", ja, jaDuplicates);
  if (!haveEn || !haveJa) {
    std::printf("SKIP: cannot read the catalogs under %s\n", dir.c_str());
    return 3;
  }

  // --- the two catalogs agree about their keys ------------------------------------------
  {
    std::printf("[1] en and ja cover exactly the same keys\n");
    check(enDuplicates == 0, "en.txt has no duplicate keys");
    check(jaDuplicates == 0, "ja.txt has no duplicate keys");
    check(!en.empty(), "en.txt is not empty");
    check(en.size() == ja.size(), "both catalogs have the same number of keys (" +
                                      std::to_string(en.size()) + " vs " + std::to_string(ja.size()) +
                                      ")");
    for (const auto& [key, value] : en) {
      check(ja.find(key) != ja.end(), "ja.txt has '" + key + "'");
    }
    for (const auto& [key, value] : ja) {
      check(en.find(key) != en.end(), "en.txt has '" + key + "'");
    }
  }

  // --- no empty strings, and placeholders agree -------------------------------------------
  {
    std::printf("[2] no empty values, and en and ja use the same placeholders\n");
    std::size_t mismatched = 0;
    for (const auto& [key, value] : en) {
      check(!value.empty(), "en '" + key + "' is not empty");
      const auto jaIt = ja.find(key);
      if (jaIt == ja.end()) continue;
      check(!jaIt->second.empty(), "ja '" + key + "' is not empty");
      // A translation that drops or renames a placeholder would render a literal `{count}` on
      // screen, which is why this is checked rather than trusted.
      if (placeholders(value) != placeholders(jaIt->second)) {
        ++mismatched;
        std::printf("        '%s' placeholders differ: en has %zu, ja has %zu\n", key.c_str(),
                    placeholders(value).size(), placeholders(jaIt->second).size());
      }
    }
    check(mismatched == 0, "every key uses the same placeholder names in both languages");
  }

  // --- the generated table matches the catalogs -------------------------------------------
  {
    std::printf("[3] the generated table matches the source catalogs exactly\n");
    const auto table = akseq::loc::catalog();
    check(table.size() == en.size(), "the table has one entry per key (" +
                                         std::to_string(table.size()) + " vs " +
                                         std::to_string(en.size()) + ")");
    check(akseq::loc::kCatalog.size() == table.size(), "the table reports its own size correctly");

    std::set<std::string> seen;
    for (const auto& entry : table) {
      const std::string key(entry.key);
      seen.insert(key);
      const auto enIt = en.find(key);
      const auto jaIt = ja.find(key);
      if (enIt == en.end()) {
        check(false, "the table has '" + key + "', which is not in en.txt");
        continue;
      }
      check(std::string(entry.en) == enIt->second,
            "the table's English for '" + key + "' matches en.txt");
      check(jaIt != ja.end() && std::string(entry.ja) == jaIt->second,
            "the table's Japanese for '" + key + "' matches ja.txt");
    }
    for (const auto& [key, value] : en) {
      check(seen.count(key) != 0, "the table contains '" + key + "'");
    }
  }

  // --- the table is sorted, which binary search depends on ---------------------------------
  {
    std::printf("[4] the table is sorted, so lookup can binary-search it\n");
    const auto table = akseq::loc::catalog();
    bool sorted = true;
    for (std::size_t i = 1; i < table.size(); ++i) {
      if (!(table[i - 1].key < table[i].key)) sorted = false;
    }
    check(sorted, "keys are strictly ascending");
    if (!table.empty()) {
      check(akseq::loc::find(table.front().key) == &table.front(), "find() locates the first key");
    }
  }

  // --- lookup, substitution, and the loud-missing-key rule ---------------------------------
  {
    std::printf("[5] lookup, substitution, and a missing key being loud\n");
    akseq::loc::setLocale(akseq::loc::Locale::English);
    // A STABLE KEY, NOT THE PRODUCT NAME. This asserted `tr("app.title") == "Akao Sequencer"` and went
    // red the moment the product was renamed to Cetra - a change to the product's NAME, which is not
    // what this check is about. What it is about is that a plain key resolves to its catalog value, so
    // it uses a key whose value is ordinary UI text.
    check(akseq::loc::tr("app.songs") == "SONGS", "a plain key translates");

    // An unknown key renders as a marked placeholder rather than as English, and rather than as an
    // empty string: a missing translation has to be visible to be fixable.
    const std::string missing = akseq::loc::tr("this.key.does.not.exist");
    check(missing.find("this.key.does.not.exist") != std::string::npos,
          "a missing key names itself in the output");
    check(missing != "this.key.does.not.exist", "a missing key is visibly marked, not bare");
    check(akseq::loc::find("this.key.does.not.exist") == nullptr, "find() reports the miss");

    // Named substitution, and a value containing braces surviving intact.
    const std::string wrote = akseq::loc::tr(
        "status.export.wrote", {{"file", "song.minipsf"}, {"bytes", "1424"}});
    check(wrote.find("song.minipsf") != std::string::npos, "the file name was substituted");
    check(wrote.find("1424") != std::string::npos, "the byte count was substituted");
    check(wrote.find('{') == std::string::npos, "no placeholder was left unsubstituted");

    // Japanese is a different string, not the English one.
    akseq::loc::setLocale(akseq::loc::Locale::Japanese);
    check(akseq::loc::tr("app.songs") != "SONGS", "ja is really Japanese, not English");
    // The product name IS translated in the sense that matters here: both catalogs carry the same proper noun,
    // so it does not change with the language.
    //
    // THIS LINE HAS NOW BEEN MISSED TWICE, and the comment is the record of it. It went red when the product was
    // renamed Akao Sequencer -> Cetra (2026-10-06), and again on Cetra -> 8Cetra, both times because the catalogs
    // were updated and this assertion was not. A rename has to reach every place the old name was written down,
    // and this is the one place that FAILS LOUDLY when it does not — which is the whole reason to keep asserting
    // the literal here rather than comparing the two catalogs to each other.
    check(akseq::loc::tr("app.title") == "8Cetra", "the product name is not translated");
    akseq::loc::setLocale(akseq::loc::Locale::English);
  }

  // --- plurals come from the catalog, not from the code -------------------------------------
  {
    std::printf("[6] plural selection is data, so Japanese is not forced into English rules\n");
    akseq::loc::setLocale(akseq::loc::Locale::English);
    const std::string one = akseq::loc::trPlural("status.transpose.song", 1, {{"semitones", "2"},
                                                                              {"moved", "1"},
                                                                              {"skipped", "0"}});
    const std::string many = akseq::loc::trPlural("status.transpose.song", 4, {{"semitones", "2"},
                                                                               {"moved", "4"},
                                                                               {"skipped", "0"}});
    check(one.find("1 note moved") != std::string::npos, "the singular form is used for one");
    check(many.find("4 notes moved") != std::string::npos, "the plural form is used for four");

    // A key with no `.one` variant falls back to the same text for every count, which is exactly
    // how Japanese works - no number-based branching in the code.
    const std::string jaOne = akseq::loc::trPlural("status.export.nothing", 1, {});
    check(!jaOne.empty(), "a key without a singular form still translates");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
