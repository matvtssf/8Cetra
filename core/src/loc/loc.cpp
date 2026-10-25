#include "akseq/loc/loc.h"

#include "akseq/loc/loc_catalog_generated.h"

#include <algorithm>
#include <cstdio>

namespace akseq::loc {
namespace {

Locale g_locale = Locale::English;

// Replace every `{name}` with its value. Done by scanning rather than by repeated string::replace so
// a value that itself contains braces cannot be re-substituted.
std::string substitute(std::string_view text, std::span<const Substitution> values) {
  std::string out;
  out.reserve(text.size() + 32);
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] != '{') {
      out.push_back(text[i++]);
      continue;
    }
    const std::size_t close = text.find('}', i + 1);
    if (close == std::string_view::npos) {
      out.append(text.substr(i));
      break;
    }
    const std::string_view name = text.substr(i + 1, close - i - 1);
    const Substitution* found = nullptr;
    for (const auto& value : values) {
      if (value.name == name) {
        found = &value;
        break;
      }
    }
    if (found != nullptr) {
      out.append(found->value);
    } else {
      // An unresolved placeholder is left visible rather than silently deleted: a missing
      // substitution is a bug, and an empty gap hides it.
      out.append(text.substr(i, close - i + 1));
    }
    i = close + 1;
  }
  return out;
}

}  // namespace

std::span<const Entry> catalog() noexcept { return kCatalog; }

void setLocale(Locale locale) noexcept { g_locale = locale; }
Locale locale() noexcept { return g_locale; }

const char* localeName(Locale locale) noexcept {
  return locale == Locale::Japanese ? "ja" : "en";
}

const Entry* find(std::string_view key) noexcept {
  const auto table = catalog();
  const auto it = std::lower_bound(table.begin(), table.end(), key,
                                   [](const Entry& entry, std::string_view wanted) {
                                     return entry.key < wanted;
                                   });
  if (it == table.end() || it->key != key) return nullptr;
  return &*it;
}

std::string_view text(const Entry& entry, Locale locale) noexcept {
  if (locale == Locale::Japanese && !entry.ja.empty()) return entry.ja;
  return entry.en;
}

// ONE IMPLEMENTATION, THREE ENTRY POINTS. `tr(key)` used to forward to the initializer-list overload as
// `tr(key, {})`; with a span overload added, that call would be ambiguous, so the work lives here and every
// public form forwards explicitly.
std::string translate(std::string_view key, std::span<const Substitution> values) {
  const Entry* entry = find(key);
  if (entry == nullptr) {
    // Loud, not plausible. See the header: a silent fallback ships.
    return "\xE2\x9F\xA6" + std::string(key) + "\xE2\x9F\xA7";  // U+27E6 key U+27E7
  }
  return substitute(text(*entry, g_locale), values);
}

std::string tr(std::string_view key) { return translate(key, {}); }

std::string tr(std::string_view key, std::initializer_list<Substitution> values) {
  return translate(key, std::span<const Substitution>(values.begin(), values.size()));
}

std::string tr(std::string_view key, std::span<const Substitution> values) {
  return translate(key, values);
}

std::string trPlural(std::string_view key, long long count,
                     std::initializer_list<Substitution> values) {
  if (count == 1) {
    std::string singular(key);
    singular += ".one";
    if (find(singular) != nullptr) return tr(singular, values);
  }
  return tr(key, values);
}

}  // namespace akseq::loc
