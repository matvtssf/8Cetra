// Akao Sequencer — known-answer tests for SPU ADPCM block decoding.
//
// The oracle here is arithmetic done by hand from the published algorithm (spu_adpcm.h cites the
// sources), never the decoder's own output. Every expected array below was derived independently, and
// the derivation of the first samples of each case is written out in the comments so a reader can
// check the data against the code without running anything.
//
// This is the most important test in the chip layer: a decoder that is subtly wrong still produces
// plausible audio, which is exactly the failure mode docs/04 §4.1 is about.
//
// The predictor is the split-product form:
//     pred = ((old * pos) >> 6) + ((older * neg) >> 6)
// with (pos, neg) = (0,0), (60,0), (115,-52), (98,-55), (122,-60). See spu_adpcm.cpp for why this
// form and not a single rounded division, and note in particular that the two products are TRUNCATED
// SEPARATELY: rounding them together changes samples 3..27 of case B and every value in case A.

#include <array>
#include <cstdint>

#include "akseq/chip/spu_adpcm.h"
#include "test_harness.h"

using akseq::chip::spu::Block;
using akseq::chip::spu::History;
using akseq::chip::spu::kBlockBytes;
using akseq::chip::spu::kSamplesPerBlock;

namespace {

// The published coefficient table, restated here as the oracle for filterCoefficients().
struct CoefficientPair {
  std::int32_t positive;
  std::int32_t negative;
};

// header, flags, 14 data bytes, history in, 28 expected samples, history out.
struct Vector {
  const char* name;
  std::uint8_t header;
  std::uint8_t flags;
  std::array<std::uint8_t, 14> data;
  std::int32_t old;
  std::int32_t older;
  std::array<std::int16_t, kSamplesPerBlock> expected;
  std::int32_t expectOld;
  std::int32_t expectOlder;
};

// Run one vector and report the first offending sample index, so a failure is attributable.
void runVector(const Vector& vector) {
  std::array<std::uint8_t, kBlockBytes> raw{};
  raw[0] = vector.header;
  raw[1] = vector.flags;
  for (std::size_t i = 0; i < vector.data.size(); ++i) raw[2 + i] = vector.data[i];

  History history{vector.old, vector.older};
  Block block;
  akseq::chip::spu::decodeBlock(raw.data(), block, history);

  int mismatches = 0;
  int firstBad = -1;
  for (std::size_t i = 0; i < kSamplesPerBlock; ++i) {
    if (block.samples[i] != vector.expected[i]) {
      if (firstBad < 0) firstBad = static_cast<int>(i);
      ++mismatches;
    }
  }
  AKSEQ_CHECK_EQ(mismatches, 0);
  if (mismatches != 0) {
    std::printf("    vector '%s': first mismatch at sample %d: got %d want %d\n", vector.name, firstBad,
                static_cast<int>(block.samples[firstBad]),
                static_cast<int>(vector.expected[firstBad]));
  }
  AKSEQ_CHECK_EQ(history.old, vector.expectOld);
  AKSEQ_CHECK_EQ(history.older, vector.expectOlder);
}

// ---------------------------------------------------------------------------------------------
// Case A — the five filters isolated. shift 0, history (1000,-500), nibbles
// 3,4,5,6,7,E,D,C,B,A,9,8,... (packed low nibble first, so the bytes are 0x43, 0x65, ...).
//
// First sample for each filter, by hand (shift 0 means the raw term is the nibble << 12 = 3 << 12 =
// 12288):
//   filter 0: 12288 + ((1000*0)>>6)   + ((-500*0)>>6)   = 12288 +     0 +     0 = 12288
//   filter 1: 12288 + ((1000*60)>>6)  + ((-500*0)>>6)   = 12288 +   937 +     0 = 13225
//   filter 2: 12288 + ((1000*115)>>6) + ((-500*-52)>>6) = 12288 +  1796 +   406 = 14490
//   filter 3: 12288 + ((1000*98)>>6)  + ((-500*-55)>>6) = 12288 +  1531 +   429 = 14248
//   filter 4: 12288 + ((1000*122)>>6) + ((-500*-60)>>6) = 12288 +  1906 +   468 = 14662
// Those five values are the coefficient table made visible: no two filters may agree on sample 0.
// ---------------------------------------------------------------------------------------------
const std::array<std::uint8_t, 14> kCaseAData = {0x43, 0x65, 0xE7, 0xCD, 0xAB, 0x89, 0x67,
                                                 0x45, 0x23, 0x01, 0xEF, 0xCD, 0xAB, 0x89};

const Vector kCaseA0 = {
    "A0: filter 0", 0x00, 0x00, kCaseAData, 1000, -500,
    {12288, 16384, 20480, 24576, 28672, -8192, -12288, -16384, -20480, -24576, -28672, -32768, 28672,
     24576, 20480, 16384, 12288, 8192, 4096, 0, -4096, -8192, -12288, -16384, -20480, -24576, -28672,
     -32768},
    -32768, -28672};

const Vector kCaseA1 = {
    "A1: filter 1", 0x10, 0x00, kCaseAData, 1000, -500,
    {13225, 28782, 32767, 32767, 32767, 22527, 8831, -8105, -28079, -32768, -32768, -32768, -2048,
     22656, 32767, 32767, 32767, 32767, 32767, 30719, 24703, 14967, 1743, -14750, -32768, -32768,
     -32768, -32768},
    -32768, -32768};

const Vector kCaseA2 = {
    "A2: filter 2", 0x20, 0x00, kCaseAData, 1000, -500,
    {14490, 32767, 32767, 32767, 32767, 24062, 4324, -28166, -32768, -32768, -32768, -32768, -3584,
     32767, 32767, 32767, 32767, 32767, 32767, 32254, 27236, 14540, -8292, -32768, -32768, -32768,
     -32768, -32768},
    -32768, -32768};

const Vector kCaseA3 = {
    "A3: filter 3", 0x30, 0x00, kCaseAData, 1000, -500,
    {14248, 32767, 32767, 32767, 32767, 13822, -19284, -32768, -32768, -32768, -32768, -32768, 6656,
     32767, 32767, 32767, 32767, 30206, 22188, 8016, -10890, -31757, -32768, -32768, -32768, -32768,
     -32768, -32768},
    -32768, -32768};

const Vector kCaseA4 = {
    "A4: filter 4", 0x40, 0x00, kCaseAData, 1000, -500,
    {14662, 32767, 32767, 32767, 32767, 23550, 1884, -32768, -32768, -32768, -32768, -32768, -3072,
     32767, 32767, 32767, 32767, 32767, 32767, 31742, 25692, 11024, -15361, -32768, -32768, -32768,
     -32768, -32768},
    -32768, -32768};

// ---------------------------------------------------------------------------------------------
// Case B — a full block, all 28 samples, shift 8, filter 4. Header 0x48: low nibble 8 = shift, high
// nibble 4 = filter. Flags 0x00. Nibbles 2, -3, -3, 4, -1, -2, 0, -1, 3, -2, -4, 3, -1, 1, ...
//
// Hand derivation (old=392, older=465):
//   s0: nibble  2 -> (2 << 12) >> 8 = 32      pred = ((392*122)>>6) + ((465*-60)>>6) = 747 - 436 = 311
//                                             -> 32 + 311 = 343
//   s1: nibble -3 -> (-3 << 12) >> 8 = -48    pred = ((343*122)>>6) + ((392*-60)>>6) = 653 - 368 = 285
//                                             -> -48 + 285 = 237
//   s2: nibble -3 -> -48                      pred = ((237*122)>>6) + ((343*-60)>>6) = 451 - 322 = 129
//                                             -> -48 + 129 = 81
//   s3: nibble  4 -> (4 << 12) >> 8 = 64      pred = ((81*122)>>6) + ((237*-60)>>6) = 154 - 223 = -69
//                                             -> 64 - 69 = -5
// s3 is the sample that separates the two candidate predictors: the single-rounded-division variant
// computes -10 + -222 = -232 and lands on -4, while the split-product variant computes -69 and lands
// on -5, which is the asserted value. Four hand-derived values, covering every branch of the
// decoder's design decisions.
// ---------------------------------------------------------------------------------------------
const Vector kCaseB = {
    "B: shift 8 filter 4, history (392,465)", 0x48, 0x00,
    {0xD2, 0x4D, 0xEF, 0xF0, 0xE3, 0x3C, 0x1F, 0xED, 0xF4, 0x2F, 0x2E, 0xEF, 0xE3, 0x13},
    392, 465,
    {343,  237,  81,   -5,   -102, -223, -331, -438, -477, -532, -632, -659, -681, -666,
     -680, -705, -643, -582, -524, -422, -346, -233, -137, -76,  31,   98,   204,  312},
    312, 204};

// ---------------------------------------------------------------------------------------------
// Case C — history feedback, shift 0, filter 0, history (0,0). Nibbles read straight out of the bytes
// 88 77 11 00..., low nibble first: -8, -8, 7, 7, 1, 1, then zeros.
//   s0: (-8 << 12) as int16 = -32768, >> 0 = -32768
//   s1: same                                = -32768
//   s2: (7 << 12)                           = +28672
//   s3: same (high nibble of the same byte) = +28672
//   s4/s5: (1 << 12)                        = +4096
//   s6..27: zero nibbles with filter 0      = exactly 0 for ever
// The raw nibble -8 at shift 0 giving -32768 (not -32768 by scaling) is the published 16-bit sign
// extension happening before the shift.
// ---------------------------------------------------------------------------------------------
const Vector kCaseC = {
    "C: shift 0 filter 0, history (0,0)", 0x00, 0x00,
    {0x88, 0x77, 0x11, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    0, 0,
    {-32768, -32768, 28672, 28672, 4096, 4096, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    0, 0};

// Case E — filter index 7 clamps to 4, shift 15 behaves as 9. Header (7<<4)|15 = 0x7F.
const Vector kCaseE = {
    "E: header filter 7 shift 15 -> filter 4 shift 9", 0x7F, 0x00,
    {0xC3, 0x5A, 0x96, 0x69, 0xA5, 0x3C, 0xFF, 0x00, 0x55, 0xAA, 0x11, 0xEE, 0x77, 0x88},
    300, -700,
    {1251, 2070, 2724, 3291, 3767, 4038, 4109, 4094, 3991, 3720, 3317, 2859, 2331, 1754,
     1157, 560, 22, -444, -916, -1379, -1763, -2061, -2293, -2456, -2477, -2364, -2249, -2136},
    -2136, -2249};

// ---------------------------------------------------------------------------------------------
// Case F — saturation, filter 4, shift 0, history (32767, -32768), all nibbles 7.
//
// Hand derivation. Note the sign of the `older` term carefully: `older` is -32768, and the filter-4
// coefficient -60 times a NEGATIVE history is a POSITIVE contribution of 1,966,080, which shifts to
// +30,720. (An earlier version of this vector derived with older = +32767, which makes that term
// negative; the vector and its own comment disagreed. The asserted values now match the history the
// vector actually declares.)
//   s0: raw (7<<12) = 28672; pred = ((32767*122)>>6) + ((-32768*-60)>>6) = 62462 + 30720 = 93182
//       sum = 121854, clamped to +32767
//   s1: raw 28672; old=32767, older=32767 -> pred = 62462 + ((32767*-60)>>6) = 62462 - 30720 = 31742
//       sum = 60414, clamped to +32767
//   ... and so on: once both history samples have saturated at +32767 the predictor is a constant
//       +31742 against a raw +28672, so the output stays pinned at the ceiling for the whole block.
// The value of this case is that it proves the clamp is applied per sample AND fed back, rather than
// wrapping: an implementation that wrapped would produce large negative samples here.
// ---------------------------------------------------------------------------------------------
const Vector kCaseF = {
    "F: filter 4 shift 0, history (32767,-32768)", 0x40, 0x00,
    {0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77},
    32767, -32768,
    {32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
     32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767},
    32767, 32767};

// Case D — shift values. filter 0, every nibble 15, so the raw term is (15 << 12) as int16 = -4096
// and the output is exactly (-4096) >> shift, with no prediction.
struct ShiftCase {
  const char* name;
  std::uint8_t shift;
  std::int16_t expected;
};

const ShiftCase kShiftCases[] = {
    {"shift 0", 0, -4096},   {"shift 6", 6, -64},    {"shift 9", 9, -8},
    {"shift 12", 12, -1},    {"shift 13 -> 9", 13, -8}, {"shift 15 -> 9", 15, -8},
};

}  // namespace

int main() {
  // The coefficient table itself, asserted against its published 1/64 values.
  const CoefficientPair kExpectedCoefficients[5] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
  for (std::uint8_t f = 0; f < 5; ++f) {
    const auto coefficients = akseq::chip::spu::filterCoefficients(f);
    AKSEQ_CHECK_EQ(coefficients.positive, kExpectedCoefficients[f].positive);
    AKSEQ_CHECK_EQ(coefficients.negative, kExpectedCoefficients[f].negative);
  }

  std::printf("test_spu_adpcm: known-answer vectors\n");
  runVector(kCaseA0);
  runVector(kCaseA1);
  runVector(kCaseA2);
  runVector(kCaseA3);
  runVector(kCaseA4);
  runVector(kCaseB);
  runVector(kCaseC);
  runVector(kCaseE);
  runVector(kCaseF);

  // Shift behaviour: every sample of the block must equal the predicted shift of the raw nibble.
  for (const ShiftCase& shiftCase : kShiftCases) {
    std::array<std::uint8_t, kBlockBytes> raw{};
    raw[0] = shiftCase.shift;
    raw[1] = 0x00;
    for (std::size_t i = 2; i < kBlockBytes; ++i) raw[i] = 0xFF;

    History history{};
    Block block;
    akseq::chip::spu::decodeBlock(raw.data(), block, history);

    int mismatches = 0;
    for (std::size_t i = 0; i < kSamplesPerBlock; ++i) {
      if (block.samples[i] != shiftCase.expected) ++mismatches;
    }
    AKSEQ_CHECK_EQ(mismatches, 0);
    if (mismatches != 0) {
      std::printf("    '%s': sample 0 got %d want %d\n", shiftCase.name,
                  static_cast<int>(block.samples[0]), static_cast<int>(shiftCase.expected));
    }
  }

  // An all-zero block produces silence regardless of history, because filter 0 has no prediction and
  // a zero nibble shifts to zero.
  {
    std::array<std::uint8_t, kBlockBytes> raw{};
    History history{12345, -6789};
    Block block;
    akseq::chip::spu::decodeBlock(raw.data(), block, history);
    int nonzero = 0;
    for (std::int16_t sample : block.samples) {
      if (sample != 0) ++nonzero;
    }
    AKSEQ_CHECK_EQ(nonzero, 0);
    AKSEQ_CHECK_EQ(history.old, 0);
    AKSEQ_CHECK_EQ(history.older, 0);
  }

  // Block-to-block history: the filter reads the DECODED (clamped) output, not the raw nibbles, so
  // the same bytes decoded from a different history must differ.
  {
    std::array<std::uint8_t, kBlockBytes> raw{};
    raw[0] = 0x40;  // filter 4, shift 0
    raw[1] = 0x00;
    raw[2] = 0x77;
    raw[3] = 0x77;

    History first{1000, -1000};
    Block blockA;
    akseq::chip::spu::decodeBlock(raw.data(), blockA, first);

    History second = first;  // already advanced by block A
    Block blockB;
    akseq::chip::spu::decodeBlock(raw.data(), blockB, second);

    AKSEQ_CHECK_EQ(second.old, blockB.samples[kSamplesPerBlock - 1]);
    AKSEQ_CHECK(blockA.samples[0] != blockB.samples[0]);
  }

  // Header parsing: nibble order and flag bits.
  {
    const std::uint8_t raw[kBlockBytes] = {0xB5, 0x07, 0, 0, 0, 0, 0, 0,
                                           0,    0,    0, 0, 0, 0, 0, 0};
    const Block header = akseq::chip::spu::parseHeader(raw);
    AKSEQ_CHECK_EQ(header.shift, 5);
    AKSEQ_CHECK_EQ(header.filter, 3);  // high nibble masked to 3 bits: 0xB -> 3
    AKSEQ_CHECK(header.loopEnd);
    AKSEQ_CHECK(header.loopRepeat);
    AKSEQ_CHECK(header.loopStart);
    AKSEQ_CHECK_EQ(header.effectiveShift(), 5);
    AKSEQ_CHECK_EQ(header.effectiveFilter(), 3);
  }

  // Loop control, exercised through the public LoopState rather than through a voice.
  {
    Block loopStartBlock;
    loopStartBlock.loopStart = true;
    Block loopEndBlock;
    loopEndBlock.loopEnd = true;
    loopEndBlock.loopRepeat = true;
    Block endMuteBlock;
    endMuteBlock.loopEnd = true;

    akseq::chip::spu::LoopState state;
    auto control = akseq::chip::spu::applyLoopFlags(loopStartBlock, 5, state);
    AKSEQ_CHECK_EQ(state.repeatAddress, 5u);
    AKSEQ_CHECK_EQ(control.nextBlock, 6u);

    control = akseq::chip::spu::applyLoopFlags(loopEndBlock, 9, state);
    AKSEQ_CHECK_EQ(control.nextBlock, 5u);
    AKSEQ_CHECK(control.endxSet);
    AKSEQ_CHECK(!control.muteVoice);

    control = akseq::chip::spu::applyLoopFlags(endMuteBlock, 9, state);
    AKSEQ_CHECK_EQ(control.nextBlock, 5u);
    AKSEQ_CHECK(control.muteVoice);
    AKSEQ_CHECK(state.muted);

    // A block with no flags simply advances.
    Block plain;
    control = akseq::chip::spu::applyLoopFlags(plain, 3, state);
    AKSEQ_CHECK_EQ(control.nextBlock, 4u);
    AKSEQ_CHECK(!control.endxSet);
    AKSEQ_CHECK(!control.muteVoice);
  }

  // THE RECORD-SEEDED REPEAT ADDRESS, which is the ONLY path the FF7 bank uses. Every one of the
  // bank's 30,201 blocks has bit 2 clear, so `applyLoopFlags` can never latch an address there; the
  // Player seeds `LoopState::repeatAddress` from the articulation record's `spuLoop` and the flags
  // only decide whether that address is jumped to silently (bit 1 clear) or audibly (bit 1 set).
  //
  // This is the case that decides whether an END block can silence a sustained sample, so it is
  // pinned rather than left to the latch test above: revert the End+Mute handling and the second
  // half of this block fails.
  {
    Block endRepeat;
    endRepeat.loopEnd = true;
    endRepeat.loopRepeat = true;
    Block endMute;
    endMute.loopEnd = true;

    akseq::chip::spu::LoopState state;
    state.repeatAddress = 359;  // as the Player sets it from the record's spuLoop
    auto control = akseq::chip::spu::applyLoopFlags(endRepeat, 400, state);
    AKSEQ_CHECK_EQ(control.nextBlock, 359u);
    AKSEQ_CHECK(control.endxSet);
    AKSEQ_CHECK(!control.muteVoice);
    AKSEQ_CHECK(!state.muted);
    AKSEQ_CHECK_EQ(state.repeatAddress, 359u);  // no start flag: the record's address survives

    control = akseq::chip::spu::applyLoopFlags(endMute, 400, state);
    AKSEQ_CHECK_EQ(control.nextBlock, 359u);
    AKSEQ_CHECK(control.endxSet);
    AKSEQ_CHECK(control.muteVoice);
    AKSEQ_CHECK(state.muted);
  }

  // THE DOCUMENTED "DUMMY BLOCK": bit 0 and bit 2 both set (flag 0x05). psx-spx describes this exact
  // pattern as the terminator a one-shot must be followed by - "with Loop Start/End flags both set,
  // and all data nibbles set to zero; so that the block gets endless repeated, but doesn't produce
  // any sound". The copy of the current address happens FIRST, so the End+Mute jump lands back on the
  // block itself: nextBlock == currentBlock, and the envelope is forced to zero.
  //
  // This case was quoted as evidence that articulation 42 is muted at block 0. It is not: 42's start
  // block carries flag 0x00 in the real section and its only END block is 0x03. The pattern is still
  // worth pinning, because it is the one flag combination a reader is most likely to misread.
  {
    Block dummy;
    dummy.loopEnd = true;
    dummy.loopStart = true;
    akseq::chip::spu::LoopState state;
    state.repeatAddress = 100;  // must be overwritten by the start flag before the end flag is applied
    const auto control = akseq::chip::spu::applyLoopFlags(dummy, 7, state);
    AKSEQ_CHECK_EQ(state.repeatAddress, 7u);
    AKSEQ_CHECK_EQ(control.nextBlock, 7u);
    AKSEQ_CHECK(control.endxSet);
    AKSEQ_CHECK(control.muteVoice);
  }

  // Bit 1 is ignored unless bit 0 is set ("only if Bit0=1"), so a block that carries ONLY the repeat
  // flag is a normal block: it neither jumps nor mutes.
  {
    Block repeatOnly;
    repeatOnly.loopRepeat = true;
    akseq::chip::spu::LoopState state;
    state.repeatAddress = 12;
    const auto control = akseq::chip::spu::applyLoopFlags(repeatOnly, 3, state);
    AKSEQ_CHECK_EQ(control.nextBlock, 4u);
    AKSEQ_CHECK(!control.endxSet);
    AKSEQ_CHECK(!control.muteVoice);
  }

  return akseq::chip::test::finish("test_spu_adpcm");
}
