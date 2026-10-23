// THE FF4 SOUND-EFFECT .spc EXPORT (2026-10-22). The user, after the noise-clock fix: "as a scratch tester are
// you able to export the detected FF4 sound effects into a folder and make them all SPC? then we can test them
// in a hardware accurate emulator."
//
// This pins the pipeline that produced those files, without a file dialog or a folder:
//   ROM -> driver listSoundEffects -> decodeRomSoundEffect -> exportSnesSpc (the app's supplied reference
//   snapshot) -> decodeSpcToFf7 (the project's own importer) must come back non-empty.
//
// WHAT A BROKEN BUILD WOULD DO: an export that writes a valid SPC container around nothing re-imports with
// zero tracks and fails here; an effect whose decode regressed fails at the decode; an effect the writer
// cannot encode fails at the writer. The check also pins effect 52, whose model reaches key 191 - the pitch
// ceiling this round is investigating (`AkaoBank::pitchFor` clamps the register at 0x3FFF) - so the export
// path is exercised on the extreme-pitch effects the user hears as wrong, not only on the easy ones.
//
// Fixtures are gitignored; a run without FF4SNES/ exits 3 (SKIP), the same convention as the other ROM tests.

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // decodeSpcToFf7
#include "akseq/codec/snes/snes_export_base.h"
#include "akseq/codec/snes/snes_spc.h"

namespace fs = std::filesystem;
using akseq::codec::snes::SnesImportOptions;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readFile(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

fs::path findRom(const fs::path& dir) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return {};
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (!entry.is_regular_file()) continue;
    const std::string ext = entry.path().extension().string();
    if (ext == ".sfc" || ext == ".smc") return entry.path();
  }
  return {};
}

}  // namespace

int main() {
  const fs::path romPath = findRom(AKSEQ_FF4SNES_DIR);
  if (romPath.empty()) {
    std::printf("ff4_sfx_spc_export: SKIP - no FF4 ROM fixture\n");
    return 3;
  }
  const std::vector<std::uint8_t> rom = readFile(romPath);
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  check(driver != nullptr, "the FF4 ROM is identified by the ff4 driver");
  if (driver == nullptr) return 1;
  check(driver->listSoundEffects != nullptr && driver->decodeRomSoundEffect != nullptr,
        "the ff4 driver offers the effect reader");

  const std::span<const std::uint8_t> supplied = akseq::codec::snes::suppliedSnesExportBase("ff4");
  check(!supplied.empty(), "the app supplies an FF4 reference snapshot for the writer");
  const auto base = akseq::codec::snes::SpcSnapshot::fromBytes(supplied);
  check(base.ok(), "the supplied FF4 reference snapshot parses");
  if (!base.ok()) return 1;

  akseq::codec::snes::SnesImportOptions decodeOptions{};
  decodeOptions.reverbType = 7;
  decodeOptions.convertSwellsToExpressionFade = true;

  const auto effects = driver->listSoundEffects(rom);
  check(effects.size() == 126, "the FF4 cartridge lists 126 effects, got " +
                                   std::to_string(effects.size()));

  std::size_t exported = 0;
  std::size_t effectsWithNotes = 0;
  std::size_t effectsReimported = 0;
  int effect52MaxKey = -1;
  for (const auto& effect : effects) {
    auto decoded = driver->decodeRomSoundEffect(rom, effect.index, decodeOptions);
    check(decoded.ok(), "effect " + std::to_string(effect.index) + " decodes: " +
                            akseq::base::codeName(decoded.error.code));
    if (!decoded.ok()) continue;

    std::size_t notes = 0;
    for (const auto& track : decoded.value.tracks) {
      for (const auto& event : track.events) {
        if (event.category == akseq::codec::akao::Category::Note) {
          ++notes;
          if (effect.index == 52) {
            if (effect52MaxKey < 0 || event.key > effect52MaxKey) effect52MaxKey = event.key;
          }
        }
      }
    }

    akseq::codec::snes::SpcExportOptions exportOptions{};
    exportOptions.maxTracks = 8;
    exportOptions.title = effect.title;
    exportOptions.gameTitle = driver->displayName;
    auto result =
        akseq::codec::snes::exportSnesSpc("ff4", decoded.value, supplied, exportOptions);
    check(result.ok(), "effect " + std::to_string(effect.index) + " writes a .spc: " +
                           akseq::base::codeName(result.error.code));
    if (!result.ok()) continue;
    check(result.value.spc.size() == akseq::codec::snes::kSpcSnapshotSize,
          "effect " + std::to_string(effect.index) + " wrote a full-size snapshot");
    ++exported;

    auto again = akseq::codec::snes::decodeSpcToFf7(result.value.spc);
    check(again.ok(), "the written effect " + std::to_string(effect.index) +
                          " re-imports: " + akseq::base::codeName(again.error.code));
    if (!again.ok()) continue;
    std::size_t againNotes = 0;
    for (const auto& track : again.value.tracks) {
      for (const auto& event : track.events) {
        if (event.category == akseq::codec::akao::Category::Note) ++againNotes;
      }
    }
    if (notes > 0) {
      ++effectsWithNotes;
      check(!again.value.tracks.empty() && againNotes > 0,
            "effect " + std::to_string(effect.index) +
                " re-imports with tracks and notes (an empty re-import is a container with nothing in it)");
      if (!again.value.tracks.empty() && againNotes > 0) ++effectsReimported;
    }
  }
  std::printf("exported %zu of %zu effect(s); %zu had notes, %zu of those re-imported with notes\n",
              exported, effects.size(), effectsWithNotes, effectsReimported);
  check(exported == effects.size(), "every listed effect was written");
  check(effectsWithNotes == effects.size(),
        "every FF4 effect carries notes, got " + std::to_string(effectsWithNotes));
  check(effectsReimported == effectsWithNotes,
        "every effect with notes re-imports with notes, got " + std::to_string(effectsReimported));
  check(effect52MaxKey == 191,
        "effect 52's model still reaches key 191 - the pitch-register ceiling case the emulator test "
        "exists for (got " + std::to_string(effect52MaxKey) + ")");

  if (g_failures == 0) {
    std::printf("ff4_sfx_spc_export: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("ff4_sfx_spc_export: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
