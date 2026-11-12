// FF4 SOUND EFFECTS AGAINST THE SPC ORACLE: effect 02's duration and fade-in, effect 36's bend.
//
// THE ORACLE. The user's fixtures `I:\music work\spc\ff4\sfx\ff4_sfx_NNN.spc` run the game's own
// `$15AD` effect-start routine and are played by spcplay (SNESAPU) through a headless MCP wrapper; the
// numbers pinned here are MEASURED from those renders, not fitted to our model:
//
//   * EVERY UNMASKED spcplay RENDER PREPENDS EXACTLY 500 ms OF DIGITAL ZERO (16000 frames at 32 kHz; a
//     channel-masked render has no such block). So the RENDER is 0.5 s lead-in + audible content + ~1.0 s
//     of spcplay's silence detection. `ff4_sfx_002.spc` renders 3.700 s -> 2.200 s of content.
//   * Effect 02's amplitude envelope (non-overlapping 50 ms RMS windows of the t=0-aligned render):
//       1722.2, 2497.8, 2799.2, 2952.0, 3017.4, 3196.4, ... peak window 3236.9.
//     The first window is 53.2% of the peak and the attack reaches it over ~270 ms; the two dips at
//     1.15-1.20 s and 1.70-1.75 s are the $DC note envelope RE-ARMING at each key-on (the effect has three
//     notes 64 ticks apart). This is the user's "the fade ins are missing".
//   * Effect 02's content is 2.200 s for the model's 224 ticks = 9.62 ms/tick; 102 non-looping effects
//     give a median 9.62 ms/tick, i.e. the driver's fixed 9.6 ms effect tick.
//   * Effect 36's f0 (spcplay, 100 ms windows / 25 ms step): 2090.67 Hz -> 3998.21 Hz = +11.20
//     semitones, i.e. the second note's register rises 14400 -> 16376 as the cartridge's Mesen register
//     trace shows. The user's report: ours went 2049 -> 1159 Hz instead.
//
// WHAT A BROKEN BUILD DOES:
//   * the old 158 BPM constant plays effect 02 in 1.80 s (17.6% fast) - the duration check fails;
//   * a decoder that drops the 0xDC envelope programs (or that writes the program once) starts at 96% of
//     peak - the fade-in check fails;
//   * the old register endpoint wrapped 14 bits (base 16384 -> 0) and the render fell - the bend checks
//     fail.
//
// This file writes nothing to the tree except its stdout.
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_import_driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#ifndef AKSEQ_FF4_DIR
#define AKSEQ_FF4_DIR "FF4SNES"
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

// One effect rendered through the app's own path: the resident SFX bank and ui/playback.cpp's SNES
// player options. `seconds` of stereo PCM.
//
// THE PITCH RANGE IS WrapSnes, as ui/playback.cpp sets it for an S-DSP source (`isSdspHardware`): the
// S-DSP's 14-bit pitch register wraps rather than clamping. This matters: the gate used to leave the
// default (ExtendSamples), which routes high notes to the bank's octave-up copies and so never exercised
// the register-range code the app actually runs. MEASURED on effect 80: with WrapSnes the pre-fix bank
// wrapped the key-92 note's register to 133 (a bottomed-out note the user reported) while ExtendSamples
// played it through a copy and hid the defect. The gate must render what the app plays.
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

// Non-overlapping 50 ms RMS windows, averaged over the two channels - the same reduction the oracle
// measurement applies, so its "first window is 53% of peak" can be compared directly.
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

// The audible length: the end of the last 50 ms window whose RMS is at least 1% of the largest window's.
double audibleSeconds(const std::vector<double>& windows, double windowMs) {
  const double peak = windows.empty() ? 0.0 : *std::max_element(windows.begin(), windows.end());
  std::size_t last = 0;
  for (std::size_t i = 0; i < windows.size(); ++i) {
    if (windows[i] >= 0.01 * peak) last = i + 1;
  }
  return static_cast<double>(last) * windowMs / 1000.0;
}

