// Akao Sequencer — determinism tests (dossier NFR-2 and §4.7).
//
// "Identical input and identical settings must produce identical output, with no wall-clock or
// uninitialized-memory influence." The strongest cheap check of that is byte equality of two renders
// of the same state, plus equality between two differently-chunked renders of the same stream, which
// catches state that is applied only at buffer boundaries.
//
// The buffer is filled with a non-zero sentinel before each render so an unwritten sample is a
// failure rather than a coincidence.

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

using akseq::chip::spu::ChipState;
using akseq::chip::spu::EnvelopeRegister;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::Voice;

namespace {

constexpr std::size_t kFrames = 4096;

// Fill one 16-byte block with deterministic bytes. `firstByte` is the shift/filter header and `flags`
// the loop-flags byte, so the caller controls how much work the decoder does.
void writeOneBlock(akseq::chip::spu::Ram& ram, std::uint32_t blockIndex, std::uint8_t firstByte,
                   std::uint8_t flags, std::uint8_t salt) {
  std::array<std::uint8_t, 16> bytes{};
  bytes[0] = firstByte;
  bytes[1] = flags;
  for (std::size_t i = 2; i < 16; ++i) {
    bytes[i] = static_cast<std::uint8_t>(salt + i * 37);
  }
  ram.writeBlock(blockIndex, bytes.data(), bytes.size());
}

// A deliberately varied state: several voices at different pitches, different loop flags, different
// envelopes and different volumes, so a difference in any part of the pipeline shows up.
ChipState makeBusyState() {
  ChipState state;
  state.setMainVolume(0x3FFF, 0x4000);

  for (std::uint32_t block = 0; block < 64; ++block) {
    // Cycle shift/filter so the decoder actually does work, and set loop flags on some blocks.
    const std::uint8_t firstByte =
        static_cast<std::uint8_t>(((block % 5) << 4) | (block % 13));
    const std::uint8_t flags = static_cast<std::uint8_t>((block % 4 == 0) ? 0x07 : 0x00);
    writeOneBlock(state.ram, block, firstByte, flags, static_cast<std::uint8_t>(block * 7));
  }

  // Voice 0: fast attack, decay, sustain down, release later; near-unity volume.
  state.voices[0].pitch = 0x1000;
  state.voices[0].startBlock = 0;
  state.voices[0].configure(EnvelopeRegister::fromRegister(0x000087F0u));
  state.voices[0].setVolume(0x3800, 0x3FFF);
  state.voices[0].keyOn(state.ram);

  // Voice 1: half-rate pitch into a loop.
  state.voices[1].pitch = 0x0800;
  state.voices[1].startBlock = 3;
  state.voices[1].configure(EnvelopeRegister::fromRegister(0x0000E1F0u));
  state.voices[1].setVolume(0x4000, 0x3FFF);
  state.voices[1].keyOn(state.ram);

  // Voice 7: non-integer pitch, exponential release already running.
  state.voices[7].pitch = 0x0AAB;
  state.voices[7].startBlock = 9;
  state.voices[7].configure(EnvelopeRegister::fromRegister(0x0000C1F0u));
  state.voices[7].setVolume(0x3FFF, 0x3800);
  state.voices[7].keyOn(state.ram);
  state.voices[7].keyOff();

  // Voice 23: high pitch, quiet.
  state.voices[23].pitch = 0x2AAA;
  state.voices[23].startBlock = 17;
  state.voices[23].configure(EnvelopeRegister::fromRegister(0x00004700u));
  state.voices[23].setVolume(0x1000, 0x1000);
  state.voices[23].keyOn(state.ram);

  return state;
}

void fillSentinel(std::vector<std::int16_t>& buffer) {
  for (std::size_t i = 0; i < buffer.size(); ++i) {
    buffer[i] = static_cast<std::int16_t>((i % 2 == 0) ? 0x1234 : -0x1234);
  }
}

}  // namespace

