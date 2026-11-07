// Akao Sequencer — the SuzukiSnes → AKAO-shaped playback bridge.
//
// THE SEAM, AND WHY IT IS NOT AN IMPORT STEP. A SuzukiSnes import lands with its own bytes
// (`SourceDriver::SuzukiSnes`, docs/134 §1) — the document, the editor and the future native
// writers all read that model. This bridge exists because the Player speaks the AKAO-shaped
// model and nothing else; it is the `ninspcToAkao` pattern (`ninspc_to_akao.h`) applied to the
// third family: a PLAYBACK-TIME conversion whose output is never stored as the song.
//
// The volume / pan / tempo / LFO mappings are CLONES of the N-SPC bridge's, so the two
// bridges cannot disagree about what "volume event" or "tempo period" means; every
// source-specific adjustment (operand normalisation) is stated in docs/134 §6. Every mapping
// carries its approximation into the tally; nothing drops in silence. Pure: the same landed
// sequence and options always produce the same target.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct SuzukiTargetOptions {
    // PROGRAM 0..0x7F -> the bank articulation index that sounds it (-1 = none). Filled from
    // `SuzukiBankMaps::programMap` (the rows the bank ACTUALLY appended, not the decode's
    // assumption); the bridge emits `0xA1` with the mapped value directly.
    const std::vector<std::int32_t>* programMap = nullptr;
    // PROGRAM -> the volume-table byte the driver loads with it (`SuzukiBankMaps::
    // programVolume`). Emitted as the model's expression (`0xA8`) beside each program change,
    // because the driver's DSP volume is instrumentVolume * trackVolume (measured in its
    // $153A apply routine) and the model's volume*expression product is the same shape.
    const std::vector<std::int32_t>* programVolume = nullptr;
    // KIT NOTE INDEX (0..127) -> articulation row (-1 = none), from `SuzukiBankMaps::kitRow`.
    // A percussion note emits `0xA1 {row}` before the note.
    const std::vector<std::int32_t>* kitRow = nullptr;
    // KIT NOTE INDEX -> the pitch key / volume / pan (already >>1 into model units) the
    // driver's percussion handler applies per hit (`SuzukiBankMaps::kitKey/kitVolume/kitPan`).
    const std::vector<std::int32_t>* kitKey = nullptr;
    const std::vector<std::int32_t>* kitVolume = nullptr;
    const std::vector<std::int32_t>* kitPan = nullptr;
    // The D7 infinite loop, in the landed model's ticks (-1 = the song does not loop). The
    // bridge emits the AKAO `0xC8`/`0xC9` pair from these; the landed model deliberately
    // carries no synthetic loop events (the source bytes stay clean).
    std::int32_t loopStartTick = -1;
    std::int32_t loopEndTick = -1;
    // Head tempo, as the model's own `0xE8` period (0 = none; the transport decides).
    std::uint16_t headTempoPeriod = 0;
};

struct SuzukiTargetSong {
    akao::Sequence sequence;   // driver = Akao; what the Player is built from
    // What the conversion decided, named (the tally channel).
    std::vector<std::string> tally;
};

// Convert. A sequence that is not `SourceDriver::SuzukiSnes` is refused by name — the bridge
// exists for exactly one input shape, and silently accepting another is how a wrong conversion
// hides.
[[nodiscard]] SuzukiTargetSong suzukiToAkao(const akseq::codec::akao::Sequence& landed,
                                            const SuzukiTargetOptions& options);

// The Suzuki tempo law (docs/134 §5: BPM = 10000 / tempo at 48 PPQN; tempo 0 is invalid and
// answers 0) expressed in the model's `0xE8` period, through the FF7 player's own
// `bpm = period * kBpmPerPeriod`.
[[nodiscard]] std::uint16_t suzukiTempoPeriodFor(std::uint8_t tempo) noexcept;

}  // namespace akseq::codec::snes