// The dominant frequency of one window, by a direct DFT scan (the test has no FFT dependency). A DFT scan
// is used rather than autocorrelation because integer-lag autocorrelation reports a multiple of the period
// for a non-integer period (measured: 723 Hz for a 1447 Hz note, which looked like an octave error that was
// not there).
double windowFrequency(const std::vector<std::int16_t>& pcm, std::size_t startFrame,
                       std::size_t windowFrames) {
  const std::size_t frames = pcm.size() / 2;
  if (startFrame + windowFrames > frames || windowFrames == 0) return 0.0;
  std::vector<double> mono(windowFrames);
  double mean = 0.0;
  for (std::size_t i = 0; i < windowFrames; ++i) {
    mono[i] = 0.5 * (pcm[(startFrame + i) * 2] + pcm[(startFrame + i) * 2 + 1]);
    mean += mono[i];
  }
  mean /= static_cast<double>(windowFrames);
  for (double& value : mono) value -= mean;
  double bestMagnitude = 0.0;
  double bestFrequency = 0.0;
  for (double frequency = 100.0; frequency <= 3000.0; frequency += 5.0) {
    const double omega = 2.0 * 3.14159265358979323846 * frequency / static_cast<double>(kRate);
    double real = 0.0;
    double imaginary = 0.0;
    for (std::size_t i = 0; i < windowFrames; ++i) {
      const double phase = omega * static_cast<double>(i);
      real += mono[i] * std::cos(phase);
      imaginary -= mono[i] * std::sin(phase);
    }
    const double magnitude = real * real + imaginary * imaginary;
    if (magnitude > bestMagnitude) {
      bestMagnitude = magnitude;
      bestFrequency = frequency;
    }
  }
  return bestFrequency;
}

// The fundamental of the first sound, over a 60 ms window that starts at its first voiced 10 ms slot. Used
// for the absolute-octave check: effect 80's fixture plays its first note at ~1480 Hz, and the pre-fix
// octave bug played it an octave down (740 Hz).
double firstNoteFrequency(const std::vector<std::int16_t>& pcm, double windowMs = 60.0) {
  const std::size_t frames = pcm.size() / 2;
  const std::size_t window = static_cast<std::size_t>(kRate * windowMs / 1000.0);
  if (frames < window * 2) return 0.0;
  const std::vector<double> windows = rmsWindows(pcm, 10.0);
  const double peak = windows.empty() ? 0.0 : *std::max_element(windows.begin(), windows.end());
  std::size_t first = 0;
  while (first < windows.size() && windows[first] < 0.1 * peak) ++first;
  const std::size_t tenMs = static_cast<std::size_t>(kRate / 100.0);
  const std::size_t start = std::min(first * tenMs, frames > window ? frames - window : 0);
  return windowFrequency(pcm, start, window);
}

struct VoiceSample {
  double seconds = 0.0;
  std::uint16_t pitch = 0;
  std::uint16_t level = 0;
};

// Per-frame pitch/level trajectory (60 Hz), the same shape the cartridge trace has.
std::vector<std::vector<VoiceSample>> renderTrajectory(const akseq::codec::akao::Sequence& sequence,
                                                       const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                                       double seconds) {
  akseq::play::PlayerOptions options;
  options.sampleRate = static_cast<std::uint32_t>(kRate);
  options.loop = false;
  options.bank = bank;
  options.snesAdditivePitchSlide = true;
  options.snesPitchModulation = true;
  akseq::play::Player player(sequence, options);
  constexpr std::size_t kChunk = 735;  // 60 Hz
  std::vector<std::int16_t> pcm(kChunk * 2);
  std::vector<std::vector<VoiceSample>> out(8);
  const std::size_t chunks = static_cast<std::size_t>(seconds * kRate / kChunk);
  for (std::size_t c = 0; c < chunks; ++c) {
    player.render(pcm.data(), kChunk);
    for (std::size_t v = 0; v < out.size(); ++v) {
      VoiceSample sample;
      sample.seconds = static_cast<double>(c * kChunk) / kRate;
      sample.pitch = player.voicePitch(v);
      sample.level = player.voiceStatus(v).level;
      out[v].push_back(sample);
    }
  }
  return out;
}

}  // namespace

