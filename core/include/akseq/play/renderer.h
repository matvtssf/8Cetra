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

#include <algorithm>
#include <array>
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
  // Seek to an absolute frame, priming state without spending full audio synthesis when the engine supports it.
  virtual void seekToFrame(std::uint64_t frame) noexcept {
    reset();
    if (frame == 0) return;
    std::array<float, 4096> discardL{};
    std::array<float, 4096> discardR{};
    std::uint64_t remaining = frame;
    while (remaining > 0) {
      const std::size_t chunk =
          static_cast<std::size_t>(std::min<std::uint64_t>(remaining, discardL.size()));
      std::fill(discardL.begin(), discardL.begin() + static_cast<std::ptrdiff_t>(chunk), 0.0f);
      std::fill(discardR.begin(), discardR.begin() + static_cast<std::ptrdiff_t>(chunk), 0.0f);
      render(discardL.data(), discardR.data(), chunk);
      remaining -= chunk;
    }
  }
  // Key every sounding voice off: the renderer's ring-out, as the transport's pause/stop uses it.
  virtual void releaseAll() noexcept = 0;
  // WHICH TRACKS ARE AUDIBLE (mute + solo folded by the shell into one mask). Tracks 0..63; engines without a
  // track model may ignore it, but the ones that have one must not silently disagree with the mixer.
  virtual void setMutedTracks(std::uint64_t mask) noexcept { (void)mask; }
  // THE ARRANGEMENT MIXER'S PER-TRACK VOLUME AND PAN OVERRIDES (-1 = song's own state; 0..127 = mixer override,
  // with 64 centre pan — matching Player::setTrackGain / Player::setTrackPan).
  virtual void setTrackGain(int track, int gain) noexcept {
    (void)track;
    (void)gain;
  }
  virtual void setTrackPan(int track, int pan) noexcept {
    (void)track;
    (void)pan;
  }
  // THE TRANSPORT'S REVERB BYPASS/SOLO, ON THE ENGINE PATH (2026-11-15: the buttons moved state on a dormant
  // Player while a native renderer sounded the song). The Player's law is the contract (player.cpp's render
  // chunk): SOLO forces the stage on and sounds the wet return only (the dry voices are muted); BYPASS removes
  // the wet return (the dry path keeps the song's main volume, the tail freezes rather than sounding); with
  // neither, the stage follows the song's own sends/enable. Solo wins when both are held. Engines without a
  // reverb/echo output stage keep the default no-op and say so nowhere — there is nothing to bypass.
  virtual void setReverbBypassed(bool bypassed) noexcept { (void)bypassed; }
  virtual void setReverbSoloed(bool soloed) noexcept { (void)soloed; }
  virtual void render(float* left, float* right, std::size_t frames) noexcept = 0;

  [[nodiscard]] virtual std::uint64_t frameAtTick(std::int32_t tick) const noexcept = 0;
  [[nodiscard]] virtual std::int32_t tickAtFrame(std::uint64_t frame) const noexcept = 0;
  [[nodiscard]] virtual double tickAtFrameF(double frame) const noexcept {
    return static_cast<double>(tickAtFrame(static_cast<std::uint64_t>(frame < 0.0 ? 0.0 : frame)));
  }
  [[nodiscard]] virtual double secondsAtTick(std::int32_t tick) const noexcept {
    (void)tick;
    return 0.0;
  }
  [[nodiscard]] virtual double bpmAtTick(std::int32_t tick) const noexcept {
    (void)tick;
    return 120.0;
  }
  [[nodiscard]] virtual double totalSeconds() const noexcept {
    return secondsAtTick(lengthTicks());
  }
  [[nodiscard]] virtual std::int32_t lengthTicks() const noexcept = 0;
  [[nodiscard]] virtual std::size_t soundingVoiceCount() const noexcept = 0;
  [[nodiscard]] virtual std::size_t voiceCapacity() const noexcept { return 0; }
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
  void seekToFrame(std::uint64_t frame) noexcept override { engine_.seekToFrame(frame); }
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  void setTrackGain(int track, int gain) noexcept override { engine_.setTrackGain(track, gain); }
  void setTrackPan(int track, int pan) noexcept override { engine_.setTrackPan(track, pan); }
  void setReverbBypassed(bool bypassed) noexcept override { engine_.setReverbBypassed(bypassed); }
  void setReverbSoloed(bool soloed) noexcept override { engine_.setReverbSoloed(soloed); }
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
