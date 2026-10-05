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

VoiceVolume VoiceVolume::fromRegister(std::uint16_t word) noexcept {
  VoiceVolume volume;
  if ((word & 0x8000u) != 0) {
    // Sweep mode. The sweep generator is a second envelope and is out of M6 scope; the register's
    // starting level is approximated by the fixed-mode reading of the same bits, and the value is
    // documented as an approximation rather than presented as the hardware's sweep behaviour.
    //
    // [S1] gives sweep shift as bits 7-11, which overlaps the step field at bits 0-1; the bit map
    // on the same page is self-inconsistent, so no attempt is made to decode the sweep rate here.
    const std::uint16_t magnitude = static_cast<std::uint16_t>(word & 0x7FFFu);
    const std::int32_t value = static_cast<std::int32_t>(magnitude) - 0x4000;
    volume.level = (value * 2) & ~1;
    // (The odd trailing bit is meaningless; normalise so a sweep-derived level is always even, as
    // an internal level can be.)
    if (volume.level > 0x7FFF) volume.level = 0x7FFF;
    if (volume.level < -0x8000) volume.level = -0x8000;
    return volume;
  }

  // Fixed mode: sign-extend the low 15 bits (bit 14 is the sign) and double into the internal
  // 16-bit level. See the volume uncertainty note in spu_voice.h: this makes +3FFFh unity gain,
  // which is the reading hardware-tested emulators agree on; [S1]'s "volume/2" wording cannot be
  // reconciled with its own "15 bits" bit map, so it is recorded as uncertain.
  const std::int32_t field = static_cast<std::int32_t>(static_cast<std::int16_t>(word & 0x7FFFu));
  volume.level = field << 1;
  if (volume.level > 0x7FFF) volume.level = 0x7FFF;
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
  loop = LoopState{};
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

void Voice::advancePitch(const Ram& ram) noexcept {
  // Invariant on entry: the voice sits inside `currentBlock` with `sampleIndex` in [0, 27], or has
  // no decoded block yet. The counter may move forward by at most 0x3FFF, i.e. three whole
  // samples, so at most four block boundaries can be crossed in one call at the maximum pitch.
  if (!hasSamples) {
    decodeCurrentBlock(ram);
    sampleIndex = 0;
  }

  std::uint32_t moved = pitchCounter.advance(pitch);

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
