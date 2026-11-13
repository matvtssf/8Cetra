// Akao Sequencer — regenerate a project's HUB0 payload (docs/156 increment 12).
//
// The FAMILY ROUTING lives in `hub/document.h` (docs/189 P2d): one dispatch shared by the project save, the
// playback plan and any future caller, so a family cannot be projected in one path and refused in another. This
// module keeps only the project-specific contract: deterministic (no clock in the payload), the stored bank is
// authoritative when present, and a project whose family has no adapter is REFUSED with one sentence rather than
// emitting a hub score that pretends to be complete.

#include "akseq/hub/project_hub.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/document.h"
#include "akseq/play/akao_bank.h"
#include "akseq/project/project_file.h"

#include <optional>
#include <string>
#include <utility>

namespace akseq::hub {

HubRegeneration regenerateProjectHub(const project::Project& project) {
  HubRegeneration result;
  if (project.sequence.tracks.empty()) {
    result.reason = "the project has no sequence to project";
    return result;
  }

  // The stored bank is authoritative when present; an image-backed project without a stored bank can re-find the
  // source bank from its native anchor, which is the same bank the player uses.
  const play::AkaoBank* bank = nullptr;
  if (!project.bank.articulations.empty()) {
    bank = &project.bank;
  }

  DocumentProjectionOptions options;
  options.sourceDriver = project.sourceDriver;
  options.sourceName = project.sourceName;
  options.sourceContainer = project.sourceContainer;
  options.decodedAt.clear();  // deterministic: no clock in the payload
  options.nativeAnchor = project.nativeAnchor;
  // The .8CT model does not store the source playlist's loop, so the hub loop stays None (docs/158 §158.5 item 5)
  // rather than being guessed.
  const DocumentProjectionResult projection = projectDocument(project.sequence, bank, options);
  if (!projection.projected) {
    result.reason = projection.reason;
    return result;
  }
  std::optional<std::string> json = hubScoreToJson(projection.score);
  if (!json.has_value()) {
    result.reason = "the hub score could not be serialised";
    return result;
  }
  result.json = std::move(*json);
  result.ok = true;
  return result;
}

}  // namespace akseq::hub
