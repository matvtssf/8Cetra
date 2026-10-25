#include "akseq/config/instrument_names.h"

#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>

namespace akseq::config {
namespace {

bool isSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

void skipSpace(const std::string& text, std::size_t& i) {
  while (i < text.size() && isSpace(text[i])) ++i;
}

// Reads a JSON string. Returns false rather than throwing, so one bad entry cannot take the file with
// it. Unknown escapes are passed through as the escaped character, which is the tolerant choice: the
// names are ASCII instrument labels and the alternative is discarding a name that is nearly right.
bool readString(const std::string& text, std::size_t& i, std::string& out) {
  skipSpace(text, i);
  if (i >= text.size() || text[i] != '"') return false;
  ++i;
  out.clear();
  while (i < text.size()) {
    const char c = text[i++];
    if (c == '"') return true;
    if (c != '\\') {
      out.push_back(c);
      continue;
    }
    if (i >= text.size()) return false;
    const char esc = text[i++];
    switch (esc) {
      case 'n': out.push_back('\n'); break;
      case 't': out.push_back('\t'); break;
      case 'r': out.push_back('\r'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'u': {
        // A BMP code point. Encoded as UTF-8 so a Japanese name in a hand-made file still displays.
        if (i + 4 > text.size()) return false;
        unsigned value = 0;
        for (int k = 0; k < 4; ++k) {
          const char h = text[i + static_cast<std::size_t>(k)];
          value <<= 4;
          if (h >= '0' && h <= '9') {
            value |= static_cast<unsigned>(h - '0');
          } else if (h >= 'a' && h <= 'f') {
            value |= static_cast<unsigned>(h - 'a' + 10);
          } else if (h >= 'A' && h <= 'F') {
            value |= static_cast<unsigned>(h - 'A' + 10);
          } else {
            return false;
          }
        }
        i += 4;
        if (value < 0x80) {
          out.push_back(static_cast<char>(value));
        } else if (value < 0x800) {
          out.push_back(static_cast<char>(0xC0 | (value >> 6)));
          out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
        } else {
          out.push_back(static_cast<char>(0xE0 | (value >> 12)));
          out.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
          out.push_back(static_cast<char>(0x80 | (value & 0x3F)));
        }
        break;
      }
      default: out.push_back(esc); break;
    }
  }
  return false;  // unterminated
}

// An index. The keys are JSON strings, so this parses a decimal integer out of one and rejects
// anything else - a name keyed by a word would otherwise silently become index 0.
bool parseIndex(const std::string& key, int& out) {
  if (key.empty() || key.size() > 9) return false;
  std::size_t i = 0;
  bool negative = false;
  if (key[0] == '-') {
    negative = true;
    i = 1;
  }
  if (i >= key.size()) return false;
  long value = 0;
  for (; i < key.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(key[i]))) return false;
    value = value * 10 + (key[i] - '0');
  }
  out = static_cast<int>(negative ? -value : value);
  return true;
}

}  // namespace

std::string InstrumentNames::defaultPathFor(const std::string& bankDir) {
  if (bankDir.empty()) return "names.json";
  const char last = bankDir.back();
  if (last == '/' || last == '\\') return bankDir + "names.json";
  return bankDir + "/names.json";
}

std::filesystem::path InstrumentNames::defaultPathFor(const std::filesystem::path& bankDir) {
  // The native-path form: no narrowing, so a song folder whose name is outside the ANSI code page still
  // reaches the file.
  if (bankDir.empty()) return std::filesystem::path("names.json");
  return bankDir / "names.json";
}

void InstrumentNames::set(int index, std::string name) { names_[index] = std::move(name); }

const std::string& InstrumentNames::find(int index) const {
  static const std::string empty;
  const auto found = names_.find(index);
  return found == names_.end() ? empty : found->second;
}

bool InstrumentNames::loadFile(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  loadText(buffer.str());
  return true;
}

bool InstrumentNames::loadFile(const std::filesystem::path& path) {
  // Native-path overload: ifstream's path constructor is the wide Win32 open, so the name is not narrowed
  // through the ANSI code page the way the std::string overload's is. Same body otherwise, deliberately.
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  std::ostringstream buffer;
  buffer << in.rdbuf();
  loadText(buffer.str());
  return true;
}

bool InstrumentNames::loadText(const std::string& text) {
  names_.clear();
  skipped_ = 0;
  std::size_t i = 0;
  skipSpace(text, i);
  if (i >= text.size() || text[i] != '{') {
    // Not an object. Nothing to read, but not a crash either.
    if (!text.empty()) ++skipped_;
    return true;
  }
  ++i;
  while (true) {
    skipSpace(text, i);
    if (i >= text.size()) break;  // truncated: keep what was read
    if (text[i] == '}') break;
    if (text[i] == ',') {
      ++i;
      continue;
    }
    if (text[i] != '"') {
      // Something that is not a key. Step over it rather than abandoning the rest of the file.
      ++skipped_;
      ++i;
      continue;
    }
    std::string key;
    if (!readString(text, i, key)) {
      ++skipped_;
      continue;
    }
    skipSpace(text, i);
    if (i >= text.size() || text[i] != ':') {
      ++skipped_;
      continue;
    }
    ++i;
    std::string value;
    if (!readString(text, i, value)) {
      ++skipped_;
      continue;
    }
    int index = 0;
    if (!parseIndex(key, index)) {
      ++skipped_;
      continue;
    }
    names_[index] = value;
  }
  return true;
}

}  // namespace akseq::config
