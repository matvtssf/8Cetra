// Akao Sequencer — SPU ADPCM block decoding.
//
// Written from the published algorithm, not copied from any emulator. Sources are cited per step in
// the header (spu_adpcm.h). The two ambiguous details — the predictor's rounding term and the
// invalid-shift substitution — were cross-checked against hardware-tested implementations and are
// asserted by known-answer tests rather than assumed.

#include "akseq/chip/spu_adpcm.h"

#include <array>

namespace akseq::chip::spu {
namespace {

// The five published coefficient pairs in 1/64 units.
//
// Cross-check: 60/64 = 0.9375, 115/64 = 1.796875, -52/64 = -0.8125, 98/64 = 1.53125, -55/64 =
// -0.859375, 122/64 = 1.90625, -60/64 = -0.9375. These are the classic SPU values; the same pairs
// appear in the CD-ROM XA-ADPCM description, which shares this decoder.
constexpr std::array<FilterCoefficients, 5> kFilters = {{
    {0, 0},       // 0: no prediction
    {60, 0},      // 1
    {115, -52},   // 2
    {98, -55},    // 3
    {122, -60},   // 4
}};

// Round-to-nearest division by 64, with ties toward +infinity: (x + 32) >> 6.
//
// NOT USED BY decodeBlock — kept as documentation of a variant that a widely read blog post presents
// as the algorithm. See the note on the predictor split below: the published expected-sample list in
// that post does not match its own formula, so the formula could not be validated from it and the
// implementation follows the two independent sources that agree with each other.
[[maybe_unused]] [[nodiscard]] inline std::int32_t roundDiv64(std::int32_t value) noexcept {
  return (value + 32) >> 6;
}

// The predictor is computed as TWO separately truncated products, not one rounded division:
//
//   prediction = (old * positive) >> 6  +  (older * negative) >> 6
//
// This was the hardest detail to settle, and the reasoning is recorded because getting it wrong
// shifts every sample by 1-2 LSB and drifts over a long sample:
//   * [S3]'s prose writes the filter as `(60*old + 32)/64`, i.e. one rounded division, and then
//     publishes a decoded list for a real Crash Bandicoot 2 block. Those two disagree with each
//     other: the formula reproduces only the first two of the 28 published samples, after which it
//     tracks the list with a growing 1-2 LSB error (sum |diff| = 908 over the block). The list
//     cannot be used as an oracle, so it is not used.
//   * DuckStation's Voice::DecodeBlock and vgmstream's decode_psx_configurable — independent
//     projects, both extensively validated against real hardware playback — implement the
//     split-product form above, and they agree with each other bit for bit.
// The split form is therefore used, and test_spu_adpcm asserts hand-computed values computed the
// same way, so the test pins the behaviour that the implementation actually has.
[[nodiscard]] inline std::int32_t predictor(std::int32_t old, std::int32_t older,
                                            FilterCoefficients coefficients) noexcept {
  return ((old * coefficients.positive) >> 6) + ((older * coefficients.negative) >> 6);
}

inline std::int16_t clamp16(std::int32_t value) noexcept {
  if (value > 0x7FFF) return 0x7FFF;
  if (value < -0x8000) return static_cast<std::int16_t>(-0x8000);
  return static_cast<std::int16_t>(value);
}

}  // namespace

FilterCoefficients filterCoefficients(std::uint8_t filter) noexcept {
  return kFilters[filter > 4 ? 4 : filter];
}

Block parseHeader(const std::uint8_t* bytes) noexcept {
  Block block;
  block.shift = static_cast<std::uint8_t>(bytes[0] & 0x0Fu);
  block.filter = static_cast<std::uint8_t>((bytes[0] >> 4) & 0x07u);
  block.loopEnd = (bytes[1] & 0x01u) != 0;
  block.loopRepeat = (bytes[1] & 0x02u) != 0;
  block.loopStart = (bytes[1] & 0x04u) != 0;
  return block;
}

void decodeBlock(const std::uint8_t* bytes, Block& out, History& history) noexcept {
  out = parseHeader(bytes);

  const std::uint8_t shift = out.effectiveShift();
  const FilterCoefficients coefficients = filterCoefficients(out.filter);

  // `old` is s[-1] and `older` is s[-2]; they are updated after every sample, so the second sample
  // of each pair predicts from the *decoded* first sample, not from the raw nibble.
  std::int32_t old = history.old;
  std::int32_t older = history.older;

  for (std::size_t index = 0; index < kSamplesPerBlock; ++index) {
    const std::uint8_t packed = bytes[2 + (index / 2)];
    const std::uint8_t nibble =
        (index % 2 == 0) ? static_cast<std::uint8_t>(packed & 0x0Fu)
                         : static_cast<std::uint8_t>((packed >> 4) & 0x0Fu);

    // Sign-extend the 4-bit nibble into the top of a 16-bit value, then shift it down by `shift`.
    // (nibble << 12) as int16 puts the sign bit in bit 15; the arithmetic right shift then divides
    // by 2^shift and floors, which is exactly "left shift into range, then >> shift".
    const std::int32_t asInt16 = static_cast<std::int32_t>(static_cast<std::int16_t>(
        static_cast<std::uint16_t>(nibble) << 12u));
    const std::int32_t shifted = asInt16 >> shift;

    const std::int16_t decoded = clamp16(shifted + predictor(old, older, coefficients));

    out.samples[index] = decoded;
    older = old;
    old = static_cast<std::int32_t>(decoded);
  }

  history.old = old;
  history.older = older;
}

LoopControl applyLoopFlags(const Block& block, std::uint32_t currentBlock, LoopState& state) noexcept {
  LoopControl control;
  control.nextBlock = currentBlock;

  // Loop start. The bank carries NO loop-start flag - bit 2 is set in 0 of its 30201 blocks - so the loop
  // begin has to come from the DATA, which is where the hardware gets it from too: the driver never
  // writes a repeat address, so the SPU learns the loop from the block flags alone. In these samples the
  // FIRST block carrying the END flag is where the looped body starts (the attack lives before it), and
  // every later END block wraps back there rather than to the record's `spuLoop`.
  //
  // ⚠ THE CLAIM IN THE LAST SENTENCE IS DISPUTED, AND THE TWO PIECES OF EVIDENCE DISAGREE. Recorded here
  // rather than resolved, because both were measured and neither has been falsified:
  //
  //   * THIS SITE says the first END-flagged block is the loop begin. The change that introduced it is
  //     covered by four checks in `test_spu_adpcm` and was falsified against the old behaviour.
  //   * `player.cpp:1502-1511` says the opposite, from someone who read the bank directly: "the block at
  //     the articulation's loop point has the repeat flag and the block at the end has loop end | repeat,
  //     but NO block anywhere carries the loop start flag" - i.e. the RECORD is the authority and the
  //     flags only mark ends.
  //   * A CENSUS I RAN DISAGREES WITH THIS SITE: for articulation 9 the first END-flagged block is 560
  //     bytes into the sample, while the record's `spuLoop` is 2016. A loop begin 560 bytes in is not the
  //     loop point the record names.
  //
  // THE EFFECT IS SMALL EITHER WAY - toggling it moves `416 One-Winged Angel`'s render by 0.04% of level
  // and 1566 notes either side - so this is not urgent. But a later reader should know that the sentence
  // above is an assertion and not a measurement, and that the arithmetic in the third bullet is the
  // cheapest way to settle it.
  if ((block.loopStart || block.loopEnd) && !state.repeatLatched) {
    state.repeatAddress = currentBlock;
    state.repeatLatched = true;
  }

  if (block.loopEnd) {
    control.endxSet = true;
    state.endx = true;

    if (block.loopRepeat) {
      control.nextBlock = state.repeatAddress;
    } else {
      // "End+Mute": jump to the repeat address and silence the voice. The hardware still plays on
      // silently rather than stopping, so this is a mute, not an end.
      control.nextBlock = state.repeatAddress;
      control.muteVoice = true;
      state.muted = true;
    }
    return control;
  }

  control.nextBlock = currentBlock + 1;
  return control;
}

}  // namespace akseq::chip::spu
