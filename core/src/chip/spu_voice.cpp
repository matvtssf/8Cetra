// Akao Sequencer — SPU voice pipeline and 24-voice mixer.
//
// The chain of operations and its saturation points are documented in spu_voice.h. Everything here
// is integer arithmetic: no floating point is used anywhere in the mixer, so bit-identical output
// across runs and machines is a property of the code rather than a hope (dossier NFR-2, §4.7).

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
  (void)ram;  // RAM is read lazily by advancePitch(); key on only resets state and seeks.
  currentBlock = startBlock;
  pitchCounter.reset();
  history = History{};
  hasSamples = false;
  sampleIndex = 0;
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
  if (control.muteVoice) {
    envelope.forceOff();
    on = false;
  }
  hasSamples = false;
}

// The most whole samples one output sample can move the voice: the step is clamped to 0x4000 and the
// counter's whole part is `counter >> 12`, so 0x4000 >> 12 == 4. Four block boundaries at most.
inline constexpr std::uint32_t kMaxAdvancePerSample = 4;

void Voice::advancePitch(const Ram& ram) noexcept {
  // Invariant on entry: the voice sits inside `currentBlock` with `sampleIndex` in [0, 27], or has
  // no decoded block yet. A legal step moves the counter by at most 0x4000, i.e. four whole samples,
  // so at most four block boundaries can be crossed in one call.
  if (!hasSamples) {
    decodeCurrentBlock(ram);
    sampleIndex = 0;
  }

  std::uint32_t moved = pitchCounter.advance(pitch);
  // DEFENSIVE, and it has earned its place. `advance` returns a delta that this loop trusts to be
  // small - the whole loop is bounded by it. It returned about 2^20 once, when the pitch counter
  // wrapped at 32 bits, and this loop then decoded a million ADPCM blocks inside a SINGLE output
  // sample: an 11-second stall in roughly 60 of the 90 songs, and in two of them a corrupted note as
  // well (docs/11 11.3). The counter is 64 bits now and a test asserts the delta stays legal, so this
  // should never fire - but a bound here turns any future surprise into a bounded glitch rather than
  // a freeze, and that is a much better failure to debug.
  if (moved > kMaxAdvancePerSample) moved = kMaxAdvancePerSample;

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
    decodeCurrentBlock(ram);
    sampleIndex = 0;
    if (moved > 0) --moved;  // the advance already counted the first sample of the new block
  }
}

void Voice::decodeCurrentBlock(const Ram& ram) noexcept {
  const std::size_t base = (static_cast<std::size_t>(currentBlock) * kBlockBytes) % ram.size();
  std::array<std::uint8_t, kBlockBytes> raw{};
  for (std::size_t i = 0; i < kBlockBytes; ++i) {
    raw[i] = ram.bytes[(base + i) % ram.size()];
  }
  decodeBlock(raw.data(), block, history);
  hasSamples = true;
}

std::int32_t mixVoiceLeft(const Voice& voice) noexcept {
  if (!voice.audible()) return 0;
  return applyVolume(voice.rendered(), voice.volumeLeft.level);
}

std::int32_t mixVoiceRight(const Voice& voice) noexcept {
  if (!voice.audible()) return 0;
  return applyVolume(voice.rendered(), voice.volumeRight.level);
}

Frame mixFrame(const ChipState& state) noexcept {
  std::int32_t left = 0;
  std::int32_t right = 0;
  for (const Voice& voice : state.voices) {
    left += mixVoiceLeft(voice);
    right += mixVoiceRight(voice);
  }
  // Stage 5: the per-voice sum saturates to int16 before the main volume is applied.
  Frame frame;
  frame.left = saturate16(applyVolume(saturate16(left), state.mainVolumeLeft));
  frame.right = saturate16(applyVolume(saturate16(right), state.mainVolumeRight));
  return frame;
}

void render(ChipState& state, std::int16_t* out, std::size_t frames) noexcept {
  for (std::size_t frame = 0; frame < frames; ++frame) {
    const Frame mixed = mixFrame(state);
    out[frame * 2] = mixed.left;
    out[frame * 2 + 1] = mixed.right;

    for (Voice& voice : state.voices) {
      if (!voice.on) continue;
      voice.advancePitch(state.ram);
      voice.envelope.tick();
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
  Frame frame;
  frame.left = saturate16(applyVolume(saturate16(left), mainVolumeLeft));
  frame.right = saturate16(applyVolume(saturate16(right), mainVolumeRight));
  return frame;
}

}  // namespace akseq::chip::spu
