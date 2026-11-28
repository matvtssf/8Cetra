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

  [[nodiscard]] std::size_t expectedCoefficients() const noexcept;  // 8*order*predictors, 0 if impossible
  [[nodiscard]] bool valid() const noexcept;  // order 1..8, predictors >= 1, coefficient count exact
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

// Frame geometry (docs/166 §8.2): both codecs decode 16 samples per frame; only the packed size differs.
inline constexpr std::size_t kVadpcmFrameSamples = 16;

// 9 for the 4-bit codec, 5 for the 2-bit one; 0 for a value that is not a codec (decodeVadpcm refuses it
// with UnsupportedValue rather than guessing a frame size).
[[nodiscard]] constexpr std::size_t vadpcmFrameBytes(VadpcmFormat format) noexcept {
  switch (format) {
    case VadpcmFormat::Adpcm4Bit: return 9;
    case VadpcmFormat::Adpcm2Bit: return 5;
  }
  return 0;
}

struct VadpcmDecodeOptions {
  VadpcmFormat format = VadpcmFormat::Adpcm4Bit;
  // Resume-at-loop path. When true and `loop->hasState` and the loop is active (count != 0), the predictor
  // history is seeded with `loop->state` for the frame AFTER the one containing `loop->start` — the frame at
  // which the hardware continues after a loop restart (docs/166 §8.4: "seeking to a loop point means
  // decoding one frame from the loop's stored state"; docs/165 §11.4 measured the stored state to be the
  // decoded samples of the frame that CONTAINS start, so the state is the predictor history the frame after
  // it needs). On data that obeys that measured law the seeded decode is bit-identical to the linear decode;
  // a state that does not obey it only changes samples from the seed frame onward. The frame containing
  // start is still the linear decode of the sample's first play-through. See the [?] note on decodeVadpcm.
  bool useLoopState = true;
  std::uint32_t maxSamples = 4u * 1024u * 1024u;  // a malformed book/length cannot exhaust memory
  // A FRAME'S PREDICTOR PAGE PAST THE BOOK. The hardware indexes the book without a bounds check, so a page that
  // is not < `book.predictors` reads whatever follows the coefficients. MEASURED: GoldenEye 007's two SDK bank
  // files carry < 1% such frames, and refusing them costs the song its whole bank - so the SDK family asks for
  // the page to be CLAMPED into the last predictor (what an in-range index at the same scale sounds like) and the
  // count is reported. Every other family keeps the refusal, which is what found real corpus anomalies.
  bool clampPredictorPage = false;
};

// A decoded sample: PCM16 at the sample's own rate, with the loop point in output samples (-1 one-shot).
struct VadpcmPcm {
  std::vector<std::int16_t> pcm;
  std::int64_t loopStart = -1;
  double snrDb = 0.0;  // 0 = not measured; the bank builder measures the PSX re-encode step instead
};

// Decode a whole sample. `bytes` is the sample's payload (frame stream, header byte first); the frame count
// follows from the payload length and the format. On success `pcm` has one entry per decoded sample.
//
// Loop metadata: `loopStart` is `loop->start` when the loop is active (count != 0) and -1 when the sample is
// one-shot (count == 0, docs/166 §8.5); `loop->count` itself is playback metadata and is not copied. An
// active loop is validated: start must be before end and end must be inside the decoded samples.
//
// Refusals are total and named (docs/166 §8.2, docs/168 §168.5 acceptance 3):
//   UnsupportedValue  unknown codec value; decoded length over options.maxSamples
//   CorruptHeader     malformed book (order/predictors/coefficient count); payload not a whole number of
//                     frames; frame predictor page not below book.predictors; invalid active loop
//   TooSmall          payload shorter than one frame
//
// [?] The two format docs state the loop state slightly differently. docs/165 §11.4 MEASURED that the stored
// `AdpcmLoop.state[16]` is the decoded output of the 16-sample frame that CONTAINS loop.start (135/135
// samples, exact); docs/166 §8.4 says it is "the previous frame's final state" (which would be the frame
// before it). RESOLVED (Lead, 2026-11-08): the measurement outranks the docs/166 §8.4 prose, and docs/166
// §8.4 will carry a dated correction at its next docs touch rather than this decoder changing. So the
// decoder implements the measured law: the state is taken as the predictor history of the frame after the
// one containing start (options.useLoopState). The RSP seam accounting (whether the primed
// samples are re-output) stays [?] in docs/165 §11.4; this decoder never re-outputs them, it always decodes
// the payload's frames in order, so a valid state is a no-op and a stale one cannot corrupt the prefix.
//
// The implementation allocates the output vector and one expanded book page matrix; nothing per frame.
[[nodiscard]] Result<VadpcmPcm> decodeVadpcm(std::span<const std::uint8_t> bytes, const VadpcmBook& book,
                                             const VadpcmLoop* loop, const VadpcmDecodeOptions& options);

// One 16-sample frame decoded from an explicit predictor history: the seek primitive behind the resume-at-
// loop path (docs/166 §8.4 `vdecodeframe`). `history[i]` is what the previous frame of the stream decoded to
// (unclamped s32 state; for the resume-at-loop path pass VadpcmLoop::state widened to s32 — docs/165
// §11.4). `frame` must be exactly vadpcmFrameBytes(format) bytes. Output samples are saturated to int16 via
// `clamp_bits(.,16)`; the unclamped state is not returned.
//
// Refusals: UnsupportedValue for an unknown codec; TooSmall / CorruptHeader when `frame` is shorter / longer
// than one frame; CorruptHeader for a malformed book or a frame predictor page out of range.
[[nodiscard]] Result<std::array<std::int16_t, kVadpcmFrameSamples>> decodeVadpcmFrame(
    std::span<const std::uint8_t> frame, const VadpcmBook& book, VadpcmFormat format,
    std::array<std::int32_t, kVadpcmFrameSamples> history);

}  // namespace akseq::codec::n64
