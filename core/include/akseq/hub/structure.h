// Akao Sequencer — hub structure projection: tracks, voices, loops and named marker gap (docs/156 increment 11,
// the H3e seed).
//
// A hub score can be musically faithful and still not fit a target: the target's format may have a track ceiling,
// its hardware a voice count, its loop commands a repeat-count range, and its driver no marker concept at all.
// This module measures the SCORE's structure (peak simultaneous notes, track count, loop demand) against the
// capability table's budgets and returns named losses.
//
// It does not CONSOLIDATE tracks or split voices: that is the layout/consolidation step the writers already own
// for some targets (docs/153 §153.5). The check exists so a planner report can say "this needs consolidating to M
// tracks" instead of silently emitting more parts than the format carries.

#ifndef AKSEQ_HUB_STRUCTURE_H
#define AKSEQ_HUB_STRUCTURE_H

#include "akseq/hub/hub_score.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::hub {

struct HubPolyphony {
  int peakNotes = 0;
  std::int32_t peakTick = 0;
};

// Peak simultaneous NOTES in the score (a note's span counts from its start tick up to its end tick; a note
// ending where another starts does not overlap it). Percussion notes count: they sound voices too.
[[nodiscard]] HubPolyphony hubPeakPolyphony(const HubScore& score);

struct StructureCheck {
  std::string targetId;
  bool budgetKnown = false;  // the target reported a track ceiling and/or voice count
  int modelTracks = 0;
  int targetMaxTracks = 0;  // 0 = no architectural limit
  int peakNotes = 0;
  int targetVoices = 0;  // 0 = unknown
  bool oneToOne = true;
  bool trackOverflow = false;
  bool voiceOverflow = false;
  bool loopExceedsCount = false;
  std::vector<std::string> losses;  // named structural losses; empty means the score fits as far as known
  std::vector<std::string> notes;   // informational facts, including the named marker gap

  [[nodiscard]] bool ok() const noexcept { return losses.empty(); }
};

[[nodiscard]] StructureCheck checkStructure(const HubScore& score, std::string_view targetDriverId);

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_STRUCTURE_H
