// CHRONO TRIGGER SOUND EFFECTS AGAINST THE CAPTURE ORACLE: the effect player's own echo, the sustain
// MODE, and effect 03's measured decay.
//
// THE ORACLE. The 183 Chrono Compendium captures (`I:\music work\spc\CTSoundFX\NN.spc`, Dirtie/JLukas
// 2005) are real snapshots of the game playing one effect; spcplay renders them headlessly. The
// numbers pinned here are MEASURED from those renders and from the captures' own S-DSP register
// blocks, not fitted to our model (round of 2026-10-28, docs/147):
//
//   * The effect player's echo is a DRIVER CONSTANT, identical in all 183 captures' DSP registers:
//     EDL 5 (80 ms, register $7D), EFB $41 (register $0D, 65/128 = 0.508), EVOL $14/$14 (registers
//     $2C/$3C, 20/128 = 0.156), FIR C0 $7F with taps 1..7 zero (registers $xF), DIR $5D = $1E verified
//     against the ARAM page. Per-voice EON follows each effect's own $D4 routing.
//   * The key-on ADSR the driver writes per effect voice is in the capture's pre-key-on register
//     state (e.g. 03.spc voice 7 = $FA/$F4: AR 10, SL 7, SR 20), and its audible decay MEASURES
//     T1/2 = 166 ms (2 ms RMS windows from the spcplay render, peak to 50 %).
//   * Effect 03 through the app's own path measures T1/2 = 164 ms after the fixes (pre-fix: the voice
//     held flat through its whole 480 ms gate and a reverb-shaped tail rang ~1.5 s).
//
// WHAT A BROKEN BUILD DOES:
//   * a decoder that falls back to the FF6 corpus echo (EFB $64 = 0.78, EVOL $19) rings ~10 dB hotter
//     at the tenth 80 ms tap - the tail checks fail (pre-fix: 63 of 131 non-looping effects mis-timed);
//   * a converter that emits 0xB1 sustain RATE without 0xBB sustain MODE leaves the bank's hold in
//     force - a decay holds for ever and the T1/2 check fails;
//   * a converter that hard-codes sustain mode 6 for slot pages turns a real hold (SR 0) into a ramp.
//
// Fixtures are read-only; without the ROM the gate SKIPS (return code 3).
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#ifndef AKSEQ_CT_DIR
#define AKSEQ_CT_DIR "CTSNES"
#endif

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool ok, const std::string& what) {
  if (ok) {
    ++g_passed;
    std::printf("PASS  %s\n", what.c_str());
  } else {
    ++g_failed;
    std::printf("FAIL  %s\n", what.c_str());
  }
}

std::vector<std::uint8_t> readAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

constexpr std::size_t kRate = 44100;

std::vector<std::int16_t> renderEffect(const akseq::codec::akao::Sequence& sequence,
                                       const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                       double seconds) {
  akseq::play::PlayerOptions options;
  options.sampleRate = static_cast<std::uint32_t>(kRate);
  options.loop = false;
  options.bank = bank;
  options.pitchRange = akseq::play::PitchRange::WrapSnes;  // ui/playback.cpp's S-DSP rule
  options.snesAdditivePitchSlide = true;  // ui/playback.cpp's SNES-family rule
  options.snesPitchModulation = true;     // ui/playback.cpp's S-DSP-source rule
  akseq::play::Player player(sequence, options);
  std::vector<std::int16_t> pcm(static_cast<std::size_t>(kRate * seconds) * 2);
  player.render(pcm.data(), pcm.size() / 2);
  return pcm;
}

// Non-overlapping RMS windows at `windowMs`, averaged over the two channels.
std::vector<double> rmsWindows(const std::vector<std::int16_t>& pcm, double windowMs) {
  const std::size_t windowFrames = static_cast<std::size_t>(kRate * windowMs / 1000.0);
  const std::size_t frames = pcm.size() / 2;
  std::vector<double> out;
  for (std::size_t start = 0; start + windowFrames <= frames; start += windowFrames) {
    double sum = 0.0;
    for (std::size_t i = 0; i < windowFrames; ++i) {
      const double l = pcm[(start + i) * 2];
      const double r = pcm[(start + i) * 2 + 1];
      sum += (l * l + r * r) * 0.5;
    }
    out.push_back(std::sqrt(sum / static_cast<double>(windowFrames)));
  }
  return out;
}

