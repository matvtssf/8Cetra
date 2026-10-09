// DIAGNOSTIC ONLY - not a gate, not registered with CTest.
//
// Instruments the player's counted-loop expansion on one real song, because the expansion in
// Player's constructor is the only code that knows which PASS of a 0xC8..0xC9 loop it is on, and it
// is where a folded timeline would be invisible: every event still carries a plausible tick.
//
// What it prints, for the song given on the command line:
//   * the decoder's own view: per track, the counted loops with their real 0xC9 COUNT and body
//     length in ticks (the count is NOT always absent - docs/10 10.8 says it is, and 102a disproves
//     it 86 times),
//   * a byte-for-byte REPLICA of the constructor's expansion, instrumented for the two caps and for
//     tick monotonicity - an expansion may never emit an event EARLIER than the one before it,
//     because the driver only ever moves forward,
//   * the Player's own loop/limit numbers and the note/cue counts it reaches.
//
// Usage: diag_song <file.minipsf> [out.wav]

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/psf/psf_file.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;

// A byte-for-byte copy of the constructor's expansion loop, with the two caps and the tick
// monotonicity of the output recorded. Any drift between this and player.cpp makes the numbers
// below meaningless, so the body is kept identical, line for line.
struct ExpandReport {
  std::vector<std::vector<Event>> expanded;
  bool hitEventCap = false;
  int loopsRejectedByTickCap = 0;
  std::int64_t worstBackwardStep = 0;   // the largest drop, in ticks, between consecutive events
  std::size_t firstBackwardAt = 0;      // index into expanded[track] of the first backward step
  int firstBackwardTrack = -1;
  std::int32_t firstBackwardFrom = 0;
  std::int32_t firstBackwardTo = 0;
  int tracksWithBackward = 0;
  std::int32_t maxTick = 0;
};

// `mode` selects the reading of the code after a LoopUntil:
//   0 - today's code: the events after the 0xC9 keep the ENCLOSING pass's shift, and the loop's body
//       length is the DECODED tick span.
//   1 - advance the tail to where the last pass ended (VGMTrans re-reads the body and every pass runs
//       its deltas through addTime), but still use the decoded body length.
//   2 - as 1, and measure the body length in the EXPANDED timeline, so a nested counted loop inside
//       the body makes the outer body longer instead of making the passes overlap.
ExpandReport replicateExpansionImpl(const Sequence& sequence, int mode) {
  constexpr std::size_t kMaxUnrolledEvents = 400000;
  constexpr std::int32_t kMaxUnrolledTicks = 1000000;

  ExpandReport report;
  const std::size_t trackCount = sequence.tracks.size();
  report.expanded.resize(trackCount);

  for (std::size_t t = 0; t < trackCount; ++t) {
    const auto& events = sequence.tracks[t].events;
    std::vector<Event>& out = report.expanded[t];

    // The LoopUntil closing the LoopStart at `i`, searching only up to `limit`, so a nested search
    // cannot escape the enclosing body.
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

    // The real tick length of events[begin, end): the decoder's own deltas, with every nested counted
    // loop replaced by its repeated length.
    std::function<std::int64_t(std::size_t, std::size_t)> spanLength =
        [&](std::size_t begin, std::size_t end) -> std::int64_t {
      std::int64_t total = 0;
      std::size_t k = begin;
      while (k < end) {
        const Event& ev = events[k];
        if (ev.opcode == 0xC8) {
          const std::size_t m = matchingC9(k, end);
          if (m < end) {
            total += static_cast<std::int64_t>(countOf(m)) * spanLength(k + 1, m);
            k = m + 1;
            continue;
          }
        }
        if (ev.category == akseq::codec::akao::Category::Note ||
            ev.category == akseq::codec::akao::Category::Tie ||
            ev.category == akseq::codec::akao::Category::Rest) {
          total += ev.deltaTime;
        }
        ++k;
      }
      return total;
    };

    std::function<void(std::size_t, std::size_t, std::int32_t, std::size_t, bool)> expand =
        [&](std::size_t begin, std::size_t end, std::int32_t shift, std::size_t depth,
            bool finalPass) {
          std::size_t i = begin;
          while (i < end && out.size() < kMaxUnrolledEvents) {
            const Event& e = events[i];
            if (finalPass && e.opcode == 0xF0) {
              std::size_t destination = end;
              for (std::size_t k = 0; k < events.size(); ++k) {
                if (events[k].offset == e.target) {
                  destination = k;
                  break;
                }
              }
              if (destination <= i || destination >= end) return;
              i = destination;
              continue;
            }
            if (e.opcode == 0xC8 && depth < 4) {
              const std::size_t j = matchingC9(i, end);
              if (j < end) {
                const std::int64_t bodyLength =
                    mode >= 2 ? spanLength(i + 1, j)
                              : static_cast<std::int64_t>(events[j].tick - e.tick);
                const int count = countOf(j);
                const std::int64_t reach =
                    static_cast<std::int64_t>(shift) + static_cast<std::int64_t>(count) * bodyLength;
                if (bodyLength > 0 && reach <= kMaxUnrolledTicks) {
                  for (int k = 0; k < count; ++k) {
                    expand(i + 1, j, shift + static_cast<std::int32_t>(k * bodyLength), depth + 1,
                           k == count - 1);
                  }
                  if (mode >= 1) {
                    shift += static_cast<std::int32_t>((count - 1) * bodyLength);
                  }
                  i = j + 1;
                  continue;
                }
                ++report.loopsRejectedByTickCap;
              }
            }
            Event copy = e;
            copy.tick = e.tick + shift;
            out.push_back(copy);
            ++i;
          }
          if (out.size() >= kMaxUnrolledEvents) report.hitEventCap = true;
        };
    expand(0, events.size(), 0, 0, false);
  }

  for (std::size_t t = 0; t < trackCount; ++t) {
    const auto& out = report.expanded[t];
    bool backwardHere = false;
    for (std::size_t k = 1; k < out.size(); ++k) {
      if (out[k].tick < out[k - 1].tick) {
        const std::int64_t drop =
            static_cast<std::int64_t>(out[k - 1].tick) - static_cast<std::int64_t>(out[k].tick);
        if (drop > report.worstBackwardStep) report.worstBackwardStep = drop;
        if (!backwardHere) {
          backwardHere = true;
          ++report.tracksWithBackward;
          if (report.firstBackwardTrack < 0) {
            report.firstBackwardTrack = static_cast<int>(t);
            report.firstBackwardAt = k;
            report.firstBackwardFrom = out[k - 1].tick;
            report.firstBackwardTo = out[k].tick;
          }
        }
      }
      report.maxTick = std::max(report.maxTick, out[k].tick + std::max(out[k].duration, 0));
    }
  }
  return report;
}

