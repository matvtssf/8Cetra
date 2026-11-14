// Akao Sequencer — the Lufia (Neverland SPC700) document -> neutral hub projection (docs/189 189.10.2).
//
// WHY THIS IS ITS OWN ADAPTER. A Lufia `Sequence` carries the Neverland driver's OWN stream bytes: several values that
// are loop/volume commands to an AKAO reader are ordinary SHORT NOTES here (`edit/loop_regions.cpp`,
// `edit/volume_lane.cpp`, `edit/slur_spans.cpp` all carry that warning). Walking it with the AKAO adapter would produce a
// confident, wrong score, so this adapter reads the CANONICAL event categories the Lufia decoder already assigns and the
// lane walk that already knows the dialect (`edit::effectLanes`' Lufia branch).
//
// WHAT IT CARRIES: notes (tick/key/duration from the canonical events), programs (through the SAME Lufia bank the player
// uses, so the plan and the audio agree), tempo (the bridge's own `lufiaTempoPeriodFor` law), the level lanes the editor
// shows (Expression from `$F1`, Pan from `$F2`, the per-track echo send), the ENVELOPE LANE reconstructed from the
// driver's own ADSR1/ADSR2 register bytes plus the `$FF` ADSR commands (S-DSP fields, simulated to seconds through
// `chip::SdspEnvelope`), the S-DSP echo state the decoder captured, and the playlist loop when the caller states it.
//
// WHAT IT NAMES AS NOT CARRIED (never silently dropped): the `$F6` detune law as a level lane, Lufia II's vibrato/
// tremolo LFO lanes (no measured inverse into the hub's lane units here), L1's documented-buggy `$0D`/`$0E` ADSR
// commands, GAIN-mode instrument envelopes (a different hardware law), and every `$FF`-family command the bridge drops.
#pragma once

#include "akseq/hub/hub_score.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::play {
struct AkaoBank;
}

namespace akseq::hub {

struct LufiaProjectionOptions {
  std::string sourceName;
  std::string sourceContainer;
  std::string decodedAt;
  // "lufia1" / "lufia2": the driver revision, because their `$FF` ADSR sub-opcodes differ (L1 `0B..0E` with the two
  // documented-buggy handlers, L2 `08..0B` fixed).
  std::string driverId;
  bool nativeAnchor = true;
  std::optional<std::int32_t> loopStartTick;
  std::optional<std::int32_t> loopEndTick;
  HubLoopKind loopKind = HubLoopKind::None;
  int loopExecutions = 1;
};

struct LufiaProjectionResult {
  HubScore score;
  std::vector<std::string> report;
  bool projected = false;
  std::string reason;
};

[[nodiscard]] LufiaProjectionResult projectLufiaSequence(const codec::akao::Sequence& sequence,
                                                         const play::AkaoBank* bank,
                                                         const LufiaProjectionOptions& options);

}  // namespace akseq::hub