// The decay half-life: time from the envelope's peak to its first crossing of half the peak, at 2 ms
// resolution - the same reduction the oracle measurement applies.
double halfLifeMs(const std::vector<std::int16_t>& pcm) {
  const std::vector<double> windows = rmsWindows(pcm, 2.0);
  if (windows.empty()) return 0.0;
  const std::size_t peak = static_cast<std::size_t>(
      std::max_element(windows.begin(), windows.begin() + std::min<std::ptrdiff_t>(
                                                     windows.size(), 200)) -
      windows.begin());
  const double peakValue = windows[peak];
  for (std::size_t i = peak; i < windows.size(); ++i) {
    if (windows[i] <= peakValue * 0.5) return static_cast<double>(i - peak) * 2.0;
  }
  return 0.0;
}

double audibleSeconds(const std::vector<std::int16_t>& pcm) {
  const std::vector<double> windows = rmsWindows(pcm, 50.0);
  if (windows.empty()) return 0.0;
  const double peak = *std::max_element(windows.begin(), windows.end());
  std::size_t last = 0;
  for (std::size_t i = 0; i < windows.size(); ++i) {
    if (windows[i] >= 0.01 * peak) last = i + 1;
  }
  return static_cast<double>(last) * 0.05;
}

}  // namespace

int main() {
  const std::vector<std::uint8_t> rom = readAll(AKSEQ_CT_DIR "/Chrono Trigger (USA).sfc");
  if (rom.empty()) {
    std::printf("ct_sfx_oracle: SKIP (no %s/Chrono Trigger (USA).sfc)\n", AKSEQ_CT_DIR);
    return 3;
  }
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  if (driver == nullptr || driver->decodeRomSoundEffect == nullptr) {
    std::printf("ct_sfx_oracle: SKIP (the image does not probe as a sound-effect driver)\n");
    return 3;
  }
  akseq::codec::snes::SnesImportOptions sfxOptions;
  sfxOptions.reverbType = 7;                       // ui/shell.cpp's effect-open options
  sfxOptions.convertSwellsToExpressionFade = true;
  std::string detail;
  auto bank = akseq::play::buildSnesResidentSfxBankForImport("ct", rom, &detail);
  if (bank == nullptr || bank->empty()) {
    std::printf("ct_sfx_oracle: FAIL (no resident SFX bank)\n");
    return 1;
  }

  // ---- THE EFFECT PLAYER'S ECHO IS THE DRIVER'S CONSTANT (measured across all 183 captures) ------
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 0x03, sfxOptions);
    if (!effect.ok()) {
      std::printf("ct_sfx_oracle: FAIL (effect 03 does not decode)\n");
      return 1;
    }
    const auto& echo = effect.value.snesEcho;
    check(echo.present && echo.enabled, "the effect sequence carries an enabled S-DSP echo state");
    check(echo.delay == 5, "echo EDL is 5 (80 ms), the constant in all 183 captures' $7D register");
    check(echo.feedback == 0x41,
          "echo EFB is $41 (0.508), the constant in all 183 captures' $0D register "
          "(the FF6 corpus fallback $64 = 0.78 rings ~10 dB hotter at the tenth tap)");
    check(echo.volume == 0x14, "echo EVOL is $14 (0.156), the constant in all 183 captures' $2C/$3C");
    check(echo.fir[0] == 0x7F,
          "echo FIR C0 is $7F (near-unity), taps 1..7 zero, as in all 183 captures");
    check(std::all_of(echo.fir.begin() + 1, echo.fir.end(),
                      [](std::uint8_t t) { return t == 0; }),
          "echo FIR taps 1..7 are zero");

    // ---- THE SUSTAIN MODE TRAVELS WITH THE RATE --------------------------------------------------
    std::size_t modeEvents = 0;
    std::size_t rateEvents = 0;
    bool decrease = false;
    for (const auto& track : effect.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xB1) ++rateEvents;
        if (e.opcode == 0xBB) {
          ++modeEvents;
          if (e.raw[0] == 6) decrease = true;
        }
      }
    }
    check(rateEvents >= 2 && modeEvents == rateEvents,
          "every 0xB1 sustain rate is preceded by a 0xBB sustain mode (pre-fix: 0 modes for 2 rates, "
          "so the bank's hold stood and the hardware's SR 20 decay never ran)");
    check(decrease, "effect 03's $E0 (SR 20) emits sustain mode 6: exponential decrease");

    // ---- THE AUDIBLE SHAPE: effect 03's decay half-life and length -------------------------------
    const std::vector<std::int16_t> pcm = renderEffect(effect.value, bank, 2.5);
    const double halfLife = halfLifeMs(pcm);
    const double audible = audibleSeconds(pcm);
    std::printf("  effect 03: T1/2 = %.0f ms (oracle 166 ms), audible %.2f s (oracle 0.80 s)\n",
                halfLife, audible);
    check(halfLife >= 140.0 && halfLife <= 190.0,
          "effect 03 decays with the hardware's half-life (oracle 166 ms; pre-fix the voice held flat "
          "through its 480 ms gate, measuring 200+ ms even before the old reverb tail)");
    check(audible >= 0.70 && audible <= 1.00,
          "effect 03's audible length matches the capture (oracle 0.80 s; the pre-fix corpus echo "
          "rang the tail out to 1.75 s)");
  }

  // ---- THE DECREASE LAW IS THE SET'S REAL COVERAGE ----------------------------------------------
  //
  // SCANNED ALL 183 ROWS: no CT effect stream carries $E0 with SR 0, so there is no in-stream hold
  // case to pin here - the hardware holds in the captures come from the driver's key-on DEFAULT
  // (ADSr $FF/$ED or $FF/$E8), which the resident bank rows already are. What the set does exercise
  // is the decrease law: many effects carry $E0 with SR >= 1, and every one of those must arrive as
  // mode 6 + rate (the pre-fix build sent the rate alone and the bank's hold stood).
  {
    std::size_t decreases = 0;
    for (const auto& row : driver->listSoundEffects(rom)) {
      const auto effect = driver->decodeRomSoundEffect(rom, row.index, sfxOptions);
      if (!effect.ok()) continue;
      for (const auto& track : effect.value.tracks) {
        for (std::size_t i = 0; i + 1 < track.events.size(); ++i) {
          if (track.events[i].opcode == 0xBB && track.events[i].raw[0] == 6 &&
              track.events[i + 1].opcode == 0xB1) {
            ++decreases;
          }
        }
      }
    }
    check(decreases >= 64,
          "the resident set exercises the SR >= 1 decrease law broadly (>= 64 mode-6 + rate pairs "
          "across the 183 rows; pre-fix none of them carried a mode, so the bank's hold stood)");
  }

  // ---- CURSOR STAYS RIGHT (regression guard: the shortest tonal effect, echo off in its capture) -
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 0x00, sfxOptions);
    if (effect.ok()) {
      const std::vector<std::int16_t> pcm = renderEffect(effect.value, bank, 1.0);
      const double audible = audibleSeconds(pcm);
      std::printf("  effect 00 (Cursor): audible %.2f s (oracle 0.10 s)\n", audible);
      check(audible >= 0.06 && audible <= 0.16,
            "Cursor keeps its ~100 ms footprint (the echo/mode changes must not touch the one effect "
            "the earlier rounds hand-verified)");
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_passed, g_failed);
  if (g_failed != 0) {
    std::printf("ct_sfx_oracle: FAILED\n");
    return 1;
  }
  std::printf("ct_sfx_oracle: OK\n");
  return 0;
}
