// Akao Sequencer — the NES APU renderer behind the play::Renderer boundary (docs/189 §189.5 P5).
//
// WHAT IT IS. The adapter that lets a NES-declared output target sound through its OWN machine: it consumes the
// target-neutral `HubSchedule` and drives `chip::NesApu` (the verified 2A03 core, docs/189 §189.13). It carries no AKAO
// opcode and no bank vocabulary; the plan is the input.
//
// THE VOICE MAP IS THE NOTE'S OWN INSTRUMENT, NOT THE PLAN'S TRACK ORDER.
//
// The 2A03 has two pulse channels (each with its own duty), a triangle, a noise generator and the DMC's direct DAC.
// A plan note states the NES program number the import emitted (`nes_bank.h`'s contract: program = voice * 16 +
// instrument index, where voices 0..3 are the four pulse duties, 4 is the triangle, 5 the white-tap noise codes, 6 the
// kick, 7 the periodic-tap noise codes and 8+ nothing). That number is what decides:
//
//   * WHICH CHANNEL the track's notes go to (two pulse tracks take pulse 1 and pulse 2 in plan order; a triangle
//     track the triangle; a noise track the noise generator; the kick the DMC DAC);
//   * the PULSE DUTY each note is played at (12.5 / 25 / 50 / 75 % - the four duties are four program blocks, so a
//     song never depended on a default);
//   * the NOISE PERIOD CODE and tap (bit 7 of the code selects the 93-step periodic tap);
//   * the KICK's `$4011` DAC hit.
//
// The previous version assigned voices by PLAN ORDER and hard-coded a 50 % duty on both pulses. The report of
// 2026-11-15 ("the tones are no longer perfect 12.5/25/50/75 % square waves ... tones aren't mapped correctly, the NES
// kick dpcm is not working, noise doesn't sound correct anymore") is that defect: FF3's five channels overflowed the
// three melodic voices, so the NOISE track was dropped and the KICK took the noise channel, and both pulses rang at
// 50 %. A track whose notes state no program (a projection that could not resolve one, or a hand-made plan) falls back
// to plan order and is COUNTED, so the fallback is visible rather than silent.
//
// Pitch comes from the plan in MIDI-note+cents; the timer laws are the 2A03's own (pulse: CPU/(16*(t+1)); triangle:
// CPU/(32*(t+1))). Velocity becomes a constant-volume level, and the driver's own level lane steps it as the song plays.
// The APU mixer is unipolar, so the output is DC-blocked with a one-pole filter to sit on the transport's centred bus.
//
// NAMED LIMITS of this increment: the sweep unit and the triangle linear counter are not applied (they are parsed by
// the core only); pitch is quantised to the APU's 11-bit timers; note gate is exact to the block boundary rather than to
// a sample; the DMC plays its DIRECT DAC only (no CPU-memory sample fetch - no driver this engine serves uses one).
#pragma once

#include "akseq/chip/nes_apu.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/renderer.h"

