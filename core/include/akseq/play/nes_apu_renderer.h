// Akao Sequencer — the NES APU renderer behind the play::Renderer boundary (docs/189 §189.5 P5).
//
// WHAT IT IS. The adapter that lets a NES-declared output target sound through its OWN machine: it consumes the
// target-neutral `HubSchedule` and drives `chip::NesApu` (the verified 2A03 core, docs/189 §189.13). It carries no AKAO
// opcode and no bank vocabulary; the plan is the input.
//
// THE VOICE MAP, stated rather than hidden:
//   * melodic tracks are assigned pulse 1, pulse 2, triangle in plan order (the 2A03's three melodic voices);
//   * the first percussion track is assigned the NOISE channel;
//   * further tracks have no NES voice: they are DROPPED and COUNTED (`status().notesStolen`, named in `report()`).
// Pitch comes from the plan in MIDI-note+cents; the timer laws are the 2A03's own (pulse: CPU/(16*(t+1)); triangle:
// CPU/(32*(t+1))); velocity becomes a constant-volume level. The APU mixer is unipolar, so the output is DC-blocked
// with a one-pole filter to sit on the transport's centred bus.
//
// NAMED LIMITS of this increment: the sweep unit and the triangle linear counter are not applied (they are parsed by
// the core only); pitch is quantised to the APU's 11-bit timers; note gate is exact to the block boundary rather than to
// a sample; per-note drum identity is the plan's own schema-v1 gap (the whole track is percussion).
#pragma once

#include "akseq/chip/nes_apu.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/renderer.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace akseq::play {

class NesApuRenderer final : public Renderer {
 public:
  explicit NesApuRenderer(unsigned sampleRate = chip::NesApu::kNativeSampleRate);

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void releaseAll() noexcept override;
  void render(float* left, float* right, std::size_t frames) noexcept override;

  [[nodiscard]] std::uint64_t frameAtTick(std::int32_t tick) const noexcept override;
  [[nodiscard]] std::int32_t tickAtFrame(std::uint64_t frame) const noexcept override;
  [[nodiscard]] std::int32_t lengthTicks() const noexcept override;
  [[nodiscard]] std::size_t soundingVoiceCount() const noexcept override;
  [[nodiscard]] SdspVoiceView voiceView(std::size_t slot) const noexcept override;
  [[nodiscard]] RendererStatus status() const noexcept override;

  // What the plan could not carry: deterministic lines the caller prints next to the engine's own counts.
  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }

  // THE REGISTER OBSERVER: every APU write this renderer makes, in order, as (frame, address, value).
  //
  // WHY IT EXISTS. The Mesen 2 MCP fork records the HARDWARE's APU writes (start_apu_trace/dump_apu_trace), and
  // the only way to compare our renderer against that record is to log the same three fields from THIS path -
  // the shipped one, not a re-implementation of its laws in a probe. `chip::NesApu` has no read-back, so the
  // writes are observed as they are issued. Null (the default) costs one branch per write and changes nothing.
  using RegisterObserver = std::function<void(std::uint64_t frame, std::uint16_t address, std::uint8_t value)>;
  void setRegisterObserver(RegisterObserver observer) { observer_ = std::move(observer); }

 private:
  // THE ONE PLACE A REGISTER IS WRITTEN, so the observer cannot miss a path (startNote, applyVolume,
  // stopChannel, configureFromPlan).
  void writeRegister(std::uint16_t address, std::uint8_t value) noexcept;
  RegisterObserver observer_;
  enum class VoiceKind : std::uint8_t { Pulse1 = 0, Pulse2 = 1, Triangle = 2, Noise = 3 };
  struct Channel {
    VoiceKind kind = VoiceKind::Pulse1;
    std::vector<ScheduleNote> notes;
    std::size_t next = 0;
    bool active = false;
    std::int32_t endTick = 0;
    int track = -1;
    double velocity = 1.0;
    // THE DRIVER'S LEVEL LANE (projectNesSequence's `Volume` points, 0..1). The 2A03 pulse/noise channels have a
    // 4-bit constant-volume field, so the level is applied as the song plays; `levelNow` is the level in force
    // when a note keys on.
    std::vector<hub::HubControlPoint> levels;
    std::size_t nextLevel = 0;
    double levelNow = 1.0;
    int writtenVolume = -1;  // the nibble last written to this channel's register (-1 = none yet)
  };

  [[nodiscard]] double bpmAtTick(std::int32_t tick) const noexcept;
  [[nodiscard]] bool assign(const HubSchedule& schedule, std::string* error);
  void startNote(Channel& channel, const ScheduleNote& note) noexcept;
  void stopChannel(Channel& channel) noexcept;
  void applyVolume(Channel& channel) noexcept;

  unsigned sampleRate_ = chip::NesApu::kNativeSampleRate;
  chip::NesApu apu_;
  HubSchedule schedule_{};
  std::array<Channel, 4> channels_{};
  std::uint64_t renderedFrames_ = 0;
  double dcX1_ = 0.0;
  double dcY1_ = 0.0;
  std::size_t notesStarted_ = 0;
  std::size_t notesDropped_ = 0;
  std::size_t notesEnded_ = 0;
  std::vector<std::string> report_;
};

}  // namespace akseq::play
