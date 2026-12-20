// THE FF6 LFO LAWS, PINNED AT THE MEASURED POINTS. This gate exists so the cartridge measurement cannot
// silently rot back into a model, and so the record of WHAT was measured and HOW lives beside the code.
//
// PROVENANCE. Every number below is from the direct measurement taken 2026-10-19 on the unmodified FF6
// driver in the headless Mesen 2 MCP build at `F:\InfinityTester\SNES Version\mesen-mcp`, and is recorded
// with its trace files in `scratch/lfo/measurements_2026-10-19.md` and docs/82-lfo-oracle.md section 3.1.
// The rig that produced it:
//
//   build-ui\tools\snes_lfo_sweeps.exe --base "FF6SNES/316 The Prelude.spc" --out scratch/lfo/ff6-sweeps
//   # 113 fixtures: the original grid (names r<A>_x<B> write $C9 raw[1]=B, raw[2]=A - swapped, see below),
//   # plus ff6_o2_<raw1>_o3_<raw2>[_t<tempo>][_k<key>] grown for the operand sweeps.
//   # for each fixture: launch Mesen headless with --testRunner --timeout, connect, call `start_apu_trace`
//   # (pins the audio track so the headless silence auto-advance cannot reload the console), then poll the
//   # S-DSP register file (memory_type 23) and `frame_count`; emulated time = frame_count / 60.0988.
//   # traces: scratch/lfo/trace_frame_ff6_*.jsonl; fit: scratch/lfo/fit_laws.py / final_analysis.json.
//
// THE FOUR LAWS (all [M]):
//   frequency  f = 102.63 / $C9 raw[1] Hz, independent of raw[2] AND of tempo
//   amplitude  p-p = 0.7276 x (raw[2] & $3F) register units at C4, pitch-relative (+0.783 c/step there)
//   delay      raw[0] is a MUSIC-TICK count (24/48/96 -> 26/51/103 frames; 56.1 ticks/s at tempo 70)
//   tick/tempo ticks/s = BPM(operand) x 0.8 (measured 56.15 / 36.93 / 112.03 at operands 70 / 46 / 140)
//
// WHAT THE MEASUREMENT REFUTED, so a regression to any of it fails here:
//   * `kFf6LfoStepHz = 2359.45` and any `increment -> Hz` law (the increment cell is real but is the
//     AMPLITUDE scale; frequency does not move when raw[2] moves);
//   * the docs/50 operand-role reading: raw[1] is the FREQUENCY knob and raw[2] the AMPLITUDE knob - the
//     ORIGINAL fixture names ("r23 x18") are the opposite, which is why the r-series measured constant
//     frequency and changing amplitude;
//   * the 6.14 Hz / 0.163 s wall-clock figure and the "rig proves real time via a 48-tick phrase" claim;
//   * `65536/(2*increment)` as an observable staircase (96 steps/half predicted, ~5 measured - the pitch
//     register is rewritten once per music tick).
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

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

void Near(double got, double want, double tolerance, const std::string& what) {
  const bool ok = std::fabs(got - want) <= tolerance;
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s (got %.4f, want %.4f +/- %.4f)\n", what.c_str(), got, want, tolerance);
  }
}

}  // namespace