ExpandReport replicateExpansion(const Sequence& sequence) {
  return replicateExpansionImpl(sequence, 0);
}

// THE CANDIDATE FIX, written exactly as it would go into player.cpp, so the numbers below describe
// the code that will actually ship rather than a model of it.
//
// The rule comes out of the reference implementation rather than out of taste. VGMTrans'
// `EVENT_LOOP_UNTIL` sets `curOffset = loop_begin_loc[loop_layer]` and re-reads the body, and every
// pass runs its note/rest deltas through `addTime()`; so when the counter finally reaches `count`,
// the code after the `LoopUntil` continues from WHERE THE LAST PASS STOPPED - not from where the
// enclosing pass was. The expansion has to carry that shift forward, and the clean way to do it is
// to make the recursive walk RETURN the shift it ended with, because that is exactly the shift the
// next event needs:
//
//   * a body with no nested loop ends one real body-length past its start, so the tail shift is
//     `count * bodyLength - decodedBodyLength` - which is the old `(count-1)*bodyLength` PLUS the
//     correction the nested loops inside the body contribute;
//   * a body cut short by a taken 0xF0 ends at the branch, so the tail shift is where the branch
//     was, which is where the reference jumps from.
ExpandReport expandCandidate(const Sequence& sequence) {
  constexpr std::size_t kMaxUnrolledEvents = 400000;
  constexpr std::int32_t kMaxUnrolledTicks = 1000000;

  ExpandReport report;
  const std::size_t trackCount = sequence.tracks.size();
  report.expanded.resize(trackCount);

  for (std::size_t t = 0; t < trackCount; ++t) {
    const auto& events = sequence.tracks[t].events;
    std::vector<Event>& out = report.expanded[t];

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

    // The real tick length of events[begin,end): the decoded span, with each nested counted loop
    // replacing its own first pass with its repeats. Identical to the shipped helper in player.cpp.
    std::function<std::int64_t(std::int32_t, std::int32_t, std::size_t, std::size_t, std::size_t)>
        realSpan = [&](std::int32_t originTick, std::int32_t endTick, std::size_t begin,
                       std::size_t end, std::size_t depth) -> std::int64_t {
      std::int64_t total = static_cast<std::int64_t>(endTick) - originTick;
      std::size_t k = begin;
      while (k < end) {
        if (events[k].opcode == 0xC8 && depth < 4) {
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

    // Where a walk stopped, and - when a taken 0xF0 sent control outside the region - the event it
    // landed on, because the caller has to resume THERE.
    struct WalkEnd {
      std::int32_t shift = 0;
      std::size_t resumeAt = 0;
      bool jumped = false;
    };

    std::function<WalkEnd(std::size_t, std::size_t, std::int32_t, std::size_t, bool)> expand =
        [&](std::size_t begin, std::size_t end, std::int32_t shift, std::size_t depth,
            bool finalPass) -> WalkEnd {
      std::size_t i = begin;
      while (i < end && out.size() < kMaxUnrolledEvents) {
        const Event& e = events[i];
        if (finalPass && e.opcode == 0xF0) {
          std::size_t destination = end;
          for (std::size_t k = 0; k < events.size(); ++k) {
            if (events[k].offset == e.target) {
              destination = k;
              break;
            }
          }
          if (destination > i) {
            // A JUMP TAKES NO TIME. The destination happens at the same instant as the branch, so
            // the decoded time between the branch and the destination did NOT elapse and has to come
            // off the shift the destination is emitted with.
            const std::int32_t jumpShift =
                shift - static_cast<std::int32_t>(events[destination].tick - e.tick);
            if (destination < end) {
              shift = jumpShift;
              i = destination;
              continue;
            }
            WalkEnd result;
            result.shift = jumpShift;
            result.resumeAt = destination;
            result.jumped = true;
            return result;
          }
        }
        if (e.opcode == 0xC8 && depth < 4) {
          const std::size_t j = matchingC9(i, end);
          if (j < end) {
            const std::int64_t bodyLength =
                realSpan(e.tick, events[j].tick, i + 1, j, depth + 1);
            const int count = countOf(j);
            const std::int64_t reach =
                static_cast<std::int64_t>(shift) + static_cast<std::int64_t>(count) * bodyLength;
            if (bodyLength > 0 && reach <= kMaxUnrolledTicks) {
              bool jumped = false;
              WalkEnd last;
              for (int k = 0; k < count && !jumped; ++k) {
                last = expand(i + 1, j, shift + static_cast<std::int32_t>(k * bodyLength),
                              depth + 1, k == count - 1);
                jumped = last.jumped;
              }
              // A taken branch ended the loop early. The destination is where the walk resumes: if
              // it is inside this region, carry on here; if it is outside it too, hand it further up.
              if (jumped) {
                if (last.resumeAt < end) {
                  shift = last.shift;
                  i = last.resumeAt;
                  continue;
                }
                return last;
              }
              // Otherwise the code after the LoopUntil continues where the LAST pass stopped.
              shift = last.shift;
              i = j + 1;
              continue;
            }
            ++report.loopsRejectedByTickCap;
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
    if (out.size() >= kMaxUnrolledEvents) report.hitEventCap = true;
  }

  for (std::size_t t = 0; t < trackCount; ++t) {
    const auto& out = report.expanded[t];
    bool backwardHere = false;
    for (std::size_t k = 1; k < out.size(); ++k) {
      if (out[k].tick < out[k - 1].tick) {
        const std::int64_t drop =
            static_cast<std::int64_t>(out[k - 1].tick) - static_cast<std::int64_t>(out[k].tick);
        if (drop > report.worstBackwardStep) report.worstBackwardStep = drop;
        if (!backwardHere) {
          backwardHere = true;
          ++report.tracksWithBackward;
          if (report.firstBackwardTrack < 0) {
            report.firstBackwardTrack = static_cast<int>(t);
            report.firstBackwardAt = k;
            report.firstBackwardFrom = out[k - 1].tick;
            report.firstBackwardTo = out[k].tick;
          }
        }
      }
      report.maxTick = std::max(report.maxTick, out[k].tick + std::max(out[k].duration, 0));
    }
  }
  return report;
}

// A trace of the expansion of ONE track's loop decisions and emitted events, so the residual folds
// can be attributed to a specific LoopStart rather than guessed at.
void traceTrack(const Sequence& sequence, std::size_t track, std::int32_t fromTick) {
  const auto& events = sequence.tracks[track].events;
  std::printf("\n== expansion trace, track %zu, events from tick %d ==\n", track + 1, fromTick);
  std::vector<Event> out;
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
  std::function<std::int64_t(std::size_t, std::size_t)> spanLength =
      [&](std::size_t begin, std::size_t end) -> std::int64_t {
    std::int64_t total = 0;
    std::size_t k = begin;
    while (k < end) {
      const Event& ev = events[k];
      if (ev.opcode == 0xC8) {
        const std::size_t m = matchingC9(k, end);
        if (m < end) {
          total += static_cast<std::int64_t>(countOf(m)) * spanLength(k + 1, m);
          k = m + 1;
          continue;
        }
      }
      if (ev.category == akseq::codec::akao::Category::Note ||
          ev.category == akseq::codec::akao::Category::Tie ||
          ev.category == akseq::codec::akao::Category::Rest) {
        total += ev.deltaTime;
      }
      ++k;
    }
    return total;
  };
  std::function<void(std::size_t, std::size_t, std::int32_t, std::size_t, bool, int)> expand =
      [&](std::size_t begin, std::size_t end, std::int32_t shift, std::size_t depth, bool finalPass,
          int pass) {
        std::size_t i = begin;
        while (i < end) {
          const Event& e = events[i];
          if (e.opcode == 0xC8) {
            const std::size_t j = matchingC9(i, end);
            if (j < end) {
              const std::int64_t bodyLength = spanLength(i + 1, j);
              const int count = countOf(j);
              std::printf(
                  "  d=%zu pass=%d C8 +0x%X tick %d  body(real) %lld  decoded %d  count %d -> "
                  "tail shift += %lld\n",
                  depth, pass, e.offset, e.tick, static_cast<long long>(bodyLength),
                  events[j].tick - e.tick, count,
                  static_cast<long long>((count - 1) * bodyLength));
              for (int k = 0; k < count; ++k) {
                expand(i + 1, j, shift + static_cast<std::int32_t>(k * bodyLength), depth + 1,
                       k == count - 1, k);
              }
              shift += static_cast<std::int32_t>((count - 1) * bodyLength);
              i = j + 1;
              continue;
            }
          }
          Event copy = e;
          copy.tick = e.tick + shift;
          if (!out.empty() && copy.tick < out.back().tick) {
            std::printf("  *** FOLD d=%zu pass=%d: +0x%X op 0x%02X tick %d after +0x%X tick %d\n",
                        depth, pass, copy.offset, copy.opcode, copy.tick, out.back().offset,
                        out.back().tick);
          }
          out.push_back(copy);
          ++i;
        }
      };
  expand(0, events.size(), 0, 0, false, 0);
  std::printf("  last 24 events with tick >= %d:\n", fromTick);
  std::size_t first = out.size();
  for (std::size_t k = 0; k < out.size(); ++k) {
    if (out[k].tick >= fromTick) {
      first = k;
      break;
    }
  }
  const std::size_t start = first > 24 ? first - 24 : 0;
  for (std::size_t k = start; k < out.size(); ++k) {
    std::printf("      [%zu] tick %7d op 0x%02X off +0x%X\n", k, out[k].tick, out[k].opcode,
                out[k].offset);
  }
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: diag_song <file.minipsf> [out.wav]\n");
    return 2;
  }
  const std::filesystem::path path = argv[1];

  auto chain = akseq::psf::loadChain(path);
  if (!chain.ok()) {
    std::printf("error: chain: %s: %s\n", akseq::base::codeName(chain.error.code),
                chain.error.detail.c_str());
    return 1;
  }
  auto program = akseq::psf::flatten(chain.value);
  if (!program.ok()) {
    std::printf("error: flatten: %s\n", program.error.detail.c_str());
    return 1;
  }
  auto decoded = akseq::codec::akao::decode(program.value.image, program.value.loadVma);
  if (!decoded.ok()) {
    std::printf("error: decode: %s\n", decoded.error.detail.c_str());
    return 1;
  }
  const Sequence& seq = decoded.value;

  std::printf("song        : %s\n", path.filename().string().c_str());
  std::printf("tracks      : %zu   notes(decoded): %zu   ppqn %d\n", seq.tracks.size(),
              seq.noteCount, seq.ppqn);
  if (auto tag = chain.value.back().tags.find("length"); tag) {
    std::printf("tag length  : %s\n", tag->c_str());
  }
  if (auto tag = chain.value.back().tags.find("fade"); tag) {
    std::printf("tag fade    : %s\n", tag->c_str());
  }

  // ---- the decoder's own view ------------------------------------------------------------------
  std::size_t totalC9 = 0;
  std::size_t c9WithRealCount = 0;
  int maxCount = 0;
  int minCount = 1000;
  std::printf("\n== decode: per track ==\n");
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& tr = seq.tracks[t];
    std::size_t c8 = 0;
    std::size_t c9 = 0;
    for (const auto& e : tr.events) {
      if (e.opcode == 0xC8) ++c8;
      if (e.opcode == 0xC9) {
        ++c9;
        ++totalC9;
        if (e.operand != 0) {
          ++c9WithRealCount;
          maxCount = std::max(maxCount, static_cast<int>(e.operand));
          minCount = std::min(minCount, static_cast<int>(e.operand));
        }
      }
    }
    std::printf(
        "track %2zu  off +0x%-6X events %4zu endTick %6d %-9s loopPoint +0x%-5X loopEnd +0x%-5X "
        "C8 %zu C9 %zu\n",
        t + 1, tr.offset, tr.events.size(), tr.endTick,
        tr.reachedEnd ? "end" : (tr.loops ? "loop" : "unresolved"), tr.loopPoint, tr.loopEnd, c8, c9);
  }
  if (c9WithRealCount == 0) minCount = 0;
  std::printf("C9 total    : %zu, of which a REAL non-zero count: %zu (counts %d..%d)\n", totalC9,
              c9WithRealCount, minCount, maxCount);

  // The counted loops that move the timeline most: (count-1) * bodyLength is exactly the amount the
  // events after the LoopUntil are misplaced by if the tail is not shifted with the last pass.
  std::printf("\n== decode: the 12 counted loops with the largest (count-1)*bodyLength ==\n");
  struct LoopInfo {
    std::size_t track;
    std::int32_t startTick;
    std::int32_t bodyLength;
    int count;
    std::int64_t shift;
  };
  std::vector<LoopInfo> loops;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& ev = seq.tracks[t].events;
    for (std::size_t i = 0; i < ev.size(); ++i) {
      if (ev[i].opcode != 0xC8) continue;
      int nest = 0;
      for (std::size_t j = i + 1; j < ev.size(); ++j) {
        if (ev[j].opcode == 0xC8) {
          ++nest;
        } else if (ev[j].opcode == 0xC9) {
          if (nest == 0) {
            const int count = ev[j].operand == 0 ? 256 : ev[j].operand;
            loops.push_back(LoopInfo{t, ev[i].tick, ev[j].tick - ev[i].tick, count,
                                     static_cast<std::int64_t>(count - 1) *
                                         static_cast<std::int64_t>(ev[j].tick - ev[i].tick)});
            break;
          }
          --nest;
        }
      }
    }
  }
  std::sort(loops.begin(), loops.end(),
            [](const LoopInfo& a, const LoopInfo& b) { return a.shift > b.shift; });
  for (std::size_t i = 0; i < std::min<std::size_t>(12, loops.size()); ++i) {
    std::printf("  track %2zu  C8 tick %6d  body %5d ticks  count %3d  -> tail misplaced by %6lld "
                "ticks\n",
                loops[i].track + 1, loops[i].startTick, loops[i].bodyLength, loops[i].count,
                static_cast<long long>(loops[i].shift));
  }

  // ---- the expansion ---------------------------------------------------------------------------
  const ExpandReport report = replicateExpansion(seq);
  std::printf("\n== expansion (replica of player.cpp) ==\n");
  std::size_t expandedTotal = 0;
  for (std::size_t t = 0; t < report.expanded.size(); ++t) {
    expandedTotal += report.expanded[t].size();
  }
  std::printf("events      : decoded %zu -> expanded %zu  (cap %s)\n", [&] {
    std::size_t n = 0;
    for (const auto& tr : seq.tracks) n += tr.events.size();
    return n;
  }(), expandedTotal, report.hitEventCap ? "HIT 400000" : "not hit");
  std::printf("tick cap    : loops refused by the 1000000-tick cap: %d\n",
              report.loopsRejectedByTickCap);
  std::printf("expanded maxTick: %d\n", report.maxTick);
  std::printf("MONOTONICITY: %d track(s) emit an event EARLIER than the one before it\n",
              report.tracksWithBackward);
  if (report.firstBackwardTrack >= 0) {
    const auto& out = report.expanded[static_cast<std::size_t>(report.firstBackwardTrack)];
    std::printf("  first at track %d, expanded index %zu: tick %d -> %d (a step BACK of %lld)\n",
                report.firstBackwardTrack + 1, report.firstBackwardAt,
                report.firstBackwardFrom, report.firstBackwardTo,
                static_cast<long long>(report.firstBackwardFrom) - report.firstBackwardTo);
    const std::size_t from = report.firstBackwardAt > 3 ? report.firstBackwardAt - 3 : 0;
    for (std::size_t k = from; k < std::min(out.size(), report.firstBackwardAt + 3); ++k) {
      std::printf("      [%zu] tick %7d op 0x%02X off +0x%X\n", k, out[k].tick, out[k].opcode,
                  out[k].offset);
    }
  }
  std::printf("  worst backward step: %lld ticks\n",
              static_cast<long long>(report.worstBackwardStep));

  // The same expansion with the tail advanced to where the last pass ended. If that reading is the
  // driver's, three things must become true at once, and none of them is fitted:
  //   * no track emits an event earlier than the one before it,
  //   * the song's own length grows, because the repeated passes are real time,
  //   * each track's main-loop PERIOD (its 0xEE jump tick minus its loop-point tick) is shared with
  //     the other tracks, because a song that loops has to line up with itself.
  const ExpandReport fixed = replicateExpansionImpl(seq, 1);
  const ExpandReport fixedNest = replicateExpansionImpl(seq, 2);
  std::printf("\n== the same expansion, with the tail advanced to the end of the last pass ==\n");
  std::size_t fixedTotal = 0;
  for (const auto& tr : fixed.expanded) fixedTotal += tr.size();
  std::printf("events      : expanded %zu  (cap %s)\n", fixedTotal,
              fixed.hitEventCap ? "HIT 400000" : "not hit");
  std::printf("tick cap    : loops refused: %d\n", fixed.loopsRejectedByTickCap);
  std::printf("MONOTONICITY: %d track(s) emit an event EARLIER than the one before it (worst %lld)\n",
              fixed.tracksWithBackward, static_cast<long long>(fixed.worstBackwardStep));
  std::printf("maxTick     : %d -> %d  (%.3f s -> %.3f s of music)\n", report.maxTick,
              fixed.maxTick,
              static_cast<double>(report.maxTick) / (seq.ppqn * 99.824 / 60.0),
              static_cast<double>(fixed.maxTick) / (seq.ppqn * 99.824 / 60.0));
  std::size_t nestTotal = 0;
  for (const auto& tr : fixedNest.expanded) nestTotal += tr.size();
  std::printf("\n== and with the body length measured in the EXPANDED timeline (nested loops) ==\n");
  std::printf("events      : expanded %zu  (cap %s)\n", nestTotal,
              fixedNest.hitEventCap ? "HIT 400000" : "not hit");
  std::printf("tick cap    : loops refused: %d\n", fixedNest.loopsRejectedByTickCap);
  std::printf("MONOTONICITY: %d track(s) emit an event EARLIER than the one before it (worst %lld)\n",
              fixedNest.tracksWithBackward,
              static_cast<long long>(fixedNest.worstBackwardStep));
  std::printf("maxTick     : %d\n", fixedNest.maxTick);
  if (fixedNest.firstBackwardTrack >= 0) {
    const auto& out = fixedNest.expanded[static_cast<std::size_t>(fixedNest.firstBackwardTrack)];
    std::printf("  first at track %d index %zu: tick %d -> %d\n", fixedNest.firstBackwardTrack + 1,
                fixedNest.firstBackwardAt, fixedNest.firstBackwardFrom,
                fixedNest.firstBackwardTo);
    const std::size_t from = fixedNest.firstBackwardAt > 3 ? fixedNest.firstBackwardAt - 3 : 0;
    for (std::size_t k = from;
         k < std::min(out.size(), fixedNest.firstBackwardAt + 3); ++k) {
      std::printf("      [%zu] tick %7d op 0x%02X off +0x%X\n", k, out[k].tick, out[k].opcode,
                  out[k].offset);
    }
  }

  const ExpandReport candidate = expandCandidate(seq);
  std::printf("\n== CANDIDATE FIX: the recursive walk returns the shift it ended with ==\n");
  std::size_t candidateTotal = 0;
  for (const auto& tr : candidate.expanded) candidateTotal += tr.size();
  std::printf("events      : expanded %zu  (cap %s)\n", candidateTotal,
              candidate.hitEventCap ? "HIT 400000" : "not hit");
  std::printf("tick cap    : loops refused: %d\n", candidate.loopsRejectedByTickCap);
  std::printf("MONOTONICITY: %d track(s) emit an event EARLIER than the one before it (worst %lld)\n",
              candidate.tracksWithBackward, static_cast<long long>(candidate.worstBackwardStep));
  std::printf("maxTick     : %d\n", candidate.maxTick);

  std::printf("\n== per track: where the main loop restarts, in each reading ==\n");
  std::printf("  (the tick of the first event at or after the track's loopPoint, so a loop point that\n");
  std::printf("   IS a LoopStart instruction is measured from the body it opens)\n");
  std::printf("  trk   decoded   CURRENT  CANDIDATE   EEjump(cur/cand)\n");
  int curDistinct = 0;
  int candDistinct = 0;
  std::int32_t curMin = 0, curMax = 0, candMin = 0, candMax = 0;
  std::vector<std::int32_t> curStarts, candStarts;
  for (std::size_t t = 0; t < seq.tracks.size(); ++t) {
    const auto& tr = seq.tracks[t];
    // The first decoded event at or after the loop point is always emitted, even when the loop point
    // itself is a LoopStart (which the expansion consumes rather than emits).
    std::uint32_t probe = 0;
    std::int32_t probeDecoded = -1;
    bool found = false;
    for (const auto& e : tr.events) {
      if (e.offset >= tr.loopPoint) {
        probe = e.offset;
        probeDecoded = e.tick;
        found = true;
        break;
      }
    }
    const auto tickOf = [&](const ExpandReport& r) -> std::int32_t {
      for (const auto& e : r.expanded[t]) {
        if (e.offset == probe) return e.tick;
      }
      return -1;
    };
    const auto eeOf = [&](const ExpandReport& r) -> std::int32_t {
      std::int32_t last = -1;
      for (const auto& e : r.expanded[t]) {
        if (e.opcode == 0xEE) last = e.tick;
      }
      return last;
    };
    const std::int32_t cur = found ? tickOf(report) : -1;
    const std::int32_t cand = found ? tickOf(candidate) : -1;
    std::printf("  %3zu   %7d   %7d  %9d   %7d / %d\n", t + 1, probeDecoded, cur, cand,
                eeOf(report), eeOf(candidate));
    if (cur >= 0) {
      curStarts.push_back(cur);
      if (curStarts.size() == 1) curMin = curMax = cur;
      curMin = std::min(curMin, cur);
      curMax = std::max(curMax, cur);
    }
    if (cand >= 0) {
      candStarts.push_back(cand);
      if (candStarts.size() == 1) candMin = candMax = cand;
      candMin = std::min(candMin, cand);
      candMax = std::max(candMax, cand);
    }
  }
  const auto distinct = [](std::vector<std::int32_t> v) {
    std::sort(v.begin(), v.end());
    return static_cast<int>(std::unique(v.begin(), v.end()) - v.begin());
  };
  curDistinct = distinct(curStarts);
  candDistinct = distinct(candStarts);
  std::printf("  loop-start ticks: CURRENT %d distinct of %zu (spread %d) | CANDIDATE %d distinct of "
              "%zu (spread %d)\n",
              curDistinct, curStarts.size(), curStarts.empty() ? 0 : curMax - curMin, candDistinct,
              candStarts.size(), candStarts.empty() ? 0 : candMax - candMin);

  if (argc > 4) {
    traceTrack(seq, static_cast<std::size_t>(std::atoi(argv[4])), atoi(argv[3]));
    return 0;
  }

  // ---- the Player ------------------------------------------------------------------------------
  akseq::play::PlayerOptions options;
  options.image = program.value.image;
  if (auto bank = akseq::play::AkaoBank::find(program.value.image)) {
    options.bank = std::make_shared<const akseq::play::AkaoBank>(std::move(*bank));
  }
  const bool looping = argc > 3 ? std::string(argv[3]) != "noloop" : true;
  options.loop = looping;
  if (auto tag = chain.value.back().tags.find("length"); tag) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.playbackSeconds = *parsed;
  }
  if (auto tag = chain.value.back().tags.find("fade"); tag) {
    if (const auto parsed = akseq::psf::parseTagSeconds(*tag)) options.fadeSeconds = *parsed;
  }
  // A DIFFERENTIAL RENDER, driven by the environment so the argument list stays as it was.
  // AKSEQ_NO_OVERLAY=1 renders with the 0xF4 layer suppressed. That render differs from a normal one ONLY
  // in the overlay, so the two files subtract to leave the crossfade's own contribution - which is the
  // one measure that isolates it, because brightness over time is dominated by the arrangement (the
  // control showed a song with no 0xF4 at all swinging 10x where the overlay song swings 2.3x).
  if (const char* noOverlay = std::getenv("AKSEQ_NO_OVERLAY");
      noOverlay != nullptr && *noOverlay != '0') {
    options.disableOverlay = true;
    std::printf("overlay     : SUPPRESSED (AKSEQ_NO_OVERLAY)\n");
  }

  akseq::play::Player player(seq, options);
  std::printf("\n== player ==\n");
  std::printf("loop        : %s  ticks %d..%d  (%s)\n",
              player.hasLoop() ? "yes" : "no counted loop", player.loopStartTick(),
              player.loopEndTick(), player.looping() ? "on" : "off");
  std::printf("bpm         : %.3f   sequence %.3f s   window %.3f s\n", player.effectiveBpm(),
              player.secondsAtTick(report.maxTick), player.totalSeconds());

  // ---- THE 0xF6/0xF7 CROSSFADE, MEASURED ON THE REAL SONG -----------------------------------------
  //
  // WHY THIS IS HERE. The crossfade is a VOLUME effect: it rides the two layers' volume registers
  // against each other while both envelopes carry on untouched. So `voiceLevel` cannot see it, and
  // neither can the reference - PSF-SPU-Player's MCP exposes open_song, list_voices, top_sliding_voice
  // and pitch_trajectory and NO volume trajectory, despite its own census showing VOLL/VOLR written
  // 6272 times in 12 seconds. `voiceVolume` is the only read of those registers that exists, so the
  // measurement has to be taken here, on the real song with the real bank.
  //
  // It uses its OWN Player so the render below is untouched, and it prints a trajectory rather than a
  // verdict: the SHAPE is the evidence. Track 1's balance starts at 32 and fades to 96 over 180 ticks
  // (about 3.2 s at 71.3 BPM), so the primary should start well above the layer and the layer should
  // overtake it. A flat pair means the automation is not reaching the registers at all.
  {
    akseq::play::Player probe(seq, options);
    std::printf("\n== overlay crossfade (probe player, track 1) ==\n");
    // WHICH ARTICULATION EACH LAYER PLAYS, READ AFTER THE CUES HAVE RUN. The first version of this print
    // sat BEFORE the render loop and reported art 0 for every track, which looked like the secondary
    // operand never being read - a fault that was not there. `overlayProgramOfTrack_` is set BY THE CUE,
    // so any read of it before playback returns the constructor's 0. Measuring state at the wrong time is
    // indistinguishable from measuring it wrong, and it cost a full round's conclusion here.
    std::printf("     t    layers  primary  layer   favours\n");
    const std::size_t step = 22050;  // 0.5 s
    for (int i = 0; i < 26; ++i) {
      std::vector<std::int16_t> buf(step * 2, 0);
      probe.render(buf.data(), step);
      const std::uint8_t layer = probe.overlayVoiceOf(0);
      const int pv = probe.voiceVolume(0);
      const int lv = layer < 24 ? probe.voiceVolume(layer) : 0;
      std::printf("  %5.1fs      %zu   %6d  %5d   %s\n", (i + 1) * 0.5, probe.overlayLayersOpen(), pv,
                  lv, pv > 0 ? (lv > pv ? "layer" : "primary") : "silent");
    }
    // NOW, after the cues have run. 83 is the song's secondary operand (`F4 84 83`); 84 would mean the
    // secondary operand was never read and the layer is doubling the primary's own sample.
    for (std::size_t t = 0; t < 5; ++t) {
      std::printf("  track %zu: layer art %u (expect 83)\n", t + 1,
                  static_cast<unsigned>(probe.overlayArticulationOf(t)));
    }
  }

  const std::size_t total = static_cast<std::size_t>(player.totalSeconds() * 44100.0);
  std::vector<std::int16_t> pcm(total * 2, 0);
  const std::size_t chunk = 44100;
  std::size_t done = 0;
  while (done + chunk <= total) {
    player.render(pcm.data() + done * 2, chunk);
    done += chunk;
  }
  if (done < total) player.render(pcm.data() + done * 2, total - done);
  std::printf("notes       : %llu triggered, %llu ended, %llu drum, %zu kit(s)\n",
              static_cast<unsigned long long>(player.notesTriggered()),
              static_cast<unsigned long long>(player.notesEnded()),
              static_cast<unsigned long long>(player.drumNotesTriggered()), player.drumKitsFound());
  std::printf("cues        : %llu applied   loop wraps %llu\n",
              static_cast<unsigned long long>(player.cuesApplied()),
              static_cast<unsigned long long>(player.loopCount()));

  if (argc > 2) {
    if (akseq::play::writeWav(argv[2], pcm, 44100)) {
      std::printf("wrote       : %s\n", argv[2]);
    } else {
      std::printf("error: cannot write %s\n", argv[2]);
      return 1;
    }
  }
  return 0;
}
