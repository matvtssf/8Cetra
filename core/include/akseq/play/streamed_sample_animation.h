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
// block run), so the voice keeps its attack, pitch, envelope and pan and only its TIMBRE evolves.
[[nodiscard]] StreamedSampleAnimationResult buildStreamedNoiseAnimation(const StreamedNoiseRequest& request);

// THE SAME INSTRUMENT, BUT AS ONE LONG LOOPING SAMPLE INSTEAD OF A 48-SAMPLE LOOP.
//
// The synthetic animation above writes a reference cut into the row's OWN loop. That is right for the
// PlayStation bank layout it was built for, whose streamed rows hold a whole frame of audio in their loop.
// The AKAO resident SFX noise sample does NOT: its loop is 27 BRR bytes at byte 27, i.e. 48 samples, and at
// 44.1 kHz a 48-sample loop repeats at 919 Hz. Measured 2026-10-27 on the shipped build: the streamed layer
// of `999 Quiet Beach` is a NARROW TONE whose top spectral peaks all sit at 807.2-808.3 Hz -- the loop
// frequency, not noise. The user, hearing exactly that: *"the streaming noise sounds wrong, it sounds like a
// tone when it's not supposed to be a tone"*.
//
// This function makes the row play the user's reference recording ITSELF: the same long, clean loop the
// PlayStation export already bakes (`kStreamedNoiseLongLoop*`, 1484 SPU-ADPCM blocks, 0.942 s, seam 0.66x the
// median step), appended to the bank's sample bytes and pointed at by the row. No per-frame animation is
// attached to that row any more, so there is no short loop to buzz at its own frequency; the recording's
// aperiodicity is what is heard.
//
// `contentShiftSemitones` PRE-TRANSPOSES THE STORED RECORDING (0 keeps it as recorded). MEASURED WHY IT IS
// NEEDED (docs/172 section 4): the AKAO songs that play this instrument do so with LOW notes -- FF5 Musica
// Machina's noise track has a duration-weighted mean key of 38 and a median of 36, i.e. 31-33 semitones below
// the instrument's 69 unity key -- so a row at the cartridge's own tuning plays the recording about 2.6
// octaves down, and lowering the row's unity to compensate is blocked by the pitch-register ceiling (+24
// semitones; the app uses `PitchRange::WrapSnes` for SNES targets, so the top notes would WRAP). Pitching the
// STORED recording up by N semitones is the equivalent move that keeps every register legal: the note's
// register is unchanged, only the sample's content sits higher. The recording's content is almost entirely
// below 2.7 kHz (noise2 octave bands: 0.2 % above 2.7 kHz), so a shift is alias-free while the highest played
// note's +2.38x keeps the shifted content under Nyquist: 2700 Hz x 2^19/12 x 2.38 = 19.3 kHz.
[[nodiscard]] bool replaceStreamedRowWithReferenceLoop(AkaoBank& bank, std::size_t articulation,
                                                       std::string* detail,
                                                       int contentShiftSemitones = 0);

// THE SAME REPLACEMENT, AS THE PLAN'S THREE PITCH ZONES (docs/172 section 6) -- and, since the user's
// 2026-11-10 whine report, SAMPLED AT THE ZONES' OWN PITCHES (their words: "just sample the noise
// sound from ff5noise.spc at different pitches and no ADSR/echo/LFOs set etc and utilize that").
//
// WHAT CHANGED AND WHY. The first build stretched ONE recording (the key-73 sustain) across the whole
// keyboard by register alone. That take carried our PSX re-encode's quantisation hash -- 62 % of its
// energy above 16 kHz, a band the cartridge's 32 kHz origin never had -- and high registers folded it
// past the SPU's Nyquist: the user's "really high pitch whine". The zone instrument now plays a
// DIFFERENT RECORDING PER ZONE, each made at (or transposed to) its zone's own pitch and band-limited
// to the S-DSP's 16 kHz band, so every note plays near 1x of a take that contains only what the
// cartridge could have produced. The takes are the fixture's own sound, dry: no envelope shaping
// beyond the row's flat sustain, no echo, no LFOs (`snes_spc_route_audit sustain`, a minimal
// sequence with no reverb/LFO cues).
//
// `zones[]` is ONE ENTRY PER PITCH ZONE in ASCENDING KEY ORDER (low, mid, base -- zone boundaries are
// the plan's fixed 44/45 and 64/65 keys). Each names its recording, its measured loop window (whole
// 28-sample blocks), and the key the recording was RENDERED AT (`renderKey`). The pitch law: a row
// whose undoed unity is V plays zone k at unity `V + renderKey[k] - renderRowUnity`, where
// `renderRowUnity` is the undoed unity of the row the takes were rendered through -- so every key K
// sounds exactly like the rendered row sounded at key K (the editor audition the user rules on), on
// ANY target row regardless of its own tuning. Two zones sharing a recording (same pointer, count and
// window) share ONE appended run -- that is how the reference-loop form below keeps its single sample.
//
// `targetRms > 0` levels each run toward that RMS, capped so no run clips (the gain never pushes a
// sample past 30000); 0 keeps the recordings' own level.
//
// Idempotent per row: a second call naming a row that already carries its split returns true and
// changes nothing. False + no change when a window is not whole blocks inside its recording, the
// encoder does not produce the exact run, or `articulation` is out of range.
struct NoiseZoneRecording {
  const std::int16_t* pcm = nullptr;
  std::size_t count = 0;
  std::size_t loopStart = 0;
  std::size_t loopEnd = 0;
  int renderKey = 0;
};

