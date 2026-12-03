// Akao Sequencer — project ANY session document into the neutral hub, by its own family (docs/189 P2d).
//
// THE ONE DISPATCH. The project save (`hub/project_hub.cpp`) and the playback plan (`play::scheduleFromHub`'s
// caller) both need "turn this session document into a HubScore". Before this module each caller carried its
// own driver-id lists, which is how a family ends up projected in one path and refused in another. The routing
// lives here once:
//
//   * `SourceDriver::NinSnes` / `SourceDriver::SuzukiSnes` -> `hub/source_byte_projection`;
//   * `SourceDriver::Nes`                                  -> `hub/source_byte_projection`'s NES walk;
//   * AKAO SNES source ids (ff4/ff5/ff6/ct/rd)             -> `hub/snes_projection` (the S-DSP echo lane);
//   * every other AKAO-tagged document                     -> `hub/psx_projection`, the generic AKAO walk. That
//     includes the PSX non-AKAO imports and the N64/NDS/FFX imports (they land AKAO-tagged, docs/167 Q3) and
//     IT's converted model. IT/MIDI's IMPORT-TIME side tables (per-note velocity, analysis facts) are not
//     available from a document alone; their own adapters (`projectItImport`/`projectMidiImport`) own those and
//     this dispatch does not pretend otherwise.
//   * `SourceDriver::LufiaSnes` and anything unknown       -> REFUSED with one sentence; no half score.
//
// The native anchor (docs/158 §158.3) stays beside the hub: this function projects, it never replaces the
// document and never mutates it.

#ifndef AKSEQ_HUB_DOCUMENT_H
#define AKSEQ_HUB_DOCUMENT_H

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

namespace akseq::edit {
class NoteVelocities;
}

namespace akseq::hub {

struct DocumentProjectionOptions {
  std::string sourceDriver;     // the session's driver id: provenance, and the SNES/PSX dispatch fact
  std::string sourceName;
  std::string sourceContainer;
  std::string decodedAt;        // caller-supplied; empty keeps a regeneration deterministic
  bool nativeAnchor = true;
  // A CALLER-OWNED LOOP for the landed source-byte models, which unroll their passes and do not carry the
  // snapshot playlist's loop (docs/158 §158.5 item 5). Absent means the source did not state it.
  std::optional<std::int32_t> loopStartTick;
  std::optional<std::int32_t> loopEndTick;
  HubLoopKind loopKind = HubLoopKind::None;
  int loopExecutions = 1;
  // THE INPUT DRIVER'S PER-NOTE VELOCITY SIDE TABLE (IT/MIDI/N64/NDS). It is not part of the Sequence, so
  // the dispatch forwards it to the adapters that can use it; absent means every note keeps the source's own
  // operand velocity (or the hub default where the source has none).
  const akseq::edit::NoteVelocities* velocities = nullptr;
};

struct DocumentProjectionResult {
  HubScore score;
  std::vector<std::string> report;  // the adapter's own English lines
  bool projected = false;
  std::string reason;               // one sentence when !projected
};

[[nodiscard]] DocumentProjectionResult projectDocument(const codec::akao::Sequence& sequence,
                                                       const play::AkaoBank* bank,
                                                       const DocumentProjectionOptions& options);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_DOCUMENT_H
