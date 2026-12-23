// Akao Sequencer — a cleanroom simulation of the Nintendo 64 music engines' reverb.
//
// WHAT THIS IS. The two N64 EAD music engines this project imports do not feed a general-purpose effect
// unit: they run a small, fixed reverb bus on the CPU/RSP pair, fed by per-channel wet sends, and its whole
// character is a short stereo feedback delay with an optional feedback low-pass and cross-channel leak.
// This module re-implements that bus in software so an N64 import can carry the *source's* reverb instead of
// a chosen PSX preset. It is a simulation of the two engines' own units, not a generic reverb.
//
// WHERE THE MODEL COMES FROM (behaviour references; no source was copied — the arithmetic below was
// re-derived from the reference implementations' observable behaviour and printed parameters):
//   * Zelda64 (OoT/MM), CPU driver + RSP commands:
//     `oot/src/audio/internal/synthesis.c` — `AudioSynth_DoOneAudioUpdate` (per-update reverb pass),
//     `AudioSynth_LoadReverbSamples`/`AudioSynth_SaveReverbSamples` (ring read/write),
//     `AudioSynth_LeakReverb` (cross-feed), `AudioSynth_FilterReverb` (8-tap filter in the feedback path);
//     `synthesis.c` `AudioSynth_ProcessEnvelope` (the wet send is mixed by the envelope mixer from the
//     channel's reverb amount); `heap.c` (reverb construction from `ReverbSettings`); `data.c`
//     `gLowPassFilterData` (16 × 8 Q15 low-pass rows); `session_config.c` `sReverbSettings`/`gAudioSpecs`
//     (the preset rows and the audio-spec → preset mapping).
//   * SM64, CPU driver + standard 0x10-command RSP audio program:
//     `sm64/src/audio/synthesis.c` `prepare_reverb_ring_buffer`, `synthesis_do_one_audio_update` and the
//     ring read/decay/save sequence (US layout at `synthesis.c:505-577`); `heap.c` reverb construction and
//     `data.c` `gAudioSessionPresets` (the 17 session presets' reverb window/gain); `synthesis.h`
//     `struct SynthesisReverb`.
//   * The mixer primitive every gain below is expressed in: the RSP `A_MIXER` command's
//     `dst += (src * gain) >> 15` with a signed Q15 gain (cross-checked against the HLE in
//     `scratch/n64/oracle/src/candidates/in_usf2/lazyusf2/rsp_hle/alist.c`, `sample_mix`), which is why
//     `0x8000 + x` in the references means "multiply by x/32768": (-32768 + x)/32768 = x/32768 - 1.
//     `A_RESAMPLE` is a 4-tap interpolating resampler; the simulation instead runs the whole delay network
//     at the player's rate with a time-scaled delay (see "APPROXIMATIONS" below).
//
// THE MODEL (same shape for both systems; they differ only in parameters and the Zelda64 extras):
//
//     tapL, tapR            = ring[writePos]                       // the delayed wet signal
//     outL, outR            += tapL, tapR * outputGain             // wet into the dry bus
//     fbL, fbR              = tapL, tapR * feedbackGain            // per-pass tail gain
//     (Zelda64, if leak)     fbL += fbR * leakLtr ; fbR += fbL' * leakRtl   (signed Q15 cross-feed)
//     fbL, fbR              += wetSendL, wetSendR                  // this update's channel sends
//     (Zelda64, if cutoff)   fbL, fbR = fir8(fbL), fir8(fbR)        // 8-tap Q15 low-pass, feedback only
//     ring[writePos]        = fbL, fbR
//     writePos              = (writePos + 1) mod delaySamples
//
//   This is exactly the reference order: the tap is read before it is overwritten, the wet is added to
//   the output at unity (the Zelda64 preset's `volume`, 0x7FFF ≈ 1), the *decayed* tail plus this update's
//   sends are what is stored, and the Zelda64 filter is applied after the sends (i.e. it colours the tail,
//   not the first echo). `delaySamples` is the engine's ring length, converted to the player's output rate.
//
// PARAMETERS — EXACT, from the decompiled data:
//   * SM64: 17 session presets from `gAudioSessionPresets` (US layout), each with a native output rate
//     (32000/27000), `reverbWindowSize` (ring length in samples) and `reverbGain` (Q15 per-pass tail
//     gain). The engine uses one stereo reverb unit; there is no leak or filter.
//   * Zelda64: `sReverbSettings` has 13 rows, each with a default first unit (`windowSize` 0x30*64 = 3072,
//     `decayRatio` 0x3000 = 3/8 per pass, volume 0x7FFF) and a scene-specific second unit (window, decay,
//     leak, low-pass cutoff); `gAudioSpecs[18]` selects 1–2 units for a scene. The module exposes the
//     default preset, the 12 distinct second-unit presets, and the audio-spec → preset mapping. The units
//     are independent: run one N64Reverb per active unit and feed each the sends of the channels whose
//     `reverbidx` selects it.
//
// APPROXIMATIONS [?] (named so an import report can say what the character rests on):
//   1. The RSP works in saturating 16-bit integers; this simulation keeps float state and clamps the ring
//      write to ±1 and the output to a wide bound, which preserves the audible envelope but not the exact
//      LSB rounding/clipping pattern of `A_MIXER`/`A_FILTER`.
//   2. The RSP resamples the reverb ring (4-tap `A_RESAMPLE`) when the player rate differs from the engine
//      rate and when Zelda64's `downsampleRate` is 2. This module instead keeps a ring of
//      `round(windowSamples * outputRate / nativeRate)` samples at the player rate: the delay time,
//      feedback-per-pass and tail length are preserved exactly; only the resampler's interpolation
//      filtering is not reproduced, and the `downsampleRate = 2` decimation (one preset row) is folded
//      into the ring length (its aliasing is not reproduced).
//   3. The wet send is a parameter, not a note synthesis model: the engine builds it in its envelope mixer
//      from the channel's reverb amount (`reverbVol` 0..127) times the channel envelope/volume. Callers
//      that render per-channel audio should build the send bus themselves and use the explicit-send
//      `process`; `setChannelSend` exists so the Player can record the engine's per-channel amounts, and
//      `processInPlace` is a convenience for already-mixed audio that applies their mean as a single send.
//   4. Zelda64's `unk_6`/`unk_8` second-ring and `unk_05` cross-reverb mix branches are not modelled; every
//      retail preset row has those fields zero/disabled (`sReverbSettings`), so the retail presets are
//      exact in this respect. SM64's runtime `decrease_reverb_gain` fade during heap resets is not
//      modelled; `setFeedbackGain` exposes the same knob.
//   5. The Zelda64 8-tap filter applies the engine's Q15 coefficient row as one 8-tap FIR (group delay 3
//      samples). The microcode's `A_FILTER` command can combine two coefficient halves; the game loads one
//      8-entry row (`gLowPassFilterData`), so this is the documented reading, not a measured LSB replica.
//
// The Player path to wire this to: create the reverb with `configure(system, preset, playerRate)`, feed it
// the same wet-send bus the Player already accumulates for the PSX reverb (or the engine amounts via
// `setChannelSend` + `processInPlace`), and add the process output to the dry mix. `tailSeconds()` lets a
// silent-render extension ask for the source's natural tail instead of the target preset's.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace akseq::codec::n64 {
struct ConkerFxParameters;
}

