#include "akseq/driver/import_hub.h"

#include <string>
#include <utility>

#include "akseq/hub/document.h"

namespace akseq::driver {

HubCarrierResult projectToHub(const codec::akao::Sequence& sequence, const play::AkaoBank* bank,
                              std::string_view sourceDriverId, std::string_view sourceContainer) {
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
  song.hubScore = {};
  song.hubReport.clear();
  song.hubProjectionAttempted = true;
  HubCarrierResult result =
      projectToHub(song.sequence, song.bank.empty() ? nullptr : &song.bank, song.sourceDriverId, sourceContainer);
  song.hubProjectionAttempted = result.attempted;
  song.hubScore = std::move(result.score);
  song.hubReport = std::move(result.report);
  return result.projected;
}

}  // namespace akseq::driver
