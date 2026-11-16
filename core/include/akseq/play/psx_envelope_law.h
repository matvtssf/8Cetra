// Akao Sequencer — the PSX envelope in physical units (docs/156 §156.6 increment 2).
//
// The hub needs ADSR in SECONDS, not in the AKAO rate operands: `attackSeconds`, `decaySeconds`,
// `sustainLevel` 0..1 and `releaseSeconds`. This module derives them from the SHIPPING SPU envelope model
// (`chip::spu::Envelope`, the same code the Player runs), so a conversion can state what the source actually
// sounded like without a second, disagreeing law:
//
//   * attack: computed analytically from the Ramp equations (`cycles`, `step`, and the exponential-increase
//     quartering above 0x6000). The slowest legal rate has a ~1M-sample update interval, so simulating it
//     would take minutes; the closed form is exact for the model and is checked against a brute-force
//     simulation in the test for every rate whose interval is small enough to run.
//   * decay and release: simulated sample-by-sample, because their exponential decrement depends on the
//     running level. Both are bounded (their shift fields are 4/5-bit), and a 120 s cap turns a pathological
//     register into a named `*BeyondCap` flag rather than a hang.
//
// WHAT THIS IS NOT. It is not a new hardware oracle: it measures the model the app already trusts, whose
// uncertainties are documented in chip/spu_adsr.h (U-1..U-5). The H2 schedule's hardware sweep (dossier O-2)
// remains the step that would replace it; this module is the honest projection of what playback does today.

#ifndef AKSEQ_PLAY_PSX_ENVELOPE_LAW_H
#define AKSEQ_PLAY_PSX_ENVELOPE_LAW_H

#include "akseq/chip/spu_adsr.h"

#include <array>
#include <cstdint>

namespace akseq::play {

struct PsxEnvelopeTimes {
  double sampleRateHz = 44100.0;
  double attackSeconds = 0.0;  // key-on to full level; meaningless when `attackHolds`
  bool attackHolds = false;    // the attack rate is the all-bits-set "never ticks" case (level stays 0)
  double decaySeconds = 0.0;   // full level to the sustain level (0 when the sustain level is above maximum)
  bool decayBeyondCap = false; // 120 s cap reached (a pathological rate; the value is the cap)
  double sustainLevel = 0.0;   // 0..1, from `sustainLevelOf(fields[2])` clamped to the maximum
  double sustainDecaySeconds = 0.0; // >0 when the sustain phase itself decreases to silence (S-DSP SR > 0 / PSX sustain decrease)
  double releaseSeconds = 0.0; // release from the sustain level to silence; meaningless when `releaseHolds`
  bool releaseHolds = false;   // the release rate never ticks
  bool releaseBeyondCap = false;
};

// `adsrFields` is the eight-byte AKAO encoding (`play::adsrFromFields` / `Instrument::regions`).
[[nodiscard]] PsxEnvelopeTimes measurePsxEnvelope(const std::array<std::uint8_t, 8>& adsrFields,
                                                  double sampleRateHz = 44100.0);

// The same measurement from a decoded SPU register (an articulation's own `adsr`).
[[nodiscard]] PsxEnvelopeTimes measurePsxEnvelope(const chip::spu::EnvelopeRegister& reg,
                                                  double sampleRateHz = 44100.0);

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_PSX_ENVELOPE_LAW_H
