#include "akseq/play/timeline_expand.h"

#include <functional>
#include <utility>

namespace akseq::play {
namespace {

using codec::akao::kLoopStackDepth;

}  // namespace

ExpandedTimeline buildExpandedTimeline(const Sequence& sequence) {
  ExpandedTimeline timeline;
  const std::size_t trackCount = sequence.tracks.size();
  timeline.tracks.resize(trackCount);

  // ---- AN INFINITE TRACK LOOP, `0xC8` .. `0xCA`, REPEATS AND WAS NOT REPEATED ------------------
  //
  // `0xC9 LoopUntil` carries a count and is unrolled below; `0xCA LoopAgain` means "return to the
  // enclosing LoopStart FOR EVER", and until now this walk consumed the bracket, emitted the body once
  // and left the track silent for the rest of the song. MEASURED DEFECT (scratch/ff6/tremolo.py,
  // gau_loopfix.psf against the user's VGMTrans MIDI of Gau's theme): the two nylon-guitar tracks carry
  // a `0xC8` at tick 48 and a `0xCA` at 3012, i.e. a 2964-tick tremolo figure that the CARTRIDGE
  // repeats for the whole song -- VGMTrans' program-34 track sounds from tick 1536 to 6092 continuously
  // (1024 notes) while our render fell silent at 47 s, the moment the single pass ended. The
  // FF5/FF6 converters emit exactly this pair for every looping track (docs/44: 294 tracks in FF5 alone),
  // so it is the COMMON case for both games rather than a corner.
  //
  // HOW MANY PASSES IS MEASURED, NOT GUESSED. A track repeats until the music's own length, which is the
  // length of the walk WITHOUT any infinite repeat -- so the walk runs twice when the sequence carries a
  // `0xCA`: once to learn the music's length, once to fill it. `musicLastTick` reports that length, and
  // it is what a caller must loop at: the padded passes below run PAST it (the last pass is cut) and
  // reading the loop end off the padded timeline would stretch the loop instead of closing it.
  bool anyInfiniteLoop = false;
  for (const auto& track : sequence.tracks) {
    for (const Event& e : track.events) {
      if (e.opcode == 0xCA) {
        anyInfiniteLoop = true;
        break;
      }
    }
    if (anyInfiniteLoop) break;
  }

  // One track's walk. `repeatInfinite` is false for the measuring pass and true for the final one;
  // `musicEnd` is the length the final pass fills to.
  const auto walkTrack = [&](std::size_t t, bool repeatInfinite,
                             std::int32_t musicEnd) -> std::vector<Event> {
    const auto& events = sequence.tracks[t].events;
    std::vector<Event> out;

    // The LoopUntil closing the LoopStart at `i`, searching only as far as `limit`, so a nested search
    // cannot escape the body it is looking inside.
    const auto matchingC9 = [&](std::size_t i, std::size_t limit) -> std::size_t {
      int nest = 0;
      for (std::size_t j = i + 1; j < limit; ++j) {
        if (events[j].opcode == 0xC8) {
          ++nest;
        } else if (events[j].opcode == 0xC9) {
          if (nest == 0) return j;
          --nest;
        }
      }
      return limit;
    };
    const auto countOf = [&](std::size_t c9) {
      return events[c9].operand == 0 ? 256 : events[c9].operand;
    };
    // The closer of the LoopStart at `i`: a `0xC9 LoopUntil` (counted) or a `0xCA LoopAgain` (for
    // ever). Same nesting rule as `matchingC9`, which `realSpan` keeps using: a nested body's length is
    // its decoded span, because the passes a nested infinite loop adds are not known while measuring.
    const auto matchingCloser = [&](std::size_t i, std::size_t limit)
        -> std::pair<std::size_t, bool> {
      int nest = 0;
      for (std::size_t j = i + 1; j < limit; ++j) {
        if (events[j].opcode == 0xC8) {
          ++nest;
        } else if (events[j].opcode == 0xC9) {
          if (nest == 0) return {j, false};
          --nest;
        } else if (events[j].opcode == 0xCA && nest == 0) {
          return {j, true};
        }
      }
      return {limit, false};
    };

    // The real tick length of events[begin,end), whose decoded ends sit at `originTick` and `endTick`.
    //
    // Two readings were wrong before this one, and both are worth recording:
    //   * the DECODED span alone (`endTick - originTick`) is only the first pass, so a counted loop
    //     nested inside the body made the outer passes overlap;
    //   * summing the events' `deltaTime` instead gave the right answer for every real sequence, but
    //     it broke a synthetic one whose ticks and deltas disagree - and a test fixture that disagrees
    //     with itself is not a reason to change the formula, it is a reason not to depend on the
    //     disagreement. The decoded SPAN is what a region's length means, so it is the base here, and
    //     each nested counted loop replaces its own first pass with its repeats.
    std::function<std::int64_t(std::int32_t, std::int32_t, std::size_t, std::size_t, std::size_t)>
        realSpan = [&](std::int32_t originTick, std::int32_t endTick, std::size_t begin,
                       std::size_t end, std::size_t depth) -> std::int64_t {
      std::int64_t total = static_cast<std::int64_t>(endTick) - originTick;
      std::size_t k = begin;
      while (k < end) {
        if (events[k].opcode == 0xC8 && depth < kLoopStackDepth) {
          const std::size_t m = matchingC9(k, end);
          if (m < end) {
            const std::int64_t nestedDecoded =
                static_cast<std::int64_t>(events[m].tick - events[k].tick);
            total += static_cast<std::int64_t>(countOf(m)) *
                         realSpan(events[k].tick, events[m].tick, k + 1, m, depth + 1) -
                     nestedDecoded;
            k = m + 1;
            continue;
          }
        }
        ++k;
      }
      return total;
    };

    // Where a walk stopped: the shift in force there, and - when a taken 0xF0 sent control outside the
    // region - the event it landed on, because the caller has to resume THERE.
    struct WalkEnd {
      std::int32_t shift = 0;
      std::size_t resumeAt = 0;
      bool jumped = false;
    };

    // ---- THE SHIFT HAS TO BE CARRIED PAST THE LOOP -------------------------------------------
    //
    // This walk used to leave `shift` untouched where a loop ended, and that FOLDED THE TIMELINE: the
    // events after a LoopUntil were emitted at the ENCLOSING pass's shift, i.e. earlier than events the
    // loop had already emitted. Measured over the FF7 set, 62 of 90 songs produced a track whose events
    // went backwards in time - 102a in 14 of its 16 tracks, with a worst step of 9928 ticks, and 414
    // Jenova Absolute at 14640. That is what "desyncs and does not match the original" is.
    //
    // The reference settles what the shift must be: VGMTrans' `EVENT_LOOP_UNTIL` sets
    // `curOffset = loop_begin_loc[loop_layer]` and RE-READS the body, and every pass runs its note and
    // rest deltas through `addTime()`. So when the counter finally reaches `count`, the code after the
    // LoopUntil continues from where the LAST pass stopped, not from where the enclosing pass was.
    // Returning the shift in force at the end of a region IS that quantity, and it composes through
    // nesting without needing a second address space.
    //
    // Two consequences that are part of the same rule rather than separate fixes:
    //   * the body length used for the pass step is its length in the EXPANDED timeline (spanLength),
    //     so a nested loop inside a body pushes the outer passes apart instead of overlapping them;
    //   * a taken 0xF0 is a JUMP, and a jump takes no time. Its destination happens at the same instant
    //     as the branch, so the decoded time between the branch and the destination did NOT elapse and
    //     has to come off the shift the destination is emitted with. Without that, 102a's single 0xF0
    //     left its track's tail 192 ticks late and its loop point 192 ticks off every other track's -
    //     which is how the remaining error was found.
    std::function<WalkEnd(std::size_t, std::size_t, std::int32_t, std::size_t, bool)> expand =
        [&](std::size_t begin, std::size_t end, std::int32_t shift, std::size_t depth,
            bool finalPass) -> WalkEnd {
      std::size_t i = begin;
      while (i < end && out.size() < kMaxUnrolledEvents) {
        const Event& e = events[i];
        // 0xF0 LoopBranch IS TAKEN ON THE FINAL PASS, and ours was grouped with 0xEF - the
        // CPU-conditional, which really is skipped. See decodeTrack and docs/11 12.11.
        //
        // It sits INSIDE a 0xC8..0xC9 loop and jumps PAST that loop's own 0xC9, so on every pass
        // but the last the code after it runs, and on the last pass it does not. Playing it anyway
        // put about 188 ticks of note, tie and rests into every final pass of every such loop -
        // which is the user's "desyncing and breaking like crazy". 110 Fighting has three of them
        // and 120 Still More Fighting four.
        if (finalPass && e.opcode == 0xF0) {
          // The destination is a BYTE OFFSET and the events carry their own, so it needs no second
          // address space. `events.size()` is the "not found" sentinel, not `end`: a target with no
          // event on it must not be indexed.
          std::size_t destination = events.size();
          for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].offset == e.target) {
              destination = k;
              break;
            }
          }
          if (destination < events.size() && destination > i) {
            // A JUMP TAKES NO TIME. The destination happens when the branch does.
            const std::int32_t jumpShift =
                shift - static_cast<std::int32_t>(events[destination].tick - e.tick);
            if (destination < end) {
              shift = jumpShift;
              i = destination;
              continue;
            }
            // The destination is outside this body: the body ends here and the caller resumes at the
            // destination, which is exactly where these branches point.
            WalkEnd result;
            result.shift = jumpShift;
            result.resumeAt = destination;
            result.jumped = true;
            return result;
          }
        }
        if (e.opcode == 0xC8 && depth < kLoopStackDepth) {
          // The LoopUntil closing THIS LoopStart: nesting counts, so the first `0xC9` -- or the first
          // `0xCA` -- at nest depth zero is the match.
          const auto closer = matchingCloser(i, end);
          const std::size_t j = closer.first;
          if (j < end) {
            // The body's length in the EXPANDED timeline: its decoded span, with any counted loop
            // nested inside it replaced by its own repeats.
            const std::int64_t bodyLength =
                realSpan(e.tick, events[j].tick, i + 1, j, depth + 1);
            // A `0xC9` says how many passes. A `0xCA` says FOR EVER, so its count comes from the
            // music's length, rounded UP so the last, partial pass is emitted and then cut.
            int count = 0;
            if (closer.second) {
              // An interior `0xC8..0xCA` (followed by timed continuation/ending events in this track,
              // such as Chrono Trigger 102's `$FA` exit bridge/ending) is kept as ONE pass so padding
              // does not repeat the loop body across and overwrite the continuation. Only a terminal
              // `0xC8..0xCA` fills out to `musicEnd`.
              bool timedAfterCloser = false;
              for (std::size_t k = j + 1; k < end; ++k) {
                if (events[k].deltaTime > 0 || events[k].duration > 0) {
                  timedAfterCloser = true;
                  break;
                }
              }
              if (!repeatInfinite || timedAfterCloser || bodyLength <= 0) {
                count = 1;  // the measuring pass or an interior loop: one pass preserves any coda
              } else {
                const std::int64_t wanted =
                    static_cast<std::int64_t>(musicEnd) - (static_cast<std::int64_t>(e.tick) + shift);
                count = static_cast<int>(wanted <= 0 ? 1 : (wanted + bodyLength - 1) / bodyLength);
              }
            } else {
              count = countOf(j);
            }
            const std::int64_t reach =
                static_cast<std::int64_t>(shift) + static_cast<std::int64_t>(count) * bodyLength;
            if (bodyLength > 0 && reach <= kMaxUnrolledTicks) {
              // AN INFINITE LOOP'S BRACKET IS PART OF THE EXPANDED TIMELINE, unlike a counted one's.
              //
              // The Player derives the song's loop from `Track::loopPoint`, which for FF6 and FF5 is the
              // `0xC8`'s own BYTE OFFSET, and resolves it here by looking that offset up in this list
              // (player.cpp). A counted loop is consumed -- that is right, its bracket carries no music --
              // but consuming an infinite one left the track with no loop at all: the lookup found
              // nothing, `start` stayed unset, and `hasLoop()` was false for every FF6 song. So the
              // bracket is emitted once around the passes, which is also what it means.
              if (closer.second) {
                Event start = events[i];
                start.tick = e.tick + shift;
                out.push_back(start);
              }
              bool jumped = false;
              WalkEnd last;
              for (int k = 0; k < count && !jumped; ++k) {
                // Only the LAST pass is the one on which an 0xF0 inside the body is taken.
                last = expand(i + 1, j, shift + static_cast<std::int32_t>(k * bodyLength),
                              depth + 1, k == count - 1);
                jumped = last.jumped;
              }
              if (jumped) {
                // A taken branch ended the loop early. The destination is where the walk resumes:
                // inside this region, carry on here; outside it as well, hand it further up.
                if (last.resumeAt < end) {
                  shift = last.shift;
                  i = last.resumeAt;
                  continue;
                }
                return last;
              }
              if (closer.second) {
                Event back = events[j];
                back.tick = events[j].tick + last.shift;
                out.push_back(back);
              }
              // THE CODE AFTER THE LoopUntil CONTINUES WHERE THE LAST PASS STOPPED. This is the
              // line the whole fix is: without it the tail is emitted at the enclosing pass's
              // shift and the timeline folds. Verified the other way round: commenting it out
              // makes both new checks in tests/playback_window.cpp fail (6 notes by tick 109
              // instead of 5, and a loop start of 48 instead of 120). The A/B renders of 102a
              // differ, so the fix reaches the audio path.
              shift = last.shift;
              i = j + 1;
              continue;
            }
          }
        }
        Event copy = e;
        copy.tick = e.tick + shift;
        out.push_back(copy);
        ++i;
      }
      WalkEnd result;
      result.shift = shift;
      return result;
    };
    expand(0, events.size(), 0, 0, false);
    return out;
  };

  // PASS 1 -- and the ONLY pass when nothing loops for ever. What it reports is the music's own length:
  // counted repeats are already part of it, an infinite one contributes a single pass.
  std::int32_t musicLastTick = 0;
  for (std::size_t t = 0; t < trackCount; ++t) {
    timeline.tracks[t].sourceTrack = t;
    timeline.tracks[t].events = walkTrack(t, false, 0);
    timeline.tracks[t].truncated = timeline.tracks[t].events.size() >= kMaxUnrolledEvents;
    for (const Event& e : timeline.tracks[t].events) {
      musicLastTick = std::max(musicLastTick, e.tick + std::max(e.duration, 0));
    }
  }
  // Recorded on the timeline, because the loop end is defined by it (player.cpp) and a caller that
  // reads `lastTick` alone cannot tell the music's length from the padded one.
  timeline.musicLastTick = musicLastTick;

  // PASS 2, only for a sequence that loops for ever: fill each infinite loop to that length and CUT
  // the padding there, so a timeline is never longer than the music it describes.
  if (anyInfiniteLoop) {
    for (std::size_t t = 0; t < trackCount; ++t) {
      std::vector<Event> events = walkTrack(t, true, musicLastTick);
      events.erase(std::remove_if(events.begin(), events.end(),
                                  [musicLastTick](const Event& e) {
                                    return e.tick > musicLastTick;
                                  }),
                   events.end());
      timeline.tracks[t].events = std::move(events);
      timeline.tracks[t].truncated = timeline.tracks[t].events.size() >= kMaxUnrolledEvents;
    }
  }

  // The song's length, from the EXPANDED timeline - the extra passes are part of the music.
  //
  // This ordering is the point, and getting it wrong was a real defect: deriving the song's length
  // from the UN-expanded events made the timeline stop at the original end, so the extra passes were
  // built and then never rendered. A synthetic LoopUntil(5) reporting 3 notes exposed it; a song whose
  // loops fill it would simply have sounded short.
  for (const ExpandedTrack& track : timeline.tracks) {
    for (const Event& e : track.events) {
      timeline.lastTick =
          std::max(timeline.lastTick, e.tick + std::max(e.duration, 0));
    }
  }
  return timeline;
}

std::int32_t musicTickForOffset(const ExpandedTimeline& timeline, std::size_t track,
                                std::uint32_t offset) {
  if (track >= timeline.tracks.size()) return -1;
  for (const Event& e : timeline.tracks[track].events) {
    if (e.offset == offset) return e.tick;
  }
  return -1;
}

}  // namespace akseq::play
