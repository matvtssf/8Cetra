// Akao Sequencer — the GAMECUBE DSP ENGINE (docs/189 P5, docs/194/195).
//
// THE USER, 2026-11-14: "if the gamecube output driver does not exist, create it." This is that engine's
// renderer. It sounds a `play::HubSchedule` through the shared scheduler/envelope/mixer code with the GameCube's
// own material: the source's GC ADPCM4 frames decoded once (no PSX ADPCM bake, no resampling to 44.1 kHz for the
// SPU), the hub's instrument regions selecting samples by the plan's own ids, and explicit sample ids so the
// shared engine does not have to believe the GC ids are "psx:smp:N" ordinals.
//
// HONEST LIMITS, each in the report rather than faked: the JAS envelope is carried as the hub's seconds-based
// ADSR lane (fitted from the bank's volume oscillator; a bank that states none gets the documented default); the
// corpus's non-volume oscillators are 6 Pitch records in TP (full-scale attack/sustain, a release contour below it)
// with no Pan/FX record, and they are carried and named rather than sounded because the Pitch level's unit is not
// measured (docs/194 §194.7); the AX AUX reverb is a CLEAN-ROOM stand-in room (the game's AXFX parameters are not
// in the archive; the AX bus layering is read from the mh3-wii native-audio documentation as behaviour only,
// docs/194 §194.13), the voice count (64) is the classic AX software model, not a measured hardware number
// (docs/195 §10), and the VU strip still publishes eight slots until the meters widen.
//
// The renderer interface is the one every engine uses (docs/189 P1), so Playback does not grow a second audio
// path for it: it is installed in the same native-engine slot as the S-DSP/N64/SPU2 renderers.

#ifndef AKSEQ_PLAY_GC_ENGINE_H
#define AKSEQ_PLAY_GC_ENGINE_H

#include "akseq/play/renderer.h"
#include "akseq/play/gc_material.h"
#include "akseq/play/sdsp_engine.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace akseq::play {

struct GcDspEngineConfig {
  unsigned sampleRate = 48000;
  // THE SOFTWARE POOL, not a measured hardware count (docs/195 §10 keeps the AX number unmeasured). Sized from the
  // corpus: kakariko peaks at 118, Zora at **258** (its ADSR lanes release over 1.2-1.8 s and its tracks are dense,
  // measured 2026-11-14); 64 stole 55 voices in kakariko and 128 stole 130 in Zora, cutting sounding notes ("starts
  // ok then gets corrupted halfway"). 320 is the measured peak plus headroom. A 64-voice model with graceful
  // stealing can come back when the AX priority law is measured.
  int maxVoices = 320;
  std::shared_ptr<const GcNativeMaterial> material;
  // THE AX AUX BUS (docs/194 §194.13, 2026-11-14). AX mixes a dry voice sum and an AUX bus whose effect the game
  // supplies at runtime; this engine renders a CLEAN-ROOM room on that bus. `auxReverb` off keeps the previous
  // dry renderer (the A/B and the tests' silent-tail check use it). `auxSend` is the stand-in send level for a
  // source that states none (kakariko and the Wii Shop documents state no reverb-send events), and is NAMED as a
  // stand-in in the engine report, never presented as the game's own value.
  bool auxReverb = true;
  double auxSend = 1.0;
  // WHEN THE USER EXPLICITLY PICKS room/delay for a song whose source states NO send (the Wii Shop carries
  // none anywhere in the archive): the clean-room stand-in send applied to voices with a zero source send.
  // 0 keeps an un-chosen song dry (Mega Man 9).
  double auxStandInSend = 0.0;
  // THE OUTPUT HEADROOM (2026-11-15): the GC mix can exceed full scale now that every voice sounds, while the
  // game's AI output peaks well below 1.0. This is the master gain applied to the voice sum (the shared engine's
  // MVOL stand-in); gc_render exposes it as --master for calibration against an in-game capture.
  // CALIBRATED 0.18 from the house capture: at 0.5 indoor's loud section clipped at peak 1.000; at 0.18 it peaks
  // 0.44 with RMS/crest matching the cue (loud window -27.2 dB RMS / 20.1 dB crest vs the game's -26.7 / 17.7),
  // and dense kakariko peaks 0.307. The game's AI output is similarly quiet (cue peak 0.357).
  double masterVolume = 0.18;
  // THE ROOM'S OWN PARAMETERS, exposed so a measurement can fit them to a reference recording instead of editing
  // constants (docs/194 §194.13). The defaults are the first clean-room stand-in; a fitted set stays a clean-room
  // approximation of the effect AX would run, not the game's runtime preset.
  double auxRoomPreDelayMs = 20.0;
  double auxRoomFeedback = 0.90;
  double auxRoomDamping = 0.25;
  double auxRoomWetGain = 0.30;  // the clean-room room's return; 0.70 was far too wet on Wii music (2026-11-16)
  // THE AUX EFFECT'S CHARACTER. The source states the SEND AMOUNT (register 2) but not the effect: the game picks
  // delay or reverb at runtime. The user's ear ("shop04 ... in the game it sounds like a delay honestly") is the
  // best evidence available, so the default stand-in is a two-tap DELAY; the room remains selectable.
  enum class AuxEffect : std::uint8_t { Delay = 0, Room = 1 };
  AuxEffect auxEffect = AuxEffect::Delay;
  std::string targetDriver;
};

class GcAuxRoom;

class GcDspRenderer final : public Renderer {
 public:
  explicit GcDspRenderer(const GcDspEngineConfig& config);
  // OUT OF LINE: the AUX room is forward-declared here and complete only in the implementation, so the
  // unique_ptr's deleter is instantiated there (a header-inline destructor would need the full type).
  ~GcDspRenderer() override;

  bool configureFromPlan(const HubSchedule& schedule, std::string* error) override;
  void reset() noexcept override;
  void releaseAll() noexcept override;
  void setMutedTracks(std::uint64_t mask) noexcept override { engine_.setMutedTracks(mask); }
  void setTrackGain(int track, int gain) noexcept override { engine_.setTrackGain(track, gain); }
  void setTrackPan(int track, int pan) noexcept override { engine_.setTrackPan(track, pan); }
  // THE TRANSPORT'S REVERB BYPASS/SOLO on the AUX bus (the Player's law; see Renderer's comment).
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

  [[nodiscard]] std::size_t nativeSamples() const noexcept;
  // The pool size this renderer was configured with (the UI summary prints it instead of a hard-coded 64).
  [[nodiscard]] std::size_t voiceCapacity() const noexcept override;
  [[nodiscard]] std::size_t plannedNotes() const noexcept;
  [[nodiscard]] std::size_t plannedNotesWithSample() const noexcept;
  [[nodiscard]] const std::vector<std::string>& report() const noexcept { return report_; }

 private:
  GcDspEngineConfig config_{};
  SdspEngine engine_{};
  std::atomic<bool> reverbBypassed_{false};
  std::atomic<bool> reverbSoloed_{false};
  std::vector<std::string> report_;
  // THE AUX BUS (docs/194 §194.13): the engine taps every voice BEFORE the main volume, the room runs on that
  // send, and the return is added to the dry output at the main-volume gain. The buffers are members so a steady
  // state block size never allocates in render().
  std::unique_ptr<GcAuxRoom> auxRoom_;
  std::vector<float> sendLeft_;
  std::vector<float> sendRight_;
  std::vector<float> wetLeft_;
  std::vector<float> wetRight_;
};

}  // namespace akseq::play

#endif  // AKSEQ_PLAY_GC_ENGINE_H
