// Akao Sequencer — shared harness for the chip-layer tests (docs/04 §4.9, unit level).
//
// No test framework: these tests must be buildable, runnable and readable without a dependency, and
// every one of them must need no fixtures (docs/04 §4.10). A test binary prints one line per check,
// a summary, and exits non-zero on the first failure class it finds.
//
// There is deliberately no SKIP path here yet: every chip test is synthetic. If a fixture-dependent
// test is ever added to this directory it must exit with code 3 when its fixtures are absent, which
// CTest reports as SKIPPED (docs/04 §4.5) — a skipped test is never a passing test.

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace akseq::chip::test {

inline int g_checks = 0;
inline int g_failures = 0;

inline void reportFail(const char* file, int line, const char* what) {
  ++g_failures;
  std::printf("  FAIL %s:%d  %s\n", file, line, what);
}

inline void check(bool condition, const char* file, int line, const char* what) {
  ++g_checks;
  if (!condition) reportFail(file, line, what);
}

template <class A, class B>
void checkEq(A actual, B expected, const char* file, int line, const char* what) {
  ++g_checks;
  // Compare in a wider common type rather than in A and B directly. A literal `0` or `5` at a call
  // site would otherwise make this a mixed signed/unsigned comparison, which /W4 reports as C4389 —
  // a warning about the test harness, not about the code under test.
  const auto widen = [](auto value) -> long long { return static_cast<long long>(value); };
  if (widen(actual) != widen(expected)) {
    ++g_failures;
    std::printf("  FAIL %s:%d  %s: got %lld, want %lld\n", file, line, what, widen(actual),
                widen(expected));
  }
}

inline int finish(const char* suite) {
  std::printf("%s: %d checks, %d failures\n", suite, g_checks, g_failures);
  if (g_failures != 0) {
    std::printf("%s: FAILED\n", suite);
    return 1;
  }
  std::printf("%s: OK\n", suite);
  return 0;
}

// Report a test that could not run for an environment reason rather than a product reason. Exit 3 is
// the code CTest maps to SKIPPED via SKIP_RETURN_CODE; used only by future fixture-dependent tests.
inline void skipUnavailable(const char* suite, const char* reason) {
  std::printf("%s: SKIPPED (%s)\n", suite, reason);
  std::exit(3);
}

}  // namespace akseq::chip::test

#define AKSEQ_CHECK(cond) ::akseq::chip::test::check((cond), __FILE__, __LINE__, #cond)
#define AKSEQ_CHECK_EQ(actual, expected) \
  ::akseq::chip::test::checkEq((actual), (expected), __FILE__, __LINE__, #actual " == " #expected)
