// Akao Sequencer — effect lanes: what each effect is doing, over time, per track.
//
// The volume lane in §12.6 proved the shape: a list of BREAKPOINTS, drawn as straight segments, where the
// value is one the AUDIO actually uses. This generalises it to every effect the format has, so the piano
// roll can stack lanes rather than showing one.
//
// WHY BREAKPOINTS AND NOT A PER-FRAME CURVE. The player emits a fade as a run of instant values at roughly
// 15 ms spacing. Reproducing that spacing here would be a second implementation of the same arithmetic
// with nothing keeping the two together, and this project has paid for that once already (the slur rule,
// docs/11 §11.54). Two points and a straight line between them is the same curve, stated once.
//
// WHAT IS NOT HERE. Whether the effect is APPLIED is not this model's business and must not be assumed -
// the volume lane was drawn for a round before §12.4 found that a fade never reached a held note. A lane
// is honest only when the value it draws is a value the audio uses.

#ifndef AKSEQ_EDIT_EFFECT_LANES_H
#define AKSEQ_EDIT_EFFECT_LANES_H

#include <cstdint>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

using akseq::codec::akao::Sequence;

enum class EffectKind : std::uint8_t {
  Volume,         // 0xA3 / 0xA8 combined - the level the player multiplies
  Pan,            // 0xAA / 0xAB, 0 = left, 64 = centre, 127 = right
  VibratoDepth,   // 0xB5 / 0xDD
  TremoloDepth,   // 0xB9 / 0xDE
  ReverbDepth,    // 0xEA / 0xEB, 16-bit
  Count
};

// The effect's name, for a lane label. Never null.
[[nodiscard]] const char* effectKindName(EffectKind kind);

struct EffectPoint {
  std::int32_t tick = 0;
  // A fade contributes TWO points, at its start and at its end. The lane draws the line between them.
  int value = 0;
  // WHICH EVENT THIS POINT CAME FROM, so an edit can be written back to the one thing that produced it.
  //
  // A byte offset rather than an index, because the expansion in the player COPIES events and an index
  // into the copy is not an index into the sequence. The offset is what survives that, and it is what
  // the branch opcodes already use as an address.
  std::uint32_t offset = 0xFFFFFFFFu;
  // The value the point was read from, before any combining. For Volume this differs from `value`, which
  // is volume x expression; the editor needs the number that goes back into the operand.
  int rawValue = 0;
  // True for the second point of a fade - the one at the far end - because editing THAT means editing
  // the fade's target rather than its length.
  bool fadeEnd = false;
  // True for a combined Volume point, whose two operands (0xA3 and 0xA8) both exist and must be written
  // back together.
  bool combined = false;
  int secondaryRaw = 0;
  // The SECOND event's offset and operand, for a combined point. A 0xA3 Volume and a 0xA8 Expression
  // arriving on the same tick are ONE point on the lane and TWO events in the sequence, and editing the
  // point means writing both back - otherwise the lane and the audio stop agreeing, which is the failure
  // this project keeps finding.
  std::uint32_t secondaryOffset = 0xFFFFFFFFu;
};

struct EffectLane {
  EffectKind kind = EffectKind::Volume;
  std::vector<EffectPoint> points;
};

// One lane per effect this track touches, in a stable order. A track that never uses an effect gets NO
// lane for it rather than an empty one - an empty lane would be drawn as a flat line and read as "this
// effect is off", which is a different statement from "this effect never appears".
[[nodiscard]] std::vector<EffectLane> effectLanes(const Sequence& sequence, std::uint8_t track);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_EFFECT_LANES_H
