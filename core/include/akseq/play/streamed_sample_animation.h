// Akao Sequencer -- the generic animator for a SAMPLE the driver rewrites while it plays.
//
// WHAT THIS IS AND WHY IT IS NOT THE PWM. `AkaoBank::PwmPulse` is one MEASURED law (Chrono Trigger's
// resident instrument-16 pulse: a duty triangle, 31 frames). The user's ruling for the noise instrument
// generalises that shape to any captured stream: *"we do it like we did the pulse width modulation. It
// only PLAYS in our player, and plays in the driver because the driver does it in real time, but then
// when it converts to Playstation we use the sample, fair trade?"* So `AkaoBank::StreamedSample` carries
// a frame set and a measured update rate; this file turns a CAPTURE of the driver's own BRR payload
// states into the PSX-ADPCM frames that animator writes, and states the export trade in one sentence per
// target.
//
// THE MEASUREMENT IS THE INPUT, NOT THIS FILE. `tools/capture_streamed_sample.py` writes the captured
// BRR states, `tools/make_streamed_sample_table.py` bakes them into
// `codec/snes/streamed_samples_generated.h`, and this builder refuses anything that does not add up --
// a state whose BRR walk does not terminate, a static frame that is not the snapshot's payload, a
// captured loop that does not land on the row's own PSX loop block, a frame whose PSX run has a
// different length from the static row's. A capture that cannot be reproduced exactly is not played as
// if it had been.

#pragma once

#include "akseq/play/akao_bank.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::play {

// One captured streamed-sample row turned into animation frames.
struct StreamedSampleAnimationRequest {
  // THE ROW THE BANK ALREADY BUILT (its spuStart/spuLoop are the PSX addresses the Player writes, and
  // `storedRateHz` is the rate the row was resampled to).
  AkaoArticulation row;
  // THE ROW'S WHOLE PSX-ADPCM RUN, in bytes (multiple of 16). The bank builder knows it (the next row's
  // start), and it is what makes the loop-region geometry checkable.
  std::uint32_t rowPsxBytes = 0;
  // THE SNAPSHOT'S BRR PAYLOAD the row was transcoded from, and the BRR byte offset of its loop. The
  // captured states must be the same length, and `framesBrr[staticFrame]` must equal this payload.
  std::span<const std::uint8_t> sourceBrr;
  std::uint32_t sourceBrrLoop = 0;
  // THE MEASURED WRITE RATE, one write per emulated frame for the one payload this corpus streams.
  double updateHz = 0.0;
  // THE CAPTURED STATE THAT IS THE SNAPSHOT'S OWN PAYLOAD -- the static representative the PSX export
  // trade names. -1 when no captured state matched (the builder refuses rather than guess one).
  std::int32_t staticFrame = -1;
  std::vector<std::span<const std::uint8_t>> framesBrr;
};

struct StreamedSampleAnimationResult {
  bool ok = false;
  AkaoBank::StreamedSample sample;
  std::string error;  // why it was refused, empty when ok
};

// Build the animator's frames from a capture. The animation writes ONLY the loop region (the bytes
// before the row's spuLoop are never touched, so the attack, pitch, envelope and phase are untouched --
// the same rule as the PWM pulse). Every frame is re-encoded at the row's own stored rate, resampled
// loop-continuously from the captured BRR loop body, and must land on exactly the row's own loop block
// count; a frame that does not is an error, not an approximation.
[[nodiscard]] StreamedSampleAnimationResult buildStreamedSampleAnimation(
    const StreamedSampleAnimationRequest& request);

// THE STREAMED NOISE INSTRUMENT, the second builder and the one that is SYNTHESISED on purpose.
//
// The user: "you still have not gotten that streaming noise to work. And when I say 'Streaming noise' I do
// not mean water, I mean a noise sample that is streaming its contents through ARAM." The sample is AKAO's
// resident SFX noise sample (45 BRR bytes = 80 samples, loop at byte 27), identical in every AKAO V3/V4
// driver's resident bank and used by FF6 "Strong Wind" (the PMON noise modulator), FF5 "Musica Machina" and
// CT "999 Voice of Lavos". The per-frame capture of .spc playback finds it STATIC because a snapshot cannot
// carry the game side's streaming; the driver's own side of the trade is therefore done by the Player, and
// the stream's CHARACTER is taken from the user's reference recording (embedded in
// `codec/snes/streamed_samples_generated.h`). Every frame is a deterministic cut of that reference,
// re-encoded at the row's own loop geometry; nothing here claims the driver's exact bytes.
struct StreamedNoiseRequest {
  AkaoArticulation row;
  std::uint32_t rowPsxBytes = 0;                 // the row's whole PSX-ADPCM run (multiple of 16)
  std::span<const std::int16_t> referencePcm;    // the user's reference recording, mono
  double referenceRateHz = 44100.0;              // 44100: the PSX loop is played at 44100
  double updateHz = 60.0988;                     // the driver's own per-emulated-frame cadence
  std::size_t frameCount = 64;                   // deterministic cuts; must be >= 2
  // LEVEL, because the reference recording is a LISTENING reference and not a sample: measured
  // 2026-10-20, wave/noise2.wav peaks at 255/32767 (rms 152.9) while the captured noise sample it
  // replaces is near full scale (rms ~26,900). Without this the stream wrote ~-47 dB "silence" into the
  // instrument: Singing Mountain's noise channel rendered rms 5.7 against 300..1000 for the tonal tracks
  // (the user's "sounds like a tone and not a noise sound"), and in Voice of Lavos the sample-4 voices ARE
  // the PMON modulators, so silencing them removed the modulation they feed. The caller passes the RMS of
  // the CAPTURED row's own decoded samples here; a positive value makes every frame share one gain that
  // matches that level (the reference's own frame-to-frame variation is preserved; peaks are clamped).
  // 0 disables the match (tests and callers that deliberately want the raw reference level).
  double targetRms = 0.0;
};

// Build the streaming frames for the noise instrument. The loop region is replaced once per emulated frame
// with a fresh cut of the reference (the PSX loop length is exact: each frame encodes to the row's loop
// block run), so the voice keeps its attack, pitch, envelope and pan and only its TIMBRE evolves -- the
// static sample is what an export carries (the user's fair trade).
[[nodiscard]] StreamedSampleAnimationResult buildStreamedNoiseAnimation(const StreamedNoiseRequest& request);

// THE USER'S TRADE, AS EXPORT-REPORT LINES. For an SNES target the driver does the rewriting itself, so
// nothing is written as animation and the base snapshot's bytes stay; for a PlayStation target there is
// no in-sample animator, so the static representative frame the bank already carries IS the trade. The
// capture's own verdict (every played slot static, for every song captured so far) is stated too, so an
// export report never leaves the reader guessing which half applied.
[[nodiscard]] std::vector<std::string> streamedSampleExportReport(const AkaoBank& bank, bool snesTarget);

}  // namespace akseq::play