[[nodiscard]] bool installNoiseKeyZones(AkaoBank& bank, std::size_t articulation,
                                        const NoiseZoneRecording* zones, std::size_t zoneCount,
                                        int renderRowUnity, double targetRms, std::string* detail);

// THE PRODUCTION FF5/FF6 FORM: the three generated zone takes (`kStreamedNoiseZone*`,
// wave/ff5noise_render{33,54,73}.wav, keys 33/54/73, render row unity 71), levelled toward the row's
// own decoded RMS. The base slot row's zone unities are exactly the render keys.
[[nodiscard]] bool installFf5NoiseKeyZones(AkaoBank& bank, std::size_t articulation,
                                           std::string* detail);

// THE REFERENCE-LOOP FORM (`wave/noise2.wav`): all three zones share the ONE long looping take, the
// unities at the row's own unity and 18/36 below it -- the CT SRCN-7 instrument's shape, unchanged
// from the first build (that route's sound was accepted; only the FF5/FF6 takes were re-sampled).
[[nodiscard]] bool installNoiseKeyZonesReferenceLoop(AkaoBank& bank, std::size_t articulation,
                                                     std::string* detail);

// THE ROW'S DECODED RMS, the level a replacement keeps: the PSX-ADPCM bytes the bank actually stores
// for `articulation` (its start to the next distinct start), decoded with the chip decoder. The level
// match reads THIS rather than the source-domain PCM so every route that replaced the same row
// levels by the same number -- the .spc and ROM routes build byte-identical rows, so a gain computed
// here cannot differ between them (the parity rule those routes are pinned by).
[[nodiscard]] double bankRowDecodedRms(const AkaoBank& bank, std::size_t articulation);

// WHETHER THESE BYTES ARE THE AKAO RESIDENT NOISE INSTRUMENT'S PAYLOAD, in EITHER form the bytes
// exist in. The instrument table's sha256 keys the SNAPSHOT's DIR payload -- the driver's UPLOAD
// form, a silent 9-byte block (header `$02`, the loop-start marker) prepended to the record's bytes
// -- while a CARTRIDGE-library row holds the record without that prefix. A bank route that joins by
// payload identity must accept both, or a sample the snapshot routes zone stays captured on the ROM
// route (measured: FF5 "Musica Machina"'s program-4 row was zoned on the .spc side and not on the
// ROM side, which the route census caught as 232 diverged notes).
[[nodiscard]] bool isStreamedNoisePayload(std::span<const std::uint8_t> payload);

// THE PROGRAMS HALF OF THE INSTALL, FOR THE ROUTES WHOSE MAP LANDS LATE. The CT/FF6 ROM routes append
// their zone rows while the song's program map is still a local vector, so the install there records
// the split with `midProgram`/`lowProgram` -1; this pass allocates them against the FINAL map -- the
// same `firstFreeNoiseProgram` law, so both routes of a song allocate the same numbers and the
// cartridge/snapshot parity holds. Idempotent: a split that already carries programs is untouched.
void finishNoiseKeyZonePrograms(AkaoBank& bank);

// THE EXPORT HALF: name the zone rows in a SEQUENCE, for the PSX/PS2 writers whose bank record table is
// the FF7 driver's own multi-zone mechanism. Per track, each note on a zoned noise program gets the
// `0xA1 ProgramChange` that names the zone row its key falls in (emitted only when the zone changes, so
// a run of same-zone notes writes nothing), and a note whose pitch slide crosses a zone boundary is
// SPLIT into slurred sub-notes at the boundaries -- the plan's "key 84 -> 65 on baseProgram, key 64 ->
// 45 on midProgram, key 44 -> 21 on lowProgram" -- with the slide's ticks and its 0xA4 ramps divided
// evenly across the segments, so the timeline and the total pitch contour are unchanged. A slide whose
// zones cannot all be named (a split with no allocated programs) is left untouched and named once in
// the report. SNES targets never call this: their driver plays the snapshot's own bank.
//
// The bank is read, never modified; the returned sequence is a copy.
[[nodiscard]] codec::akao::Sequence bakeNoiseKeyZonesIntoSequence(const codec::akao::Sequence& sequence,
                                                                 const AkaoBank& bank,
                                                                 std::vector<std::string>* report);

