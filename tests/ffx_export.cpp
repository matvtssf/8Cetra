//
// THE FFX OUTPUT WRITER'S ROUND TRIP (docs/122 §122.2.8, the user's 2026-12-21 decision):
//   import a fixture -> encode with the ffx driver -> the bytes PARSE as a PSF2 mini with the
//   measured member layout -> RE-IMPORT through the P2 loader (tracks/notes survive) -> the
//   ORACLE PLAYS THE EXPORT (psf_spu_trace.exe, when present). The driver binary is never
//   emitted: the export names ffx.psf2lib and the test copies the real library beside it, the
//   same contract the user's export has.
//
// Fixture-gated on FFXPS2/ (exit 3 SKIP). The oracle half SKIPS CLEANLY (exit 3) when the
// tracer is absent, like the other environment-gated checks (dossier: never a green fake).
//
#include "akseq/codec/ps2/square_ps2_export.h"
#include "akseq/play/akao_bank.h"
#include "akseq/codec/ps2/square_ps2_import.h"
#include "akseq/driver/registry.h"  // outputDriverById("ffx")
#include "akseq/psf/psf_file.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace akseq;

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

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  in.seekg(0, std::ios::beg);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size < 0 ? 0 : size));
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return bytes;
}

bool writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return static_cast<bool>(out);
}

}  // namespace

