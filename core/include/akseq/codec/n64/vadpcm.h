// Akao Sequencer — Nintendo 64 VADPCM: the sample codec, byte-exact.
//
// WHAT THIS IS. The N64's sample data is VADPCM ("vector ADPCM"): 4-bit samples packed in 9-byte frames of
// 16 samples (header byte = scale nibble + predictor page, then 8 data bytes; the 2-bit "small ADPCM"
// variant is 5-byte frames), decoded through a per-sample FIR predictor book. This is the ONLY genuinely
// new DSP in the N64 input family: everything after it reuses the tree's existing playback transcode —
// PCM16 → `play::resamplePcm` → `play::encodeSpuAdpcm` → one `play::AkaoArticulation` (docs/121 §3.8,
// docs/167 §167.5).
//
// THE LAW IS THE DECOMP'S REFERENCE DECODER, not a guess: zeldaret/oot `tools/audio/sampleconv/src/codec/
// vadpcm.c` (CC0) `vdecodeframe`/`expand_codebook`/`inner_product`, specified in docs/166 §8.2-§8.5. The
// acceptance vectors are synthetic, hand-built byte streams with exact int16 outputs (docs/166 §8.6 A-D);
// `tests/n64_vadpcm.cpp` additionally carries a literal slow reference decoder for the differential test
// that vector C cannot cover (it does not distinguish trunc from floor division).
//
// The decoder is total: a malformed book, a truncated frame or a short payload is a named Result error, never
// an over-read. This module is a pure function of its bytes (docs/83 §2).

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// The VADPCM predictor book. `coefficients` is 8*order*predictors int16 in the file's own order; the decoder
// expands a page into an 8x(order+8) FIR matrix (docs/166 §8.3, `expand_codebook`).
struct VadpcmBook {
  std::int32_t order = 0;       // 1..8 (the measured corpora use 1 and 2)
  std::int32_t predictors = 0;  // npredictors
  std::vector<std::int16_t> coefficients;

  [[nodiscard]] std::size_t expectedCoefficients() const noexcept;
  [[nodiscard]] bool valid() const noexcept;
};

// Loop/state metadata a sample carries. Positions are in decoded samples; `count == 0` means no loop and
// `count == -1` infinite (the file stores 0xFFFFFFFF). `state` is the predictor history needed to resume
// exactly at the loop (docs/166 §8.5; measured law in docs/165 §11.4).
struct VadpcmLoop {
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  std::int32_t count = 0;
  std::array<std::int16_t, 16> state{};
  bool hasState = false;
};

// 4-bit frames: 1 header + 8 data bytes = 16 samples; 2-bit: 1 header + 4 bytes = 16 samples.
enum class VadpcmFormat : std::uint8_t { Adpcm4Bit = 0, Adpcm2Bit = 1 };

struct VadpcmDecodeOptions {
  VadpcmFormat format = VadpcmFormat::Adpcm4Bit;
  bool useLoopState = true;  // seed the predictor history from `VadpcmLoop::state` at `start`
  std::uint32_t maxSamples = 4u * 1024u * 1024u;  // a malformed book/length cannot exhaust memory
};

// A decoded sample: PCM16 at the sample's own rate, with the loop point in output samples (-1 one-shot).
struct VadpcmPcm {
  std::vector<std::int16_t> pcm;
  std::int64_t loopStart = -1;
  double snrDb = 0.0;  // 0 = not measured; the bank builder measures the PSX re-encode step instead
};

// Decode a whole sample. `bytes` is the sample's payload (frame stream, header byte first); the frame count
// follows from the payload length and the format. On success `pcm` has one entry per decoded sample.
[[nodiscard]] Result<VadpcmPcm> decodeVadpcm(std::span<const std::uint8_t> bytes, const VadpcmBook& book,
                                             const VadpcmLoop* loop, const VadpcmDecodeOptions& options);

}  // namespace akseq::codec::n64
