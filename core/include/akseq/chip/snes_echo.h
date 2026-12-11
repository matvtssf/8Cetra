// Akao Sequencer — the SNES S-DSP ECHO unit: the effect the FF4/FF5/FF6 songs actually carry.
//
// WHY THIS EXISTS. The user, 2026-10-18: "We will have to start supporting SNES echo too in place of
// reverb." The PlayStation side of this project has its own effect (the SPU reverb, `spu_reverb.h`), but
// the Super Famicom's S-DSP has a different object: a delay line of EDL x 512 samples with an 8-tap FIR
// in front of it, EFB feedback into the line, EVOL output volume, and a per-voice routing mask (EON).
// A PSX reverb preset cannot represent it (docs/31 section 5: EFB and the FIR are simply lost), so the
// songs imported from those three drivers play through this unit instead. `Sequence::snesEcho` carries
// the registers; this class is their arithmetic.
//
// THE ARITHMETIC IS THE DOCUMENTED ONE, NOT AN EMULATOR PORT. Two public references agree, and both are
// credited in the About screen:
//
//   * nocash's fullsnes ("SNES APU DSP", the FIR formula) — the per-tap SAR 6, the seven-tap sum wrapped
//     to 16 bits, the last tap clamped rather than wrapped, `echo_input AND FFFEh`, and the buffer
//     address stepping 4 bytes per 32 kHz sample with a wrap of EDL*512 samples;
//   * SnesLab's "FIR Filter" page — the tap order (FIR[0] multiplies the OLDEST echo sample, FIR[7] the
//     newest), the echo buffer's 15-bit left-aligned format (`>> 1` enters the FIR ring), and 1.7 fixed
//     point coefficients (so a single 0x7F tap is unity: 127/128 of the echo-buffer value).
//
// Transcribed below in that form, in integer arithmetic, so the impulse response and the decay are the
// hardware's rather than a floating-point approximation of it. Units: every echo-buffer value is the
// S-DSP's signed 16-bit sample scale; the class converts from the normalised float the chip layer uses at
// its two edges only.
//
// THE SAMPLE RATE, AND WHY THE CONVERSION IS BAND-LIMITED IN BOTH QUALITY MODES.
//
// The S-DSP member runs at 32 kHz; this project's output runs at the host rate (44.1 or 48 kHz - the
// Preferences quality setting never changes that rate). The first version of this unit converted the two
// ways naively: the host samples that arrived between steps were BOX-AVERAGED into one 32 kHz input sample,
// and the wet return was ZERO-ORDER HELD between steps. Both alias. The box average is not a low-pass, so
// bright material above 16 kHz folded back into the echo send; the hold put an image of every tail
// component at 32000-f, and for the 10..16 kHz part of a tail that image lands inside the audible band.
// The PS1 reverb in `spu_reverb.h` had already been given a windowed-sinc reconstruction for exactly this
// reason; the user's report of 2026-10-24 ("the reverb sounds really nice ... make the SNES echo not alias
// in normal and high quality modes") is the same complaint about the S-DSP side.
//
// The conversion is therefore BAND-LIMITED IN BOTH QUALITY MODES, deliberately. This is an effect, not an
// emulation target, and the user asked for high-quality versions of what exists rather than a reproduction
// of the console's own resampling. Host samples go through a 65-tap windowed-sinc low-pass (cutoff 16 kHz,
// the S-DSP's Nyquist) and the step input is taken at the exact fractional host position, so nothing above
// 16 kHz folds into the echo; the wet return is reconstructed with a 49-tap windowed-sinc kernel at the
// exact fractional step position instead of being held, so the 32 kHz images are removed. Both kernels are
// polyphase tables built by `spu_sinc.h`'s own code (256 phases, linear interpolation between adjacent
// rows), and both are unity-DC, so the echo's level is the hardware's. `Faithful`/`High` still selects the
// VOICE interpolation and the PS1 reverb's own reconstruction; it does not make the echo alias.
//
// AT A 32 kHz HOST RATE THERE IS NOTHING TO CONVERT: the unit then runs sample-for-sample the hardware
// arithmetic in this class, which is why every sample-exact test uses `configure(..., 32000.0)` and stays
// exact. The 32 kHz S-DSP arithmetic itself is never approximated at any rate.
//
// THE LATENCY is the conversion kernels' own group delay, H_in + H_out * (hostRate / 32000) host samples:
// 65 host samples = 1.47 ms at 44.1 kHz (32 host samples for the input kernel plus 24 DSP steps for the
// output kernel), and 0 at 32 kHz. It is a fixed delay on the wet return only, below 2% of the shortest
// EDL the S-DSP offers (16 ms), and `wetDelayHostSamples()` reports it. There is no allocation in
// `process()`: the delay line, the ring histories and the kernels are all sized once by `configure()`.
//
// WHAT IT IS NOT. It is not a reimplementation of the S-DSP as a whole: the voices are rendered by the
// PlayStation-shaped engine and only the echo send is taken from the mix, exactly as the PS1 reverb path
// takes its input from the per-voice send bus. The per-voice send IS the EON bit (the Player sets
// `Voice::reverbSend` from the track's own 0xC2/0xC3, which the SNES converters emit from EON's EA/EB
// commands), so the routing is the song's own rather than one global switch.
#pragma once