int main() {
  const fs::path dir(AKSEQ_FFXPS2_DIR);
  if (!fs::is_directory(dir)) {
    std::printf("ffx_export: SKIP (no %s)\n", dir.string().c_str());
    return 3;
  }
  std::printf("-- ffx export round trip\n");
  const fs::path mini = dir / "109 Battle.minipsf2";
  const auto parsed = psf::parseFile(mini);
  check(parsed.ok(), "109 Battle.minipsf2 parses for the source");
  if (!parsed.ok()) return 1;
  std::span<const std::uint8_t> bgm;
  std::span<const std::uint8_t> wd;
  for (const auto& [name, data] : parsed.value.psf2Files) {
    if (bgm.empty() && name.rfind("music/", 0) == 0 && name.ends_with(".bgm")) bgm = data;
    if (wd.empty() && name.rfind("wave/", 0) == 0 && name.ends_with(".wd")) wd = data;
  }
  check(!bgm.empty() && !wd.empty(), "the source holds a BGM and a WD");
  codec::psx::PsxImportOptions options;
  options.maxModelTracks = codec::akao::kMaxModelTracks;
  const auto imported = codec::ps2::importSquarePs2(bgm, wd, options);
  check(imported.ok(), "109 Battle imports through the SquarePS2 decoder");
  if (!imported.ok()) return 1;

  const int sourceTracks = static_cast<int>(imported.value.sequence.tracks.size());
  const std::int64_t sourceNotes = imported.value.sequence.noteCount;
  // The writer names every member after the sequence id (the same number the corpus's
  // musicNNN/psf2.ini convention carries; 109 Battle's own id is 16).
  char num[8];
  std::snprintf(num, sizeof(num), "%03d", static_cast<int>(imported.value.sequence.id));
  char num4[8];
  std::snprintf(num4, sizeof(num4), "%04d", static_cast<int>(imported.value.sequence.id));
  const std::string bgmPath = std::string("music/data/music") + num + ".bgm";
  const std::string wdPath = std::string("wave/wave") + num4 + ".wd";
  std::printf("  source: %d tracks, %lld notes\n", sourceTracks,
              static_cast<long long>(sourceNotes));
  check(sourceTracks == 20, "the source model has 20 tracks (BGM[8], measured)");

  // ---- encode through the registered ffx OUTPUT driver (the same entry the UI uses) ----
  const driver::OutputDriver* ffx = driver::outputDriverById("ffx");
  check(ffx != nullptr, "the ffx output driver is registered");
  if (ffx == nullptr) return 1;
  const auto libBytes = readFile(dir / "ffx.psf2lib");
  check(!libBytes.empty(), "the user's ffx.psf2lib reads as the driver base");
  driver::OutputRequest request;
  request.sequence = &imported.value.sequence;
  request.bank = &imported.value.bank;
  request.driverBase = libBytes;
  request.title = "109 Battle";
  check(ffx->canEncode(request), "the ffx driver accepts the imported song with its own lib as the base");
  const auto encoded = ffx->encode(request);
  check(encoded.ok(), std::string("encode() succeeds (") +
                          (encoded.ok() ? "ok" : encoded.error.detail) + ")");
  if (!encoded.ok()) return 1;
  check(encoded.value.form == driver::OutputForm::Psf2Container, "the output form is Psf2Container");
  check(encoded.value.libraryName == "ffx.psf2lib", "the library name is ffx.psf2lib");
  check(!encoded.value.bytes.empty() && encoded.value.bytes[0] == 'P' && encoded.value.bytes[3] == 0x02,
        "the exported bytes are a PSF2 container");
  for (const std::string& line : encoded.value.report.diagnostics) {
    std::printf("    report: %s\n", line.c_str());
  }

  // ---- the container parses and carries the measured member layout ----
  const auto exported = psf::parse(encoded.value.bytes);
  check(exported.ok(), "the exported container parses");
  if (exported.ok()) {
    check(exported.value.isPsf2, "the exported container is PSF2");
    const auto ebgm = exported.value.psf2File(bgmPath);
    check(!ebgm.empty(), "the export carries " + bgmPath);
    check(!exported.value.psf2File(wdPath).empty(), "the export carries " + wdPath);
    check(!exported.value.psf2File("psf2.ini").empty(), "the export carries psf2.ini");
    if (!ebgm.empty()) {
      check(ebgm.size() % 2048 == 0, "the BGM is padded to the 2 KB slot unit (docs/123)");
      check(std::memcmp(ebgm.data(), "BGM ", 4) == 0, "the BGM keeps the BGM magic");
      check(ebgm[8] == 20, "the exported BGM has 20 tracks");
    }
    const auto lib = exported.value.tags.find("_lib");
    check(lib && *lib == "ffx.psf2lib", "the tag area names ffx.psf2lib");

    // ---- RE-IMPORT the export through the P2 loader ----
    const auto again =
        codec::ps2::importSquarePs2(exported.value.psf2File(bgmPath), exported.value.psf2File(wdPath),
                                    options);
    check(again.ok(), "the export re-imports through importSquarePs2");
    if (again.ok()) {
      check(static_cast<int>(again.value.sequence.tracks.size()) == sourceTracks,
            "the re-imported track count matches the source (20)");
      check(again.value.sequence.noteCount == static_cast<int>(sourceNotes),
            "the re-imported note count matches the source (" +
                std::to_string(again.value.sequence.noteCount) + " vs " +
                std::to_string(sourceNotes) + ")");
      // AND THE DURATIONS SURVIVE (the user, 2026-10-22: FFX tracks are POLYPHONIC — chords on
      // one track). The old exporter closed a note at its successor's onset, so a chord's earlier
      // note shrank to the gap (often 1 tick) while the note COUNT stayed equal — count alone
      // could not see it. The sum of written durations across every track is the cheap detector:
      // equal sums with equal counts means the pairs came back at their written lengths.
      long long durAgain = 0;
      for (const auto& track : again.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category == codec::akao::Category::Note) durAgain += event.duration;
        }
      }
      long long durSource = 0;
      for (const auto& track : imported.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.category == codec::akao::Category::Note) durSource += event.duration;
        }
      }
      check(durAgain == durSource && durSource > 0,
            "the re-imported note durations sum to the source (" + std::to_string(durAgain) +
                " vs " + std::to_string(durSource) + ")");
      // THE EXPORTED WD CARRIES EVERY PROGRAM THE SEQUENCE NAMES. Since the collection-row fix, the
      // writer compacts the bank to the used span first (a foreign bank's unused drum-kit rows point
      // outside the WD's sample section — measured 2026-11-06), and the streamed-sample plan may
      // APPEND a row for the real sample. Row-count equality is therefore brittle by construction;
      // the honest invariant is per program: every 0xA1 the model names resolves in the re-imported
      // bank, and the re-imported count is bounded by the source rows plus the appended sample row.
      int maxA1 = -1;
      int namedRows = 0;
      bool everyNamedResolves = true;
      for (const auto& track : imported.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xA1 && event.operandBytes >= 1) {
            maxA1 = (std::max)(maxA1, static_cast<int>(event.raw[0]));
          }
        }
      }
      for (int program = 0; program <= maxA1; ++program) {
        const int srcRow = imported.value.bank.articulationForProgram(program);
        const int dstRow = again.value.bank.articulationForProgram(program);
        if (srcRow < 0) continue;
        ++namedRows;
        if (dstRow < 0 ||
            dstRow >= static_cast<int>(again.value.bank.articulations.size())) {
          everyNamedResolves = false;
        }
      }
      check(namedRows > 0 && everyNamedResolves,
            "every program the sequence names survives the round trip (" +
                std::to_string(namedRows) + " named of max A1 " + std::to_string(maxA1) + ")");
      check(again.value.bank.articulations.size() <=
                    imported.value.bank.articulations.size() + 1,
            "the re-imported bank is the used span plus at most the streamed sample row (" +
                std::to_string(again.value.bank.articulations.size()) + " of " +
                std::to_string(imported.value.bank.articulations.size()) + "+1)");
      // Bends survive the round trip (0xA4/0xD8 -> 0x5D/0x5C -> A4/D8). 109 Battle has no
      // bends of its own, so the assertion is EQUALITY (0 == 0); the bendy fixture below
      // proves the inverse mapping with a non-zero count.
      int a4Again = 0;
      for (const auto& track : again.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xA4) ++a4Again;
        }
      }
      int a4Source = 0;
      for (const auto& track : imported.value.sequence.tracks) {
        for (const auto& event : track.events) {
          if (event.opcode == 0xA4) ++a4Source;
        }
      }
      check(a4Again == a4Source, "the re-imported pitch-slide count matches the source (got " +
                                     std::to_string(a4Again) + " vs " + std::to_string(a4Source) +
                                     ")");
    }
  }

  // ---- THE BENDY FIXTURE: 410 Challenge carries 1140 source 0x5C bends (the census) ----
  {
    const auto bendyMini = dir / "410 Challenge.minipsf2";
    if (fs::exists(bendyMini)) {
      const auto bendyParsed = psf::parseFile(bendyMini);
      check(bendyParsed.ok(), "410 Challenge.minipsf2 parses");
      if (bendyParsed.ok()) {
        std::span<const std::uint8_t> bbgm;
        std::span<const std::uint8_t> bwd;
        for (const auto& [name, data] : bendyParsed.value.psf2Files) {
          if (bbgm.empty() && name.rfind("music/", 0) == 0 && name.ends_with(".bgm")) bbgm = data;
          if (bwd.empty() && name.rfind("wave/", 0) == 0 && name.ends_with(".wd")) bwd = data;
        }
        const auto bendyImported = codec::ps2::importSquarePs2(bbgm, bwd, options);
        check(bendyImported.ok(), "410 Challenge imports");
        if (bendyImported.ok()) {
          int bendA4 = 0;
          for (const auto& track : bendyImported.value.sequence.tracks) {
            for (const auto& event : track.events) {
              if (event.opcode == 0xA4) ++bendA4;
            }
          }
          check(bendA4 > 0, "410 Challenge's bends map to A4 events (got " + std::to_string(bendA4) + ")");
          request.sequence = &bendyImported.value.sequence;
          request.bank = &bendyImported.value.bank;
          const auto bendyEncoded = ffx->encode(request);
          check(bendyEncoded.ok(), "410 Challenge encodes");
          if (bendyEncoded.ok()) {
            const auto bendyExported = psf::parse(bendyEncoded.value.bytes);
            check(bendyExported.ok(), "the bendy export parses");
            if (bendyExported.ok()) {
              char bnum[8];
              std::snprintf(bnum, sizeof(bnum), "%03d",
                            static_cast<int>(bendyImported.value.sequence.id));
              char bnum4[8];
              std::snprintf(bnum4, sizeof(bnum4), "%04d",
                            static_cast<int>(bendyImported.value.sequence.id));
              const auto bendyAgain = codec::ps2::importSquarePs2(
                  bendyExported.value.psf2File(std::string("music/data/music") + bnum + ".bgm"),
                  bendyExported.value.psf2File(std::string("wave/wave") + bnum4 + ".wd"), options);
              check(bendyAgain.ok(), "the bendy export re-imports");
              if (bendyAgain.ok()) {
                int bendA4Again = 0;
                for (const auto& track : bendyAgain.value.sequence.tracks) {
                  for (const auto& event : track.events) {
                    if (event.opcode == 0xA4) ++bendA4Again;
                  }
                }
                check(bendA4Again == bendA4,
                      "the bendy round trip keeps every pitch-slide event (" +
                          std::to_string(bendA4Again) + " vs " + std::to_string(bendA4) + ")");
              }
            }
          }
        }
      }
    }
  }

  // ---- THE ORACLE PLAYS THE EXPORT (skips cleanly when the tracer is absent) ----
  // The oracle half writes beside the BUILD, not under the user profile: cmd.exe mangles an
  // apostrophe inside the profile path ("I'm Mat Man") even through the quoted form, and the
  // tracer then cannot open its output. The build directory has neither spaces nor apostrophes.
  const fs::path traceExe(AKSEQ_SPU_TRACE);
  const fs::path outDir = fs::current_path() / "ffx_export_oracle_tmp";
  std::error_code ec;
  fs::create_directories(outDir, ec);
  fs::copy_file(dir / "ffx.psf2lib", outDir / "ffx.psf2lib", fs::copy_options::overwrite_existing, ec);
  // A spaceless name keeps cmd.exe quoting out of the oracle invocation entirely.
  const fs::path outFile = outDir / "battle_export.minipsf2";
  writeFile(outFile, encoded.value.bytes);
  const fs::path jsonl = outDir / "export_trace.jsonl";
  if (!fs::exists(traceExe)) {
    std::printf("ffx_export: SKIP oracle half (no %s)\n", traceExe.string().c_str());
    std::printf("ffx_export: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed > 0 ? 1 : 3;
  }
  // cmd.exe quoting: the explicit `cmd /c ""...""` form survives spaces AND apostrophes in
  // the path (the user profile directory contains "I'm"; a bare system("... \"...\"") does not).
  const std::string cmd =
      "cmd /c \"\"" + traceExe.string() + "\" \"" + outFile.string() + "\" \"" + jsonl.string() +
      "\" 2\"";
  const int rc = std::system(cmd.c_str());
  check(rc == 0, "psf_spu_trace plays the exported minipsf2 (exit " + std::to_string(rc) + ")");
  // Count KON-ish activity: the trace's k="v" lines with envx>0 decide "it made sound".
  std::ifstream trace(jsonl);
  std::string line;
  int nonzero = 0;
  int lines = 0;
  while (std::getline(trace, line)) {
    ++lines;
    if (line.find("\"envx\":0") == std::string::npos &&
        (line.find("\"k\":\"v\"") != std::string::npos)) {
      ++nonzero;
    }
  }
  check(lines > 1000 && nonzero > 0,
        "the oracle trace has voice snapshots with a non-zero envelope (lines " +
            std::to_string(lines) + ", nonzero " + std::to_string(nonzero) + ")");

  std::printf("ffx_export: %d passed, %d failed\n", g_passed, g_failed);
  return g_failed > 0 ? 1 : 0;
}
