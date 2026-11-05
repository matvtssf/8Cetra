// Tests for the MIDI auto-slur planner (midi_slur.h).
//
// WHAT IS PINNED.
//   * the law is PER SOURCE TRACK: two parts that share a MIDI channel never share a decision;
//   * a legato chain is one run, onTick = first note, offTick = LAST NOTE'S END, noteIndexes in tick
//     order into the caller's vector;
//   * THE RELAXATION THAT MAKES THE LAW WORK ON REAL FILES: a small legato OVERLAP between consecutive
//     notes is a slur transition, not polyphony (the user's strings/brass/winds all overlap themselves);
//   * the two structures that DO refuse a track: a chord (two notes starting on one tick) and a held
//     voice under a moving line (the harp shape) - refused whole-track, with an English reason;
//   * a gap ends a run and is counted; maxGapTicks can close it deliberately; minRunNotes raises the bar;
//   * a single note is never a slur; a zero duration costs one tick (the player's clamp);
//   * determinism (same input twice -> same runs and lines) and the empty input.
// Fixture-free.
//
// The real-file numbers behind the law are in the header; this test file is synthetic on purpose, so it
// cannot start passing just because a fixture changed.

#include "akseq/midi/midi_slur.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

using akseq::midi::SlurNote;
using akseq::midi::SlurOptions;
using akseq::midi::SlurPlan;
using akseq::midi::SlurRun;

SlurNote note(int sourceTrack, std::int32_t tick, std::int32_t duration, int key = 60,
              int velocity = 100) {
  SlurNote n;
  n.sourceTrack = sourceTrack;
  n.tick = tick;
  n.duration = duration;
  n.key = key;
  n.velocity = velocity;
  return n;
}

bool linesContain(const SlurPlan& plan, const std::string& needle) {
  for (const std::string& line : plan.lines) {
    if (line.find(needle) != std::string::npos) return true;
  }
  return false;
}

bool sameRun(const SlurRun& a, const SlurRun& b) {
  return a.sourceTrack == b.sourceTrack && a.onTick == b.onTick && a.offTick == b.offTick &&
         a.notes == b.notes && a.noteIndexes == b.noteIndexes;
}

bool samePlan(const SlurPlan& a, const SlurPlan& b) {
  if (a.tracksConsidered != b.tracksConsidered || a.tracksSlurred != b.tracksSlurred ||
      a.tracksRefusedPolyphonic != b.tracksRefusedPolyphonic ||
      a.transitionsRefusedGap != b.transitionsRefusedGap || a.notesSlurred != b.notesSlurred ||
      a.lines != b.lines || a.runs.size() != b.runs.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.runs.size(); ++i) {
    if (!sameRun(a.runs[i], b.runs[i])) return false;
  }
  return true;
}

std::vector<int> indexes(std::initializer_list<int> values) { return std::vector<int>(values); }

}  // namespace

