// Akao Sequencer — counted loop regions, for the editor.
//
// AKAO's LoopStart (0xC8) .. LoopUntil (0xC9, count) repeats its body `count` times, PER TRACK, and the
// regions NEST - the reference keeps a four-deep stack. Playback unrolls them into a linear timeline;
// an EDITOR must not, because showing a phrase 256 times is not showing the music, it is showing the
// expansion. This is the same information in the form an editor wants: **one region per pair**, with
// the repeat count that belongs in the corner of its block.
//
// Deliberately a separate walk from the Player's. The Player's expansion has to produce events; this
// has to produce ranges. Sharing one implementation would mean one of the two carrying the other's
// concerns, and the region list is what the user reads while editing.

#ifndef AKSEQ_EDIT_LOOP_REGIONS_H
#define AKSEQ_EDIT_LOOP_REGIONS_H

#include <cstdint>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

using akseq::codec::akao::Sequence;

struct LoopRegion {
  std::uint8_t track = 0;
  std::int32_t startTick = 0;  // the tick of the LoopStart
  std::int32_t endTick = 0;    // the tick of the LoopUntil
  // The repeat count, with the format's rule applied: a raw 0 means 256. The Player uses the same
  // rule, so the number in the corner of the block is the number of times it will actually play.
  int count = 0;
  // How deep in a nest this region sits, 0 for the outermost. Drawn inset so an inner region stays
  // visible against its parent rather than covering it.
  int depth = 0;
};

// One entry per LoopStart that has a matching LoopUntil on the same track. An unmatched LoopStart is
// skipped rather than guessed at: a region with no end cannot be drawn as a block, and inventing an end
// would put a wrong number on screen.
[[nodiscard]] std::vector<LoopRegion> loopRegions(const Sequence& sequence);

// Rewrite one region's repeat count, in place, by finding the LoopUntil that closes it.
//
// Matched on (track, startTick, endTick) rather than by index, because an index into a vector that the
// caller rebuilt is the kind of handle that goes stale silently - and this project has a rule about
// that (docs/09: drawing and hit-testing must key on the same numbers). The raw byte is written with
// the format's rule INVERTED: a count of 256 is written as 0, not as 256, which does not fit in the
// operand.
//
// Returns false and changes nothing when the region cannot be found, or when the count is outside
// 1..256 - a count of 0 would mean "do not play this at all", which is not what a loop count says.
[[nodiscard]] bool setLoopCount(Sequence& sequence, const LoopRegion& region, int count);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_LOOP_REGIONS_H
