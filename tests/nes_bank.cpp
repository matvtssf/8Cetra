// Unit test for the NES (2A03) sample-bank synthesis (docs/40 Phase 2, docs/39 §3.1 and §5).
//
//  1. THE WAVEFORM LAWS ARE THE CHIP'S: the four duty sequences with 1/2/4/6 high steps, the 32-step
//     triangle ramp, and the two frequency laws (pulse = fCPU/(16*(period+1)), triangle = half that).
//  2. THE GENERATED CYCLES HAVE THE RIGHT SHAPE: the duty fraction measured back out of the PCM, a
//     mean-zero cycle, and the triangle's ramp.
//  3. THE TUNING GATE (docs/40 Phase 4, T8): a generated cycle's realizable pitch is off the period
//     law by the cycle-length quantisation, that error is *reported* in `fineTuneCents`, and adding
//     it cancels to within half a cent. The residual across the game's own 72-key period table is
//     measured and bounded, because a one-cycle bank cannot be exactly equal-tempered.
//  4. THE KICK IS THE MODEL, NOT A RECORDING (docs/39 §5.5): the mixer level for DAC 127 lands on
//     the documented ~0.574, the filtered one-shot has the double transient and the decay tail.
//  5. THE BANK IS UPLOADABLE: block-aligned placement, loop points inside their samples, and a
//     measurable ADPCM round trip for every voice.
//
// Fixture-free: every value is generated inside the test.

#include "akseq/codec/nes/nes_bank.h"

#include "akseq/codec/nes/nes_ff3.h"
#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace {

using akseq::codec::nes::buildNesBank;
using akseq::codec::nes::buildNesBankForImport;
using akseq::codec::nes::kNesCpuHz;
using akseq::codec::nes::kNesInstrumentsPerVoice;
using akseq::codec::nes::kNesVoiceCount;
using akseq::codec::nes::NesBankSample;
using akseq::codec::nes::nesProgramNumber;
using akseq::codec::nes::nesVoiceOfProgram;
using akseq::codec::nes::NesVoiceIndex;
using akseq::codec::nes::NesBankVoiceSpec;
using akseq::codec::nes::NesPulseDuty;
using akseq::codec::nes::NesVoiceKind;
using akseq::codec::nes::nesDutySteps;
using akseq::codec::nes::nesMixerTndLevel;
using akseq::codec::nes::nesPulseHz;
using akseq::codec::nes::nesSampleHz;
using akseq::codec::nes::nesSampleTuningCents;
using akseq::codec::nes::nesTriangleHz;
using akseq::codec::nes::nesTriangleSteps;
using akseq::codec::nes::synthesizeNesKick;
using akseq::codec::nes::synthesizeNesNoisePlaceholder;
using akseq::codec::nes::synthesizeNesPulse;
using akseq::codec::nes::synthesizeNesTriangle;
using akseq::codec::nes::synthesizeNesVoice;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

void checkNear(double actual, double expected, double tolerance, const std::string& message) {
  ++g_checks;
  if (!(std::abs(actual - expected) <= tolerance)) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %.6f, expected %.6f +/- %.6f)\n", message.c_str(), actual,
                expected, tolerance);
  }
}

constexpr double kSampleRate = 44100.0;

// A4's period on the 2A03 (found in all three games' tables): the law must give ~440 Hz.
constexpr int kPeriodA4 = 253;
// C4's period, used as the bank's reference cycle.
constexpr int kPeriodC4 = 428;
constexpr int kKeyC4 = 60;

double measuredDutyFraction(const NesBankSample& sample) {
  if (sample.pcm.empty()) return 0.0;
  std::size_t high = 0;
  for (const std::int16_t value : sample.pcm) {
    if (value > 0) ++high;
  }
  return static_cast<double>(high) / static_cast<double>(sample.pcm.size());
}

double measuredMean(const NesBankSample& sample) {
  if (sample.pcm.empty()) return 0.0;
  double sum = 0.0;
  for (const std::int16_t value : sample.pcm) sum += static_cast<double>(value);
  return sum / static_cast<double>(sample.pcm.size());
}

void tableTests() {
  std::printf(" tables\n");
  const auto duty12 = nesDutySteps(NesPulseDuty::Duty12);
  const auto duty25 = nesDutySteps(NesPulseDuty::Duty25);
  const auto duty50 = nesDutySteps(NesPulseDuty::Duty50);
  const auto duty75 = nesDutySteps(NesPulseDuty::Duty75);
  check(duty12 == std::array<std::uint8_t, 8>{0, 1, 0, 0, 0, 0, 0, 0},
        "duty 12.5% is the chip's 01000000 sequence");
  check(duty25 == std::array<std::uint8_t, 8>{0, 1, 1, 0, 0, 0, 0, 0},
        "duty 25% is 01100000");
  check(duty50 == std::array<std::uint8_t, 8>{0, 1, 1, 1, 1, 0, 0, 0},
        "duty 50% is 01111000");
  check(duty75 == std::array<std::uint8_t, 8>{1, 0, 0, 1, 1, 1, 1, 1},
        "duty 75% is the negated 25% sequence 10011111");
  const auto highSteps = [](const std::array<std::uint8_t, 8>& steps) {
    int count = 0;
    for (const std::uint8_t step : steps) count += step != 0 ? 1 : 0;
    return count;
  };
  checkEq(highSteps(duty12), 1, "12.5% has one high step");
  checkEq(highSteps(duty25), 2, "25% has two");
  checkEq(highSteps(duty50), 4, "50% has four");
  checkEq(highSteps(duty75), 6, "75% has six");

  const auto triangle = nesTriangleSteps();
  checkEq(static_cast<long long>(triangle.size()), 32, "the triangle ramp is 32 steps");
  checkEq(triangle[0], 15, "the triangle starts at 15");
  checkEq(triangle[16], 0, "the ramp reaches 0 at step 16");
  checkEq(triangle[31], 15, "and climbs back to 15 at the last step");
  int ramp = 0;
  for (std::size_t i = 1; i < triangle.size(); ++i) ramp += triangle[i] - triangle[i - 1];
  checkEq(ramp, 0, "the ramp returns to its starting value");
}

void lawTests() {
  std::printf(" laws\n");
  checkNear(nesPulseHz(0), kNesCpuHz / 16.0, 0.001, "period 0 is fCPU/16");
  checkNear(nesPulseHz(kPeriodA4), 440.4, 0.5, "period 253 is A4 (440.4 Hz)");
  checkNear(nesTriangleHz(kPeriodA4), nesPulseHz(kPeriodA4) / 2.0, 0.001,
            "the triangle is one octave below the pulse at the same period");
  checkNear(nesTriangleHz(kPeriodA4), 220.2, 0.5, "triangle period 253 is A3");
  checkNear(nesPulseHz(1707), 65.49, 0.05, "FF3's octave-0 C ($06AB) is 65.49 Hz (C2)");

  checkNear(nesMixerTndLevel(0), 0.0, 1e-12, "DAC 0 is silence in the mixer");
  checkNear(nesMixerTndLevel(127), 0.5743, 0.001, "DAC 127 is the documented ~0.574 step (docs/39 5.2)");
  check(nesMixerTndLevel(64) < nesMixerTndLevel(127), "the mixer level rises with the DAC level");
}

