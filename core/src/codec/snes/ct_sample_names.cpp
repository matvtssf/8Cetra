// Akao Sequencer -- Chrono Trigger's sample names, read at run time from `CTSNES/sample_library.json`.
//
// See the header for why the join is a content hash and why an unnamed row is not an error. The parse is
// deliberately small: the manifest is written by `tools/make_ct_sample_library.py` with one row per
// object in a `samples` array, so a scan of the array's row keys is exact -- and the parser is pinned by
// a fixture-free test against a synthetic manifest, which is what keeps a hand-rolled scan honest.
#include "akseq/codec/snes/ct_sample_names.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "akseq/base/sha256.h"
#include "akseq/config/instrument_catalog.h"

namespace akseq::codec::snes {
namespace {

// --- a very small JSON string scanner (the manifest is machine-written; see the header) --------------

void appendUtf8(std::string& out, std::uint32_t codePoint) {
  if (codePoint <= 0x7F) {
    out.push_back(static_cast<char>(codePoint));
  } else if (codePoint <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
    out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
  } else if (codePoint <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
    out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
    out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
  }
}

int hexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// The JSON string starting at `quote` (which must be a `"`). Returns the decoded value and advances
// `quote` past the closing quote. False on a malformed string.
bool readJsonString(const std::string& body, std::size_t& quote, std::string* out) {
  if (quote >= body.size() || body[quote] != '"') return false;
  ++quote;
  std::string value;
  while (quote < body.size()) {
    const char c = body[quote++];
    if (c == '"') {
      if (out != nullptr) *out = std::move(value);
      return true;
    }
    if (c != '\\') {
      value.push_back(c);
      continue;
    }
    if (quote >= body.size()) return false;
    const char escape = body[quote++];
    switch (escape) {
      case '"': value.push_back('"'); break;
      case '\\': value.push_back('\\'); break;
      case '/': value.push_back('/'); break;
      case 'b': value.push_back('\b'); break;
      case 'f': value.push_back('\f'); break;
      case 'n': value.push_back('\n'); break;
      case 'r': value.push_back('\r'); break;
      case 't': value.push_back('\t'); break;
      case 'u': {
        if (quote + 4 > body.size()) return false;
        std::uint32_t code = 0;
        for (int i = 0; i < 4; ++i) {
          const int digit = hexDigit(body[quote++]);
          if (digit < 0) return false;
          code = (code << 4) | static_cast<std::uint32_t>(digit);
        }
        // A surrogate pair: a high surrogate followed by \uXXXX.
        if (code >= 0xD800 && code <= 0xDBFF && quote + 6 <= body.size() && body[quote] == '\\' &&
            body[quote + 1] == 'u') {
          const int d0 = hexDigit(body[quote + 2]);
          const int d1 = hexDigit(body[quote + 3]);
          const int d2 = hexDigit(body[quote + 4]);
          const int d3 = hexDigit(body[quote + 5]);
          if (d0 >= 0 && d1 >= 0 && d2 >= 0 && d3 >= 0) {
            const std::uint32_t low =
                (static_cast<std::uint32_t>(d0) << 12) | (static_cast<std::uint32_t>(d1) << 8) |
                (static_cast<std::uint32_t>(d2) << 4) | static_cast<std::uint32_t>(d3);
            if (low >= 0xDC00 && low <= 0xDFFF) {
              code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
              quote += 6;
            }
          }
        }
        appendUtf8(value, code);
        break;
      }
      default: return false;
    }
  }
  return false;
}

// THE STRING VALUE OF `"key"` inside [from, to), or nullopt.
std::optional<std::string> stringField(const std::string& body, std::size_t from, std::size_t to,
                                       std::string_view key) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t at = body.find(needle, from);
  if (at == std::string::npos || at >= to) return std::nullopt;
  at = body.find(':', at + needle.size());
  if (at == std::string::npos || at >= to) return std::nullopt;
  at = body.find('"', at + 1);
  if (at == std::string::npos || at >= to) return std::nullopt;
  std::string value;
  if (!readJsonString(body, at, &value)) return std::nullopt;
  return value;
}

// THE INTEGER VALUE of a numeric field, or `fallback`.
int intField(const std::string& body, std::size_t from, std::size_t to, std::string_view key,
             int fallback) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t at = body.find(needle, from);
  if (at == std::string::npos || at >= to) return fallback;
  at = body.find(':', at + needle.size());
  if (at == std::string::npos || at >= to) return fallback;
  ++at;
  while (at < to && std::isspace(static_cast<unsigned char>(body[at]))) ++at;
  bool negative = false;
  if (at < to && body[at] == '-') {
    negative = true;
    ++at;
  }
  int value = 0;
  bool any = false;
  while (at < to && body[at] >= '0' && body[at] <= '9') {
    value = value * 10 + (body[at] - '0');
    any = true;
    ++at;
  }
  return any ? (negative ? -value : value) : fallback;
}