namespace akseq::play {

// THE N64 REVERB TEMPLATES. SM64 and Zelda64 (OoT/MM) use the EAD session-preset ring-buffer unit this
// module models. Conker/GoldenEye/Banjo-Kazooie/DK64/Banjo-Tooie use the game's own AL aux-bus
// (`ConkerFxParameters`, modelled by ConkerAuxBus); naming them here lets the Reverb tab offer a template
// for every supported N64 game that has reverb, while the renderer still uses the right engine for each.
enum class N64ReverbSystem : std::uint8_t {
  Sm64 = 0,
  Zelda64 = 1,
  Conker = 2,
  GoldenEye = 3,
  BanjoKazooie = 4,
  Dk64 = 5,
  BanjoTooie = 6,
  MusyX = 7,
};

[[nodiscard]] const char* n64ReverbSystemName(N64ReverbSystem system) noexcept;
// True for the AL-aux-bus games (Conker/GoldenEye/Banjo-Kazooie/DK64/Banjo-Tooie); false for the EAD
// session-preset games (SM64/Zelda64).
[[nodiscard]] bool n64ReverbSystemUsesAuxBus(N64ReverbSystem system) noexcept;
// The catalogue label the Reverb tab shows for each template family.
[[nodiscard]] const char* n64ReverbSystemDisplayName(N64ReverbSystem system) noexcept;

// The engine's parameters, in the engine's native units where possible. `windowSamples` is the ring length
// at `nativeSampleRate`; `feedbackGain` is the per-pass tail gain as a fraction (the reference Q15 value
// divided by 32768); `outputGain` is the wet level into the dry mix; `leakLeftToRight`/`leakRightToLeft`
// are signed Q15 fractions (Zelda64 only); `lowpassCutoff` selects an `gLowPassFilterData` row (1..15,
// 0 = none; Zelda64 only); `downsampleRate` is metadata for Zelda64's decimating presets (folded into the
// ring length by this simulation, see approximation 2).
struct N64ReverbParameters {
  N64ReverbSystem system = N64ReverbSystem::Sm64;
  int nativeSampleRate = 32000;
  int windowSamples = 0;
  int downsampleRate = 1;
  float feedbackGain = 0.0f;
  float outputGain = 1.0f;
  float leakLeftToRight = 0.0f;
  float leakRightToLeft = 0.0f;
  int lowpassCutoff = 0;
  // FACTOR 5 MUSYX REE (manual Appendix 5; measured by RogueSquadron64Recomp): one or more integer-ms
  // delay-buffer taps, a 4-point FIR feedback path scaled by its own Q15 gain, and the delayed tap mixed
  // to both output channels. These fields are read only when system == MusyX.
  int musyxLengthMs = 0;
  int musyxDelayMs = 0;
  int musyxTapGainQ15 = 0;
  int musyxFirGainQ15 = 0;
  std::array<int, 4> musyxFir{};
};

struct N64ReverbPreset {
  N64ReverbSystem system = N64ReverbSystem::Sm64;
  std::string name;      // stable catalogue label, e.g. "SM64 session preset 0"
  std::string citation;  // the decompiled data table/section the numbers come from
  N64ReverbParameters parameters;
};

// Preset catalogues. `n64ReverbPreset` returns nullptr for an out-of-range index. SM64: 17 usable session
// presets (the zero sentinel row is not offered). Zelda64: index 0 is the shared default unit, indices
// 1..12 are the distinct scene-specific second units of `sReverbSettings` (row 11 has no second unit; row
// 3/12 are engine data no `gAudioSpecs` entry selects — kept for completeness). The default for a system
// is preset 0.
[[nodiscard]] int n64ReverbPresetCount(N64ReverbSystem system) noexcept;
[[nodiscard]] const N64ReverbPreset* n64ReverbPreset(N64ReverbSystem system, int index) noexcept;
[[nodiscard]] int n64ReverbDefaultPresetIndex(N64ReverbSystem system) noexcept;

// THE AUX-BUS GAME TEMPLATES: fill `out` with the game's measured AL_FX_CUSTOM block (GoldenEye/Banjo-
// Kazooie/DK64/Banjo-Tooie from the documented constants, Conker from the measured retail template). False
// for the EAD systems and for an unknown enum value.
[[nodiscard]] bool n64AuxBusParametersForSystem(N64ReverbSystem system,
                                                akseq::codec::n64::ConkerFxParameters* out);

// The Zelda64 scene selection: `gAudioSpecs[18]` names 1–2 preset units and the engine's native rate.
struct N64ReverbZeldaSpec {
  int nativeSampleRate = 0;
  int numReverbs = 0;
  int firstPreset = -1;   // always the shared default unit in retail data
  int secondPreset = -1;  // the scene-specific unit, -1 when `numReverbs == 1`
};

[[nodiscard]] int n64ReverbZeldaSpecCount() noexcept;  // 18
[[nodiscard]] N64ReverbZeldaSpec n64ReverbZeldaSpec(int specIndex) noexcept;

// One engine reverb unit. Pure DSP: no file/UI/Player dependency; process() is allocation-free after
// configure(). Thread-compatible in the sense that a single instance is not internally locked (the
// Player's audio thread owns its instance).
class N64Reverb {
 public:
  static constexpr int kMaxChannels = 16;
  static constexpr int kFilterTaps = 8;