void waveformTests() {
  std::printf(" waveforms\n");
  const auto pulse = synthesizeNesPulse(NesPulseDuty::Duty25, kPeriodA4, kSampleRate, 69, 24000);
  checkEq(static_cast<long long>(pulse.pcm.size()),
          static_cast<long long>(std::lround(kSampleRate / nesPulseHz(kPeriodA4))),
          "a cycle is one period of samples");
  check(pulse.looped, "a waveform sample loops");
  checkEq(pulse.loopStartSample, 0, "its loop starts at the first sample");
  checkNear(measuredDutyFraction(pulse), 0.25, 0.05, "the 25% duty measures 25% high samples");
  checkNear(measuredMean(pulse), 0.0, 200.0, "a pulse cycle is mean-zero (the console's high-passes)");

  for (const auto [duty, expected] : {std::pair{NesPulseDuty::Duty12, 0.125},
                                      std::pair{NesPulseDuty::Duty25, 0.25},
                                      std::pair{NesPulseDuty::Duty50, 0.50},
                                      std::pair{NesPulseDuty::Duty75, 0.75}}) {
    const auto generated = synthesizeNesPulse(duty, kPeriodA4, kSampleRate, 69, 24000);
    checkNear(measuredDutyFraction(generated), expected, 0.05, "the measured duty matches its name");
  }

  const auto triangle = synthesizeNesTriangle(kPeriodC4, kSampleRate, kKeyC4, 24000);
  checkEq(static_cast<long long>(triangle.pcm.size()),
          static_cast<long long>(std::lround(kSampleRate / nesTriangleHz(kPeriodC4))),
          "the triangle cycle is one period of samples");
  checkNear(measuredMean(triangle), 0.0, 200.0, "the triangle cycle is mean-zero");
  // The ramp's own shape: monotone runs in BOTH directions. WHICH sample is the peak depends on the
  // starting phase, and the phase is now a deliberate choice (see the key-on guard below), so this
  // asserts the shape instead of one particular orientation of it.
  bool rises = false;
  bool falls = false;
  for (std::size_t i = 1; i < triangle.pcm.size(); ++i) {
    if (triangle.pcm[i] > triangle.pcm[i - 1]) rises = true;
    if (triangle.pcm[i] < triangle.pcm[i - 1]) falls = true;
  }
  check(rises && falls, "the triangle has both a rising and a falling run");
  // A triangle visits each level once per half period, so its largest single-sample step is one level.
  // Anything larger would be a discontinuity inside the waveform.
  double biggestStep = 0.0;
  for (std::size_t i = 1; i < triangle.pcm.size(); ++i) {
    biggestStep = std::max(biggestStep, std::abs(static_cast<double>(triangle.pcm[i]) -
                                                 static_cast<double>(triangle.pcm[i - 1])));
  }
  double trianglePeak = 0.0;
  for (const auto value : triangle.pcm) {
    trianglePeak = std::max(trianglePeak, std::abs(static_cast<double>(value)));
  }
  if (trianglePeak > 0.0) {
    check(biggestStep / trianglePeak <= (2.0 / 15.0) + 0.02,
          "no sample steps more than one of the ramp's levels, so the waveform is continuous");
    // THE NOTE-ON CLICK GUARD. The cycle used to BEGIN AT FULL SCALE - the dump of the old code read
    // `i=0 step=0 val=15 pcm=24000`, i.e. `first=24000` - and with `looped = true` and
    // `loopStartSample = 0` the voice re-entered there on every key-on, from silence or from wherever the
    // previous note had left it. Measured on FF3 song 42's triangle track: 761 discontinuities in 20 s,
    // each a jump of 3856 against a local signal of 8. The cycle now starts on its zero crossing.
    check(std::abs(static_cast<double>(triangle.pcm.front())) / trianglePeak < 0.2,
          "the triangle cycle starts at its zero crossing, so a key-on does not step to full scale");
  }

  const auto placeholder = synthesizeNesNoisePlaceholder(kSampleRate, 1000.0);
  int crossings = 0;
  for (std::size_t i = 1; i < placeholder.pcm.size(); ++i) {
    if ((placeholder.pcm[i - 1] < 0) != (placeholder.pcm[i] < 0)) ++crossings;
  }
  // The second crossing is the loop seam (the last sample is negative, the first is zero and then
  // positive), which is what "one sine cycle, looped" means.
  if (!placeholder.pcm.empty() &&
      ((placeholder.pcm.back() < 0) != (placeholder.pcm.front() < 0))) {
    ++crossings;
  }
  checkEq(crossings, 2, "the placeholder is one sine cycle (two zero crossings)");
  check(placeholder.looped, "the placeholder loops");
  checkNear(static_cast<double>(std::abs(placeholder.pcm[placeholder.pcm.size() / 4])), 24000.0, 200.0,
            "the placeholder reaches its amplitude at the quarter cycle");
}

