// Akao Sequencer — SPU voice pipeline and 24-voice mixer.
//
// The chain of operations and its saturation points are documented in spu_voice.h. Everything here
// is integer arithmetic: no floating point is used anywhere in the mixer — including the decimation
// filter, whose coefficients are Q20 integers — so bit-identical output across runs and machines is
// a property of the code rather than a hope (dossier NFR-2, §4.7).

#include "akseq/chip/spu_voice.h"

#include <algorithm>

namespace akseq::chip::spu {

std::int32_t applyVolume(std::int32_t sample, std::int32_t volume) noexcept {
  return (sample * volume) >> 15;
}

namespace {

// The fixed-volume field is 15 bits (bits 0-14) and SIGNED, with bit 14 as the sign. Casting it to
// int16_t would NOT sign-extend it, because the sign bit of the field is bit 14 and the sign bit of
// int16_t is bit 15 — 0x4000 would come out as +16384 instead of -16384. The field has to be widened
// first and then re-interpreted as a 16-bit value shifted up by one: (field << 1) as int16, >> 1.
[[nodiscard]] inline std::int32_t signed15(std::uint16_t field) noexcept {
  const std::int32_t shifted = static_cast<std::int32_t>(field & 0x7FFFu) << 1;
  const std::int16_t widened = static_cast<std::int16_t>(shifted);
  return static_cast<std::int32_t>(widened) >> 1;
}

[[nodiscard]] inline std::int32_t clampLevel(std::int32_t level) noexcept {
  if (level > 0x7FFF) return 0x7FFF;
  if (level < -0x8000) return -0x8000;
  return level;
}

// Stages 5 and 6 of the documented chain: the per-voice sum saturates, then the main volume is
// applied. Shared by mixFrame() and by render() so the two cannot drift apart, and test_spu_mixer
// asserts that render() at oversample 1 reproduces mixFrame() exactly.
[[nodiscard]] Frame mixChain(std::int32_t left, std::int32_t right, const ChipState& state) noexcept {
  Frame frame;
  frame.left = saturate16(applyVolume(saturate16(left), state.mainVolumeLeft));
  frame.right = saturate16(applyVolume(saturate16(right), state.mainVolumeRight));
  return frame;
}

// One internal tick of the whole voice array.
//
// Pitch and the envelope are clocked at DIFFERENT rates, and that is the point of spu_rate.h: the
// pitch counter moves once per internal tick (a step of step/oversample source samples, so that
// `oversample` internal ticks equal one output tick), while the envelope is clocked by the chip's own
// 44100 Hz clock, which does not follow the output rate at all.
void tickVoices(ChipState& state, unsigned oversample, unsigned internalRate) noexcept {
  for (std::size_t index = 0; index < state.voices.size(); ++index) {
    Voice& voice = state.voices[index];
    if (!voice.on) continue;
    std::uint16_t step = voice.pitch;
    // PMON: this voice's step is scaled by the one below it, whose post-envelope value was sampled
    // earlier in this same tick (render() samples every voice before it advances any of them), so
    // the modulator is not one tick stale.
    //
    // WHICH CHIP'S LAW. The PSX SPU (the only law before SNES sources were played through this model)
    // clips the modulated step at 0x4000; the S-DSP's law does not clip its own result at all - it is the
    // hardware's group-decode cadence that caps the ADVANCE, which is `Voice::stepLimit` below (see
    // snesStepLimit in spu_pitch.h). The Player sets the flag for every S-DSP-family source, so all of
    // FF4/FF5/FF6/CT get the same tuning (the user's request).
    if (voice.pitchModulation && index > 0) {
      if (state.snesPitchModulation) {
        step = snesModulatedStep(voice.pitch, state.voices[index - 1].lastVolume,
                                 state.snesPitchModulationScalePercent);
      } else {
        step = modulatedStep(voice.pitch, state.voices[index - 1].lastVolume);
      }
    }
    // THE PHYSICAL CEILING, APPLIED AFTER THE LAW AND TO EVERY VOICE. For a PSX voice this is the 0x4000
    // the PSX path always had (byte-identical output); for an S-DSP target it is the per-voice
    // 0x4000*storedRateHz/outputRate the Player set at note-on. An unmodulated high pitch is capped by the
    // same limit, because the hardware cannot advance more than four 32 kHz source samples per DSP sample
    // whatever the register says.
    voice.advanceTick(state.ram, step, oversample, state.interpolation, voice.stepLimit);
  }

  const unsigned nativeTicks = state.nativeClock.tick(internalRate);
  if (nativeTicks == 0) return;
  for (Voice& voice : state.voices) {
    if (!voice.on) continue;
    for (unsigned t = 0; t < nativeTicks; ++t) voice.envelope.tick();
  }
}

}  // namespace

VoiceVolume VoiceVolume::fromRegister(std::uint16_t word) noexcept {
  VoiceVolume volume;
  if ((word & 0x8000u) != 0) {
    // Sweep mode: bit 15 is the sweep flag, so bit 14 in this word is the sweep's *phase* bit and is
    // not part of any level. The sweep generator is a second envelope and is out of M6 scope.
    //
    // What is done here is the minimum that keeps the value in range and keeps a sweep register from
    // silently reading as full-scale silence: the current level is left at 0 until the sweep is told
    // to do something. That is a stand-in, not a model of the hardware, and it is recorded as such in
    // the report rather than dressed up as an implementation. [S1] is also self-inconsistent about
    // the sweep fields (it gives the shift as bits 7-11, which overlaps the step bits 0-1), so no
    // attempt is made to decode a sweep rate.
    volume.level = 0;
    return volume;
  }

  // Fixed mode: the low 15 bits are a signed field and the internal level is that value doubled. See
  // the volume uncertainty note in spu_voice.h: this makes +3FFFh unity gain, which is the reading
  // hardware-tested emulators agree on; [S1]'s "volume/2" wording cannot be reconciled with its own
  // "15 bits" bit map, so it is recorded as uncertain.
  volume.level = clampLevel(signed15(word) * 2);
  return volume;
}

void Ram::writeBlock(std::uint32_t blockIndex, const std::uint8_t* data, std::size_t count) noexcept {
  // Address = block index * 16, wrapping inside the 512 KB of sound RAM the way the hardware's
  // 18-bit address space does. Samples are addressed in 8-byte units on hardware; this layer uses
  // whole 16-byte blocks because that is the decoder's granularity.
  const std::size_t base = (static_cast<std::size_t>(blockIndex) * kBlockBytes) % kRamBytes;
  for (std::size_t i = 0; i < count; ++i) {
    bytes[(base + i) % kRamBytes] = data[i];
  }
}

std::uint8_t Ram::read(std::uint32_t address) const noexcept {
  if (bytes.empty()) return 0;
  return bytes[static_cast<std::size_t>(address) % bytes.size()];
}

void Voice::keyOn(const Ram& ram) noexcept {
  (void)ram;  // RAM is read lazily by advanceTick(); key on only resets state and seeks.
  currentBlock = startBlock;
  pitchCounter.reset();
  history = History{};
  hasSamples = false;
  sampleIndex = 0;
  // The interpolation window's three pre-block samples are CLEARED on key on, not inherited from
  // whatever the voice played last. DuckStation does the same and says why: leaving the previous
  // note's samples there "fixes clicks in audio in Breath of Fire III" — i.e. not clearing them
  // causes clicks. Only three samples are affected, but they are the first three of the note.
  preHistory = {0, 0, 0};
  blockTail = {0, 0, 0};
  hasBlockTail = false;
  // ...and the wide window's own history, for the same reason: a new note must not reconstruct
  // against the previous note's tail on either side of its first sample.
  prior24_.fill(0);
  ahead24_.fill(0);
  hasAhead = false;
  lastVolume = 0;
  // key on clears ENDX and the mute latch, but NOT the repeat address.
  //
  // On hardware the repeat-address register is a plain register that persists across key-ons; the
  // driver writes it from the articulation record before keying the voice on. Clearing it here made
  // every loop jump to address 0 - silent RAM - and it also silently defeated the Player's fix that
  // sets the repeat address from the articulation, so samples did not loop and notes cut off. Reset
  // the two flags, keep the address.
  loop.endx = false;
  loop.muted = false;
  envelope.configure(adsrRegister);
  envelope.keyOn();
  on = true;
}

void Voice::nextBlock() noexcept {
  const LoopControl control = applyLoopFlags(block, currentBlock, loop);
  currentBlock = control.nextBlock;
  // End+Mute is IGNORED while the voice is in noise mode: the waveform does not come from the ADPCM
  // data, so the flags cannot end the note. The hardware still decodes, and DuckStation's
  // SampleVoice states it as "End+Mute flags are ignored when noise is enabled".
  if (control.muteVoice && !noise) {
    envelope.forceOff();
    on = false;
  }
  hasSamples = false;
}

// The most whole samples one internal tick can move the voice: the step is clamped to `stepCeiling` and the
// counter's whole part is `counter >> 12`, so a 0x4000 limit moves at most 4. A caller may pass a larger
// limit (an S-DSP cap only reaches 0x4000*storedRateHz/outputRate, but a rate fold above 2x would exceed
// it), so the bound is computed from the limit rather than assumed: the largest legal limit is 0x7FFF and
// its whole part is 7, rounded up defensively to 8.
inline constexpr std::uint32_t kMaxAdvancePerSample = 4;
inline constexpr std::uint32_t kMaxAdvancePerSampleSnes = 8;

void Voice::advanceTick(const Ram& ram, std::uint16_t step, unsigned oversample,
                        Interpolation interpolation, std::uint16_t stepCeiling) noexcept {
  // Invariant on entry: the voice sits inside `currentBlock` with `sampleIndex` in [0, 27], or has
  // no decoded block yet. A legal step moves the counter by at most `stepCeiling` whole samples per output
  // tick, so at most four block boundaries can be crossed in one call under any real chip limit.
  if (!hasSamples) {
    decodeCurrentBlock(ram, interpolation == Interpolation::Sinc);
    sampleIndex = 0;
  }

  std::uint32_t moved = pitchCounter.advanceTick(step, oversample, stepCeiling);
  // DEFENSIVE, and it has earned its place. `advance` returns a delta that this loop trusts to be
  // small - the whole loop is bounded by it. It returned about 2^20 once, when the pitch counter
  // wrapped at 32 bits, and this loop then decoded a million ADPCM blocks inside a SINGLE output
  // sample: an 11-second stall in roughly 60 of the 90 songs, and in two of them a corrupted note as
  // well (docs/11 11.3). The counter is 64 bits now and a test asserts the delta stays legal, so this
  // should never fire - but a bound here turns any future surprise into a bounded glitch rather than
  // a freeze, and that is a much better failure to debug. The bound follows the caller's limit.
  const std::uint32_t maxAdvance =
      stepCeiling > spu::kPitchMax ? kMaxAdvancePerSampleSnes : kMaxAdvancePerSample;
  if (moved > maxAdvance) moved = maxAdvance;
  // The kernel's band follows the step actually used (the register, or the modulated value), which is
  // what decides how fast the source is read and therefore how far the anti-alias cutoff must fall.
  lastStep_ = step;

  while (moved > 0) {
    const std::uint32_t toEnd = static_cast<std::uint32_t>(kSamplesPerBlock - 1 - sampleIndex);
    if (moved <= toEnd) {
      sampleIndex += moved;
      return;  // still inside the same block
    }
    sampleIndex = kSamplesPerBlock - 1;
    moved -= toEnd;  // at least 1, so every iteration makes progress toward termination

    // Crossed the end of the block: the loop flags of the block that just finished are applied
    // before the next one is decoded.
    nextBlock();
    decodeCurrentBlock(ram, interpolation == Interpolation::Sinc);
    sampleIndex = 0;
    if (moved > 0) --moved;  // the advance already counted the first sample of the new block
  }
}

void Voice::decodeCurrentBlock(const Ram& ram, bool withLookahead) noexcept {
  // The interpolator reads three samples BEHIND the block's first sample, so the tail of the block
  // being left has to be visible. Keeping it is what stops a hard step at every block boundary: at
  // unity pitch a 16-byte block lasts 28 output samples, so without this the leading three samples
  // of every block would interpolate against zero — 1575 discontinuities a second.
  preHistory = hasBlockTail ? blockTail : std::array<std::int16_t, 3>{0, 0, 0};

  // THE WIDE WINDOW'S OWN HISTORY, for the sinc kernel: the previous block's last 24 samples. Taken
  // BEFORE `block` is overwritten, and zero before the first block for the same reason preHistory
  // is zeroed at key on — the kernel must reconstruct a note's first samples as silence behind it,
  // not as the previous note's tail.
  //
  // `hasBlockTail`, NOT `hasSamples`: the caller reaches here from `advanceTick` after `nextBlock()`
  // has already cleared `hasSamples` to say "the decoded block is stale". Using `hasSamples` here
  // zeroed the history at EVERY block boundary — a discontinuity every 28 samples that the sinc
  // kernel then smeared into the output. test_spu_quality's lookahead check caught it.
  for (unsigned i = 0; i < kSincHalfTaps; ++i) {
    const std::size_t from = kSamplesPerBlock - kSincHalfTaps + i;
    prior24_[i] = hasBlockTail ? block.samples[from] : static_cast<std::int16_t>(0);
  }

  const std::size_t base = (static_cast<std::size_t>(currentBlock) * kBlockBytes) % ram.size();
  std::array<std::uint8_t, kBlockBytes> raw{};
  for (std::size_t i = 0; i < kBlockBytes; ++i) {
    raw[i] = ram.bytes[(base + i) % ram.size()];
  }
  decodeBlock(raw.data(), block, history);

  blockTail = {block.samples[kSamplesPerBlock - 3], block.samples[kSamplesPerBlock - 2],
               block.samples[kSamplesPerBlock - 1]};
  hasBlockTail = true;
  hasSamples = true;

  // THE ONE-BLOCK LOOKAHEAD, for the sinc kernel's future-side taps. Decoded with a COPY of the
  // filter history, so this is a pure read of where the voice is about to go: no history, no loop
  // state, no block counter changes. The next address is computed from the flags directly -
  // `applyLoopFlags` would also latch a repeat address, which must only happen when the block is
  // actually consumed.
  hasAhead = false;
  if (!withLookahead) return;
  const std::uint32_t next = block.loopEnd ? loop.repeatAddress : currentBlock + 1;
  const std::size_t nextBase = (static_cast<std::size_t>(next) * kBlockBytes) % ram.size();
  std::array<std::uint8_t, kBlockBytes> nextRaw{};
  for (std::size_t i = 0; i < kBlockBytes; ++i) {
    nextRaw[i] = ram.bytes[(nextBase + i) % ram.size()];
  }
  History aheadHistory = history;  // the state the next block's decoder would start from
  Block ahead{};
  decodeBlock(nextRaw.data(), ahead, aheadHistory);
  for (unsigned i = 0; i < kSincHalfTaps; ++i) ahead24_[i] = ahead.samples[i];
  hasAhead = true;
}

std::int32_t mixVoiceLeft(const Voice& voice, std::int32_t noiseSample) noexcept {
  if (!voice.audible()) return 0;
  return applyVolume(voice.rendered(noiseSample), voice.volumeLeft.level);
}

std::int32_t mixVoiceRight(const Voice& voice, std::int32_t noiseSample) noexcept {
  if (!voice.audible()) return 0;
  return applyVolume(voice.rendered(noiseSample), voice.volumeRight.level);
}

std::int32_t mixVoiceLeft(const Voice& voice, std::int32_t noiseSample,
                          Interpolation interpolation) noexcept {
  if (!voice.audible()) return 0;
  return applyVolume(voice.rendered(noiseSample, interpolation), voice.volumeLeft.level);
}

std::int32_t mixVoiceRight(const Voice& voice, std::int32_t noiseSample,
                           Interpolation interpolation) noexcept {
  if (!voice.audible()) return 0;
  return applyVolume(voice.rendered(noiseSample, interpolation), voice.volumeRight.level);
}

Frame mixFrame(const ChipState& state) noexcept {
  const std::int32_t noiseSample = state.noise.sample();
  std::int32_t left = 0;
  std::int32_t right = 0;
  for (const Voice& voice : state.voices) {
    left += mixVoiceLeft(voice, noiseSample, state.interpolation);
    right += mixVoiceRight(voice, noiseSample, state.interpolation);
  }
  return mixChain(left, right, state);
}

void render(ChipState& state, std::int16_t* out, std::size_t frames,
            std::int16_t* reverbSend, std::int16_t* reverbSendCore1) noexcept {
  const unsigned oversample = normalizeOversample(state.oversample);
  state.decimator.ensureConfigured(oversample);
  // THE SEND BUS IS DECIMATED BY ITS OWN FILTER, pushed in lockstep with the dry path. `configure` is
  // called through ensureConfigured like the dry one, so a caller that changes the oversampling factor
  // gets both filters re-selected together - a mismatch would make an all-voices-send bus differ from
  // the dry output by the filter's transient alone.
  if (reverbSend != nullptr) state.reverbSendDecimator.ensureConfigured(oversample);
  // The second core's bus has its own filter too, and - like the first - only when asked for.
  if (reverbSendCore1 != nullptr) state.reverbSendCore1Decimator.ensureConfigured(oversample);
  const unsigned outputRate = state.outputRate == 0 ? kSpuNativeRate : state.outputRate;
  const unsigned internalRate = outputRate * oversample;

  for (std::size_t frame = 0; frame < frames; ++frame) {
    for (unsigned sub = 0; sub < oversample; ++sub) {
      // 1. Sample every voice where it currently sits and mix. This is the same arithmetic as
      //    mixFrame(), plus the `lastVolume` update that pitch modulation reads: PMON scales the
      //    voice ABOVE by the value of the voice BELOW sampled on this same tick, so the cache has
      //    to be refreshed here rather than one tick late.
      const std::int32_t noiseSample = state.noise.sample();
      std::int32_t left = 0;
      std::int32_t right = 0;
      // EON: the same per-voice output, accumulated into a second sum for the voices that send it to
      // the reverb. `mainVolume` is applied to this sum below exactly as it is to the dry sum, which
      // is what makes an all-send mask produce a send bus identical to `out` sample for sample.
      std::int32_t sendLeft = 0;
      std::int32_t sendRight = 0;
      // AND THE SECOND CORE'S SEND IS ITS OWN SUM. On the two-core SPU2 profile voices 24..47 are
      // core 1 and feed that core's reverb unit; adding them to the first bus was the P3 follow-up
      // defect (both cores shared core 0's room). Only summed when the caller passed the second
      // pointer, so a PS1 render does exactly the work it did before.
      std::int32_t sendCore1Left = 0;
      std::int32_t sendCore1Right = 0;
      for (std::size_t voiceIndex = 0; voiceIndex < state.voices.size(); ++voiceIndex) {
        Voice& voice = state.voices[voiceIndex];
        voice.lastVolume = voice.rendered(noiseSample, state.interpolation);
        if (!voice.audible()) continue;
        const std::int32_t vl = applyVolume(voice.lastVolume, voice.volumeLeft.level);
        const std::int32_t vr = applyVolume(voice.lastVolume, voice.volumeRight.level);
        left += vl;
        right += vr;
        if (voice.reverbSend) {
          // In two-bus (SPU2) mode the buses are DISJOINT: a voice belongs to exactly one core's
          // reverb input, and summing core-1 voices into the first bus as well was the bug this
          // split exists to remove. Without the second pointer (every PS1 call site) the first bus
          // keeps its historical meaning: the sum over all sending voices.
          if (reverbSendCore1 == nullptr || voiceIndex < kVoicesPerCore) {
            sendLeft += vl;
            sendRight += vr;
          }
          if (reverbSendCore1 != nullptr && voiceIndex >= kVoicesPerCore) {
            sendCore1Left += vl;
            sendCore1Right += vr;
          }
        }
        const std::int32_t amp = std::max(std::abs(vl), std::abs(vr));
        if (amp > voice.peakLevel) {
          voice.peakLevel = static_cast<std::int16_t>(std::min(amp, 32767));
        }
      }
      const Frame mixed = mixChain(left, right, state);
      // Exactly `oversample` pushes happen per output frame, so the last one always completes a
      // frame and left()/right() are valid when the loop below reads them.
      (void)state.decimator.push(mixed.left, mixed.right);
      if (reverbSend != nullptr) {
        const Frame send = mixChain(sendLeft, sendRight, state);
        (void)state.reverbSendDecimator.push(send.left, send.right);
      }
      if (reverbSendCore1 != nullptr) {
        const Frame send1 = mixChain(sendCore1Left, sendCore1Right, state);
        (void)state.reverbSendCore1Decimator.push(send1.left, send1.right);
      }

      // 2. One internal tick of pitch and envelope.
      tickVoices(state, oversample, internalRate);
    }
    // 3. THE NOISE GENERATOR STEPS ONCE PER SPU OUTPUT FRAME, NOT ONCE PER INTERNAL SAMPLE, after the
    //    frame's voices have read it — so every noise voice in one frame reads the same value.
    //
    // IT USED TO SIT INSIDE THE OVERSAMPLING LOOP, which multiplied every noise rate by the oversampling
    // factor. The chip's own rate law (`spu_noise.h`: 44100 * 2^((clock>>2)-15), and the S-DSP's
    // 32000/divider carried as an exact rate) is defined in OUTPUT samples, so the generator must be
    // ticked once per output frame no matter how many internal samples that frame is rendered from.
    // MEASURED with the Player's own settings (normal quality = oversample 2): a 500 Hz S-DSP NCK stepped
    // 999 times in one second (an octave high) and at High quality (4x) 1999; the same code at the native
    // rate stepped 499 and looked correct, which is why the existing tests missed it. Fixed here;
    // `tests/spu_hardware.cpp` now pins 500/1000 steps at every oversampling factor.
    state.noise.tick();
    out[frame * 2] = state.decimator.left();
    out[frame * 2 + 1] = state.decimator.right();
    if (reverbSend != nullptr) {
      reverbSend[frame * 2] = state.reverbSendDecimator.left();
      reverbSend[frame * 2 + 1] = state.reverbSendDecimator.right();
    }
    if (reverbSendCore1 != nullptr) {
      reverbSendCore1[frame * 2] = state.reverbSendCore1Decimator.left();
      reverbSendCore1[frame * 2 + 1] = state.reverbSendCore1Decimator.right();
    }
  }
}

Frame ChannelMixer::mix() const noexcept {
  std::int32_t left = 0;
  std::int32_t right = 0;
  for (const Input& input : inputs) {
    left += applyVolume(input.left, input.volumeLeft);
    right += applyVolume(input.right, input.volumeRight);
  }
  // Stages 5 and 6 are the same two operations mixChain() performs; this struct carries its own
  // volume pair rather than a ChipState, so it spells them out here.
  Frame frame;
  frame.left = saturate16(applyVolume(saturate16(left), mainVolumeLeft));
  frame.right = saturate16(applyVolume(saturate16(right), mainVolumeRight));
  return frame;
}

}  // namespace akseq::chip::spu
