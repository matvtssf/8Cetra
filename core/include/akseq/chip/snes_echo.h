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
// THE SAMPLE RATE. The S-DSP's echo runs at 32 kHz, while this project renders at the host rate (44.1 or
// 48 kHz). Like `spu_reverb.h` the unit therefore keeps a FRACTIONAL STEP ACCUMULATOR: host samples are
// box-averaged into one 32 kHz input sample and one DSP step runs per accumulated step, and the wet return
// is a zero-order hold between steps (which is what the hardware does with its 32 kHz output too). There
// is no allocation in `process()`: the delay line is sized once by `configure()`.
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
#include <vector>

namespace akseq::chip {

// One S-DSP echo step is 1/32000 s. EDL's unit is 16 ms, i.e. 512 echo-buffer samples at that rate.
inline constexpr double kSnesEchoRate = 32000.0;
inline constexpr std::size_t kSnesEchoSamplesPerEdl = 512;
inline constexpr std::size_t kSnesEchoMaxEdl = 15;
inline constexpr std::size_t kSnesEchoFirTaps = 8;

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

  // --- readings for a check, not for the audio path -------------------------------------------------
  [[nodiscard]] std::size_t delaySamples() const noexcept { return delaySamples_; }
  [[nodiscard]] std::array<std::int8_t, kSnesEchoFirTaps> fir() const noexcept { return fir_; }
  [[nodiscard]] int feedback() const noexcept { return feedback_; }
  [[nodiscard]] int volume() const noexcept { return volume_; }
  // DID THE EFFECT EVER LEAVE SILENCE? `enabled()` says the delay line is written and the wet return is
  // mixed; these counters say whether a non-zero wet sample was ever produced. The difference matters to a
  // check: `present` + `enabled` can both be true while the routing mask feeds nothing or the output volume
  // is 0, which is a wired-but-inaudible echo. The Song List preview check reads these (the user's
  // "preview sandbox ... is not playing the echo" report); nothing in the render path branches on them.
  [[nodiscard]] std::uint64_t processedSteps() const noexcept { return processedSteps_; }
  [[nodiscard]] std::uint64_t audibleSteps() const noexcept { return audibleSteps_; }

 private:
  // One 32 kHz step: FIR over the last eight echo-buffer reads, wet output, feedback write.
  void step(std::int32_t voiceLeft, std::int32_t voiceRight) noexcept;
  [[nodiscard]] std::int32_t firSum(const std::array<std::int16_t, kSnesEchoFirTaps>& history) const noexcept;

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
  std::int32_t volume_ = 0;    // EVOL, signed 8-bit
  std::int32_t initialVolume_ = 0;

  // The model's FLG bit 5 (echo writes enabled), captured by `configure`.
  bool present_ = false;
  bool enabled_ = false;

  // Telemetry for the check seam above (not read by the render path).
  std::uint64_t processedSteps_ = 0;
  std::uint64_t audibleSteps_ = 0;

  // Host rate -> 32 kHz: one step per accumulated unit, and the box average of the host samples that
  // arrived since the previous step.
  double stepIncrement_ = 1.0;
  double stepAccumulator_ = 0.0;
  double inputSumLeft_ = 0.0;
  double inputSumRight_ = 0.0;
  std::size_t inputCount_ = 0;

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