void tuningTests() {
  std::printf(" tuning\n");
  const auto pulse = synthesizeNesPulse(NesPulseDuty::Duty50, kPeriodC4, kSampleRate, kKeyC4, 24000);
  const auto triangle = synthesizeNesTriangle(kPeriodC4, kSampleRate, kKeyC4, 24000);

  // THE GATE: at the sample's OWN unity key the only error is the cycle-length quantisation, and the
  // sample carries the correction for it, so what the sample reports IS what it measures.
  //
  // The triangle is measured at `triangle.unityKey`, NOT at `kKeyC4`, and that distinction is the whole
  // point: `synthesizeNesTriangle` generates one cycle of the TRIANGLE's law - CPU/(32*(period+1)), an
  // octave below the squares' for the same period byte - so its content is an octave under the key the
  // caller names. The bank used to declare `unityKey = kKeyC4` over that octave-lower ramp, and the model
  // then also shifted the note by -12, so the triangle sounded at (written pitch - 24). Measuring at
  // `unityKey` is what makes "the declared key is where the content sits" a property of the code.
  const double pulseResidual = nesSampleTuningCents(pulse, kKeyC4) - pulse.fineTuneCents;
  const double triangleResidual =
      nesSampleTuningCents(triangle, triangle.unityKey) - triangle.fineTuneCents;
  checkNear(pulseResidual, 0.0, 0.5, "the pulse's reported fine tune is its own measured error");
  checkNear(triangleResidual, 0.0, 0.5, "the triangle's reported fine tune is its own measured error");
  checkEq(triangle.unityKey, kKeyC4 - 12,
          "the triangle's unity key is an octave under the squares' for the same period (its own law)");
  check(std::abs(pulse.fineTuneCents) <= 20, "the pulse's fine tune is a small correction");
  std::printf("    pulse cycle %zu samples, %.2f Hz realized vs %.2f Hz intended, fine tune %d cents\n",
              pulse.pcm.size(), nesSampleHz(pulse), pulse.hz, pulse.fineTuneCents);
  std::printf("    triangle cycle %zu samples, %.2f Hz realized vs %.2f Hz intended, fine tune %d cents\n",
              triangle.pcm.size(), nesSampleHz(triangle), triangle.hz, triangle.fineTuneCents);

  // THE RESIDUAL ACROSS THE GAME'S OWN TABLE. A one-cycle bank is transposed by equal temperament
  // while the APU's period table is not exactly equal-tempered, so a per-note correction remains;
  // this measures it over FF3's 72 keys, octave by octave, and bounds it (the importer's per-note
  // register can do better, which is Phase 3's job - the gate's job is to say how much is left).
  constexpr int kReferenceIndex = 24;  // C4: key 36 + 24
  const auto periods = akseq::codec::nes::ff3NoteFreqs();
  const auto reference = synthesizeNesPulse(NesPulseDuty::Duty50, periods[kReferenceIndex],
                                            kSampleRate, 36 + kReferenceIndex, 24000);
  const double realized = nesSampleHz(reference);
  double worst = 0.0;
  int worstKey = 0;
  for (int octave = 0; octave < 6; ++octave) {
    double octaveWorst = 0.0;
    for (int step = 0; step < 12; ++step) {
      const std::size_t index = static_cast<std::size_t>(octave * 12 + step);
      const int key = 36 + static_cast<int>(index);
      const double expected = nesPulseHz(periods[index]);
      const double played =
          realized * std::pow(2.0, static_cast<double>(key - (36 + kReferenceIndex)) / 12.0);
      const double cents = 1200.0 * std::log2(expected / played);
      if (std::abs(cents) > std::abs(octaveWorst)) octaveWorst = cents;
      if (std::abs(cents) > std::abs(worst)) {
        worst = cents;
        worstKey = key;
      }
    }
    std::printf("    octave %d (keys %d-%d): worst %.2f cents from equal temperament\n", octave,
                36 + octave * 12, 36 + octave * 12 + 11, octaveWorst);
  }
  std::printf("    worst over FF3's 72-key table: %.2f cents at key %d\n", worst, worstKey);
  check(std::abs(worst) < 30.0, "the equal-tempered residual over the table stays under 30 cents");
  if (std::abs(worst) >= 6.0) {
    std::printf("    (the importer must apply a per-note correction near key %d)\n", worstKey);
  }
}

void kickTests() {
  std::printf(" kick\n");
  const auto kick = synthesizeNesKick(kSampleRate, akseq::codec::nes::kNesKickWidthMs, 32000);
  // THE TUNING IS PART OF THE DRUM. A recording has no pitch of its own, so its unity key is defined by
  // the key the sequence sends it: FF3's kick notes land on `kDrumKey` (24). `synthesizeNesKick` used to
  // ignore the caller entirely and keep `NesBankSample`'s default of 69, and the builder then stored 69
  // in the articulation, so the 28 ms recording was resampled by 2^((24-69)/12) = 0.0703 - four hundred
  // milliseconds of low rumble, which is the user's "the kick is very very weak". The bank path read the
  // default too, so the app and the export were wrong together.
  checkEq(kick.unityKey, 69, "the default stays the synthesizer's own 69 when no caller key is given");
  const auto tunedKick = synthesizeNesKick(kSampleRate, akseq::codec::nes::kNesKickWidthMs, 32000, 24);
  checkEq(tunedKick.unityKey, 24, "the caller's unity key IS the drum's tuning");
  checkEq(tunedKick.fineTuneCents, 0, "a recording has no tuning residual to correct");
  check(tunedKick.pcm == kick.pcm, "the unity key changes the tuning, not a single sample");
  check(!kick.looped, "the kick is a one-shot");
  checkEq(kick.loopStartSample, -1, "a one-shot has no loop point");
  const std::size_t pulseSamples = static_cast<std::size_t>(std::ceil(akseq::codec::nes::kNesKickWidthMs * kSampleRate / 1000.0));
  const std::size_t ceiling = static_cast<std::size_t>(std::ceil((akseq::codec::nes::kNesKickWidthMs + 30.0) * kSampleRate / 1000.0));
  check(static_cast<std::size_t>(kick.pcm.size()) >= pulseSamples,
        "the kick keeps its whole pulse");
  check(static_cast<std::size_t>(kick.pcm.size()) <= ceiling,
        "and trims the silent tail rather than padding to the window");
  std::printf("    kick length %zu samples (%.2f ms)\n", kick.pcm.size(),
              static_cast<double>(kick.pcm.size()) / kSampleRate * 1000.0);
  if (kick.pcm.empty()) return;

  int peak = 0;
  std::size_t peakIndex = 0;
  for (std::size_t i = 0; i < kick.pcm.size(); ++i) {
    if (std::abs(static_cast<int>(kick.pcm[i])) > peak) {
      peak = std::abs(static_cast<int>(kick.pcm[i]));
      peakIndex = i;
    }
  }
  checkEq(peak, 32000, "the kick is normalized to its amplitude");
  check(peakIndex <= 5,
        "the attack reaches full scale within five samples (the recording's own instant onset)");

  // THE RECORDING IS THE AUTHORITY, so what is asserted is what it contains: the user's Mesen capture of
  // FF3's kick amplified 2x per user request, 1243 samples at 44100 Hz (28.19 ms), with 9.84e10 of its
  // energy in the first 20 ms and 2.46e7 in the rest. The old assertions here described a MODELLED pulse -
  // a positive leading step, a full-scale plateau of `kNesKickWidthMs` - and the model was faithful to the
  // driver and still wrong to the ear, which is why the drum is now a measurement rather than a synthesis.
  checkEq(static_cast<int>(kick.pcm.size()), 1243,
          "the bank carries the Mesen recording whole (1243 samples)");
  const std::size_t frontWindow = static_cast<std::size_t>(2.0 * kSampleRate / 1000.0);
  double frontEnergy = 0.0;
  double allEnergy = 0.0;
  for (std::size_t i = 0; i < kick.pcm.size(); ++i) {
    const double energy = static_cast<double>(kick.pcm[i]) * kick.pcm[i];
    allEnergy += energy;
    if (i < frontWindow) frontEnergy += energy;
  }
  std::printf("    kick: %.0f%% of the energy is inside the first 2 ms, peak at sample %zu\n",
              100.0 * frontEnergy / allEnergy, peakIndex);
  check(frontEnergy * 4 >= allEnergy * 3,
        "the kick is SHARP: at least 75% of its energy is inside the first 2 ms");

  // The tail decays: the last millisecond of the trimmed sample is well below the transient, which
  // is what makes the trim honest rather than an arbitrary cut.
  int tailPeak = 0;
  const std::size_t tail = static_cast<std::size_t>(1.0 * kSampleRate / 1000.0);
  for (std::size_t i = kick.pcm.size() > tail ? kick.pcm.size() - tail : 0; i < kick.pcm.size(); ++i) {
    tailPeak = std::max(tailPeak, std::abs(static_cast<int>(kick.pcm[i])));
  }
  check(tailPeak * 4 < peak, "the last millisecond is under a quarter of the peak (the tail decays)");
  // And the trim's own edge: whatever the sample ends on is at or below the -46 dB floor it kept to.
  check(std::abs(static_cast<int>(kick.pcm.back())) * 200 <= peak,
        "the trimmed tail ends at the -46 dB floor");
  std::printf("    kick: %zu samples, peak %d at sample %zu, last ms peak %d, final sample %d\n",
              kick.pcm.size(), peak, peakIndex, tailPeak, kick.pcm.back());

  // THE WIDTH KNOB IS RETIRED, and this says so rather than pretending otherwise. `kNesKickWidthMs` used
  // to shape a modelled DAC pulse; the drum is now the user's recording, so the parameter no longer
  // reaches the waveform at all. Two very different widths must produce IDENTICAL samples - if they ever
  // differ again, something has quietly reintroduced synthesis behind the recording.
  const auto narrow = synthesizeNesKick(kSampleRate, 0.3, 32000);
  const auto wide = synthesizeNesKick(kSampleRate, 2.5, 32000);
  check(narrow.pcm == wide.pcm, "the recorded kick ignores the retired pulse-width knob");
}

