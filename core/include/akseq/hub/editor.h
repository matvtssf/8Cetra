// Akao Sequencer — the hub edit primitives (docs/158 Phase 2, docs/159 §159.3.1).
//
// WHY THIS EXISTS. docs/158 made the neutral hub the editor's document model; the editor's gestures must
// therefore have one target-independent home to mutate a `HubScore` through, instead of each shell handler
// growing its own bounds logic. These functions are that home: they edit hub state only, never a native
// model, and they never clamp silently - a value out of the field's documented range is REFUSED with a
// sentence, because "edited to something else than what the user asked" is the class of defect this
// project keeps finding.
//
// THE STALENESS RULE (docs/120 §120.4.3, docs/159 §159.3.1). A document keeps its source-native sequence as
// the native anchor for a byte-exact same-driver export. A hub edit that has not been baked back makes that
// anchor stale: `HubDocumentState::markEdited()` records it and `canExportNativeByteExact()` says so. The
// native stream is never silently reported as byte-exact after a hub edit.
//
// WHAT IS NOT HERE: no target knowledge and no native encoding. Turning hub state into a writer's commands
// is the same-driver bake (docs/159 §159.3.2), and the per-target loss decisions stay the planner's
// (docs/154 D-hub-3).

#ifndef AKSEQ_HUB_EDITOR_H
#define AKSEQ_HUB_EDITOR_H

#include "akseq/hub/hub_score.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace akseq::hub {

// Every edit returns ok/reason; nothing throws and nothing clamps.
struct HubEditResult {
  bool ok = false;
  std::string reason;
};

// THE STRUCTURAL CONTRACT: non-negative ticks and durations, the source model's key range (0..191; the
// source drivers clamp there, so a projection can legitimately exceed MIDI's 0..127), the documented value
// range per level parameter, tempo/meter points positive, loop ticks ordered, echo fields in hardware range,
// and note/control lists in a canonical (start-tick) order. Used by the tests and by the bake's preconditions.
[[nodiscard]] bool validateHubScore(const HubScore& score, std::string* error = nullptr);

// ---- note edits -------------------------------------------------------------------------------------
//
// `trackIndex` and `noteIndex` are the hub's own indices (track order as projected; the note list of that
// track). Note edits keep the list ordered by `startTick`, so a moved note does not leave an unsorted list
// that later drawings or the bake would misread.
HubEditResult moveNote(HubScore& score, int trackIndex, std::size_t noteIndex, std::int32_t startTick);
HubEditResult setNotePitch(HubScore& score, int trackIndex, std::size_t noteIndex, double pitch);
HubEditResult setNoteDuration(HubScore& score, int trackIndex, std::size_t noteIndex,
                              std::int32_t durationTicks);
HubEditResult setNoteVelocity(HubScore& score, int trackIndex, std::size_t noteIndex, double velocity);

// ---- level-lane edits (volume / expression / pan / reverb send) -------------------------------------
//
// `setControl` inserts or replaces the point at exactly that tick, in the parameter's own unit (0..1 for
// volume/expression/reverb send, -1..1 for pan). `fadeTicks > 0` marks a ramp starting at that point
// (docs/154's control-point shape). `removeControlAt` removes one point; `removeControlFamily` is the
// "delete this lane's tab" operation and returns how many points it removed.
HubEditResult setControl(HubScore& score, int trackIndex, HubLevelParam param, std::int32_t tick,
                         double value, int fadeTicks = 0);
HubEditResult removeControlAt(HubScore& score, int trackIndex, HubLevelParam param, std::int32_t tick);
std::size_t removeControlFamily(HubScore& score, int trackIndex, HubLevelParam param);

// ---- typed effect lanes -----------------------------------------------------------------------------
//
// The typed lanes the schema carries per track. Removing a lane is the editor half of deleting that
// effect's tab; the same-driver bake then removes the native commands that created it.
std::size_t removeVibratoLane(HubScore& score, int trackIndex);
std::size_t removeSlideLane(HubScore& score, int trackIndex);
std::size_t removeEnvelopeLane(HubScore& score, int trackIndex);

// ---- the song-level S-DSP echo ----------------------------------------------------------------------
//
// The echo is a per-song hardware object, not a track lane, and a track's reverb-send lane is a different
// fact from the song's echo-enable. `setEchoEnabled(false)` keeps the captured registers (so re-enabling
// restores them); `clearEcho` forgets the object entirely.
HubEditResult setEchoEnabled(HubScore& score, bool enabled);
std::size_t clearEcho(HubScore& score);

// ---- the document: hub state + its native anchor ----------------------------------------------------
//
// `nativeFormatId` names the native anchor's format ("" when the document has none). `markEdited()` is the
// ONLY thing that makes a native anchor stale, and it does nothing when there is no anchor.
struct HubDocumentState {
  HubScore score;
  std::string nativeFormatId;
  bool hasNativeAnchor = false;
  bool nativeStale = false;

  void markEdited() noexcept;
  [[nodiscard]] bool canExportNativeByteExact() const noexcept;
};

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_EDITOR_H
