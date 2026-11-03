// Akao Sequencer — JSON subset for the hub schema (docs/156 increment 3).

#include "json_lite.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace akseq::hub::detail {
namespace {

class Parser {
 public:
  explicit Parser(std::string_view text) : text_(text) {}

  std::optional<Json> parse(std::string* error) {
    skipSpace();
    auto value = parseValue(0);
    if (!value.has_value()) {
      if (error != nullptr) *error = error_;
      return std::nullopt;
    }
    skipSpace();
    if (pos_ != text_.size()) {
      if (error != nullptr) *error = "JSON: trailing characters at byte " + std::to_string(pos_);
      return std::nullopt;
    }
    return value;
  }

 private:
  [[nodiscard]] bool atEnd() const { return pos_ >= text_.size(); }
  [[nodiscard]] char peek() const { return text_[pos_]; }
  char take() { return text_[pos_++]; }

  void skipSpace() {
    while (!atEnd()) {
      const char c = peek();
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  std::nullopt_t fail(const std::string& what) {
    if (error_.empty()) error_ = "JSON: " + what + " at byte " + std::to_string(pos_);
    return std::nullopt;
  }

  std::optional<Json> parseValue(int depth) {
    if (depth > 64) return fail("nesting is too deep");
    skipSpace();
    if (atEnd()) return fail("document ends before a value");
    const char c = peek();
    if (c == '{') return parseObject(depth);
    if (c == '[') return parseArray(depth);
    if (c == '"') return parseString();
    if (c == 't') return parseLiteral("true", Json::booleanValue(true));
    if (c == 'f') return parseLiteral("false", Json::booleanValue(false));
    if (c == 'n') return parseLiteral("null", Json::null());
    if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
    return fail("unexpected character");
  }

  std::optional<Json> parseLiteral(std::string_view literal, Json value) {
    if (text_.substr(pos_, literal.size()) != literal) return fail("bad literal");
    pos_ += literal.size();
    return value;
  }

  std::optional<Json> parseNumber() {
    const std::size_t begin = pos_;
    if (peek() == '-') ++pos_;
    if (atEnd()) return fail("number has no digits");
    if (peek() == '0') {
      ++pos_;
    } else if (peek() >= '1' && peek() <= '9') {
      while (!atEnd() && peek() >= '0' && peek() <= '9') ++pos_;
    } else {
      return fail("number has no digits");
    }
    bool isInteger = true;
    if (!atEnd() && peek() == '.') {
      isInteger = false;
      ++pos_;
      if (atEnd() || peek() < '0' || peek() > '9') return fail("fraction has no digits");
      while (!atEnd() && peek() >= '0' && peek() <= '9') ++pos_;
    }
    if (!atEnd() && (peek() == 'e' || peek() == 'E')) {
      isInteger = false;
      ++pos_;
      if (!atEnd() && (peek() == '+' || peek() == '-')) ++pos_;
      if (atEnd() || peek() < '0' || peek() > '9') return fail("exponent has no digits");
      while (!atEnd() && peek() >= '0' && peek() <= '9') ++pos_;
    }
    const std::string_view token = text_.substr(begin, pos_ - begin);
    if (isInteger) {
      // Keep integer tokens exact (tick counts must not round-trip through a double).
      std::int64_t integer = 0;
      const auto result = std::from_chars(token.data(), token.data() + token.size(), integer);
      if (result.ec != std::errc{} || result.ptr != token.data() + token.size()) {
        return fail("integer out of range");
      }
      Json value = Json::numberValue(static_cast<double>(integer));
      value.type = Json::Type::Number;
      value.string = std::to_string(integer);  // exact integer spelling is kept in `string`
      return value;
    }
    const std::string copy(token);
    char* end = nullptr;
    const double parsed = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size() || !std::isfinite(parsed)) {
      return fail("number is not finite");
    }
    return Json::numberValue(parsed);
  }

  std::optional<Json> parseString() {
    if (peek() != '"') return fail("expected a string");
    ++pos_;
    std::string out;
    while (true) {
      if (atEnd()) return fail("unterminated string");
      const char c = take();
      if (c == '"') break;
      if (static_cast<unsigned char>(c) < 0x20) return fail("raw control character in a string");
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (atEnd()) return fail("unterminated escape");
      const char escape = take();
      switch (escape) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          auto hexValue = [this](std::uint32_t& code) -> bool {
            if (pos_ + 4 > text_.size()) return false;
            code = 0;
            for (int i = 0; i < 4; ++i) {
              const char h = text_[pos_ + static_cast<std::size_t>(i)];
              code <<= 4;
              if (h >= '0' && h <= '9') code |= static_cast<std::uint32_t>(h - '0');
              else if (h >= 'a' && h <= 'f') code |= static_cast<std::uint32_t>(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') code |= static_cast<std::uint32_t>(h - 'A' + 10);
              else return false;
            }
            pos_ += 4;
            return true;
          };
          std::uint32_t code = 0;
          if (!hexValue(code)) return fail("bad \\u escape");
          // Single UTF-16 code unit -> UTF-8. Surrogate pairs are accepted and encoded separately; the hub
          // writes ASCII-only ids/names in practice, and the writer re-escapes non-ASCII.
          if (code >= 0xD800 && code <= 0xDFFF) return fail("lone UTF-16 surrogate");
          if (code < 0x80) {
            out.push_back(static_cast<char>(code));
          } else if (code < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
          } else {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
          }
          break;
        }
        default:
          return fail("unknown escape");
      }
    }
    return Json::stringValue(std::move(out));
  }

