#include "akseq/edit/loop_regions.h"

#include <algorithm>
#include <cstddef>

namespace akseq::edit {

using akseq::codec::akao::Event;

std::vector<LoopRegion> loopRegions(const Sequence& sequence) {
  std::vector<LoopRegion> regions;
  // A NEVERLAND (Lufia) DOCUMENT'S 0xC8/0xC9/0xCA ARE SHORT NOTES, NOT LOOP COMMANDS. Short notes are
  // stored as `0x80 | note` (Category::Note, mnemonic "short_note"), so the AKAO walk below fabricated loop
  // regions out of ordinary notes — the same misfiring-opcode class as the FF7 effect tabs (docs/182). The
  // Neverland driver's real loops are its `$FB`/`$FC` commands, which the decoder lands as Category::Loop
  // events and which the playlist-loop law (`LufiaSong::loopStartTick/loopEndTick`) describes; deriving
  // regions from those is a separate piece of work, so this reports none rather than a wrong region. Other
  // drivers are unchanged.
  if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) return regions;
  for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
    const auto& events = sequence.tracks[t].events;
    // A stack of open LoopStarts. The reference uses four layers; more than four open at once is not
    // something the driver can do, so anything deeper is dropped rather than shown as a region that
    // playback would not honour.
    struct Open {
      std::size_t index = 0;
      std::int32_t tick = 0;
      int depth = 0;
    };
    std::vector<Open> open;
    for (std::size_t i = 0; i < events.size(); ++i) {
      const Event& e = events[i];
      if (e.opcode == 0xC8) {
        if (open.size() < 4) {
          open.push_back(Open{i, e.tick, static_cast<int>(open.size())});
        }
        continue;
      }
      if (e.opcode != 0xC9 && e.opcode != 0xCA) continue;
      if (open.empty()) continue;  // a close with no LoopStart: nothing to close
      const Open frame = open.back();
      open.pop_back();
      LoopRegion region;
      region.track = static_cast<std::uint8_t>(t);
      region.startTick = frame.tick;
      region.endTick = e.tick;
      region.depth = frame.depth;
      if (e.opcode == 0xCA) {
        // FF6'S BACK-EDGE IS UNCOUNTED. `$F6 Goto` is taken for ever, which our converter emits as
        // `0xCA LoopAgain`; until this branch existed the reader ignored it, so every FF6 song drew NO loop
        // region at all -- measured on screen as "regions: none" for `303 The Fierce Battle`, whose eight
        // tracks all end this way. There is no count to print, so `count` stays 0 and the view badges the
        // block `#loop`.
        region.uncounted = true;
      } else {
        region.count = e.operand == 0 ? 256 : static_cast<int>(e.operand);
      }
      regions.push_back(region);
    }
  }
  // Order by track and then position, so a caller drawing rows sees each row's regions in time order
  // without sorting again.
  std::stable_sort(regions.begin(), regions.end(), [](const LoopRegion& a, const LoopRegion& b) {
    if (a.track != b.track) return a.track < b.track;
    return a.startTick < b.startTick;
  });
  return regions;
}

bool setLoopCount(Sequence& sequence, const LoopRegion& region, int count) {
  if (region.track >= sequence.tracks.size()) return false;
  // Same refusal as `loopRegions`: a Neverland document's 0xC8/0xC9 bytes are short notes, so the edit
  // below would rewrite a note byte rather than a loop operand. No Lufia region is ever produced, and a
  // caller that hand-builds one is refused rather than silently corrupting the stream.
  if (sequence.driver == akseq::codec::akao::SourceDriver::LufiaSnes) return false;
  // A count of 0 would be "do not play this at all", which is not what a loop count says. 256 is the
  // format's ceiling, reached by writing 0.
  if (count < 1 || count > 256) return false;
  auto& events = sequence.tracks[region.track].events;
  // Walk the same stack the reader does, so the pair found is the pair that was reported. Matching on
  // the region's own start and end ticks as well rejects a stale region whose events have since moved,
  // rather than rewriting whichever pair happens to sit where it used to.
  std::vector<std::size_t> open;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].opcode == 0xC8) {
      if (open.size() < 4) open.push_back(i);
      continue;
    }
    if (events[i].opcode != 0xC9) continue;
    if (open.empty()) continue;
    const std::size_t startIndex = open.back();
    open.pop_back();
    if (events[startIndex].tick != region.startTick || events[i].tick != region.endTick) continue;
    // 256 does not fit in the operand, so the format writes it as 0 and reads 0 back as 256. Writing
    // the low byte of 256 would also give 0, which is why the rule is stated rather than left to fall
    // out of a cast.
    const int raw = count == 256 ? 0 : count;
    events[i].operand = raw;
    events[i].raw[0] = static_cast<std::uint8_t>(raw);
    // `operandBytes` stays 1: the byte count does not change, only its value.
    return true;
  }
  return false;
}

