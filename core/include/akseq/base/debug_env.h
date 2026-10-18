// IS A DEBUG ENVIRONMENT VARIABLE SET?
//
// Several probes in this project gate on environment variables (`AKSEQ_NES_ENV_DEBUG`,
// `AKSEQ_TEST_TIMING_DEBUG`, ...). `std::getenv` is deprecated by MSVC (C4996) because it is not
// thread-safe, and this project's bar is ZERO warnings, so the check goes through the CRT's replacement.
// `_dupenv_s` allocates, which is why the buffer is freed here and a caller only ever sees the boolean.
//
// This is a debug gate, not a hot path, and it is deliberately header-only so a probe costs nothing to
// add and nothing to link.
#pragma once

#include <cstdlib>
#include <string>

namespace akseq::base {

[[nodiscard]] inline bool debugEnvSet(const char* name) noexcept {
#if defined(_MSC_VER)
  char* value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0) return false;
  const bool present = value != nullptr && value[0] != '\0';
  std::free(value);
  return present;
#else
  const char* value = std::getenv(name);
  return value != nullptr && value[0] != '\0';
#endif
}

// THE VALUE OF A DEBUG VARIABLE, for the gates that take a NUMBER rather than a flag (which tab a
// capture should open on, how many frames a probe should render). Empty when the variable is unset,
// so a caller can tell "not asked" from "asked for zero". Same CRT rationale as above: the value is
// copied out and the CRT's buffer is freed, so a caller never sees a raw `getenv` pointer.
[[nodiscard]] inline std::string debugEnvValue(const char* name) {
#if defined(_MSC_VER)
  char* value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return {};
  std::string out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv(name);
  return value == nullptr ? std::string() : std::string(value);
#endif
}

}  // namespace akseq::base
