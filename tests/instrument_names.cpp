// Akao Sequencer — the articulation-name file.
//
// The names come from the user, transcribed from the 1998 PC port by ear against the audition renders.
// That makes this USER-AUTHORED DATA, and the checks below are about the ways hand-written data goes
// wrong rather than the happy path: a stray comma, a half-finished line, a key that is not a number, a
// file truncated mid-entry. None of those may throw, and none may discard the entries that were fine -
// the same rule the settings file follows, for the same reason.
//
// Fixture-free: text in, names out.

#include "akseq/config/instrument_names.h"

#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

void checkEquals(const std::string& got, const std::string& want, const std::string& what) {
  check(got == want, what + " (got \"" + got + "\", want \"" + want + "\")");
}

}  // namespace

int main() {
  using akseq::config::InstrumentNames;

  std::printf("articulation names\n");

  // The real shape, which is what tools/sample_namer.py writes.
  {
    InstrumentNames names;
    names.loadText("{\n \"0\": \"Sine Wave Mid\",\n \"1\": \"Bsine\",\n \"43\": \"Hstr\"\n}");
    check(names.size() == 3, "three entries read");
    checkEquals(names.find(0), "Sine Wave Mid", "index 0");
    checkEquals(names.find(43), "Hstr", "index 43");
    checkEquals(names.find(42), "", "an unnamed index reads as empty, not as a neighbour");
    check(names.skipped() == 0, "a well-formed file skips nothing");
  }

  // THE POINT OF THE WHOLE CLASS: one bad entry must not cost the good ones. Each case below is a
  // shape a person actually types.
  {
    InstrumentNames names;
    names.loadText("{\"0\": \"Good\", , \"1\": , \"2\": \"AlsoGood\", \"three\": \"Nope\", }");
    checkEquals(names.find(0), "Good", "a stray comma does not lose the entry before it");
    checkEquals(names.find(2), "AlsoGood", "a missing value does not lose the entry after it");
    checkEquals(names.find(3), "", "a non-numeric key is rejected, so it cannot land on index 0");
    check(names.skipped() >= 2, "the skipped entries are counted, not silently dropped");
  }

  // Truncated mid-file: keep what was read.
  {
    InstrumentNames names;
    names.loadText("{\"0\": \"Kept\", \"1\": \"Half");
    checkEquals(names.find(0), "Kept", "a file truncated mid-entry keeps the entries already read");
    checkEquals(names.find(1), "", "the unreadable entry is not invented");
  }

  // Degenerate inputs must be quiet, not fatal.
  {
    InstrumentNames names;
    names.loadText("");
    check(names.empty(), "an empty file yields no names");
    names.loadText("not json at all");
    check(names.empty(), "a non-object yields no names");
    names.loadText("[]");
    check(names.empty(), "an array yields no names");
  }

  // Escapes, because a name could contain a quote or a non-ASCII character.
  {
    InstrumentNames names;
    names.loadText("{\"5\": \"a\\\"b\", \"6\": \"tab\\there\", \"7\": \"\\u3042\"}");
    checkEquals(names.find(5), "a\"b", "an escaped quote survives");
    checkEquals(names.find(6), "tab\there", "an escaped tab survives");
    checkEquals(names.find(7), "\xE3\x81\x82", "a \\u escape becomes UTF-8 (U+3042)");
  }

  // Loading a second file replaces the first rather than merging, so switching banks cannot leave one
  // bank's names attached to another's articulations.
  {
    InstrumentNames names;
    names.loadText("{\"0\": \"First\"}");
    names.loadText("{\"9\": \"Second\"}");
    checkEquals(names.find(0), "", "a reload drops the previous bank's names");
    checkEquals(names.find(9), "Second", "a reload keeps its own");
  }

  // Where the app looks by default: beside the bank, never in the repository.
  {
    checkEquals(InstrumentNames::defaultPathFor(std::string("C:/bank")), "C:/bank/names.json", "plain directory");
    checkEquals(InstrumentNames::defaultPathFor(std::string("C:/bank/")), "C:/bank/names.json",
                "a trailing separator is not doubled");
    checkEquals(InstrumentNames::defaultPathFor(std::string()), "names.json", "an empty bank directory");
  }

  // A file that does not exist is a false, not a crash - the app must open a song without one.
  {
    InstrumentNames names;
    check(!names.loadFile(std::string("no/such/file/names.json")), "a missing file reports false");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
