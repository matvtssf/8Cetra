// THE FF6 LFO AUDIT: every song's vibrato, native vs rendered, both convert modes.
//
// WHY THIS EXISTS. The user tested the ending theme and "a number of other songs" and heard the vibrato
// as far too slow and the delay landing far too late. This file is the audit that complaint deserves: for
// EVERY ROM song with a `$C9`, it computes what the FF6 cartridge would play and what our conversion
// emits, prints the table, and asserts the conversion is the measured law applied to the song's operands.
//
// THE LAWS ARE MEASURED NOW (docs/82 section 3, 2026-10-19, frame-stamped traces):
//
//   FF6 frequency  f = kFf6LfoHalfClockHz / frequencyOperand       (102.63 / raw[1] Hz, tempo-independent)
//   FF6 amplitude  p-p = ff6LfoAmplitudeCentsPp(amplitudeOperand)  (pitch-relative cents, 0.7276 units/step)
//   FF6 delay      delay operand counts MUSIC TICKS at the song's tick rate (rig: 24/48/96 -> 26/51/103
//                  frames = 56.1 ticks/s at tempo operand 70)
//   tick rate      ticks/s = BPM(operand) x 0.8, the VGMTrans-shaped law (rig: 56.15 at operand 70)
//   render Hz      (kFf7LfoHzAtRate1 x 39) / (code x loopOfTheEmittedShape) - one table entry per `rate`
//                  effects clocks (docs/82 section 1.1, measured)
//
// The convert-mode assertions are: the emitted shape/rate code must be the NEAREST code on that shape's
// grid to the measured frequency, the emitted depth must render the measured amplitude through the
// player's own law, and the delay must be the identity in the shared tick domain.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // kBpmPerPeriod
#include "akseq/play/lfo_forms.h"           // the emitted shape's loop length is part of the rate law

namespace {

int g_failures = 0;

constexpr double kFf7StepHz = 6.25 * 39.0;  // the player's LFO clock x shape 6's loop, its rate law base
constexpr double kPlayerBpmPerPeriod = 0.0046511627906976744;  // kBpmPerPeriod

struct Rendered {
  bool has = false;
  int delayTicks = 0;
  int rateCode = 0;
  int shape = 0;
  int depth = 0;
  double tempoPeriod = 0.0;
};

Rendered firstVibrato(const akseq::codec::akao::Sequence& seq) {
  Rendered out;
  for (const auto& track : seq.tracks) {
    for (const auto& e : track.events) {
      if (e.opcode == 0xB4 && !out.has) {
        out.has = true;
        out.delayTicks = e.raw[0];
        out.rateCode = e.raw[1];
        out.shape = e.raw[2];
      } else if (e.opcode == 0xB5 && out.has && out.depth == 0) {
        out.depth = e.raw[0];
      } else if (e.opcode == 0xE8 && out.tempoPeriod == 0.0) {
        out.tempoPeriod = static_cast<double>(e.operand);
      }
    }
  }
  return out;
}

int loopEntriesOfShape(int shape) {
  const akseq::play::LfoForm* form = akseq::play::lfoForm(static_cast<unsigned>(shape));
  const int loop = (form != nullptr && form->count > 3)
                       ? static_cast<int>(form->count - 3 - form->loopStart)
                       : 39;
  return loop > 0 ? loop : 39;
}

double hzOnShape(int shape, int code) {
  return kFf7StepHz / (static_cast<double>(code) * static_cast<double>(loopEntriesOfShape(shape)));
}

// The nearest code on a shape's grid, in cents - the same metric the converter minimises.
int nearestCodeInCents(int shape, double hz) {
  int best = 1;
  double bestCents = 1e9;
  for (int code = 1; code <= 255; ++code) {
    const double cents = std::fabs(1200.0 * std::log2(hzOnShape(shape, code) / hz));
    if (cents < bestCents) {
      bestCents = cents;
      best = code;
    }
  }
  return best;
}

}  // namespace

