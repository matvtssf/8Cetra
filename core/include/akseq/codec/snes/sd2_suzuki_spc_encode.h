// Akao Sequencer — the SD2 / SD3 / SMRPG `.spc` writers (docs/133 section 5 Phase C; docs/134).
//
// VERBATIM-FIRST CONTRACT, the docs/132 writer's mode A applied to these families: the native
// re-encoder for a V3-SD2 sequence stream (and for the Suzuki driver's own format) is Phase C+
// work; what ships NOW is the export an unmodified song needs — the base snapshot's bytes, which
// ARE the song the user opened, byte for byte. The writer proves "unmodified" by re-decoding the
// base and fingerprinting the converted model against the request; a song that was edited in the
// sequencer is refused BY NAME with the re-encode stated as pending, never silently baked through
// another game's driver.
//
// FINGERPRINT NOTE FOR SD2: the request sequence is the V3 converter's output; the writer
// re-runs `decodeFf5SpcSong(profile=Sd2)` + `convertFf5SongToFf7(DEFAULT options)` on the base.
// An import that changed conversion options (reverb type, instrument mapping, swells) will not
// fingerprint-equal and gets the honest refusal — the re-encode, not a guess, is its path.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/snes_spc.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace akseq::codec::snes {

// `driverId` is "sd2" (AKAO SNES V3-SD2, docs/133) or "sd3"/"smrpg" (SuzukiSnes, docs/134 —
// the two variants the Suzuki decoder reads; Bahamut has no corpus and no writer). The base must
// probe as the SAME family, and for Suzuki as the SAME game.
[[nodiscard]] base::Result<SpcExportResult> exportSd2Spc(const codec::akao::Sequence& sequence,
                                                         std::span<const std::uint8_t> baseSpc,
                                                         const SpcExportOptions& options);
[[nodiscard]] base::Result<SpcExportResult> exportSuzukiSpc(
    std::string_view driverId, const codec::akao::Sequence& sequence,
    std::span<const std::uint8_t> baseSpc, const SpcExportOptions& options);

}  // namespace akseq::codec::snes
