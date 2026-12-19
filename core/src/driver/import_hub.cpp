#include "akseq/driver/import_hub.h"

#include <string>
#include <utility>

#include "akseq/hub/document.h"

namespace akseq::driver {

HubCarrierResult projectToHub(const codec::akao::Sequence& sequence, const play::AkaoBank* bank,
                              std::string_view sourceDriverId, std::string_view sourceContainer,
                              const edit::NoteVelocities* velocities,
                              std::optional<std::int32_t> loopStartTick,
                              std::optional<std::int32_t> loopEndTick) {
  HubCarrierResult result;
  result.attempted = true;
  if (sourceDriverId.empty()) {
    result.report.push_back("hub: refused by name: the document names no source driver");
    return result;
  }
  if (sequence.tracks.empty()) {
    result.report.push_back("hub: not attempted: the document has no tracks");
    result.attempted = false;
    return result;
  }
  hub::DocumentProjectionOptions options;
  options.sourceDriver = std::string(sourceDriverId);
  options.sourceContainer = std::string(sourceContainer);
  options.nativeAnchor = true;
  options.velocities = velocities;
  options.loopStartTick = loopStartTick;
  options.loopEndTick = loopEndTick;
  if (loopStartTick.has_value() && loopEndTick.has_value() && *loopEndTick > *loopStartTick) {
    options.loopKind = hub::HubLoopKind::Infinite;  // the corpus loops are all unbounded
  }
  hub::DocumentProjectionResult projection = hub::projectDocument(sequence, bank, options);
  if (!projection.projected) {
    result.report.push_back("hub: refused by name: " + projection.reason);
    return result;
  }
  result.projected = true;
  result.score = std::move(projection.score);
  std::size_t tracks = 0;
  std::size_t notes = 0;
  for (const hub::HubTrack& track : result.score.tracks) {
    ++tracks;
    notes += track.notes.size();
  }
  result.report.push_back("hub: projected " + std::to_string(tracks) + " track(s), " + std::to_string(notes) +
                          " note(s) from '" + std::string(sourceDriverId) + "'");
  for (std::string& line : projection.report) {
    result.report.push_back("hub: " + line);
  }
  return result;
}

bool attachHubProjection(ImportedSong& song, std::string_view sourceContainer) {
  // A HUB-FIRST DRIVER ALREADY DID THE JOB (2026-11-14, docs/189 D189-1/D189-2): `read()` filled the
  // driver's own input->hub projection (`gc`, docs/194). Adopt it rather than re-projecting a legacy
  // AKAO-shaped sequence the family does not have; the driver's own report lines travel with it.
  if (song.hubProjectionProvided && !song.hubScore.tracks.empty()) {
    song.hubProjectionAttempted = true;
    song.hubReport.push_back("hub: adopted the driver-supplied projection (" + std::string(sourceContainer) +
                             "; the input->hub step is the family's own)");
    return true;
  }
  song.hubScore = {};
  song.hubReport.clear();
  song.hubProjectionAttempted = true;
  HubCarrierResult result = projectToHub(song.sequence, song.bank.empty() ? nullptr : &song.bank,
                                         song.sourceDriverId, sourceContainer,
                                         song.velocities.empty() ? nullptr : &song.velocities);
  song.hubProjectionAttempted = result.attempted;
  song.hubScore = std::move(result.score);
  song.hubReport = std::move(result.report);
  // THE N64 PRIORITY LANE (docs/200 §200.17): the canonical model has no priority operand, so the import
  // keeps the source channel's notePriority/releasePriority timeline and its model-track -> channel map as
  // side tables; the hub is where the plan reads it, so fill each projected track's lane here.
  (void)applyN64PriorityLane(song.hubScore, song.n64Priorities, song.n64ModelTrackChannel);
  if (song.sourceDriverId == "n64" || !song.n64Priorities.empty()) {
    song.hubScore.velocitySquared = song.n64VelocitySquared;
  }
  return result.projected;
}

bool applyN64PriorityLane(hub::HubScore& score,
                          const std::vector<codec::n64::N64Import::PriorityPoint>& timeline,
                          const std::vector<int>& modelTrackChannel) {
  if (timeline.empty() || modelTrackChannel.size() != score.tracks.size()) return false;
  for (const codec::n64::N64Import::PriorityPoint& point : timeline) {
    for (std::size_t track = 0; track < modelTrackChannel.size(); ++track) {
      if (modelTrackChannel[track] != point.channel) continue;
      std::vector<hub::HubPriorityPoint>& lane = score.tracks[track].priorities;
      hub::HubPriorityPoint hp;
      hp.tick = point.tick;
      hp.priority = point.priority;
      hp.releasePriority = point.releasePriority;
      if (!lane.empty() && lane.back().tick == hp.tick) {
        lane.back() = hp;
      } else {
        lane.push_back(hp);
      }
    }
  }
  return true;
}

}  // namespace akseq::driver
