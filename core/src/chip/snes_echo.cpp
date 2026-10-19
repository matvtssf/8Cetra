// Akao Sequencer — the S-DSP echo arithmetic. See `snes_echo.h` for the sources and the units.
#include "akseq/chip/snes_echo.h"

#include <algorithm>
#include <cmath>

namespace akseq::chip {
namespace {

// The S-DSP registers are signed 8-bit; the model carries them as unsigned bytes because a `.spc`'s DSP
// block is raw. This is the hardware's reading, not a clamp: 0x80 is -128, not 128.
[[nodiscard]] constexpr std::int32_t signedRegister(std::uint8_t value) noexcept {
  return value <= 127u ? static_cast<std::int32_t>(value) : static_cast<std::int32_t>(value) - 256;
}

// `0xEA ReverbDepth` full wet. Restated here rather than included from `psx_reverb.h`, because this is a
// CHIP-layer unit and the value is the FF7-shaped model's convention: the SNES converters scaled EVOL onto
// this range (docs/31 section 5.3), so this is the inverse of their scale.
constexpr std::int64_t kModelFullWetDepth = 10240;

}  // namespace

bool SnesEcho::configure(const codec::akao::SnesEchoState& state, double sampleRate) noexcept {
  present_ = state.present;
  if (!present_) {
    delayLeft_.clear();
    delayRight_.clear();
    delaySamples_ = 1;
    writeIndex_ = 0;
    historyLeft_.fill(0);
    historyRight_.fill(0);
    historyIndex_ = 0;
    fir_.fill(0);
    feedback_ = 0;
    volume_ = 0;
    initialVolume_ = 0;
    enabled_ = false;
    stepIncrement_ = 1.0;
    stepAccumulator_ = 0.0;
    inputSumLeft_ = 0.0;
    inputSumRight_ = 0.0;
    inputCount_ = 0;
    wetLeft_ = 0;
    wetRight_ = 0;
    return false;
  }
  // EDL is the delay in 16 ms units, and the buffer length is EDL x 512 samples at the S-DSP's 32 kHz.
  // EDL=0 is the hardware errata case (a four-byte clobber of the first page); one sample is the smallest
  // line this unit can hold and it is not a musical setting either way.
  const std::size_t edl = std::min<std::size_t>(state.delay, kSnesEchoMaxEdl);
  delaySamples_ = std::max<std::size_t>(edl * kSnesEchoSamplesPerEdl, 1);
  delayLeft_.assign(delaySamples_, 0);
  delayRight_.assign(delaySamples_, 0);
  writeIndex_ = 0;
  historyLeft_.fill(0);
  historyRight_.fill(0);
  historyIndex_ = 0;
  for (std::size_t tap = 0; tap < kSnesEchoFirTaps; ++tap) {
    fir_[tap] = static_cast<std::int8_t>(signedRegister(state.fir[tap]));
  }
  feedback_ = signedRegister(state.feedback);
  volume_ = signedRegister(state.volume);
  initialVolume_ = volume_;
  enabled_ = state.enabled;
  // 32 kHz divided by the host rate: one step per accumulated unit. A host rate below 32 kHz steps more
  // than once per frame, which the while-loop in `process` handles.
  stepIncrement_ = kSnesEchoRate / (sampleRate > 0.0 ? sampleRate : kSnesEchoRate);
  stepAccumulator_ = 0.0;
  inputSumLeft_ = 0.0;
  inputSumRight_ = 0.0;
  inputCount_ = 0;
  wetLeft_ = 0;
  wetRight_ = 0;
  return true;
}

void SnesEcho::setWetPercent(int percent) noexcept {
  wetPercent_ = static_cast<double>(std::clamp(percent, 0, 400)) / 100.0;
}

void SnesEcho::setVolumeFromDepth(std::uint16_t depth) noexcept {
  if (!present_) return;
  // depth (0..10240) -> EVOL (0..127), the exact inverse of the converters' `EVOL * 10240 / 127`, with a
  // half-unit rounding offset so the common 0x19/2016 pair round-trips.
  const std::int64_t scaled = (static_cast<std::int64_t>(depth) * 127 + kModelFullWetDepth / 2) /
                              kModelFullWetDepth;
  volume_ = static_cast<std::int32_t>(std::clamp<std::int64_t>(scaled, 0, 127));
}

void SnesEcho::reset() noexcept {
  std::fill(delayLeft_.begin(), delayLeft_.end(), static_cast<std::int16_t>(0));
  std::fill(delayRight_.begin(), delayRight_.end(), static_cast<std::int16_t>(0));
  writeIndex_ = 0;
  historyLeft_.fill(0);
  historyRight_.fill(0);
  historyIndex_ = 0;
  // Back to the song's opening EVOL: an in-song EchoVolume cue re-applies its own value when the cue
  // stream is replayed, exactly like the PS1 path's setDepth.
  volume_ = initialVolume_;
  stepAccumulator_ = 0.0;
  inputSumLeft_ = 0.0;
  inputSumRight_ = 0.0;
  inputCount_ = 0;
  wetLeft_ = 0;
  wetRight_ = 0;
}

void SnesEcho::process(float inLeft, float inRight, float* outLeft, float* outRight) noexcept {
  if (outLeft == nullptr || outRight == nullptr) return;
  if (!present_) {
    *outLeft = 0.0f;
    *outRight = 0.0f;
    return;
  }
  // Host-rate input, box-averaged into one 32 kHz sample. At 32000 Hz this is exactly one host sample per
  // step, so a test at the DSP's own rate sees the hardware response sample for sample.
  inputSumLeft_ += static_cast<double>(inLeft) * 32768.0;
  inputSumRight_ += static_cast<double>(inRight) * 32768.0;
  ++inputCount_;
  stepAccumulator_ += stepIncrement_;
  while (stepAccumulator_ >= 1.0) {
    stepAccumulator_ -= 1.0;
    const double inverse = 1.0 / static_cast<double>(inputCount_);
    step(static_cast<std::int32_t>(std::lround(inputSumLeft_ * inverse)),
         static_cast<std::int32_t>(std::lround(inputSumRight_ * inverse)));
    inputSumLeft_ = 0.0;
    inputSumRight_ = 0.0;
    inputCount_ = 0;
  }
  // The dry signal is added by the caller; this is the wet return only, zero-order held between steps
  // (the S-DSP emits one 32 kHz value per sample and the hardware holds it, as the PS1 reverb does).
  const float scale = static_cast<float>(wetPercent_);
  *outLeft = enabled_ ? static_cast<float>(wetLeft_) / 32768.0f * scale : 0.0f;
  *outRight = enabled_ ? static_cast<float>(wetRight_) / 32768.0f * scale : 0.0f;
}

std::int32_t SnesEcho::firSum(
    const std::array<std::int16_t, kSnesEchoFirTaps>& history) const noexcept {
  // FIR[0] multiplies the OLDEST sample, FIR[7] the newest (SnesLab, "FIR Filter"): the last value the
  // current step wrote is `historyIndex_`, so the oldest is the slot after it.
  const std::size_t oldest = (historyIndex_ + 1) & (kSnesEchoFirTaps - 1);
  std::int32_t sum = 0;
  for (std::size_t tap = 0; tap + 1 < kSnesEchoFirTaps; ++tap) {
    const std::size_t index = (oldest + tap) & (kSnesEchoFirTaps - 1);
    sum += (static_cast<std::int32_t>(history[index]) * static_cast<std::int32_t>(fir_[tap])) >> 6;
  }
  // The hardware wraps the first seven additions to 16 bits and only the LAST addition clamps. Both are
  // kept: the wrap is what a loud echo with a high-gain FIR actually does, and flattening it to a clamp
  // would move the response where the sum crosses full scale.
  sum = static_cast<std::int16_t>(sum & 0xFFFF);
  const std::size_t newest = historyIndex_;
  sum += (static_cast<std::int32_t>(history[newest]) *
          static_cast<std::int32_t>(fir_[kSnesEchoFirTaps - 1])) >> 6;
  sum = std::clamp(sum, -32768, 32767);
  // `Result = S & 0xFFFE`: bit 0 of the echo-buffer value is not part of the signal.
  return sum & ~1;
}

void SnesEcho::step(std::int32_t voiceLeft, std::int32_t voiceRight) noexcept {
  if (delayLeft_.empty() || delayRight_.empty()) return;
  const std::int32_t delayedLeft = static_cast<std::int32_t>(delayLeft_[writeIndex_]);
  const std::int32_t delayedRight = static_cast<std::int32_t>(delayRight_[writeIndex_]);
  // The echo buffer holds 15-bit samples left-aligned ("s eeee eeee eeee eee0"); the FIR ring takes them
  // shifted right by one, which is why an 0x7F tap is unity gain rather than 2x.
  historyLeft_[historyIndex_] = static_cast<std::int16_t>(delayedLeft >> 1);
  historyRight_[historyIndex_] = static_cast<std::int16_t>(delayedRight >> 1);
  const std::int32_t echoLeft = firSum(historyLeft_);
  const std::int32_t echoRight = firSum(historyRight_);

  wetLeft_ = static_cast<std::int16_t>(std::clamp((echoLeft * volume_) >> 7, -32768, 32767));
  wetRight_ = static_cast<std::int16_t>(std::clamp((echoRight * volume_) >> 7, -32768, 32767));

  // Telemetry: a step that produced a non-zero wet return while the unit is enabled. Recorded even when
  // enabled (`processedSteps`) so "the unit is running but routed to silence" is distinguishable.
  ++processedSteps_;
  if (enabled_ && (wetLeft_ != 0 || wetRight_ != 0)) ++audibleSteps_;

  if (enabled_) {
    // `echo_input = EchoVoices + ((sum * EFB) SAR 7)`, then `AND FFFEh` before it is written. The add is
    // clamped rather than wrapped: the hardware page documents the mask but not the wrap, and a wrapping
    // feedback adder can invert a nearly-full-scale tail into a self-sustaining oscillation. The clamp is
    // the one deliberate difference from the quoted arithmetic, and it is what makes EFB=127 stable.
    const std::int32_t inputLeft =
        std::clamp(voiceLeft + ((echoLeft * feedback_) >> 7), -32768, 32767) & ~1;
    const std::int32_t inputRight =
        std::clamp(voiceRight + ((echoRight * feedback_) >> 7), -32768, 32767) & ~1;
    delayLeft_[writeIndex_] = static_cast<std::int16_t>(inputLeft);
    delayRight_[writeIndex_] = static_cast<std::int16_t>(inputRight);
  }
  // When `enabled_` is false the write is skipped (FLG bit 5 is "disable echo writes") but the read side
  // and the FIR ring keep advancing, so re-enabling resumes at a coherent step rather than a stale one.
  ++writeIndex_;
  if (writeIndex_ >= delaySamples_) writeIndex_ = 0;
  historyIndex_ = (historyIndex_ + 1) & (kSnesEchoFirTaps - 1);
}

codec::akao::SnesEchoState snesEchoStateFromDsp(std::span<const std::uint8_t> dsp,
                                                 std::string_view source) {
  codec::akao::SnesEchoState state;
  if (dsp.size() < 0x80) return state;  // not a snapshot's register block: absent, never guessed
  state.present = true;
  state.delay = static_cast<std::uint8_t>(dsp[0x7D] & 0x0Fu);
  state.feedback = dsp[0x0D];
  // The drivers write L == R; if a hand-made snapshot disagrees, the louder (signed) side is the song's
  // amount, which is the same rule `ff5EchoStateFromSpc` already uses.
  const std::int32_t volumeLeft = signedRegister(dsp[0x2C]);
  const std::int32_t volumeRight = signedRegister(dsp[0x3C]);
  state.volume = static_cast<std::uint8_t>(std::max(volumeLeft, volumeRight) & 0xFF);
  for (std::size_t tap = 0; tap < kSnesEchoFirTaps; ++tap) {
    state.fir[tap] = dsp[0x0F + tap * 0x10];
  }
  state.routingMask = dsp[0x4D];
  // FLG bit 5 means "disable echo WRITES"; clear is the playing state, which is what the model's
  // `enabled` means for playback.
  state.enabled = (dsp[0x6C] & 0x20u) == 0u;
  state.source = std::string(source);
  return state;
}

}  // namespace akseq::chip