namespace {

// Does this event carry its own advance? Only Note, Tie and Rest do; every control event is instantaneous
// and rides along on the current tick. Same definition as `song_edit`'s, restated rather than shared because
// the two modules must agree about the FORMAT and a helper whose meaning drifted would make them agree about
// the wrong thing.
[[nodiscard]] bool advancesTime(const Event& e) {
  return e.category == codec::akao::Category::Note || e.category == codec::akao::Category::Tie ||
         e.category == codec::akao::Category::Rest;
}

// NOTE: there is deliberately no `reorderable` guard here, unlike `moveNoteStart`.
//
// THAT GUARD EXISTS BECAUSE MOVING A NOTE REORDERS THE BYTE STREAM. This operation does not reorder
// anything: it changes the VALUE of one delta byte, and the delta table encodes every value in one byte, so
// the stream's length and every later offset are unchanged. The events keep their order and their byte
// positions; only the tick the walk reaches at each one changes, which is the point of the edit.
//
// A copy of the guard was written here first and then removed, because an unused check that reads like a
// safety property is worse than no check: it tells the next reader that a looped track cannot be moved,
// which would be false.

[[nodiscard]] bool isTableValue(std::int32_t delta) {
  for (const std::uint16_t v : codec::akao::deltaTimeTable()) {
    if (static_cast<std::int32_t>(v) == delta) return true;
  }
  return false;
}

}  // namespace

