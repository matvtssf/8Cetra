// Akao Sequencer — the Lufia (Neverland SPC700) source-byte RE-ENCODER (docs/179, docs/189 189.10.2 / 189.10.3).
//
// The unedited path is VERBATIM: decode the base snapshot and compare it with the model the caller hands over; when
// they are the same song the export is the base's own bytes (the native anchor). An EDITED song is re-encoded from the
// landed model through the measured Neverland law:
//   * header at $2800 (L1, "SFC", absolute playlist pointers) or $4400 (L2, "S2C", pointers RELATIVE to the header),
//     base header bytes kept (name, timer, track entries) with only the eight playlist pointers rewritten;
//   * playlists are big-endian section pointers terminated by $FF; the writer emits ONE section per track
//     (BE16 section address + $FF) and ends the section with $FD, so the driver advances to the terminator;
//   * notes/rests are the 4-byte `note, dur, gate, vel` form (short notes expanded to it), commands keep their source
//     opcode and operands, and the section/loop tokens ($FB/$FC/$FD/$FE) are NOT re-emitted: the model's events are
//     written as one linear section (loops unrolled) and the report SAYS so;
//   * the PC is redirected at the MEASURED load-song routine (probe.loadSongAram: $16C3, the one -$12-shifted fixture
//     $16B1, or $356E), which initialises state from the header already in ARAM;
//   * the instrument, percussion, FIR-preset and sample tables are KEPT from the base - the writer fabricates no
//     instrument data.
#pragma once

#include "akseq/codec/snes/snes_spc.h"

#include <span>
#include <string_view>

namespace akseq::codec::snes {

// `driverId` is the session target ("lufia1" / "lufia2"); the base must probe as that version. The model is the
// landed Neverland source-byte `Sequence` (its events carry the driver's own opcodes/operands).
[[nodiscard]] base::Result<SpcExportResult> exportLufiaSpc(std::string_view driverId,
                                                          const codec::akao::Sequence& sequence,
                                                          std::span<const std::uint8_t> baseSpc,
                                                          const SpcExportOptions& options = {});

}  // namespace akseq::codec::snes
