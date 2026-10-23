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
#include "akseq/codec/snes/ff4_sfx_raw_spc.h"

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

  // THE VIBRATO OPERAND ORDER (docs/24 section 11.6, applied 2026-10-22). Effect 108's stream says
  // `D8 00 02 FF`: delay 0, SCALE 2, DIVISOR 255. The driver's $10C7 divide uses operand 3 as the rate,
  // so the model must carry rate code for divisor 255 (0x7F, the slowest) and depth 2 (and 10 on the
  // second voice) - not the old reading's depth 255 with a fast code for 2, which made the app sound like
  // pitch modulation was on. This check fails loudly if the operands are swapped back.
  {
    auto decoded = driver->decodeRomSoundEffect(rom, 108, decodeOptions);
    check(decoded.ok(), "effect 108 decodes for the vibrato-operand check");
    if (decoded.ok()) {
      int b4 = 0;
      int depth2 = 0;
      int depth10 = 0;
      int shape2 = 0;
      int oldDepth = 0;
      for (const auto& track : decoded.value.tracks) {
        for (std::size_t i = 0; i < track.events.size(); ++i) {
          const auto& event = track.events[i];
          if (event.opcode != 0xB4) continue;
          ++b4;
          if (event.raw[1] != 0x7F) {
            std::printf("  effect 108 B4 rate code 0x%02X (expected 0x7F for divisor 255)\n",
                        event.raw[1]);
          }
          if (event.raw[2] == 2) ++shape2;
          if (i + 1 < track.events.size() && track.events[i + 1].opcode == 0xB5) {
            if (track.events[i + 1].raw[0] == 2) ++depth2;
            if (track.events[i + 1].raw[0] == 10) ++depth10;
            if (track.events[i + 1].raw[0] == 255) ++oldDepth;
          }
        }
      }
      check(b4 == 2, "effect 108 carries both voices' vibrato, got " + std::to_string(b4));
      check(shape2 == b4, "effect 108 vibrato uses FF4's unipolar shape 2");
      check(depth2 > 0 && depth10 > 0,
            "effect 108's vibrato DEPTH is FF4's operand 2 (2 and 10), not operand 3");
      check(oldDepth == 0, "effect 108 does not carry the old swapped depth 255");
    }
  }

  // THE EFFECT RUNS THROUGH THE GAME'S OWN SFX START ROUTINE (docs/129 follow-up). The previous version
  // relocated the ROM streams into the song header's tracks and played them as music; the driver's effect
  // state, table and sample path then differed and the pitch slide was applied in a state it was not
  // authored for (the user's "curving too steep / cycling the pitch register"). The export now patches a
  // copy of the driver's $15AD routine with the effect id and resumes the APU at a stub that calls it once
  // and then enters the main loop. Check that structure, and the bank/table the routine indexes.
  {
    auto decoded = driver->decodeRomSoundEffect(rom, 108, decodeOptions);
    check(decoded.ok(), "effect 108 decodes before the raw-stream check");
    if (decoded.ok()) {
      auto rawExported = akseq::codec::snes::exportSnesSpc(
          "ff4", decoded.value, supplied, akseq::codec::snes::SpcExportOptions{});
      check(rawExported.ok(), "effect 108 exports before the raw patch");
      if (rawExported.ok()) {
        std::vector<std::uint8_t> spc = rawExported.value.spc;
        std::string detail;
        const bool patched =
            akseq::codec::snes::patchFf4SpcWithRawEffect(spc, rom, 108, &detail);
        check(patched, "the raw ROM SFX patch applies (" + detail + ")");
        if (patched) {
          const std::size_t aram = 0x100;
          const auto at = [&spc, aram](std::size_t address) {
            return static_cast<std::uint16_t>(spc[aram + address] |
                                              (spc[aram + address + 1] << 8));
          };
          check((spc[0x25] | (spc[0x26] << 8)) == 0x2300,
                "the SPC700 PC resumes at the patch stub ($2300)");
          check(spc[0x2B] == 0xCF, "the APU stack is the driver's own $CF");
          const std::uint8_t expectedStub[6] = {0x3F, 0x00, 0x21, 0x5F, 0x61, 0x08};
          bool stubOk = true;
          for (std::size_t i = 0; i < 6; ++i) {
            if (spc[aram + 0x2300 + i] != expectedStub[i]) stubOk = false;
          }
          check(stubOk, "the stub is CALL $2100 / JMP $0861");
          check(spc[aram + 0x2100] == 0x2F && spc[aram + 0x2102] == 0xEA,
                "the patched routine branches past the CPU handshake");
          check(spc[aram + 0x2117] == 0xE8 && spc[aram + 0x2118] == 108,
                "MOV A,$F5 is replaced by MOV A,#effect id");
          check(spc[aram + 0x42] == 0 && spc[aram + 0x43] == 0,
                "the base song's master volume is zero, so only the effect is heard");
          check(at(0xFD00 + 4 * 108) == 0xC60D,
                "the driver's effect table entry for 108 points at the ROM stream $C60D");
          const bool bankMatches =
              std::equal(rom.begin() + akseq::codec::snes::kFf4EffectBankRom,
                         rom.begin() + akseq::codec::snes::kFf4EffectBankRom +
                             akseq::codec::snes::kFf4EffectBankBytes,
                         spc.begin() + static_cast<std::ptrdiff_t>(
                                          0x100 + akseq::codec::snes::kFf4EffectBankAram));
          check(bankMatches, "the effect bank the routine indexes is the ROM's bank");
        }
      }
    }
  }

  if (g_failures == 0) {
    std::printf("ff4_sfx_spc_export: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("ff4_sfx_spc_export: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
