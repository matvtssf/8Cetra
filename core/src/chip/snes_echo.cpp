// Akao Sequencer — the S-DSP echo arithmetic. See `snes_echo.h` for the sources and the units.
#include "akseq/chip/snes_echo.h"

#include "akseq/chip/spu_sinc.h"

#include <algorithm>
#include <cmath>
#include <memory>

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

// THE HOST-RATE KERNELS ARE THE SAME WINDOWED SINCS `spu_sinc.h` BUILDS for the voices and the PS1
// reverb. `SincTable` is compile-time sized, so each kernel is built here and flattened into a flat
// row-major vector the unit owns; keeping the table types local to this file keeps `spu_sinc.h` out of the
// public header. `flattenKernel` is the only bridge, and it copies the coefficients verbatim.
using InputSincTable = spu::SincTable<kSnesEchoSincPhases, kSnesEchoInputTaps, kSnesEchoInputHalf>;
using OutputSincTable = spu::SincTable<kSnesEchoSincPhases, kSnesEchoOutputTaps, kSnesEchoOutputHalf>;

template <typename Table>
void flattenKernel(const Table& table, std::size_t taps, std::vector<std::int32_t>& out) {
  out.resize(static_cast<std::size_t>(kSnesEchoSincPhases) * taps);
  for (unsigned phase = 0; phase < kSnesEchoSincPhases; ++phase) {
    for (std::size_t tap = 0; tap < taps; ++tap) {
      out[static_cast<std::size_t>(phase) * taps + tap] = table.rows[phase][tap];
    }
  }
}

// SPLITTING A FRACTIONAL POSITION over a polyphase table: row `position * rows` truncated, the next row
// (wrapping to zero: the table is one period of the kernel), and the blend between them. Linear
// interpolation of adjacent rows is accurate to about -100 dB at 256 phases, well below the kernels' own
// stopband, and it keeps the DC gain exact because BOTH rows sum to the scale factor.
struct PhaseSplit {
  unsigned row0;
  unsigned row1;
  double blend;
};

[[nodiscard]] PhaseSplit splitPhase(double phase, unsigned rows) noexcept {
  const double position = std::clamp(phase, 0.0, 1.0) * static_cast<double>(rows);
  unsigned row = static_cast<unsigned>(position);
  if (row >= rows) row = rows - 1;  // clamps the exact 1.0 case onto the last row's blend into row 0
  PhaseSplit split;
  split.row0 = row;
  split.row1 = (row + 1) % rows;
  split.blend = position - static_cast<double>(row);
  return split;
}

}  // namespace

