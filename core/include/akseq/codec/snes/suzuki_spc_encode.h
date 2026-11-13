// Akao Sequencer — the Suzuki (Seiken Densetsu 3 / Super Mario RPG) source-byte RE-ENCODER (docs/134, docs/189
// 189.10.3). The verbatim path (`exportSuzukiSpc`) is unchanged and stays FIRST for an unedited song; this writer is
// only for the EDITED case, exactly like the SD2 re-encoder.
//
// WHAT IS MEASURED (not guessed):
//   * the header lives at ARAM $2000; SD3 lays out the eight pointers first and the kit block after them, while
//     BL/SMRPG puts the kit block first (5-byte entries, terminated by a byte >= 0x80) and the pointers immediately
//     after it (the decoder's own parseHeader law, reused here);
//   * the driver's self-contained song-start section is at `songLoadPatternOffset + 9` in BOTH versions (79/79 SD3,
//     103/103 SMRPG, byte-identical at that offset), so the PC is redirected there with explicit registers.
//
// WHAT IT NAMES, rather than hiding:
//   * the base snapshot's kit blocks (header and the ZP runtime table) and sample bank are KEPT — this writer does not
//     fabricate instrument data;
//   * SWC loops are written UNROLLED (the model already contains the unrolled events) - the loop markers themselves
//     are not re-emitted;
//   * the start behaviour is NOT oracle-verified in this environment (no Suzuki SPC emulator/audio oracle here), the
//     same named limitation the SD2 re-encoder reports.
#pragma once

#include "akseq/codec/snes/snes_spc.h"

#include <span>
#include <string_view>

namespace akseq::codec::snes {

// `driverId` is the session's target id ("sd3" / "smrpg"); the base snapshot must probe as the matching version.
// The model is the decoded Suzuki source-byte `Sequence` (its events carry the driver's own opcodes/operands).
[[nodiscard]] base::Result<SpcExportResult> exportSuzukiSequence(
    std::string_view driverId, const codec::akao::Sequence& sequence, std::span<const std::uint8_t> baseSpc,
    const SpcExportOptions& options = {});

}  // namespace akseq::codec::snes