#include <array>
#include <atomic>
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
  void setMutedTracks(std::uint64_t mask) noexcept override {
    mutedTracks_.store(mask, std::memory_order_relaxed);
  }
  void setTrackGain(int track, int gain) noexcept override {
    if (track >= 0 && track < 64) {
      trackGainOverride_[static_cast<std::size_t>(track)].store(gain, std::memory_order_relaxed);
    }
  }
  void setTrackPan(int track, int pan) noexcept override {
    if (track >= 0 && track < 64) {
      trackPanOverride_[static_cast<std::size_t>(track)].store(pan, std::memory_order_relaxed);
    }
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

  // What the plan could not carry: deterministic lines the caller prints next to the engine's own counts.
  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }

  // THE KICK'S DAC HIT WIDTH, in seconds. The measured FF3 stream is two `$4011` writes per hit - level 127 then 0 -
  // with a median gap of 1.42 ms (docs/39 §5.1; `codec::nes::kNesKickWidthMs` ships 1.5 ms). Exposed so a check can
  // measure the pulse it renders instead of trusting this constant.
  static constexpr double kKickWidthSeconds = 0.0015;

  // THE REGISTER OBSERVER: every APU write this renderer makes, in order, as (frame, address, value).
  //
  // WHY IT EXISTS. The Mesen 2 MCP fork records the HARDWARE's APU writes (start_apu_trace/dump_apu_trace), and
  // the only way to compare our renderer against that record is to log the same three fields from THIS path -
  // the shipped one, not a re-implementation of its laws in a probe. `chip::NesApu` has no read-back, so the
  // writes are observed as they are issued. Null (the default) costs one branch per write and changes nothing.
  using RegisterObserver = std::function<void(std::uint64_t frame, std::uint16_t address, std::uint8_t value)>;
  void setRegisterObserver(RegisterObserver observer) { observer_ = std::move(observer); }

 private:
  // THE NES PROGRAM CONTRACT, as the engine reads it (nes_bank.h owns the numbers; this is the engine's view of the
  // same contract, and the two are pinned together by `unit_checks`' NES renderer section).
  enum class Voice : std::uint8_t {
    Pulse12 = 0,
    Pulse25 = 1,
    Pulse50 = 2,
    Pulse75 = 3,
    Triangle = 4,
    Noise = 5,
    Kick = 6,
    NoisePeriodic = 7,
    Unknown = 0xFF,
  };
  static Voice voiceOfProgram(int program) noexcept;

  // THE ONE PLACE A REGISTER IS WRITTEN, so the observer cannot miss a path (startNote, applyVolume,
  // stopChannel, configureFromPlan, the DMC's fall back to zero).
  void writeRegister(std::uint16_t address, std::uint8_t value) noexcept;
  RegisterObserver observer_;
  enum class VoiceKind : std::uint8_t { Pulse1 = 0, Pulse2 = 1, Triangle = 2, Noise = 3, Dmc = 4 };
  struct Channel {
    VoiceKind kind = VoiceKind::Pulse1;
    std::vector<ScheduleNote> notes;
    std::size_t next = 0;
    bool active = false;
    std::int32_t endTick = 0;
    int track = -1;
    double velocity = 1.0;
    // THE TRACK'S OWN VOICE (from its first programmed note). It selects the duty for a pulse channel and the period
    // code for the noise channel when a note's own program is missing.
    Voice voice = Voice::Unknown;
    // The duty last written to this channel (0..3, -1 = none): the pulse register holds it, so a note at the same duty
    // does not rewrite the same byte.
    int duty = -1;
    // THE DRIVER'S LEVEL LANES (Volume 0xA3 / raw NES Volume, and Expression 0xA8/0xA9 with fadeTicks).
    // Both multiply (`volume * expression`), matching Player's VOLL law and the 2A03 4-bit constant-volume DAC.
    struct LevelLane {
      std::vector<hub::HubControlPoint> points;
      std::size_t next = 0;
      double current = 1.0;
      double rampStart = 1.0;
      double rampTarget = 1.0;
      std::int32_t rampStartTick = 0;
      std::int32_t rampEndTick = 0;
      bool ramping = false;
    };
    LevelLane volumeLane;
    LevelLane expressionLane;
    double noiseExpressionScale = 1.0;  // 127/64 when nesToAkao halved SPU noise expression
    int writtenVolume = -1;  // the nibble last written to this channel's register (-1 = none yet)
    int appliedGainOverride = -1;
    int appliedPanOverride = -1;

    // Pitch modulation state (`track.vibratos` & `track.slides`).
    std::vector<hub::HubVibrato> vibratos;
    std::size_t nextVibrato = 0;
    bool hasVibrato = false;
    hub::HubVibrato activeVibrato{};
    std::vector<hub::HubPitchSlide> slides;
    std::size_t nextSlide = 0;
    bool activeSlide = false;
    hub::HubPitchSlide currentSlide{};
    double slideStartPitch = 60.0;
    double noteBasePitch = 60.0;
    std::int32_t noteStartTick = 0;
    int writtenPitchLo = -1;
    int writtenPitchHi = -1;
  };

  [[nodiscard]] double exactTickAtFrame(std::uint64_t frame) const noexcept;
  [[nodiscard]] bool assign(const HubSchedule& schedule, std::string* error);
  void startNote(Channel& channel, const ScheduleNote& note) noexcept;
  void stopChannel(Channel& channel) noexcept;
  void applyVolume(Channel& channel) noexcept;
  void applyPitch(Channel& channel, double exactTick) noexcept;
  [[nodiscard]] bool needsModulationTick(const Channel& channel, std::uint64_t frameNow) const noexcept;
  void stepEventsAtCurrentFrame() noexcept;
  [[nodiscard]] std::uint64_t nextEventFrame(std::uint64_t limitFrame) const noexcept;
  void renderSegment(float* left, float* right, std::size_t frames) noexcept;

  unsigned sampleRate_ = chip::NesApu::kNativeSampleRate;
  chip::NesApu apu_;
  HubSchedule schedule_{};
  std::array<Channel, 5> channels_{};
  std::uint64_t renderedFrames_ = 0;
  std::uint64_t nextModulationFrame_ = 0;
  double dcX1_ = 0.0;
  double dcY1_ = 0.0;
  std::size_t notesStarted_ = 0;
  std::size_t notesDropped_ = 0;
  std::size_t notesEnded_ = 0;
  // Notes whose voice came from the program contract, and notes that had to fall back to plan order.
  std::size_t notesInstrumentDriven_ = 0;
  std::size_t notesPlanOrder_ = 0;
  // THE KICK'S DAC HIT: the frame the level falls on, while a hit is armed. The core owns the audio boundary (so the
  // rectangle is exact to the sample); this is only what the register trace reports.
  std::uint64_t dmcFallFrame_ = 0;
  bool dmcArmed_ = false;
  bool apuEnabled_ = true;
  std::atomic<std::uint64_t> mutedTracks_{0};
  std::array<std::atomic<int>, 64> trackGainOverride_{};
  std::array<std::atomic<int>, 64> trackPanOverride_{};
  std::uint64_t mutedTracksApplied_ = 0;
  std::vector<std::string> report_;
};

}  // namespace akseq::play
