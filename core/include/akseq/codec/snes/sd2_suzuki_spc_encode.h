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

// THE SD2 RE-ENCODER (docs/189 189.10.1, Phase C): the SAME V3 encoder as FF5 with the SD2 variant's measured
// addresses ($1A00 header / $1A14 data / $1A00-header load loop), the SD2 probe, and the MEASURED start-song pair
// ($0CF1 body, $0D76 loader = body+$0x85). Unedited songs keep the verbatim path (`exportSd2Spc`); an edited song can
// now be re-encoded. The report states that the FF5 start-path flag patches are NOT applied and SD2 hardware start is
// not oracle-verified here.
[[nodiscard]] base::Result<SpcExportResult> exportSd2SpcSequence(
    const codec::akao::Sequence& sequence, const SpcSnapshot& base, const SpcExportOptions& options);

// ---- the SD2 start-song path (docs/189 189.10.1, Phase C prerequisite) -------------------------------
//
// A `.spc` resumes the APU at its stored PC, which in a capture is mid-song, so a writer that re-encodes a song
// must redirect the PC at the driver's own start-song routine. The FF5 writer finds its block by two 16-byte
// literals at a fixed distance; SD2's driver is the same shape at DIFFERENT addresses. MEASURED over all 69 SD2
// fixtures (2026-11-15): the body sits at ARAM $0CF1 and its header-load loop at $0D76 (body+$0x85); the body
// differs from FF5's only in the CALL target operand ($061B here, $0655 on FF5). This probe finds exactly that
// pair and returns both addresses; a snapshot without the pair is REPORTED (found=false with a reason), never
// redirected into a guess.
struct Sd2SongStart {
  bool found = false;
  std::uint16_t entry = 0;   // the start-song command body (ARAM)
  std::uint16_t loader = 0;  // the header-load loop it reaches
  std::string detail;
};
[[nodiscard]] Sd2SongStart probeSd2SongStart(std::span<const std::uint8_t> aram);

}  // namespace akseq::codec::snes
