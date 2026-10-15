// Akao Sequencer — the EXPANDED timeline: the song as the player actually plays it.
//
// WHY THIS IS A MODULE OF ITS OWN.
//
// AKAO's LoopStart (0xC8) .. LoopUntil (0xC9, count) repeats its body `count` times, per track, and
// the regions NEST four deep. The DECODER walks each byte exactly once, which is right for the model
// and wrong for the clock: the events the loop body repeats are decoded once, at their first-pass
// ticks. So there are two timelines and they are different lengths —
//
//   * the MODEL timeline: what `Track::events` holds, the ticks a PSF's bytes say;
//   * the MUSIC timeline: what the Player renders, where a repeated phrase occupies `count` times
//     its own length and everything after the loop is pushed later.
//
// The transport, the playhead, `Player::totalSeconds()` and `Player::secondsAtTick()` all live in
// the MUSIC timeline. An editor that drew the MODEL timeline therefore put its playhead at a position
// that no longer matched the notes under it as soon as it passed the first counted loop — which is
// what "the playhead does not line up after the first repeat" is.
//
// THE EXPANSION ITSELF IS *NOT* REIMPLEMENTED HERE. This module IS the Player's own walk: it was
// lifted out of `Player::load` verbatim and the Player now calls it. There is exactly one
// implementation, so the picture and the audio cannot disagree about how many times a phrase plays or
// where the music after it lands. `docs/11` §11.41 deliberately kept the DRAWN region list (one block
// per pair, via `akseq::edit::loopRegions`) separate from this, and that separation still holds: the
// region list says "this phrase repeats x12", this says "and here is where those twelve passes sit in
// time".
//
// WHAT IT PRESERVES, because each of these is load-bearing and was found the hard way (docs/11 12.x):
//   * the code AFTER a LoopUntil continues from where the LAST pass stopped, not from the enclosing
//     pass's shift — without this the timeline FOLDS and later events land earlier than earlier ones;
//   * the body length used for the pass step is its length in the EXPANDED timeline, so a nested
//     counted loop pushes the outer passes apart instead of overlapping them;
//   * 0xF0 LoopBranch is TAKEN on the final pass (it is not the 0xEF CPU-conditional), it jumps PAST
//     the loop's own 0xC9, and A JUMP TAKES NO TIME — the destination is emitted with the elapsed
//     decoded span removed from its shift;
//   * a raw count of 0 means 256.
//
// Two caps keep a malformed sequence from being fatal: `kMaxUnrolledEvents` and `kMaxUnrolledTicks`.
// A nest of 256 four deep is billions of passes on paper; these loops are written to fill their song,
// so a correct expansion lands near the song's own length.

#ifndef AKSEQ_PLAY_TIMELINE_EXPAND_H
#define AKSEQ_PLAY_TIMELINE_EXPAND_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"

namespace akseq::play {

using codec::akao::Event;
using codec::akao::Sequence;

// A hard ceiling on one track's expansion. Exposed because the editor has to be able to SAY it
// truncated rather than quietly draw a short song.
inline constexpr std::size_t kMaxUnrolledEvents = 400000;
inline constexpr std::int32_t kMaxUnrolledTicks = 1000000;

struct ExpandedTrack {
  std::size_t sourceTrack = 0;
  // The track's events on the MUSIC timeline, in non-decreasing tick order.
  std::vector<Event> events;
  // True when a cap stopped the walk before the track's own end. A caller that draws this track must
  // say so: a silently truncated track is a wrong picture, not a smaller one.
  bool truncated = false;
};

struct ExpandedTimeline {
  std::vector<ExpandedTrack> tracks;
  // The last tick ANY event on ANY track reaches, `tick + duration`. Zero for an empty sequence.
  // This is the length of the music, and the number every view scales against.
  std::int32_t lastTick = 0;
  // THE MUSIC'S OWN LENGTH, with infinite track loops (`0xC8` .. `0xCA`) repeated ONCE.
  //
  // `lastTick` and this differ exactly when a track loops for ever: such a track is padded up to this
  // length, so `lastTick` is still the music's length, and a caller that has to name the loop end --
  // `Player::load` does -- must use THIS rather than the padded maximum. Deriving the loop end from the
  // padded timeline instead would stretch the loop past the music instead of closing it at the end of
  // one pass. Equal to `lastTick` for a sequence with no `0xCA`.
  std::int32_t musicLastTick = 0;

  [[nodiscard]] std::size_t trackCount() const noexcept { return tracks.size(); }
  [[nodiscard]] bool truncated() const noexcept {
    for (const auto& t : tracks) {
      if (t.truncated) return true;
    }
    return false;
  }
  // The tick this track's events reach, ignoring the other tracks. A view that draws one track needs
  // this rather than `lastTick`, which is the longest track's.
  [[nodiscard]] std::int32_t trackLastTick(std::size_t track) const noexcept {
    if (track >= tracks.size()) return 0;
    std::int32_t last = 0;
    for (const Event& e : tracks[track].events) {
      last = std::max(last, e.tick + std::max(e.duration, 0));
    }
    return last;
  }
};

// Unroll every track's counted loops, exactly as the Player does.
//
// Fixture-free and deterministic: same input, same output, no window, no clock, no allocation beyond
// the returned vectors. That is what makes "the picture matches the audio" an assertion instead of a
// comparison of two screenshots.
[[nodiscard]] ExpandedTimeline buildExpandedTimeline(const Sequence& sequence);

// Where a tick on the MODEL timeline lands on the MUSIC timeline, for the track's own events.
//
// This is the mapping an editor needs to place a playhead, a note or a region on the SAME axis as the
// audio, and it is deliberately keyed on the EVENT OFFSET rather than on the tick: two events can share
// a tick (a control event and the note it affects), and a repeated body has several passes at
// different music ticks, so a tick alone is not an identity.
//
// Returns -1 when the offset is not on this track — which includes an event the expansion DROPPED (a
// 0xC8/0xC9 bracket carries no music of its own and is consumed by the walk rather than emitted).
[[nodiscard]] std::int32_t musicTickForOffset(const ExpandedTimeline& timeline, std::size_t track,
                                              std::uint32_t offset);

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_TIMELINE_EXPAND_H
