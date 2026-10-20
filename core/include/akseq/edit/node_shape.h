// Akao Sequencer — the ONE shape vocabulary every typed node in the effect rack is drawn with.
//
// WHY THIS EXISTS. docs/91 introduced typed nodes for the Volume tab (`LevelNodeShape`: Set, Ramp up/down/
// flat, Default, Cut). docs/93 extends typed nodes to Pan/Panbrello, Tremolo, Vibrato and Pitch. Those tabs
// need a few more shapes — an ARM (a modulator switched on and running until an off), a ONE-SHOT (a pitch
// slide: delay, length, amount), an OFF/SWITCH command, and a SETTINGS STEP (a depth/rate change inside an
// armed region) — and the rule for this round is that there must NOT be a second taxonomy. So the vocabulary
// lives here, once, and `LevelNodeShape` is an alias of it: old code keeps compiling, new code cannot drift.
//
// A SHAPE STATES THE KIND, NEVER THE DIRECTION OF A RAMP: the direction is DERIVED from the two values a ramp
// carries (target vs level in force), which is why up/down/flat are their own shapes rather than an arrow
// drawn from a number. Likewise the EFFECT a node belongs to (pan, tremolo, pitch, ...) is NOT part of the
// shape; that is `EffectNode::sink`.
//
// THE WORD "ARM" comes from the drivers, not from this project: a PlayStation `0xB4`/`0xB8`/`0xBC` switches a
// modulator ON and it runs — with its own delay/rate/form/depth — until the matching off command. "Region" is
// the stretch of time it runs over, which is what the mini-scope draws. docs/93 §2 records the per-driver
// table and the law status of every number these shapes carry.

#ifndef AKSEQ_EDIT_NODE_SHAPE_H
#define AKSEQ_EDIT_NODE_SHAPE_H

#include <cstdint>

namespace akseq::edit {

enum class NodeShape : std::uint8_t {
  Set,        // a step: the value holds from this tick onwards (a pan set, a depth set)
  RampUp,     // a fade whose target is above the level it starts from
  RampDown,   // a fade whose target is below the level it starts from
  RampFlat,   // a fade whose target equals its start (the song wrote a no-op ramp)
  Default,    // the driver's tick-0 state: derived, read-only
  Cut,        // an interrupted fade's cut point: derived, read-only, never a destination that happened
  Arm,        // a modulator switched ON at this tick and running until its Off: carries delay/rate/form/depth
  OneShot,    // a pitch slide: delay + length + amount; it does not hold a level after it lands
  Off,        // the command that switches a modulator OFF
  Step,       // a SETTINGS change inside an armed region (a depth or rate update); not a new arm
};

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_NODE_SHAPE_H