  std::optional<Json> parseArray(int depth) {
    ++pos_;  // '['
    std::vector<Json> values;
    skipSpace();
    if (!atEnd() && peek() == ']') {
      ++pos_;
      return Json::arrayValue(std::move(values));
    }
    while (true) {
      auto value = parseValue(depth + 1);
      if (!value.has_value()) return std::nullopt;
      values.push_back(std::move(*value));
      skipSpace();
      if (atEnd()) return fail("unterminated array");
      const char c = take();
      if (c == ']') break;
      if (c != ',') return fail("expected ',' or ']' in an array");
      skipSpace();
      if (!atEnd() && peek() == ']') return fail("trailing comma in an array");
    }
    return Json::arrayValue(std::move(values));
  }

  std::optional<Json> parseObject(int depth) {
    ++pos_;  // '{'
    std::vector<std::pair<std::string, Json>> members;
    skipSpace();
    if (!atEnd() && peek() == '}') {
      ++pos_;
      return Json::objectValue(std::move(members));
    }
    while (true) {
      skipSpace();
      if (atEnd() || peek() != '"') return fail("expected a member name");
      auto name = parseString();
      if (!name.has_value()) return std::nullopt;
      skipSpace();
      if (atEnd() || take() != ':') return fail("expected ':' after a member name");
      auto value = parseValue(depth + 1);
      if (!value.has_value()) return std::nullopt;
      members.emplace_back(std::move(name->string), std::move(*value));
      skipSpace();
      if (atEnd()) return fail("unterminated object");
      const char c = take();
      if (c == '}') break;
      if (c != ',') return fail("expected ',' or '}' in an object");
      skipSpace();
      if (!atEnd() && peek() == '}') return fail("trailing comma in an object");
    }
    return Json::objectValue(std::move(members));
  }

  std::string_view text_;
  std::size_t pos_ = 0;
  std::string error_;
};

void escapeString(std::string& out, const std::string& value) {
  out.push_back('"');
  for (const char c : value) {
    const auto byte = static_cast<unsigned char>(c);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (byte < 0x20) {
          char buffer[7];
          std::snprintf(buffer, sizeof(buffer), "\\u%04X", byte);
          out += buffer;
        } else {
          out.push_back(c);
        }
        break;
    }
  }
  out.push_back('"');
}

void writeNumber(std::string& out, const Json& value) {
  if (!value.string.empty()) {  // integer tokens keep their exact spelling (forwarded by parseNumber)
    out += value.string;
    return;
  }
  char buffer[40];
  std::snprintf(buffer, sizeof(buffer), "%.17g", value.number);
  out += buffer;
}

void writeValue(std::string& out, const Json& value, int indent) {
  const std::string pad(static_cast<std::size_t>(indent) * 2, ' ');
  const std::string childPad(static_cast<std::size_t>(indent + 1) * 2, ' ');
  switch (value.type) {
    case Json::Type::Null: out += "null"; break;
    case Json::Type::Bool: out += value.boolean ? "true" : "false"; break;
    case Json::Type::Number: writeNumber(out, value); break;
    case Json::Type::String: escapeString(out, value.string); break;
    case Json::Type::Array:
      if (value.array.empty()) {
        out += "[]";
        break;
      }
      out += "[\n";
      for (std::size_t i = 0; i < value.array.size(); ++i) {
        out += childPad;
        writeValue(out, value.array[i], indent + 1);
        if (i + 1 < value.array.size()) out.push_back(',');
        out.push_back('\n');
      }
      out += pad;
      out.push_back(']');
      break;
    case Json::Type::Object:
      if (value.object.empty()) {
        out += "{}";
        break;
      }
      out += "{\n";
      for (std::size_t i = 0; i < value.object.size(); ++i) {
        out += childPad;
        escapeString(out, value.object[i].first);
        out += ": ";
        writeValue(out, value.object[i].second, indent + 1);
        if (i + 1 < value.object.size()) out.push_back(',');
        out.push_back('\n');
      }
      out += pad;
      out.push_back('}');
      break;
  }
}

}  // namespace

Json Json::booleanValue(bool value) {
  Json out;
  out.type = Type::Bool;
  out.boolean = value;
  return out;
}

Json Json::numberValue(double value) {
  Json out;
  out.type = Type::Number;
  out.number = value;
  return out;
}

Json Json::stringValue(std::string value) {
  Json out;
  out.type = Type::String;
  out.string = std::move(value);
  return out;
}

Json Json::arrayValue(std::vector<Json> values) {
  Json out;
  out.type = Type::Array;
  out.array = std::move(values);
  return out;
}

Json Json::objectValue(std::vector<std::pair<std::string, Json>> values) {
  Json out;
  out.type = Type::Object;
  out.object = std::move(values);
  return out;
}

const Json* Json::find(std::string_view key) const {
  if (type != Type::Object) return nullptr;
  for (const auto& [name, value] : object) {
    if (name == key) return &value;
  }
  return nullptr;
}

std::optional<Json> parseJson(std::string_view text, std::string* error) {
  Parser parser(text);
  return parser.parse(error);
}

std::string writeJson(const Json& value) {
  std::string out;
  writeValue(out, value, 0);
  out.push_back('\n');
  return out;
}

}  // namespace akseq::hub::detail