#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace akseq::chip {

// One S-DSP echo step is 1/32000 s. EDL's unit is 16 ms, i.e. 512 echo-buffer samples at that rate.
inline constexpr double kSnesEchoRate = 32000.0;
inline constexpr std::size_t kSnesEchoSamplesPerEdl = 512;
inline constexpr std::size_t kSnesEchoMaxEdl = 15;
inline constexpr std::size_t kSnesEchoFirTaps = 8;

// THE HOST-RATE CONVERSION KERNELS. Both are odd-length, symmetric, Blackman-windowed sincs (the same
// kernel `spu_sinc.h` builds for the voices and the PS1 reverb), held as Q20 polyphase tables.
//
//   * input: 65 taps at the HOST rate, cut off at 16 kHz (the S-DSP's Nyquist), so the decimation to
//     32 kHz cannot fold anything above the echo unit's band. 65 taps put the stopband edge at about
//     18 kHz at 44.1 kHz; the Blackman window's sidelobe floor is about -58 dB, which is the suppression a
//     component in that stopband receives (measured on 19 kHz: 59 dB below the passband at 44.1 kHz).
//   * output: 49 taps at the 32 kHz STEP rate, the plain reconstruction kernel for a 16 kHz-band signal.
//     49 taps put its stopband edge at about 18 kHz, so every 32 kHz image of the 10..14 kHz part of a
//     tail sits on the same -58 dB floor while the audible band stays flat (measured on a 12 kHz tail's
//     20 kHz image: 57 dB below the tone at 44.1 kHz, against 4.8 dB for the old hold).
//
// Twenty-four output taps either side is the fixed reconstruction delay; thirty-two input taps either side
// is what makes the input kernel causal at a host rate. See the class comment for the resulting latency.
inline constexpr unsigned kSnesEchoSincPhases = 256;
inline constexpr std::size_t kSnesEchoInputTaps = 65;
inline constexpr std::size_t kSnesEchoInputHalf = 32;
inline constexpr std::size_t kSnesEchoOutputTaps = 49;
inline constexpr std::size_t kSnesEchoOutputHalf = 24;
static_assert(kSnesEchoInputTaps == kSnesEchoInputHalf * 2 + 1, "an odd input kernel is symmetric");
static_assert(kSnesEchoOutputTaps == kSnesEchoOutputHalf * 2 + 1, "an odd output kernel is symmetric");

