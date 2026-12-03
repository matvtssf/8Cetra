// Akao Sequencer — Impulse Tracker import -> hub projection (docs/156 increment 10).

#include "akseq/hub/it_projection.h"

#include "akseq/codec/it/it_import.h"
#include "akseq/hub/psx_projection.h"

#include <cstdio>
#include <string>
#include <vector>

namespace akseq::hub {
namespace {

std::string asItLine(std::string line) {
  const std::string from = "psx projection";
  const std::size_t at = line.find(from);
  if (at == 0) line.replace(0, from.size(), "it projection");
  return line;
}

}  // namespace

ItProjectionResult projectItImport(const codec::it::ItImport& imported,
                                   const ItProjectionOptions& options) {
  ItProjectionResult result;

  PsxProjectionOptions shared;
  shared.sourceDriver = "it";
  shared.sourceName = imported.songName;
  shared.sourceContainer = options.sourceContainer;
  shared.decodedAt = options.decodedAt;
  shared.nativeAnchor = false;  // a module import has no source image to anchor bytes to
  shared.velocities = &imported.velocities;
  const PsxProjectionResult base =
      projectPsxSequence(imported.sequence, imported.hasBank ? &imported.bank : nullptr, shared);
  result.score = base.score;
  result.score.provenance.sourceDriver = "it";
  result.score.provenance.nativeAnchor = false;
  for (const std::string& line : base.report) result.report.push_back(asItLine(line));

  // ---- per-note velocity: the IT side table is REAL data, not a default -----------------------
  std::size_t velocityNotes = 0;
  for (std::size_t trackIndex = 0; trackIndex < imported.sequence.tracks.size(); ++trackIndex) {
    const auto track = static_cast<std::uint8_t>(trackIndex);
    if (!imported.velocities.hasAny(track)) continue;
    std::size_t noteIndex = 0;
    for (const codec::akao::Event& event : imported.sequence.tracks[trackIndex].events) {
      if (event.category != codec::akao::Category::Note) continue;
      if (noteIndex >= result.score.tracks[trackIndex].notes.size()) break;
      const int velocity = imported.velocities.get(track, event.offset);
      if (velocity != edit::NoteVelocities::kDefault) {
        result.score.tracks[trackIndex].notes[noteIndex].velocity =
            static_cast<double>(velocity) / static_cast<double>(edit::NoteVelocities::kMax);
        ++velocityNotes;
      }
      ++noteIndex;
    }
  }
  result.report.push_back("it projection: " + std::to_string(velocityNotes) +
                          " note(s) carry a real per-note velocity from the IT side table (0..1 of 127)");

  // ---- the import's own facts ---------------------------------------------------------------
  const codec::it::ItImportStats& stats = imported.stats;
  char summary[512];
  std::snprintf(summary, sizeof(summary),
                "it projection: %s module; %d channel(s), %d order(s), %d row visit(s), %d cell(s); "
                "%d model track(s) kept, %d dropped; %d note(s), %d tie(s); %d tempo event(s), %d loop(s)",
                imported.versionText.empty() ? "Impulse Tracker" : imported.versionText.c_str(),
                stats.sourceChannels, stats.sourceOrders, stats.rowsWalked, stats.sourceCells,
                stats.keptTracks, stats.droppedTracks, stats.notes, stats.ties, stats.tempoEvents,
                stats.loops);
  result.report.push_back(summary);
  if (stats.timelineTicks > 0) {
    char timeLine[256];
    std::snprintf(timeLine, sizeof(timeLine),
                  "it projection: timeline %d model tick(s), %.2f s through the tempo map",
                  stats.timelineTicks, stats.sequenceSeconds);
    result.report.push_back(timeLine);
  }
  if (!imported.bankLabel.empty()) {
    result.report.push_back("it projection: bank: " + imported.bankLabel);
  }
  for (const std::string& line : imported.diagnostics) {
    result.report.push_back("it projection: import diagnostic: " + line);
  }
  return result;
}

}  // namespace akseq::hub
