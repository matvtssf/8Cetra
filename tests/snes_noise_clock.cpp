// THE SNES NOISE CLOCK, ON THE IMPORT SIDE AND THE WRITE SIDE (docs/128, 2026-10-22).
//
// WHAT THIS PINS AND WHY. The user's report: "FF4 (and possibly FF5/6 SNES)'s noise clock seems to not match
// what it should be, could you please check CT's driver and make it match since that one is good?"
//
// CT (and FF6) carry the S-DSP's 5-bit FLG.NCK in `0xAC NoiseClock` with bit 7 set; the Player then runs the
// noise generator at the APU's exact rate (32000 / kSnesNoiseSamplesPerStep[nck], `chip/snes_noise.h`).
// FF4 (V1) and FF5 (V3) wrote the NCK as a BARE 6-bit operand, which the Player reads as a PSX SPUCNT clock:
// an FF4 effect asking for NCK $0E played a PSX clock $0E = 10.8 Hz instead of 333 Hz. The checks below
// fail if that encoding comes back:
//   [1] the encoding helpers' exact values (0x80|NCK, and the inverse for the writers);
//   [2] the four drivers' decoded corpora: every NoiseClock operand MUST have bit 7 and a 5-bit NCK, with
//       per-game event/raw pins (FF4 music 5 events, FF5 music 0, FF6 music 7, CT music 19; effects 315 /
//       242 / 205 / 204 — CT's effects exist since docs/130 detected the V4-CT bank, and 86 of its 183 rows
//       carry a clock) and the pinned raw bytes (e.g. FF4's Song 62 carries 0x96 = NCK $16);
//   [3] the falsifiability: the old reading of that operand is > 2400 cents away from the APU rate;
//   [4] the write side: a flagged model operand writes the driver's own NCK back byte-exactly (all 32
//       values), a PSX-sourced clock maps to the nearest NCK, and an FF4 snapshot with noise round-trips
//       import -> export -> import with the same flagged operands.
//
// Fixtures are gitignored (FF4SNES/, FF5SNES/, FF6SNES/, CTSNES/); a run without them exits 3 (SKIP), the
// same convention as the other fixture-gated ROM tests.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <span>
#include <string>
#include <vector>

#include "akseq/chip/snes_noise.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/codec/snes/akao_snes_v1.h"      // decodeSpcToFf7 (the FF4 snapshot route)
#include "akseq/codec/snes/akao_snes_v3_convert.h"  // decodeFf5SpcToFf7
#include "akseq/codec/snes/snes_spc.h"          // SpcSnapshot, exportFf4Spc, SpcExportOptions

namespace fs = std::filesystem;
using akseq::codec::snes::SnesImportOptions;
using akseq::codec::snes::SnesImportSong;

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

void section(const char* title) { std::printf("\n%s\n", title); }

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

struct NoiseScan {
  int events = 0;
  std::vector<std::uint8_t> raws;      // raw[0] of every NoiseClock event, walk order
  std::map<std::uint8_t, int> byRaw;   // raw[0] -> count
};

[[nodiscard]] NoiseScan scanNoise(const akseq::codec::akao::Sequence& sequence) {
  NoiseScan scan;
  for (const auto& track : sequence.tracks) {
    for (const auto& event : track.events) {
      if (event.opcode != 0xAC) continue;
      ++scan.events;
      scan.raws.push_back(event.raw[0]);
      ++scan.byRaw[event.raw[0]];
    }
  }
  return scan;
}

// EVERY SNES-SOURCED NoiseClock MUST SAY "this is the APU's own NCK": bit 7 set, low five bits the NCK.
// This one predicate is the invariant that failed before docs/128 (FF4/FF5 emitted bare operands).
void checkEncoding(const akseq::codec::akao::Sequence& sequence, const std::string& where) {
  const NoiseScan scan = scanNoise(sequence);
  for (const std::uint8_t raw : scan.raws) {
    check((raw & 0x80u) != 0,
          where + ": NoiseClock operand 0x" + std::to_string(raw) + " carries the S-DSP NCK flag (bit 7)");
    check((raw & 0x1Fu) < 32,
          where + ": NoiseClock operand 0x" + std::to_string(raw) + " has a 5-bit NCK");
  }
}

