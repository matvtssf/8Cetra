// Akao Sequencer — hub ADSR-seconds -> target envelope projection (docs/156 increment 8, the H3c seed).
//
// The hub carries an envelope in PHYSICAL units (attack/decay/release seconds, sustain 0..1), measured from the
// source through the shipping SPU model (play/psx_envelope_law). A PlayStation-family target takes the AKAO
// eight-field ADSR form, which is what this module inverts: it searches the target's own field grid for the
// combination whose measured times are closest to the hub lane's, and returns the residual error for every
// segment so the report can be honest about quantization instead of implying an exact translation.
//
// WHAT IT IS NOT. It is not the SNES/IT envelope mapping: those drivers have different rate laws (and GAIN
// envelopes), which the H3c increment's docs/90-matrix step owns; `projectEnvelopeToTarget` refuses them by
// name rather than guessing. It is also not a sustain-rate mapping: the hub lane has no sustain-rate field
// (a source that decreases its sustain is baked by the importer), so the projected field keeps rate 0.

#ifndef AKSEQ_HUB_ENVELOPE_PROJECTION_H
#define AKSEQ_HUB_ENVELOPE_PROJECTION_H

#include "akseq/hub/hub_score.h"
#include "akseq/play/psx_envelope_law.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace akseq::hub {

struct PsxEnvelopeProjection {
  // The eight AKAO ADSR fields the target writer consumes, in the model's own order:
  // attackRate, decayRate, sustainLevel, sustainRate, releaseRate, attackMode, sustainMode, releaseMode.
  std::array<std::uint8_t, 8> fields{};
  // What those fields MEASURE as through the shipping model (not what was asked for): the report prints this.
  play::PsxEnvelopeTimes measured;
  // |measured - requested| per segment, in seconds; 0 means the grid hit the requested time exactly.
  double attackErrorSeconds = 0.0;
  double decayErrorSeconds = 0.0;
  double releaseErrorSeconds = 0.0;
  double sustainLevelError = 0.0;
};

// True for the drivers whose envelope is the PlayStation SPU form this module can invert.
[[nodiscard]] bool isPsxEnvelopeTarget(std::string_view targetDriverId) noexcept;

// Invert one hub envelope lane for a PlayStation-family target. `reason` gets one sentence when nullopt is
// returned (a non-PSX target, or a lane value the format cannot express).
[[nodiscard]] std::optional<PsxEnvelopeProjection> projectEnvelopeToPsx(
    const HubAdsrLane& lane, std::string* reason = nullptr);

// Dispatched form: only the PSX family is projected today; every other target returns nullopt with the reason.
[[nodiscard]] std::optional<PsxEnvelopeProjection> projectEnvelopeToTarget(
    const HubAdsrLane& lane, std::string_view targetDriverId, std::string* reason = nullptr);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_ENVELOPE_PROJECTION_H