bool SnesEcho::configure(const codec::akao::SnesEchoState& state, double sampleRate) noexcept {
  present_ = state.present;

  // The conversion state is reset whatever the presence answer: an absent unit (every PlayStation song)
  // must leave no kernel allocated and no history that a later re-configure could read.
  hostRateConverted_ = false;
  stepIncrement_ = 1.0;
  inverseIncrement_ = 1.0;
  nextStepTime_ = 0.0;
  hostFrames_ = 0;
  nextStep_ = 0;
  inputKernel_.clear();
  outputKernel_.clear();
  inputHistoryLeft_.fill(0.0);
  inputHistoryRight_.fill(0.0);
  inputWrite_ = 0;
  wetHistoryLeft_.fill(0);
  wetHistoryRight_.fill(0);
  wetWrite_ = 0;
  wetLeft_ = 0;
  wetRight_ = 0;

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
    mainVolume_ = 127;
    enabled_ = false;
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
  if (state.volumeSplit) {
    volumeLeft_ = signedRegister(static_cast<std::uint8_t>(state.volumeLeft));
    volumeRight_ = signedRegister(static_cast<std::uint8_t>(state.volumeRight));
  } else {
    volumeLeft_ = volume_;
    volumeRight_ = volume_;
  }
  initialVolume_ = volume_;
  initialVolumeLeft_ = volumeLeft_;
  initialVolumeRight_ = volumeRight_;
  mainVolume_ = std::clamp(static_cast<std::int32_t>(state.mainVolume), 0, 127);
  enabled_ = state.enabled;

  // HOST RATE -> 32 kHz. `stepIncrement_` is how many host samples one DSP step spans (hostRate/32000),
  // `inverseIncrement_` its reciprocal (steps per host sample). At exactly 32 kHz there is nothing to
  // convert and the hardware path (one step per frame with the current sample) is the exact one.
  const double rate = sampleRate > 0.0 ? sampleRate : kSnesEchoRate;
  stepIncrement_ = rate / kSnesEchoRate;
  inverseIncrement_ = kSnesEchoRate / rate;
  hostRateConverted_ = std::fabs(rate - kSnesEchoRate) > 1.0e-9;
  if (hostRateConverted_) {
    // The input kernel's cutoff must be the S-DSP's Nyquist (16 kHz). Above 32 kHz that means stretching
    // the plain reconstruction kernel by hostRate/32000; below 32 kHz no anti-alias filter can invent
    // band the host samples do not carry, so the plain kernel is the widest correct one.
    const double stretch = rate > kSnesEchoRate ? rate / kSnesEchoRate : 1.0;
    auto inputTable = std::make_unique<InputSincTable>();
    inputTable->build(stretch, spu::kSincScale);
    flattenKernel(*inputTable, kSnesEchoInputTaps, inputKernel_);
    auto outputTable = std::make_unique<OutputSincTable>();
    outputTable->build(1.0, spu::kSincScale);
    flattenKernel(*outputTable, kSnesEchoOutputTaps, outputKernel_);
  }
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
  volumeLeft_ = volume_;
  volumeRight_ = volume_;
}

std::size_t SnesEcho::wetDelayHostSamples() const noexcept {
  if (!hostRateConverted_) return 0;
  const double delay = static_cast<double>(kSnesEchoInputHalf) +
                       static_cast<double>(kSnesEchoOutputHalf) * stepIncrement_;
  return static_cast<std::size_t>(std::lround(delay));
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
  volumeLeft_ = initialVolumeLeft_;
  volumeRight_ = initialVolumeRight_;
  wetLeft_ = 0;
  wetRight_ = 0;
  // The conversion's clocks and histories restart with the song; the kernels themselves are immutable and
  // stay allocated.
  hostFrames_ = 0;
  nextStep_ = 0;
  nextStepTime_ = 0.0;
  inputHistoryLeft_.fill(0.0);
  inputHistoryRight_.fill(0.0);
  inputWrite_ = 0;
  wetHistoryLeft_.fill(0);
  wetHistoryRight_.fill(0);
  wetWrite_ = 0;
}

double SnesEcho::resampledInput(const std::array<double, kSnesEchoInputTaps>& history,
                                std::uint64_t newestHostIndex, double stepTime) const noexcept {
  // Tap t multiplies the host sample at `floor(stepTime) - H_in + t`, i.e. the window is centred on the
  // step's own time. `newestHostIndex` is the newest sample the caller has pushed, and the scheduler only
  // runs a step when the whole window exists, so the two bounds below are guards against the opening
  // frames rather than against a caller error.
  const double base = std::floor(stepTime);
  const auto first = static_cast<std::int64_t>(base) - static_cast<std::int64_t>(kSnesEchoInputHalf);
  std::array<double, kSnesEchoInputTaps> window{};
  for (std::size_t tap = 0; tap < kSnesEchoInputTaps; ++tap) {
    const auto index = first + static_cast<std::int64_t>(tap);
    if (index < 0 || static_cast<std::uint64_t>(index) > newestHostIndex) continue;
    const std::uint64_t distance = newestHostIndex - static_cast<std::uint64_t>(index);
    const std::size_t slot = (inputWrite_ + kSnesEchoInputTaps - 1 -
                              (distance % kSnesEchoInputTaps)) % kSnesEchoInputTaps;
    window[tap] = history[slot];
  }
  const PhaseSplit split = splitPhase(stepTime - base, kSnesEchoSincPhases);
  const std::int32_t* row0 =
      &inputKernel_[static_cast<std::size_t>(split.row0) * kSnesEchoInputTaps];
  const std::int32_t* row1 =
      &inputKernel_[static_cast<std::size_t>(split.row1) * kSnesEchoInputTaps];
  double acc0 = 0.0;
  double acc1 = 0.0;
  for (std::size_t tap = 0; tap < kSnesEchoInputTaps; ++tap) {
    acc0 += window[tap] * static_cast<double>(row0[tap]);
    acc1 += window[tap] * static_cast<double>(row1[tap]);
  }
  return (acc0 + (acc1 - acc0) * split.blend) / static_cast<double>(spu::kSincScale);
}

