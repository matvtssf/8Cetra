// Akao Sequencer — the hub -> AKAO-PSX projection (docs/189 item D: "a hub->AKAO projection for AKAO targets").
//
// WHY THIS EXISTS. The playback half of the migration is "the hub plan is what sounds" (docs/189 P2c: scheduleFromHub),
// and for a PS1 target the native anchor already IS the projection of the same document, so playback is audited rather
// than routed through this code. What is still missing is the OTHER direction D names: turning an arbitrary hub score
// into an AKAO-PSX `Sequence` - the artifact the PS1 Player and the PS1 writers consume. Without it, a hub document
// that did not come from a PS1 import could not be handed to a PS1 target at all.
//
// WHAT IT CARRIES, AND WHAT IT NAMES. This projection realizes the parts whose laws are established in the model:
// notes (tick/key/duration), program changes (the hub's `psx:art:N` instrument ids), tempo, each track's end, and the
// LEVEL lanes (volume/expression/pan, including their fades, and the per-track reverb send as `0xC2`/`0xC3`), the
// counted loop, the TYPED lanes as APPROXIMATIONS (vibrato as `0xB4`+`0xB5` with the rate code derived from the measured
// 6.25/Hz law and the depth byte as cents; pitch slide as `0xA4` with integer semitones), and the ADSR ENVELOPE lane as
// an APPROXIMATION whose rate fields are chosen by SIMULATING the chip's own `chip::spu::Ramp` generator (nearest time to
// the hub's seconds; release modelled linear, mode commands not emitted). It does NOT invent what has no measured
// inverse: the FF7 vibrato depth law is pitch-relative, the `0xA4` byte carries no cents, the envelope's rate choices are
// quantized and named, the S-DSP echo state and the infinite loop are COUNTED and NAMED in `report`. That is docs/158's
// rule - a projection that cannot carry something exactly says so; it never fabricates exactness.
//
// IT IS NOT YET WIRED INTO PLAYBACK OR A WRITER. This header is the artifact; the next step that consumes it is named in
// docs/189's log, and the test proves the round trip: realize(project(score)) carries the same notes note-for-note.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"

namespace akseq::hub {

struct PsxRealizeOptions {
  // The driver id stamped on the realized sequence's provenance-facing fields. "ff7" is the PS1 model's own.
  std::string sourceDriverId = "ff7";
  // Target driver id used to bake multi-region/drum instruments into per-note program switches when
  // the target driver cannot represent multi-sample instruments natively (e.g. "ff7", "ff4", "ff5", "ff6").
  std::string targetDriverId;
  bool bakeMultiSampleForTarget = true;
  // SPLIT A POLYPHONIC HUB TRACK ONTO ONE REALIZED TRACK PER VOICE. Off by default because the rest of the
  // pipeline still assumes one realized track per hub track: `bakeSourceByteEffects` refuses a sequence whose
  // track count differs from the hub's, so enabling it before that lane map exists turns an export into a hard
  // FAIL (measured 2026-11-17 on the Wii Shop Channel's main theme: 26 realized tracks against a 12-track hub).
  // `tests/hub_planner.cpp` drives it with the flag on so the algorithm stays tested while it is not shipped.
  bool splitPolyphonicTracks = false;
  // THE TARGET TRACK CEILING the split is held to. FF7 (V1_0) carries a 24-bit track mask and sounds one channel
  // per track, so 24 is that format's real limit; the default is the model ceiling. When the source needs more
  // monophonic lanes than this, the busiest lanes are kept and the rest are COUNTED in the report, never truncated
  // silently by the writer.
  std::size_t maxTracks = static_cast<std::size_t>(codec::akao::kMaxTracks);
  // Emit 0xD0 LegatoOn at track start so notes play their full duration without the -2 tick cut
  // (mapped to FE 1A on FF8; dropped on FF9 where full span is already native).
  bool enableLegatoMode = false;
};

struct PsxRealizeResult {
  bool ok = false;
  codec::akao::Sequence sequence;
  std::vector<std::size_t> realizedTrackToHubTrack;
  std::size_t notes = 0;
  // Notes the target track ceiling could not hold (see PsxRealizeOptions::maxTracks). Never silent: the report names
  // the count and the ceiling, and `notes + notesDroppedForTrackLimit` equals the hub's own note count.
  std::size_t notesDroppedForTrackLimit = 0;
  std::size_t programChanges = 0;
  std::size_t multiSampleProgramsInserted = 0;
  std::size_t multiSampleInstrumentsSplit = 0;
  std::size_t tempoPoints = 0;
  std::size_t controlPointsRealized = 0;   // level lanes that became AKAO commands
  std::size_t vibratoPointsApproximated = 0;  // 0xB4/0xB5 emitted from the hub rate/depth (depth law is pitch-relative)
  std::size_t slidePointsApproximated = 0;    // 0xA4 emitted with integer semitones (the byte carries no cents)
  std::size_t envelopePointsApproximated = 0;  // 0xAD/0xAE/0xAF/0xB2 chosen by simulating the chip Ramp
  bool echoApproximated = false;               // the S-DSP echo state became a PS1 reverb preset + depth (named)
  std::size_t controlPointsDropped = 0;   // typed lanes with no measured inverse yet
  std::vector<std::string> report;  // English diagnostic lines; names everything NOT realized
};

[[nodiscard]] PsxRealizeResult realizePsxSequence(const HubScore& score,
                                                  const PsxRealizeOptions& options = {});

}  // namespace akseq::hub
