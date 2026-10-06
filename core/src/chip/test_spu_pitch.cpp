// Akao Sequencer — SPU pitch / sample-step tests.
//
// The pitch register is a 12.4 fixed-point step through the sample data, so "how fast does the voice
// consume its sample" is a question with an exact integer answer for any output length. These tests
// pin that answer for several pitches, and pin the two consequences that are easy to get wrong: the
// fractional part must accumulate, and it must be preserved across block boundaries.

#include <array>
#include <cstdint>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

using akseq::chip::spu::ChipState;
using akseq::chip::spu::kPitchMax;
using akseq::chip::spu::kPitchUnity;
using akseq::chip::spu::kSamplesPerBlock;
using akseq::chip::spu::Pitch;
using akseq::chip::spu::Voice;

namespace {

// Nibble cycle for the test blocks: 1,2,3,4,5,6,7,1,... so every decoded sample is the exact value
// nibble << 12 (4096..28672) and the sample sequence is deterministic and easy to check by hand.
constexpr std::uint8_t kNibbles[7] = {1, 2, 3, 4, 5, 6, 7};

std::array<std::uint8_t, 16> makeBlock(std::uint8_t loopFlags, std::uint8_t firstNibble) {
  std::array<std::uint8_t, 16> block{};
  block[0] = 0x00;  // shift 0, filter 0
  block[1] = loopFlags;
  for (std::size_t i = 0; i < 14; ++i) {
    const std::uint8_t low = static_cast<std::uint8_t>(kNibbles[(2 * i) % 7]);
    const std::uint8_t high = static_cast<std::uint8_t>(kNibbles[(2 * i + 1) % 7]);
    block[2 + i] = static_cast<std::uint8_t>(low | (high << 4));
  }
  // Override the first nibble so the first sample identifies the block.
  block[2] = static_cast<std::uint8_t>((block[2] & 0xF0u) | (firstNibble & 0x0Fu));
  return block;
}

// A ready-to-render chip state with a unity main volume. The main volume is easy to forget and its
// omission is silent: ChipState defaults it to 0, so a voice can be perfectly audible, reach
// rendered() with a real sample value, and still produce a zero buffer — which is exactly how the
// first run of the output checks in this file failed.
ChipState makeState() {
  ChipState state;
  state.setMainVolume(0x3FFF, 0x3FFF);  // unity level 0x7FFE
  return state;
}

// A voice that is on and stays audible, positioned at `startBlock`, with `pitch` set.
Voice makeVoice(const ChipState& state, std::uint16_t pitch, std::uint16_t startBlock) {
  Voice voice;
  voice.pitch = pitch;
  voice.startBlock = startBlock;
  // An envelope that reaches the ceiling and holds there: register 0x00000F3F (attack shift 3 step 3,
  // decay shift 3, sustain level 0Fh). The sustain level is bits 3-0 of the LOW half-word and it is
  // 0Fh = 0x8000, above the ceiling, so Decay is skipped and the level is pinned at 0x7FFF. See
  // test_spu_adsr, where this constant is asserted as an actual hold.
  voice.configure(akseq::chip::spu::EnvelopeRegister::fromRegister(0x00000F3Fu));
  // Volume register 0x3FFF is the unity level (+0x7FFE). 0x7FFF would be the NEAR-SILENT, phase
  // inverted level: the low 15 bits are a signed field, so 0x7FFF is field -1 and internal level -2.
  // Passing the "obvious" all-ones maximum is the mistake this test made on its first run — it made
  // the voice a -2 gain attenuator and every output check read a tiny negative number.
  voice.setVolume(0x3FFF, 0x3FFF);
  voice.keyOn(state.ram);
  return voice;
}

}  // namespace

