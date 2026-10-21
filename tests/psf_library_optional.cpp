// Akao Sequencer -- a PSF whose `_lib` companion is ABSENT, and the tolerant chain load that keeps the
// file's own enclosed data (docs/108).
//
// THE USER'S REQUEST, verbatim: "can we please start supporting individual SPC files PSF files? (without
// psflibs), the difference being that the PSFLibs missing will force the samples to come from the PSF's".
// The strict `psf::loadChain` must keep refusing a missing companion (tests/psf_robustness.cpp pins that);
// this test covers the TOLERANT form the open path uses: a missing library is skipped and REPORTED, the
// present members are still chained deepest-first, and a PSF that carries its own samples flattens with
// nothing beside it.
//
// WHAT EACH CHECK WOULD DO IF THE TOLERANT FORM WERE WRONG OR ABSENT, which is the only reason a check is
// worth writing:
//   [1] pins the strict refusal. If the tolerant behaviour were implemented by weakening `loadChain`
//       instead of adding a second entry point, this check goes red immediately.
//   [2] is the user's own case. If `self` were not placed in a chain with no resolvable library, the load
//       would return zero members and the flat-image path would have nothing to play.
//   [4] is the ordering rule with no other test. A PRESENT numbered library is still a library: it must
//       precede the file's own overlay, so the driver's entry point and samples are the base image.
//   [6] catches the tempting wrong fix -- "tolerate any error from a library" -- which would load a
//       corrupt companion as if it were absent and flatten a chain that is not what the file describes.
//
// Fixture-free: every file it reads is one it wrote into its own scratch directory, which it removes at the
// end. No fixture set is needed, so this runs on any machine.

