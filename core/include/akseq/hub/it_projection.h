// Akao Sequencer — Impulse Tracker import -> neutral hub projection (docs/156 increment 10, the H2d seed).
//
// `.it` is already imported into the canonical model by codec/it (it_import.h), including its own PSX-ADPCM
// bank, instrument model, per-note VELOCITY side table and a counted statistics/diagnostics record. This
// adapter projects that result into the hub:
//
//   * notes/timing/loop through the shared AKAO-model walk;
//   * the per-note velocity side table becomes the hub's 0..1 note velocities (IT is one of the two sources
//     that really carry velocity, so it must not arrive at the default 1.0);
//   * the bank becomes instrument/sample identities;
//   * the import's stats and diagnostics are reported — every dropped class the IT importer named stays named.
//
// It adds no import/export behaviour. H3e's structure projection (voice-budget/track-ceiling cases against a
// target) consumes this score later; the raw counts are reported here so that step has real inputs.

#ifndef AKSEQ_HUB_IT_PROJECTION_H
#define AKSEQ_HUB_IT_PROJECTION_H

#include "akseq/hub/hub_score.h"

#include <string>
#include <vector>

namespace akseq::codec::it {
struct ItImport;
}

namespace akseq::hub {

struct ItProjectionOptions {
  std::string sourceContainer;  // the .it path, provenance only
  std::string decodedAt;        // caller-supplied so the projection stays deterministic
};

struct ItProjectionResult {
  HubScore score;
  std::vector<std::string> report;
};

[[nodiscard]] ItProjectionResult projectItImport(const codec::it::ItImport& imported,
                                                 const ItProjectionOptions& options = {});

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_IT_PROJECTION_H