  N64Reverb() = default;

  // Select a preset and the player's output rate. Returns false when the system/index/rate is invalid.
  [[nodiscard]] bool configure(N64ReverbSystem system, int presetIndex, int outputSampleRate);
  // Use explicit parameters (the same validation applies). Useful for unit tests and for a future
  // "source reverb type" that the importer names rather than a whole preset index.
  [[nodiscard]] bool configure(const N64ReverbParameters& parameters, int outputSampleRate);

  void reset() noexcept;
  [[nodiscard]] bool configured() const noexcept { return configured_; }
  [[nodiscard]] const N64ReverbParameters& parameters() const noexcept { return parameters_; }
  [[nodiscard]] int nativeSampleRate() const noexcept { return parameters_.nativeSampleRate; }
  [[nodiscard]] int outputSampleRate() const noexcept { return outputSampleRate_; }
  [[nodiscard]] int delaySamples() const noexcept { return delaySamples_; }
  // Rough time for the tail to fall 60 dB (seconds; 0 when the unit has no tail). Render extensions can
  // use it to ask for the source's natural decay.
  [[nodiscard]] float tailSeconds() const noexcept;

  // Per-channel send amounts as the engine sees them: `reverbVol / 127` (0..1). Recording them here lets
  // the convenience paths build a send bus from already-mixed audio; an explicit send bus overrides it.
  void setChannelSend(int channel, float send) noexcept;
  [[nodiscard]] float channelSend(int channel) const noexcept;
  [[nodiscard]] float meanChannelSend() const noexcept;
  void setMasterSendGain(float gain) noexcept;
  [[nodiscard]] float masterSendGain() const noexcept { return masterSendGain_; }
  // Runtime tail-gain change (SM64's `decrease_reverb_gain` fades, or an OoT preset tweak). Clamped to
  // [0, 1]; callers that want the preset value again should reconfigure or pass it back explicitly.
  void setFeedbackGain(float gain) noexcept;
  [[nodiscard]] float feedbackGain() const noexcept { return feedbackGain_; }

