// Akao Sequencer — regenerate a project's HUB0 payload (docs/156 increment 12).

#include "akseq/hub/project_hub.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/psx_projection.h"
#include "akseq/hub/snes_projection.h"
#include "akseq/hub/source_byte_projection.h"
#include "akseq/play/akao_bank.h"
#include "akseq/project/project_file.h"

#include <optional>
#include <string>
#include <utility>

namespace akseq::hub {
namespace {

bool isPsxSource(const std::string& driver) {
  return driver == "ff7" || driver == "ff8" || driver == "ff9";
}

bool isSnesSource(const std::string& driver) {
  return driver == "ff4" || driver == "ff5" || driver == "ff6" || driver == "ct" || driver == "rd";
}

}  // namespace

HubRegeneration regenerateProjectHub(const project::Project& project) {
  HubRegeneration result;
  if (project.sequence.tracks.empty()) {
    result.reason = "the project has no sequence to project";
    return result;
  }

  // The stored bank is authoritative when present; an image-backed project without a stored bank can re-find
  // the source bank from its native anchor, which is the same bank the player uses.
  const play::AkaoBank* bank = nullptr;
  if (!project.bank.articulations.empty()) {
    bank = &project.bank;
  }

  std::optional<std::string> json;
  // THE SOURCE-BYTE FAMILIES (docs/158 Phase 1): an imported N-SPC (SMW/ActRaiser) or Suzuki (SD3/SMRPG)
  // project carries its own driver's opcodes in the model and the transcoded AkaoBank the session played, so
  // its HUB0 payload regenerates through the source-byte adapter. The .8CT model does not store the source
  // playlist's loop, so the hub loop stays None there (docs/158 §158.5 item 5) rather than being guessed.
  const codec::akao::SourceDriver sourceKind = project.sequence.driver;
  if (sourceKind == codec::akao::SourceDriver::NinSnes ||
      sourceKind == codec::akao::SourceDriver::SuzukiSnes) {
    SourceByteProjectionOptions options;
    options.sourceDriver = project.sourceDriver;
    options.sourceName = project.sourceName;
    options.sourceContainer = project.sourceContainer;
    options.decodedAt.clear();  // deterministic: no clock in the payload
    options.nativeAnchor = project.nativeAnchor;
    const SourceByteProjectionResult projection = projectSourceByteSequence(project.sequence, bank, options);
    json = hubScoreToJson(projection.score);
  } else if (sourceKind == codec::akao::SourceDriver::Nes) {
    NesProjectionOptions options;
    options.sourceDriver = project.sourceDriver;
    options.sourceName = project.sourceName;
    options.sourceContainer = project.sourceContainer;
    options.decodedAt.clear();
    options.nativeAnchor = project.nativeAnchor;
    const NesProjectionResult projection = projectNesSequence(project.sequence, bank, options);
    json = hubScoreToJson(projection.score);
  } else if (isPsxSource(project.sourceDriver)) {
    PsxProjectionOptions options;
    options.sourceDriver = project.sourceDriver;
    options.sourceName = project.sourceName;
    options.sourceContainer = project.sourceContainer;
    options.decodedAt.clear();  // deterministic: no clock in the payload
    options.nativeAnchor = project.nativeAnchor;
    const PsxProjectionResult projection = projectPsxSequence(project.sequence, bank, options);
    json = hubScoreToJson(projection.score);
  } else if (isSnesSource(project.sourceDriver)) {
    SnesProjectionOptions options;
    options.sourceDriver = project.sourceDriver;
    options.sourceName = project.sourceName;
    options.sourceContainer = project.sourceContainer;
    options.decodedAt.clear();
    options.nativeAnchor = project.nativeAnchor;
    const SnesProjectionResult projection = projectSnesSequence(project.sequence, bank, options);
    json = hubScoreToJson(projection.score);
  } else {
    result.reason = "no hub adapter can regenerate source '" + project.sourceDriver +
                    "' from a project (its import carried analysis state a .8CT file does not store)";
    return result;
  }
  if (!json.has_value()) {
    result.reason = "the hub score could not be serialised";
    return result;
  }
  result.json = std::move(*json);
  result.ok = true;
  return result;
}

}  // namespace akseq::hub
