// Akao Sequencer — the SOURCE-BYTE families -> neutral hub projection (docs/158 Phase 1, docs/120 H2).
//
// WHY THIS ADAPTER EXISTS. docs/154/156 projected the PS1 (FF7/8/9) and SNES-AKAO (FF4/5/6/CT/RD) models into
// the neutral hub, but three input families land in the SAME `codec::akao::Sequence` shape carrying their OWN
// source bytes: N-SPC (`SourceDriver::NinSnes`: Super Mario World, ActRaiser 1/2), Suzuki
// (`SourceDriver::SuzukiSnes`: Seiken Densetsu 3, Super Mario RPG) and NES (`SourceDriver::Nes`: FF1/2/3).
// None of them had a neutral-hub projection, so an imported one of those documents could not be edited as a
// hub score at all - the owner's 2026-11-06 report ("this is a sequencer, not a viewer"; docs/158). This
// module is the first H2 adapter pair: N-SPC and Suzuki. NES is the next increment (docs/158 §158.4).
//
// WHAT IS PROJECTED, AND WHAT IS NAMED INSTEAD OF INVENTED. The landed model states the note events (with the
// driver's sounding length and tie folding), the track/end ticks, the family's own tempo command, the effect
// commands the edit layer's driver-aware lane reader already derives (`edit::effectLanes`), the S-DSP echo
// registers the snapshot captured, and the `play::AkaoBank` the family's bank builder produced. The hub is
// filled only from those: volume/pan/reverb-send breakpoints, the song-level echo state, the bank identities
// and the timing. Everything without a measured hub home is REPORTED, never zeroed: the N-SPC/Suzuki
// vibrato/tremolo depth laws are not measured, the tempo fades/relative tempo are not projected, and a mixed
// melodic track's percussion notes have no per-note drum identity in schema v0 (docs/158 §158.5).
//
// THE LOOP. The landed N-SPC/Suzuki model unrolls its pattern passes into events and does NOT carry the
// snapshot playlist's loop, so the caller that owns the playlist (the shell route, in Phase 2) supplies the
// loop ticks through the options. When it does not, the hub loop stays `None` and the report says so - a loop
// invented from repeated byte offsets would be a guess.
//
// THE BANK. The family's bank is the `play::AkaoBank` its builder already produces: the source BRR bytes are
// transcoded to the PS1 ADPCM the bridge and the Player play, so the hub samples are `psx_adpcm` at 44.1 kHz
// and `encodedBytes` carries the source BRR size the builder recorded. The report states that rather than
// presenting the transcoded bank as a native S-DSP one.
//
// ADAPTERS DO NOT DECIDE FIDELITY (docs/154 D-hub-3): they report what the source has and what it cannot
// represent; the planner writes the per-target fidelity map. Nothing here invents a value the model did not
// read - an absent field is left absent.

#ifndef AKSEQ_HUB_SOURCE_BYTE_PROJECTION_H
#define AKSEQ_HUB_SOURCE_BYTE_PROJECTION_H

#include "akseq/hub/hub_score.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::codec::akao {
struct Sequence;
}  // namespace akseq::codec::akao

namespace akseq::play {
struct AkaoBank;
}  // namespace akseq::play

namespace akseq::hub {

struct SourceByteProjectionOptions {
  std::string sourceDriver;     // provenance id from the route ("actraiser", "smw", "sd3", "smrpg", ...)
  std::string sourceName;
  std::string sourceContainer;
  std::string decodedAt;        // ISO-8601, caller-supplied so the projection stays deterministic
  bool nativeAnchor = true;     // the caller has byte-faithful native bytes for this document
  // THE PLAYLIST LOOP, when the caller read it from the snapshot. All three must be present for the hub loop
  // to be set; absent means the source model (which unrolls passes) did not state it and it is not invented.
  std::optional<std::int32_t> loopStartTick;
  std::optional<std::int32_t> loopEndTick;
  HubLoopKind loopKind = HubLoopKind::None;
  int loopExecutions = 1;       // meaningful only for HubLoopKind::Counted
};

struct SourceByteProjectionResult {
  HubScore score;
  std::vector<std::string> report;  // English lines: what was projected, and what was not (named)
};

// Projects an N-SPC (`SourceDriver::NinSnes`) or Suzuki (`SourceDriver::SuzukiSnes`) document. The bank is the
// family's own `play::AkaoBank` (null is allowed and named in the report). Any other driver is REFUSED with a
// report line and an empty score - the caller must use the adapter for that family (Akao families keep
// `projectPsxSequence` / `projectSnesSequence`).
[[nodiscard]] SourceByteProjectionResult projectSourceByteSequence(
    const codec::akao::Sequence& sequence, const play::AkaoBank* bank,
    const SourceByteProjectionOptions& options = {});

// ---------------------------------------------------------------------------
// NES (FF1/FF2/FF3) — the third source-byte family (docs/158 Phase 1c)
// ---------------------------------------------------------------------------
//
// The NES model is the docs/40 landing into the same `Sequence` shape: master ticks (two per NES frame),
// canonical categories, the source's own bytes in `opcode`/`raw`, per-channel tempo commands, and loops as
// edge pairs (`Category::Loop` `LoopStart` closed by `LoopUntil`, or `Category::Jump` `LoopForever` whose
// `target` is the `LoopStart`'s event index). Its bank is the `play::AkaoBank` the NES route builds for the
// AKAO player (the 2A03 voices transcoded to the PS1 ADPCM the bridge plays).
//
// WHAT THIS PROJECTS: timing, notes (key-less percussion events are counted and named, not given an invented
// pitch), the FF2/FF3 tempo commands (they carry BPM directly), the widest loop pair across the channels
// (with the other pairs named - the hub has one loop, the hardware has one per channel), the bank identities
// and the stated velocity default. NOT projected in this increment, counted and named: FF1's `TempoTable`
// (its per-engine length-table law is not expressed in hub units yet), the FF1/FF2/FF3 volume/envelope
// `Volume` events (their level law is per engine and the hub has no 2A03 level lane), the pulse duty / noise
// period flags, and the driver's pitch slides (`PitchSlide` control events; the hub's slide lane wants an
// absolute end pitch, which the landed event carries only relative to its note).
struct NesProjectionOptions {
  std::string sourceDriver;     // provenance id from the route ("ff1", "ff2", "ff3", ...)
  std::string sourceName;
  std::string sourceContainer;
  std::string decodedAt;        // ISO-8601, caller-supplied so the projection stays deterministic
  bool nativeAnchor = true;
};

struct NesProjectionResult {
  HubScore score;
  std::vector<std::string> report;
};

[[nodiscard]] NesProjectionResult projectNesSequence(const codec::akao::Sequence& sequence,
                                                     const play::AkaoBank* bank,
                                                     const NesProjectionOptions& options = {});

}  // namespace akseq::hub

#endif  // AKSEQ_HUB_SOURCE_BYTE_PROJECTION_H