int main() {
  std::printf("ff6_lfo_audit: every song's vibrato, native vs rendered\n");
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* env = std::getenv("AKSEQ_FF6_ROM");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#ifdef AKSEQ_FF6_DIR
  const std::string path = env != nullptr ? env : AKSEQ_FF6_DIR "/Final Fantasy VI (Japan).sfc";
#else
  const std::string path = env != nullptr ? env : "FF6SNES/Final Fantasy VI (Japan).sfc";
#endif
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::printf("SKIP: no ROM at %s\n", path.c_str());
    return 3;
  }
  const std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});

  using akseq::codec::snes::decodeFf6RomSong;
  using akseq::codec::snes::kFf6LfoShapeTriangle;
  using akseq::codec::snes::ff6LfoAmplitudeCentsPp;
  using akseq::codec::snes::ff7LfoRenderedCentsPp;

  std::printf("  %-34s %7s %7s %7s %7s %7s %7s %7s\n", "song", "tempo", "natHz", "shp", "conHz",
              "err%", "natPPc", "dly%");
  int audited = 0;
  double worstRateError = 0.0;
  double worstDelayError = 0.0;
  std::string worstRateSong, worstDelaySong;
  for (int index = 0; ; ++index) {
    akseq::codec::snes::Ff6RomSong entry{};
    if (!akseq::codec::snes::ff6RomSongAt(rom, index, &entry)) break;
    const auto raw = decodeFf6RomSong(rom, entry);
    if (!raw.ok()) continue;
    double tempoOperand = 0.0;
    bool hasVibrato = false;
    int delay = 0, frequencyOperand = 0, amplitudeOperand = 0;
    for (const auto& track : raw.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xF0 && tempoOperand == 0.0) tempoOperand = e.raw[0];
      }
      if (!track.vibrato.empty() && !hasVibrato) {
        hasVibrato = true;
        delay = track.vibrato.front().delay;
        frequencyOperand = track.vibrato.front().frequencyOperand;
        amplitudeOperand = track.vibrato.front().amplitudeOperand;
      }
    }
    if (tempoOperand <= 0.0 || !hasVibrato) continue;
    ++audited;

    // THE CARTRIDGE'S OWN VALUES, from the measured laws.
    const double nativeHz = akseq::codec::snes::kFf6LfoHalfClockHz /
                            static_cast<double>(std::max(1, frequencyOperand));
    const double nativeTickRate = akseq::codec::snes::ff6BpmForTempoOperand(
                                      static_cast<int>(tempoOperand)) * 0.8;
    const double nativeDelayS = nativeTickRate > 0 ? delay / nativeTickRate : 0.0;
    const double nativeCentsPp = ff6LfoAmplitudeCentsPp(amplitudeOperand);

    // CONVERT mode: the faithful path.
    akseq::codec::snes::Ff6ConvertOptions convert;
    convert.replaceSoundbank = true;
    const auto converted =
        akseq::codec::snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(index), convert);
    Rendered con;
    if (converted.ok()) con = firstVibrato(converted.value);
    const double conBpm = con.tempoPeriod * kPlayerBpmPerPeriod;
    const double conTickRate = conBpm * 0.8;
    const double conHz = con.has ? hzOnShape(con.shape, con.rateCode) : 0.0;
    const double conDelayS =
        con.has && conTickRate > 0 ? static_cast<double>(con.delayTicks) / conTickRate : 0.0;

    // ARRANGE mode: FF7's samples, but (since the 2026-10-18 measurement) the SONG's own expression.
    akseq::codec::snes::Ff6ConvertOptions arrange;
    arrange.arrange = true;
    const auto arranged =
        akseq::codec::snes::decodeFf6RomSongToFf7(rom, static_cast<std::size_t>(index), arrange);
    Rendered arr;
    if (arranged.ok()) arr = firstVibrato(arranged.value);
    const double arrHz = arr.has ? hzOnShape(arr.shape, arr.rateCode) : 0.0;

    const bool ending = std::strstr(entry.title, "Ending") != nullptr;
    const double rateErrPercent = nativeHz > 0 ? 100.0 * (conHz - nativeHz) / nativeHz : 0.0;
    if (ending || audited <= 12) {
      std::printf("  %-34s %7.0f %7.2f %7d %7.2f %6.1f%% %7.2f %7.1f%%\n", entry.title, tempoOperand,
                  nativeHz, con.shape, conHz, rateErrPercent, nativeCentsPp,
                  nativeDelayS > 0 ? 100.0 * (conDelayS - nativeDelayS) / nativeDelayS : 0.0);
      std::printf("      %s: FF6 freq operand %d (amp %d) = %.2f Hz / %.1f c p-p; emit 0xB4 d%d r%d s%d "
                  "depth %d (%d is %.1f c p-p); arrange %.2f Hz\n",
                  entry.title, frequencyOperand, amplitudeOperand, nativeHz, nativeCentsPp,
                  con.delayTicks, con.rateCode, con.shape, con.depth, con.depth,
                  ff7LfoRenderedCentsPp(con.depth), arrHz);
    }

    // THE ASSERTIONS (convert mode only: arrange's differences are its design).
    if (con.has && nativeHz > 0) {
      // 1. THE SHAPE IS THE MEASURED POLICY'S, ON BOTH AXES: the waveform that best fits the rate grid,
      //    and the ONSET - the cartridge ramps the vibrato in over its first four cycles when the `$C9`
      //    delay operand is non-zero (measured on both notes of the delay fixtures; 337 of the corpus's
      //    340 sites). The audit re-derives the choice from the public conversion, so a policy change is
      //    caught here rather than passing because the audit copied the emitter.
      const auto expected = akseq::codec::snes::ff6ConvertLfoRate(frequencyOperand, delay != 0);
      if (con.shape != expected.shape) {
        std::printf("  FAIL %s: emitted shape %d, the measured policy chose %d (delay %d)\n", entry.title,
                    con.shape, expected.shape, delay);
        ++g_failures;
      }
      // AND THE RAMP ITSELF: a non-zero delay must select a ramped FF7 form (08/0A/00) and a zero delay a
      // plain one, or the fist four cycles are wrong in exactly the way the listening test reported.
      const bool shapeRamped = con.shape == akseq::codec::snes::kFf6LfoShapeTriangleRamp ||
                               con.shape == akseq::codec::snes::kFf6LfoShapeSineRamp ||
                               con.shape == akseq::codec::snes::kFf6LfoShapeSquareRamp;
      if (shapeRamped != (delay != 0)) {
        std::printf("  FAIL %s: shape %d %s the onset ramp but delay is %d\n", entry.title, con.shape,
                    shapeRamped ? "has" : "lacks", delay);
        ++g_failures;
      }
      // 2. THE RATE CODE IS THE NEAREST ON THE EMITTED SHAPE'S GRID, and the error is the grid's.
      const int nearest = nearestCodeInCents(con.shape, nativeHz);
      if (con.rateCode != nearest) {
        std::printf("  FAIL %s: emitted code %d is not the nearest on shape %d's grid (%d)\n",
                    entry.title, con.rateCode, con.shape, nearest);
        ++g_failures;
      }
      const double rateCents = 1200.0 * std::log2(conHz / nativeHz);
      const double absRateCents = std::fabs(rateCents);
      const double err = absRateCents / 1200.0;
      if (err > worstRateError) {
        worstRateError = err;
        worstRateSong = entry.title;
      }
      // The chosen smooth forms are limited to kFf6LfoSmoothRateLimitCents; the square fallback exists
      // for rates no smooth form reaches and its own grid is fine, so the audit's bound is 350 cents.
      if (absRateCents > 350.0) {
        std::printf("  FAIL %s: convert vibrato %.2f Hz vs native %.2f Hz (%.0f cents, past the "
                    "measured grid bound)\n", entry.title, conHz, nativeHz, rateCents);
        ++g_failures;
      }
      // 3. THE DEPTH RENDERS THE MEASURED AMPLITUDE, through the player's own law.
      const int expectedDepth = akseq::codec::snes::ff6LfoDepthForAmplitude(amplitudeOperand);
      if (con.depth != expectedDepth) {
        std::printf("  FAIL %s: emitted depth %d, the measured amplitude mapping chose %d\n", entry.title,
                    con.depth, expectedDepth);
        ++g_failures;
      }
      const double depthError = std::fabs(ff7LfoRenderedCentsPp(con.depth) - nativeCentsPp);
      if (depthError > 2.0) {
        std::printf("  FAIL %s: emitted depth %d renders %.1f c vs the cartridge's %.1f c p-p\n",
                    entry.title, con.depth, ff7LfoRenderedCentsPp(con.depth), nativeCentsPp);
        ++g_failures;
      }
      // 4. THE DELAY IS THE IDENTITY IN THE SHARED TICK DOMAIN (measured: delay counts music ticks).
      if (nativeDelayS > 0.05) {
        const double derr = std::fabs(conDelayS - nativeDelayS) / nativeDelayS;
        if (derr > worstDelayError) {
          worstDelayError = derr;
          worstDelaySong = entry.title;
        }
        if (derr > 0.25) {
          std::printf("  FAIL %s: convert delay %.2f s vs native %.2f s (%.0f%%)\n", entry.title,
                      conDelayS, nativeDelayS, 100.0 * derr);
          ++g_failures;
        }
      }
      (void)kFf6LfoShapeTriangle;
    }
  }
  std::printf("  audited %d songs with vibrato; worst convert rate error %.0f%% (%s, the target's "
              "grid), worst delay error %.0f%% (%s)\n", audited, 100.0 * worstRateError,
              worstRateSong.c_str(), 100.0 * worstDelayError, worstDelaySong.c_str());
  if (g_failures == 0) {
    std::printf("  every convert-mode event matches the measured frequency, amplitude and delay laws\n");
  }
  std::printf("%s\n", g_failures == 0 ? "pass" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