#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq::psf;

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool condition, const std::string& what) {
  if (condition) {
    ++g_passed;
    std::printf("  PASS: %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// Report an error-code check by NAME, never as a sentence: the codes are the contract (dossier L-9), and a
// test that only printed "failed" would leave the next reader guessing which refusal broke.
void checkCode(const std::string& what, Code want, const Error& error) {
  if (error.ok()) {
    check(false, what + " -- expected " + codeName(want) + ", got success");
    return;
  }
  check(error.code == want, what + " -- expected " + codeName(want) + ", got " + codeName(error.code) +
                                " (" + error.detail + ")");
}

void put32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
  b[off] = static_cast<std::uint8_t>(v & 0xFF);
  b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  b[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  b[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

std::string join(const std::vector<std::string>& items) {
  std::string out;
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i != 0) out += ", ";
    out += items[i];
  }
  return out;
}

// A PS-X EXE image whose text is `textSize` bytes of `text[i] = fill + i*7`. Distinct fills keep the members
// distinguishable after flattening; the header fields are the ones the container and flatten() read.
std::vector<std::uint8_t> makeExe(std::uint32_t initialPc, std::uint32_t textVma, std::uint32_t textSize,
                                  std::uint8_t fill) {
  constexpr std::size_t kPsxExeHeaderSize = 0x800;
  std::vector<std::uint8_t> e(kPsxExeHeaderSize + static_cast<std::size_t>(textSize), 0);
  const char magic[] = "PS-X EXE";  // 8 bytes, no terminating NUL needed
  std::memcpy(e.data(), magic, 8);
  put32(e, 0x10, initialPc);
  put32(e, 0x18, textVma);
  put32(e, 0x1C, textSize);
  put32(e, 0x30, 0x801FFFF0u);
  const char* region = "Sony Computer Entertainment Inc. for North America area";
  std::memcpy(e.data() + 0x4C, region, std::strlen(region));
  for (std::uint32_t i = 0; i < textSize; ++i) {
    e[kPsxExeHeaderSize + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(
        (static_cast<std::uint32_t>(fill) + i * 7u) & 0xFFu);
  }
  return e;
}

// Build a PSF through the public writer. `serialize` writes the tag SECTION verbatim and never reads
// `tags`, so the section has to be derived from the model first -- the same shape tests/psf_robustness.cpp
// uses, and the reason [rebuildTagSection] exists at all.
std::vector<std::uint8_t> makePsfBytes(const std::vector<std::uint8_t>& exe,
                                       const std::vector<std::pair<std::string, std::string>>& tags) {
  Psf p;
  p.exe = exe;
  for (const auto& [name, value] : tags) p.tags.set(name, value);
  rebuildTagSection(p);
  auto bytes = serialize(p, WriteOptions{false, 6});
  return bytes.ok() ? bytes.value : std::vector<std::uint8_t>{};
}

bool writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  if (!bytes.empty()) {
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }
  out.flush();
  return out.good();
}

// One synthetic PSF: a valid PS-X EXE with `textVma` as its text start, plus the tags the chain walk reads.
bool createFixture(const fs::path& dir, const char* name, std::uint32_t textVma, std::uint8_t fill,
                   const std::vector<std::pair<std::string, std::string>>& tags) {
  const auto exe = makeExe(0x80010000u, textVma, 0x1000u, fill);
  const auto bytes = makePsfBytes(exe, tags);
  if (bytes.empty()) return false;
  return writeFile(dir / name, bytes);
}

std::string titleOf(const Psf& member) {
  const auto title = member.tags.find("title");
  return title ? *title : std::string("<untitled>");
}

std::vector<std::string> titlesOf(const std::vector<Psf>& chain) {
  std::vector<std::string> titles;
  titles.reserve(chain.size());
  for (const auto& member : chain) titles.push_back(titleOf(member));
  return titles;
}

void checkTitles(const std::string& what, const std::vector<Psf>& chain,
                 const std::vector<std::string>& want) {
  const std::vector<std::string> got = titlesOf(chain);
  if (got == want) {
    check(true, what + " -- " + join(got));
    return;
  }
  check(false, what + " -- expected [" + join(want) + "], got [" + join(got) + "]");
}

void checkMissing(const std::string& what, const ChainLoadReport& report,
                  const std::vector<std::string>& want) {
  const std::vector<std::string>& got = report.missingLibraries;
  if (got == want) {
    check(true, what + " -- [" + join(got) + "]");
    return;
  }
  check(false, what + " -- expected [" + join(want) + "], got [" + join(got) + "]");
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("psf_library_optional: TOLERANT `_lib` CHAIN\n\n");

  // The scratch directory is relative and inside the tree (or the build's test directory), never the OS
  // temp area: a sandboxed or restricted run may not be allowed to write elsewhere, and a fixture that
  // cannot be written must be reported as a failure rather than look like a load defect. Override with
  // argv[1] if needed.
  const fs::path scratchDir =
      (argc > 1) ? fs::path(argv[1]) : fs::path("psf-library-optional-scratch");

  std::error_code ec;
  fs::remove_all(scratchDir, ec);
  ec.clear();
  fs::create_directories(scratchDir, ec);

  std::vector<std::string> setupFailures;
  const auto fixture = [&](const char* name, std::uint32_t textVma, std::uint8_t fill,
                           const std::vector<std::pair<std::string, std::string>>& tags) {
    if (!createFixture(scratchDir, name, textVma, fill, tags)) setupFailures.push_back(name);
  };

  // The user's case: a file whose companion does not exist. `lib.psflib` is deliberately NEVER created in
  // this directory, so its absence is a real absence and not a fixture mistake.
  fixture("missing-lib.minipsf", 0x801D0000u, 0x11,
          {{"title", "SONG_MISSING_LIB"}, {"_lib", "lib.psflib"}});
  // The resolvable pair strict and tolerant must agree on. The companion has its own name so the file above
  // stays unresolved.
  fixture("present.psflib", 0x801C0000u, 0x22, {{"title", "LIB"}});
  fixture("song.minipsf", 0x801D0000u, 0x33,
          {{"title", "SONG"}, {"_lib", "present.psflib"}});
  // `_lib` missing, `_lib2` present: the surviving library must be the base image.
  fixture("lib2.psflib", 0x801B0000u, 0x44, {{"title", "LIB2"}});
  fixture("second-descent.minipsf", 0x801D0000u, 0x55,
          {{"title", "SELF_SECOND"}, {"_lib", "missing.psflib"}, {"_lib2", "lib2.psflib"}});
  // Two missing references: the report's ENCOUNTER order is part of its contract.
  fixture("two-missing.minipsf", 0x801D0000u, 0x66,
          {{"title", "SELF_TWO_MISSING"}, {"_lib", "nope1.psflib"}, {"_lib2", "nope2.psflib"}});
  // A fully self-contained PSF: no `_lib` at all (the other half of "individual PSF").
  fixture("self.psf", 0x801D0000u, 0x77, {{"title", "SELF_CONTAINED"}});
  // All-present two-level chain a -> b -> c, which must be [C, B, A].
  fixture("c.psflib", 0x80170000u, 0x88, {{"title", "C"}});
  fixture("b.psflib", 0x80180000u, 0x99, {{"title", "B"}, {"_lib", "c.psflib"}});
  fixture("a.minipsf", 0x801D0000u, 0xAA, {{"title", "A"}, {"_lib", "b.psflib"}});
  // A `_lib` whose target EXISTS but is corrupt: the tolerant form must not treat it as absent.
  {
    const std::vector<std::uint8_t> garbage{'g', 'a', 'r', 'b', 'a', 'g', 'e', '!'};
    if (!writeFile(scratchDir / "corrupt.psflib", garbage)) setupFailures.push_back("corrupt.psflib");
  }
  fixture("corrupt-ref.minipsf", 0x801D0000u, 0xBB,
          {{"title", "SONG_CORRUPT_LIB"}, {"_lib", "corrupt.psflib"}});
  // A reference that leaves the directory (CORE-10). The escape target is never created: the refusal must
  // happen on the reference, before the filesystem is read.
  fixture("traversal.minipsf", 0x801D0000u, 0xCC,
          {{"title", "SONG_TRAVERSAL"}, {"_lib", "../escape.psflib"}});
  // A cycle: bounded by kMaxLibDepth in both forms.
  fixture("cycle-a.minipsf", 0x801D0000u, 0xDD,
          {{"title", "CYCLE_A"}, {"_lib", "cycle-b.psflib"}});
  fixture("cycle-b.psflib", 0x801C0000u, 0xEE,
          {{"title", "CYCLE_B"}, {"_lib", "cycle-a.minipsf"}});

  // The self-carrying file for the flatten check keeps its EXE, so the text that should round-trip is known
  // byte for byte rather than re-derived from a parse.
  const auto ownExe = makeExe(0x80010000u, 0x801D0000u, 0x1000u, 0x5A);
  if (const auto ownBytes = makePsfBytes(ownExe, {{"title", "OWN_TEXT"}, {"_lib", "missing.psflib"}});
      ownBytes.empty() || !writeFile(scratchDir / "own-text.minipsf", ownBytes)) {
    setupFailures.emplace_back("own-text.minipsf");
  }

  bool fixturesOk = !ec && fs::is_directory(scratchDir);
  check(fixturesOk, "scratch fixture directory is available: " + scratchDir.string() +
                        (ec ? " (" + ec.message() + ")" : ""));
  if (fixturesOk && !setupFailures.empty()) {
    fixturesOk = false;
    check(false, "every fixture file was written; failed: " + join(setupFailures));
  } else if (fixturesOk) {
    check(true, "every fixture file was written (fixture-free: all synthetic)");
  }

  if (fixturesOk) {
    // ---- [1] the strict form still REFUSES a missing companion (regression pin) --------------
    {
      const auto strict = loadChain(scratchDir / "missing-lib.minipsf");
      checkCode("strict loadChain on a missing `_lib`", Code::LibMissing, strict.error);
    }

    // ---- [2] the tolerant form keeps the file itself and reports the missing tag -------------
    {
      ChainLoadReport report;
      const auto tolerant = loadChainAllowMissingLibraries(scratchDir / "missing-lib.minipsf", &report);
      check(tolerant.ok(),
            "tolerant load on a missing `_lib` succeeds" +
                (tolerant.ok() ? std::string() : ": " + tolerant.error.detail));
      if (tolerant.ok()) {
        checkTitles("tolerant fallback is exactly [self]", tolerant.value, {"SONG_MISSING_LIB"});
        checkMissing("the missing library is reported as its tag value", report, {"lib.psflib"});
      }
      const auto noReport = loadChainAllowMissingLibraries(scratchDir / "missing-lib.minipsf");
      check(noReport.ok() && noReport.value.size() == 1, "the report is optional (nullptr accepted)");
    }

    // ---- [3] a resolving `_lib`: identical count and order to the strict load ---------------
    {
      const auto strict = loadChain(scratchDir / "song.minipsf");
      ChainLoadReport report;
      const auto tolerant = loadChainAllowMissingLibraries(scratchDir / "song.minipsf", &report);
      check(strict.ok(),
            "strict load of a resolvable `_lib` succeeds" +
                (strict.ok() ? std::string() : ": " + strict.error.detail));
      check(tolerant.ok(),
            "tolerant load of a resolvable `_lib` succeeds" +
                (tolerant.ok() ? std::string() : ": " + tolerant.error.detail));
      if (strict.ok() && tolerant.ok()) {
        check(strict.value.size() == tolerant.value.size(), "same member count as the strict load (" +
                                                                 std::to_string(strict.value.size()) + ")");
        const auto strictTitles = titlesOf(strict.value);
        const auto tolerantTitles = titlesOf(tolerant.value);
        check(strictTitles == tolerantTitles, "identical member order to the strict load (" +
                                                  join(tolerantTitles) + ")");
        check(report.missingLibraries.empty(), "nothing is reported missing on a fully resolved chain");
      }
    }

    // ---- [4] `_lib` missing, `_lib2` present: the surviving library is the BASE -------------
    {
      ChainLoadReport report;
      const auto tolerant =
          loadChainAllowMissingLibraries(scratchDir / "second-descent.minipsf", &report);
      check(tolerant.ok(), "tolerant load with `_lib` missing and `_lib2` present succeeds" +
                               (tolerant.ok() ? std::string() : ": " + tolerant.error.detail));
      if (tolerant.ok()) {
        checkTitles("`_lib` missing + `_lib2` present -> [lib2, self]", tolerant.value,
                    {"LIB2", "SELF_SECOND"});
        checkMissing("only the missing `_lib` is reported", report, {"missing.psflib"});
      }
    }

    // ---- [5] flatten() of the tolerant self-only chain: the EXE text round-trips --------------
    {
      ChainLoadReport report;
      const auto tolerant = loadChainAllowMissingLibraries(scratchDir / "own-text.minipsf", &report);
      check(tolerant.ok() && tolerant.value.size() == 1,
            "tolerant load of a self-carrying PSF is exactly [self]");
      const auto flat = flatten(tolerant.ok() ? tolerant.value : std::vector<Psf>{});
      check(flat.ok(), "flatten() of the tolerant self-only chain succeeds" +
                           (flat.ok() ? std::string() : ": " + flat.error.detail));
      if (flat.ok()) {
        const auto wantText = std::span<const std::uint8_t>(ownExe).subspan(0x800, 0x1000);
        check(flat.value.image.size() == wantText.size(),
              "the flattened image is the file's own PS-X EXE text (" +
                  std::to_string(flat.value.image.size()) + " bytes)");
        check(std::equal(wantText.begin(), wantText.end(), flat.value.image.begin()),
              "the flattened bytes are exactly the text the PSF enclosed");
        check(flat.value.initialPc == 0x80010000u, "initial PC comes from the file itself");
        check(flat.value.loadVma == 0x801D0000u, "the load address is the EXE's own textVma");
      }
    }

    // ---- [6] corruption and traversal are NOT tolerated ------------------------------------
    {
      const auto strictCorrupt = loadChain(scratchDir / "corrupt-ref.minipsf");
      checkCode("strict load on a corrupt library", Code::TooSmall, strictCorrupt.error);
      const auto tolerantCorrupt = loadChainAllowMissingLibraries(scratchDir / "corrupt-ref.minipsf");
      checkCode("tolerant load: a corrupt library STILL fails", Code::TooSmall, tolerantCorrupt.error);
      const auto tolerantTraversal = loadChainAllowMissingLibraries(scratchDir / "traversal.minipsf");
      checkCode("tolerant load: a `_lib` leaving the directory STILL fails", Code::CorruptHeader,
                tolerantTraversal.error);
      const auto tolerantCycle = loadChainAllowMissingLibraries(scratchDir / "cycle-a.minipsf");
      checkCode("tolerant load: `_lib` depth overflow STILL fails", Code::LibDepthExceeded,
                tolerantCycle.error);
    }

    // ---- [7] an all-present two-level chain: tolerant order == strict order -----------------
    {
      const auto strict = loadChain(scratchDir / "a.minipsf");
      ChainLoadReport report;
      const auto tolerant = loadChainAllowMissingLibraries(scratchDir / "a.minipsf", &report);
      check(strict.ok(),
            "strict load of a -> b -> c succeeds" +
                (strict.ok() ? std::string() : ": " + strict.error.detail));
      check(tolerant.ok(),
            "tolerant load of a -> b -> c succeeds" +
                (tolerant.ok() ? std::string() : ": " + tolerant.error.detail));
      if (strict.ok() && tolerant.ok()) {
        const auto strictTitles = titlesOf(strict.value);
        check(strictTitles == std::vector<std::string>{"C", "B", "A"},
              "the strict load is deepest-first [C, B, A] (got [" + join(strictTitles) + "])");
        check(titlesOf(tolerant.value) == strictTitles,
              "the tolerant order is identical to the strict order (got [" + join(titlesOf(tolerant.value)) +
                  "])");
        check(report.missingLibraries.empty(), "nothing is reported missing on an all-present chain");
      }
    }

    // ---- [extra] the remaining individual-PSF shapes ---------------------------------------
    {
      const auto selfContained = loadChainAllowMissingLibraries(scratchDir / "self.psf");
      check(selfContained.ok() && selfContained.value.size() == 1 &&
                titleOf(selfContained.value.front()) == "SELF_CONTAINED",
            "a fully self-contained PSF (no `_lib`) loads as [self] in the tolerant form");

      ChainLoadReport report;
      const auto twoMissing = loadChainAllowMissingLibraries(scratchDir / "two-missing.minipsf", &report);
      check(twoMissing.ok() && twoMissing.value.size() == 1,
            "a PSF with every companion missing still loads as [self]");
      checkMissing("both missing tags are reported in `_lib`, `_lib2` order", report,
                   {"nope1.psflib", "nope2.psflib"});

      // The report is CLEARED per call, so a reused report cannot claim a previous load's misses.
      const auto resolved = loadChainAllowMissingLibraries(scratchDir / "song.minipsf", &report);
      check(resolved.ok() && report.missingLibraries.empty(),
            "a reused report is cleared and comes back empty on a fully resolved chain");
    }
    // ---- [8] a library that is NOT a sibling is found in the song's own tree (2026-10-20) ----------
    //
    // The real-world case: a Chrono Trigger PSF set's 75 song files reference `ct.psflib`, but the
    // library was unpacked one level up from a `songs/` subfolder (or in a `lib/` inside the song folder),
    // not beside each song. The strict load must find those, and the search must stay bounded: a library
    // three levels below the song is still missing, and — deliberately — a library in a SIBLING folder is
    // NOT taken (that is how one set's ff8.psflib got attached to an unrelated minipsf; the psf_writer
    // missing-companion check is the regression test for it).
    {
      const fs::path root = scratchDir / "discovery";
      const auto makeDirs = [&](const fs::path& p) {
        fs::create_directories(p, ec);
      };
      makeDirs(root / "up" / "songs");
      check(createFixture(root / "up", "ct.psflib", 0x80180000u, 0xA1, {{"title", "CT_LIB_UP"}}),
            "discovery fixture: library one level up");
      check(createFixture(root / "up" / "songs", "song-up.minipsf", 0x801D0000u, 0xB1,
                          {{"title", "SONG_UP"}, {"_lib", "ct.psflib"}}),
            "discovery fixture: song in a subfolder");
      const auto up = loadChain(root / "up" / "songs" / "song-up.minipsf");
      check(up.ok() && up.value.size() == 2 && titleOf(up.value.back()) == "SONG_UP",
            "a `_lib` one directory above the song resolves (strict load)" +
                (up.ok() ? std::string() : ": " + up.error.detail));

      makeDirs(root / "inner" / "songs" / "lib");
      check(createFixture(root / "inner" / "songs" / "lib", "inner.psflib", 0x80180000u, 0xA2,
                          {{"title", "LIB_BELOW"}}),
            "discovery fixture: library in a subfolder of the song directory");
      check(createFixture(root / "inner" / "songs", "song-inner.minipsf", 0x801D0000u, 0xB2,
                          {{"title", "SONG_INNER"}, {"_lib", "inner.psflib"}}),
            "discovery fixture: song above a lib/ folder");
      const auto inner = loadChain(root / "inner" / "songs" / "song-inner.minipsf");
      check(inner.ok() && inner.value.size() == 2 && titleOf(inner.value.front()) == "LIB_BELOW",
            "a `_lib` in the song folder's own subdirectory resolves" +
                (inner.ok() ? std::string() : ": " + inner.error.detail));

      makeDirs(root / "sibling" / "songs");
      makeDirs(root / "sibling" / "other");
      check(createFixture(root / "sibling" / "other", "sib.psflib", 0x80180000u, 0xA3,
                          {{"title", "LIB_SIBLING"}}),
            "discovery fixture: library in a folder beside the song folder");
      check(createFixture(root / "sibling" / "songs", "song-sibling.minipsf", 0x801D0000u, 0xB3,
                          {{"title", "SONG_SIBLING"}, {"_lib", "sib.psflib"}}),
            "discovery fixture: song in a sibling branch");
      const auto sibling = loadChain(root / "sibling" / "songs" / "song-sibling.minipsf");
      checkCode("a `_lib` in a folder BESIDE the song folder is deliberately NOT taken (no cross-set "
                "attachment)", Code::LibMissing, sibling.error);

      makeDirs(root / "deep" / "songs" / "a" / "b" / "c");
      check(createFixture(root / "deep" / "songs" / "a" / "b" / "c", "deep.psflib", 0x80180000u, 0xA4,
                          {{"title", "LIB_TOO_DEEP"}}),
            "discovery fixture: library beyond the search depth");
      check(createFixture(root / "deep" / "songs", "song-deep.minipsf", 0x801D0000u, 0xB4,
                          {{"title", "SONG_DEEP"}, {"_lib", "deep.psflib"}}),
            "discovery fixture: song whose library is too deep");
      const auto deep = loadChain(root / "deep" / "songs" / "song-deep.minipsf");
      checkCode("the nearby-library search is BOUNDED (three levels down is still LibMissing)",
                Code::LibMissing, deep.error);

      // A `..` reference is refused before any search, so discovery cannot be used to escape the tree.
      makeDirs(root / "escape" / "songs");
      check(createFixture(root / "escape" / "songs", "song-escape.minipsf", 0x801D0000u, 0xB5,
                          {{"title", "SONG_ESCAPE"}, {"_lib", "../ct.psflib"}}),
            "discovery fixture: traversal reference");
      const auto escape = loadChain(root / "escape" / "songs" / "song-escape.minipsf");
      checkCode("a `..` reference is still refused (the discovery search does not accept it)",
                Code::CorruptHeader, escape.error);
    }
  }

  // Best-effort cleanup: the test leaves nothing behind in the tree.
  ec.clear();
  fs::remove_all(scratchDir, ec);

  std::printf("\n----------------------------------------\n");
  std::printf("checks: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed == 0 ? 0 : 1;
}
