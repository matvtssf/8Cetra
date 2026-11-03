// Akao Sequencer — SOURCE -> PHYSICAL -> TARGET calibration for MIDI import (docs/151 §151.4).
//
// WHY THIS IS A MODULE. "Use the driver's native vibrato" is only honest if the importer can say what
// pitch excursion the file asked for and what operand produces it on the chosen target. Three different
// units are involved and none of them may be skipped:
//
//   * the SOURCE's own units — a pitch-bend value is meaningless without the file's RPN 0 range, and a
//     CC 1 value is meaningless without its RPN 5 modulation depth range (GM defaults 2 semitones and
//     50 cents, but files set their own);
//   * PHYSICAL units — cents peak-to-peak, Hz, ticks/seconds. These are the only values that can be
//     compared between the source and the target;
//   * the TARGET's operand units — a PlayStation `0xB5` depth is ~1.0175 cents p-p per unit, an FF6
//     `$C9` depth is ~0.783 cents p-p, an IT `Hxy` depth is 4 units of 1/64 semitone. The capability
//     table (config/target_effects.h) carries each row's law.
//
// The functions here are pure and deterministic; they never read a file or mutate a sequence, so the
// modal can show the derived operand BEFORE the user commits, and the converter can emit exactly the
// value the modal displayed. A law this build has not measured answers -1 / false rather than a guess:
// the modal then says "target law not derivable" and offers the baked form instead.
//
// NOT IN SCOPE YET: GM2 NRPN 0x0108/0x010A conversion to Hz/seconds. The analysis reads those values
// (they are vendor-defined curves, not a linear map) and the modal shows them; the conversion lands with
// the vibrato round (M2) once the curves are pinned from the GM2 documents.

#ifndef AKSEQ_MIDI_MIDI_CALIBRATION_H
#define AKSEQ_MIDI_MIDI_CALIBRATION_H

#include "akseq/config/target_effects.h"

#include <cstdint>

namespace akseq::midi {

// The file's own calibration for one channel, in the SOURCE's declared units. Defaults are the GM1
// defaults, and the `*Set` flags say whether the file overrode them — the modal shows "12 st (file)"
// versus "2 st (GM default)" from those flags.
struct MidiSourceCalibration {
  double bendSemitones = 2.0;          // RPN 0
  double modulationDepthCents = 50.0;  // RPN 5
  double fineTuneCents = 0.0;          // RPN 1
  int coarseTuneSemitones = 0;         // RPN 2
  double vibratoRateValue = -1.0;      // GM2 NRPN 0x0108 raw 14-bit value, -1 = not set
  double vibratoDepthValue = -1.0;     // GM2 NRPN 0x0109
  double vibratoDelayValue = -1.0;     // GM2 NRPN 0x010A
  bool bendSet = false;
  bool modulationDepthSet = false;
  bool fineTuneSet = false;
  bool coarseTuneSet = false;
  bool vibratoRateSet = false;
  bool vibratoDepthSet = false;
  bool vibratoDelaySet = false;
};

// A 14-bit pitch-bend value as cents, using the channel's own RPN 0 range. 8192 is centre.
[[nodiscard]] double bendValueToCents(int bend14, double bendSemitones) noexcept;

// CC 1 (0..127) as a peak modulation depth in cents, scaled by RPN 5. CC 0 is no modulation and CC 127
// is the full declared range.
[[nodiscard]] double modulationCcToCents(int cc1, double modulationDepthCents) noexcept;

// The TARGET's vibrato operand, encoded the way an arm/depth event carries it:
//   * depth below the range bit: `round(centsPp / centsPerDepthUnit)`, clamped to `depthMax`;
//   * when the law's bit 7 selects a large range and the requested excursion needs it, bit 7 is set and
//     the low bits are the depth in the large range's units.
// Returns 0 and leaves `clamped` false for a law that declares no cents-per-unit (FF4's unipolar
// absolute register, or an unknown target): there is no honest derivation then.
[[nodiscard]] int targetVibratoDepthOperand(double depthCentsPp, const config::LfoLaw& law,
                                            bool* clamped = nullptr) noexcept;

// The target's LFO rate code for a frequency in Hz on a given shape. Uses the row's rate law
// (`hz = rateHzAtCode1 * 39 / (code * shapeLoopLength)`), the same law the Player applies. Returns -1
// when the row carries no usable rate law; 0 is a legal code on some drivers but here 0 means "not
// derivable", so the smallest valid code returned is 1.
[[nodiscard]] int targetVibratoRateCode(double hz, const config::LfoLaw& law, int shape) noexcept;

// Clamp a delay in ticks to the target's operand.
[[nodiscard]] int targetVibratoDelayTicks(int ticks, int delayMaxTicks) noexcept;

// One pitch-slide gesture in the model's units: 0xA4 steps in whole semitones (signed 8-bit) plus the
// absolute 0xD8 residual. `totalCents` is the physical gesture size (signed).
struct TargetPitchSlide {
  int semitones = 0;
  double residualCents = 0.0;
};
[[nodiscard]] TargetPitchSlide targetPitchSlide(double totalCents, int minStep, int maxStep) noexcept;

// The 0xD8 residual operand for a cents offset, on the target's own grid. Returns 0 when the target has
// no standing-pitch command (the caller must then bake the residual into the note or report the loss).
[[nodiscard]] int targetTuningResidualOperand(double cents,
                                             const config::TargetEffectCapabilities& capabilities) noexcept;

// A cents offset on the target's grid, as the cents the operand actually produces (for a report line:
// "asked 100 c, wrote 103.1 c"). Meaningless when the operand is unsupported.
[[nodiscard]] double targetTuningResidualCents(int operand,
                                               const config::TargetEffectCapabilities& capabilities) noexcept;

}  // namespace akseq::midi

#endif  // AKSEQ_MIDI_MIDI_CALIBRATION_H
