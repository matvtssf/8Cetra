// The update feed's JSON reader. See json.h for why it exists and what it deliberately does not accept.

#include "akseq/update/json.h"
#include "akseq/base/path_text.h"  // pathText: UTF-8 text for a native path

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace akseq::update {
namespace {

// The scanner. `pos` is always at the next unconsumed byte; every failure path fills `error` with a byte
// offset so a broken feed produces one actionable line in the update log.
struct Parser {
  std::string_view text;
  std::size_t pos = 0;
  std::string* error = nullptr;
  int depth = 0;

  [[nodiscard]] bool fail(std::string_view what) {
    if (error != nullptr) {
      *error = "json: " + std::string(what) + " at byte " + std::to_string(pos);
    }
    return false;
  }

  [[nodiscard]] bool atEnd() const { return pos >= text.size(); }
  [[nodiscard]] char peek() const { return atEnd() ? '\0' : text[pos]; }

  void skipWhitespace() {
    while (!atEnd()) {
      const char c = text[pos];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos;
      } else {
        break;
      }
    }
  }

  [[nodiscard]] bool consume(char expected) {
    if (atEnd() || text[pos] != expected) {
      return fail(std::string("expected '") + expected + "'");
    }
    ++pos;
    return true;
  }

  [[nodiscard]] bool parseValue(JsonValue* out) {
    skipWhitespace();
    if (atEnd()) return fail("unexpected end of document");
    const char c = peek();
    switch (c) {
      case '{':
        return parseObject(out);
      case '[':
        return parseArray(out);
      case '"':
        out->type = JsonValue::Type::String;
        return parseString(&out->string);
      case 't':
        return parseLiteral("true", JsonValue::Type::Bool, true, out);
      case 'f':
        return parseLiteral("false", JsonValue::Type::Bool, false, out);
      case 'n':
        return parseLiteral("null", JsonValue::Type::Null, false, out);
      default:
        return parseNumber(out);
    }
  }

  [[nodiscard]] bool parseLiteral(std::string_view word, JsonValue::Type type, bool boolean, JsonValue* out) {
    if (text.compare(pos, word.size(), word) != 0) return fail(std::string("expected '") + std::string(word) + "'");
    pos += word.size();
    out->type = type;
    out->boolean = boolean;
    return true;
  }

  [[nodiscard]] bool parseObject(JsonValue* out) {
    if (depth >= kMaxJsonDepth) return fail("object/array nesting is too deep");
    ++depth;
    out->type = JsonValue::Type::Object;
    ++pos;  // '{'
    skipWhitespace();
    if (!atEnd() && peek() == '}') {
      ++pos;
      --depth;
      return true;
    }
    for (;;) {
      skipWhitespace();
      if (atEnd() || peek() != '"') return fail("expected an object key");
      std::string key;
      if (!parseString(&key)) {
        --depth;
        return false;
      }
      skipWhitespace();
      if (!consume(':')) {
        --depth;
        return false;
      }
      out->object.emplace_back(std::move(key), JsonValue{});
      if (!parseValue(&out->object.back().second)) {
        --depth;
        return false;
      }
      skipWhitespace();
      if (atEnd()) return fail("unterminated object");
      if (peek() == ',') {
        ++pos;
        continue;
      }
      if (peek() == '}') {
        ++pos;
        --depth;
        return true;
      }
      return fail("expected ',' or '}' in object");
    }
  }

  [[nodiscard]] bool parseArray(JsonValue* out) {
    if (depth >= kMaxJsonDepth) return fail("object/array nesting is too deep");
    ++depth;
    out->type = JsonValue::Type::Array;
    ++pos;  // '['
    skipWhitespace();
    if (!atEnd() && peek() == ']') {
      ++pos;
      --depth;
      return true;
    }
    for (;;) {
      out->array.emplace_back();
      if (!parseValue(&out->array.back())) {
        --depth;
        return false;
      }
      skipWhitespace();
      if (atEnd()) return fail("unterminated array");
      if (peek() == ',') {
        ++pos;
        continue;
      }
      if (peek() == ']') {
        ++pos;
        --depth;
        return true;
      }
      return fail("expected ',' or ']' in array");
    }
  }

  // Builds the decoded bytes directly, so an escaped feed cannot smuggle a different string past a caller
  // that compares versions or paths.
  [[nodiscard]] bool parseString(std::string* out) {
    out->clear();
    if (atEnd() || peek() != '"') return fail("expected a string");
    ++pos;
    while (!atEnd()) {
      const unsigned char c = static_cast<unsigned char>(text[pos]);
      if (c == '"') {
        ++pos;
        return true;
      }
      if (c == '\\') {
        ++pos;
        if (atEnd()) return fail("unterminated escape");
        const char e = text[pos++];
        switch (e) {
          case '"': out->push_back('"'); break;
          case '\\': out->push_back('\\'); break;
          case '/': out->push_back('/'); break;
          case 'b': out->push_back('\b'); break;
          case 'f': out->push_back('\f'); break;
          case 'n': out->push_back('\n'); break;
          case 'r': out->push_back('\r'); break;
          case 't': out->push_back('\t'); break;
          case 'u': {
            std::uint32_t codePoint = 0;
            if (!parseHex4(&codePoint)) return false;
            // A surrogate pair is two \u escapes that together are one scalar value. A lone surrogate is
            // refused rather than encoded: it would produce invalid UTF-8 and a version string that no
            // comparison can match.
            if (codePoint >= 0xD800 && codePoint <= 0xDBFF) {
              if (pos + 1 >= text.size() || text[pos] != '\\' || text[pos + 1] != 'u') {
                return fail("high surrogate without a low surrogate");
              }
              pos += 2;
              std::uint32_t low = 0;
              if (!parseHex4(&low)) return false;
              if (low < 0xDC00 || low > 0xDFFF) return fail("invalid low surrogate");
              codePoint = 0x10000u + ((codePoint - 0xD800u) << 10) + (low - 0xDC00u);
            } else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF) {
              return fail("lone low surrogate");
            }
            if (!appendUtf8(out, codePoint)) return fail("invalid escape code point");
            break;
          }
          default:
            return fail("unknown escape sequence");
        }
        continue;
      }
      if (c < 0x20) return fail("raw control character in a string");
      out->push_back(static_cast<char>(c));
      ++pos;
    }
    return fail("unterminated string");
  }

  [[nodiscard]] bool parseHex4(std::uint32_t* out) {
    if (pos + 4 > text.size()) return fail("truncated \\u escape");
    std::uint32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = text[pos + static_cast<std::size_t>(i)];
      std::uint32_t digit = 0;
      if (c >= '0' && c <= '9') {
        digit = static_cast<std::uint32_t>(c - '0');
      } else if (c >= 'a' && c <= 'f') {
        digit = static_cast<std::uint32_t>(c - 'a') + 10u;
      } else if (c >= 'A' && c <= 'F') {
        digit = static_cast<std::uint32_t>(c - 'A') + 10u;
      } else {
        return fail("non-hex digit in \\u escape");
      }
      value = (value << 4) | digit;
    }
    pos += 4;
    *out = value;
    return true;
  }

  [[nodiscard]] bool parseNumber(JsonValue* out) {
    const std::size_t begin = pos;
    if (!atEnd() && peek() == '-') ++pos;
    // Integer part: 0, or nonzero followed by digits. A leading '+' or a leading zero is not JSON.
    if (atEnd()) return fail("truncated number");
    if (peek() == '0') {
      ++pos;
    } else if (peek() >= '1' && peek() <= '9') {
      while (!atEnd() && peek() >= '0' && peek() <= '9') ++pos;
    } else {
      return fail("unexpected character");
    }
    if (!atEnd() && peek() == '.') {
      ++pos;
      if (atEnd() || peek() < '0' || peek() > '9') return fail("fraction without digits");
      while (!atEnd() && peek() >= '0' && peek() <= '9') ++pos;
    }
    if (!atEnd() && (peek() == 'e' || peek() == 'E')) {
      ++pos;
      if (!atEnd() && (peek() == '+' || peek() == '-')) ++pos;
      if (atEnd() || peek() < '0' || peek() > '9') return fail("exponent without digits");
      while (!atEnd() && peek() >= '0' && peek() <= '9') ++pos;
    }
    const std::string numberText(text.substr(begin, pos - begin));
    errno = 0;
    char* endPtr = nullptr;
    const double value = std::strtod(numberText.c_str(), &endPtr);
    if (errno == ERANGE || endPtr != numberText.c_str() + numberText.size()) {
      return fail("malformed number");
    }
    out->type = JsonValue::Type::Number;
    out->number = value;
    return true;
  }
};

}  // namespace