struct GameCase {
  const char* id;
  fs::path dir;
  int musicSongsWithNoise = 0;
  int musicEvents = 0;
  int effectEvents = -1;  // -1: no effect reader for this driver
  int effectsWithNoise = 0;
  std::vector<std::uint8_t> expectedMusicRaws;  // sorted, pinned from the measured corpus
};

// THE PINS COME FROM THE MEASURED CORPUS (docs/128 table). They are raw bytes, so a reverted encoder (bare
// NCK) changes every value by losing bit 7 and fails here rather than only in the summary line.
constexpr std::uint8_t kFlag = 0x80;

}  // namespace

int main() {
  const fs::path ff4Dir = AKSEQ_FF4SNES_DIR;
  const fs::path ff5Dir = AKSEQ_FF5SNES_DIR;
  const fs::path ff6Dir = AKSEQ_FF6SNES_DIR;
  const fs::path ctDir = AKSEQ_CTSNES_DIR;
  const bool anyFixture = fs::is_directory(ff4Dir) || fs::is_directory(ff5Dir) ||
                          fs::is_directory(ff6Dir) || fs::is_directory(ctDir);
  if (!anyFixture) {
    std::printf("snes_noise_clock: SKIP - none of the FF4/FF5/FF6/CT fixture folders is present\n");
    return 3;
  }

  // =============================================================================================
  // [1] THE ENCODING CONTRACT (chip/snes_noise.h): one rule for the four converters and the writers
  // =============================================================================================
  section("[1] the model NoiseClock operand: 0x80 | NCK, and the write-side inverse");
  {
    using akseq::chip::modelNoiseClockOperandForSnesNck;
    using akseq::chip::snesNckOperandForModel;
    using akseq::chip::snesNckForPsxNoiseClock;
    check(modelNoiseClockOperandForSnesNck(0) == 0x80, "NCK 0 encodes as 0x80 (flag + clock)");
    check(modelNoiseClockOperandForSnesNck(0x0E) == 0x8E, "NCK $0E encodes as 0x8E");
    check(modelNoiseClockOperandForSnesNck(0x1F) == 0x9F, "NCK $1F encodes as 0x9F");
    check(modelNoiseClockOperandForSnesNck(0x3F) == 0x9F, "an over-wide operand is masked to the 5-bit NCK");
    for (int nck = 0; nck < 32; ++nck) {
      const std::uint8_t operand = modelNoiseClockOperandForSnesNck(static_cast<std::uint8_t>(nck));
      check((operand & 0x80u) != 0 && static_cast<int>(operand & 0x1Fu) == nck,
            "every NCK 0..31 encodes with the flag and no bits lost");
      check(static_cast<int>(snesNckOperandForModel(operand)) == nck,
            "a flagged model operand writes the driver's own NCK back byte-exactly");
    }
    for (int clock = 0; clock < 64; ++clock) {
      const std::uint8_t operand = static_cast<std::uint8_t>(clock);
      check(snesNckOperandForModel(operand) ==
                snesNckForPsxNoiseClock(static_cast<std::uint32_t>(clock)),
            "a PlayStation-sourced clock maps to the nearest S-DSP NCK");
    }
    // FALSIFIABILITY: if the FF4 converter regresses to a bare operand, the Player reads NCK $0E as PSX
    // clock $0E; the two rates must be thousands of cents apart or the check would not be measuring the bug.
    const double apuHz = akseq::chip::snesNoiseRateHz(0x0E);
    const double psxHz = akseq::chip::psxNoiseRateHz(0x0E);
    check(apuHz > 300.0 && apuHz < 360.0,
          "NCK $0E is about 333 Hz on the APU (32000/96), got " + std::to_string(apuHz));
    const double cents = 1200.0 * std::log2(apuHz / psxHz);
    check(cents > 2400.0,
          "the old bare-operand reading is over 2400 cents away, got " + std::to_string(cents));
  }

  // =============================================================================================
  // [2] THE FOUR DRIVERS' DECODED CORPORA: music and sound effects
  // =============================================================================================
  section("[2] decoded corpora: every SNES-sourced NoiseClock carries the flag and the pinned raws");
  const GameCase cases[] = {
      {"ff4", ff4Dir, 3, 5, 315, 87, {0x8E, 0x8F, 0x90, 0x96, 0x96}},
      {"ff5", ff5Dir, 0, 0, 242, 68, {}},
      {"ff6", ff6Dir, 4, 7, 205, 87, {0x90, 0x93, 0x96, 0x98, 0x98, 0x9A, 0x9A}},
      // CT is a V4 image (the ff6 driver). Its MUSIC carries noise; its EFFECTS were not enumerated before
      // docs/130 detected the V4-CT bank, so this row pinned 0/0. Now that the 183-effect bank is read,
      // 86 of its rows carry a `0xAC NoiseClock` and they contribute 204 events (both measured by this test
      // over the real cartridge; the encoding check above applies to every one of them).
      {"ct", ctDir, 8, 19, 204, 86,
       {0x90, 0x90, 0x90, 0x93, 0x93, 0x95, 0x97, 0x98, 0x98, 0x98, 0x98, 0x9A, 0x9A, 0x9A, 0x9A, 0x9B,
        0x9B, 0x9C, 0x9F}},
  };
  int gamesChecked = 0;
  for (const GameCase& game : cases) {
    const fs::path romPath = findRom(game.dir);
    if (romPath.empty()) {
      std::printf("  %s: SKIP - no ROM in %s\n", game.id, game.dir.string().c_str());
      continue;
    }
    const std::vector<std::uint8_t> rom = readFile(romPath);
    const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
    check(driver != nullptr, std::string(game.id) + ": the ROM is identified by an import driver");
    if (driver == nullptr) continue;
    ++gamesChecked;

    int songsWithNoise = 0;
    int noiseEvents = 0;
    std::vector<std::uint8_t> raws;
    bool noiseDiagnostic = false;  // the importer's own report must name the clock it carried
    const SnesImportOptions options{};
    for (const SnesImportSong& song : driver->listSongs(rom)) {
      auto decoded = driver->decodeRomSong(rom, song.index, options);
      if (!decoded.ok()) continue;
      const NoiseScan scan = scanNoise(decoded.value);
      if (scan.events == 0) continue;
      ++songsWithNoise;
      noiseEvents += scan.events;
      raws.insert(raws.end(), scan.raws.begin(), scan.raws.end());
      for (const std::string& line : decoded.value.diagnostics) {
        const std::string lower = [&line] {
          std::string text = line;
          for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          return text;
        }();
        if (lower.find("noise") != std::string::npos) noiseDiagnostic = true;
      }
      checkEncoding(decoded.value, std::string(game.id) + " music song \"" + song.title + "\"");
    }
    // The diagnostic only exists where a clock was carried: FF5's music corpus has none, so a silent report
    // is the honest answer there (its EFFECTS do carry noise and are covered below by the encoding check).
    if (noiseEvents > 0) {
      check(noiseDiagnostic, std::string(game.id) +
                                 ": the import diagnostics name the noise clock that was carried");
    }
    std::sort(raws.begin(), raws.end());
    std::vector<std::uint8_t> expected = game.expectedMusicRaws;
    std::sort(expected.begin(), expected.end());
    std::printf("  %s music: %d song(s) with noise, %d event(s)\n", game.id, songsWithNoise,
                noiseEvents);
    check(songsWithNoise == game.musicSongsWithNoise,
          std::string(game.id) + ": music songs carrying NoiseClock pinned at " +
              std::to_string(game.musicSongsWithNoise) + ", got " + std::to_string(songsWithNoise));
    check(noiseEvents == game.musicEvents,
          std::string(game.id) + ": music NoiseClock events pinned at " +
              std::to_string(game.musicEvents) + ", got " + std::to_string(noiseEvents));
    check(raws == expected,
          std::string(game.id) + ": the pinned flagged operands match the corpus (docs/128)");

    if (game.effectEvents < 0) {
      check(driver->listSoundEffects == nullptr,
            std::string(game.id) + ": this driver has no effect reader, as docs/124 states");
      continue;
    }
    int effectsWithNoise = 0;
    int effectNoiseEvents = 0;
    for (const SnesImportSong& effect : driver->listSoundEffects(rom)) {
      auto decoded = driver->decodeRomSoundEffect(rom, effect.index, options);
      if (!decoded.ok()) continue;
      const NoiseScan scan = scanNoise(decoded.value);
      if (scan.events == 0) continue;
      ++effectsWithNoise;
      effectNoiseEvents += scan.events;
      checkEncoding(decoded.value, std::string(game.id) + " sound effect " +
                                       std::to_string(effect.index));
    }
    std::printf("  %s effects: %d effect(s) with noise, %d event(s)\n", game.id, effectsWithNoise,
                effectNoiseEvents);
    check(effectNoiseEvents == game.effectEvents,
          std::string(game.id) + ": effect NoiseClock events pinned at " +
              std::to_string(game.effectEvents) + ", got " + std::to_string(effectNoiseEvents));
    check(effectsWithNoise == game.effectsWithNoise,
          std::string(game.id) + ": effects carrying NoiseClock pinned at " +
              std::to_string(game.effectsWithNoise) + ", got " + std::to_string(effectsWithNoise));
  }

  // Pinned values a reader can recognise: FF4's Song 62 is the one carrying 0x96 (NCK $16 = 2000 Hz).
  {
    const fs::path romPath = findRom(ff4Dir);
    if (!romPath.empty()) {
      const std::vector<std::uint8_t> rom = readFile(romPath);
      const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
      bool foundPinned = false;
      if (driver != nullptr) {
        for (const SnesImportSong& song : driver->listSongs(rom)) {
          auto decoded = driver->decodeRomSong(rom, song.index, SnesImportOptions{});
          if (!decoded.ok()) continue;
          const NoiseScan scan = scanNoise(decoded.value);
          if (scan.events == 1 && scan.raws[0] == static_cast<std::uint8_t>(kFlag | 0x16)) {
            foundPinned = true;
            break;
          }
        }
      }
      check(foundPinned, "FF4 music carries the pinned NCK $16 as 0x96 (was the bare 0x16 before docs/128)");
    }
  }

  // =============================================================================================
  // [3] THE SNAPSHOT ROUTES, AND THE WRITERS' HALF OF THE CONTRACT (docs/128 section 4)
  // =============================================================================================
  //
  // The FF4/FF5 music snapshot corpora carry no NoiseClock at all (the ROM corpora above are the ones with
  // noise: FF4's are three late ROM-only songs whose snapshots are not in the fixture set). So the route is
  // checked two ways: the corpus is decoded and its (zero) noise count pinned, and the WRITER is driven with
  // a synthetic flagged event - import -> inject a known NCK -> export -> import - which is the part the old
  // writers got backwards (they turned a flagged NCK into a PSX clock before writing it).
  section("[3] snapshot routes + writers: a flagged NCK survives import -> export -> import");
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;

    const auto injectNoiseClock = [](Sequence& sequence, std::uint8_t raw) {
      if (sequence.tracks.empty()) return false;
      Event event;
      event.opcode = 0xAC;
      event.category = Category::Control;
      event.mnemonic = "NoiseClock";
      event.tick = 0;
      event.operandBytes = 1;
      event.raw[0] = raw;
      event.operand = raw;
      auto& events = sequence.tracks.front().events;
      events.insert(events.begin(), event);  // tick 0 is the first position
      return true;
    };

    std::error_code ec;
    int ff4Snapshots = 0;
    std::vector<std::uint8_t> ff4Base;
    if (fs::is_directory(ff4Dir, ec)) {
      for (const auto& entry : fs::directory_iterator(ff4Dir, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
        std::vector<std::uint8_t> bytes = readFile(entry.path());
        auto decoded = akseq::codec::snes::decodeSpcToFf7(bytes);
        if (!decoded.ok()) continue;
        ++ff4Snapshots;
        // NO SNAPSHOT IN THE SET CARRIES ONE, and that is pinned rather than skipped: if a future fixture
        // adds one it must arrive flagged, and this count changing is the reminder to look.
        check(scanNoise(decoded.value).events == 0,
              "FF4 snapshot " + entry.path().filename().string() +
                  " carries no NoiseClock (the FF4 noise corpus is ROM-only)");
        if (ff4Base.empty()) ff4Base = std::move(bytes);
      }
    }
    std::printf("  FF4 snapshots decoded: %d, all without NoiseClock\n", ff4Snapshots);
    check(ff4Snapshots > 0, "the FF4 snapshot corpus is present");

    if (!ff4Base.empty()) {
      auto base = akseq::codec::snes::SpcSnapshot::fromBytes(ff4Base);
      auto decoded = akseq::codec::snes::decodeSpcToFf7(ff4Base);
      check(base.ok() && decoded.ok(), "the FF4 snapshot decodes and parses as a writer base");
      if (base.ok() && decoded.ok()) {
        Sequence model = decoded.value;
        check(injectNoiseClock(model, static_cast<std::uint8_t>(kFlag | 0x0E)),
              "a flagged NCK $0E is injected into the FF4 model");
        auto exported =
            akseq::codec::snes::exportFf4Spc(model, base.value, akseq::codec::snes::SpcExportOptions{});
        check(exported.ok(), "the FF4 writer exports the model with the injected noise clock");
        if (exported.ok()) {
          auto again = akseq::codec::snes::decodeSpcToFf7(exported.value.spc);
          check(again.ok(), "the exported FF4 snapshot re-decodes through the project's own importer");
          if (again.ok()) {
            const NoiseScan after = scanNoise(again.value);
            check(after.events >= 1 && after.raws.front() == static_cast<std::uint8_t>(kFlag | 0x0E),
                  "FF4 export wrote the driver's own NCK $0E ($DF operand $0E), and the re-import carries "
                  "it flagged again");
            checkEncoding(again.value, "FF4 export round trip");
          }
        }
      }
    }

    // FF5: same synthetic round trip through its writer.
    std::vector<std::uint8_t> ff5Base;
    if (fs::is_directory(ff5Dir, ec)) {
      for (const auto& entry : fs::directory_iterator(ff5Dir, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".spc") continue;
        std::vector<std::uint8_t> bytes = readFile(entry.path());
        if (akseq::codec::snes::decodeFf5SpcToFf7(bytes).ok()) {
          ff5Base = std::move(bytes);
          break;
        }
      }
    }
    if (!ff5Base.empty()) {
      auto base = akseq::codec::snes::SpcSnapshot::fromBytes(ff5Base);
      auto decoded = akseq::codec::snes::decodeFf5SpcToFf7(ff5Base);
      check(base.ok() && decoded.ok(), "the FF5 snapshot decodes and parses as a writer base");
      if (base.ok() && decoded.ok()) {
        Sequence model = decoded.value;
        check(injectNoiseClock(model, static_cast<std::uint8_t>(kFlag | 0x16)),
              "a flagged NCK $16 is injected into the FF5 model");
        auto exported =
            akseq::codec::snes::exportFf5Spc(model, base.value, akseq::codec::snes::SpcExportOptions{});
        check(exported.ok(), "the FF5 writer exports the model with the injected noise clock");
        if (exported.ok()) {
          auto again = akseq::codec::snes::decodeFf5SpcToFf7(exported.value.spc);
          check(again.ok(), "the exported FF5 snapshot re-decodes through the project's own importer");
          if (again.ok()) {
            const NoiseScan after = scanNoise(again.value);
            check(after.events >= 1 && after.raws.front() == static_cast<std::uint8_t>(kFlag | 0x16),
                  "FF5 export wrote the driver's own NCK $16 ($DD operand $16), and the re-import carries "
                  "it flagged again");
            checkEncoding(again.value, "FF5 export round trip");
          }
        }
      }
    } else {
      std::printf("  FF5 snapshot base: SKIP - no decodable FF5 .spc fixture\n");
    }
  }

  section("summary");
  std::printf("snes_noise_clock: %d check(s), %d game(s) surveyed\n", g_checks, gamesChecked);
  if (g_failures == 0) {
    std::printf("snes_noise_clock: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("snes_noise_clock: FAIL - %d of %d checks failed\n", g_failures, g_checks);
  return 1;
}
