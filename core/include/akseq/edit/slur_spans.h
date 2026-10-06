// Akao Sequencer — slur spans, for drawing what the ear hears.
//
// 0xCC SlurOn / 0xCD SlurOff make the notes between them CONNECT: the sounding voice is bent to the next
// key instead of being retriggered. The Player implements the audible half (see player.cpp, Cue::slur);
// this is the same rule in the form a notation pane needs, which is a pair of ticks and a pair of keys
// rather than a cue.
//
// THE RULE IS STATED ONCE MORE HERE, and that is a deliberate risk rather than an oversight. The two
// walks cannot share an implementation without one carrying the other's concerns: the Player has to
// produce cues with frames and a voice to retune, and this has to produce ranges the drawing can use
// against the model's own ticks. What keeps them in step is that the rule is three lines long and is
// asserted here by the same three cases the Player's test uses - plain, slurred, and SlurOff - so a
// divergence shows up as a failing check rather than as notation that disagrees with the sound.

#ifndef AKSEQ_EDIT_SLUR_SPANS_H
#define AKSEQ_EDIT_SLUR_SPANS_H

#include <cstdint>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

using akseq::codec::akao::Sequence;

struct SlurSpan {
  std::uint8_t track = 0;
  // The note being slurred INTO: it is drawn as a curve from the note before it.
  std::int32_t fromTick = 0;  // where the note being bent away from began
  std::int32_t toTick = 0;    // the slurred note's own tick
  int fromKey = 0;
  int toKey = 0;
};

// One entry per note that a slur connects to the note before it. A note with nothing sounding before it
// is NOT a slur - the first note after SlurOn has nothing to bend FROM, which is the bug that made the
// starting note silent until it was fixed in the Player.
[[nodiscard]] std::vector<SlurSpan> slurSpans(const Sequence& sequence);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_SLUR_SPANS_H