std::int32_t SnesEcho::reconstructedWet(
    const std::array<std::int16_t, kSnesEchoOutputTaps>& history, double phase) const noexcept {
  // The window is the wet ring in time order: `wetWrite_` is the slot the next step overwrites, i.e. the
  // oldest of the 49 retained steps, so `(wetWrite_ + t)` is the oldest-first window the kernel expects.
  const PhaseSplit split = splitPhase(phase, kSnesEchoSincPhases);
  const std::int32_t* row0 =
      &outputKernel_[static_cast<std::size_t>(split.row0) * kSnesEchoOutputTaps];
  const std::int32_t* row1 =
      &outputKernel_[static_cast<std::size_t>(split.row1) * kSnesEchoOutputTaps];
  std::int64_t acc0 = 0;
  std::int64_t acc1 = 0;
  for (std::size_t tap = 0; tap < kSnesEchoOutputTaps; ++tap) {
    const std::int16_t sample = history[(wetWrite_ + tap) % kSnesEchoOutputTaps];
    acc0 += static_cast<std::int64_t>(sample) * static_cast<std::int64_t>(row0[tap]);
    acc1 += static_cast<std::int64_t>(sample) * static_cast<std::int64_t>(row1[tap]);
  }
  // Exact integer row blend: 1024 sub-phases are finer than the 256 table rows and keep the blend
  // continuous between them. Both rows sum to kSincScale, so the blend keeps the unity DC gain.
  constexpr std::int64_t kBlend = 1024;
  const std::int64_t weight =
      static_cast<std::int64_t>(std::llround(split.blend * static_cast<double>(kBlend)));
  const std::int64_t acc = acc0 * (kBlend - weight) + acc1 * weight;
  const std::int64_t scale = static_cast<std::int64_t>(spu::kSincScale) * kBlend;
  return static_cast<std::int32_t>((acc + scale / 2) / scale);
}

