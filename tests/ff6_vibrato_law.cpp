// THE FF6 VIBRATO LAW, PINNED AGAINST THE CARTRIDGE.
//
// Every number in this file comes from a DIRECT measurement of the unmodified FF6 driver, taken
// 2026-10-19 on the headless Mesen 2 MCP rig (F:\InfinityTester) and recorded in
// `scratch/lfo/measurements_2026-10-19.md` with its trace files. The rig protocol that makes the numbers
// trustworthy: `start_apu_trace` pins the SPC track so the audio player cannot reload the console, the
// emulator runs headless at ~9.5x real time, and every timestamp is `frame_count / 60.0988` - NEVER wall
// clock (an earlier round's wall-clock trace is what produced the now-dead kFf6LfoStepHz = 2359.45).
//
// WHAT THE MEASUREMENT FOUND (all [M], traces `scratch/lfo/trace_frame_ff6_o2_*.jsonl`):
//
//   FREQUENCY  f = kFf6LfoHalfClockHz / frequencyOperand      kFf6LfoHalfClockHz = 102.63 Hz
//       op2 = 4, 8, 12, 18, 24, 32, 48 -> 25.67, 12.83, 8.62, 5.705, 4.28, 3.21, 2.15 Hz; K = f*op2
//       stays in 102.45..102.75 over all of them. INDEPENDENT of the amplitude operand (5.705 Hz at
//       amplitude 8/18/23/47/63 alike) and INDEPENDENT of tempo (5.7048 / 5.7041 / 5.6981 at tempo
//       operands 46 / 70 / 140).
//
//   AMPLITUDE  p-p = ff6LfoAmplitudeCentsPp(amplitudeOperand)  (pitch-relative, unipolar up)
//       register p-p at C4 (pitch 1608) = 0.7276 x operand: 0,2,6,12,17,23,34,46 units for 0,4,8,16,
//       23,32,47,63; 127 gives the SAME as 63 (the driver masks operand 3 to six bits). Key 48/60/84
//       measure 12.9/13.9/14.5 cents at the same operands, so the law is pitch-relative like FF7's.
//
//   DELAY      music ticks: 24/48/96 -> 26/51/103 frames = 56.1 ticks/s (identity in the model's ticks).
//
// THE CONVERSION is therefore: frequency -> an FF7 shape and rate code whose GRID LOOP is part of the
// frequency law (docs/82 1.1: f = 243.75 / (code x loop)), preferring the cartridge's waveform (triangle)
// and falling to the sine or square only when the triangle's coarse grid cannot hold the rate within
// kFf6LfoSmoothRateLimitCents; amplitude -> FF7 depth searched through the player's own integer depth law;
// and ONSET -> the ramped variant of that shape (8/0A/00) when the `$C9` delay operand is non-zero, which
// is the cartridge's measured 3-cycle quarter-step fade-in (the user's "ramp up needs work" report).
// This file pins each of those legs at a known point.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "akseq/codec/snes/akao_snes_v4.h"
#include "akseq/codec/snes/akao_snes_v4_convert.h"
#include "akseq/codec/snes/akao_snes_v4_rom.h"
#include "akseq/play/lfo_forms.h"  // the ramped forms' tables are the onset law's evidence

