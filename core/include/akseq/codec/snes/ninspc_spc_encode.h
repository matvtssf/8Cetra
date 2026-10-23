// Akao Sequencer — the N-SPC `.spc` writer (docs/132 §5).
//
// THREE TARGETS, ONE BODY: `actraiser`, `actraiser2` and `smw` differ only in the profile the
// base's driver proves and the status/vcmd layout that follows from it. The base is the USER'S
// OWN capture of the target game (the `wantsDriverBase` contract); it carries the driver code,
// the zero-page variables, the DIR page and the samples — everything that is not the song.
//
// TWO MODES, CHOSEN BY EVIDENCE:
//  * VERBATIM — the sequence is the snapshot's own decode (fingerprint-equal), so the song is
//    written by copying the base's song region byte for byte: the strongest round trip there is,
//    and the user's byte-preservation rule applied to the whole document. Only the ID666 song
//    name and (optionally) the echo registers are patched.
//  * RE-ENCODE — an edited model is re-encoded into ONE flattened section (playlist = [section,
//    jump $FF → start]) placed over the base's own song region, with the zero-page cursor set to
//    the new playlist and the instrument table/DIR/samples untouched. The budget is the base's
//    own song-region span; a song that needs more is refused by name, never truncated.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/snes_spc.h"

#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::snes {

// THE PER-PROFILE ENCODER. `driverId` must be one of "actraiser"/"actraiser2"/"smw"; the base
// must probe as the SAME profile (an ActRaiser 2 base under the `actraiser` id is refused by
// name — running one game's song on another game's driver is the misroute this round exists to
// prevent). `sequence` must be an N-SPC landing (`SourceDriver::NinSnes`); an AKAO-model song has
// no N-SPC conversion in this build and is refused with the named reason, not silently mapped.
[[nodiscard]] base::Result<SpcExportResult> exportNinSpcSpc(std::string_view driverId,
                                                            const codec::akao::Sequence& sequence,
                                                            std::span<const std::uint8_t> baseSpc,
                                                            const SpcExportOptions& options);

}  // namespace akseq::codec::snes