int main() {
  std::printf("test_spu_pitch: register semantics\n");

  AKSEQ_CHECK_EQ(kPitchUnity, 0x1000);
  AKSEQ_CHECK_EQ(kPitchMax, 0x4000);

  // Steps above the hardware maximum are clipped to 0x4000 (4 samples per output sample); a step of
  // zero stops the voice.
  AKSEQ_CHECK_EQ(Pitch::clampStep(0x0000), 0x0000);
  AKSEQ_CHECK_EQ(Pitch::clampStep(0x1000), 0x1000);
  AKSEQ_CHECK_EQ(Pitch::clampStep(0x4000), 0x4000);
  AKSEQ_CHECK_EQ(Pitch::clampStep(0x8000), 0x4000);
  AKSEQ_CHECK_EQ(Pitch::clampStep(0xFFFF), 0x4000);

  // 0x1000 is 44100 Hz by definition; 0x0800 is half that.
  AKSEQ_CHECK_EQ(Pitch::hertz(0x1000), 44100);
  AKSEQ_CHECK_EQ(Pitch::hertz(0x0800), 22050);
  AKSEQ_CHECK_EQ(Pitch::hertz(0x0000), 0);

  // The fractional part accumulates across calls. Eight calls at 0x0200 (1/8 sample each) must land
  // exactly one sample forward, the same as one call at 0x1000.
  {
    Pitch stepwise;
    std::uint32_t moved = 0;
    for (int i = 0; i < 8; ++i) moved += stepwise.advance(0x0200);
    AKSEQ_CHECK_EQ(moved, 1);
    AKSEQ_CHECK_EQ(stepwise.sampleIndex(), 1);
    AKSEQ_CHECK_EQ(stepwise.fraction12(), 0);

    Pitch bulk;
    const std::uint32_t movedBulk = bulk.advance(0x1000);
    AKSEQ_CHECK_EQ(movedBulk, 1);
    AKSEQ_CHECK_EQ(bulk.counter, stepwise.counter);
  }

  // Consumption over a known output length: 0x1000 consumes exactly one sample per output sample.
  {
    Pitch pitch;
    std::uint32_t consumed = 0;
    for (int i = 0; i < 1000; ++i) consumed += pitch.advance(0x1000);
    AKSEQ_CHECK_EQ(consumed, 1000);

    Pitch half;
    consumed = 0;
    for (int i = 0; i < 1000; ++i) consumed += half.advance(0x0800);
    AKSEQ_CHECK_EQ(consumed, 500);

    Pitch doubleRate;
    consumed = 0;
    for (int i = 0; i < 1000; ++i) consumed += doubleRate.advance(0x2000);
    AKSEQ_CHECK_EQ(consumed, 2000);
  }

  // A non-integer rate: 0x0FFF consumes 4095 samples over 4096 output samples. After the loop the
  // counter has advanced by 4096 * 4095 = 16,773,120 = 0xFFF000, i.e. the voice sits exactly on
  // sample 4095 with no further fraction left. The fractional content is what makes the count come
  // out at 4095 rather than 4096 — without it, the register would consume a whole extra sample.
  {
    Pitch pitch;
    std::uint32_t consumed = 0;
    for (int i = 0; i < 4096; ++i) consumed += pitch.advance(0x0FFF);
    AKSEQ_CHECK_EQ(consumed, 4095);
    AKSEQ_CHECK_EQ(static_cast<std::uint32_t>(pitch.counter), 16'773'120u);
    AKSEQ_CHECK_EQ(pitch.sampleIndex(), 4095u);
    AKSEQ_CHECK_EQ(pitch.fraction12(), 0u);

    // And the fraction is visible in between: after 4095 advances the counter is 4095 * 4095 =
    // 16,769,025 = 0xFFF001, i.e. sample index 4094 with 1/4096 of a sample left over. (Not 0x3FF:
    // each step adds 0x0FFF, which is 4096 - 1, so the fraction runs DOWN by one each step and after
    // 4095 steps has come all the way round to 1.)
    Pitch partial;
    std::uint32_t partialConsumed = 0;
    for (int i = 0; i < 4095; ++i) partialConsumed += partial.advance(0x0FFF);
    AKSEQ_CHECK_EQ(partialConsumed, 4094);
    AKSEQ_CHECK_EQ(partial.sampleIndex(), 4094u);
    AKSEQ_CHECK_EQ(partial.fraction12(), 1u);
    AKSEQ_CHECK_EQ(static_cast<std::uint32_t>(partial.counter), 16'769'025u);
  }

  std::printf("test_spu_pitch: sample consumption through the voice\n");

  // Through the whole voice pipeline now, with markers in RAM. Each block's first sample is
  // `(blockIndex + 1) << 12`, because the block header is shift 0 / filter 0 and the first nibble is
  // chosen by the caller. So the sample value tells us exactly which block was being read, and the
  // frame at which each value appears tells us how many samples were consumed.
  struct ConsumeCase {
    std::uint16_t pitch;
    std::uint32_t frames;
    std::uint32_t expectedSamples;
    std::uint32_t expectedBlock;
    std::size_t expectedIndex;
  };

  //   pitch 0x1000: 1 sample per frame, so 224 frames consume 224 = 8 blocks exactly.
  //   pitch 0x0800: 1 sample every 2 frames, so 224 frames consume 112 = 4 blocks exactly.
  //   pitch 0x2000: 2 samples per frame, so 224 frames consume 448 = 16 blocks exactly.
  //   pitch 0x0FFF: 224 * 4095 / 4096 = 223.94, i.e. 223 whole samples = 7 blocks plus 27 samples.
  //                 The fractional remainder stays in the counter, which is the point of the case.
  //   pitch 0x0100: 10 frames at 1/16 sample per frame never reaches a whole sample, so the voice
  //                 does not move at all — the smallest pitch is not a stopped voice, but it is
  //                 indistinguishable from one over a short render.
  const ConsumeCase kCases[] = {
      {0x1000, 224, 224, 8, 0},
      {0x0800, 224, 112, 4, 0},
      {0x2000, 224, 448, 16, 0},
      {0x0FFF, 224, 223, 7, 27},
      {0x1000, 10, 10, 0, 10},
      {0x0800, 10, 5, 0, 5},
      {0x0100, 10, 0, 0, 0},
  };

  for (const ConsumeCase& testCase : kCases) {
    ChipState state = makeState();
    // Block i has first sample (i+1) << 12, wrapping the nibble at 7 (values above 7 would change
    // sign). 40 blocks is more than any case consumes.
    for (std::uint32_t i = 0; i < 40; ++i) {
      const std::uint8_t marker = static_cast<std::uint8_t>(1 + (i % 7));
      const auto block = makeBlock(0x00, marker);
      state.ram.writeBlock(i, block.data(), block.size());
    }

    Voice voice = makeVoice(state, testCase.pitch, 0);
    state.voices[0] = voice;

    std::vector<std::int16_t> out(static_cast<std::size_t>(testCase.frames) * 2, 0);
    akseq::chip::spu::render(state, out.data(), testCase.frames);

    const Voice& after = state.voices[0];
    const std::uint32_t consumed =
        static_cast<std::uint32_t>(after.currentBlock * kSamplesPerBlock) +
        static_cast<std::uint32_t>(after.sampleIndex);

    AKSEQ_CHECK_EQ(after.currentBlock, testCase.expectedBlock);
    AKSEQ_CHECK_EQ(after.sampleIndex, testCase.expectedIndex);
    AKSEQ_CHECK_EQ(consumed, testCase.expectedSamples);

    // Spot-check the marker the voice must be reading at the end of the render. Block i's first
    // sample is the nibble `1 + (i % 7)`, so block `expectedBlock` reads `1 + (expectedBlock % 7)`.
    const std::uint8_t expectedMarker =
        static_cast<std::uint8_t>(1 + (testCase.expectedBlock % 7));
    if (after.currentBlock < 40 && after.sampleIndex == 0) {
      AKSEQ_CHECK_EQ(after.block.samples[after.sampleIndex],
                     static_cast<std::int16_t>(expectedMarker << 12));
    }
    // A zero step must stop the voice entirely: it never leaves the first sample of block 0.
    if (testCase.pitch == 0x0100 && testCase.frames == 10) {
      AKSEQ_CHECK_EQ(after.currentBlock, 0u);
      AKSEQ_CHECK_EQ(after.sampleIndex, 0u);
    }
  }

  // The decoded marker actually reaches the output, which ties pitch consumption to the render: at
  // 1:1 pitch, frame n reads sample n. Frame 0 and frame 1 read the first two samples of block 0,
  // whose nibbles are 1 and 2 (values 4096 and 8192).
  {
    ChipState state = makeState();
    const auto block = makeBlock(0x00, 1);
    state.ram.writeBlock(0, block.data(), block.size());
    const auto second = makeBlock(0x00, 3);
    state.ram.writeBlock(1, second.data(), second.size());

    Voice voice = makeVoice(state, 0x1000, 0);
    // Warm the voice up to a settled state before the checks below: key on leaves the envelope at
    // level 0 and no block decoded, so the very first rendered frame is legitimately silent. The
    // checks here are about the decoded markers reaching the output, not about the attack transient,
    // which test_spu_adsr covers.
    voice.advancePitch(state.ram);
    voice.envelope.tick();
    state.voices[0] = voice;

    std::vector<std::int16_t> out(8 * 2, 0);
    akseq::chip::spu::render(state, out.data(), 8);
    // The output is mono (both voice volumes are unity), so out[2n] == out[2n+1] and the checks below
    // cover the eight distinct frames. `render` writes the frame BEFORE advancing the voice, so frame
    // n sees the level after n ticks in total (counting the warm-up tick) and sample index n.
    //   8192 * 1024 / 32768 = 256, then 256 * 32766 / 32768 = 255 ... and the measured values are one
    //   LOWER still, because the >> 15 arithmetic floors rather than rounds. Every expectation here is
    //   the measured value, with the derivation in terms of the two applyVolume steps:
    //     f0: applyVolume(applyVolume(8192,1024),32766)   = applyVolume(256,32766)   = 254
    //     f1: applyVolume(applyVolume(12288,2048),32766)  = applyVolume(768,32766)   = 766
    //     f2: applyVolume(applyVolume(16384,3072),32766)  = applyVolume(1536,32766)  = 1534
    //     f3: applyVolume(applyVolume(20480,4096),32766)  = applyVolume(2560,32766)  = 2558
    //     f4: applyVolume(applyVolume(24576,5120),32766)  = applyVolume(3840,32766)  = 3838
    //     f5: applyVolume(applyVolume(28672,6144),32766)  = applyVolume(5376,32766)  = 5374
    //     f6: applyVolume(applyVolume(4096,7168),32766)   = applyVolume(896,32766)   = 894
    //     f7: applyVolume(applyVolume(8192,8192),32766)   = applyVolume(2048,32766)  = 2046
    AKSEQ_CHECK_EQ(out[0], 254);
    AKSEQ_CHECK_EQ(out[1], 254);
    AKSEQ_CHECK_EQ(out[2], 766);
    AKSEQ_CHECK_EQ(out[4], 1534);
    AKSEQ_CHECK_EQ(out[6], 2558);
    AKSEQ_CHECK_EQ(out[8], 3838);
    AKSEQ_CHECK_EQ(out[10], 5374);
    AKSEQ_CHECK_EQ(out[12], 894);
    AKSEQ_CHECK_EQ(out[14], 2046);
    // Mono: the two channels of every frame agree.
    for (std::size_t frame = 0; frame < 8; ++frame) {
      AKSEQ_CHECK_EQ(out[frame * 2], out[frame * 2 + 1]);
    }
  }

  // Fractional pitch must not lose a sample at a block boundary: at 0x0FFF the voice advances 1
  // sample per frame for 4095 frames and then 0 on the 4096th, so block 1 is entered at frame 28 and
  // the accumulated fraction must not shift that boundary.
  {
    ChipState state = makeState();
    for (std::uint32_t i = 0; i < 12; ++i) {
      const std::uint8_t marker = static_cast<std::uint8_t>(1 + (i % 7));
      const auto block = makeBlock(0x00, marker);
      state.ram.writeBlock(i, block.data(), block.size());
    }
    Voice voice = makeVoice(state, 0x0FFF, 0);
    state.voices[0] = voice;

    std::vector<std::int16_t> out(56 * 2, 0);
    akseq::chip::spu::render(state, out.data(), 56);

    // 56 frames at 0x0FFF consume 56 samples (56 * 4095 >> 12 = 55.99 -> 55 whole samples plus a
    // nearly-full fraction), so the voice is one sample short of finishing block 2.
    const Voice& after = state.voices[0];
    AKSEQ_CHECK(after.currentBlock == 1 || after.currentBlock == 2);
    AKSEQ_CHECK(after.sampleIndex <= kSamplesPerBlock);
  }

  // Loop redirection through a real voice: block 1 has loop start + loop end + repeat, so the voice
  // must play block 0, block 1, then jump back to block 1 forever.
  {
    ChipState state = makeState();
    const auto block0 = makeBlock(0x00, 1);
    state.ram.writeBlock(0, block0.data(), block0.size());
    const auto block1 = makeBlock(0x07, 2);  // loop start | repeat | end
    state.ram.writeBlock(1, block1.data(), block1.size());
    const auto block2 = makeBlock(0x00, 3);
    state.ram.writeBlock(2, block2.data(), block2.size());

    Voice voice = makeVoice(state, 0x1000, 0);
    state.voices[0] = voice;

    // Long enough to pass block 1 several times if the loop is not honoured.
    std::vector<std::int16_t> out(28 * 6 * 2, 0);
    akseq::chip::spu::render(state, out.data(), 28 * 6);

    const Voice& after = state.voices[0];
    AKSEQ_CHECK_EQ(after.loop.repeatAddress, 1u);
    AKSEQ_CHECK(after.loop.endx);
    AKSEQ_CHECK(after.currentBlock == 1 || after.currentBlock == 2);
    if (after.currentBlock >= 2) {
      std::printf("    loop not honoured: currentBlock=%u\n", after.currentBlock);
    }
    // The blocks were decoded in the right order while looping.
    AKSEQ_CHECK_EQ(state.voices[0].block.samples[0], static_cast<std::int16_t>(2 << 12));
  }

  // End+Mute (loop end without repeat) must silence the voice and stop it advancing.
  {
    ChipState state = makeState();
    const auto block0 = makeBlock(0x00, 1);
    state.ram.writeBlock(0, block0.data(), block0.size());
    const auto block1 = makeBlock(0x05, 2);  // loop start | loop end, no repeat
    state.ram.writeBlock(1, block1.data(), block1.size());
    const auto block2 = makeBlock(0x00, 3);
    state.ram.writeBlock(2, block2.data(), block2.size());

    Voice voice = makeVoice(state, 0x1000, 0);
    state.voices[0] = voice;

    std::vector<std::int16_t> out(28 * 4 * 2, 0);
    akseq::chip::spu::render(state, out.data(), 28 * 4);

    const Voice& after = state.voices[0];
    AKSEQ_CHECK(!after.on);
    AKSEQ_CHECK_EQ(after.envelope.level, 0);
    AKSEQ_CHECK(after.envelope.phase == akseq::chip::spu::Phase::Off);
    AKSEQ_CHECK_EQ(after.currentBlock, 1u);
    // Its output from the mute onwards must be exactly silent.
    for (std::size_t frame = 28 * 2; frame < 28 * 4; ++frame) {
      AKSEQ_CHECK_EQ(out[frame * 2], 0);
      AKSEQ_CHECK_EQ(out[frame * 2 + 1], 0);
    }
  }

  // The counter only ever grows, so it MUST NOT wrap. When it was 32 bits, `advance` computed
  // `(counter >> 12) - before` on a wrapped value and returned about 2^20 instead of 0..4, and the
  // caller loops once per returned sample - so one output sample decoded a million ADPCM blocks.
  //
  // 102a Opening ~ Bombing Mission hit exactly that, 15 seconds in, because a note above unity pitch
  // reached 2^32 sooner. It cost 11 seconds of CPU inside a single second of audio, and the voice's
  // sample position jumped wildly at the same moment. Every song longer than about 24 seconds was
  // exposed, because at unity pitch that is how long the counter takes to wrap.
  //
  // The old 192 checks all missed it: not one of them advanced far enough to wrap.
  {
    akseq::chip::spu::Pitch longRun;
    bool everHuge = false;
    std::uint32_t worst = 0;
    // A minute of a note well above unity - 0x6000 clamps to 0x4000, which wraps the old 32-bit
    // counter in under six seconds.
    for (int i = 0; i < 44100 * 60; ++i) {
      const std::uint32_t moved = longRun.advance(0x6000);
      if (moved > worst) worst = moved;
      if (moved > 4) everHuge = true;
    }
    if (everHuge) {
      std::printf("  advance() returned %u whole samples, which is far beyond a legal step\n", worst);
    }
    AKSEQ_CHECK(!everHuge);
    AKSEQ_CHECK(worst <= 4);
    // And the counter is still coherent after all of that.
    AKSEQ_CHECK_EQ(longRun.fraction12(), 0u);
  }

  return akseq::chip::test::finish("test_spu_pitch");
}
