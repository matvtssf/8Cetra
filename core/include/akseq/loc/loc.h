// Akao Sequencer — localization (docs/07).
//
// Translations live in `locales/en.txt` and `locales/ja.txt`, which are the SOURCE OF TRUTH and are
// toolkit-neutral on purpose: the UI toolkit is still an open decision (OQ-1), so encoding the
// translations in a toolkit-specific format would invalidate them the moment the toolkit changed.
// `tools/locgen` reads those catalogs and emits `loc_catalog_generated.h` into the BUILD TREE at build
// time (audit 04 B-05: it used to be written into core/include and checked in, so a build mutated a tracked
// source file). `tests/loc_catalog.cpp` fails when the generated table and the catalogs disagree, so the
// table cannot silently drift from the source of truth.
//
// Two rules that are easy to get wrong and are enforced rather than documented:
//
//   * A KEY MISSING FROM JAPANESE DOES NOT FALL BACK TO ENGLISH. It renders as `⟦key⟧`. A silent
//     English fallback in a Japanese build is invisible in testing and ships (docs/07 §7.2, L-1).
//   * PLACEHOLDERS ARE NAMED, never positional, so a translator can reorder clauses without breaking
//     the substitution. `tr(key, {{"count", n}})`.
//
// Error CODES stay stable and untranslated (docs/07 §7.4); these are the sentences beside them, so a
// test can assert on the code and not become locale-dependent.

#pragma once

#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

namespace akseq::loc {

enum class Locale { English, Japanese };

struct Entry {
  std::string_view key;
  std::string_view en;
  std::string_view ja;
};

// The generated catalog. Sorted by key.
[[nodiscard]] std::span<const Entry> catalog() noexcept;

void setLocale(Locale locale) noexcept;
[[nodiscard]] Locale locale() noexcept;
[[nodiscard]] const char* localeName(Locale locale) noexcept;

// A named placeholder value, e.g. {"count", "3"} for `{count}`.
struct Substitution {
  std::string_view name;
  std::string value;
};

// Translate, with no substitutions. A key that is not in the catalog renders as `⟦key⟧`.
[[nodiscard]] std::string tr(std::string_view key);
[[nodiscard]] std::string tr(std::string_view key, std::initializer_list<Substitution> values);
// The same, for a caller that builds its substitution list at runtime (the `--ui-strings` report does, so
// one loop can fill every key's holes instead of a switch over the hole count).
[[nodiscard]] std::string tr(std::string_view key, std::span<const Substitution> values);

// Plural selection. `key` is the "other" form and `key.one` the singular; a catalog that does not
// provide `key.one` uses `key` for every count, which is how Japanese works. The count itself is
// supplied by the caller as a substitution, so the sentence owns its own word order.
[[nodiscard]] std::string trPlural(std::string_view key, long long count,
                                   std::initializer_list<Substitution> values);

// Exposed for the catalog test: does this key exist, and what is its text in a given locale?
[[nodiscard]] const Entry* find(std::string_view key) noexcept;
[[nodiscard]] std::string_view text(const Entry& entry, Locale locale) noexcept;

}  // namespace akseq::loc
