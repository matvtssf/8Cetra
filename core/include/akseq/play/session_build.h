// Akao Sequencer — the ONE build of a session's playback plan, and of the native S-DSP session engine.
//
// WHY THIS EXISTS. The user's 2026-11-15 report is that a Song List PREVIEW and the same song OPENED do not sound
// the same, and that the two routes had grown separate drivers ("we shouldn't be making a preview driver and an
// in-app-sequence driver, they should be exactly the same"). They had: `Playback::buildSdspEngine` (the loaded
// session), `MainWindow::startSdspPreviewEngine` (the preview), and `MainWindow::sdspEngineReportForCheck` (the
// probe) each assembled the same three things by hand - the hub plan, the snapshot material's join, and the engine
// configuration. Three copies of one law is the defect class docs/189 exists to remove, and every copy is a place
// where the preview can drift from the song without any test noticing.
//
// WHAT IS HERE, exactly:
//   * `buildSessionPlan` — the document (or the shell's authoritative hub carrier) -> `hub::projectDocument` ->
//     `scheduleFromHub` -> `validateHubSchedule`. This is the plan EVERY engine consumes, so the session, the
//     preview, the probe and the NES/N64/SPU2/GC branches all read the same one.
//   * `buildSdspSession` — the same plan, plus the S-DSP material read from the snapshot's own ARAM through the
//     shared `buildSpcSdspMaterial` join, plus the engine configured from the material's own PMON/NON/FLG/MVOL.
//     Every refusal is a sentence in `refusal` (the caller either falls back or reports by name) - never a
//     half-configured engine and never a silent relabel.
//
// THE ONE DELIBERATE DIFFERENCE between the two callers is `SessionPlanRequest::requireTempo`: a preview cannot
// audition an engine-default rate as if it were the song's tempo (docs/189 189.24), so it refuses a plan with no
// tempo and keeps the documented Player fallback; a loaded session's transport owns the rate and builds anyway.
// Everything else - the plan's options, the sample join, the engine's registers, the counts the surfaces print -
// is the same code.

#ifndef AKSEQ_PLAY_SESSION_BUILD_H
#define AKSEQ_PLAY_SESSION_BUILD_H

#include "akseq/play/akao_bank.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/renderer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::edit {
class NoteVelocities;
}

namespace akseq::hub {
struct HubScore;
}

namespace akseq::play {

// ---- THE PLAN --------------------------------------------------------------------------------------
struct SessionPlanRequest {
  // THE PLAN'S SOURCE: the document's own projection, or the shell's authoritative hub carrier when it DIVERGES
  // from the document (the edited-hub case, docs/158 D158-4). Exactly one of the two is expected; the carrier wins.
  const akseq::codec::akao::Sequence* document = nullptr;
  const akseq::hub::HubScore* hubCarrier = nullptr;
  const AkaoBank* bank = nullptr;
  const akseq::edit::NoteVelocities* velocities = nullptr;  // per-note velocity side table (IT / MIDI)
  std::string sourceDriverId;     // the session's driver id: provenance and the projection's family dispatch
  std::string sourceContainer;
  bool requireTempo = false;      // a preview needs a stated tempo; a loaded session does not
};

struct SessionPlan {
  HubSchedule plan;
  std::string source;             // "document projection" / "session hub carrier (HUB0 authoritative)"
  bool echoPresent = false;
  bool echoEnabled = false;
  std::string refusal;            // empty on success; one sentence otherwise
};

[[nodiscard]] SessionPlan buildSessionPlan(const SessionPlanRequest& request);

// ---- THE S-DSP SESSION ENGINE ----------------------------------------------------------------------
// The snapshot material a native S-DSP family sounds: the 64 KiB ARAM, the DIR page register and the 128 captured
// S-DSP registers. The session captures it when the file opens; the preview reads it from the same bytes. Keeping
// the three together in one value is what stops a later open pairing one snapshot's samples with another's page.
struct SdspSnapshotMaterial {
  std::vector<std::uint8_t> aram;
  int directoryPage = -1;
  std::vector<std::uint8_t> dspRegisters;
};

struct SdspSessionRequest {
  SessionPlanRequest plan;
  SdspSnapshotMaterial material;
  double sampleRate = 44100.0;
  std::string targetDriverId;     // target driver id for hardware ADSR quantization (empty = keep source)
};

struct SdspSessionBuild {
  std::unique_ptr<SdspRenderer> renderer;  // null exactly when `refusal` is non-empty
  HubSchedule plan;
  std::string planSource;
  bool echoPresent = false;
  bool echoEnabled = false;
  std::size_t planNotes = 0;
  std::size_t planNotesWithSample = 0;
  std::size_t sampleRows = 0;   // material rows attempted (bank rows joined to DIR entries)
  std::size_t dirSamples = 0;   // rows whose DIR entry decoded to BRR bytes
  std::size_t bankRows = 0;
  std::size_t brrBytes = 0;     // the resolved samples' own bytes (the ARAM pane's figure)
  std::size_t echoBytes = 0;    // the echo delay line the plan's own echo state needs
  std::string summary;          // the one-line build summary both surfaces print
  std::string refusal;
};

// Build the plan and the engine from ONE request. The caller does not assemble samples, registers or a config; it
// either takes the renderer or reports `refusal`.
[[nodiscard]] SdspSessionBuild buildSdspSession(const SdspSessionRequest& request);

// The echo half of the preview's label (" snesEcho[present,enabled]" / "[present,disabled]" / "[absent]"), the
// exact string every surface and check reads.
[[nodiscard]] std::string sdspEchoLabel(bool present, bool enabled);

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_SESSION_BUILD_H