// THE USER'S TRADE, AS EXPORT-REPORT LINES. For an SNES target the driver does the rewriting itself, so
// nothing is written as animation and the base snapshot's bytes stay; for a PlayStation target there is
// no in-sample animator, so the target-aware plan below states what the exported file carries. The
// capture's own verdict (every played slot static, for every song captured so far) is stated too, so an
// export report never leaves the reader guessing which half applied.
//
// Kept with its original signature because the UI's FF7 host-image export calls it; it delegates to
// `buildStreamedSampleExportPlan` so the report and the written bytes cannot disagree.
[[nodiscard]] std::vector<std::string> streamedSampleExportReport(const AkaoBank& bank, bool snesTarget);

// =============================================================================
// THE TARGET-AWARE EXPORT: THE USER'S 2026-10-22 REQUEST, IMPLEMENTED
// =============================================================================
//
// The user, verbatim: *"there are also ARAM-updating streamed samples being used and the wav file in our
// workspace can be used to play the backup 'noise' sound that's used in FF5/FF6/CT as a secondary noise
// (because the noise clock would be reserved for SFX and this noise would be used as a secondary noise).
// If imported, it wouldn't affect our ARAM count because our output wouldn't encode it as a noise sample
// on SNES drivers like FF5/6/CT since it's a driver feature. On PS1 and PS2 though it should be used as a
// sample that eats the aram budget. And the long loop point needs to be found if used as a sample."*
//
// THE TWO HALVES ARE NOT THE SAME FILE. The bank the Player streams from is NOT the bank a PlayStation
// target must carry:
//   * SNES targets (ff4/ff5/ff6/ct): the backup noise is a DRIVER FEATURE. The target's own unmodified
//     driver streams the sample's contents through ARAM itself and keeps the S-DSP noise clock for SFX,
//     so the export must add NO sample and charge NO ARAM. The plan's bank is a byte-identical copy of
//     the loaded bank (the captured static sample stays exactly as the driver expects it).
//   * PS1 (ff7/ff8/ff9) and PS2 (ffx/SPU2) targets: neither driver has that feature, so the exported bank
//     carries the backup noise as a REAL sample: the whole user reference recording, encoded to the
//     target's SPU-ADPCM at 44.1 kHz and looped at the measured long loop point (the constants
//     `kStreamedNoiseLongLoop*` in `codec/snes/streamed_samples_generated.h`, measured by
//     tools/make_streamed_sample_table.py). The streamed rows are REDIRECTED to it, and its exact byte
//     count is the ARAM charge the plan reports -- that is the trade the user asked for.
enum class StreamedSampleExportTarget {
  SnesDriver,    // ff4 / ff5 / ff6 / ct (also the ct ROM writer's snapshot)
  PlayStation1,  // ff7 host image (compactBankForExport), ff8, ff9
  PlayStation2,  // ffx PSF2 / SPU2 (2 MiB sample RAM profile)
};

[[nodiscard]] const char* streamedSampleExportTargetName(StreamedSampleExportTarget target) noexcept;

// WHAT THE EXPORT COSTS. `addedSampleBytes` is the number the ARAM budget/meter must move by: exactly one
// sample for a PS1/PS2 target (0 for SNES), its SPU-ADPCM block run. `bankSampleBytes` is the exported
// bank's whole sample section, so `bankSampleBytes - addedSampleBytes` is the loaded bank's own bytes.
struct StreamedSampleExportCost {
  std::size_t addedSamples = 0;       // 0 on SNES (driver feature), 1 on PS1/PS2 when a row exists
  std::size_t addedSampleBytes = 0;   // the ARAM charge; equals the encoded block run of the sample
  std::size_t bankSampleBytes = 0;    // the exported bank's whole sample section
  std::size_t aramBudgetBytes = 0;    // the target profile's sample RAM (0 = the SNES snapshot has none)
  bool fitsAram = true;               // bankSampleBytes <= aramBudgetBytes (always true for SNES)
  std::uint32_t loopStartSample = 0;  // the measured long loop start inside the reference recording
  std::uint32_t loopLengthSamples = 0;// the measured loop length (whole 28-sample blocks)
  double loopLengthSeconds = 0.0;
  // THE ENCODED SEAM, not the source-domain one: |decoded[loopStart] - decoded[loopEnd-1]| divided by the
  // median adjacent step of the decoded sample. This is the residual the exported file really has.
  double encodedSeamStepResidual = 0.0;
};

struct StreamedSampleExportPlan {
  // The bank the target's file must carry. SNES: a byte-identical copy of the input. PS1/PS2: the input
  // plus the real looping backup-noise sample, with the streamed rows redirected to it.
  AkaoBank bank;
  StreamedSampleExportTarget target = StreamedSampleExportTarget::SnesDriver;
  bool driverFeature = false;  // SNES and rows present: the driver does it, nothing is added
  StreamedSampleExportCost cost;
  std::vector<std::string> report;  // the user-visible trade lines, appended to the export diagnostics
};

// Build the target-aware export plan (and the report lines that state the trade). Pure: the input bank is
// not modified; the result is deterministic, so the bytes a writer emits and the report a UI prints are
// the same answer.
[[nodiscard]] StreamedSampleExportPlan buildStreamedSampleExportPlan(
    const AkaoBank& bank, StreamedSampleExportTarget target);

}  // namespace akseq::play
