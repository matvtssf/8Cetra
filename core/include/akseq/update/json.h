// A SMALL JSON READER FOR THE UPDATE FEED (docs/146).
//
// WHY THIS EXISTS AT ALL. The update check has to read two things over the network: the GitHub Releases
// API answer and the release's own file manifest. Both are JSON, and the project has no JSON dependency:
// the two places that read JSON today (`instruments.json`, `sample_library.json`) open the text and pick
// fields with a hand-written scanner specialised to their own document. That is fine for a file the user
// writes, and wrong for a remote document whose shape we do not control: a field order change, an escaped
// quote or an array would silently misread instead of failing.
//
// So this is a deliberately small, strict JSON DOM: no comments, no trailing commas, no NaN, a depth cap,
// a size cap. It is READ-ONLY (nothing here writes JSON) and it never throws -- the caller gets a bool and
// an error string naming the byte offset, because a remote feed that will not parse should produce one
// clear line in the update log, not a crash dialog.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::update {

struct JsonValue;

using JsonMember = std::pair<std::string, JsonValue>;

// One JSON value. The variant is hand-rolled rather than std::variant so a nested value is trivially
// copyable and no visitor boilerplate is needed on the reading side.
struct JsonValue {
  enum class Type : std::uint8_t { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolean = false;
  double number = 0.0;
  std::string string;
  std::vector<JsonValue> array;
  std::vector<JsonMember> object;

  [[nodiscard]] bool isNull() const { return type == Type::Null; }
  [[nodiscard]] bool isBool() const { return type == Type::Bool; }
  [[nodiscard]] bool isNumber() const { return type == Type::Number; }
  [[nodiscard]] bool isString() const { return type == Type::String; }
  [[nodiscard]] bool isArray() const { return type == Type::Array; }
  [[nodiscard]] bool isObject() const { return type == Type::Object; }

  // Object member lookup; nullptr when this is not an object or the key is absent. The returned pointer is
  // owned by this value, so callers must not keep it after the document moves.
  [[nodiscard]] const JsonValue* find(std::string_view key) const;

  // Typed lookups: false when the key is absent or its value has a different type. A wrong type is treated
  // exactly like absence, because the feed parser reports "this release has no usable asset" either way.
  [[nodiscard]] bool findString(std::string_view key, std::string* out) const;
  [[nodiscard]] bool findNumber(std::string_view key, double* out) const;
  [[nodiscard]] bool findBool(std::string_view key, bool* out) const;
  [[nodiscard]] bool findArray(std::string_view key, const std::vector<JsonValue>** out) const;

  // Non-negative integer convenience for byte counts and HTTP statuses; refuses fractional or out-of-range
  // numbers so a `size: 1.5` in a broken feed becomes "no size" rather than a truncated value.
  [[nodiscard]] bool findUint64(std::string_view key, std::uint64_t* out) const;
};

// The caps are policy, not tuning: a feed is a few KiB and a manifest a few hundred, so anything past these
// is either a mistake or an attempt to make the updater allocate. Exposed so a test can pin them.
inline constexpr std::size_t kMaxJsonBytes = 8ull * 1024 * 1024;
inline constexpr int kMaxJsonDepth = 64;

// Parse one complete JSON document. `error` receives a message naming the byte offset on failure and is
// cleared on success. Leading whitespace and a UTF-8 BOM are accepted; anything after the root value other
// than whitespace is a syntax error.
bool parseJson(std::string_view text, JsonValue* out, std::string* error);

// Parse a file, bounded by kMaxJsonBytes. Missing/unreadable file and parse failure are both errors.
bool parseJsonFile(const std::filesystem::path& path, JsonValue* out, std::string* error);

// UTF-8 encoding of a code point (used by the string scanner and by anything that has to hand a manifest
// path back to the OS). Returns false for a value that is not a Unicode scalar.
bool appendUtf8(std::string* out, std::uint32_t codePoint);

}  // namespace akseq::update