// THE S-DSP ECHO UNIT. Configure it once from `Sequence::snesEcho`; call `process` once per output frame.
class SnesEcho {
 public:
  // `state.present == false` makes the unit inert and returns false; every PlayStation source leaves it
  // that way, which is what keeps the PS1 reverb path unchanged. `sampleRate` is the host rate.
  bool configure(const codec::akao::SnesEchoState& state, double sampleRate) noexcept;

  [[nodiscard]] bool present() const noexcept { return present_; }

  // THE FLG ECHO-WRITE ENABLE. `false` stops the delay line being written and the wet return being heard,
  // but the FIR ring still advances, so switching it back on does not start from a stale step.
  void setEnabled(bool on) noexcept { enabled_ = on; }
  [[nodiscard]] bool enabled() const noexcept { return present_ && enabled_; }

  // The user's wet-level preference (Preferences -> "Echo wet level"), a percentage of the song's own
  // EVOL. 100 is the shipped behaviour and 0 silences the effect, which is also how a listener confirms
  // what they are hearing really is the echo.
  void setWetPercent(int percent) noexcept;

  // The song's own echo volume, as the FF7-shaped model carries it: `0xEA ReverbDepth` is EVOL rescaled
  // full-scale-to-full-scale by the SNES converters (EVOL * 10240 / 127), and this inverts that rescale so
  // an in-song `$D4`/`$F5`/`$F2 EchoVolume` still moves the S-DSP EVOL it stands for.
  void setVolumeFromDepth(std::uint16_t depth) noexcept;

  // One stereo output frame. Writes the WET echo to be ADDED to the dry signal (the Player's
  // integration is the same shape as `SpuReverb::process`).
  void process(float inLeft, float inRight, float* outLeft, float* outRight) noexcept;

  // Back to the start of the song: the delay line and the FIR ring empty, the volume back to the value
  // `configure` captured. The registers themselves stay.
  void reset() noexcept;

  // TAKE OVER ANOTHER UNIT'S TAIL, KEEPING THIS ONE'S REGISTERS. The S-DSP echo's counterpart to
  // `SpuReverb::adoptTailFrom`: the delay line and the fractional step/FIR state move, while EDL, EFB, EVOL, the
  // FIR taps, the enable flag and the host-rate kernels stay THIS unit's. Same reason: a rebuilt Player's echo
  // starts empty, and an empty echo at a handover is an audible step in the wet part of the mix. The delay
  // buffers are swapped, so this is allocation-free and callable from the device thread.
  void adoptTailFrom(SnesEcho& donor) noexcept {
    if (!present_ || !donor.present_) return;
    if (delaySamples_ != donor.delaySamples_) return;  // a different EDL is a different echo, not a tail
    std::swap(delayLeft_, donor.delayLeft_);
    std::swap(delayRight_, donor.delayRight_);
    writeIndex_ = donor.writeIndex_;
    historyLeft_ = donor.historyLeft_;
    historyRight_ = donor.historyRight_;
    historyIndex_ = donor.historyIndex_;
    hostFrames_ = donor.hostFrames_;
    nextStep_ = donor.nextStep_;
    nextStepTime_ = donor.nextStepTime_;
    inputHistoryLeft_ = donor.inputHistoryLeft_;
    inputHistoryRight_ = donor.inputHistoryRight_;
    inputWrite_ = donor.inputWrite_;
    wetHistoryLeft_ = donor.wetHistoryLeft_;
    wetHistoryRight_ = donor.wetHistoryRight_;
    wetWrite_ = donor.wetWrite_;
    wetLeft_ = donor.wetLeft_;
    wetRight_ = donor.wetRight_;
  }