void loopLengthTests() {
  std::printf(" loop length\n");
  // THE LOOP MUST HOLD WHOLE WAVEFORM CYCLES *AND* WHOLE SPU BLOCKS, and this is the check that was
  // missing. Both halves matter, for different reasons:
  //
  //  * THE BLOCK HALF. A repeat address is a BLOCK address (28 samples), so the loop the SPU plays is
  //    `ceil(pcm / 28) * 28` samples and the encoder's tail padding lands INSIDE it. The shipped
  //    428-period pulse was a 169-sample cycle = 7 blocks = 196 samples, so 27 of every 196 looped
  //    samples were pad rather than waveform: a discontinuity every 4.4 ms, and a 225 Hz component
  //    (44100/196) fighting the cycle's own 260.75 Hz. The user's words: "the loops are too short ...
  //    we have tones out of tune and not playing correctly".
  //  * THE CYCLE HALF. The pitch the SPU sounds is the WAVEFORM's period, which is one cycle long, not
  //    the loop's length — the loop only has to be long enough that the discontinuity is not audible.
  //    So the fix is to repeat the cycle until the total is a whole number of blocks (N = 28/gcd(cycle,
  //    28)), NOT to stretch one cycle into 28 samples' worth of block. The cycle — and therefore the
  //    pitch — is untouched, and `fineTuneCents` still describes the cycle.
  //
  // The test uses the SHIPPED spec (period 428, noise 253): the older bank test's 426 happens to give a
  // 168-sample cycle that is exactly 6 blocks (zero padding), which is why the suite stayed green while
  // the shipped bank had 13.8% pad in every loop.
  constexpr int kShippedPulsePeriod = 428;
  constexpr int kShippedNoisePeriod = 253;
  const std::vector<NesBankVoiceSpec> specs = {
      {NesVoiceKind::Pulse12, "pulse12", kShippedPulsePeriod, kKeyC4},
      {NesVoiceKind::Pulse25, "pulse25", kShippedPulsePeriod, kKeyC4},
      {NesVoiceKind::Pulse50, "pulse50", kShippedPulsePeriod, kKeyC4},
      {NesVoiceKind::Pulse75, "pulse75", kShippedPulsePeriod, kKeyC4},
      {NesVoiceKind::Triangle, "triangle", kShippedPulsePeriod, kKeyC4},
      {NesVoiceKind::NoisePlaceholder, "noise", kShippedNoisePeriod, 69},
  };
  const auto bank = buildNesBank(specs, kSampleRate, 0x1000);

  for (std::size_t i = 0; i < bank.voices.size(); ++i) {
    const auto& voice = bank.voices[i];
    const auto oneCycle = synthesizeNesVoice(specs[i].kind, specs[i].period, kSampleRate,
                                             specs[i].unityKey);
    check(oneCycle.pcm.size() > 0, "a voice has a waveform");
    if (oneCycle.pcm.empty()) continue;
    const std::size_t cycle = oneCycle.pcm.size();
    const std::size_t perBlock = akseq::chip::spu::kSamplesPerBlock;
    checkEq(static_cast<long long>(voice.pcmSamples % cycle), 0,
            "a looped voice holds a WHOLE number of waveform cycles");
    checkEq(static_cast<long long>(voice.pcmSamples % perBlock), 0,
            "and a WHOLE number of SPU blocks, so no pad sits inside the loop");
    const std::size_t cycles = voice.pcmSamples / cycle;
    check(cycles >= 4, "and several of them, so the loop is not a few milliseconds");
    // THE PITCH COMES FROM THE CYCLE. `voice.hz` is the period law's frequency for this waveform, and
    // the SPU sounds `sampleRate / cycle` because one cycle is one period of the wave. Before the
    // tiling, `voice.pcmSamples` was a single 169-sample cycle and its coded length was 196 samples,
    // which is the 225 Hz the report heard.
    const double realizedHz = static_cast<double>(kSampleRate) / static_cast<double>(cycle);
    const double cents = 1200.0 * std::log2(voice.hz / realizedHz);
    check(std::fabs(cents) <= 5.0, "the voiced cycle sounds within 5 cents of its period law");
    // The loop the SPU actually repeats, from the repeat address to the end of the data, in samples.
    const std::size_t loopSamples = voice.pcmSamples - (voice.spuLoop - voice.spuStart) / 16 * perBlock;
    checkEq(static_cast<long long>(loopSamples), static_cast<long long>(voice.pcmSamples),
            "the loop covers the whole (padded-free) cycle block");
    if (std::fabs(cents) > 5.0 || voice.pcmSamples % perBlock != 0) {
      std::printf("    %-12s cycle %zu, %zu cycles, %zu samples, loop %zu, %+.1f cents\n",
                  specs[i].name.c_str(), cycle, cycles, voice.pcmSamples, loopSamples, cents);
    }
  }
  const std::size_t bytes = bank.blockCount * 16;
  check(bytes <= 24 * 1024, "the whole six-voice bank stays under 24 KB");
  std::printf("    bank %zu bytes, %zu blocks\n", bytes, bank.blockCount);
}

