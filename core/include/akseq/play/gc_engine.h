// Akao Sequencer — the GAMECUBE DSP ENGINE (docs/189 P5, docs/194/195).
//
// THE USER, 2026-11-14: "if the gamecube output driver does not exist, create it." This is that engine's
// renderer. It sounds a `play::HubSchedule` through the shared scheduler/envelope/mixer code with the GameCube's
// own material: the source's GC ADPCM4 frames decoded once (no PSX ADPCM bake, no resampling to 44.1 kHz for the
// SPU), the hub's instrument regions selecting samples by the plan's own ids, and explicit sample ids so the
// shared engine does not have to believe the GC ids are "psx:smp:N" ordinals.
//
// HONEST LIMITS, each in the report rather than faked: the JAS envelope is carried as the hub's seconds-based
// ADSR lane (fitted from the bank's volume oscillator; a bank that states none gets the documented default), the
// Pitch/Pan/FX oscillators are not sounded (their width/vertex unit is unmeasured), the AX reverb room table is
// unmeasured, so playback is DRY (`PlaybackReverb::GcDspReverb` is declared, the unit is named not built); the
// voice count (64) is the classic AX software model, not a measured hardware number (docs/195 §10), and the VU
// strip still publishes eight slots until the meters widen.
//
// The renderer interface is the one every engine uses (docs/189 P1), so Playback does not grow a second audio
// path for it: it is installed in the same native-engine slot as the S-DSP/N64/SPU2 renderers.

#ifndef AKSEQ_PLAY_GC_ENGINE_H
#define AKSEQ_PLAY_GC_ENGINE_H

#include "akseq/play/renderer.h"
#include "akseq/play/gc_material.h"
#include "akseq/play/sdsp_engine.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace akseq::play {

struct GcDspEngineConfig {
  unsigned sampleRate = 48000;
  // THE CLASSIC AX SOFTWARE MODEL, not a measured hardware count (docs/195 §10 keeps the AX number unmeasured).
  int maxVoices = 64;
  std::shared_ptr<const GcNativeMaterial> material;
};

class GcDspRenderer final : public Renderer {
 public:
  explicit GcDspRenderer(const GcDspEngineConfig& config);

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  void render(float* left, float* right, std::size_t frames) noexcept override;
  [[nodiscard]] std::uint64_t frameAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] std::int32_t tickAtFrame(std::uint64_t frame) const noexcept override;
  [[nodiscard]] std::int32_t lengthTicks() const noexcept override;
  [[nodiscard]] std::size_t soundingVoiceCount() const noexcept override;
  [[nodiscard]] SdspVoiceView voiceView(std::size_t slot) const noexcept override;
  [[nodiscard]] RendererStatus status() const noexcept override;

  [[nodiscard]] std::size_t nativeSamples() const noexcept;
  [[nodiscard]] std::size_t plannedNotes() const noexcept;
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept;
  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }

 private:
  GcDspEngineConfig config_{};
  SdspEngine engine_{};
  std::vector<std::string> report_;
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_GC_ENGINE_H
