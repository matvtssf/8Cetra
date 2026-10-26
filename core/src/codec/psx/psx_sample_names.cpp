// Akao Sequencer -- the PSX sample-body names, read at run time from the per-game manifests.
//
// See the header for why the join is a content hash and why an unnamed row is not an error. The parse
// mirrors `core/src/codec/snes/ct_sample_names.cpp`: the manifest is machine-written by
// `tools/name_psx_samples.py` as one object per body in a `samples` array, so a scan of the array's own
// `"sha256"` keys is exact, and a fixture-free gate test pins the scanner against a synthetic manifest.
// The row key is `sha256` there, `name` is the only writable field; provenance columns (snesRow, score,
// confidence) are ignored here exactly as docs/111 section 7 requires ("a consumer must use `name` only").
#include "akseq/codec/psx/psx_sample_names.h"

#include <algorithm>
#include <cctype>
#include <optional>
#include <utility>
#include <vector>

#include "akseq/base/sha256.h"
#include "akseq/config/instrument_catalog.h"

namespace akseq::codec::psx {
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
        // A surrogate pair: a high surrogate followed by \uXXXX. A user-typed name is unlikely to need
        // this, but a name with an em dash or a CJK title is exactly what a machine-written manifest can
        // carry, so the scanner accepts the full JSON alphabet rather than dropping the row.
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

bool isHex64(std::string_view value) {
  if (value.size() != 64) return false;
  for (const char c : value) {
    if (hexDigit(c) < 0) return false;
  }
  return true;
}

std::string lowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}

std::string trimmed(std::string value) {
  const auto first = std::find_if_not(value.begin(), value.end(),
                                      [](unsigned char c) { return std::isspace(c) != 0; });
  const auto last = std::find_if_not(value.rbegin(), value.rend(),
                                     [](unsigned char c) { return std::isspace(c) != 0; }).base();
  if (first >= last) return {};
  return std::string(first, last);
}

// Each row is an object whose FIRST key is `"sha256"` (the generator writes the hash first) and whose
// value is the 64-hex digest. Splitting on that key -- and validating the value is a digest -- is exact
// for this format; the prose in `join`/`note` cannot be mistaken for a row because it is a value, not a
// `"sha256"` key, and a row without a digest is not a body the importer could ever match.
std::vector<std::pair<std::size_t, std::size_t>> sampleRowRanges(const std::string& body) {
  std::vector<std::size_t> starts;
  const std::string keyNeedle = "\"sha256\"";
  for (std::size_t at = body.find(keyNeedle); at != std::string::npos;
       at = body.find(keyNeedle, at + keyNeedle.size())) {
    std::size_t colon = body.find(':', at + keyNeedle.size());
    if (colon == std::string::npos) break;
    std::size_t quote = body.find('"', colon + 1);
    if (quote == std::string::npos) break;
    if (quote + 65 >= body.size()) break;
    if (body[quote + 65] != '"') continue;  // not a closed 64-char string: not a row digest
    if (!isHex64(std::string_view(body).substr(quote + 1, 64))) continue;
    starts.push_back(at);
  }
  std::vector<std::pair<std::size_t, std::size_t>> ranges;
  ranges.reserve(starts.size());
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const std::size_t end = i + 1 < starts.size() ? starts[i + 1] : body.size();
    ranges.emplace_back(starts[i], end);
  }
  return ranges;
}

std::map<std::string, std::string> loadManifest(std::string_view gameId) {
  // ONE RESOLUTION FOR EVERY CATALOGUE (config/instrument_catalog.h): `<game>.sample_names.json` in the
  // instrument catalogue folder, the same lookup the packaged build registers beside the exe. Before the
  // migration each reader carried its own relative path, which is exactly why a portable build had no
  // names; this module goes through the one resolver instead.
  const std::string body = akseq::config::readInstrumentCatalog(gameId, "sample_names");
  if (body.empty()) return {};
  return parsePsxSampleNames(body);
}

}  // namespace

std::map<std::string, std::string> parsePsxSampleNames(std::string_view json) {
  std::map<std::string, std::string> names;
  const std::string body(json);
  for (const auto& [from, to] : sampleRowRanges(body)) {
    const std::optional<std::string> digest = stringField(body, from, to, "sha256");
    if (!digest || !isHex64(*digest)) continue;
    const std::optional<std::string> name = stringField(body, from, to, "name");
    if (!name || name->empty()) continue;  // an unnamed body is neutral, not a name
    const std::string clean = trimmed(*name);
    if (clean.empty()) continue;
    names.emplace(lowerAscii(*digest), clean);
  }
  return names;
}

const std::map<std::string, std::string>& psxSampleNames(std::string_view gameId) {
  // FUNCTION-LOCAL STATICS: each manifest is read once, thread-safe by the language's own initialisation
  // guarantee. The namer runs as a separate process, so a name typed during a session is picked up by the
  // next import -- the same contract as the CT/FF6 sample-library manifests.
  static const std::map<std::string, std::string> ff6psx = loadManifest("ff6psx");
  static const std::map<std::string, std::string> ctpsx = loadManifest("ctpsx");
  static const std::map<std::string, std::string> unknown;
  if (gameId == "ff6psx") return ff6psx;
  if (gameId == "ctpsx") return ctpsx;
  return unknown;
}

std::string psxSampleNameForBody(std::string_view gameId, std::span<const std::uint8_t> body) {
  const std::map<std::string, std::string>& names = psxSampleNames(gameId);
  if (names.empty() || body.empty()) return {};
  const std::string digest = akseq::base::Sha256::hexOf(body);
  const auto found = names.find(digest);
  return found == names.end() ? std::string() : found->second;
}

}  // namespace akseq::codec::psx
