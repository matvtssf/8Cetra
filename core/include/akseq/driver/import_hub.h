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

#include <string_view>

#include "akseq/driver/driver.h"

namespace akseq::driver {

// Project `song.sequence` + `song.bank` through `hub::projectDocument` and store the outcome in the carrier.
// Returns true only when the projection succeeded; `song.hubReport` always names what happened.
[[nodiscard]] bool attachHubProjection(ImportedSong& song, std::string_view sourceContainer);

}  // namespace akseq::driver
