// Akao Sequencer — the AKAO-model same-driver level-lane bake (docs/158 Phase 2, docs/159 §159.3.2).
//
// THE OTHER HALF OF THE DIFFERENTIAL BAKE. `source_byte_effect_bake.h` reconciles an N-SPC/Suzuki SOURCE-BYTE
// document against an edited hub (its rules are byte-level: EON bits and command deletion). This module is the same
// idea for the AKAO MODEL (the PS1 and AKAO-SNES decode): the hub's level lanes are the authority, and the sequence's
// own level commands are reconciled to them - missing commands are INSERTED (the editor's ADD gesture), values at a
// tick are UPDATED, and commands whose hub point was deleted are REMOVED. The encoding is the realization's own
// (`hub::realizePsxSequence`), so the two directions cannot disagree about an operand.
//
// WHAT IT DOES NOT TOUCH: notes, instruments, tempo, the typed lanes' commands, loop commands and the sequence
// header. A hub document that is not a projection of this sequence is REFUSED by name (track-count mismatch), and a
// non-AKAO model is refused by name - this is not a converter.
#pragma once

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"

#include <string>

namespace akseq::hub {

struct AkaoEffectBakeResult {
  bool ok = false;
  std::string detail;
  int tracksReconciled = 0;
  int insertedEvents = 0;
  int updatedEvents = 0;
  int removedEvents = 0;
};

// Reconcile `sequence`'s level commands (volume/expression/pan and the per-track reverb send) to the hub's control
// lanes. Returns ok=false with a one-sentence `detail` when the document is not an AKAO-model projection of this hub.
[[nodiscard]] AkaoEffectBakeResult bakeAkaoLevelLanes(codec::akao::Sequence& sequence,
                                                      const HubScore& score);

}  // namespace akseq::hub