  // THE FAITHFUL PATH. `sendInterleaved` is the engine's wet bus (2 floats per frame), `stereo` is the dry
  // mix (2 floats per frame); the reverb's wet output is *added* to `stereo` in place. `sendInterleaved` is
  // scaled by the master send gain; per-channel amounts are not applied (the caller already mixed them).
  void process(const float* sendInterleaved, float* stereo, std::size_t frames) noexcept;

  // CONVENIENCE PATH for already-mixed audio: derives a send bus from `stereo` using
  // `meanChannelSend() * masterSendGain`, then runs the faithful path. Documents the approximation: a
  // single send for all channels, not per-channel sends.
  void processInPlace(float* stereo, std::size_t frames) noexcept;
  // The same convenience path for the Player's native 16-bit stereo output. Output is clamped to s16.
  void processInPlace(std::int16_t* stereo, std::size_t frames) noexcept;

 private:
  // One engine update step: the delayed tap, the wet-to-dry mix, the decayed/leaked/sent tail, the optional
  // 8-tap filter and the ring write. Called by every process() path.
  void processSample(float wetL, float wetR, float dryL, float dryR, float& outL, float& outR) noexcept;
  [[nodiscard]] float filterSample(float* history, float input) const noexcept;
  [[nodiscard]] bool configureValidated(int outputSampleRate);

  N64ReverbParameters parameters_{};
  int outputSampleRate_ = 0;
  int delaySamples_ = 0;
  std::vector<float> ringLeft_;
  std::vector<float> ringRight_;
  std::size_t writePos_ = 0;
  std::array<float, kFilterTaps> filterHistoryLeft_{};
  std::array<float, kFilterTaps> filterHistoryRight_{};
  std::array<float, kMaxChannels> channelSends_{};
  std::array<bool, kMaxChannels> channelSendSet_{};
  int channelSendCount_ = 0;
  float masterSendGain_ = 1.0f;
  float feedbackGain_ = 0.0f;
  bool filterEnabled_ = false;
  bool configured_ = false;
};

// THE FACTOR 5 MUSYX REVERB EFFECTS ENGINE (REE), for Rogue Squadron. The delay buffer is written with
// the voice aux send plus the scaled 4-point FIR of the delayed tap; the delayed tap is then added to
// both stereo channels. `process` shapes the already summed R channel in place (the N64 renderer's
// stereo interleave), exactly as `n64Reverb` does for EAD. Distances are in ms at the output rate.
class MusyXReverb {
 public:
  [[nodiscard]] bool configure(const N64ReverbParameters& parameters, int outputSampleRate);
  void reset() noexcept;
  [[nodiscard]] bool configured() const noexcept { return configured_; }
  void process(const float* auxInterleaved, float* stereoInterleaved, std::size_t frames) noexcept;
  [[nodiscard]] const N64ReverbParameters& parameters() const noexcept { return parameters_; }

 private:
  N64ReverbParameters parameters_{};
  int outputSampleRate_ = 0;
  int delaySamples_ = 0;
  std::vector<float> ring_;
  std::size_t writePos_ = 0;
  std::array<float, 4> history_{};
  std::array<double, 4> fir_{};
  double tapGain_ = 0.0;
  bool configured_ = false;
};

}  // namespace akseq::play
