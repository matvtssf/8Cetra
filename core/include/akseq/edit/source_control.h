// Akao Sequencer — CONTROL-EVENT editing for documents whose model carries a SOURCE DRIVER's own bytes
// (every `SourceDriver` other than `Akao`: N-SPC / Suzuki / NES / Lufia; docs/158, the owner's ruling).
//
// WHY THIS EXISTS (2026-11-20, the input-driver edit audit). The five AKAO byte primitives
// (`insertControlEventBytes`, `moveControlEventToTick`, `deleteControlEvent`, `setControlEventOperand`,
// `replaceControlEventBytes`) used to REFUSE every non-AKAO document with one sentence — "this document is
// written in its source driver's own bytes, not AKAO's, so the AKAO byte editor cannot edit it". That guard was
// a stop-gap for a real hazard (splicing an AKAO byte offset into a source stream corrupts it), but as an
// answer to a user gesture it was wrong: the effect rack's node drags, value fields, deletes and inserts all
// reach those primitives, so every imported song's effects were read-only, and the sentence leaked into the
// status bar as "cannot move: ...". The owner's rule stands: imported music is always editable as the output
// music, and nothing is read-only because of its source (docs/158 §158.8).
//
// These functions edit the MODEL'S OWN FIELDS on the dialect's own events: a move rewrites `Event::tick`, a
// value edit writes the command's own operand byte, a delete removes the event, and an insert adds a command
// the dialect actually has. No AKAO byte offset is ever spliced into a source stream, and the original image is
// untouched — it stays the native anchor.
//
// WHAT IS NOT HERE: a length change. A source command's length byte is part of its own encoding (a Lufia
// command is `opcode, dur, value`; N-SPC fades carry their length first), so resizing a fade is a dialect
// operation the rack does not offer on these documents yet.

#ifndef AKSEQ_EDIT_SOURCE_CONTROL_H
#define AKSEQ_EDIT_SOURCE_CONTROL_H

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

struct SourceControlResult {
  bool okValue = false;
  std::string detail;          // one sentence on refusal, or what changed
  std::size_t eventIndex = 0;  // where the edited event now is
  std::uint32_t offset = 0;    // its model offset (0 for a synthesized insert)
  std::int32_t tick = 0;       // its model tick after the edit

  [[nodiscard]] bool ok() const noexcept { return okValue; }
};

// Move a control event to `newTick`. Every other event keeps its absolute tick (the model is
// tick-authoritative; there are no byte offsets to shift). A timed event is refused by name — notes move
// through `moveSourceNote`, which owns the end-held rule.
[[nodiscard]] SourceControlResult moveSourceControlEvent(codec::akao::Sequence& sequence,
                                                         std::size_t trackIndex, std::uint32_t offset,
                                                         std::int32_t newTick);

// Remove a control event. Branch targets are remapped through the events' own offsets, so a loop edge cannot
// end up pointing at whatever slid into the removed event's slot.
[[nodiscard]] SourceControlResult deleteSourceControlEvent(codec::akao::Sequence& sequence,
                                                           std::size_t trackIndex, std::uint32_t offset);

// Write `value` into the command's VALUE byte. `operandIndex` is the AKAO-layout index the rack's field editor
// speaks (0 = the command's value, 1 = its second field); the dialect's own byte layout is resolved here — the
// Neverland commands carry a length byte first, so their value sits one byte behind AKAO's position.
[[nodiscard]] SourceControlResult setSourceControlOperand(codec::akao::Sequence& sequence,
                                                          std::size_t trackIndex, std::uint32_t offset,
                                                          int operandIndex, int value);

// Replace the event's VALUE with the last of `operands`. The AKAO opcode in `opcode` is NOT written: a source
// model has no AKAO opcodes, so the gesture keeps the dialect's own command and changes the field it carries.
[[nodiscard]] SourceControlResult replaceSourceControlEvent(codec::akao::Sequence& sequence,
                                                            std::size_t trackIndex, std::uint32_t offset,
                                                            std::uint8_t opcode,
                                                            std::span<const std::uint8_t> operands,
                                                            const char* mnemonic);

// Insert a command for an AKAO-shaped request (the mixer's volume/pan write, the rack's node insert). The
// request is mapped to the dialect's own command where one exists; `operands`' last byte becomes its value.
// A request the dialect has no command for is refused with a sentence that names the driver and the command —
// never with a statement about the source being uneditable.
[[nodiscard]] SourceControlResult insertSourceControlEvent(codec::akao::Sequence& sequence,
                                                           std::size_t trackIndex, std::int32_t tick,
                                                           std::uint8_t opcode,
                                                           std::span<const std::uint8_t> operands,
                                                           const char* mnemonic);

// THE SONG TEMPO, IN THE DIALECT'S OWN COMMAND. N-SPC only: its tempo command and the measured
// `BPM = 625 * operand / 256` law are known (docs/132 §2.3), so a tempo both plays (the bridge converts the
// model's Tempo event) and exports (the writer re-emits the vcmd). `set` rewrites the first Tempo command the
// song already has; `insert` adds one at `tick` on `trackIndex`. Every other family answers with a sentence
// naming the driver — their tempo command is not measured here yet, so writing one would be a guess.
[[nodiscard]] SourceControlResult setSourceTempo(codec::akao::Sequence& sequence, double bpm);
[[nodiscard]] SourceControlResult insertSourceTempo(codec::akao::Sequence& sequence, std::size_t trackIndex,
                                                    std::int32_t tick, double bpm);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_SOURCE_CONTROL_H