int main() {
  const std::string dir = AKSEQ_FF4_DIR;
  const std::vector<std::uint8_t> rom = readAll(dir + "/Final Fantasy IV (Japan).sfc");
  if (rom.empty()) {
    std::printf("ff4_sfx_oracle: SKIP - no FF4 ROM fixture\n");
    return 3;
  }
  const auto* driver = akseq::codec::snes::akaoSnesDriverForRom(rom);
  check(driver != nullptr && driver->decodeRomSoundEffect != nullptr,
        "the FF4 driver reads sound effects");
  if (driver == nullptr || driver->decodeRomSoundEffect == nullptr) return 1;

  std::string bankDetail;
  const auto bank = akseq::play::buildSnesResidentSfxBankForImport("ff4", rom, &bankDetail);
  check(bank != nullptr && !bank->empty(), "the resident FF4 SFX bank builds");
  if (bank == nullptr || bank->empty()) return 1;

  akseq::codec::snes::SnesImportOptions options;
  options.reverbType = 7;
  options.convertSwellsToExpressionFade = true;

  // ===========================================================================
  // [A] EFFECT 02: THE DURATION (the user's "ours is faster than it should be")
  // ===========================================================================
  std::printf("=== [A] effect 02 duration (oracle: 2.200 s of content) ===\n");
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 2, options);
    check(effect.ok(), "effect 02 decodes");
    if (effect.ok()) {
      // THE SYNTHETIC IMAGE CARRIES NO CAPTURED MAIN VOLUME, so the model must keep MVOL at unity: a zero
      // here makes WP-G's measured `dry *= MVOL/127` law scale the dry path to silence (the regression this
      // check exists for: pre-fix these recordings rendered with dry peak 0 and every envelope/pitch check
      // below failed against the oracle). See makeSfxSpc's comment for where unity is written.
      check(effect.value.snesEcho.present && effect.value.snesEcho.mainVolume == 127,
            "the synthetic FF4 SFX image keeps S-DSP MVOL at unity (no captured main volume)");
      const std::vector<std::int16_t> pcm = renderEffect(effect.value, bank, 5.0);
      const std::vector<double> windows = rmsWindows(pcm, 50.0);
      const double audible = audibleSeconds(windows, 50.0);
      std::int32_t lastTick = 0;
      std::uint16_t period = 25800;
      for (const auto& track : effect.value.tracks) {
        for (const auto& e : track.events) {
          lastTick = std::max(lastTick, e.tick);
          if (e.opcode == 0xE8) period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
        }
      }
      const double modelSeconds =
          lastTick * 60.0 / (48.0 * static_cast<double>(period) * akseq::codec::snes::kBpmPerPeriod);
      std::printf("  our audible length: %.2f s (model %.2f s over %d ticks at period %u)\n", audible,
                  modelSeconds, lastTick, static_cast<unsigned>(period));
      // ORACLE: the spcplay render is 3.700 s = 0.500 s render lead-in + 2.200 s of content + ~1.000 s
      // of end-detection silence. The old 158 BPM model measured 1.80 s; the neutral 120 BPM 2.33 s.
      check(std::fabs(audible - 2.200) <= 0.10,
            "effect 02's audible length matches the oracle's 2.200 s within 5%");

      // =========================================================================
      // [B] EFFECT 02: THE FADE-IN (the user's "the fade ins are missing")
      // =========================================================================
      std::printf("=== [B] effect 02 fade-in (oracle: first window 53.2%% of peak) ===\n");
      const double peak = *std::max_element(windows.begin(), windows.end());
      const double firstRatio = peak > 0.0 ? windows.front() / peak : 1.0;
      const double at200 = peak > 0.0 ? windows[3] / peak : 1.0;  // 150-200 ms window
      std::printf("  first 50 ms = %.1f%% of peak; 150-200 ms = %.1f%%\n", 100.0 * firstRatio,
                  100.0 * at200);
      // ORACLE: 1722.2 / 3236.9 = 53.2% in the first 50 ms, rising to 2952.0 / 3236.9 = 91.2% at
      // 150-200 ms. A model with the envelope program dropped starts at ~96% (measured on the pre-fix
      // build), so the ceiling is what separates "has an attack" from "no attack".
      check(firstRatio >= 0.40 && firstRatio <= 0.75,
            "the attack starts well below full level (the $DC program is being applied)");
      check(at200 > firstRatio * 1.15, "the attack climbs over its first 200 ms");
      // THE PER-NOTE RE-ARM: the driver re-loads the 0xDC program at every key-on, so the envelope dips
      // and recovers at each note onset. ORACLE dips: 2412/3237 and 2347/3237 between plateaus, i.e.
      // ~25% below the peak; the two note onsets are 64 ticks (0.61 s) apart.
      int reattacks = 0;
      for (std::size_t i = 8; i + 1 < windows.size(); ++i) {
        const double prior = *std::max_element(
            windows.begin(), windows.begin() + static_cast<std::ptrdiff_t>(i));
        if (windows[i] < 0.85 * prior && windows[i + 1] > windows[i] * 1.05) ++reattacks;
      }
      std::printf("  re-attacks found: %d (oracle: 2 note onsets)\n", reattacks);
      check(reattacks >= 2,
            "the envelope re-arms at the effect's note onsets, as the driver's key-on does");
    }
  }

  // ===========================================================================
  // [C] EFFECT 36: THE $D6 BEND (the user's "pitch bends are still wrong")
  // ===========================================================================
  std::printf("=== [C] effect 36 bend (oracle: 2090.67 -> 3998.21 Hz, +11.20 st) ===\n");
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 36, options);
    check(effect.ok(), "effect 36 decodes");
    if (effect.ok()) {
      // THE HARDWARE'S OWN REGISTER, from the Mesen trace of the cartridge (sfx036_trace.jsonl, voice 6,
      // key-on at the long note): base 14400 -> landing 16376. The driver's arithmetic that produces it
      // is reproduced in the importer, so the model must carry exactly these two registers.
      bool sawBase = false;
      bool sawLanding = false;
      for (const auto& slide : effect.value.driverPitchSlides) {
        if (slide.base == 14400) sawBase = true;
        if (slide.base == 14400 && slide.to == 16376) sawLanding = true;
      }
      std::printf("  %zu slide record(s); key-93 base 14400: %s; landing 16376: %s\n",
                  effect.value.driverPitchSlides.size(), sawBase ? "yes" : "no",
                  sawLanding ? "yes" : "no");
      check(sawBase, "effect 36's tuned register is the hardware's 14400 (the $FF00 tuning table)");
      check(sawLanding,
            "its landing is the hardware's 16376 (the driver's delta/offset arithmetic, not a 14-bit wrap)");

      // THE RENDERED DIRECTION: the same ratio the oracle's f0 measures, 3998.21/2090.67 = 1.9139.
      // The effect's FIRST voice (the one that starts at t=0) is the one the oracle's first plateau
      // belongs to; a later voice starts on a different note and its start/end ratio is the note
      // interval, not this bend.
      const auto voices = renderTrajectory(effect.value, bank, 2.5);
      double firstVoiceStart = 1e9;
      double firstVoiceRatio = 1.0;
      for (const auto& tr : voices) {
        std::uint16_t first = 0;
        std::uint16_t last = 0;
        double startSeconds = 0.0;
        bool started = false;
        for (const VoiceSample& s : tr) {
          if (s.level < 400 || s.pitch == 0) continue;
          if (!started) {
            started = true;
            startSeconds = s.seconds;
          }
          if (first == 0) first = s.pitch;
          last = s.pitch;
        }
        if (first == 0 || last == 0) continue;
        if (startSeconds < firstVoiceStart) {
          firstVoiceStart = startSeconds;
          firstVoiceRatio = static_cast<double>(last) / first;
        }
      }
      // ORACLE RATIO 1.9139. A bend in the wrong direction lands below 1.0 (the pre-fix build fell
      // 2049 -> 1159 Hz, ratio 0.57); the right octave is a ratio within a few percent of 1.914.
      std::printf("  rendered bend: %.3f x (%.2f st) on the voice that starts at %.2f s\n",
                  firstVoiceRatio, 12.0 * std::log2(firstVoiceRatio), firstVoiceStart);
      check(firstVoiceRatio > 1.5, "the bend goes UP, as the cartridge's does");
      check(firstVoiceRatio >= 1.80 && firstVoiceRatio <= 2.03,
            "it lands in the cartridge's octave (oracle ratio 1.914, within 6%)");

      // =========================================================================
      // [D] THE STARTING OCTAVE: the SFX channel's captured cell, not the song default
      // =========================================================================
      // The driver's `$15AD` effect start does NOT clear the per-channel octave cell `$02C0+X`; the
      // reference snapshot's SFX cells are 7/7 ($02DC/$02DE), and 80 of the 126 effect streams play a
      // REAL note before their first `$DA`. The decoder's song-start default is 6, so every one of those
      // opening notes used to sound an octave low - the user's "a lot of the FF4 spcs are playing the
      // wrong pitch or octave". Effect 36's first real note is the hardware's octave-7 key (84); the
      // pre-fix build's model dump had 72.
      int firstKey = -1;
      for (const auto& track : effect.value.tracks) {
        for (const auto& e : track.events) {
          if (e.category != akseq::codec::akao::Category::Note) continue;
          firstKey = e.key;
          break;
        }
        if (firstKey >= 0) break;
      }
      std::printf("  effect 36's first real note key: %d (octave %d)\n", firstKey,
                  firstKey >= 0 ? firstKey / 12 : -1);
      check(firstKey >= 84 && firstKey < 96,
            "the opening notes key from the SFX octave cell (7), not the song-start default (6)");
    }
  }

  // ===========================================================================
  // [E] EFFECT 16: the flat key-on ADSR (a sound-effect voice HOLDS its sustain)
  // ===========================================================================
  // The driver writes a FLAT ADSR at every key-on (ADSR1=$FF, ADSR2=$E0: sustain level 15, sustain RATE 0
  // = hold) and clears it only when the note-envelope program ends, after which the voice decays on its
  // GAIN byte. The music-path fold maps $DD's GAIN rate to a SPU sustain decay FROM THE KEY-ON; a sound
  // effect whose note-envelope program runs for the whole note must hold instead. MEASURED: effect 16's
  // fixture sounds 1.40 s; the pre-fix model cut it to 0.95 s; holding the sustain restores 1.40 s.
  std::printf("=== [E] effect 16 sustain hold (oracle: 1.40 s of content) ===\n");
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 16, options);
    check(effect.ok(), "effect 16 decodes");
    if (effect.ok()) {
      const std::vector<std::int16_t> pcm = renderEffect(effect.value, bank, 3.0);
      const std::vector<double> windows = rmsWindows(pcm, 50.0);
      const double audition = audibleSeconds(windows, 50.0);
      std::printf("  our audible length: %.2f s\n", audition);
      check(std::fabs(audition - 1.40) <= 0.15,
            "effect 16's audible length matches the carrier's flat-ADSR hold (oracle 1.40 s)");
    }
  }

  // ===========================================================================
  // [F] EFFECT 98: THE CHANNEL-VOLUME FADE IS AUDIBLE (Volume x Expression, not one dimension)
  // ===========================================================================
  // On the chip the $F2 channel volume and the 0xDC note-envelope program are INDEPENDENT multipliers.
  // Model them on one dimension and the note re-arm overwrites the fade at every note: MEASURED on effect
  // 98, whose fixture climbs out of silence over its first two seconds, the render jumped to full volume at
  // its first audible note (level 93% of its peak 1.5 s in). With the channel volume on the Volume
  // dimension (and the cue build walking events in tick order, because the volume fade is a run of instant
  // steps at future ticks) the same measurement is 45% - a fade in progress - against the fixture's 33%.
  std::printf("=== [F] effect 98 channel-volume fade (oracle: 33%% of peak at 1.5 s) ===\n");
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 98, options);
    check(effect.ok(), "effect 98 decodes");
    if (effect.ok()) {
      const std::vector<std::int16_t> pcm = renderEffect(effect.value, bank, 7.0);
      const std::vector<double> windows = rmsWindows(pcm, 50.0);
      double peak = 0.0;
      for (const double value : windows) peak = std::max(peak, value);
      const std::size_t at1500 = 1500 / 50;
      const double level = peak > 0.0 && at1500 < windows.size() ? windows[at1500] / peak : 0.0;
      std::printf("  level 1.5 s in: %.2f of peak (peak %.0f)\n", level, peak);
      check(level >= 0.15 && level <= 0.65,
            "effect 98's $F2 channel-volume fade is in progress at 1.5 s (the two envelope dimensions "
            "multiply; the pre-fix render was already at 93%)");
    }
  }

  // ===========================================================================
  // [G] EFFECT 80 (the app's "Sound Effect 50"): ABSOLUTE PITCH, NOT AN OCTAVE DOWN
  // ===========================================================================
  // The fixture's first note measures 1480 Hz (`ff4_sfx_080.spc`, solo channel 7: 1480.09 Hz at 40 ms).
  // The user reported this row as a note "bottoming out" on a build whose effects started at octave 6: the
  // same note then played 740 Hz, an octave low - the pre-fix octave-cell defect, which affected 80 of the
  // 126 streams. The check pins the CURRENT pitch to the fixture's octave (no clamp, no overflow).
  std::printf("=== [G] effect 80 pitch (fixture first note: 1480 Hz) ===\n");
  {
    const auto effect = driver->decodeRomSoundEffect(rom, 80, options);
    check(effect.ok(), "effect 80 decodes");
    if (effect.ok()) {
      // THE MODEL's own key first: the pre-fix octave defect is visible there (key 78 instead of 90), and a
      // model check cannot be fooled by a harmonic-dominated spectrum.
      int firstKey = -1;
      for (const auto& track : effect.value.tracks) {
        for (const auto& event : track.events) {
          if (event.category != akseq::codec::akao::Category::Note) continue;
          firstKey = event.key;
          break;
        }
        if (firstKey >= 0) break;
      }
      const std::vector<std::int16_t> pcm = renderEffect(effect.value, bank, 1.5);
      const double frequency = firstNoteFrequency(pcm);
      // THE TOP NOTE OF THE LOOP (key 92, the fifth note, 0.672 s in). This is the note the register
      // range used to wrap: the bank resampled that row at 56000 Hz, so the old constant 0x3FFF threshold
      // wrapped the register 16517 -> 133 and the fixture's ~1650 Hz note played as a subsonic thud - the
      // user's "a note bottoming out ... pitch limits clamping or overflowing". The DFT window starts a
      // little after the note's onset to stay inside it.
      const std::size_t topStart = static_cast<std::size_t>(kRate * 0.70);
      const std::size_t topWindow = static_cast<std::size_t>(kRate * 0.06);
      const double topFrequency = windowFrequency(pcm, topStart, topWindow);
      std::printf("  first note key %d (fixture: 90 = the SFX octave cell's C), %.1f Hz\n", firstKey,
                  frequency);
      std::printf("  top note (key 92, 0.70 s): %.1f Hz (fixture ~1650)\n", topFrequency);
      check(firstKey == 90,
            "effect 80's first note keys at 90 (octave 7): the pre-fix build keyed 78, one octave down");
      check(frequency >= 1300.0 && frequency <= 1750.0,
            "effect 80's first note sounds at the fixture's pitch (1480 Hz; one octave down would be 740)");
      check(topFrequency >= 1400.0 && topFrequency <= 1900.0,
            "effect 80's top note keeps its pitch instead of wrapping to a near-zero register "
            "(the pre-fix bank wrapped 16517 -> 133, a bottomed-out note)");
    }
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_passed, g_failed);
  if (g_failed != 0) {
    std::printf("ff4_sfx_oracle: FAILED\n");
    return 1;
  }
  std::printf("ff4_sfx_oracle: OK\n");
  return 0;
}
