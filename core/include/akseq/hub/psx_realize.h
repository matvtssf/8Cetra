// Akao Sequencer — the hub -> AKAO-PSX projection (docs/189 item D: "a hub->AKAO projection for AKAO targets").
//
// WHY THIS EXISTS. The playback half of the migration is "the hub plan is what sounds" (docs/189 P2c: scheduleFromHub),
// and for a PS1 target the native anchor already IS the projection of the same document, so playback is audited rather
// than routed through this code. What is still missing is the OTHER direction D names: turning an arbitrary hub score
// into an AKAO-PSX `Sequence` - the artifact the PS1 Player and the PS1 writers consume. Without it, a hub document
// that did not come from a PS1 import could not be handed to a PS1 target at all.
//
// WHAT IT CARRIES, AND WHAT IT NAMES. This projection realizes the parts whose laws are established in the model:
// notes (tick/key/duration), program changes (the hub's `psx:art:N` instrument ids), tempo, each track's end, and the
// LEVEL lanes (volume/expression/pan, including their fades, and the per-track reverb send as `0xC2`/`0xC3`). It does
// NOT invent what has no measured inverse here: the TYPED lanes (vibrato/slide/envelope), the S-DSP echo state and the
// loop structure are COUNTED and NAMED in `report` as not realized. That is docs/158's rule - a projection that cannot
// carry something says so; it never fabricates a command.
//
// IT IS NOT YET WIRED INTO PLAYBACK OR A WRITER. This header is the artifact; the next step that consumes it is named in
// docs/189's log, and the test proves the round trip: realize(project(score)) carries the same notes note-for-note.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"

namespace akseq::hub {

struct PsxRealizeOptions {
  // The driver id stamped on the realized sequence's provenance-facing fields. "ff7" is the PS1 model's own.
  std::string sourceDriverId = "ff7";
};

struct PsxRealizeResult {
  bool ok = false;
  codec::akao::Sequence sequence;
  std::size_t notes = 0;
  std::size_t programChanges = 0;
  std::size_t tempoPoints = 0;
  std::size_t controlPointsRealized = 0;  // level lanes that became AKAO commands
  std::size_t controlPointsDropped = 0;   // typed lanes with no measured inverse yet
  std::vector<std::string> report;  // English diagnostic lines; names everything NOT realized
};

[[nodiscard]] PsxRealizeResult realizePsxSequence(const HubScore& score,
                                                  const PsxRealizeOptions& options = {});

}  // namespace akseq::hub
