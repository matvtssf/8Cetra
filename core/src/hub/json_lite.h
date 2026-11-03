// Akao Sequencer — a minimal, strict JSON subset for the hub schema (internal; docs/156 increment 3).
//
// WHY HAND-WRITTEN. The core has no JSON dependency and the hub file is the interchange the ordered H2 work
// is built on; adding a parser dependency for one schema was judged worse than a small parser that only
// accepts the subset this writer emits (objects, arrays, strings, numbers, booleans, null). It is strict on
// purpose: trailing garbage, a trailing comma, a wrong type or a truncated document is an error with the byte
// offset, never a silently repaired value.

#ifndef AKSEQ_HUB_JSON_LITE_H
#define AKSEQ_HUB_JSON_LITE_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::hub::detail {

struct Json {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string string;
  std::vector<Json> array;
  std::vector<std::pair<std::string, Json>> object;

  static Json null() { return {}; }
  static Json booleanValue(bool value);
  static Json numberValue(double value);
  static Json stringValue(std::string value);
  static Json arrayValue(std::vector<Json> values);
  static Json objectValue(std::vector<std::pair<std::string, Json>> values);

  // A required/optional member of an object; nullptr when this is not an object or the key is absent.
  [[nodiscard]] const Json* find(std::string_view key) const;
};

// Parse one JSON document. `error` gets the byte offset and the reason on failure.
[[nodiscard]] std::optional<Json> parseJson(std::string_view text, std::string* error = nullptr);

// Deterministic pretty writer: two-space indent, members in insertion order, no trailing commas.
[[nodiscard]] std::string writeJson(const Json& value);

}  // namespace akseq::hub::detail

#endif  // AKSEQ_HUB_JSON_LITE_H
