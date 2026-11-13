#include "akseq/driver/import_hub.h"

#include <string>
#include <utility>

#include "akseq/hub/document.h"

namespace akseq::driver {

bool attachHubProjection(ImportedSong& song, std::string_view sourceContainer) {
  song.hubScore = {};
  song.hubReport.clear();
  song.hubProjectionAttempted = true;
  if (song.sourceDriverId.empty()) {
    song.hubReport.push_back("hub: refused by name: the imported song names no source driver");
    return false;
  }
  hub::DocumentProjectionOptions options;
  options.sourceDriver = song.sourceDriverId;
  options.sourceContainer = std::string(sourceContainer);
  options.nativeAnchor = true;
  hub::DocumentProjectionResult result =
      hub::projectDocument(song.sequence, song.bank.empty() ? nullptr : &song.bank, options);
  if (!result.projected) {
    song.hubReport.push_back("hub: refused by name: " + result.reason);
    return false;
  }
  song.hubScore = std::move(result.score);
  std::size_t tracks = 0;
  std::size_t notes = 0;
  for (const hub::HubTrack& track : song.hubScore.tracks) {
    ++tracks;
    notes += track.notes.size();
  }
  song.hubReport.push_back("hub: projected " + std::to_string(tracks) + " track(s), " + std::to_string(notes) +
                           " note(s) from '" + song.sourceDriverId + "'");
  for (std::string& line : result.report) {
    song.hubReport.push_back("hub: " + line);
  }
  return true;
}

}  // namespace akseq::driver
