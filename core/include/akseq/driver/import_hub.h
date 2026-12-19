// PROJECT AN INPUT DRIVER'S SONG INTO THE ONE CENTRAL FORMAT (docs/189 item A).
//
// THE CONTRACT NOW CARRIES THE HUB; THIS IS THE ONE PLACE THAT FILLS IT. Every `ImportedSong` a driver hands back can
// carry `hubScore` + `hubReport`, but the projection needs two facts only the contract has: the song's own bank and
// the source driver id. Putting the call here means a new driver gets the hub carrier without re-implementing the
// projection, and the shell's adoption funnels call this instead of each spelling its own options.
//
// IT IS EXPLICIT ABOUT OUTCOMES: `hubProjectionAttempted` is set on every call; on success `hubScore` is filled and
// `hubReport` starts with the projected track/note counts, on refusal it carries the named reason from
// `hub::projectDocument` (Lufia, for example). It never returns a fabricated empty success.
#pragma once

#include <optional>
#include <string_view>

#include "akseq/driver/driver.h"

namespace akseq::driver {

// THE PROJECTION WITHOUT AN ImportedSong, for the shell routes that adopt a song without constructing the contract
// struct (the PSF/SPC/NES/IT open paths). Same one dispatch, same naming rules; the caller stores the outcome in its
// session carrier. `attempted` is always true after the call; `projected` says whether `score` is filled.
//
// THE LOOP TICKS come from the caller that read them from the source (an MMX2 decode's backward goto, a playlist's
// loop row); absent means the hub loop stays None rather than invented.
struct HubCarrierResult {
  bool attempted = false;
  bool projected = false;
  hub::HubScore score;
  std::vector<std::string> report;
};

[[nodiscard]] HubCarrierResult projectToHub(
    const codec::akao::Sequence& sequence, const play::AkaoBank* bank, std::string_view sourceDriverId,
    std::string_view sourceContainer, const edit::NoteVelocities* velocities = nullptr,
    std::optional<std::int32_t> loopStartTick = std::nullopt,
    std::optional<std::int32_t> loopEndTick = std::nullopt);

// Project `song.sequence` + `song.bank` through the same function and store the outcome in the carrier.
// Returns true only when the projection succeeded; `song.hubReport` always names what happened.
[[nodiscard]] bool attachHubProjection(ImportedSong& song, std::string_view sourceContainer);

// THE N64 PRIORITY LANE (docs/200 §200.17): fill each hub track's `priorities` lane from the N64 import's
// source-channel timeline and model-track -> channel map. One owner, called by `attachHubProjection` and by the
// shell after it re-projects the document on an edit (so the lane survives an edit that rebuilds the hub).
// No-op when either table is empty or the track count does not match; returns true when it applied a lane.
[[nodiscard]] bool applyN64PriorityLane(hub::HubScore& score,
                                        const std::vector<codec::n64::N64Import::PriorityPoint>& timeline,
                                        const std::vector<int>& modelTrackChannel);

}  // namespace akseq::driver
