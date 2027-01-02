#pragma once

#include "akseq/play/akao_bank.h"
#include "akseq/play/renderer.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace akseq::play {

// The Genesis / Mega Drive family's native renderer: a high-rate (oversampled)
// YM2612-style four-operator synthesiser, band-limited SN76489 tone generators,
// and interpolated PCM for Sega CD RF5C164, 32X PWM and YM2612 DAC voices.
//
// It is intentionally NOT a cycle-exact emulator.  It reads the hub plan and
// the imported voice bank, then produces float stereo at the host rate with
// linear-phase accumulation, cubic PCM interpolation and the chip's own field
// values (rates, total levels, algorithm, feedback, LFO).  The exact operator
// envelope table is ported from the documented YM2612 rate law because it is
// what makes an FM patch sound like itself; the output stage adds headroom and
// saturation rather than reproducing the 9-bit DAC.
struct GenesisRendererConfig {
  unsigned sampleRate = 44100;
  // 1..4.  Two is the default; 4 is used by the offline quality checks.
  int oversample = 2;
  std::string targetDriver = "genesis";
  // When false, unconverted rows without a GenesisPatch stay silent instead of
  // falling back to defaultFmPatch() placeholder sounds.
  bool allowPlaceholderFallback = true;
};

class GenesisRenderer final : public Renderer {
 public:
  GenesisRenderer(const GenesisRendererConfig& config, const AkaoBank& bank);
  ~GenesisRenderer() override;

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  // Hot-swap the voice bank while playback continues without restarting the song:
  // updates active FM patches in place and re-schedules upcoming notes from the
  // current playhead frame onward.
  void updateBankLive(const AkaoBank& updatedBank);
  void reset() noexcept override;
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override;
  void setTrackGain(int track, int gain) noexcept override;
  void setTrackPan(int track, int pan) noexcept override;
  void render(float* left, float* right, std::size_t frames) noexcept override;

  [[nodiscard]] std::uint64_t frameAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] std::int32_t tickAtFrame(std::uint64_t frame) const noexcept override;
  [[nodiscard]] double tickAtFrameF(double frame) const noexcept override;
  [[nodiscard]] double secondsAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] double bpmAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] std::int32_t lengthTicks() const noexcept override;
  [[nodiscard]] std::size_t soundingVoiceCount() const noexcept override;
  [[nodiscard]] std::size_t voiceCapacity() const noexcept override;
  [[nodiscard]] SdspVoiceView voiceView(std::size_t slot) const noexcept override;
  [[nodiscard]] RendererStatus status() const noexcept override;

  [[nodiscard]] std::size_t plannedNotes() const noexcept { return plannedNotes_; }
  [[nodiscard]] std::size_t plannedNotesWithVoice() const noexcept { return plannedNotesWithVoice_; }
  [[nodiscard]] std::size_t internalVoiceCapacity() const noexcept { return 22; }
  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }

 private:
  void rebuildNoteSchedule();
  struct Impl;
  GenesisRendererConfig config_{};
  AkaoBank bank_{};
  HubSchedule schedule_{};
  std::vector<std::string> report_;
  std::size_t plannedNotes_ = 0;
  std::size_t plannedNotesWithVoice_ = 0;
  std::unique_ptr<Impl> impl_;
};

}  // namespace akseq::play