int main() {
  using namespace akseq::midi;

  std::printf("== the default options are the conservative law ==\n");
  {
    const SlurOptions options;
    check(options.maxGapTicks == 0, "the default gap tolerance is zero: spans must touch or overlap");
    check(options.minRunNotes == 2, "the default minimum run is two notes");
  }

  std::printf("== a legato chain is one run, released at the last note's end ==\n");
  {
    const std::vector<SlurNote> notes = {
        note(0, 0, 48, 60), note(0, 48, 48, 64), note(0, 96, 48, 67), note(0, 144, 48, 72)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 1, "four touching notes form one run");
    if (plan.runs.size() == 1) {
      check(plan.runs[0].sourceTrack == 0, "the run names its source track");
      check(plan.runs[0].onTick == 0, "onTick is the first note's onset");
      check(plan.runs[0].offTick == 192, "offTick is the last note's END, not its start");
      check(plan.runs[0].notes == 4, "the run counts its four notes");
      check(plan.runs[0].noteIndexes == indexes({0, 1, 2, 3}),
            "the run maps back to the input indexes in tick order");
      check(static_cast<int>(plan.runs[0].noteIndexes.size()) == plan.runs[0].notes,
            "`notes` and `noteIndexes` agree");
    }
    check(plan.tracksConsidered == 1, "one source track was considered");
    check(plan.tracksSlurred == 1, "the track is reported as slurred");
    check(plan.tracksRefusedPolyphonic == 0, "it is not refused");
    check(plan.notesSlurred == 4, "four notes are slurred");
    check(plan.transitionsRefusedGap == 0, "no gap broke the chain");
  }

  std::printf("== the MIDI legato shape: an overlap between neighbours still slurs ==\n");
  {
    // Measured on the user's file: the strings/brass/winds write legato as a small overlap, not as
    // touching spans. Refusing "any overlap" (the draft law) would slur none of them - the player's own
    // slur condition expects the previous note to still be sounding (player.cpp:1353).
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60), note(0, 40, 48, 64),
                                         note(0, 80, 48, 67)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 1, "three overlapping legato notes form one run");
    if (plan.runs.size() == 1) {
      check(plan.runs[0].notes == 3, "all three notes are in the run");
      check(plan.runs[0].onTick == 0, "onTick is the first note");
      check(plan.runs[0].offTick == 128, "offTick is the last note's END (80 + 48)");
      check(plan.runs[0].noteIndexes == indexes({0, 1, 2}), "note indexes are in tick order");
    }
    check(plan.tracksRefusedPolyphonic == 0, "THE RELAXATION: a legato overlap is not polyphony");
    check(plan.notesSlurred == 3, "all three overlapping notes are slurred");
  }

  std::printf("== a gap ends the run and is counted ==\n");
  {
    const std::vector<SlurNote> notes = {
        note(0, 0, 48, 60), note(0, 48, 48, 64), note(0, 120, 48, 67), note(0, 168, 48, 72)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 2, "a rest between the pairs makes two runs");
    if (plan.runs.size() == 2) {
      check(plan.runs[0].onTick == 0 && plan.runs[0].offTick == 96, "the first run is 0..96");
      check(plan.runs[1].onTick == 120 && plan.runs[1].offTick == 216, "the second run is 120..216");
      check(plan.runs[0].noteIndexes == indexes({0, 1}) &&
                plan.runs[1].noteIndexes == indexes({2, 3}),
            "each run maps back to its own notes");
    }
    check(plan.transitionsRefusedGap == 1, "the one air break is counted");
    check(plan.tracksSlurred == 1, "a track can be slurred in more than one place");
    check(plan.notesSlurred == 4, "all four notes are in some run");
  }

  std::printf("== a chord refuses the whole track (the piano) ==\n");
  {
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60), note(0, 0, 48, 64),
                                         note(0, 96, 48, 67), note(0, 144, 48, 72)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.empty(), "a track with a chord is not slurred at all, not even its legato tail");
    check(plan.tracksRefusedPolyphonic == 1, "the chord is reported as a whole-track refusal");
    check(plan.tracksSlurred == 0, "a refused track is not counted as slurred");
    check(plan.notesSlurred == 0, "no note of a refused track is slurred");
    check(linesContain(plan, "refused"), "the report says the track was refused");
    check(linesContain(plan, "source track 0"), "the report names the source track");
  }

  std::printf("== a held voice under a moving line refuses the track (the harp) ==\n");
  {
    // The first note rings across the next two onsets: two voices sound at once, i.e. harmony, not legato.
    const std::vector<SlurNote> notes = {note(0, 0, 200, 60), note(0, 20, 40, 64),
                                         note(0, 60, 40, 67)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.empty(), "the harp shape is refused");
    check(plan.tracksRefusedPolyphonic == 1, "the held voice is reported as a polyphonic refusal");
    check(linesContain(plan, "still sounds"), "the report names the note that is still sounding");
    check(linesContain(plan, "source track 0"), "the report names the source track");
  }

  std::printf("== a single note is never a slur ==\n");
  {
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.empty(), "one note has nothing to be retuned from");
    check(plan.tracksRefusedPolyphonic == 0, "a single note is not a refusal");
    check(plan.tracksConsidered == 1, "the track is still considered");
    check(linesContain(plan, "eligible, no run"), "the report says the track was eligible but had no run");
  }

  std::printf("== two source tracks are decided independently ==\n");
  {
    // Track 0 is a chord; track 1 is a legato pair. The chord must not poison track 1's plan, and the
    // run's indexes must point into the shared input vector.
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60), note(0, 0, 48, 64),
                                         note(1, 100, 48, 65), note(1, 148, 48, 67)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 1, "only the legato track gets a run");
    if (plan.runs.size() == 1) {
      check(plan.runs[0].sourceTrack == 1, "the run belongs to the legato source track");
      check(plan.runs[0].noteIndexes == indexes({2, 3}), "its indexes are into the whole input vector");
      check(plan.runs[0].onTick == 100 && plan.runs[0].offTick == 196, "the run's ticks are its own");
    }
    check(plan.tracksSlurred == 1 && plan.tracksRefusedPolyphonic == 1,
          "one track slurred, one refused");
  }

  std::printf("== runs are ordered by source track, not by input order ==\n");
  {
    const std::vector<SlurNote> notes = {note(1, 0, 48, 60), note(1, 48, 48, 64),
                                         note(0, 0, 48, 67), note(0, 48, 48, 72)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 2, "both tracks get a run");
    if (plan.runs.size() == 2) {
      check(plan.runs[0].sourceTrack == 0, "source track 0 comes first in the plan");
      check(plan.runs[0].noteIndexes == indexes({2, 3}), "and carries its own input indexes");
      check(plan.runs[1].sourceTrack == 1, "source track 1 comes second");
      check(plan.runs[1].noteIndexes == indexes({0, 1}), "and carries its own input indexes");
    }
  }

  std::printf("== the plan is taken in tick order whatever order the notes arrive in ==\n");
  {
    const std::vector<SlurNote> notes = {note(0, 96, 48, 60), note(0, 0, 48, 64), note(0, 48, 48, 67)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 1, "the unsorted chain is still one run");
    if (plan.runs.size() == 1) {
      check(plan.runs[0].noteIndexes == indexes({1, 2, 0}),
            "noteIndexes are in tick order, not input order");
      check(plan.runs[0].onTick == 0, "onTick is the earliest note");
      check(plan.runs[0].offTick == 144, "offTick is the last note's end (96 + 48)");
    }
  }

  std::printf("== a zero duration costs one tick (the player's clamp) ==\n");
  {
    // player.cpp:1352 clamps the hold to max(duration,1); without the same clamp the two notes would be
    // one tick apart and the run would not exist.
    const std::vector<SlurNote> notes = {note(0, 0, 0, 60), note(0, 1, 48, 64)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.size() == 1, "a zero-span note still touches the next one");
    if (plan.runs.size() == 1) {
      check(plan.runs[0].notes == 2, "both notes are in the run");
      check(plan.runs[0].offTick == 49, "the run ends at the last note's end (1 + 48)");
    }
    check(plan.notesSlurred == 2, "both notes are slurred");
  }

  std::printf("== maxGapTicks closes a gap on purpose ==\n");
  {
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60), note(0, 50, 48, 64)};
    const SlurPlan conservative = planSlurs(notes, SlurOptions{});
    check(conservative.runs.empty(), "the default refuses a two-tick gap");
    check(conservative.transitionsRefusedGap == 1, "and counts it");
    SlurOptions options;
    options.maxGapTicks = 2;
    const SlurPlan widened = planSlurs(notes, options);
    check(widened.runs.size() == 1, "a two-tick tolerance joins the pair");
    if (widened.runs.size() == 1) {
      check(widened.runs[0].onTick == 0, "onTick is the first note");
      check(widened.runs[0].offTick == 98, "offTick is the last note's END (50 + 48)");
    }
    check(widened.transitionsRefusedGap == 0, "nothing is counted as a break now");
    check(widened.notesSlurred == 2, "both notes are slurred");
  }

  std::printf("== a one-tick notation gap is joined at maxGapTicks = 1 (the measured file shape) ==\n");
  {
    // The user's file writes much of the strings/brass/winds as notes one model tick apart instead of
    // touching; the importer must close that tick for the retune to happen (player.cpp:1353), which is
    // what maxGapTicks = 1 asks for.
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60), note(0, 49, 48, 64),
                                         note(0, 98, 48, 67)};
    const SlurPlan conservative = planSlurs(notes, SlurOptions{});
    check(conservative.runs.empty(), "the default leaves the one-tick gaps alone");
    check(conservative.transitionsRefusedGap == 2, "both breaks are counted");
    SlurOptions options;
    options.maxGapTicks = 1;
    const SlurPlan widened = planSlurs(notes, options);
    check(widened.runs.size() == 1, "a one-tick tolerance makes it one phrase");
    if (widened.runs.size() == 1) {
      check(widened.runs[0].notes == 3, "all three notes are in the run");
      check(widened.runs[0].offTick == 146, "offTick is the last note's end (98 + 48)");
    }
  }

  std::printf("== minRunNotes raises the bar ==\n");
  {
    const std::vector<SlurNote> notes = {note(0, 0, 48, 60), note(0, 48, 48, 64),
                                         note(0, 96, 48, 67)};
    SlurOptions options;
    const SlurPlan byDefault = planSlurs(notes, options);
    check(byDefault.runs.size() == 1, "the default two-note minimum takes the three-note phrase");
    options.minRunNotes = 4;
    const SlurPlan raised = planSlurs(notes, options);
    check(raised.runs.empty(), "a four-note minimum refuses the three-note phrase");
    check(linesContain(raised, "eligible, no run"), "and says the track was eligible but had no run");
    options.minRunNotes = 3;
    check(planSlurs(notes, options).runs.size() == 1, "a three-note minimum takes it");
    options.minRunNotes = 1;
    const std::vector<SlurNote> single = {note(0, 0, 48, 60)};
    check(planSlurs(single, options).runs.empty(), "a minimum below 2 is clamped to 2");
  }

  std::printf("== a grace-note chord refuses the track (the measured Bass Piano / ePiano shape) ==\n");
  {
    // The user's file writes a 1-tick grace note on the same tick as a real note in these two parts
    // (Bass Piano at tick 18816: keys 31 and 55; Chorused ePiano at 9312: keys 58 and 77). Two notes on
    // one tick is a chord by the law, so the conservative answer is to refuse the track.
    const std::vector<SlurNote> notes = {note(0, 0, 384, 36), note(0, 0, 1, 55),
                                         note(0, 384, 384, 38), note(0, 768, 384, 35)};
    const SlurPlan plan = planSlurs(notes, SlurOptions{});
    check(plan.runs.empty(), "the grace-note chord refuses the whole track");
    check(plan.tracksRefusedPolyphonic == 1, "it is reported as a polyphonic refusal");
    check(linesContain(plan, "two notes start on tick 0"), "the report names the chord's tick");
  }

  std::printf("== determinism ==\n");
  {
    const std::vector<SlurNote> notes = {note(1, 0, 48, 60), note(1, 48, 48, 64), note(0, 0, 48, 67),
                                         note(0, 48, 48, 72), note(0, 96, 48, 74)};
    const SlurPlan first = planSlurs(notes, SlurOptions{});
    const SlurPlan second = planSlurs(notes, SlurOptions{});
    check(samePlan(first, second), "the same input twice gives the same runs and the same lines");
    check(first.runs.size() == 2, "the sample has two runs (one per source track)");
    check(first.lines.size() == 3, "the lines are the summary plus one per source track");
    check(!first.lines.empty() && first.lines[0].find("source track(s)") != std::string::npos,
          "the first line is the summary");
  }

  std::printf("== empty input ==\n");
  {
    const SlurPlan plan = planSlurs({}, SlurOptions{});
    check(plan.runs.empty(), "no notes, no runs");
    check(plan.lines.size() == 1, "the empty plan still says so");
    check(!plan.lines.empty() && plan.lines[0].find("no notes") != std::string::npos,
          "the line says there were no notes");
    check(plan.tracksConsidered == 0, "no tracks considered");
    check(plan.tracksSlurred == 0, "no tracks slurred");
    check(plan.tracksRefusedPolyphonic == 0, "no tracks refused");
    check(plan.transitionsRefusedGap == 0, "no transitions counted");
    check(plan.notesSlurred == 0, "no notes slurred");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
