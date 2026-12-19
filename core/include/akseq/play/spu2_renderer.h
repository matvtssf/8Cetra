// Akao Sequencer — the PS2 SPU2 engine behind the play::Renderer boundary (docs/189 P5, docs/122).
//
// WHY IT EXISTS. An FFX (Square PS2) session used to sound through the Player's PS1-SPU voice core with the SPU2 reverb
// bolted on ("current Player (native, PS2 profile)" in docs/189's matrix). This renderer is the FFX target's own engine:
// the hub plan in, the session bank's PSX-ADPCM material out, through the SPU2 profile's architecture facts.
//
// WHAT IS MEASURED AND WHAT IS NAMED.
//   * The material is the session bank's PSX-ADPCM sections decoded once by the shared bank->PCM builder
//     (`bank_pcm_material.h`) — the SPU2 shares the SPU-ADPCM sample family with the PS1, so this is the engine's own
//     sample data, not a second conversion.
//   * The reverb is the MEASURED SPU2 unit (`chip::spu::Spu2Reverb`, a PCSX2 port, two per-core configs) with the song's
//     own measured preset (`Sequence::reverbType`, the FFX driver's per-song room). Core 0's unit is what this build
//     feeds; core 1's unit is configured for the same room but is NOT fed, because the hub plan carries no per-core voice
//     routing (the measured corpus uses core 0 for every voice; three songs add core-1 voices - both facts are in
//     docs/122 §4 and the gap is NAMED here, never hidden).
//   * 48 voices (the SPU2's two cores x 24), a note beyond the pool steals the quietest voice and is counted.
//   * NAMED: the SPU2's own ADSR modes/rate tables are not separately modelled — the envelope is the hub's
//     seconds-based ADSR lane, the same neutral law the other engines use (docs/122 records that SPU2 and the PS1 share
//     the SPU-ADPCM/ADSR family; this build does not re-derive the SPU2 rate tables); the plan states no per-voice send
//     amount, so the wet bus is the voice sum and the depth is the unit's wet setting.

#ifndef AKSEQ_PLAY_SPU2_RENDERER_H
#define AKSEQ_PLAY_SPU2_RENDERER_H

#include "akseq/chip/spu2_reverb.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/bank_pcm_material.h"
#include "akseq/play/renderer.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::play {

struct Spu2RendererConfig {
  unsigned sampleRate = 48000;  // the SPU2 profile's own rate; the host's rate is folded through the plan's sample rates
  int maxVoices = 48;           // 2 cores x 24
  double masterVolume = 0.5;
  AkaoBank bank;                // the session's sample bank (copied: the renderer must outlive a reload's replacement)
  int reverbPreset = -1;        // Sequence::reverbType; -1/out of range keeps the driver's startup default (Studio Large=3)
  int reverbWetPercent = 100;   // the measured unit's wet depth (the dialog's one meaning across both units)
  std::string targetDriver;
};

class Spu2Renderer final : public Renderer {
 public:
  explicit Spu2Renderer(const Spu2RendererConfig& config);

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void seekToFrame(std::uint64_t frame) noexcept override {
    for (chip::spu::Spu2Reverb& unit : reverbs_) unit.reset();
    engine_.seekToFrame(frame);
  }
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  void setTrackGain(int track, int gain) noexcept override { engine_.setTrackGain(track, gain); }
  void setTrackPan(int track, int pan) noexcept override { engine_.setTrackPan(track, pan); }
  // THE TRANSPORT'S REVERB BYPASS/SOLO on the core-0 unit (the Player's law; see Renderer's comment).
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

  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }
  [[nodiscard]] std::size_t nativeSamples() const noexcept { return material_.decodedSamples; }
  [[nodiscard]] std::size_t plannedNotes() const noexcept;
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept;
  [[nodiscard]] int reverbPreset() const noexcept { return resolvedPreset_; }
  // Verification access: the wet energy the core-0 unit produced (proves the measured unit is actually in the path).
  [[nodiscard]] double reverbWetEnergy() const noexcept { return reverbs_[0].wetEnergy(); }

 private:
  Spu2RendererConfig config_{};
  AkaoBank bank_;
  BankPcmMaterial material_;
  SdspEngine engine_{};
  std::atomic<bool> reverbBypassed_{false};
  std::atomic<bool> reverbSoloed_{false};
  std::array<chip::spu::Spu2Reverb, chip::spu::kSpu2ReverbCores> reverbs_{};
  std::array<chip::spu::Spu2ReverbConfig, chip::spu::kSpu2ReverbCores> reverbConfigs_{};
  int resolvedPreset_ = 3;
  std::vector<std::string> report_;
  std::vector<float> dryLeft_;
  std::vector<float> dryRight_;
  std::vector<float> sendLeft_;
  std::vector<float> sendRight_;
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_SPU2_RENDERER_H