int main() {
  std::printf("test_spu_determinism: repeated render\n");

  // Two renders of two identically constructed states must be byte-identical. Constructing the state
  // twice (rather than copying) also proves there is no hidden global state in the chip layer.
  {
    ChipState first = makeBusyState();
    ChipState second = makeBusyState();

    std::vector<std::int16_t> outA(kFrames * 2);
    std::vector<std::int16_t> outB(kFrames * 2);
    fillSentinel(outA);
    fillSentinel(outB);

    akseq::chip::spu::render(first, outA.data(), kFrames);
    akseq::chip::spu::render(second, outB.data(), kFrames);

    int differences = 0;
    for (std::size_t i = 0; i < outA.size(); ++i) {
      if (outA[i] != outB[i]) ++differences;
    }
    AKSEQ_CHECK_EQ(differences, 0);
    if (differences != 0) {
      std::printf("    %d of %zu samples differ between two renders\n", differences, outA.size());
    }

    // The sentinel must be gone: every sample was written by the render.
    //
    // A bare value comparison is NOT enough, and this check caught itself being wrong: 0x1234 is a
    // legal 16-bit audio sample, and the busy state below happens to emit exactly 4660 at one index,
    // so the naive version reported "1 unwritten" while the render was in fact complete. A surviving
    // sentinel is therefore re-rendered into a ZERO-filled buffer: it was not written only if the
    // zero-filled render disagrees at that index.
    std::vector<std::int16_t> reference(kFrames * 2, 0);
    ChipState referenceState = makeBusyState();
    akseq::chip::spu::render(referenceState, reference.data(), kFrames);
    int unwritten = 0;
    int sentinelCoincidences = 0;
    for (std::size_t i = 0; i < outA.size(); ++i) {
      if (outA[i] != 0x1234 && outA[i] != -0x1234) continue;
      ++sentinelCoincidences;
      if (outA[i] != reference[i]) ++unwritten;
    }
    if (sentinelCoincidences != 0) {
      std::printf("    %d sample(s) coincide with the sentinel; %d of those the zero-filled render "
                  "disagrees with (i.e. genuinely unwritten)\n",
                  sentinelCoincidences, unwritten);
    }
    AKSEQ_CHECK_EQ(unwritten, 0);

    // And the render must not be trivially silent, or the equality above proves nothing.
    int nonzero = 0;
    for (std::int16_t value : outA) {
      if (value != 0) ++nonzero;
    }
    AKSEQ_CHECK(nonzero > 0);
    std::printf("    %d of %zu samples non-zero\n", nonzero, outA.size());
  }

  std::printf("test_spu_determinism: chunked versus one-shot render\n");

  // Rendering the same stream in one call and in many small calls must be identical, which is the
  // property that makes an offline render comparable to a live one.
  {
    ChipState oneShotState = makeBusyState();
    ChipState chunkedState = makeBusyState();

    std::vector<std::int16_t> oneShot(kFrames * 2, 0);
    akseq::chip::spu::render(oneShotState, oneShot.data(), kFrames);

    std::vector<std::int16_t> chunked(kFrames * 2, 0);
    const std::size_t chunks[] = {1, 3, 7, 11, 28, 29, 64, 127};
    std::size_t frame = 0;
    std::size_t chunkIndex = 0;
    while (frame < kFrames) {
      std::size_t count = chunks[chunkIndex % (sizeof(chunks) / sizeof(chunks[0]))];
      if (frame + count > kFrames) count = kFrames - frame;
      akseq::chip::spu::render(chunkedState, chunked.data() + frame * 2, count);
      frame += count;
      ++chunkIndex;
    }

    int differences = 0;
    for (std::size_t i = 0; i < oneShot.size(); ++i) {
      if (oneShot[i] != chunked[i]) ++differences;
    }
    AKSEQ_CHECK_EQ(differences, 0);
    if (differences != 0) {
      std::printf("    %d samples differ between one-shot and chunked render\n", differences);
    }
  }

  std::printf("test_spu_determinism: mixed channel output is a pure function of its inputs\n");

  // ChannelMixer::mix must be a pure function: the same inputs give the same frame every time, and
  // two mixers built the same way agree.
  {
    akseq::chip::spu::ChannelMixer mixer;
    mixer.inputs.push_back(akseq::chip::spu::ChannelMixer::Input{12345, -23456, 0x3FFF, 0x3800});
    mixer.inputs.push_back(akseq::chip::spu::ChannelMixer::Input{-32768, 32767, 0x4000, 0x3FFF});
    mixer.inputs.push_back(akseq::chip::spu::ChannelMixer::Input{7, -7, 0x0001, 0x7FFF});
    mixer.mainVolumeLeft = 0x3FFF;
    mixer.mainVolumeRight = 0x2AAB;

    const auto frameA = mixer.mix();
    const auto frameB = mixer.mix();
    AKSEQ_CHECK_EQ(frameA.left, frameB.left);
    AKSEQ_CHECK_EQ(frameA.right, frameB.right);

    akseq::chip::spu::ChannelMixer other = mixer;
    const auto frameC = other.mix();
    AKSEQ_CHECK_EQ(frameA.left, frameC.left);
    AKSEQ_CHECK_EQ(frameA.right, frameC.right);
  }

  std::printf("test_spu_determinism: state reset\n");

  // Key on must restore a reproducible decode position: savestate seeking (docs/03 §3.5) is only
  // exact if "advance, then re-key" lands exactly where "fresh key" does. Note this asserts the
  // decode/pitch/loop state, not the envelope phase — a voice that was keyed off is deliberately in
  // Release, and re-keying it starts a new Attack.
  {
    ChipState state = makeBusyState();

    Voice fresh;
    fresh.pitch = 0x1000;
    fresh.startBlock = 0;
    fresh.configure(EnvelopeRegister::fromRegister(0x000087F0u));
    fresh.setVolume(0x3800, 0x3FFF);
    fresh.keyOn(state.ram);
    // Decode the first block so the two voices are compared in the same state. (advancePitch is the
    // only thing that decodes, so this is also what a real render does before its first sample.)
    fresh.advancePitch(state.ram);

    Voice advanced;
    advanced.pitch = 0x1000;
    advanced.startBlock = 0;
    advanced.configure(EnvelopeRegister::fromRegister(0x000087F0u));
    advanced.setVolume(0x3800, 0x3FFF);
    advanced.keyOn(state.ram);

    // Move it a long way, including through block boundaries and loop flags. The reference voice is
    // left exactly where its key on put it, not advanced, so the comparison below is between
    // "fresh" and "advanced then re-keyed".
    for (int i = 0; i < 200; ++i) {
      advanced.advancePitch(state.ram);
    }
    AKSEQ_CHECK(advanced.currentBlock != fresh.currentBlock ||
                advanced.sampleIndex != fresh.sampleIndex);

    // Key on again — the "seek to a snapshot and re-key" operation — and decode, so both voices are
    // in the same post-key-on state.
    advanced.keyOn(state.ram);
    advanced.advancePitch(state.ram);

    AKSEQ_CHECK_EQ(advanced.currentBlock, fresh.currentBlock);
    AKSEQ_CHECK_EQ(advanced.sampleIndex, fresh.sampleIndex);
    AKSEQ_CHECK_EQ(advanced.pitchCounter.counter, fresh.pitchCounter.counter);
    AKSEQ_CHECK_EQ(advanced.history.old, fresh.history.old);
    AKSEQ_CHECK_EQ(advanced.history.older, fresh.history.older);
    AKSEQ_CHECK_EQ(advanced.envelope.level, fresh.envelope.level);
    AKSEQ_CHECK_EQ(static_cast<int>(advanced.envelope.phase), static_cast<int>(fresh.envelope.phase));
    AKSEQ_CHECK_EQ(advanced.on, fresh.on);
    for (std::size_t i = 0; i < kSamplesPerBlock; ++i) {
      AKSEQ_CHECK_EQ(advanced.block.samples[i], fresh.block.samples[i]);
    }
    // The reference block must not be all zeros, or the comparison above is vacuous.
    int nonzero = 0;
    for (std::int16_t sample : fresh.block.samples) {
      if (sample != 0) ++nonzero;
    }
    AKSEQ_CHECK(nonzero > 0);
  }

  return akseq::chip::test::finish("test_spu_determinism");
}
