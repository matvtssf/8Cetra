// Akao Sequencer — the playback RENDERER boundary (docs/189 §189.5 P1; docs/188 M1/M2).
//
// WHY THIS EXISTS. Playback must relay the central plan to the SELECTED output driver's engine, and the engines are
// different machines: the PlayStation SPU core in `Player`, the S-DSP renderer in `SdspEngine`, and (planned) the NES
// APU / N64 RSP / software-mixer engines. Playback should depend on the SHAPE all of them share, so adding an engine
// cannot mean editing Playback's audio path again — and so the "declared vs running" story has one object to ask.
//
// THE SHAPE. A renderer is configured from a `HubSchedule` (the target-neutral plan) plus whatever MATERIAL the
// engine needs (samples in the engine's own format, its registers); it is reset, keyed off (`releaseAll`, the
// ring-out), and rendered; it answers the transport's questions in the plan's own units (frames <-> ticks) and
// reports its voices for the VU strip. The engine-specific configuration is captured at construction: the interface
// deliberately does not grow a union of every engine's registers.
//
// THE ONE ENGINE THIS BUILD HAS. `SdspRenderer` wraps `play::SdspEngine` and is what the S-DSP sessions run today;
// it exists so Playback's call sites are written against `Renderer`, and a second engine is an added adapter rather
// than a changed audio path (docs/189 P4/P5).

#ifndef AKSEQ_PLAY_RENDERER_H
#define AKSEQ_PLAY_RENDERER_H

#include "akseq/play/hub_schedule.h"
#include "akseq/play/sdsp_engine.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace akseq::play {

// THE ENGINE-AGNOSTIC COUNTERS a renderer reports each block (the S-DSP engine's own status is wider; these are the
// ones the shared path reads: what started, what was lost, what is still sounding).
struct RendererStatus {
  std::size_t notesStarted = 0;
  std::size_t notesStolen = 0;
  std::size_t missingSamples = 0;
  std::size_t notesEnded = 0;
  std::size_t activeVoices = 0;
};

class Renderer {
 public:
  virtual ~Renderer() = default;

  // Configure from the plan. The engine-specific material is already held by the implementation (captured when the
  // renderer was built), which keeps this signature the same for every engine.
  virtual bool configureFromPlan(const HubSchedule& schedule, std::string* error) = 0;

  virtual void reset() noexcept = 0;
  // Key every sounding voice off: the renderer's ring-out, as the transport's pause/stop uses it.
  virtual void releaseAll() noexcept = 0;
  // WHICH TRACKS ARE AUDIBLE (mute + solo folded by the shell into one mask). Tracks 0..63; engines without a
  // track model may ignore it, but the ones that have one must not silently disagree with the mixer.
  virtual void setMutedTracks(std::uint64_t mask) noexcept { (void)mask; }
  virtual void render(float* left, float* right, std::size_t frames) noexcept = 0;

  [[nodiscard]] virtual std::uint64_t frameAtTick(std::int32_t tick) const noexcept = 0;
  [[nodiscard]] virtual std::int32_t tickAtFrame(std::uint64_t frame) const noexcept = 0;
  [[nodiscard]] virtual std::int32_t lengthTicks() const noexcept = 0;
  [[nodiscard]] virtual std::size_t soundingVoiceCount() const noexcept = 0;
  [[nodiscard]] virtual SdspVoiceView voiceView(std::size_t slot) const noexcept = 0;
  [[nodiscard]] virtual RendererStatus status() const noexcept = 0;
};

// THE S-DSP ENGINE BEHIND THE BOUNDARY (docs/189 D189-2/D189-3). The config is the engine's own; the renderer
// interface is what Playback knows.
class SdspRenderer final : public Renderer {
 public:
  explicit SdspRenderer(const SdspEngineConfig& config);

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
  // The configure-time resolution counts (docs/189 P4): a caller refuses the engine path by name when a family's hub
  // sample identities resolve to none of the caller's samples.
  [[nodiscard]] std::size_t plannedNotes() const noexcept { return engine_.plannedNotes(); }
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept { return engine_.plannedNotesWithSample(); }
  [[nodiscard]] double echoWetEnergy() const noexcept { return engine_.echoWetEnergy(); }

  // The engine itself, for a caller that must reach an S-DSP-only facility (and for the check that proves the
  // adapter and the engine render the same PCM).
  [[nodiscard]] SdspEngine& engine() noexcept { return engine_; }

 private:
  SdspEngineConfig config_{};
  SdspEngine engine_{};
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_RENDERER_H