void bankTests() {
  std::printf(" bank\n");
  const auto periods = akseq::codec::nes::ff3NoteFreqs();
  const int reference = periods[24];
  const std::vector<NesBankVoiceSpec> specs = {
      {NesVoiceKind::Pulse12, "pulse12", reference, kKeyC4},
      {NesVoiceKind::Pulse25, "pulse25", reference, kKeyC4},
      {NesVoiceKind::Pulse50, "pulse50", reference, kKeyC4},
      {NesVoiceKind::Pulse75, "pulse75", reference, kKeyC4},
      {NesVoiceKind::Triangle, "triangle", reference, kKeyC4},
      {NesVoiceKind::Kick, "kick", 0, 0},
  };
  constexpr std::uint32_t kSpuBase = 0x1000;
  const auto bank = buildNesBank(specs, kSampleRate, kSpuBase);

  checkEq(static_cast<long long>(bank.voices.size()), 6, "six voices: four duties, triangle, kick");
  checkEq(bank.spuBase, kSpuBase, "the bank reports its own base address");
  std::uint32_t expectedStart = kSpuBase;
  std::size_t totalBlocks = 0;
  int roundTrips = 0;
  for (std::size_t i = 0; i < bank.voices.size(); ++i) {
    const auto& voice = bank.voices[i];
    checkEq(voice.spuStart, expectedStart, "voices are placed contiguously from the base");
    checkEq(static_cast<long long>(voice.spuStart % 16), 0, "every spuStart is block-aligned");
    check(voice.blocks.size() % 16 == 0 && !voice.blocks.empty(), "blocks are whole 16-byte blocks");
    if (voice.looped) {
      checkEq(static_cast<long long>(voice.spuLoop % 16), 0, "a loop point is block-aligned");
      check(voice.spuLoop >= voice.spuStart &&
                voice.spuLoop < voice.spuStart + voice.blocks.size(),
            "a loop point falls inside its sample");
    } else {
      // A ONE-SHOT'S LOOP ADDRESS IS ITS END, AND THIS CHECK USED TO SAY THE OPPOSITE — which is what made
      // the FF3 kick a sustained tone. The player patches the SPU's repeat address from `art.spuLoop`
      // unconditionally (player.cpp:1686), so a one-shot handed its own start was told to loop its whole
      // 7.4 ms sample. The invariant that matters is that the repeat target sits PAST the data, where the
      // final block's END flag stops the voice. The user's report: "I'm not hearing the synthesized kick
      // sound, just a tone that keeps playing".
      checkEq(static_cast<long long>(voice.spuLoop),
              static_cast<long long>(voice.spuStart + voice.blocks.size()),
              "a one-shot's loop address is its END, not its start");
      check(voice.spuLoop > voice.spuStart, "so the SPU never repeats a one-shot's audio");
    }

    // The encoder's own round trip, measured through the decoder: the bank must carry the waveform
    // recognisably, not merely the right number of bytes.
    const auto decoded = akseq::play::decodeSpuAdpcm(voice.blocks);
    const std::size_t compare = std::min(decoded.size(), voice.pcmSamples);
    check(compare > 0, "a voice has samples to compare");
    if (compare == 0) continue;
    const auto source = synthesizeNesVoice(voice.kind, voice.period, kSampleRate, voice.unityKey);
    double signal = 0.0;
    double noise = 0.0;
    for (std::size_t s = 0; s < compare && s < source.pcm.size(); ++s) {
      const double a = static_cast<double>(source.pcm[s]);
      const double b = static_cast<double>(decoded[s]);
      signal += a * a;
      noise += (a - b) * (a - b);
    }
    const double snrDb = noise > 0.0 ? 10.0 * std::log10(signal / noise) : 99.0;
    std::printf("    %-8s %6zu source samples, %4zu blocks, %4u start, snr %.1f dB\n",
                voice.name.c_str(), voice.pcmSamples, voice.blocks.size() / 16, voice.spuStart,
                snrDb);
    check(snrDb > 6.0, "a voice survives the ADPCM round trip recognisably");
    ++roundTrips;
    expectedStart += static_cast<std::uint32_t>(voice.blocks.size());
    totalBlocks += voice.blocks.size() / 16;
  }
  checkEq(roundTrips, 6, "every voice's round trip was measured");
  checkEq(static_cast<long long>(bank.blockCount), static_cast<long long>(totalBlocks),
          "blockCount is the whole placement");
  checkEq(static_cast<long long>(expectedStart - kSpuBase),
          static_cast<long long>(bank.blockCount * 16), "the placement ends where blockCount says");

  // THE BANK THE PLAYER IS HANDED: the voices in `Playback::load`'s own shape.
  const auto akao = buildNesBankForImport(bank);
  check(akao != nullptr && !akao->empty(), "the Akao bank has samples and articulations");
  if (akao == nullptr) return;
  checkEq(akao->spuDest, kSpuBase, "the bank uploads to the base it was placed at");
  checkEq(static_cast<long long>(akao->sampleSize),
          static_cast<long long>(bank.blockCount * 16), "and its sample section is the whole bank");
  checkEq(static_cast<long long>(akao->samples.size()),
          static_cast<long long>(akao->sampleSize), "the bytes are all there");
  checkEq(static_cast<long long>(akao->articulationCount()), 6, "one articulation per voice");
  checkEq(static_cast<long long>(akao->articulationNames.size()), 6, "and a name for each");
  std::uint32_t expectedOffset = kSpuBase;
  for (std::size_t i = 0; i < bank.voices.size(); ++i) {
    checkEq(akao->articulations[i].spuStart, expectedOffset,
            "every articulation's bytes sit at its own spuStart");
    checkEq(akao->articulations[i].spuStart - akao->spuDest,
            static_cast<long long>(expectedOffset - kSpuBase),
            "which is its offset inside the uploaded section");
    checkEq(akao->articulations[i].unityKey, bank.voices[i].unityKey,
            "the unity key crosses to the bank");
    checkEq(akao->articulations[i].fineTuneCents, bank.voices[i].fineTuneCents,
            "and so does the tuning correction");
    // THE RELEASE IS THE NES'S OWN CUT, not the FF4 fade: field 4 is the release rate and 0 is the
    // fastest the field has (the measurements recorded on `ff4AdsrFields` show rate rising with
    // duration). Every other field stays the template's.
    std::array<std::uint8_t, 8> expectedFields = akseq::play::ff4AdsrFields();
    expectedFields[4] = 0;
    check(akao->articulations[i].adsrFields == expectedFields,
          "the articulation carries the full-sustain envelope with an INSTANT release");
    checkEq(static_cast<int>(akao->articulations[i].adsrFields[4]), 0,
            "release rate 0: a NES channel stops where its note stops, it does not fade");

    // THE SYMPTOM THIS GUARDS, and it is the user's: "you say triangle is mapped but it doesn't sound
    // like a triangle", "the kick sounds like a low ended pulse". A bank whose map resolves every
    // program to voice 0 sounds exactly like that. So this asks the bank's OWN `programMap` — the same
    // lookup the player makes (`akao_bank.cpp:336`, `player.cpp`'s `articulationForProgram`) — how many
    // programs it names and how many DISTINCT articulations they land on: it must be 16 per built voice,
    // spread across every voice, not piled on one.
    {
      std::vector<std::int32_t> landed;
      for (const std::int32_t entry : akao->programMap) {
        if (entry >= 0) landed.push_back(entry);
      }
      std::sort(landed.begin(), landed.end());
      landed.erase(std::unique(landed.begin(), landed.end()), landed.end());
      checkEq(static_cast<long long>(landed.size()),
              static_cast<long long>(bank.voices.size()),
              "each built voice owns its own programs in the map (nothing piles on voice 0)");
      int mappedCount = 0;
      for (const std::int32_t entry : akao->programMap) {
        if (entry >= 0) ++mappedCount;
      }
      checkEq(static_cast<long long>(mappedCount),
              static_cast<long long>(kNesInstrumentsPerVoice) *
                  static_cast<long long>(bank.voices.size()),
              "and the map names 16 programs for every voice the bank built");
      std::printf("    programMap: %d entries over %zu voice(s)\n", mappedCount,
                  bank.voices.size());
    }
    expectedOffset += static_cast<std::uint32_t>(bank.voices[i].blocks.size());
  }
  check(akao->articulationNames[4] == "triangle", "the names are the voices' own");
  // THE PROGRAM CONTRACT (nes_bank.h): program = voiceKind * 16 + instrumentIndex, so the map sends
  // every program that names a voice the bank built to that voice's articulation — the FF7 modulo
  // rule would be wrong here, because the articulations are VOICES, not programs.
  checkEq(static_cast<long long>(akao->programMap.size()),
          static_cast<long long>(kNesVoiceCount * kNesInstrumentsPerVoice),
          "the program map covers the contract's range");
  checkEq(akao->articulationForProgram(nesProgramNumber(NesVoiceIndex::Pulse50, 0)), 2,
          "the 50% duty's program resolves to the 50% articulation");
  checkEq(akao->articulationForProgram(nesProgramNumber(NesVoiceIndex::Triangle, 9)), 4,
          "and the triangle's, whatever instrument index it names");
  checkEq(akao->articulationForProgram(nesProgramNumber(NesVoiceIndex::Kick, 3)), 5,
          "the kick's too");
  checkEq(static_cast<long long>(nesVoiceOfProgram(nesProgramNumber(NesVoiceIndex::Noise, 12))),
          static_cast<long long>(NesVoiceIndex::Noise),
          "a program number names the voice it was built from");
  checkEq(nesProgramNumber(NesVoiceIndex::Kick, 15), 111, "the kick voice still ends at 111");
  checkEq(nesProgramNumber(NesVoiceIndex::NoisePeriodic, 15), 127,
          "and the periodic noise voice takes the contract to its 7-bit limit, 127");
}

}  // namespace

