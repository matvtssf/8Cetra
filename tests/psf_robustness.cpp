// Robustness gate for the PSF1 container (docs/04-verification-and-testing.md 4.8).
//
// The container will be handed malformed input. Required behaviour is never to crash, and to
// return a structured error code that callers and tests can assert on (dossier L-9).
//
// Runs with no fixtures, so it executes on any machine — unlike gate G1, which needs the
// user's copyrighted PSF set.
//
// Exit codes: 0 pass, 1 failure.

#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq::psf;

namespace {

int g_pass = 0;
int g_fail = 0;

void pass(const std::string& what) {
  ++g_pass;
  std::printf("  [ ok ] %s\n", what.c_str());
}

void fail(const std::string& what, const std::string& why) {
  ++g_fail;
  std::printf("  [FAIL] %s -- %s\n", what.c_str(), why.c_str());
}

void put32(std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) {
  b[off] = static_cast<std::uint8_t>(v & 0xFF);
  b[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  b[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  b[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

// Hand-assemble a container so we can lie in the header fields deliberately.
std::vector<std::uint8_t> buildRaw(std::uint8_t version, std::uint32_t reservedSize,
                                   std::span<const std::uint8_t> program, std::uint32_t crc,
                                   std::string_view tail) {
  std::vector<std::uint8_t> out(16, 0);
  out[0] = 'P';
  out[1] = 'S';
  out[2] = 'F';
  out[3] = version;
  put32(out, 4, reservedSize);
  put32(out, 8, static_cast<std::uint32_t>(program.size()));
  put32(out, 12, crc);
  // Reserved area is only physically present if the size field is honest; callers that lie
  // about it are testing the length check, not the contents.
  out.insert(out.end(), program.begin(), program.end());
  out.insert(out.end(), tail.begin(), tail.end());
  return out;
}

std::vector<std::uint8_t> makeExe(std::uint32_t pc, std::uint32_t vma, std::uint32_t declaredSize,
                                  std::uint32_t sp, std::size_t physicalTextSize,
                                  const char* magic = "PS-X EXE") {
  std::vector<std::uint8_t> e(0x800 + physicalTextSize, 0);
  std::memcpy(e.data(), magic, std::strlen(magic));
  put32(e, 0x10, pc);
  put32(e, 0x18, vma);
  put32(e, 0x1C, declaredSize);
  put32(e, 0x30, sp);
  const char* region = "Sony Computer Entertainment Inc. for North America area";
  std::memcpy(e.data() + 0x4C, region, std::strlen(region));
  return e;
}

// Build a valid container through the public writer, so the writer is exercised too.
std::vector<std::uint8_t> makeValidPsf(const std::vector<std::uint8_t>& exe,
                                       std::string_view tagText = {}) {
  Psf p;
  p.exe = exe;
  if (!tagText.empty()) {
    p.tagSection.assign(tagText.begin(), tagText.end());
    p.hasTagSection = true;
  }
  auto r = serialize(p, WriteOptions{false, 6});
  return r.ok() ? r.value : std::vector<std::uint8_t>{};
}

template <class T>
void expectCode(const std::string& what, Code want, const Result<T>& r) {
  if (r.ok()) {
    fail(what, "expected an error, got success");
    return;
  }
  if (r.error.code != want) {
    fail(what, std::string("expected ") + codeName(want) + ", got " + codeName(r.error.code) +
                   " (" + r.error.detail + ")");
    return;
  }
  pass(what + "  -> " + codeName(r.error.code));
}

// Returns false if the file could not be written. A test that silently fails to create its own
// fixtures would report misleading results, so callers must check this.
bool writeFile(const fs::path& p, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  if (!bytes.empty()) {
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
  }
  out.flush();
  return out.good();
}

}  // namespace

int main(int argc, char** argv) {
  std::printf("PSF1 container robustness\n\n");

  // Scratch fixtures go to a relative directory rather than the platform temp area. The temp
  // area can be unwritable to a spawned process in sandboxed or restricted build
  // environments, and a test that cannot create its own fixtures must say so loudly instead
  // of reporting misleading results. Override with argv[1] if needed.
  const fs::path scratchDir =
      (argc > 1) ? fs::path(argv[1]) : fs::path("psf-robustness-scratch");

  const auto goodExe = makeExe(0x80010000, 0x801D0000, 0x8000, 0x801FFFF0, 0x8000);
  const auto goodPsf = makeValidPsf(goodExe, "[TAG]\ngame=Test\nartist=Nobody\n");
  if (goodPsf.empty()) {
    std::printf("fatal: could not synthesise a valid PSF\n");
    return 1;
  }

  // --- positive control ---------------------------------------------------
  {
    auto r = parse(goodPsf);
    if (r.ok()) {
      pass("valid synthetic PSF parses");
    } else {
      fail("valid synthetic PSF parses", std::string(codeName(r.error.code)) + ": " + r.error.detail);
    }
    auto exe = r.ok() ? parseExe(r.value.exe) : Result<PsxExe>{};
    if (r.ok() && exe.ok()) {
      pass("PS-X EXE fields extracted (PC, VMA, size, SP)");
    } else if (r.ok()) {
      fail("PS-X EXE fields extracted", exe.error.detail);
    }
    auto rt = serialize(r.value, WriteOptions{true, 6});
    if (rt.ok() && rt.value == goodPsf) {
      pass("valid synthetic PSF re-emits byte-exactly");
    } else {
      fail("valid synthetic PSF re-emits byte-exactly", "round-trip differed");
    }
  }

  // --- the tag SECTION is derived from the tags, and editing one without the other writes the OLD text ---
  //
  // WHY THIS IS HERE RATHER THAN IN THE FF5 SUITE. `serialize` writes `tagSection` VERBATIM and never reads
  // `tags`, so the two can silently disagree. The FF5 export's tag override edited `tags` and the exported
  // file kept the host container's `title`/`length`/`fade` UNCHANGED -- which cost a measured round trip and
  // looked exactly like "the parameter was never passed". This is the fixture-free invariant behind it.
  {
    auto r = parse(goodPsf);
    if (r.ok()) {
      r.value.tags.set("title", "The Silent Beyond");
      r.value.tags.set("length", "5:05");
      r.value.tags.set("game", "Final Fantasy 5");
      auto stale = serialize(r.value, WriteOptions{false, 6});
      const std::string needle = "The Silent Beyond";
      const bool staleHides =
          stale.ok() && std::search(stale.value.begin(), stale.value.end(), needle.begin(), needle.end()) ==
                            stale.value.end();
      if (staleHides) {
        pass("editing `tags` alone does NOT reach the file: the section is stale (the trap this guards)");
      } else {
        fail("editing `tags` alone does NOT reach the file", "the section was rebuilt implicitly");
      }

      rebuildTagSection(r.value);
      auto fixed = serialize(r.value, WriteOptions{false, 6});
      auto reparsed = fixed.ok() ? parse(fixed.value) : Result<Psf>{};
      if (reparsed.ok()) {
        const auto title = reparsed.value.tags.find("title");
        const auto length = reparsed.value.tags.find("length");
        const auto game = reparsed.value.tags.find("game");
        if (title && *title == "The Silent Beyond" && length && *length == "5:05" && game &&
            *game == "Final Fantasy 5") {
          pass("after `rebuildTagSection` every override survives the round trip, and the untouched tag too");
        } else {
          fail("after `rebuildTagSection` every override survives the round trip",
               "title/length/game did not all come back");
        }
      } else {
        fail("after `rebuildTagSection` the file still parses", "parse failed");
      }
    }
  }

  // --- header-level rejections -------------------------------------------
  expectCode("empty input", Code::TooSmall, parse(std::vector<std::uint8_t>{}));
  expectCode("15 bytes (sub-header)", Code::TooSmall, parse(std::vector<std::uint8_t>(15, 0)));

  {
    auto bad = goodPsf;
    bad[0] = 'X';
    expectCode("bad signature", Code::BadSignature, parse(bad));
  }
  {
    auto bad = goodPsf;
    bad[3] = 0x02;  // PSF2
    expectCode("version byte 0x02 (PSF2)", Code::UnsupportedVersion, parse(bad));
  }
  {
    auto bad = goodPsf;
    bad[3] = 0x00;
    expectCode("version byte 0x00", Code::UnsupportedVersion, parse(bad));
  }
  {
    auto bad = goodPsf;
    put32(bad, 4, 0xFFFFFFF0u);  // reserved area claims more than the file holds
    expectCode("lying reserved-area size", Code::CorruptHeader, parse(bad));
  }
  {
    auto bad = goodPsf;
    put32(bad, 8, static_cast<std::uint32_t>(bad.size()) + 4096);
    expectCode("lying program size (past EOF)", Code::CorruptHeader, parse(bad));
  }
  {
    auto bad = goodPsf;
    put32(bad, 8, kMaxProgramSize + 1);
    expectCode("program size above the spec limit", Code::CorruptHeader, parse(bad));
  }
  {
    auto bad = goodPsf;
    put32(bad, 12, 0xDEADBEEFu);  // wrong CRC over otherwise intact data
    expectCode("CRC mismatch", Code::CrcMismatch, parse(bad));
  }

  // --- zlib-level rejections (CRC deliberately correct) ------------------
  {
    const std::vector<std::uint8_t> garbage{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    auto raw = buildRaw(0x01, 0, garbage, crc32(garbage), "");
    expectCode("not a zlib stream (CRC valid)", Code::Inflate, parse(raw));
  }
  {
    // Truncate a real stream in half, then declare the truncated bytes' CRC: the header passes
    // validation and decompression is what fails.
    auto parsedGood = parse(goodPsf);
    std::vector<std::uint8_t> half(parsedGood.value.program.begin(),
                                   parsedGood.value.program.begin() + parsedGood.value.program.size() / 2);
    auto raw = buildRaw(0x01, 0, half, crc32(half), "");
    expectCode("truncated zlib stream", Code::Inflate, parse(raw));
  }

  // --- program is not a PS-X EXE -----------------------------------------
  {
    std::vector<std::uint8_t> zeros(0x1000, 0);
    auto psf = makeValidPsf(zeros);
    auto r = parse(psf);
    if (!r.ok()) {
      fail("non-EXE program parses, then fails as PS-X EXE", r.error.detail);
    } else {
      expectCode("non-EXE program rejected", Code::BadPsxExe, parseExe(r.value.exe));
    }
  }
  {
    auto psf = makeValidPsf(makeExe(0x80010000, 0x801D0000, 0x8000, 0x801FFFF0, 0x8000, "NOT AN EXE"));
    auto r = parse(psf);
    if (!r.ok()) {
      fail("wrong-magic EXE", r.error.detail);
    } else {
      expectCode("wrong PS-X EXE magic", Code::BadPsxExe, parseExe(r.value.exe));
    }
  }
  {
    // Declared text section runs past the physical buffer.
    auto exe = makeExe(0x80010000, 0x801D0000, 0x100000, 0x801FFFF0, 0x100);
    expectCode("text section claims more than the program holds", Code::BadPsxExe, parseExe(exe));
  }
  {
    std::vector<std::uint8_t> tiny(0x100, 0);
    expectCode("program smaller than a PS-X EXE header", Code::BadPsxExe, parseExe(tiny));
  }

  // --- CORE-06: a hostile chain cannot force a ~4 GiB flattened image ----------------
  //
  // Two parseable members whose textVmAs are far apart used to make flatten() compute
  // `end - start` as a 32-bit range and allocate it before validating the members: a library
  // at 0x1000 and a song at 0xFFFFFF00 asked for just under 4 GiB, and std::bad_alloc escaped
  // through a Result API. This test would TERMINATE on the old code (uncaught bad_alloc); the
  // fixed code refuses the range with CorruptHeader before allocating.
  {
    Psf lib;
    lib.exe = makeExe(0x80010000, 0x1000, 0x10, 0x801FFFF0, 0x10);
    Psf overlay;
    overlay.exe = makeExe(0x80010000, 0xFFFFFF00u, 0x10, 0x801FFFF0, 0x10);
    std::vector<Psf> chain;
    chain.push_back(std::move(lib));
    chain.push_back(std::move(overlay));
    expectCode("hostile textVma cannot force a ~4 GiB flattened image", Code::CorruptHeader,
               flatten(chain));
  }

  // --- `_lib` chain resolution -------------------------------------------
  {
    const fs::path dir = scratchDir;
    std::error_code ec;
    fs::remove_all(dir, ec);
    ec.clear();
    fs::create_directories(dir, ec);

    const auto libPsf = makeValidPsf(goodExe, "[TAG]\ngame=Lib\n");
    const auto missingLib = makeValidPsf(goodExe, "[TAG]\n_lib=nope.psflib\n");
    const auto cycleA = makeValidPsf(goodExe, "[TAG]\n_lib=b.psflib\n");
    const auto cycleB = makeValidPsf(goodExe, "[TAG]\n_lib=a.minipsf\n");

    // Fixture setup must be verified, not assumed.
    bool setupOk = true;
    if (ec || !fs::is_directory(dir)) {
      fail("_lib test fixture directory", "could not create " + dir.string() +
                                             (ec ? " (" + ec.message() + ")" : ""));
      setupOk = false;
    } else if (libPsf.empty() || missingLib.empty() || cycleA.empty() || cycleB.empty()) {
      fail("_lib test fixtures", "synthesised PSF was empty");
      setupOk = false;
    } else {
      const std::pair<const char*, const std::vector<std::uint8_t>*> files[] = {
          {"nope-ref.minipsf", &missingLib}, {"a.minipsf", &cycleA},
          {"b.psflib", &cycleB},             {"lib.psflib", &libPsf},
          {"song.minipsf", nullptr},
      };
      for (const auto& [name, bytes] : files) {
        const std::vector<std::uint8_t> song =
            makeValidPsf(goodExe, "[TAG]\n_lib=lib.psflib\n");
        const std::vector<std::uint8_t>& payload = bytes ? *bytes : song;
        if (!writeFile(dir / name, payload)) {
          fail("_lib test fixture write", std::string("could not write ") + (dir / name).string());
          setupOk = false;
        }
      }
    }

    if (setupOk) {
      pass("_lib test fixtures written to " + dir.string());
      expectCode("_lib names a missing file", Code::LibMissing, loadChain(dir / "nope-ref.minipsf"));
      expectCode("_lib cycle is bounded, not an infinite loop", Code::LibDepthExceeded,
                 loadChain(dir / "a.minipsf"));

      auto chain = loadChain(dir / "song.minipsf");
      if (chain.ok() && chain.value.size() == 2) {
        pass("resolvable single-level `_lib` chain (2 members, deepest first)");
      } else if (chain.ok()) {
        fail("resolvable `_lib` chain", "got " + std::to_string(chain.value.size()) + " members");
      } else {
        fail("resolvable `_lib` chain",
             std::string(codeName(chain.error.code)) + ": " + chain.error.detail);
      }

      // CORE-10: a `_lib` value must name a sibling file, not a way out of the directory.
      // The old code joined it unchecked and read the target (or reported LibMissing if absent);
      // the fixed code refuses the reference with CorruptHeader before touching the filesystem.
      const auto traversal = makeValidPsf(goodExe, "[TAG]\n_lib=../escape.psflib\n");
      // CORE-14: `_lib` and `_lib3` with no `_lib2` used to drop `_lib3` silently; a gap must not lose it.
      const auto gap = makeValidPsf(goodExe, "[TAG]\n_lib=lib.psflib\n_lib3=lib.psflib\n");
      if (!writeFile(dir / "traversal.minipsf", traversal) ||
          !writeFile(dir / "gap.minipsf", gap)) {
        fail("_lib traversal/gap fixtures", "could not write the two fixture files");
      } else {
        expectCode("`_lib` path traversal is refused", Code::CorruptHeader,
                   loadChain(dir / "traversal.minipsf"));
        auto gapChain = loadChain(dir / "gap.minipsf");
        if (gapChain.ok() && gapChain.value.size() == 3) {
          pass("`_lib`/`_lib3` with no `_lib2`: the later numbered library is still collected (3 members)");
        } else if (gapChain.ok()) {
          fail("`_lib` gap keeps `_lib3`", "got " + std::to_string(gapChain.value.size()) + " members");
        } else {
          fail("`_lib` gap keeps `_lib3`",
               std::string(codeName(gapChain.error.code)) + ": " + gapChain.error.detail);
        }
      }
    }

    fs::remove_all(dir, ec);
  }

  // --- deterministic fuzzing ---------------------------------------------
  {
    std::mt19937 rng(0xA9A0u);  // fixed seed: reproducible
    constexpr int kIterations = 5000;
    int parsedOk = 0;
    int rejected = 0;

    for (int i = 0; i < kIterations; ++i) {
      std::vector<std::uint8_t> mutant = goodPsf;
      switch (rng() % 3) {
        case 0: {  // flip a few bytes
          const int flips = 1 + static_cast<int>(rng() % 4);
          for (int f = 0; f < flips; ++f) {
            mutant[rng() % mutant.size()] = static_cast<std::uint8_t>(rng() & 0xFF);
          }
          break;
        }
        case 1:  // truncate
          mutant.resize(rng() % (mutant.size() + 1));
          break;
        default:  // extend with noise
          mutant.resize(mutant.size() + (rng() % 64), static_cast<std::uint8_t>(rng() & 0xFF));
          break;
      }

      auto r = parse(mutant);
      if (r.ok()) {
        ++parsedOk;
        // Anything that parses must also survive EXE inspection and re-emission.
        (void)parseExe(r.value.exe);
        (void)serialize(r.value, WriteOptions{true, 6});
        (void)serialize(r.value, WriteOptions{false, 6});
      } else {
        ++rejected;
      }
    }
    pass("fuzz: " + std::to_string(kIterations) + " mutants handled without crashing (" +
         std::to_string(parsedOk) + " parsed, " + std::to_string(rejected) + " rejected)");
  }

  std::printf("\n----------------------------------------\n");
  std::printf("robustness: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}
