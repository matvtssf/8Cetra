// Akao Sequencer — hub structure projection (docs/156 increment 11).

#include "akseq/hub/structure.h"

#include "akseq/config/target_effects.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::hub {

HubPolyphony hubPeakPolyphony(const HubScore& score) {
  struct Edge {
    std::int32_t tick = 0;
    int delta = 0;  // -1 release, +1 start
  };
  std::vector<Edge> edges;
  for (const HubTrack& track : score.tracks) {
    for (const HubNote& note : track.notes) {
      const std::int32_t start = std::max<std::int32_t>(0, note.startTick);
      const std::int32_t length = std::max<std::int32_t>(1, note.durationTicks);
      edges.push_back(Edge{start, +1});
      edges.push_back(Edge{start + length, -1});
    }
  }
  // Releases before starts at the same tick: a note ending exactly where another begins does not overlap it.
  std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.delta < b.delta;
  });
  HubPolyphony result;
  int current = 0;
  for (const Edge& edge : edges) {
    current += edge.delta;
    if (edge.delta > 0 && current > result.peakNotes) {
      result.peakNotes = current;
      result.peakTick = edge.tick;
    }
  }
  return result;
}

StructureCheck checkStructure(const HubScore& score, std::string_view targetDriverId) {
  StructureCheck check;
  check.targetId = std::string(targetDriverId);
  check.modelTracks = static_cast<int>(score.tracks.size());
  const HubPolyphony polyphony = hubPeakPolyphony(score);
  check.peakNotes = polyphony.peakNotes;

  const config::TargetVoiceBudget budget = config::targetVoiceBudget(targetDriverId);
  check.targetMaxTracks = budget.maxTracks;
  check.targetVoices = budget.voices;
  check.oneToOne = budget.oneToOne;
  check.budgetKnown = budget.voices > 0 || budget.maxTracks > 0;

  if (!check.budgetKnown) {
    check.notes.push_back("structure: target '" + check.targetId +
                          "' reports no track/voice budget in this build");
  } else {
    if (check.targetMaxTracks > 0 && check.modelTracks > check.targetMaxTracks) {
      check.trackOverflow = true;
      check.losses.push_back("tracks: " + std::to_string(check.modelTracks) +
                             " part(s) exceed the target's " +
                             std::to_string(check.targetMaxTracks) +
                             "-track ceiling; the layout must consolidate them");
    }
    if (check.targetVoices > 0 && check.peakNotes > check.targetVoices) {
      check.voiceOverflow = true;
      check.losses.push_back("voices: " + std::to_string(check.peakNotes) +
                             " simultaneous note(s) at tick " +
                             std::to_string(polyphony.peakTick) + " exceed the target's " +
                             std::to_string(check.targetVoices) +
                             " voice(s); the layout must split, steal or drop");
    }
  }

  const config::TargetEffectCapabilities* capabilities =
      config::targetEffectCapabilities(targetDriverId);
  if (score.timing.loop.kind != HubLoopKind::None) {
    if (capabilities == nullptr) {
      check.notes.push_back("loop: target '" + check.targetId +
                            "' is not in the capability table, so its loop form is unknown");
    } else {
      const config::MidiEffectFamily family = score.timing.loop.kind == HubLoopKind::Counted
                                                  ? config::MidiEffectFamily::CountedLoop
                                                  : config::MidiEffectFamily::SongLoop;
      const config::EffectSupport support = config::supportFor(*capabilities, family);
      if (support != config::EffectSupport::Native &&
          support != config::EffectSupport::Translated) {
        check.losses.push_back(std::string("loop: the source's ") +
                               (score.timing.loop.kind == HubLoopKind::Counted ? "counted" : "song") +
                               " loop is " + config::effectSupportName(support) +
                               " on the target; the writer must expand it");
      }
      if (score.timing.loop.kind == HubLoopKind::Counted && capabilities->loopCountMax > 0 &&
          score.timing.loop.executions > capabilities->loopCountMax) {
        check.loopExceedsCount = true;
        check.losses.push_back("loop: " + std::to_string(score.timing.loop.executions) +
                               " execution(s) exceed the target's " +
                               std::to_string(capabilities->loopCountMax) +
                               "-repeat limit; the loop must be expanded");
      }
    }
  }

  // The hub schema currently has no marker lane (docs/154): every adapter deliberately names that gap rather
  // than dropping markers silently, and this check repeats it so a planner report cannot imply otherwise.
  check.notes.push_back("markers: the hub schema has no marker lane, so source markers are not projected in "
                        "this increment");
  return check;
}

}  // namespace akseq::hub