bool appendUtf8(std::string* out, std::uint32_t codePoint) {
  if (codePoint <= 0x7Fu) {
    out->push_back(static_cast<char>(codePoint));
    return true;
  }
  if (codePoint <= 0x7FFu) {
    out->push_back(static_cast<char>(0xC0u | (codePoint >> 6)));
    out->push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    return true;
  }
  if (codePoint >= 0xD800u && codePoint <= 0xDFFFu) return false;
  if (codePoint <= 0xFFFFu) {
    out->push_back(static_cast<char>(0xE0u | (codePoint >> 12)));
    out->push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    return true;
  }
  if (codePoint <= 0x10FFFFu) {
    out->push_back(static_cast<char>(0xF0u | (codePoint >> 18)));
    out->push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
    return true;
  }
  return false;
}

bool parseJson(std::string_view text, JsonValue* out, std::string* error) {
  if (error != nullptr) error->clear();
  if (out == nullptr) {
    if (error != nullptr) *error = "json: no destination";
    return false;
  }
  *out = JsonValue{};
  if (text.size() > kMaxJsonBytes) {
    if (error != nullptr) *error = "json: document is larger than the " + std::to_string(kMaxJsonBytes) + " byte limit";
    return false;
  }
  // A UTF-8 BOM is common on files written by Windows tools; it is not part of the grammar, so strip it
  // rather than failing a feed whose only fault is the editor that wrote it.
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
      static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
    text.remove_prefix(3);
  }
  Parser parser;
  parser.text = text;
  parser.error = error;
  if (!parser.parseValue(out)) return false;
  parser.skipWhitespace();
  if (!parser.atEnd()) return parser.fail("trailing characters after the document");
  return true;
}