  // --- readings for a check, not for the audio path -------------------------------------------------
  [[nodiscard]] std::size_t delaySamples() const noexcept { return delaySamples_; }
  [[nodiscard]] std::array<std::int8_t, kSnesEchoFirTaps> fir() const noexcept { return fir_; }
  [[nodiscard]] int feedback() const noexcept { return feedback_; }
  [[nodiscard]] int volume() const noexcept { return volume_; }
  // THE S-DSP MAIN VOLUME this state was configured with (MVOL, 0..127). The unit itself does NOT apply it:
  // on the hardware MVOL scales the DRY voice mix only, and this unit is the wet return. The Player reads it
  // to apply the main-volume law to the dry path, which is what makes the wet/dry BALANCE the hardware's
  // (docs/175 WP-G: FF6 316 The Prelude runs MVOL 63, so the dry is -6.16 dB and the echo is heard at that
  // much more prominence; a model applying no MVOL renders the echo 6.16 dB quiet against the dry).
  [[nodiscard]] int mainVolume() const noexcept { return mainVolume_; }
  // DID THE EFFECT EVER LEAVE SILENCE? `enabled()` says the delay line is written and the wet return is
  // mixed; these counters say whether a non-zero wet sample was ever produced. The difference matters to a
  // check: `present` + `enabled` can both be true while the routing mask feeds nothing or the output volume
  // is 0, which is a wired-but-inaudible echo. The Song List preview check reads these (the user's
  // "preview sandbox ... is not playing the echo" report); nothing in the render path branches on them.
  [[nodiscard]] std::uint64_t processedSteps() const noexcept { return processedSteps_; }
  [[nodiscard]] std::uint64_t audibleSteps() const noexcept { return audibleSteps_; }

  // THE HOST-RATE CONVERSION, and its latency in host samples. `hostRateConverted()` is false when the
  // host rate IS 32 kHz (or when the unit is absent), i.e. when the class is running the hardware path
  // sample for sample. `wetDelayHostSamples()` is the fixed delay the two conversion kernels put on the
  // wet return, on top of EDL's own delay; a check uses it to locate the delayed copy without hard-coding
  // the kernel lengths. Both are diagnostic readings, not audio-path branches.
  [[nodiscard]] bool hostRateConverted() const noexcept { return hostRateConverted_; }
  [[nodiscard]] std::size_t wetDelayHostSamples() const noexcept;

 private:
  // One 32 kHz step: FIR over the last eight echo-buffer reads, wet output, feedback write.
  void step(std::int32_t voiceLeft, std::int32_t voiceRight) noexcept;
  [[nodiscard]] std::int32_t firSum(const std::array<std::int16_t, kSnesEchoFirTaps>& history) const noexcept;

  // HOST-RATE CONVERSION (used only when `hostRateConverted_`). The two helpers are the only float math
  // in the unit: `resampledInput` is one band-limited input value at a fractional host position, and
  // `reconstructedWet` is the wet return at a fractional step position. Both read the polyphase kernels
  // built by `configure`; neither allocates.
  [[nodiscard]] double resampledInput(const std::array<double, kSnesEchoInputTaps>& history,
                                      std::uint64_t newestHostIndex, double stepTime) const noexcept;
  [[nodiscard]] std::int32_t reconstructedWet(
      const std::array<std::int16_t, kSnesEchoOutputTaps>& history, double phase) const noexcept;

  // The echo RAM delay line, one value per 32 kHz sample and per side, sized to EDL*512 by `configure`
  // (minimum one sample: EDL=0 is the hardware's documented errata case, not a division by zero).
  std::vector<std::int16_t> delayLeft_;
  std::vector<std::int16_t> delayRight_;
  std::size_t delaySamples_ = 1;
  std::size_t writeIndex_ = 0;

  // The FIR ring: the last eight echo-RAM values, already shifted right by one (the buffer's 15-bit
  // left-aligned format). `historyIndex_` is the slot the CURRENT step wrote (the newest sample); the
  // slot after it holds the oldest, so the next step overwrites that one.
  std::array<std::int16_t, kSnesEchoFirTaps> historyLeft_{};
  std::array<std::int16_t, kSnesEchoFirTaps> historyRight_{};
  std::size_t historyIndex_ = 0;

