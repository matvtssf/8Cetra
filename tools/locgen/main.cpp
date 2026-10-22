// Akao Sequencer — catalog generator.
//
// Reads `locales/en.txt` and `locales/ja.txt` and writes the generated catalog header whose path is given
// on the command line. CMake passes a path inside the BUILD TREE (audit 04 B-05: it used to write into
// core/include and be checked in, so a build mutated a tracked source file).
// The catalogs are the source of truth (docs/07 §7.3); this only transcribes them, so no translation
// is ever edited in two places.
//
//   locgen <locales-dir> <output-header>
//
// It REFUSES to write anything when the two catalogs disagree about their key set, because the whole
// point of the exercise is that a missing Japanese string must stop the build rather than quietly
// become English (L-1, NFR-6).

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Catalog {
  std::string locale;
  // Key -> text. A map so order of the file cannot matter; the output is sorted.
  std::map<std::string, std::string> entries;
  std::vector<std::string> order;  // file order, to report the first offending line usefully
};

std::string trim(const std::string& s) {
  const std::size_t first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const std::size_t last = s.find_last_not_of(" \t\r\n");
  return s.substr(first, last - first + 1);
}

std::string unescape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 >= s.size()) {
      out.push_back(s[i]);
      continue;
    }
    // ONLY THE ESCAPES THE CATALOG USES: `\n` (a line break in a multi-line sentence) and `\\` (a
    // literal backslash, which is why it is checked first). A lone trailing backslash and any other
    // `\x` pair are copied through unchanged rather than eaten — a translator's typo should be visible
    // in the shipped string, not silently swallowed by this function.
    switch (s[i + 1]) {
      case 'n': out.push_back('\n'); ++i; break;
      case '\\': out.push_back('\\'); ++i; break;
      default: out.push_back(s[i]); break;
    }
  }
  return out;
}

bool load(const fs::path& path, Catalog& out, std::string& error) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error = "cannot open " + path.string();
    return false;
  }
  std::string line;
  int lineNumber = 0;
  while (std::getline(in, line)) {
    ++lineNumber;
    const std::string trimmed = trim(line);
    if (trimmed.empty()) continue;
    if (trimmed[0] == '#') continue;  // comments and `#.` translator context notes
    const std::size_t equals = trimmed.find('=');
    if (equals == std::string::npos) {
      error = path.string() + ":" + std::to_string(lineNumber) + ": no '=' in '" + trimmed + "'";
      return false;
    }
    const std::string key = trim(trimmed.substr(0, equals));
    // THE VALUE KEEPS ITS `\n` ESCAPES AS TWO CHARACTERS, and `unescape` turns them into one at the end
    // of the line's own value. A catalog is one `key = value` line per entry, so a sentence that needs a
    // line break (the Open modal's `open.info` tooltip is the first) has no other way to carry one — and
    // an escape that stayed two characters in the shipped tooltip would print a literal `\n` on screen,
    // which is exactly the class of defect this generator exists to make impossible.
    const std::string value = trim(trimmed.substr(equals + 1));
    if (key.empty()) {
      error = path.string() + ":" + std::to_string(lineNumber) + ": empty key";
      return false;
    }
    if (!out.entries.emplace(key, unescape(value)).second) {
      error = path.string() + ":" + std::to_string(lineNumber) + ": duplicate key '" + key + "'";
      return false;
    }
    out.order.push_back(key);
  }
  return true;
}

std::string escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (const char c : s) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '"') {
      out += "\\\"";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c == '\n') {
      // A NEWLINE IN THE UNESCAPED VALUE BECOMES `\n` IN THE GENERATED C LITERAL, which the compiler
      // turns back into a newline at runtime. Without this branch a multi-line entry (`open.info` is the
      // first) emitted a raw newline INSIDE a `"..."` string literal and the header failed to compile
      // (`error C2001: newline in string literal`) — the escape round-trip has to close: catalog `\n`
      // -> unescape -> newline -> escape -> `\n` -> compiler -> newline.
      out += "\\n";
    } else {
      out.push_back(c);
    }
  }
  return out;
}

// Unpaired braces are a catalog bug that would ship as a literal `{` on screen.
bool bracesBalanced(const std::string& text) {
  int depth = 0;
  for (const char c : text) {
    if (c == '{') ++depth;
    if (c == '}') --depth;
    if (depth < 0) return false;
  }
  return depth == 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: locgen <locales-dir> <output-header>\n");
    return 2;
  }
  const fs::path dir = argv[1];
  const fs::path outPath = argv[2];

  Catalog en;
  en.locale = "en";
  Catalog ja;
  ja.locale = "ja";
  std::string error;
  if (!load(dir / "en.txt", en, error) || !load(dir / "ja.txt", ja, error)) {
    std::fprintf(stderr, "locgen: %s\n", error.c_str());
    return 1;
  }

  // --- the two checks that make this a gate rather than a converter --------------------
  std::vector<std::string> missingInJa;
  std::vector<std::string> missingInEn;
  for (const auto& [key, value] : en.entries) {
    if (ja.entries.find(key) == ja.entries.end()) missingInJa.push_back(key);
  }
  for (const auto& [key, value] : ja.entries) {
    if (en.entries.find(key) == en.entries.end()) missingInEn.push_back(key);
  }
  if (!missingInJa.empty() || !missingInEn.empty()) {
    std::fprintf(stderr, "locgen: the catalogs disagree about their key set.\n");
    for (const auto& key : missingInJa) {
      std::fprintf(stderr, "  missing from ja.txt: %s\n", key.c_str());
    }
    for (const auto& key : missingInEn) {
      std::fprintf(stderr, "  missing from en.txt: %s\n", key.c_str());
    }
    std::fprintf(stderr,
                 "locgen: refusing to write. A missing Japanese string must fail the build, not "
                 "fall back to English silently.\n");
    return 1;
  }
  for (const auto& [key, value] : en.entries) {
    if (value.empty()) {
      std::fprintf(stderr, "locgen: en.txt has an empty value for '%s'\n", key.c_str());
      return 1;
    }
    if (!bracesBalanced(value) || !bracesBalanced(ja.entries.at(key))) {
      std::fprintf(stderr, "locgen: unbalanced placeholder braces for '%s'\n", key.c_str());
      return 1;
    }
  }

  std::ofstream out(outPath, std::ios::binary);
  if (!out) {
    std::fprintf(stderr, "locgen: cannot write %s\n", outPath.string().c_str());
    return 1;
  }
  out << "// GENERATED FILE - do not edit.\n"
      << "//\n"
      << "// Produced by `tools/locgen` from locales/en.txt and locales/ja.txt, which are the source of\n"
      << "// truth. Edit those and regenerate; `tests/loc_catalog.cpp` fails when this table and the\n"
      << "// catalogs disagree, so a stale copy cannot ship.\n"
      << "#pragma once\n"
      << "\n"
      << "#include \"akseq/loc/loc.h\"\n"
      << "\n"
      << "#include <array>\n"
      << "\n"
      << "namespace akseq::loc {\n"
      << "\n"
      << "inline constexpr std::array<Entry, " << en.entries.size() << "> kCatalog = {{\n";
  for (const auto& [key, value] : en.entries) {
    out << "    {\"" << escape(key) << "\", \"" << escape(value) << "\", \""
        << escape(ja.entries.at(key)) << "\"},\n";
  }
  out << "}};\n"
      << "\n"
      << "}  // namespace akseq::loc\n";
  out.close();

  std::printf("locgen: wrote %s - %zu keys, en and ja complete\n", outPath.string().c_str(),
              en.entries.size());
  return 0;
}