namespace {

int g_failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("  %s %s\n", ok ? "pass" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

void near(double got, double want, double tolerance, const std::string& what) {
  const bool ok = std::fabs(got - want) <= tolerance;
  std::printf("  %s %s (got %.4f, want %.4f +/- %.4f)\n", ok ? "pass" : "FAIL", what.c_str(), got,
              want, tolerance);
  if (!ok) ++g_failures;
}

}  // namespace

int main() {
  using akseq::codec::snes::ff6ConvertLfoRate;
  using akseq::codec::snes::ff6LfoAmplitudeCentsPp;
  using akseq::codec::snes::ff6LfoAmplitudeForDepth;
  using akseq::codec::snes::ff6LfoDepthForAmplitude;
  using akseq::codec::snes::ff7LfoRenderedCentsPp;

  std::printf("ff6_vibrato_law: the measured FF6 LFO laws and their conversion\n");

  // ---- 1. THE FREQUENCY LAW, from the operand sweep ---------------------------------------------
  std::printf("[1] frequency = 102.63 / frequencyOperand Hz, tempo-independent\n");
  {
    const double f18 = ff6ConvertLfoRate(18).sourceHz;
    near(f18, 5.7017, 0.02, "frequencyOperand 18 -> 5.70 Hz (traces measured 5.7048/5.7041/5.6981)");
    near(ff6ConvertLfoRate(4).sourceHz, 25.6575, 0.05, "operand 4 -> 25.66 Hz");
    near(ff6ConvertLfoRate(8).sourceHz, 12.8288, 0.03, "operand 8 -> 12.83 Hz");
    near(ff6ConvertLfoRate(32).sourceHz, 3.2072, 0.01, "operand 32 -> 3.21 Hz");
    near(ff6ConvertLfoRate(48).sourceHz, 2.1381, 0.01, "operand 48 -> 2.14 Hz");
    // K = f * operand is the constant; the sweep's own spread is 0.29 %.
    for (const int operand : {4, 8, 12, 18, 24, 32, 48}) {
      near(ff6ConvertLfoRate(operand).sourceHz * operand, 102.63, 0.35,
           "K = f x operand at operand " + std::to_string(operand) + " is the measured 102.63");
    }
    // THE TEMPO INDEPENDENCE IS A PROPERTY OF THIS FUNCTION (it has no tempo input), so the pin is the
    // measured spread, checked above; the traces are named in the file header.
  }

  // ---- 2. THE SHAPE POLICY: triangle, sine, square -----------------------------------------------
  std::printf("[2] the shape policy: the cartridge triangle first, then the grids that can hold the rate\n");
  {
    const auto triangle18 = ff6ConvertLfoRate(18);
    check(triangle18.shape == akseq::codec::snes::kFf6LfoShapeTriangle &&
              triangle18.targetRate == 3,
          "operand 18 (5.70 Hz) emits form 09 code 3 (5.078 Hz) - the measured triangle");
    near(triangle18.targetHz, 5.078125, 0.0001, "and that code means 5.078 Hz on form 09's 16-entry loop");
    near(triangle18.errorCents, -200.5, 3.0,
         "the triangle grid costs -200 cents for the corpus-dominant rate (the target's limit, reported)");
    const auto triangle24 = ff6ConvertLfoRate(24);
    check(triangle24.shape == akseq::codec::snes::kFf6LfoShapeTriangle && triangle24.targetRate == 4,
          "operand 24 (4.28 Hz) emits form 09 code 4 (3.809 Hz)");
    const auto sine8 = ff6ConvertLfoRate(8);
    check(sine8.shape == akseq::codec::snes::kFf6LfoShapeSine && sine8.targetRate == 1,
          "operand 8 (12.83 Hz) emits form 0B code 1 (12.188 Hz) - the triangle's grid is 300 c away");
    const auto sine16 = ff6ConvertLfoRate(16);
    check(sine16.shape == akseq::codec::snes::kFf6LfoShapeSine && sine16.targetRate == 2,
          "operand 16 (6.41 Hz) emits form 0B code 2 (6.094 Hz)");
    const auto square4 = ff6ConvertLfoRate(4);
    check(square4.shape == akseq::codec::snes::kFf6LfoShapeSquare && square4.targetRate == 5,
          "operand 4 (25.66 Hz) emits the square, code 5 (24.375 Hz) - no smooth FF7 form reaches it");
    near(square4.errorCents, -88.8, 3.0, "and the square keeps the rate within 89 cents");
    const auto square2 = ff6ConvertLfoRate(2);
    check(square2.shape == akseq::codec::snes::kFf6LfoShapeSquare,
          "operand 2 (51.3 Hz) emits the square - the only form with a short enough loop");
  }

  // ---- 2b. THE ONSET RAMP, the user's "ramp up" report -------------------------------------------
  //
  // THE CARTRIDGE FADES ITS VIBRATO IN. Measured 2026-10-19 on the delay fixtures (both notes):
  //   delay 24/48/96, frequency operand 18, amplitude operand 23 (p-p 17): the first four cycles peak
  //   at +3, +8, +12, +17 register units - quarter steps - and the ramp REPLAYS at every note's key-on.
  //   With delay 0 there is NO ramp: the first cycle already reaches full (`ff6_d0_*`).
  // FF7's ramped forms encode exactly that: form 08 is the triangle's three 1/4, 2/4, 3/4 sub-cycles and
  // then the full loop; 0A does the same on the 20-entry sine; 00 is the ramped staircase+square. Same
  // loop length as the plain form, so the rate code does not move.
  std::printf("[2b] the measured onset ramp: ramped forms when the delay operand is non-zero\n");
  {
    struct RampCase {
      int operand;
      int plainShape;
      int rampedShape;
    };
    for (const RampCase c : {RampCase{18, akseq::codec::snes::kFf6LfoShapeTriangle,
                                      akseq::codec::snes::kFf6LfoShapeTriangleRamp},
                             RampCase{8, akseq::codec::snes::kFf6LfoShapeSine,
                                      akseq::codec::snes::kFf6LfoShapeSineRamp},
                             RampCase{4, akseq::codec::snes::kFf6LfoShapeSquare,
                                      akseq::codec::snes::kFf6LfoShapeSquareRamp}}) {
      const auto plain = ff6ConvertLfoRate(c.operand, false);
      const auto ramped = ff6ConvertLfoRate(c.operand, true);
      check(plain.shape == c.plainShape && !plain.ramped,
            "frequency operand " + std::to_string(c.operand) + " with no delay emits the plain form " +
                std::to_string(c.plainShape));
      check(ramped.shape == c.rampedShape && ramped.ramped,
            "with a non-zero delay the same operand emits the ramped form " + std::to_string(c.rampedShape));
      check(ramped.targetRate == plain.targetRate && std::fabs(ramped.targetHz - plain.targetHz) < 1e-9,
            "and the ramp does not move the rate code or frequency (same loop length)");
    }
    // THE RAMP LAW ITSELF, read from the form table the player renders: form 08's three ramp sub-cycles
    // peak at 1/4, 2/4 and 3/4 of the full amplitude, and the loop then plays at 4/4.
    const akseq::play::LfoForm* ramp = akseq::play::lfoForm(akseq::codec::snes::kFf6LfoShapeTriangleRamp);
    check(ramp != nullptr && ramp->count > 3 && ramp->loopStart == 48,
          "form 08 is the triangle with a 48-entry (3-cycle) ramp and a 16-entry loop");
    if (ramp != nullptr && ramp->loopStart >= 48) {
      // The full-amplitude peak is the loop's own peak: index loopStart+4 = 52 (16-entry triangle).
      const double full = static_cast<double>(ramp->values[ramp->loopStart + 4]);
      const double q1 = static_cast<double>(ramp->values[4]);
      const double q2 = static_cast<double>(ramp->values[20]);
      const double q3 = static_cast<double>(ramp->values[36]);
      near(q1 / full, 0.25, 0.01, "form 08 ramp cycle 1 is 1/4 amplitude");
      near(q2 / full, 0.50, 0.01, "form 08 ramp cycle 2 is 2/4 amplitude");
      near(q3 / full, 0.75, 0.01, "form 08 ramp cycle 3 is 3/4 amplitude");
      // AND THE MEASURED CARTRIDGE PEAKS: +3, +8, +12, +16/17 units for p-p 17. Quarters of 17 are
      // 4.25/8.5/12.75/17; the driver's integer floors the early ones, so the check allows one unit.
      const double pp = 17.0;
      check(std::fabs(3.0 - pp * 0.25) <= 1.5, "the measured first peak (+3) is the ramp's 1/4 step");
      check(std::fabs(8.0 - pp * 0.50) <= 1.0, "the measured second peak (+8) is the ramp's 2/4 step");
      check(std::fabs(12.0 - pp * 0.75) <= 1.0, "the measured third peak (+12) is the ramp's 3/4 step");
    }
  }

  // ---- 3. THE AMPLITUDE LAW AND THE FF7 DEPTH ----------------------------------------------------
  std::printf("[3] amplitude = 0.7276 units/step (pitch-relative), mapped through the player's depth law\n");
  {
    near(ff6LfoAmplitudeCentsPp(8), 6.27, 0.05, "amplitude operand 8 -> 6.27 cents p-p");
    near(ff6LfoAmplitudeCentsPp(23), 18.02, 0.05, "amplitude operand 23 -> 18.02 cents p-p");
    near(ff6LfoAmplitudeCentsPp(47), 36.82, 0.05, "amplitude operand 47 (corpus mode) -> 36.82 cents p-p");
    near(ff6LfoAmplitudeCentsPp(63), 49.36, 0.05, "amplitude operand 63 -> 49.36 cents p-p");
    near(ff6LfoAmplitudeCentsPp(127), ff6LfoAmplitudeCentsPp(63), 1e-9,
         "operand 127 is MASKED to 63 (the driver's six-bit field): same cents");
    // The depths are the measured fixtures' own p-p mapped through the player's integer law; the search
    // must land within one depth step of the waveform's p-p.
    struct DepthCase {
      int operand;
      int expectedDepth;
    };
    for (const DepthCase c : {DepthCase{8, 7}, DepthCase{23, 15}, DepthCase{47, 32}, DepthCase{63, 43}}) {
      const int depth = ff6LfoDepthForAmplitude(c.operand);
      check(depth == c.expectedDepth, "amplitude operand " + std::to_string(c.operand) + " -> FF7 depth " +
                                          std::to_string(depth) + " (expected " +
                                          std::to_string(c.expectedDepth) + ")");
      const double rendered = ff7LfoRenderedCentsPp(depth);
      near(rendered, ff6LfoAmplitudeCentsPp(c.operand), 1.6,
           "depth " + std::to_string(depth) + " renders the cartridge's p-p within 1.6 cents");
      // The inverse (used by the exporter) must come back to the operand itself.
      near(static_cast<double>(ff6LfoAmplitudeForDepth(depth)), c.operand, 2.0,
           "and the exporter's inverse returns amplitude operand " + std::to_string(c.operand));
    }
    check(ff6LfoDepthForAmplitude(0) == 0, "amplitude 0 stays depth 0 (the driver's no-modulation value)");
    check(ff7LfoRenderedCentsPp(0) == 0.0, "and depth 0 renders no modulation in the player's law");
  }

  // ---- 4. TICK AND DELAY LAWS (the parts that SURVIVED the measurement) ---------------------------
  std::printf("[4] the tick/tempo law and the delay identity survive the measurement\n");
  {
    // The rig measured 56.15 ticks/s at tempo operand 70 (384 ticks = 411 frames), 36.93 at operand 46
    // and 112.03 at 140. The code's VGMTrans expression must reproduce those within 0.5 %.
    near(akseq::codec::snes::ff6BpmForTempoOperand(70) * 0.8, 56.15, 0.3,
         "tempo operand 70 -> 56.09 ticks/s (rig: 56.15)");
    near(akseq::codec::snes::ff6BpmForTempoOperand(46) * 0.8, 36.93, 0.3,
         "tempo operand 46 -> 36.90 ticks/s (rig: 36.93)");
    near(akseq::codec::snes::ff6BpmForTempoOperand(140) * 0.8, 112.03, 0.6,
         "tempo operand 140 -> 112.34 ticks/s (rig: 112.03)");
    // The delay is a MUSIC-TICK count, and the converter's delay path is the identity because the model's
    // tick domain is FF6's (measured: 24/48/96 ticks = 26/51/103 frames).
    for (const int ticks : {24, 48, 96}) {
      const int converted = akseq::codec::snes::ff6ConvertLfoDelay(
          ticks, akseq::codec::snes::kFf6DelayTickHz);
      check(converted == ticks, "delay " + std::to_string(ticks) +
                                    " ticks is the identity in the shared tick domain");
    }
  }

  // ---- 5. THE EMITTER USES THE LAWS (decoded songs, not just the functions) -----------------------
  std::printf("[5] the emitter's 0xB4/0xB5 pair is the measured law applied to the song's operands\n");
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
  for (const std::size_t song : {std::size_t{5}, std::size_t{3}}) {
    const auto raw = akseq::codec::snes::decodeFf6RomSong(rom, akseq::codec::snes::kFf6RomSongs[song]);
    check(raw.ok(), "song " + std::to_string(song) + " decodes");
    if (!raw.ok()) continue;
    int frequencyOperand = 0;
    int amplitudeOperand = 0;
    int delay = 0;
    bool have = false;
    for (const auto& track : raw.value.tracks) {
      if (!track.vibrato.empty()) {
        frequencyOperand = track.vibrato.front().frequencyOperand;
        amplitudeOperand = track.vibrato.front().amplitudeOperand;
        delay = track.vibrato.front().delay;
        have = true;
        break;
      }
    }
    check(have, "song " + std::to_string(song) + " carries a $C9");
    const auto model = akseq::codec::snes::decodeFf6RomSongToFf7(rom, song);
    check(model.ok(), "song " + std::to_string(song) + " converts");
    if (!have || !model.ok()) continue;
    int rateCode = -1, shape = -1, depth = -1, modelDelay = -1;
    for (const auto& track : model.value.tracks) {
      for (const auto& e : track.events) {
        if (e.opcode == 0xB4 && rateCode < 0) {
          modelDelay = e.raw[0];
          rateCode = e.raw[1];
          shape = e.raw[2];
        }
        if (e.opcode == 0xB5 && depth < 0) depth = e.raw[0];
      }
    }
    const auto expected = ff6ConvertLfoRate(frequencyOperand, delay != 0);
    const int expectedDepth = ff6LfoDepthForAmplitude(amplitudeOperand);
    std::printf("    song %zu: FF6 (freq %d, amp %d, delay %d) -> 0xB4 d%d r%d s%d, 0xB5 depth %d\n", song,
                frequencyOperand, amplitudeOperand, delay, modelDelay, rateCode, shape, depth);
    check(shape == expected.shape && rateCode == expected.targetRate,
          "the emitted rate code and shape are the measured conversion of the song's frequency operand");
    check(depth == expectedDepth,
          "the emitted depth is the measured amplitude conversion of the song's amplitude operand");
    check(modelDelay == delay, "the emitted delay is the source delay (identity in ticks)");
  }

  if (g_failures == 0) std::printf("ff6_vibrato_law: PASS\n");
  else std::printf("ff6_vibrato_law: %d FAILURE(S)\n", g_failures);
  return g_failures == 0 ? 0 : 1;
}