void SnesEcho::process(float inLeft, float inRight, float* outLeft, float* outRight) noexcept {
  if (outLeft == nullptr || outRight == nullptr) return;
  if (!present_) {
    *outLeft = 0.0f;
    *outRight = 0.0f;
    return;
  }

  const float wetScale = static_cast<float>(wetPercent_);
  if (!hostRateConverted_) {
    // AT 32 kHz the hardware path is the exact one: one step per host frame, fed with this frame's
    // sample, and the wet value held for exactly one frame. This is byte-for-byte what the pre-conversion
    // implementation did, and what the sample-exact tests configure.
    step(static_cast<std::int32_t>(std::lround(static_cast<double>(inLeft) * 32768.0)),
         static_cast<std::int32_t>(std::lround(static_cast<double>(inRight) * 32768.0)));
    *outLeft = enabled_ ? static_cast<float>(wetLeft_) / 32768.0f * wetScale : 0.0f;
    *outRight = enabled_ ? static_cast<float>(wetRight_) / 32768.0f * wetScale : 0.0f;
    return;
  }

  // Push this frame's host samples into the conversion's history. The current frame's index is
  // `hostFrames_` (before the increment).
  const std::uint64_t frame = hostFrames_;
  inputHistoryLeft_[inputWrite_] = static_cast<double>(inLeft) * 32768.0;
  inputHistoryRight_[inputWrite_] = static_cast<double>(inRight) * 32768.0;
  inputWrite_ = (inputWrite_ + 1) % kSnesEchoInputTaps;
  ++hostFrames_;

  // RUN EVERY STEP WHOSE INPUT IS NOW FULLY AVAILABLE. The step at time `s` needs host samples up to
  // floor(s) + H_in; the real-time test `s + H_in <= frame` guarantees that, and in particular it makes
  // the newest computed step exactly floor((frame - H_in)/stepIncrement_), which is the invariant the
  // output phase below relies on.
  while (nextStepTime_ + static_cast<double>(kSnesEchoInputHalf) <= static_cast<double>(frame)) {
    const double left = resampledInput(inputHistoryLeft_, frame, nextStepTime_);
    const double right = resampledInput(inputHistoryRight_, frame, nextStepTime_);
    step(static_cast<std::int32_t>(std::lround(left)),
         static_cast<std::int32_t>(std::lround(right)));
    ++nextStep_;
    nextStepTime_ = static_cast<double>(nextStep_) * stepIncrement_;
  }

  if (!enabled_ || nextStep_ == 0) {
    *outLeft = 0.0f;
    *outRight = 0.0f;
    return;
  }

  // THE WET RETURN AT THE EXACT FRACTIONAL POSITION. This frame's output is the wet signal at host time
  // `frame - H_in - H_out*inc`, i.e. at `p = (frame - H_in)/inc - H_out` DSP steps. `nextStep_ - 1` is
  // floor((frame - H_in)/inc), so floor(p) = nextStep_ - 1 - H_out - the kernel's centre tap - which is
  // exactly the oldest slot of the 49-step wet ring. `phase` is the remaining fraction of a step.
  const double steps = (static_cast<double>(frame) - static_cast<double>(kSnesEchoInputHalf)) *
                       inverseIncrement_;
  double phase = steps - static_cast<double>(nextStep_ - 1);
  if (phase < 0.0) phase = 0.0;              // a rounding hair below a step boundary
  else if (phase >= 1.0) phase = 1.0 - 1.0e-12;  // and the matching hair above it
  const std::int32_t reconstructedLeft = reconstructedWet(wetHistoryLeft_, phase);
  const std::int32_t reconstructedRight = reconstructedWet(wetHistoryRight_, phase);
  *outLeft = static_cast<float>(reconstructedLeft) / 32768.0f * wetScale;
  *outRight = static_cast<float>(reconstructedRight) / 32768.0f * wetScale;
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

  wetLeft_ = static_cast<std::int16_t>(std::clamp((echoLeft * volumeLeft_) >> 7, -32768, 32767));
  wetRight_ = static_cast<std::int16_t>(std::clamp((echoRight * volumeRight_) >> 7, -32768, 32767));

  // Keep the wet history the host-rate reconstruction reads. It records the step's value even while the
  // effect is disabled, exactly like the FIR ring keeps advancing, so re-enabling resumes from a coherent
  // window rather than a burst of zeros.
  wetHistoryLeft_[wetWrite_] = wetLeft_;
  wetHistoryRight_[wetWrite_] = wetRight_;
  wetWrite_ = (wetWrite_ + 1) % kSnesEchoOutputTaps;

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
  // THE MAIN VOLUME IS READ BECAUSE THE ECHO'S PERCEIVED LEVEL DEPENDS ON IT, not because this unit applies
  // it. MVOL is the S-DSP output stage's gain on the DRY path ($0C/$1C, signed, 0..127); the echo send is
  // tapped before it, so the same EVOL sounds louder relative to the notes when MVOL is small. On the FF6
  // Prelude snapshot MVOL = $3F = 63, and an oracle render needs exactly 63/128 to explain its wet/dry
  // balance (docs/175 WP-G). Same "louder (signed) side" rule as EVOL above; a register block too short to
  // hold $1C leaves the unity default.
  const std::int32_t mainLeft = signedRegister(dsp[0x0C]);
  const std::int32_t mainRight = signedRegister(dsp[0x1C]);
  state.mainVolume = static_cast<std::uint8_t>(std::clamp(std::max(mainLeft, mainRight), 0, 127));
  state.source = std::string(source);
  return state;
}

}  // namespace akseq::chip
