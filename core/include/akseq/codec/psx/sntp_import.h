// Akao Sequencer — TOSE "SNTp" input driver (FF6 PSX, Chrono Trigger PSX).
//
// The engine is undocumented publicly beyond the container (the `bin2seq` tool names "sntp (Final
// Fantasy 6, Chrono Trigger)"); everything below was decoded from the driver code in the PSF library
// image and measured over the whole corpus: docs/102 is the format reference and docs/103 the
// independent census + oracle validation.
//
// WHAT THE IMAGE LOOKS LIKE (docs/102 §2-§4):
//
//   overlay text at 0x80150000 (FF6 set) / 0x80170000 (CT set)
//     +0x00 u32 2, +0x04 u32 0x0C, +0x08 u32 seq_off        the pack descriptor
//     +0x0C "SNTp" bank: header, 16-byte instrument records, u16 sample-offset table
//     +seq_off sequence: u8 version (0x22/0x23), u8 ppqn (48), u8 tempo BPM, u8 track_count,
//              track_count u32 offsets; 32-bit event words [time:10][op:8][arg:14]
//
// Samples are not in the overlay: they live in the PSF library image's own `SNTp` bank at
// 0x801F8000 with the payload at 0x80180000, uploaded to SPU 0x1010, and a note sounds at
// `SSA = 0x202 + table[sample_id]` (docs/102 §3.3). The per-song bank's records carry the
// instrument's sample id, volume, pan, base-note/tuning word, ADSR1/ADSR2 and reverb flag.
#pragma once

#include "akseq/codec/psx/psx_common.h"

#include <cstdint>
#include <span>
#include <string>

namespace akseq::codec::psx {

// Structural, cheap detection (docs/83 §2 rule 3): a plausible SNTp pack descriptor plus a valid
// sequence header. The library image contains its own SNTp bank at 0x801F8000, whose preceding bytes
// are not the descriptor — which is why the predicate checks the descriptor words and the seq header
// rather than the magic alone.
[[nodiscard]] bool looksLikeSntpImage(std::span<const std::uint8_t> image,
                                      std::uint32_t imageVma) noexcept;

// "ff6psx" or "ctpsx", or "" when the overlay address is not one of the two measured ones. The
// overlay load address is the only structural difference between the sets (0x80150000 vs
// 0x80170000); the file name is never consulted.
[[nodiscard]] std::string sntpGameId(std::span<const std::uint8_t> image,
                                     std::uint32_t imageVma) noexcept;

// Decode one flattened image into the canonical model.
[[nodiscard]] Result<PsxImport> importSntp(std::span<const std::uint8_t> image,
                                           std::uint32_t imageVma,
                                           const PsxImportOptions& options = {});

}  // namespace akseq::codec::psx
