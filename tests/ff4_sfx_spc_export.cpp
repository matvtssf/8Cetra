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

  // STRAIGHT-FROM-THE-ROM STREAMS (docs/129 follow-up). The `.spc` the user hears must play the
  // cartridge's own commands, not our FF7-shaped re-encoding: the effect bank and the two voice streams
  // are copied verbatim into the snapshot and the header pointers are set to them. This is what lets the
  // file be the reference for the app's conversion, so it is checked structurally here.
  {
    const auto raw = akseq::codec::snes::readFf4EffectRawStreams(rom, 108);
    check(raw.streams.size() == 2, "effect 108 exposes two raw voice streams");
    if (raw.streams.size() == 2) {
      check(raw.streams[0].size() == 47 && raw.streams[1].size() == 34,
            "effect 108's raw streams are the measured 47 + 34 bytes, got " +
                std::to_string(raw.streams[0].size()) + " + " + std::to_string(raw.streams[1].size()));
      check(!raw.streams[0].empty() && raw.streams[0].front() == 0xF2 &&
                raw.streams[0].back() == 0xF1,
            "effect 108's first raw stream starts at its F2 command and ends at F1");
    }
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
        check(patched, "the raw ROM stream patch applies (" + detail + ")");
        if (patched) {
          const std::size_t aram = 0x100;
          const auto pointer = [&spc, aram](std::size_t track) {
            return static_cast<std::uint16_t>(spc[aram + 0x2000 + track * 2] |
                                              (spc[aram + 0x2001 + track * 2] << 8));
          };
          const auto bytesAt = [&spc, aram](std::size_t word, std::size_t count) {
            std::vector<std::uint8_t> bytes;
            for (std::size_t i = 0; i < count && i < 0x100; ++i) {
              bytes.push_back(spc[aram + word + i]);
            }
            return bytes;
          };
          // The game's effect-start routine uses the last two tracks (live capture: S-DSP voices 6/7),
          // and every other track pointer is zeroed so the base song does not play underneath the effect.
          const auto first = pointer(6);
          const auto second = pointer(7);
          check(first != 0 && second != 0, "raw pointers are written at tracks 6 and 7");
          bool othersZero = true;
          for (std::size_t track = 0; track < 8; ++track) {
            if (track == 6 || track == 7) continue;
            if (pointer(track) != 0) othersZero = false;
          }
          check(othersZero, "the base song's other six track pointers are cleared (no bleed)");
          // The first stream is preceded by the four-byte instant tempo set the raw patch writes
          // (`D2 00 00 6F`, FF4's 120 BPM) because effect streams carry no tempo of their own and the
          // base snapshot's captured mid-song tempo left the file playing at a crawl.
          const std::vector<std::uint8_t> at0 = bytesAt(first, 4 + raw.streams[0].size());
          check(at0.size() == 4 + raw.streams[0].size() && at0[0] == 0xD2 && at0[1] == 0x00 &&
                    at0[2] == 0x00 &&
                    std::equal(raw.streams[0].begin(), raw.streams[0].end(), at0.begin() + 4),
                "the first header pointer addresses the tempo set and then the cartridge's first stream");
          const std::vector<std::uint8_t> at1 = bytesAt(second, raw.streams[1].size());
          check(at1.size() == raw.streams[1].size() &&
                    std::equal(raw.streams[1].begin(), raw.streams[1].end(), at1.begin()),
                "the second header pointer addresses the cartridge's second stream verbatim");
          // The bank is deliberately NOT copied into $B300: nothing executes from it (effect streams have
          // no absolute jumps), and copying it over a song capture's data is what broke pitches/bleed.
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