Result<LoopMove> moveLoopRegion(Sequence& sequence, const LoopRegion& region,
                                std::int32_t deltaTicks) {
  const auto fail = [](Code code, std::string detail) {
    return Result<LoopMove>{LoopMove{}, Error{code, std::move(detail)}};
  };

  if (region.track >= sequence.tracks.size()) {
    return fail(Code::TrackOutOfRange, "moveLoopRegion: track does not exist");
  }
  if (deltaTicks == 0) {
    // A move of zero is not a failure of the model, but it is not a move either, and reporting it as one
    // would put "moved 0 ticks" in front of a user who just dragged something.
    return fail(Code::UnsupportedValue, "moveLoopRegion: a move of zero ticks is not a move");
  }
  auto& track = sequence.tracks[region.track];
  auto& events = track.events;

  // Find the pair exactly as the reader and `setLoopCount` do, matching the region's own ticks so a stale
  // region cannot rewrite whichever pair now sits where it used to.
  std::size_t startIndex = events.size();
  std::vector<std::size_t> open;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (events[i].opcode == 0xC8) {
      if (open.size() < 4) open.push_back(i);
      continue;
    }
    if (events[i].opcode != 0xC9) continue;
    if (open.empty()) continue;
    const std::size_t candidate = open.back();
    open.pop_back();
    if (events[candidate].tick != region.startTick || events[i].tick != region.endTick) continue;
    startIndex = candidate;
    break;
  }
  if (startIndex == events.size()) {
    return fail(Code::UnsupportedValue,
                "moveLoopRegion: the region no longer matches the model, so it is not moved");
  }

  // The timed event before the LoopStart. Its advance is the ONLY thing that can place the region: the
  // region's start is the running sum up to this point.
  std::size_t pred = startIndex;
  while (pred > 0) {
    --pred;
    if (advancesTime(events[pred])) break;
  }
  if (pred == startIndex || !advancesTime(events[pred])) {
    return fail(Code::UnsupportedValue,
                "moveLoopRegion: the region starts at the track's first timed event, so there is no "
                "earlier advance to change");
  }

  const std::int32_t predDelta = events[pred].deltaTime;
  const std::int32_t predNewWanted = predDelta + deltaTicks;
  // The advance must remain a positive table value: at least the smallest the table holds, and at most the
  // largest.
  if (predNewWanted < 1) {
    return fail(Code::UnsupportedValue,
                "moveLoopRegion: the region would start before its predecessor does");
  }

  // CHOOSE THE REACHABLE VALUE NEAREST THE REQUEST — and if the request is already expressible, it is used
  // exactly, which is the common case and matters because a drag that snapped a reachable distance would
  // feel broken.
  std::int32_t predNew = 0;
  if (isTableValue(predNewWanted)) {
    predNew = predNewWanted;
  } else {
    std::int32_t bestDistance = 0;
    for (const std::uint16_t v : codec::akao::deltaTimeTable()) {
      const std::int32_t candidate = static_cast<std::int32_t>(v);
      const std::int32_t distance =
          candidate > predNewWanted ? candidate - predNewWanted : predNewWanted - candidate;
      if (predNew == 0 || distance < bestDistance) {
        predNew = candidate;
        bestDistance = distance;
      }
    }
  }
  if (predNew == predDelta) {
    return fail(Code::UnsupportedValue,
                "moveLoopRegion: no reachable distance exists for this region's predecessor");
  }

  // Write the advance AND THE BYTE THAT ENCODES IT (audit CORE-02). For a Note/Tie/Rest the length is
  // not in `raw[]` -- it is the low part of the opcode (`opcode = pitchClass * 11 + deltaIndex`,
  // akao_seq.cpp:309), and `akao::encode` writes `e.opcode`. Changing only `deltaTime` left the model
  // and the bytes disagreeing: export re-emitted the old length, and a re-decode produced different
  // ticks from the edited model. The pitch class is preserved and the new delta index is written into
  // its low digit, which is exactly `song_edit`'s `setDelta` rule.
  const auto table = codec::akao::deltaTimeTable();
  int newIndex = -1;
  for (std::size_t i = 0; i < table.size(); ++i) {
    if (static_cast<std::int32_t>(table[i]) == predNew) {
      newIndex = static_cast<int>(i);
      break;
    }
  }
  if (newIndex < 0) {
    return fail(Code::UnsupportedValue,
                "moveLoopRegion: the chosen advance has no delta-table index");
  }
  Event& predecessor = events[pred];
  // Keep the decoder's duration relation (the two-tick gate cut, or none on a slurred/legato track)
  // instead of assuming `duration = delta`, which made the drawn note two ticks too long.
  const int durationAdjustment = predecessor.duration - predecessor.deltaTime;
  const std::uint8_t pitchClass = static_cast<std::uint8_t>(predecessor.opcode / 11u);
  const std::uint8_t newOpcode = static_cast<std::uint8_t>(pitchClass * 11u + newIndex);
  if (newOpcode > 0x99) {  // 0x00..0x99 are the timed note/tie/rest bytes; nothing else advances time
    return fail(Code::UnsupportedValue,
                "moveLoopRegion: the predecessor is not a timed note, tie or rest");
  }
  predecessor.opcode = newOpcode;
  predecessor.deltaTime = predNew;
  predecessor.duration = predNew + durationAdjustment;

  // Rebuild every tick from the running sum. This is what makes the operation coherent: an event's tick IS
  // the sum of the advances before it, so changing one advance moves that event and all after it, and
  // leaving the stored ticks alone would put the model out of step with its own encoding.
  std::int32_t tick = 0;
  for (auto& e : events) {
    tick += e.deltaTime;
    e.tick = tick;
  }
  // The track's declared end follows the same sum (audit CORE-02: it was left stale, so the track length
  // and the loop point disagreed with the events after a move).
  track.endTick = tick;

  LoopMove move;
  move.requestedTicks = deltaTicks;
  move.movedTicks = predNew - predDelta;
  move.tickBefore = region.startTick;
  move.tickAfter = region.startTick + move.movedTicks;
  return Result<LoopMove>{move, {}};
}

}  // namespace akseq::edit