bool parseJsonFile(const std::filesystem::path& path, JsonValue* out, std::string* error) {
  if (error != nullptr) error->clear();
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec) {
    if (error != nullptr) *error = "json: cannot read " + akseq::base::pathText(path) + " (" + ec.message() + ")";
    return false;
  }
  if (size > kMaxJsonBytes) {
    if (error != nullptr) *error = "json: " + akseq::base::pathText(path) + " is larger than the document limit";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    if (error != nullptr) *error = "json: cannot open " + akseq::base::pathText(path);
    return false;
  }
  std::string text(static_cast<std::size_t>(size), '\0');
  if (size > 0) in.read(text.data(), static_cast<std::streamsize>(size));
  if (!in && size > 0) {
    if (error != nullptr) *error = "json: short read on " + akseq::base::pathText(path);
    return false;
  }
  return parseJson(text, out, error);
}

const JsonValue* JsonValue::find(std::string_view key) const {
  if (type != Type::Object) return nullptr;
  for (const JsonMember& member : object) {
    if (member.first == key) return &member.second;
  }
  return nullptr;
}

bool JsonValue::findString(std::string_view key, std::string* out) const {
  const JsonValue* value = find(key);
  if (value == nullptr || value->type != Type::String) return false;
  if (out != nullptr) *out = value->string;
  return true;
}

bool JsonValue::findNumber(std::string_view key, double* out) const {
  const JsonValue* value = find(key);
  if (value == nullptr || value->type != Type::Number) return false;
  if (out != nullptr) *out = value->number;
  return true;
}

bool JsonValue::findBool(std::string_view key, bool* out) const {
  const JsonValue* value = find(key);
  if (value == nullptr || value->type != Type::Bool) return false;
  if (out != nullptr) *out = value->boolean;
  return true;
}

bool JsonValue::findArray(std::string_view key, const std::vector<JsonValue>** out) const {
  const JsonValue* value = find(key);
  if (value == nullptr || value->type != Type::Array) return false;
  if (out != nullptr) *out = &value->array;
  return true;
}

bool JsonValue::findUint64(std::string_view key, std::uint64_t* out) const {
  const JsonValue* value = find(key);
  if (value == nullptr || value->type != Type::Number) return false;
  // Doubles are exact up to 2^53, which is far past any release-asset size (GitHub's per-asset limit is 2 GiB),
  // so the fractional test is the only one that matters here. The range check keeps the cast below defined even
  // for a hostile feed that writes 1e300.
  constexpr double kMaxExactInteger = 9007199254740992.0;  // 2^53
  if (value->number < 0.0 || value->number > kMaxExactInteger) return false;
  const double rounded = static_cast<double>(static_cast<std::uint64_t>(value->number));
  if (rounded != value->number) return false;
  if (out != nullptr) *out = static_cast<std::uint64_t>(value->number);
  return true;
}

}  // namespace akseq::update
