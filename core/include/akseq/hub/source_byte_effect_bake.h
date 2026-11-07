// Akao Sequencer — the same-driver effect bake: hub state -> the source-byte document's own effect commands
// (docs/158 Phase 2, docs/159 §159.3.2).
//
// WHY THIS EXISTS. docs/158 D158-4: an effect edit edits hub state, and the output must reflect it. For an
// imported N-SPC/Suzuki document the "output" is its own writer reading the source-byte `Sequence`, so the
// hub state has to be baked back into that sequence's effect commands. This is the FIRST (deliberately
// narrow) bake: it reconciles the families the Phase 1 projection actually carries - the volume and pan lanes,
// the per-track echo/reverb routing, and the song-level echo enable. Notes, instruments and the typed lanes
// the hub does not project yet (vibrato/tremolo depth, pitch) stay native and are not touched.
//
// THE ONE RULE. An UNEDITED projection must bake to no change at all: `bakeSourceByteEffects` removes or
// rewrites nothing when the hub state already says what the sequence says. The test pins event identity for
// that case, because a bake that "normalises" an untouched song would silently degrade the native anchor.
//
// WHAT IT DELIBERATELY DOES NOT DO (named, not faked): adding a family the sequence never had (insertion needs
// the dialect's opcode/operand table and a writer round-trip proving the inserted command re-encodes), value
// edits inside a lane that still exists, and the unprojected typed lanes. Those are the next increments of
// docs/159 §159.4.

#ifndef AKSEQ_HUB_SOURCE_BYTE_EFFECT_BAKE_H
#define AKSEQ_HUB_SOURCE_BYTE_EFFECT_BAKE_H

#include "akseq/hub/hub_score.h"

#include <cstddef>
#include <string>

namespace akseq::codec::akao {
struct Sequence;
}  // namespace akseq::codec::akao

namespace akseq::hub {

struct EffectBakeResult {
  bool ok = false;
  std::string detail;            // one sentence: what was baked, or why it was refused
  std::size_t removedEvents = 0;  // native effect events removed because the hub lane was gone
  std::size_t rewrittenEvents = 0;  // native commands whose operand had to follow the hub state
  std::size_t tracksReconciled = 0;
  bool echoChanged = false;       // the echo routing or enable moved
};

// Reconciles the source-byte document's effect commands with `score` (which must be a projection of the SAME
// document state). Refuses a non-source-byte driver or a track-count mismatch with a sentence.
[[nodiscard]] EffectBakeResult bakeSourceByteEffects(codec::akao::Sequence& sequence, const HubScore& score);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_SOURCE_BYTE_EFFECT_BAKE_H
