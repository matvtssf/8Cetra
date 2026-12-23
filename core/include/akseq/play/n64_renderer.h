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
#include "akseq/play/conker_aux_bus.h"  // Conker's own two AL aux buses (2026-11-28)
#include "akseq/play/n64_reverb.h"
#include "akseq/play/renderer.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace akseq::play {

struct N64RendererConfig {
  unsigned sampleRate = 44100;  // the host output rate; the N64 AI rate is folded through the plan's sample rates
  int maxVoices = 16;           // the N64 audio channel count
  double masterVolume = 0.5;
  // THE N64 RELEASE-SPEED LAW. Measured against live NUS-CZLE-USA RDRAM 0x1A7940 (adsrDecayTable[256])
  // and SM64 releaseRate*24 @ 240 Hz: N64 key-off release is LINEAR (constant slope to zero) at 1.0x of the
  // hardware release duration. The older 0.5 default compensated for S-DSP GAIN exponential shaping; now that
  // N64Renderer uses true linear N64 release and native unquantized envelopes, 1.0 matches hardware 1:1.
  double releaseScale = 1.0;
  // THE NATIVE MATERIAL (parallel to the bank's articulation rows), and the AL aux reverb's own facts:
  std::shared_ptr<const codec::n64::N64NativeBank> material;
  N64ReverbSystem reverbSystem = N64ReverbSystem::Sm64;
  int reverbPreset = -1;  // -1 = the engine catalogue's default for the system
  std::optional<N64ReverbParameters> customReverbParameters;
  // THE SEND LEVEL IS THE MASTER BUS GAIN ON TOP OF THE PER-VOICE HUB REVERB SEND (docs/200 §200.12).
  // Per-voice `voice.reverbSend` now carries the channel's N64 wet fraction (`reverbVol/127`, mapped
  // from 0xC2/0xEA), so `reverbSendGain = 1.0` preserves the song's exact per-channel wet levels.
  float reverbSendGain = 1.0f;
  std::string targetDriver;
  // THE SONG'S PER-VOICE FILTER AUTOMATION, in the PLAN's ticks (2026-11-28). Conker's music drives a resonant
  // low-pass per channel (CC33 = the resonance amount and the enable, CC34 = the KEY-TRACKED cutoff, whose law
  // is `filterPitch = 440 * 2^((cents/100 + CC34 - 64)/12)`) and this is how it reaches the engine, which has
  // no lane for it otherwise. `configureFromPlan` converts the ticks to frames once the plan's tempo map is
  // known; an empty vector leaves the engine with no filter events, which is every other family's state.
  struct FilterMove {
    std::int32_t tick = 0;
    int track = 0;                 // the PLAN track
    double cutoffSemitones = 0.0;  // key-tracked offset (Conker)
    double cutoffHz = 0.0;         // absolute corner (Impulse Tracker), used when > 0
    int amount = 0;                // the source's own resonance AMOUNT (Conker's CC33): Q = max(amount,10)/10
    bool enabled = false;
  };
  std::vector<FilterMove> filterMoves;
  struct PriorityMove {
    std::int32_t tick = 0;
    int track = 0;
    int priority = 5;
  };
  std::vector<PriorityMove> priorityMoves;
  // CONKER'S OWN AUX BUS (2026-11-28): the two delay networks `n_alFxNew` builds from the ROM's 66-int blocks.
  // When this is set the renderer runs THEM instead of this build's EAL session presets, because a Conker song's
  // reverb is the game's own unit - the preset catalogue describes a machine this music never plays on.
  std::shared_ptr<const codec::n64::ConkerFxParameters> conkerAuxBus;
};

class N64Renderer final : public Renderer {
 public:
  explicit N64Renderer(const N64RendererConfig& config);

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void seekToFrame(std::uint64_t frame) noexcept override {
    reverb_.reset();
    auxBus_.reset();
    engine_.seekToFrame(frame);
  }
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  void setTrackGain(int track, int gain) noexcept override { engine_.setTrackGain(track, gain); }
  void setTrackPan(int track, int pan) noexcept override { engine_.setTrackPan(track, pan); }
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
  [[nodiscard]] std::size_t voiceCapacity() const noexcept override { return engine_.voiceCount(); }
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
  ConkerAuxBus auxBus_;            // Conker's own two buses, when the config names them
  SdspEngine engine_{};
  N64Reverb reverb_{};
  MusyXReverb musyxReverb_{};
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