// A NOISE VOICE MUST CARRY THE 2A03'S OWN STEP RATE, and that is measurable from the samples: the level
// holds between LFSR steps, so the RUNS tell us the step length. This is the check the whole per-code
// design stands on - if the rate were wrong, the sample would be a noise burst at some other pitch and the
// user's report ("our synthesized noise doesn't match the pitch of the NES noise pitch") would stand.
void noiseCodeTests() {
  std::printf(" noise code voices\n");
  const double cpu = akseq::codec::nes::kNesCpuHz;
  const auto fast = akseq::codec::nes::synthesizeNesNoiseCode(4, kSampleRate, 69, 24000, false);
  const auto slow = akseq::codec::nes::synthesizeNesNoiseCode(15, kSampleRate, 69, 24000, false);
  check(!fast.looped && fast.loopStartSample == -1, "a noise voice is a one-shot");
  checkEq(static_cast<long long>(fast.pcm.size()),
          static_cast<long long>(std::ceil(kSampleRate * 0.12)), "the burst is 120 ms at the bank's rate");
  int fastPeak = 0;
  for (const std::int16_t value : fast.pcm) fastPeak = std::max(fastPeak, std::abs(static_cast<int>(value)));
  checkEq(fastPeak, 24000, "and it reaches its amplitude");

  // Code 15 is 219.9 Hz, so one LFSR step is ~200.6 samples: the runs are long enough to measure exactly.
  const double slowHz = cpu / (2.0 * (4068.0 + 1.0));
  const double slowStep = kSampleRate / slowHz;
  std::size_t runs = 0;
  std::size_t firstRun = 0;
  for (std::size_t i = 1; i < slow.pcm.size(); ++i) {
    if (slow.pcm[i] != slow.pcm[i - 1]) {
      if (runs == 0) firstRun = i;
      ++runs;
    }
  }
  std::printf("    code 15: %.1f Hz -> one step is %.1f samples; first run %zu, %zu runs in 120 ms\n",
              slowHz, slowStep, firstRun, runs);
  checkNear(static_cast<double>(firstRun), slowStep, 1.0,
            "the first level run IS one LFSR step at the 2A03's own rate");
  // A 26-STEP WINDOW IS NOT REPRESENTATIVE, and that is measured rather than assumed: from seed 1 this
  // sequence opens with ten zeros, so code 15's 120 ms holds only a couple of level changes. The rate's
  // STATISTICS are therefore taken on the bright code, where 120 ms holds ~1650 steps and a maximal
  // 15-bit LFSR changes level on about 43% of them (checked against the sequence in isolation).
  const double fastHz = cpu / (2.0 * (64.0 + 1.0));  // code 4's period is 64 cycles, not 4
  std::size_t fastChanges = 0;
  for (std::size_t i = 1; i < fast.pcm.size(); ++i) {
    if (fast.pcm[i] != fast.pcm[i - 1]) ++fastChanges;
  }
  const double fastSteps = fastHz * 0.12;
  std::printf("    code  4: %.1f Hz -> %.0f steps in 120 ms, %zu level changes\n", fastHz, fastSteps,
              fastChanges);
  checkNear(static_cast<double>(fastChanges), fastSteps / 2.0, fastSteps * 0.3,
            "the level changes track the step rate (a maximal LFSR changes on about half of them)");

  // The periodic mode is a different sequence from the white one at the same rate.
  const auto periodic = akseq::codec::nes::synthesizeNesNoiseCode(15, kSampleRate, 69, 24000, true);
  check(periodic.pcm != slow.pcm, "the 93-step periodic tap is a different sequence from white");
}

