// Akao Sequencer — regenerating a project's HUB0 payload from its own model (docs/156 increment 12, H4).
//
// A `.8CT` v1 file may carry an optional HUB0 chunk: the neutral hub score as JSON. Save writes it when the
// session has one; load accepts both a file with it and a v1 file without it. This module produces the chunk
// DETERMINISTICALLY from the project's own model through the source adapter the project's source driver names,
// so the saved payload and a later regeneration are byte-identical:
//
//   * PSX sources (ff7/ff8/ff9) go through `hub/psx_projection`;
//   * SNES sources (ff4/ff5/ff6/ct/rd) go through `hub/snes_projection` (including the S-DSP echo lane);
//   * a source with no adapter yet (or a source whose import carried analysis state a project does not store,
//     e.g. MIDI .mid analysis / IT module stats) is REFUSED with a one-sentence reason rather than emitting a
//     hub score that pretends to be complete.
//
// `decodedAt` is left empty on purpose: a timestamp in the file would make two regenerations differ.

#ifndef AKSEQ_HUB_PROJECT_HUB_H
#define AKSEQ_HUB_PROJECT_HUB_H

#include <string>

namespace akseq::project {
struct Project;
}

namespace akseq::hub {

struct HubRegeneration {
  std::string json;  // the HUB0 payload when `ok`
  bool ok = false;
  std::string reason;  // one sentence when !ok
};

[[nodiscard]] HubRegeneration regenerateProjectHub(const project::Project& project);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_PROJECT_HUB_H
