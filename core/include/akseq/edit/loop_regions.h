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

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

namespace akseq::edit {

using akseq::base::Code;
using akseq::base::Error;
using akseq::base::Result;
using akseq::codec::akao::Sequence;

struct LoopRegion {
  std::uint8_t track = 0;
  std::int32_t startTick = 0;  // the tick of the LoopStart
  std::int32_t endTick = 0;    // the tick of the LoopUntil
  // The repeat count, with the format's rule applied: a raw 0 means 256. The Player uses the same
  // rule, so the number in the corner of the block is the number of times it will actually play.
  int count = 0;
  // FF6's `$F6` is closed with `0xCA LoopAgain`, which returns to the enclosing LoopStart FOR EVER rather than
  // a counted number of times -- and until this flag existed the reader skipped that close entirely, so every
  // FF6 song drew NO loop region at all (measured on screen: `regions: none` for `303 The Fierce Battle`, whose
  // eight tracks all carry a back-edge). `count` is 0 when this is set: there is no number for "for ever", and
  // the view badges it `#loop` rather than inventing one.
  bool uncounted = false;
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

// What a region move achieved. `requestedTicks` and `movedTicks` differ because only a delta-table value can
// be written, so a caller is told both rather than left to assume the pointer's distance was achieved.
struct LoopMove {
  std::int32_t requestedTicks = 0;
  std::int32_t movedTicks = 0;
  std::int32_t tickBefore = 0;
  std::int32_t tickAfter = 0;
};

// Move a region's start (and with it its end) by `deltaTicks`.
//
// THE MECHANISM, because it is not obvious and getting it wrong re-times a track. AKAO is delta-encoded:
// every timed event carries its own advance and the decoder runs a sum, so an event's tick IS the sum of the
// advances before it. The region's start tick is therefore the sum up to the timed event BEFORE its
// LoopStart. Re-writing THAT event's advance moves the region's start by the difference, and everything
// after it moves by the same amount — which is exactly what "move this loop" means, and it also means the
// region keeps its length for free: its end is further down the same sum.
//
// THE LIMIT IS THE FORMAT'S, not a choice: the new advance must be a value the delta table can express, so a
// region can only be placed at ticks its predecessor can reach. `movedTicks` reports what was achieved.
//
// The track must be reorderable. A delta is one byte in the table's encoding, so the byte LENGTH does not
// change and the offsets of later events do not move; the guard here is kept because the encoder re-emits the
// stream, and a refusal that is reported is better than an assumption that is wrong.
[[nodiscard]] Result<LoopMove> moveLoopRegion(Sequence& sequence, const LoopRegion& region,
                                              std::int32_t deltaTicks);

}  // namespace akseq::edit

#endif  // AKSEQ_EDIT_LOOP_REGIONS_H
