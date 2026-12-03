// Akao Sequencer — SNES (FF4/FF5/FF6/CT/RD) projection into the neutral hub (docs/156 increment 5).
//
// The H2b adapter: the same decoded AKAO model the SNES family already produces (its own driver's opcodes
// classified into the canonical categories) plus the SNES bank rows are projected into the hub. The SNES-only
// material is carried where the schema has a home for it: the S-DSP echo state is a per-song physical lane,
// and BRR sample identities keep their original encoding/rate. Everything the adapter cannot map yet is named
// in the report (driver pitch-slide trajectories, driver expression decays, control/effect lanes, per-row
// sample extents).

#ifndef AKSEQ_HUB_SNES_PROJECTION_H
#define AKSEQ_HUB_SNES_PROJECTION_H

#include "akseq/hub/hub_score.h"

#include <string>
#include <vector>

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::play {
struct AkaoBank;
}

namespace akseq::edit {
class NoteVelocities;
}

namespace akseq::hub {

struct SnesProjectionOptions {
  std::string sourceDriver;     // "ff4", "ff5", "ff6", "ct", "rd", ...
  std::string sourceName;
  std::string sourceContainer;
  std::string decodedAt;        // ISO-8601, caller-supplied so the projection stays deterministic
  bool nativeAnchor = true;
  // See PsxProjectionOptions::velocities: the same side table, carried by the same AKAO-model walk.
  const akseq::edit::NoteVelocities* velocities = nullptr;
};

struct SnesProjectionResult {
  HubScore score;
  std::vector<std::string> report;
};

[[nodiscard]] SnesProjectionResult projectSnesSequence(const codec::akao::Sequence& sequence,
                                                       const play::AkaoBank* bank,
                                                       const SnesProjectionOptions& options = {});

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_SNES_PROJECTION_H