int main() {
  using akseq::codec::snes::ff6ConvertLfoRate;
  using akseq::codec::snes::ff6LfoAmplitudeCentsPp;
  using akseq::codec::snes::ff6LfoDepthForAmplitude;
  using akseq::codec::snes::ff7LfoRenderedCentsPp;

  std::printf("ff6_lfo_measured_law: the cartridge-measured FF6 LFO laws at their fixture points\n");

  // ---- 1. THE FREQUENCY LAW, at the sweep's own operands ----------------------------------------
  std::printf("[1] f = 102.63 / raw[1] Hz, from ff6_o2_*_o3_18 traces\n");
  {
    Check(std::fabs(akseq::codec::snes::kFf6LfoHalfClockHz - 102.63) < 0.01,
          "the conversion constant is the fitted K = 102.63 Hz");
    struct Point {
      int operand;
      double measuredHz;
    };
    // Each measuredHz is the two-note mean from the named trace; the rig's own K spread is 0.29 %.
    const Point points[] = {{4, 25.6575}, {8, 12.833}, {12, 8.619}, {18, 5.7048},
                            {24, 4.277},  {32, 3.210}, {48, 2.150}};
    for (const Point& p : points) {
      Near(ff6ConvertLfoRate(p.operand).sourceHz, p.measuredHz, p.measuredHz * 0.01,
           "raw[1]=" + std::to_string(p.operand) + " measures " + std::to_string(p.measuredHz) +
               " Hz on the rig");
    }
  }

  // ---- 2. TEMPO INDEPENDENCE, at the three tempo operands ----------------------------------------
  std::printf("[2] the same setting at tempo operands 46 / 70 / 140 (ff6_o2_18_o3_18_t*)\n");
  {
    const double lawHz = ff6ConvertLfoRate(18).sourceHz;
    // Measured: 5.7048 / 5.7041 / 5.6981. The law has no tempo input at all; the check pins that the
    // measured drift is under the rig's own 0.12 % spread and the constant matches all three.
    Near(lawHz, 5.7048, 0.02, "tempo operand 46 measured 5.7048 Hz");
    Near(lawHz, 5.7041, 0.02, "tempo operand 70 measured 5.7041 Hz");
    Near(lawHz, 5.6981, 0.02, "tempo operand 140 measured 5.6981 Hz");
  }

  // ---- 3. THE AMPLITUDE LAW, at the o3 sweep's operands ------------------------------------------
  std::printf("[3] p-p = 0.7276 x (raw[2] & $3F) units at C4; pitch-relative cents\n");
  {
    // Measured register p-p at pitch 1608 for each operand (ff6_o2_18_o3_* traces).
    struct Point {
      int operand;
      int measuredUnits;
    };
    const Point points[] = {{0, 0},  {1, 0},  {2, 1},  {4, 2},   {8, 6},
                            {16, 12}, {23, 17}, {32, 23}, {47, 34}, {63, 46}, {127, 46}};
    for (const Point& p : points) {
      const double measuredCents = p.measuredUnits > 0
                                       ? 1200.0 * std::log2((1608.0 + p.measuredUnits / 2.0) /
                                                            (1608.0 - p.measuredUnits / 2.0))
                                       : 0.0;
      Near(ff6LfoAmplitudeCentsPp(p.operand), measuredCents, 1.5,
           "raw[2]=" + std::to_string(p.operand) + " measures " +
               std::to_string(p.measuredUnits) + " register units p-p at C4");
    }
    Check(ff6LfoAmplitudeCentsPp(127) == ff6LfoAmplitudeCentsPp(63),
          "raw[2] = 127 is masked to 63: the driver's six-bit amplitude field (measured equal p-p)");
  }

  // ---- 4. PITCH RELATIVITY, at keys 48 / 60 / 84 ------------------------------------------------
  std::printf("[4] the amplitude is pitch-relative: cents stay, register units scale with pitch\n");
  {
    // Measured at raw[1]=18, raw[2]=18: keys 48/60/84 -> bases 804/1608/6432 and 6/13/54 units.
    const double cents18 = ff6LfoAmplitudeCentsPp(18);
    struct Point {
      int base;
      int units;
    };
    const Point points[] = {{804, 6}, {1608, 13}, {6432, 54}};
    for (const Point& p : points) {
      const double cents = 1200.0 * std::log2((p.base + p.units / 2.0) / (p.base - p.units / 2.0));
      Near(cents, cents18, 1.6,
           "a note whose pitch register is " + std::to_string(p.base) + " measures " +
               std::to_string(cents) + " cents at amplitude operand 18");
    }
    // The deep cross-check: raw[2]=63 at key 60 vs key 84 measured 48.83 / 49.35 cents.
    const double cents63 = ff6LfoAmplitudeCentsPp(63);
    Near(cents63, 48.83, 0.6, "key 60 amplitude 63 measured 48.83 cents");
    Near(cents63, 49.35, 0.6, "key 84 amplitude 63 measured 49.35 cents");
  }

  // ---- 5. DELAY IS MUSIC TICKS ----------------------------------------------------------------
  std::printf("[5] delay raw[0] counts music ticks (24/48/96 -> 26/51/103 frames; 56.1 ticks/s)\n");
  {
    struct Point {
      int delay;
      int frames;
    };
    // The measured first-deviation frames from the ff6_d*_r23_x18 traces (key-on frame 73).
    const Point points[] = {{24, 26}, {48, 51}, {96, 103}};
    for (const Point& p : points) {
      Near(60.0988 * p.delay / p.frames, 56.1, 1.2,
           "delay " + std::to_string(p.delay) + " -> " + std::to_string(p.frames) +
               " frames is the music-tick rate");
    }
    for (const int ticks : {24, 48, 96}) {
      Check(akseq::codec::snes::ff6ConvertLfoDelay(ticks, akseq::codec::snes::kFf6DelayTickHz) == ticks,
            "and the converter's delay path is the identity in the shared tick domain");
    }
  }

  // ---- 6. THE TICK/TEMPO LAW SURVIVED ---------------------------------------------------------
  std::printf("[6] ticks/s = BPM(operand) x 0.8, the VGMTrans expression, at the measured tempos\n");
  {
    Near(akseq::codec::snes::ff6BpmForTempoOperand(70) * 0.8, 56.15, 0.3, "tempo 70 -> 56.15 ticks/s");
    Near(akseq::codec::snes::ff6BpmForTempoOperand(46) * 0.8, 36.93, 0.3, "tempo 46 -> 36.93 ticks/s");
    Near(akseq::codec::snes::ff6BpmForTempoOperand(140) * 0.8, 112.03, 0.6,
         "tempo 140 -> 112.03 ticks/s");
  }

  // ---- 7. THE SHAPE POLICY AND THE DEPTH MAPPING ----------------------------------------------
  std::printf("[7] the shape policy prefers the cartridge triangle and the depth law renders its p-p\n");
  {
    const auto dominant = ff6ConvertLfoRate(18, false);
    Check(dominant.shape == akseq::codec::snes::kFf6LfoShapeTriangle && dominant.targetRate == 3,
          "the corpus-dominant 5.70 Hz emits the cartridge's triangle, code 3 (5.078 Hz)");
    Near(dominant.errorCents, -200.5, 3.0,
         "the triangle grid's residual for the dominant rate is the measured -200 cents");
    const auto fast = ff6ConvertLfoRate(4, false);
    Check(fast.shape == akseq::codec::snes::kFf6LfoShapeSquare,
          "the 25.7 Hz site emits the square fallback (no smooth FF7 form reaches it)");
    // The four depths the corpus actually uses, rendered through the player's law.
    struct DepthCase {
      int amplitudeOperand;
      int depth;
      double centsPp;
    };
    const DepthCase cases[] = {{23, 15, 17.2}, {47, 32, 36.5}, {63, 43, 49.3}};
    for (const DepthCase& c : cases) {
      const int got = ff6LfoDepthForAmplitude(c.amplitudeOperand);
      Check(got == c.depth, "amplitude operand " + std::to_string(c.amplitudeOperand) +
                                " maps to FF7 depth " + std::to_string(got) + " (expected " +
                                std::to_string(c.depth) + ")");
      Near(ff7LfoRenderedCentsPp(got), c.centsPp, 1.0,
           "and that depth renders the measured p-p in " + std::to_string(c.centsPp) + " cents");
    }
  }

  // ---- 7b. THE ONSET RAMP (2026-10-19, delay fixtures, both notes) ------------------------------
  //
  // THE MEASUREMENT (traces trace_frame_ff6_d24/d48/d96_r23_x18.jsonl, plus d1 and the rate/amplitude
  // variants traced for this law): with the `$C9` delay operand non-zero the vibrato's first four cycles
  // peak at +1/4, +2/4, +3/4 then full p-p, and the ramp REPLAYS at every note's key-on. Measured peaks
  // for frequency operand 18 / amplitude operand 23 (p-p 17): +3, +8, +12, +16/17. With delay 0 there is
  // NO ramp (first cycle already full; 3 of the corpus's 340 sites). FF7's ramped forms 08/0A/00 carry
  // exactly the 1/4, 2/4, 3/4 ramp followed by a full loop at the SAME loop length, so the rate code is
  // untouched; the converter selects them whenever the delay operand is non-zero.
  std::printf("[7b] the measured onset ramp (the 'ramp up needs work' report): ramped shapes when delayed\n");
  {
    using akseq::codec::snes::kFf6LfoShapeSine;
    using akseq::codec::snes::kFf6LfoShapeSineRamp;
    using akseq::codec::snes::kFf6LfoShapeSquare;
    using akseq::codec::snes::kFf6LfoShapeSquareRamp;
    using akseq::codec::snes::kFf6LfoShapeTriangle;
    using akseq::codec::snes::kFf6LfoShapeTriangleRamp;
    struct Case {
      int operand;
      int plain;
      int ramped;
    };
    const Case cases[] = {{18, kFf6LfoShapeTriangle, kFf6LfoShapeTriangleRamp},
                          {8, kFf6LfoShapeSine, kFf6LfoShapeSineRamp},
                          {4, kFf6LfoShapeSquare, kFf6LfoShapeSquareRamp}};
    for (const Case& c : cases) {
      const auto plain = ff6ConvertLfoRate(c.operand, false);
      const auto ramped = ff6ConvertLfoRate(c.operand, true);
      Check(plain.shape == c.plain && !plain.ramped,
            "frequency operand " + std::to_string(c.operand) + " with delay 0 emits the PLAIN form " +
                std::to_string(c.plain));
      Check(ramped.shape == c.ramped && ramped.ramped,
            "and with a non-zero delay emits the RAMPED form " + std::to_string(c.ramped));
      Check(ramped.targetRate == plain.targetRate && std::fabs(ramped.targetHz - plain.targetHz) < 1e-9,
            "the ramp does not move the rate code (same loop length)");
    }
    // Form 08's table is the ramp the measurement describes: 1/4, 2/4, 3/4 then a full loop.
    const akseq::play::LfoForm* form = akseq::play::lfoForm(kFf6LfoShapeTriangleRamp);
    Check(form != nullptr && form->count > 3 && form->loopStart == 48 &&
              form->count - 3 - form->loopStart == 16,
          "form 08 is a 48-entry (3-cycle) ramp into the same 16-entry triangle loop as form 09");
    if (form != nullptr && form->loopStart >= 48) {
      // The full-amplitude peak is the loop's own peak: index loopStart+4 = 52 (16-entry triangle).
      const double full = static_cast<double>(form->values[form->loopStart + 4]);
      Near(static_cast<double>(form->values[4]) / full, 0.25, 0.01, "form 08 cycle 1 is 1/4 amplitude");
      Near(static_cast<double>(form->values[20]) / full, 0.50, 0.01, "form 08 cycle 2 is 2/4 amplitude");
      Near(static_cast<double>(form->values[36]) / full, 0.75, 0.01, "form 08 cycle 3 is 3/4 amplitude");
    }
    // THE CARTRIDGE'S OWN PEAKS, from the traces, against the quarters of p-p 17.
    const int measuredPeaks[4] = {3, 8, 12, 17};
    const double pp = 17.0;
    for (int k = 0; k < 4; ++k) {
      const double quarter = pp * static_cast<double>(k + 1) / 4.0;
      Near(static_cast<double>(measuredPeaks[k]), quarter, 1.5,
           "measured ramp peak " + std::to_string(k + 1) + " (" + std::to_string(measuredPeaks[k]) +
               " units) is the ramp's " + std::to_string(k + 1) + "/4 step");
    }
    // And delay 0 is genuinely unramped on the cartridge: the fixture's first peak is already full.
    Check(ff6ConvertLfoRate(18, true).ramped && !ff6ConvertLfoRate(18, false).ramped,
          "the ramp flag is the delay operand's, not a global choice");
  }

  // ---- 8. THE CORPUS: the policy really is triangle-dominant -----------------------------------
  std::printf("[8] over the ROM's 340 vibrato sites the emitted shapes are majority-triangle\n");
  {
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
      std::printf("  SKIP  no ROM at %s\n", path.c_str());
    } else {
      const std::vector<std::uint8_t> rom((std::istreambuf_iterator<char>(in)), {});
      std::size_t sites = 0, triangles = 0, smooth = 0, ramped = 0, delayed = 0;
      for (std::size_t i = 0; i < akseq::codec::snes::kFf6RomSongCount; ++i) {
        const auto decoded =
            akseq::codec::snes::decodeFf6RomSong(rom, akseq::codec::snes::kFf6RomSongs[i]);
        if (!decoded.ok()) continue;
        for (const auto& track : decoded.value.tracks) {
          for (const auto& lfo : track.vibrato) {
            ++sites;
            if (lfo.delay != 0) ++delayed;
            const auto c = ff6ConvertLfoRate(lfo.frequencyOperand, lfo.delay != 0);
            if (c.shape == akseq::codec::snes::kFf6LfoShapeTriangle ||
                c.shape == akseq::codec::snes::kFf6LfoShapeTriangleRamp) {
              ++triangles;
            }
            if (c.smooth) ++smooth;
            if (c.ramped) ++ramped;
          }
        }
      }
      Check(sites > 250, "the corpus carries the vibrato sites this policy is measured on (" +
                             std::to_string(sites) + ")");
      Check(triangles * 2 > sites,
            "most corpus sites emit the cartridge's triangle (" + std::to_string(triangles) + " of " +
                std::to_string(sites) + ")");
      Check(smooth * 10 > sites * 9,
            "at least 90 % emit a smooth form (" + std::to_string(smooth) + " of " +
                std::to_string(sites) + ")");
      // THE ONSET RAMP: post-4afd5b48 multi-section decode sees 360 vibrato sites (was 340); 357 carry a
      // non-zero delay operand (still 3 delay-0 sites), and every delayed site must select a ramped FF7 form.
      Check(delayed == 357, "corpus delayed vibrato sites == 357 (got " + std::to_string(delayed) +
                                " of " + std::to_string(sites) + ")");
      Check(ramped == delayed, "every delayed site emits a ramped form (" + std::to_string(ramped) +
                                   " of " + std::to_string(delayed) + ")");
    }
  }

  std::printf("ff6_lfo_measured_law: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
