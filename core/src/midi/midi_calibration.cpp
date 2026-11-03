// Akao Sequencer — calibration laws for the MIDI import (docs/153 §153.4).
//
// Pure arithmetic: source units -> physical units -> target operands. Every constant here is either a
// documented law (the 39-step AKAO LFO clock, the 9.375-cent 0xD8 grid, GM's default ranges) or a
// parameter of the target's capability row. No guessing: a law that is not derivable answers the
// documented "not derivable" value and the caller offers the baked form.

#include "akseq/midi/midi_calibration.h"

#include "akseq/play/lfo_forms.h"

#include <algorithm>
#include <cmath>

namespace akseq::midi {
namespace {

// The AKAO rate law's clock: hz = (rateHzAtCode1 * 39) / (code * shapeLoopLength). The 39 is the
// measured driver tick count in one LFO code (player.cpp `lfoRateHzForCode`, docs/32 §3).
constexpr double kAkaoRateClockTicks = 39.0;

// The largest |operand| a signed byte can carry (0xD8 family).
constexpr int kTuningOperandMin = -128;
constexpr int kTuningOperandMax = 127;

double shapeLoopLength(const config::LfoLaw& law, int shape) noexcept {
  if (law.formCount <= 0) return 0.0;
  const play::LfoForm* form = play::lfoForm(static_cast<unsigned>(shape));
  if (form == nullptr) return 0.0;
  if (form->count <= 3 + form->loopStart) return 0.0;
  return static_cast<double>(form->count - 3 - form->loopStart);
}

}  // namespace

double bendValueToCents(int bend14, double bendSemitones) noexcept {
  const int clampedValue = std::clamp(bend14, 0, 16383);
  const double normalized = (static_cast<double>(clampedValue) - 8192.0) / 8192.0;
  return normalized * std::max(bendSemitones, 0.0) * 100.0;
}

double modulationCcToCents(int cc1, double modulationDepthCents) noexcept {
  const int clamped = std::clamp(cc1, 0, 127);
  return (static_cast<double>(clamped) / 127.0) * std::max(modulationDepthCents, 0.0);
}

int targetVibratoDepthOperand(double depthCentsPp, const config::LfoLaw& law, bool* clamped) noexcept {
  if (clamped != nullptr) *clamped = false;
  if (law.centsPerDepthUnit <= 0.0 || law.depthMax <= 0) return 0;  // no honest cents law for this row
  const double requested = std::max(depthCentsPp, 0.0);
  const double smallRangeMax = law.centsPerDepthUnit * static_cast<double>(law.depthMax);
  if (law.bit7SelectsLargeRange && law.largeRangeCentsPerDepthUnit > 0.0 && requested > smallRangeMax) {
    int units = static_cast<int>(std::lround(requested / law.largeRangeCentsPerDepthUnit));
    if (units > law.depthMax) {
      units = law.depthMax;
      if (clamped != nullptr) *clamped = true;
    }
    return 0x80 | (units & 0x7F);
  }
  int units = static_cast<int>(std::lround(requested / law.centsPerDepthUnit));
  if (units > law.depthMax) {
    units = law.depthMax;
    if (clamped != nullptr) *clamped = true;
  }
  return std::clamp(units, 0, law.depthMax);
}

int targetVibratoRateCode(double hz, const config::LfoLaw& law, int shape) noexcept {
  if (!law.akaoRateLaw || law.rateHzAtCode1 <= 0.0 || hz <= 0.0) return -1;
  const double loopLength = shapeLoopLength(law, shape);
  if (loopLength <= 0.0) return -1;
  const double code = (law.rateHzAtCode1 * kAkaoRateClockTicks) / (hz * loopLength);
  if (!std::isfinite(code) || code < 0.5) return 1;  // faster than the grid holds -> the fastest code
  if (code > 255.0) return 255;                      // slower than the grid holds -> the slowest code
  return std::clamp(static_cast<int>(std::lround(code)), 1, 255);
}

int targetVibratoDelayTicks(int ticks, int delayMaxTicks) noexcept {
  if (delayMaxTicks <= 0) return 0;
  return std::clamp(ticks, 0, delayMaxTicks);
}

TargetPitchSlide targetPitchSlide(double totalCents, int minStep, int maxStep) noexcept {
  TargetPitchSlide result;
  const double semitones = totalCents / 100.0;
  long rounded = static_cast<long>(std::lround(semitones));
  const int low = std::clamp(minStep, -128, 127);
  const int high = std::clamp(maxStep, -128, 127);
  rounded = std::clamp<long>(rounded, low, high);
  result.semitones = static_cast<int>(rounded);
  result.residualCents = totalCents - static_cast<double>(result.semitones) * 100.0;
  return result;
}

int targetTuningResidualOperand(double cents,
                                const config::TargetEffectCapabilities& capabilities) noexcept {
  if (capabilities.tuningCentsPerUnit <= 0.0) return 0;
  const double raw = cents / capabilities.tuningCentsPerUnit;
  const long rounded = static_cast<long>(std::lround(raw));
  const long maxByGrid =
      static_cast<long>(std::floor(capabilities.tuningCentsMax / capabilities.tuningCentsPerUnit));
  const long limitLow = std::max<long>(kTuningOperandMin, -maxByGrid);
  const long limitHigh = std::min<long>(kTuningOperandMax, maxByGrid);
  return static_cast<int>(std::clamp<long>(rounded, limitLow, limitHigh));
}

double targetTuningResidualCents(int operand,
                                 const config::TargetEffectCapabilities& capabilities) noexcept {
  return static_cast<double>(operand) * capabilities.tuningCentsPerUnit;
}

}  // namespace akseq::midi