  // The registers, in the hardware's signed readings (an FF4/FF5/FF6 song writes 0..127; a negative value
  // in a hand-made state keeps the hardware's meaning rather than being clamped away).
  std::array<std::int8_t, kSnesEchoFirTaps> fir_{};
  std::int32_t feedback_ = 0;  // EFB, signed 8-bit
  std::int32_t volume_ = 0;    // EVOL magnitude, signed 8-bit
  std::int32_t volumeLeft_ = 0;
  std::int32_t volumeRight_ = 0;
  std::int32_t initialVolume_ = 0;
  std::int32_t initialVolumeLeft_ = 0;
  std::int32_t initialVolumeRight_ = 0;
  // MVOL, 0..127: captured by `configure` and read by the Player to scale the dry path (never applied by
  // this unit - see `mainVolume()`). Kept out of `reset()`: the main volume belongs to the song, not to
  // the position in it.
  std::int32_t mainVolume_ = 127;

  // The model's FLG bit 5 (echo writes enabled), captured by `configure`.
  bool present_ = false;
  bool enabled_ = false;

  // Telemetry for the check seam above (not read by the render path).
  std::uint64_t processedSteps_ = 0;
  std::uint64_t audibleSteps_ = 0;

  // Host rate -> 32 kHz. `stepIncrement_` is host samples per DSP step, `nextStepTime_` the time (in host
  // samples from the first frame) of the next step to run. When `hostRateConverted_` is true the polyphase
  // kernels and ring histories below are populated; when it is false the unit steps once per frame with
  // the current host sample, exactly as the hardware does at 32 kHz.
  double stepIncrement_ = 1.0;
  double inverseIncrement_ = 1.0;
  double nextStepTime_ = 0.0;
  std::uint64_t hostFrames_ = 0;  // host frames pushed; the current frame's index is this - 1
  std::uint64_t nextStep_ = 0;    // 32 kHz steps run so far, i.e. the index of the next one
  bool hostRateConverted_ = false;

  // THE TWO Q20 POLYPHASE KERNELS, row-major (phase x tap). Empty when the unit is absent or the host rate
  // is exactly 32 kHz, so a PlayStation song and a sample-exact test pay nothing for them.
  std::vector<std::int32_t> inputKernel_;
  std::vector<std::int32_t> outputKernel_;

  // The host-input history (counts) and the wet history, both circular. `inputWrite_`/`wetWrite_` are the
  // next slots to write, so the oldest retained value of either ring is at its write slot.
  std::array<double, kSnesEchoInputTaps> inputHistoryLeft_{};
  std::array<double, kSnesEchoInputTaps> inputHistoryRight_{};
  std::size_t inputWrite_ = 0;
  std::array<std::int16_t, kSnesEchoOutputTaps> wetHistoryLeft_{};
  std::array<std::int16_t, kSnesEchoOutputTaps> wetHistoryRight_{};
  std::size_t wetWrite_ = 0;

  std::int16_t wetLeft_ = 0;
  std::int16_t wetRight_ = 0;
  double wetPercent_ = 1.0;
};

// FILL A `SnesEchoState` FROM A SNAPSHOT'S S-DSP REGISTER BLOCK. A `.spc` is header, ARAM, then the 128
// S-DSP registers at file offset 0x10100 (`kSpcDspOffset` in `akao_snes_v1.h`), and the FF4/FF5 importers
// already read EDL from it; this is the one place that reads ALL of the echo's registers, so the two
// importers cannot disagree about a register address:
//
//   EON $4D -> routingMask, EDL $7D (low nibble) -> delay, EFB $0D -> feedback, EVOL $2C/$3C -> volume,
//   FIR $0F,$1F..$7F -> fir[], FLG $6C bit 5 (echo write DISABLE) -> enabled.
//
// `source` is stored on the state as the untranslated diagnostic string. A span too short to hold the
// register block returns an ABSENT state rather than a made-up one.
[[nodiscard]] codec::akao::SnesEchoState snesEchoStateFromDsp(std::span<const std::uint8_t> dsp,
                                                              std::string_view source);

}  // namespace akseq::chip