// THE NOISE CODE VOICES IN THE BANK. The generator test proves a sample carries the 2A03's rate; this
// proves the sequence can REACH it: a code's program number must resolve to that code's articulation, and
// the periodic rows (which the FF3 table selects for octaves 2-3, though none of the songs sampled so far
// use them) must resolve to their own voice rather than to the white one.
void noiseVoiceTests() {
  std::printf(" noise voices in the bank\n");
  namespace nes = akseq::codec::nes;
  const std::array<nes::NesBankVoiceSpec, 3> specs = {{
      {nes::NesVoiceKind::NoisePlaceholder, "noise", 253, 69},
      {nes::NesVoiceKind::NoiseCode, "noise4", 4, 28},
      {nes::NesVoiceKind::NoiseCodePeriodic, "noiseP4", 4, 28},
  }};
  const auto bank = nes::buildNesBank(specs, kSampleRate, 0x1000);
  checkEq(static_cast<long long>(bank.voices.size()), 3, "the bank holds the placeholder and two code voices");
  const auto akao = nes::buildNesBankForImport(bank);
  checkEq(akao->programMap[nes::nesProgramNumber(nes::NesVoiceIndex::Noise, 4)], 1,
          "a white code's program resolves to its own articulation");
  checkEq(akao->programMap[nes::nesProgramNumber(nes::NesVoiceIndex::NoisePeriodic, 4)], 2,
          "and the periodic row's to ITS own, not the white one");
  checkEq(akao->programMap[nes::nesProgramNumber(nes::NesVoiceIndex::Noise, 0)], 0,
          "untouched slots still name the placeholder");
  check(bank.voices[1].pcmSamples > 0 && bank.voices[2].pcmSamples > 0,
        "both code voices carry samples");
}

