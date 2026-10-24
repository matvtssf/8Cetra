// Akao Sequencer — the N-SPC → AKAO-shaped playback bridge.
//
// THE SEAM, AND WHY IT IS NOT AN IMPORT STEP. An N-SPC import lands with its own bytes
// (`SourceDriver::NinSnes`, docs/132 §1) — the document, the editor and the N-SPC output writers
// all read that model. This bridge exists because the Player speaks the AKAO-shaped model and
// nothing else; it is the `nesToAkao` pattern (`codec/nes/nes_to_akao.h`) applied to the SNES's
// second family: a PLAYBACK-TIME conversion whose output is never stored as the song.
//
// Every mapping carries its approximation into the diagnostics and the tally; nothing drops in
// silence. The conversion is pure: the same landed sequence and options always produce the same
// target.

#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

struct NinSpcTargetOptions {
    // RAW INSTRUMENT BYTE -> logical program, from `NinSpcSong::logicalForByte` (-1 = hole).
    std::span<const std::int16_t> logicalForByte;
    // LOGICAL N-SPC PROGRAM -> the bank articulation index that sounds it. `NinSpcSong::
    // programMap` and the bank builder both fill this table; the bridge emits `0xA1` with the
    // MAPPED value (articulation indices are < 128, which is the range AKAO's one-byte program
    // operand can carry — the raw logical program is not, Quintet's BGM base can push it past
    // 0x7F).
    const std::vector<std::int32_t>* programMap = nullptr;
    // Percussion slot -> articulation index (the drum rows the bank appended after the melodic
    // ones). A percussion note emits `0xA1 {kPercussionProgramBase + slot}` with key `60 + slot`,
    // exactly the CT kit's shape.
    const std::vector<std::int32_t>* slotToArticulation = nullptr;
    // The profile's pan table (docs/132 §2.3; the canonical Standard set when the probe's own
    // addresses did not resolve). 21 entries, or empty for a neutral curve.
    std::span<const std::uint8_t> panTable;
    // The note tables, from the probe: the velocity table scales to the model's expression cell.
    std::span<const std::uint8_t> volumeTable;
    // THE PROFILE'S PERCUSSION STATUS BASE: $CA on the Standard base, $D0 on Earlier/SMW. A
    // percussion event's slot is `opcode - percussionStatusMin`; this was the Standard byte
    // hardcoded and every Super Mario World drum note resolved to slot 6..15 against a 10-slot
    // table — no kit program was ever emitted, which is the user's "SMW drums don't play".
    std::uint8_t percussionStatusMin = 0xCA;
    // The playlist loop, in the landed model's ticks (-1 = the song does not loop). The bridge
    // emits the AKAO `0xC8`/`0xC9` pair from these; the landed model deliberately carries no
    // synthetic loop events (the source bytes stay clean — docs/132 §4).
    std::int32_t loopStartTick = -1;
    std::int32_t loopEndTick = -1;
    // Head tempo, as the model's own `0xE8` period (0 = none; the transport decides).
    std::uint16_t headTempoPeriod = 0;
};

struct NinSpcTargetSong {
    akao::Sequence sequence;   // driver = Akao; what the Player is built from
    // What the conversion decided, named (the tally channel).
    std::vector<std::string> tally;
};

// Convert. A sequence that is not `SourceDriver::NinSnes` is refused by name — the bridge exists
// for exactly one input shape, and silently accepting another is how a wrong conversion hides.
[[nodiscard]] NinSpcTargetSong ninspcToAkao(const akseq::codec::akao::Sequence& landed,
                                            const NinSpcTargetOptions& options);

// The N-SPC tempo law (docs/132 §2.3: BPM = 625 * operand / 256 at 48 PPQN) expressed in the
// model's `0xE8` period, through the FF7 player's own `bpm = period * kBpmPerPeriod`.
[[nodiscard]] std::uint16_t ninSpcTempoPeriodFor(std::uint8_t tempoOperand) noexcept;

}  // namespace akseq::codec::snes
