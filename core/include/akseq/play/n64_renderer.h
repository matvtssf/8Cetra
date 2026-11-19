// Akao Sequencer — the NINTENDO 64 audio engine behind the play::Renderer boundary (docs/189 189.18).
//
// WHY IT EXISTS. An N64 (EAD AudioSeq/MML) import is a real N64 song: its samples are VADPCM and its engine is the N64
// audio microcode with its own 16-channel pool and AL aux reverb bus. Before this renderer, Playback relayed every N64
// session through the PlayStation SPU (docs/188): the samples were transcoded to PSX ADPCM and listened to through the
// PS1 reverb. This renderer is the N64 target's own engine: the hub plan in, the import's NATIVE material out.
//
// THE MATERIAL IS NOT A SECOND CONVERSION. `buildN64Bank` already decodes each used VADPCM sample with
// `codec::n64::decodeVadpcm` while it builds the PSX transcode; the decoded PCM is kept on the build (N64NativeSample)
// and carried on `ImportedSong::n64NativeBank`. This renderer sounds THAT material — the native decode, not the PSX
// re-encode — through the shared seconds-based scheduler/envelope/mixer. The VADPCM decode itself is the measured
// reference decoder in `codec/n64/vadpcm.h`.
//
// THE ENGINE'S OWN PARTS: a 16-voice pool (the N64 AL channel count; a sounding note beyond it steals the quietest and is
// counted), the AL AUX BUS through `play::N64Reverb` (the measured SM64 session presets / Zelda64 sReverbSettings), fed by
// the voice-sum send tap. NAMED LIMITS: the plan carries no per-voice N64 send amount, so every sounding voice is tapped
// and the depth is the reverb unit's own send gain; the N64 envelope tables are not re-derived (the hub's seconds-based
// ADSR lane is the envelope, the same neutral law the other engines use); the sample pitch uses the hub's root-key/rate
// fields. None of these is a silent relabel.

#ifndef AKSEQ_PLAY_N64_RENDERER_H
#define AKSEQ_PLAY_N64_RENDERER_H

#include "akseq/codec/n64/n64_bank.h"
#include "akseq/play/n64_reverb.h"
#include "akseq/play/renderer.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace akseq::play {

struct N64RendererConfig {
  unsigned sampleRate = 44100;  // the host output rate; the N64 AI rate is folded through the plan's sample rates
  int maxVoices = 16;           // the N64 audio channel count
  double masterVolume = 0.5;
  // THE N64 RELEASE-SPEED LAW (docs/199). The plan's ADSR lane states the SOURCE's release seconds; the N64 target
  // plays them at this multiple. 0.5 was set from the user's 2026-11-14 ear report on in-app N64 playback - "the
  // release speed might be a bit too long, maybe 2x slower than it should be? can you half the speed?" - and is
  // measured by the fixture-free check in tests/n64_playback.cpp section [8] (the same engine at 1.0 measures
  // ~2x the frames). It lives on the TARGET, not in the bank conversion, so an N64 export (and a PSX playback of
  // the same song) keeps the lane's own seconds.
  double releaseScale = 0.5;
  // THE NATIVE MATERIAL (parallel to the bank's articulation rows), and the AL aux reverb's own facts:
  std::shared_ptr<const codec::n64::N64NativeBank> material;
  N64ReverbSystem reverbSystem = N64ReverbSystem::Sm64;
  int reverbPreset = -1;  // -1 = the engine catalogue's default for the system
  // THE SEND LEVEL IS THE GAME'S OWN PER-VOICE WET FRACTION (2026-11-15, docs/200 §200.12). The mu MiniUSF oracle
  // reports every OoT channel at `dry 32767, wet 20480` - a wet fraction of 20480/32767 = 0.625 - so an engine that
  // feeds the full voice sum into the AL unit sends 1.6x too much and sounds like "the echo is far too deep" (the user's
  // report). 0.625 is that measurement, not a taste knob; the report names it.
  float reverbSendGain = 0.625f;
  std::string targetDriver;
};

class N64Renderer final : public Renderer {
 public:
  explicit N64Renderer(const N64RendererConfig& config);

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  // THE TRANSPORT'S REVERB BYPASS/SOLO on the AL aux bus (the Player's law; see Renderer's comment).
  void setReverbBypassed(bool bypassed) noexcept override {
    reverbBypassed_.store(bypassed, std::memory_order_relaxed);
  }
  void setReverbSoloed(bool soloed) noexcept override {
    reverbSoloed_.store(soloed, std::memory_order_relaxed);
  }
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

  // What the engine actually resolved and which named limits apply (Playback copies these into the build summary).
  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }
  [[nodiscard]] std::size_t nativeSamples() const noexcept { return nativeSamples_; }
  [[nodiscard]] std::size_t plannedNotes() const noexcept;
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept;

 private:
  N64RendererConfig config_{};
  std::shared_ptr<const codec::n64::N64NativeBank> material_;
  SdspEngine engine_{};
  N64Reverb reverb_{};
  std::atomic<bool> reverbBypassed_{false};
  std::atomic<bool> reverbSoloed_{false};
  std::vector<std::string> report_;
  std::size_t nativeSamples_ = 0;
  // Scratch owned by the renderer (no allocation on the audio path once grown).
  std::vector<float> dryLeft_;
  std::vector<float> dryRight_;
  std::vector<float> sendLeft_;
  std::vector<float> sendRight_;
  std::vector<float> sendInterleaved_;
  std::vector<float> stereoInterleaved_;
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_N64_RENDERER_H
