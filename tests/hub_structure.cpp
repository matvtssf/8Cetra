// Tests for the hub structure projection (docs/156 increment 11).
//
// Pinned: peak polyphony counts overlapping note spans correctly (an end tick does not overlap a start at the
// same tick), track/voice budgets become named losses when exceeded, the loop's repeat count is compared with
// the target's command limit, a target whose loop is not native is named as needing expansion, and the hub's
// missing marker lane is always stated rather than implied.

#include "akseq/hub/planner.h"
#include "akseq/hub/structure.h"

#include <cstdint>
#include <cstdio>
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

akseq::hub::HubNote noteAt(std::int32_t tick, std::int32_t length) {
  akseq::hub::HubNote note;
  note.startTick = tick;
  note.durationTicks = length;
  note.pitch = 60.0;
  note.velocity = 1.0;
  return note;
}

akseq::hub::HubScore scoreWithTracks(int trackCount) {
  akseq::hub::HubScore score;
  score.provenance.sourceDriver = "fixture";
  score.timing.ticksPerQuarter = 48;
  for (int i = 0; i < trackCount; ++i) {
    akseq::hub::HubTrack track;
    track.id = i;
    track.notes = {noteAt(0, 24)};
    score.tracks.push_back(track);
  }
  return score;
}

bool anyLossHas(const akseq::hub::StructureCheck& check, const std::string& needle) {
  for (const std::string& loss : check.losses) {
    if (loss.find(needle) != std::string::npos) return true;
  }
  return false;
}

bool anyNoteHas(const akseq::hub::StructureCheck& check, const std::string& needle) {
  for (const std::string& note : check.notes) {
    if (note.find(needle) != std::string::npos) return true;
  }
  return false;
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  using namespace akseq::hub;

  std::printf("== structure: peak polyphony ==\n");
  {
    HubScore score;
    score.timing.ticksPerQuarter = 48;
    HubTrack a;
    a.notes = {noteAt(0, 24), noteAt(12, 24), noteAt(48, 24)};
    HubTrack b;
    b.notes = {noteAt(0, 12), noteAt(12, 12)};
    HubTrack c;
    c.notes = {noteAt(6, 6)};
    score.tracks = {a, b, c};
    const HubPolyphony polyphony = hubPeakPolyphony(score);
    // At tick 6: a[0] (0..24), b[0] (0..12) and c[0] (6..12) sound together.
    check(polyphony.peakNotes == 3 && polyphony.peakTick == 6,
          "polyphony: three notes overlap from tick 6 (got peak " +
              std::to_string(polyphony.peakNotes) + " at " + std::to_string(polyphony.peakTick) + ")");

    HubScore adjacent;
    adjacent.tracks = {HubTrack{}};
    adjacent.tracks[0].notes = {noteAt(0, 10), noteAt(10, 10)};
    check(hubPeakPolyphony(adjacent).peakNotes == 1,
          "polyphony: an end tick does not overlap a start at the same tick");

    HubScore empty;
    check(hubPeakPolyphony(empty).peakNotes == 0, "polyphony: an empty score has no voices");
  }

  std::printf("== structure: budgets become named losses ==\n");
  {
    const akseq::config::TargetVoiceBudget budget = akseq::config::targetVoiceBudget("ff7");
    check(budget.voices > 0, "budget: the ff7 row reports a voice count");
    const int tooMany = budget.maxTracks > 0 ? budget.maxTracks + 6 : budget.voices + 6;
    const StructureCheck overflow = checkStructure(scoreWithTracks(tooMany), "ff7");
    check(overflow.budgetKnown, "budget: the check reports a known budget");
    if (budget.maxTracks > 0) {
      check(overflow.trackOverflow && anyLossHas(overflow, "track ceiling"),
            "budget: exceeding the track ceiling is a named loss");
    }
    if (budget.voices > 0 && tooMany > budget.voices) {
      check(overflow.voiceOverflow && anyLossHas(overflow, "simultaneous note"),
            "budget: exceeding the voice count is a named loss");
    }
    check(!overflow.ok(), "budget: an overflowing score is not reported as fitting");

    const StructureCheck small = checkStructure(scoreWithTracks(2), "ff7");
    check(!small.trackOverflow && !small.voiceOverflow, "budget: a small score does not overflow");
  }

  std::printf("== structure: loop demand and target form ==\n");
  {
    HubScore counted = scoreWithTracks(1);
    counted.timing.loop = HubLoop{HubLoopKind::Counted, 0, 96, 300};
    const StructureCheck loudLoop = checkStructure(counted, "ff7");
    const auto* capabilities = akseq::config::targetEffectCapabilities("ff7");
    check(capabilities != nullptr, "loop: ff7 is in the capability table");
    if (capabilities != nullptr && capabilities->loopCountMax > 0) {
      check(loudLoop.loopExceedsCount && anyLossHas(loudLoop, "-repeat limit"),
            "loop: 300 executions exceed the ff7 repeat limit and are named");
    }

    // The SNES V3 row bakes the counted loop, so the structure check must say the writer has to expand it.
    HubScore ordinary = scoreWithTracks(1);
    ordinary.timing.loop = HubLoop{HubLoopKind::Counted, 0, 96, 2};
    const StructureCheck snesLoop = checkStructure(ordinary, "ff5");
    check(anyLossHas(snesLoop, "must expand"),
          "loop: a target that bakes counted loops is named as needing expansion");
  }

  std::printf("== structure: unknown target and the marker gap ==\n");
  {
    const StructureCheck unknown = checkStructure(scoreWithTracks(5), "mystery-driver");
    check(!unknown.budgetKnown, "unknown: a target without a budget row says so");
    check(anyNoteHas(unknown, "no track/voice budget"), "unknown: the missing budget is stated");
    const StructureCheck marked = checkStructure(scoreWithTracks(1), "ff7");
    check(anyNoteHas(marked, "marker lane"),
          "markers: the absent hub marker lane is stated in every check");
  }

  std::printf("== structure: the planner report carries the verdict ==\n");
  {
    HubScore score = scoreWithTracks(2);
    score.timing.loop = HubLoop{HubLoopKind::Counted, 0, 96, 2};
    score.samples = {};
    const PlannedScore planned = planHubScore(score, "ff5");
    std::string text;
    for (const std::string& line : planned.report) text += line + "\n";
    check(text.find("planner structure:") != std::string::npos,
          "planner: the structure verdict is in the report");
    check(text.find("planner structure loss:") != std::string::npos,
          "planner: the ff5 counted-loop expansion is a named structure loss");
    check(text.find("marker lane") != std::string::npos,
          "planner: the marker-lane gap is stated in the report");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