// THE BOOLEAN VALUE of a field, or `fallback`.
bool boolField(const std::string& body, std::size_t from, std::size_t to, std::string_view key,
               bool fallback) {
  const std::string needle = "\"" + std::string(key) + "\"";
  std::size_t at = body.find(needle, from);
  if (at == std::string::npos || at >= to) return fallback;
  at = body.find(':', at + needle.size());
  if (at == std::string::npos || at >= to) return fallback;
  if (body.compare(at + 1, 4, "true") == 0) return true;
  if (body.compare(at + 1, 5, "false") == 0) return false;
  return fallback;
}

// The manifest's rows. A row is split at the next `"key"` whose value starts `ct_sample_` -- the generator
// writes that on every row and nothing else in the file uses the prefix, so a metadata value elsewhere
// cannot be mistaken for a row. (Splitting on `]` does not work: every row's empty `tags` array has one.)
// Whitespace after the colon is optional, so a hand-written test manifest parses too.
std::vector<std::pair<std::size_t, std::size_t>> sampleRowRanges(const std::string& body) {
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  const std::string keyNeedle = "\"key\"";
  const std::string valuePrefix = "\"ct_sample_";
  std::vector<std::size_t> keys;
  for (std::size_t at = body.find(keyNeedle); at != std::string::npos;
       at = body.find(keyNeedle, at + keyNeedle.size())) {
    std::size_t colon = body.find(':', at + keyNeedle.size());
    if (colon == std::string::npos) break;
    ++colon;
    while (colon < body.size() && std::isspace(static_cast<unsigned char>(body[colon]))) ++colon;
    if (body.compare(colon, valuePrefix.size(), valuePrefix) == 0) keys.push_back(at);
  }
  for (std::size_t i = 0; i < keys.size(); ++i) {
    const std::size_t end = i + 1 < keys.size() ? keys[i + 1] : body.size();
    ranges.emplace_back(keys[i], end);
  }
  return ranges;
}

}  // namespace

std::map<std::string, CtSampleName> parseCtSampleNames(std::string_view json) {
  std::map<std::string, CtSampleName> names;
  const std::string body(json);
  for (const auto& [from, to] : sampleRowRanges(body)) {
    const std::optional<std::string> sha256 = stringField(body, from, to, "sha256");
    if (!sha256 || sha256->empty()) continue;
    const std::optional<std::string> name = stringField(body, from, to, "name");
    if (!name || name->empty()) continue;      // an unnamed row is neutral, not a name
    CtSampleName entry;
    entry.name = *name;
    if (const std::optional<std::string> source = stringField(body, from, to, "source")) {
      entry.source = *source;
    }
    entry.gmPatch = intField(body, from, to, "gm_patch", -1);
    entry.gmBank = intField(body, from, to, "gm_bank", 0);
    entry.isDrum = boolField(body, from, to, "is_drum", false);
    entry.drumNote = intField(body, from, to, "drum_note", -1);
    names.emplace(*sha256, std::move(entry));
  }
  return names;
}

namespace {

std::map<std::string, CtSampleName> readCtSampleManifest() {
  // ONE RESOLUTION FOR EVERY CATALOGUE (config/instrument_catalog.h). Before this, each reader carried
  // its own relative path plus parent fallbacks; that is why the catalogue only existed inside this
  // working tree and a published build had no names at all. The game id is the one the CT driver's
  // content probe answers, and the file is `library/banks/ct.sample_library.json`.
  const std::string body = akseq::config::readInstrumentCatalog("ct", "sample_library");
  if (body.empty()) return {};
  return parseCtSampleNames(body);
}

}  // namespace

const std::map<std::string, CtSampleName>& ctSampleNames() {
  // FUNCTION-LOCAL STATIC: read once, thread-safe by the language's own initialisation guarantee. The
  // namer is a separate process, so a name typed while the app runs appears on the next import.
  static const std::map<std::string, CtSampleName> names = readCtSampleManifest();
  return names;
}

const CtSampleName* ctSampleNameForBrr(std::span<const std::uint8_t> brr) {
  const std::map<std::string, CtSampleName>& names = ctSampleNames();
  if (names.empty() || brr.empty()) return nullptr;
  const std::string digest = akseq::base::Sha256::hexOf(brr);
  const auto found = names.find(digest);
  return found == names.end() ? nullptr : &found->second;
}

std::string ctSampleNameForBrrText(std::span<const std::uint8_t> brr) {
  const CtSampleName* name = ctSampleNameForBrr(brr);
  return name == nullptr ? std::string() : name->name;
}

std::string ctSampleSourceForBrrText(std::span<const std::uint8_t> brr) {
  const CtSampleName* name = ctSampleNameForBrr(brr);
  return name == nullptr ? std::string() : name->source;
}

}  // namespace akseq::codec::snes