// =============================================================================
// THE HIGHER-ROOTED COPIES — docs/60. A one-sample driver clips its pitch register above 4x unity, so a
// note above the articulation's +24 semitones pins and sounds flat. The bank carries the same waveform an
// octave and two octaves up, and the sequence selects it with an `0xA1 ProgramChange` (nes_to_akao.h).
// This test pins the BANK half of that contract:
//
//   1. the copy's content is EXACTLY 2^k x the base's (the decimation is what makes a boundary crossing
//      pitch-continuous, so a copy synthesized from a rounded period would be the wrong design);
//   2. its unity key moves up 12 per octave and its tuning is corrected against the doubled frequency;
//   3. it is LOOPED on the block grid, so the SPU plays the copy's pitch and not its padding;
//   4. the program numbers resolve in the bank's map, and the base voice's own slots are NOT taken over;
//   5. the registry's ceilings and choices cover the whole range the three ROMs measure (docs/60 §2:
//      pulses to 106, triangle to 86) and say honestly when a key is above every copy.
void highCopyTests() {
  std::printf(" high-rooted copies (docs/60)\n");
  namespace nes = akseq::codec::nes;

  // ---- 1/2. THE GENERATION, MEASURED ON ONE PULSE CYCLE ----
  const auto base = synthesizeNesPulse(NesPulseDuty::Duty50, 428, kSampleRate, 60);
  const auto up1 = nes::nesOctaveCopyOf(base, 1);
  const auto up2 = nes::nesOctaveCopyOf(base, 2);
  checkEq(up1.unityKey, base.unityKey + 12, "the +1 copy's unity key is an octave above the base's");
  checkEq(up2.unityKey, base.unityKey + 24, "and the +2 copy's is two octaves above");
  checkNear(up1.hz, base.hz * 2.0, 1e-9, "the +1 copy's content frequency is EXACTLY double the base's");
  checkNear(up2.hz, base.hz * 4.0, 1e-9, "and the +2 copy's exactly quadruple");
  checkNear(static_cast<double>(up1.pcm.size()),
            static_cast<double>(base.pcm.size()) / 2.0, 1.0,
            "the +1 copy is the base cycle decimated to half its samples");
  checkNear(static_cast<double>(up2.pcm.size()),
            static_cast<double>(base.pcm.size()) / 4.0, 1.0,
            "and the +2 copy to a quarter");
  // THE PITCH-CONTINUITY IDENTITY, stated as a cent error on the SOUNDING pitch at a key both play: the
  // copy doubles the content AND raises the root by twelve, so the two cancel exactly.
  {
    const double baseSound = base.hz * std::pow(2.0, (84.0 - base.unityKey) / 12.0);
    const double copySound = up1.hz * std::pow(2.0, (84.0 - up1.unityKey) / 12.0);
    const double cents = 1200.0 * std::log2(copySound / baseSound);
    checkNear(cents, 0.0, 1e-6, "a copy sounds at the SAME pitch as the base at the same key");
  }
  // AND THE TUNING FIELD STILL CANCELS THE CYCLE'S OWN QUANTISATION, for the copy as for the base.
  checkNear(nesSampleTuningCents(up1, up1.unityKey) - static_cast<double>(up1.fineTuneCents), 0.0, 0.5,
            "the +1 copy's fine tune cancels its cycle-length quantisation (within half a cent)");
  checkNear(nesSampleTuningCents(up2, up2.unityKey) - static_cast<double>(up2.fineTuneCents), 0.0, 0.5,
            "the +2 copy's too");

  // ---- 3. THE PLACED BANK ----
  // The shipped import's 39 base voices plus the ten copies; the copies must appear AFTER the base ones
  // so every articulation index the importer already wrote stays put.
  std::vector<NesBankVoiceSpec> specs = nes::nesImportVoiceSpecs();
  checkEq(static_cast<long long>(specs.size()), 39, "the faithful bank is 39 base voices");
  const int appended = nes::appendNesHighVoiceCopies(specs);
  checkEq(appended, 10, "the single-sample target appends ten copies (five voices x two octaves)");
  checkEq(static_cast<long long>(specs.size()), 49, "49 voices in the copied bank");
  checkEq(static_cast<long long>(specs[0].program), -1, "the base voices keep no explicit program slot");
  checkEq(static_cast<long long>(specs[39].octaveCopy), 1, "the +1 copies start at index 39");
  checkEq(static_cast<long long>(specs[39].program), nes::kNesHighProgramBase, "the first copy's program is the block's base");
  checkEq(static_cast<long long>(specs[43].program), nes::kNesHighProgramBase + 4,
          "and the fifth voice's +1 copy takes the last +1 program");
  checkEq(static_cast<long long>(specs[44].octaveCopy), 2, "the +2 copies start at index 44");
  checkEq(static_cast<long long>(specs[44].program), nes::kNesHighProgramBase + nes::kNesHighProgramOctaveStep,
          "the +2 block starts one octave-step up");
  checkEq(static_cast<long long>(specs[48].program), nes::kNesHighProgramBase + nes::kNesHighProgramCount - 1,
          "and its last voice's program is the scheme's last");

  const auto bank = nes::buildNesBank(specs, kSampleRate, 0x1000);
  checkEq(static_cast<long long>(bank.voices.size()), 49,
          "the built bank holds every base voice and every copy");
  for (std::size_t i = 39; i < bank.voices.size(); ++i) {
    const auto& voice = bank.voices[i];
    checkEq(voice.program, specs[i].program, "each copy carries its explicit program into the bank");
    check(voice.looped, "a copy is a looped cycle, like its base");
    checkEq(static_cast<long long>((voice.spuLoop - voice.spuStart) % 16), 0,
            "and its loop lands on a whole 16-byte SPU block, so the copy's pitch is the copy's own");
  }
  const auto akao = nes::buildNesBankForImport(bank);
  checkEq(static_cast<long long>(akao->articulationForProgram(nes::kNesHighProgramBase)), 39,
          "the +1 program of the first voice resolves to the +1 articulation");
  checkEq(static_cast<long long>(akao->articulationForProgram(nes::kNesHighProgramBase + 4)), 43,
          "and the fifth voice's +1 program to its own copy");
  checkEq(static_cast<long long>(akao->articulationForProgram(
                     nes::kNesHighProgramBase + nes::kNesHighProgramOctaveStep)), 44, "the +2 block resolves to the +2 articulations");
  checkEq(static_cast<long long>(akao->articulationForProgram(nesProgramNumber(NesVoiceIndex::Pulse12, 0))), 0,
          "the base voice's own sixteen programs still name the BASE, not the copy");
  checkEq(static_cast<long long>(akao->articulationForProgram(nesProgramNumber(NesVoiceIndex::Kick, 0))), 38,
          "the kick's used program still names the kick");
  // THE REGISTER, END TO END: at key 84 the base is already clipped (0x3FFF instead of 0x4000) while the
  // copy plays well inside its range; the SOUNDING pitches must agree within the register's own rounding.
  // The sounding frequency is the REALIZED content (the cycle's own rate, `sampleRate / samples`) times
  // the register, because that is what the SPU multiplies. `NesBankVoice::hz` is the intended law
  // frequency the fine tune corrects TO, so multiplying that by the fine-corrected register would count
  // the correction twice.
  {
    const std::uint16_t basePitch = akao->pitchFor(84, 0, static_cast<unsigned>(kSampleRate));
    const std::uint16_t copyPitch = akao->pitchFor(84, 39, static_cast<unsigned>(kSampleRate));
    const double baseRealized = kSampleRate / static_cast<double>(base.pcm.size());
    const double copyRealized = kSampleRate / static_cast<double>(up1.pcm.size());
    const double baseSound = baseRealized * static_cast<double>(basePitch) / 4096.0;
    const double copySound = copyRealized * static_cast<double>(copyPitch) / 4096.0;
    const double cents = 1200.0 * std::log2(copySound / baseSound);
    std::printf("    key 84: base 0x%04X (%.2f Hz), +1 copy 0x%04X (%.2f Hz) -> %+.2f cents\n", basePitch,
                baseSound, copyPitch, copySound, cents);
    checkNear(cents, 0.0, 1.0,
              "at the base's ceiling the copy sounds the same pitch (within the register's rounding)");
  }

  // ---- 4. THE REGISTRY THE CODEC CONSUMES ----
  const NesBankVoiceSpec baseOnly[] = {
      {NesVoiceKind::Pulse12, "pulse12", 428, 60},
      {NesVoiceKind::Triangle, "triangle", 428, 60},
  };
  std::vector<NesBankVoiceSpec> twoVoiceSpecs(std::begin(baseOnly), std::end(baseOnly));
  nes::appendNesHighVoiceCopies(twoVoiceSpecs);
  const auto high = nes::nesHighProgramsForSpecs(twoVoiceSpecs);
  checkEq(static_cast<long long>(high.baseCeiling[0]), 84, "a pulse rooted at key 60 reaches key 84");
  checkEq(static_cast<long long>(high.baseCeiling[4]), 72, "a triangle rooted at 48 reaches key 72");
  checkEq(static_cast<long long>(high.copies[0].size()), 2, "the pulse has two copies");
  checkEq(static_cast<long long>(high.copies[0][0].program), nes::kNesHighProgramBase, "the +1 copy is first (ascending reach)");
  checkEq(static_cast<long long>(high.copies[0][0].lastKey), 96, "and reaches key 96");
  checkEq(static_cast<long long>(high.copies[0][1].lastKey), 108, "the +2 copy reaches key 108, past the ROMs' top note");
  checkEq(static_cast<long long>(high.copies[4][0].lastKey), 84, "the triangle's +1 copy reaches key 84");
  checkEq(static_cast<long long>(high.copies[4][1].lastKey), 96, "and its +2 copy key 96 (the ROMs top out at 86)");
  // THE CHOICE, for every boundary the ROM census found.
  const auto choice = [&high](int voice, int key) { return nes::nesHighChoiceForKey(high, voice, key); };
  checkEq(static_cast<long long>(choice(0, 84).program), -1, "a note at the pulse ceiling needs no copy");
  checkEq(static_cast<long long>(choice(0, 85).program), nes::kNesHighProgramBase, "one key above it takes the +1 copy");
  checkEq(static_cast<long long>(choice(0, 96).program), nes::kNesHighProgramBase, "the +1 copy covers up to key 96");
  checkEq(static_cast<long long>(choice(0, 97).program), nes::kNesHighProgramBase + nes::kNesHighProgramOctaveStep,
          "and key 97 takes the +2");
  checkEq(static_cast<long long>(choice(0, 106).program), nes::kNesHighProgramBase + nes::kNesHighProgramOctaveStep,
          "FF3's highest pulse note (key 106) is covered");
  check(choice(0, 109).program >= 0,
          "a key above every copy still returns the highest copy");
  check(choice(0, 109).aboveAllCopies, "and says it is above every copy, so the codec can tally it");
  checkEq(static_cast<long long>(choice(4, 72).program), -1, "a triangle note at its ceiling needs no copy");
  checkEq(static_cast<long long>(choice(4, 73).program), nes::kNesHighProgramBase + 4, "one above takes the triangle's +1");
  checkEq(static_cast<long long>(choice(4, 85).program), nes::kNesHighProgramBase + 4 + nes::kNesHighProgramOctaveStep,
          "a triangle note above 84 takes the +2 copy (FF3 reaches 86)");
  checkEq(static_cast<long long>(choice(5, 106).program), -1, "the noise voice has no copies, so nothing is folded there");
  checkEq(static_cast<long long>(choice(0, 40).program), -1, "and a low pulse note is left on its own program");
}

int main() {
  noiseVoiceTests();
  noiseCodeTests();
  std::printf("nes_bank: NES (2A03) sample-bank synthesis\n");
  tableTests();
  lawTests();
  waveformTests();
  tuningTests();
  kickTests();
  loopLengthTests();
  bankTests();
  highCopyTests();
  std::printf("nes_bank: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
