// Akao Sequencer — the SOFTWARE-MIXER renderer (the IT/tracker target's own engine; docs/189 P5, docs/138).
//
// WHY IT EXISTS. An Impulse Tracker session's "hardware" is a PC software mixer: up to 64 channels, samples in their own
// format, no SPU ARAM, no PSX SPU envelope tables, no hardware reverb. Playback used to relay every non-PSX source through
// the PlayStation SPU (docs/188). This renderer is the IT target's own engine behind the `play::Renderer` boundary: the
// hub plan in (tick grid, MIDI+cents pitch, hub-unit controls, seconds-based ADSR lane) and the session's bank samples
// out, mixed here.
//
// WHAT IT SOUNDS, AND FROM WHERE. The material is the SAME `play::AkaoBank` the session carries: the IT importer
// transcoded the module's samples to PSX ADPCM once, and this engine decodes that material with the chip's own decoder
// (`play::decodeSpuAdpcm`) and resamples it. That is the ONE conversion the import already made, not a second one: the
// engine never re-encodes.
//
// THE MIXER MODEL (all named, all stated in the report):
//   * 64 voices (the IT default), a note with no free voice STEALS the quietest voice and is counted;
//   * pitch = sourceRate/hostRate * 2^((note - rootKey)/12) * tuning, linear interpolation;
//   * the envelope is the HUB's seconds-based ADSR lane (the hub unit), with a documented default when a track has no
//     lane - the same seconds-based generator the S-DSP engine uses, so the two engines cannot disagree about a hub
//     envelope; an IT module's own envelope/NNA structures are NOT re-imported and are NAMED as approximated;
//   * pan/volume/expression come from the hub level lanes; there is NO reverb bus (an IT module's reverb is named as
//     not carried);
//   * the output saturates at +-1 like the other engines.
//
// NOT THIS ENGINE'S JOB: writing .it back (the IT writer owns that), importing, or guessing an instrument's IT envelope
// from the canonical model. Those are named gaps, never silent behaviour.

#ifndef AKSEQ_PLAY_SOFTWARE_MIXER_RENDERER_H
#define AKSEQ_PLAY_SOFTWARE_MIXER_RENDERER_H

#include "akseq/play/akao_bank.h"
#include "akseq/play/bank_pcm_material.h"
#include "akseq/play/gc_material.h"
#include "akseq/play/renderer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::play {

// The engine's own configuration: the host rate, the IT channel count, and the output stage's master gain (the
// engine saturates at +-1 after it). The bank is passed separately because it is the material, not a setting.
struct SoftwareMixerConfig {
  unsigned sampleRate = 44100;
  int maxVoices = 256;
  double masterVolume = 0.5;
  // THE NATIVE SOURCE'S PITCH STEP CEILING. A tracker's c5 speed can be far above the host rate (the user's
  // module has 117 kHz and 307 kHz samples), so the S-DSP-era 64x clamp would flatten high notes; 512x decimates.
  double maxPitchStep = 512.0;
  std::string targetDriver;
  std::shared_ptr<const GcNativeMaterial> nativeMaterial;
};

class SoftwareMixerRenderer final : public Renderer {
 public:
  // COPIES the bank: the renderer decodes the PSX-ADPCM sample sections once at configure time and must outlive a
  // reload's replacement of the session bank.
  SoftwareMixerRenderer(const SoftwareMixerConfig& config, const AkaoBank& bank);

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void seekToFrame(std::uint64_t frame) noexcept override { engine_.seekToFrame(frame); }
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  void setTrackGain(int track, int gain) noexcept override { engine_.setTrackGain(track, gain); }
  void setTrackPan(int track, int pan) noexcept override { engine_.setTrackPan(track, pan); }
  void render(float* left, float* right, std::size_t frames) noexcept override;
  [[nodiscard]] std::uint64_t frameAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] std::int32_t tickAtFrame(std::uint64_t frame) const noexcept override;
  [[nodiscard]] double tickAtFrameF(double frame) const noexcept override;
  [[nodiscard]] double secondsAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] double bpmAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] std::int32_t lengthTicks() const noexcept override;
  [[nodiscard]] std::size_t soundingVoiceCount() const noexcept override;
  [[nodiscard]] SdspVoiceView voiceView(std::size_t slot) const noexcept override;
  [[nodiscard]] RendererStatus status() const noexcept override;

  // The configure-time resolution counts (the same honesty seam the S-DSP renderer exposes): how many planned notes the
  // plan states, and how many of them resolved to one of the caller's decoded samples.
  [[nodiscard]] std::size_t plannedNotes() const noexcept;
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept;
  // How many of the bank's articulation rows became a playable sample (the rest are named by the engine as missing).
  [[nodiscard]] std::size_t decodedSamples() const noexcept { return decodedSampleCount_; }
  // How many rows sound the module's OWN frames (an IT import) rather than a decode of the PSX bank.
  [[nodiscard]] std::size_t nativeSamples() const noexcept { return nativeSampleCount_; }
  // The frame-domain filter moves the renderer handed the engine. An IT plan is expanded from the tick-domain
  // lane into a ramp (docs/221 §8); any other source keeps the engine's one-event-per-lane-point set.
  [[nodiscard]] std::size_t filterEventCount() const noexcept { return engine_.filterEventCount(); }
  // The master gain actually handed to the engine after the IT filter headroom (docs/221 §8). The check seam
  // pins that a filtered IT plan gets the headroom and a plan without a filter lane does not.
  [[nodiscard]] double appliedMasterVolumeForCheck() const noexcept { return outputMasterVolume_; }
  // The MCP mixer capture's proof that the dropout pass ran: a stale binary or a Player-only path reports 0.
  [[nodiscard]] std::size_t dropoutRepairsForCheck() const noexcept { return dropoutRepairs_; }

 private:
  SoftwareMixerConfig config_{};
  double outputMasterVolume_ = 0.5;
  bool itSession_ = false;
  // THE MODULE'S OWN MATERIAL IS SOUNDING: the bank rows are an importer's exact PCM (not a PSX decode), so the
  // render-stage click repairs and the configure-stage loop crossfades/fades must not touch them.
  bool nativeMaterial_ = false;
  std::size_t decodedSampleCount_ = 0;
  std::size_t nativeSampleCount_ = 0;
  std::size_t dropoutRepairs_ = 0;
  AkaoBank bank_;
  // THE SHARED BANK -> PCM MATERIAL (bank_pcm_material.h): the same decode the SPU2 engine sounds.
  BankPcmMaterial material_;
  SdspEngine engine_{};
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_SOFTWARE_MIXER_RENDERER_H
