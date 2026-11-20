// Akao Sequencer — effect-tab editing for SOURCE-BYTE documents (docs/158; the owner's ruling that imported music
// is always editable as the output music, and that nothing in the editor may be read-only because of its source).
//
// WHY THIS EXISTS. The effect rack draws six tabs for an N-SPC/Suzuki document (Volume, Pan, Vibrato, Tremolo,
// Echo/Reverb, Pitch) from THAT dialect's own commands. Deleting or adding such a tab used to refuse with an
// "its source driver's own commands" sentence. That refusal was the wrong answer, exactly like the note-tool one
// retired in docs/158 §158.8: the decoded model is the editable output document, and the same-driver writer
// re-encodes from it. These functions edit that model in the DIALECT's own vocabulary:
//
//   * delete removes the commands that make the tab exist (the rack's `inUse` rule), and for the echo/reverb tab
//     it clears the track's EON routing bit and rewrites the stream's `EchoOn` operand so the bridge/writer
//     cannot put the route back;
//   * add inserts the dialect's own command. The note/pan/echo families use the dialects' documented opcodes;
//     the families whose operands are laws rather than constants (vibrato/tremolo/pitch) are CLONED from the
//     song's own existing command, so the added effect carries the song's own measured rate/depth rather than a
//     fabricated one. When the song has never used that family there is nothing to clone, and the request is
//     refused with one sentence (a capability limit, not a source-read-only rule).
//
// Branch targets are remapped when an insertion changes event positions, through the same 1-based event-index
// binding the note tools use. The original image is untouched: it stays the native anchor/provenance.

#ifndef AKSEQ_EDIT_SOURCE_EFFECTS_H
#define AKSEQ_EDIT_SOURCE_EFFECTS_H

#include <cstddef>
#include <cstdint>
#include <string>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"

namespace akseq::edit {

struct SourceEffectResult {
  bool okValue = false;
  std::string detail;        // one sentence on refusal or on what changed
  std::size_t removedEvents = 0;
  bool echoChanged = false;
  // Where an ADDED command landed, so a caller can set its value in the same gesture (the mixer's write mode and
  // the rack's node insert both add a command WITH a value). Unused by a delete.
  std::size_t insertedIndex = 0;

  [[nodiscard]] bool ok() const noexcept { return okValue; }
};

// Delete the effect's tab from `trackIndex`: the commands that created it (or the EON route for the reverb tab).
[[nodiscard]] SourceEffectResult deleteSourceEffect(codec::akao::Sequence& sequence, std::size_t trackIndex,
                                                    EffectKind kind);

// Add the effect's tab to `trackIndex`, placing its command at `tick`.
[[nodiscard]] SourceEffectResult addSourceEffect(codec::akao::Sequence& sequence, std::size_t trackIndex,
                                                 EffectKind kind, std::int32_t tick);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_SOURCE_EFFECTS_H
