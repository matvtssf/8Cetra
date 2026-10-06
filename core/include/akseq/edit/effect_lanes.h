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
