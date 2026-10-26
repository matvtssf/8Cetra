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
    // THE DRIVER'S FIXED SOUND-EFFECT RATE, as the model's `0xE8` period. Set this on an
    // EFFECT's options to play it at the driver's own SFX tick instead of the stream's Tempo
    // events; 0 keeps the stream's tempo (music's behaviour, and the behaviour of every other
    // caller).
    //
    // WHY AN EFFECT'S `$E7` MUST NOT BE HONOURED: the ActRaiser `$E7` handler is SFX-GATED
    // (A1 `$08B3`: `mov A,$34 / bne ret / ...` — in SFX mode, `$34=$FF`, it returns without
    // writing the music tempo cell `$52/$53`), and the SFX event loop is advanced by the TIMER
    // path (`$0DA0` every 4 timer steps; the MEASURED tick is 8.60 ms per SFX
    // duration unit) which reads no tempo cell at all. All 39 ActRaiser effect streams carry the
    // composer's default `$E7 34`; honouring it made an effect play at 126.9 BPM while the
    // hardware runs its tick at ~145.35 BPM — the user's "sound effects tempo seems slow".
    // Use `ninSpcSfxFixedTempoPeriod()` for the value; a caller that does not know it is an
    // effect leaves this 0 and keeps the source-faithful tempo stream.
    std::uint16_t fixedTempoPeriod = 0;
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

// THE DRIVER'S FIXED SOUND-EFFECT TICK, in the model's `0xE8` period (~8.60 ms per duration unit =
// ~145.35 BPM at 48 PPQN). MEASURED on the hardware oracle (2026-10-25): the ActRaiser driver calls
// its SFX tick handler (`$0DA0`) on each carry of the accumulator at dp `$43`, and the carry period
// was read directly from a headless Mesen capture of the Opening `.spc` (MCP `read_memory`, dp
// `$43`/`$51`, emulated frame clock): `$43` wrapped 2550 times in 21.931 emulated seconds = **116.28
// Hz = 8.60 ms per duration unit**, while the music accumulator `$51` wrapped 95.48 Hz = 10.473 ms
// against the independently measured 10.449 ms music tick (0.2 % cross-check). The previous 8.5 ms
// came from the driver's timer arithmetic (docs/132 §2.3 and
// the SFX ordering in §9.5; the derivation is in the header comment above `fixedTempoPeriod`):
// `$0DA0` is called every 4 timer0 steps, timer0's target `$10` is (16+1) x 125 us = 2.176 ms, so
// the old arithmetic gave 4 x 2.176 ms = 8.7 ms; the MEASURED value (8.60 ms) supersedes it (the
// difference is inside the derivation's own uncertainty, and both round to the same period).
[[nodiscard]] constexpr std::uint16_t ninSpcSfxFixedTempoPeriod() noexcept {
    // bpm = 60 / (48 * 0.00860) = 145.3488; period = bpm / kBpmPerPeriod, kBpmPerPeriod =
    // 60*4233600/(48*65536*17361) = 0.0046511628 -> 31250 (145.35 BPM through the player, from the
    // measured 116.28 Hz SFX-tick wrap rate — see the comment above).
    return 31250;
}

}  // namespace akseq::codec::snes
