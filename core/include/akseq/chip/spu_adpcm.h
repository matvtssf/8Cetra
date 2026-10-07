// Akao Sequencer — PlayStation SPU ADPCM block decoding.
//
// An SPU sample is a sequence of 16-byte blocks; each block decompresses to 28 signed 16-bit PCM
// samples. The decoder is a pure function of (block, previous two output samples), so it needs no
// emulator, no memory map and no fixtures — which is what makes it testable from synthetic input.
//
// Sources for the algorithm (all read during M6; see docs/02-formats §2.7 for the reference list):
//   [S1] nocash, "PSXSPX — SPU ADPCM Samples", https://problemkaputt.de/psxspx-spu-adpcm-samples.htm
//   [S2] nocash, "PSXSPX — CDROM XA Audio ADPCM Compression" (same decode algorithm as SPU-ADPCM)
//   [S3] jsgroth, "PlayStation: The SPU, Part 1 — ADPCM", https://jsgroth.dev/blog/posts/ps1-spu-part-1/
//   [S4] DuckStation, src/core/spu.cpp, Voice::DecodeBlock (a widely used, hardware-tested
//        implementation used here only to cross-check two details the prose leaves ambiguous:
//        the rounding term and the shift-invalid behaviour).
//
// Licensing note: this header and its .cpp are written from the published algorithm; no
// third-party source was copied. See the file header of spu_adpcm.cpp.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace akseq::chip::spu {

// One compressed ADPCM block: 16 bytes -> 28 samples.
inline constexpr std::size_t kBlockBytes = 16;
inline constexpr std::size_t kSamplesPerBlock = 28;

// The two decoded samples that precede the block. The filter prediction reads them and the decoder
// writes them back, so they carry across block boundaries for as long as a voice plays.
struct History {
  std::int32_t old = 0;    // sample immediately before the block (s[-1])
  std::int32_t older = 0;  // the one before that (s[-2])
};

// The decoded form of one block: the shift/filter header, the 28 samples, and the loop flags.
struct Block {
  // Shift 0..15 as read from the header. Values 13..15 are invalid on hardware and behave as 9;
  // effectiveShift() performs that substitution (S3, S4 — stated identically by both).
  std::uint8_t shift = 0;
  // Filter 0..15 as read from the header. Only 0..4 are defined; larger values are clamped to 4
  // (S3). The hardware likely ignores high bits, but that is not established, so treat this as an
  // approximation for malformed input.
  std::uint8_t filter = 0;

  bool loopEnd = false;     // flags bit 0
  bool loopRepeat = false;  // flags bit 1
  bool loopStart = false;   // flags bit 2

  std::array<std::int16_t, kSamplesPerBlock> samples{};

  [[nodiscard]] std::uint8_t effectiveShift() const noexcept { return shift > 12 ? 9 : shift; }
  [[nodiscard]] std::uint8_t effectiveFilter() const noexcept {
    return filter > 4 ? 4 : filter;
  }
};

// The five published predictor coefficient pairs, in 1/64 units (S1, S2, S3):
//   filter 0:   0 * old +   0 * older   (no prediction)
//   filter 1:  60 * old +   0 * older
//   filter 2: 115 * old + -52 * older
//   filter 3:  98 * old + -55 * older
//   filter 4: 122 * old + -60 * older
// Exposed so a test can assert the table independently of the decoder that consumes it.
struct FilterCoefficients {
  std::int32_t positive;  // multiply the most recent sample
  std::int32_t negative;  // multiply the sample before that
};
[[nodiscard]] FilterCoefficients filterCoefficients(std::uint8_t filter) noexcept;

// Decode one 16-byte block into 28 samples, updating `history` in place.
//
// Two details the prose sources leave ambiguous, both resolved to the behaviour of hardware-tested
// emulators and asserted by test_spu_adpcm:
//   1. The predictor is rounded by adding 32 before the arithmetic right shift by 6, i.e. the
//      division is rounded to nearest, ties toward +infinity, NOT truncated (S3, S4). With
//      `old`/`older` negative and truncation used instead, the low bits of long samples drift.
//   2. The clamped 16-bit result — not the unclamped intermediate — becomes history for the next
//      sample (S3, S4). A block whose prediction overflows therefore saturates rather than wraps.
//
// Preconditions: `bytes` points at >= 16 readable bytes. The 16 bytes are not retained.
void decodeBlock(const std::uint8_t* bytes, Block& out, History& history) noexcept;

// Parse the header byte of a block: shift in the low nibble, filter (0..7) in the high nibble.
[[nodiscard]] Block parseHeader(const std::uint8_t* bytes) noexcept;

// Loop control, kept separate from decoding so it can be tested on its own and so a caller that
// only wants PCM can ignore it.
//
// Behaviour per [S1] ("Flag Bits") and [S3] ("Looping"):
//   * loop start: the hardware copies the current address into the repeat-address register.
//   * loop end:   after the flagged block has *played*, the current address jumps to the repeat
//                 address; ENDX is set.
//   * loop end with repeat clear ("End+Mute"): the voice is released immediately, its envelope set
//                 to zero, and it keeps "playing" silently from the repeat address.
// This object tracks the repeat address but does not own memory; the caller supplies addresses.
struct LoopState {
  std::uint32_t repeatAddress = 0;  // in 16-byte block units
  bool endx = false;                // "reached a loop end" flag, sticky per [S1]
  bool muted = false;               // set by End+Mute; the voice stays silent until re-keyed
  // True once a Loop-Start block has copied its own address into `repeatAddress`. The hardware does
  // this on EVERY start-flagged block, so a later start block overrides an earlier one; the caller's
  // record-derived seed is what stands when the data carries no start flag at all, which is the case
  // for all 30,201 blocks of the FF7 bank (measured; tests/spu_loop_flags.cpp asserts it).
  bool repeatLatched = false;
};

// Result of applying a block's flags after that block has finished playing.
struct LoopControl {
  std::uint32_t nextBlock = 0;  // in 16-byte block units, already advanced or looped back
  bool endxSet = false;         // this block set ENDX
  bool muteVoice = false;       // End+Mute: release the envelope and force it to zero
};

// Apply the loop flags of the block at `currentBlock` (16-byte units) to a voice's loop state.
// The returned `nextBlock` is where playback continues *after* this block.
[[nodiscard]] LoopControl applyLoopFlags(const Block& block, std::uint32_t currentBlock,
                                         LoopState& state) noexcept;

}  // namespace akseq::chip::spu
