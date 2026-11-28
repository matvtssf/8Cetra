// Akao Sequencer — N64 VADPCM decoder (implementation).
//
// WHAT THIS IS. A byte-exact, total port of the decomp's CC0 reference decoder
// (`zeldaret/oot tools/audio/sampleconv/src/codec/vadpcm.c`, functions `expand_codebook`, `inner_product`,
// `vdecodeframe`, `clamp_bits`), specified in docs/166 §8.2-§8.5 and independently written for SM64 in
// docs/165 §11.3. Nothing here is a guess: every arithmetic step is the reference's, and
// `tests/n64_vadpcm.cpp` pins it against the docs/166 §8.6 vectors A-D, the docs/165 §11.5 vector, and a
// literal slow reference decoder over seeded random data.
//
// THE FOUR STEPS, in the format's own terms (docs/166 §8.2-§8.4):
//   1. Frame header: `scale = 1 << high_nibble`, `predictor_page = low_nibble` (page < book.predictors).
//   2. Unpack 16 codes (4-bit: 8 bytes, high nibble first; 2-bit: 4 bytes, four codes each, top bits first),
//      sign-extend (>= 8 -> -16 / >= 2 -> -4), multiply by the scale.
//   3. Expand the book page into the 8 x (order+8) FIR matrix (one 1.0 qs4.11 tap + shifted copies).
//   4. Decode in two passes of 8 samples; each output uses `order+i` taps and the C division-toward-zero
//      corrected to FLOOR when the remainder is negative. State is the s32 working array; the stored PCM is
//      `clamp_bits(state, 16)`.
//
// THE LOOP STATE. See the [?] note in the header: docs/165 §11.4 MEASURED the stored state to be the decoded
// output of the frame that contains `loop.start`, so the resume path seeds the predictor history at the frame
// AFTER that one. The payload is always decoded in order, so a state that matches the measured law is a
// no-op (the seeded frame decodes identically) and a stale one can only affect samples from the seed frame
// on — never the prefix.

#include "akseq/codec/n64/vadpcm.h"

#include <algorithm>
#include <limits>
#include <string>
#include <utility>

namespace akseq::codec::n64 {
namespace {

// The frame header's predictor page is a 4-bit nibble: pages 16.. are unreachable however large the book is.
constexpr std::size_t kAddressablePredictorPages = 16;

// docs/166 §8.4: `clamp_bits(x, 16)` saturates to [-2^15, 2^15-1].
constexpr std::int32_t kPcmClampLimit = 1 << 15;

// docs/166 §8.4 inner_product: the sum is divided by 2^11 (1.0 in qs4.11 fixed point), rounding down.
constexpr std::int64_t kInnerProductShift = 1 << 11;

template <class T>
Result<T> makeError(Code code, std::string detail, std::uint64_t offset) {
  Result<T> result;
  result.error.code = code;
  result.error.detail = std::move(detail);
  result.error.offset = offset;
  return result;
}

Error validateBook(const VadpcmBook& book) {
  if (book.order < 1 || book.order > 8) {
    return Error{Code::CorruptHeader,
                 "vadpcm book: order " + std::to_string(book.order) + " is outside 1..8", 0};
  }
  if (book.predictors < 1) {
    return Error{Code::CorruptHeader,
                 "vadpcm book: npredictors " + std::to_string(book.predictors) + " is not positive", 0};
  }
  const std::size_t expected = book.expectedCoefficients();
  if (book.coefficients.size() != expected) {
    return Error{Code::CorruptHeader,
                 "vadpcm book: " + std::to_string(book.coefficients.size()) + " coefficients, expected " +
                     "8*order*npredictors = " + std::to_string(expected),
                 0};
  }
  return {};
}

// The expanded FIR matrix of one book, laid out [page][row][column] with `stride == order + 8` columns, i.e.
// exactly the `int32_t ***table` of the decomp's `expand_codebook` (docs/166 §8.3).
struct ExpandedBook {
  std::size_t order = 0;
  std::size_t stride = 0;
  std::vector<std::int32_t> matrix;

  [[nodiscard]] const std::int32_t* page(std::size_t index) const noexcept {
    return matrix.data() + index * 8 * stride;
  }
};

ExpandedBook expandBook(const VadpcmBook& book) {
  ExpandedBook expanded;
  expanded.order = static_cast<std::size_t>(book.order);
  expanded.stride = expanded.order + 8;
  const std::size_t pages =
      std::min<std::size_t>(static_cast<std::size_t>(book.predictors), kAddressablePredictorPages);
  expanded.matrix.assign(pages * 8 * expanded.stride, 0);

  for (std::size_t pageIndex = 0; pageIndex < pages; ++pageIndex) {
    std::int32_t* page = expanded.matrix.data() + pageIndex * 8 * expanded.stride;
    const std::int16_t* coefficients =
        book.coefficients.data() + pageIndex * expanded.order * 8;

    // First `order` columns: the page's own coefficients, file order [column j][row k] (docs/166 §8.3).
    for (std::size_t j = 0; j < expanded.order; ++j) {
      for (std::size_t k = 0; k < 8; ++k) {
        page[k * expanded.stride + j] = coefficients[j * 8 + k];
      }
    }

    // Column `order`: 1.0 in row 0, then a shifted-down copy of the last coefficient column, exactly in the
    // reference's order of operations (fill rows 1..7 first, then write the 1.0 into row 0).
    for (std::size_t k = 1; k < 8; ++k) {
      page[k * expanded.stride + expanded.order] =
          page[(k - 1) * expanded.stride + (expanded.order - 1)];
    }
    page[expanded.order] = 1 << 11;

    // Remaining columns: shifted-down copies of column `order`, zeros above the diagonal (docs/166 §8.3).
    for (std::size_t k = 1; k < 8; ++k) {
      for (std::size_t row = 0; row < k; ++row) {
        page[row * expanded.stride + expanded.order + k] = 0;
      }
      for (std::size_t row = k; row < 8; ++row) {
        page[row * expanded.stride + expanded.order + k] =
            page[(row - k) * expanded.stride + expanded.order];
      }
    }
  }
  return expanded;
}

// Make an out-of-int32 result total instead of undefined. The reference keeps a plain s32 state; for any
// s16 book and any 16-bit-scale frame the exact value always fits (the largest possible |prediction| is
// 16 taps * 32768 * 262144 / 2048 = 2^26 and the largest |code*scale| is 2^18), so this clamp is only a
// guard against an adversarial caller's history or an unbounded feedback loop, never a value real data hits.
std::int32_t clampToInt32(std::int64_t value) noexcept {
  if (value < static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min())) {
    return std::numeric_limits<std::int32_t>::min();
  }
  if (value > static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())) {
    return std::numeric_limits<std::int32_t>::max();
  }
  return static_cast<std::int32_t>(value);
}

// docs/166 §8.4 / `inner_product`: sum over `length` taps, then the C division toward zero with the
// correction that turns it into a floor division (subtract 1 when the remainder is negative). The sum is
// accumulated in 64 bits so the arithmetic is defined for every input (the reference's s32 accumulator is
// only defined for the real-data magnitudes, where this is identical).
std::int32_t innerProduct(std::size_t length, const std::int32_t* filter, const std::int32_t* input) noexcept {
  std::int64_t sum = 0;
  for (std::size_t k = 0; k < length; ++k) {
    sum += static_cast<std::int64_t>(filter[k]) * static_cast<std::int64_t>(input[k]);
  }
  const std::int64_t truncated = sum / kInnerProductShift;  // C: toward zero
  const std::int64_t remainder = sum - truncated * kInnerProductShift;
  const std::int64_t floored = truncated - (remainder < 0 ? 1 : 0);
  return clampToInt32(floored);
}

// `clamp_bits(x, 16)` of the reference (docs/166 §8.4): the stored PCM is the saturated state.
std::int16_t clampToInt16(std::int32_t value) noexcept {
  if (value < -kPcmClampLimit) return static_cast<std::int16_t>(-kPcmClampLimit);
  if (value > kPcmClampLimit - 1) return static_cast<std::int16_t>(kPcmClampLimit - 1);
  return static_cast<std::int16_t>(value);
}

// One frame, in place on the 16-sample s32 state (docs/166 §8.4 `vdecodeframe`). `frame` is exactly
// vadpcmFrameBytes(format) bytes and `pageIndex` is the frame's predictor page, already validated (or clamped by
// the caller when it asked for `clampPredictorPage`).
void decodeFrameInto(std::span<const std::uint8_t> frame, const ExpandedBook& book, std::size_t pageIndex,
                     std::int32_t state[kVadpcmFrameSamples]) noexcept {
  const std::uint8_t header = frame[0];
  const std::int32_t scale = 1 << ((header >> 4) & 0xF);

  // Unpack, sign-extend and scale the 16 codes (docs/166 §8.2). The header lives in byte 0 and the codes
  // start at byte 1; the frame's own size (9 vs 5) selects the packing.
  std::int32_t codes[kVadpcmFrameSamples];
  if (frame.size() == 5) {
    for (std::size_t i = 0; i < kVadpcmFrameSamples; i += 4) {
      const std::int32_t packed = frame[1 + i / 4];
      codes[i + 0] = (packed >> 6) & 0x3;
      codes[i + 1] = (packed >> 4) & 0x3;
      codes[i + 2] = (packed >> 2) & 0x3;
      codes[i + 3] = packed & 0x3;
    }
    for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) {
      if (codes[i] >= 2) codes[i] -= 4;  // 2-bit sign extension (docs/166 §8.6 vector D)
    }
  } else {
    for (std::size_t i = 0; i < kVadpcmFrameSamples; i += 2) {
      const std::int32_t packed = frame[1 + i / 2];
      codes[i + 0] = (packed >> 4) & 0xF;
      codes[i + 1] = packed & 0xF;
    }
    for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) {
      if (codes[i] >= 8) codes[i] -= 16;  // 4-bit sign extension
    }
  }
  for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) {
    codes[i] *= scale;
  }

  const std::int32_t* filter = book.page(pageIndex);
  for (std::size_t pass = 0; pass < 2; ++pass) {
    // in[0..order-1] is the history: the previous frame for pass 0, the samples decoded in pass 0 for
    // pass 1 (docs/166 §8.4: `state[(2-j)*8 - order + i]`).
    std::int32_t input[kVadpcmFrameSamples] = {};
    for (std::size_t i = 0; i < book.order; ++i) {
      input[i] = state[(2 - pass) * 8 - book.order + i];
    }
    for (std::size_t i = 0; i < 8; ++i) {
      const std::size_t index = pass * 8 + i;
      input[book.order + i] = codes[index];
      const std::int32_t prediction =
          innerProduct(book.order + i, filter + i * book.stride, input);
      state[index] = clampToInt32(static_cast<std::int64_t>(prediction) +
                                  static_cast<std::int64_t>(codes[index]));
    }
  }
}

// The loop record checks shared by both entry points (docs/166 §8.5): only an active loop is validated —
// for a one-shot, `end` is the SM64 playable length (docs/165 §11.4), not a decode bound.
Error validateLoop(const VadpcmLoop* loop, std::uint64_t decodedSamples) {
  if (loop == nullptr || loop->count == 0) return {};
  if (loop->start >= loop->end) {
    return Error{Code::CorruptHeader,
                 "vadpcm: active loop start " + std::to_string(loop->start) + " is not before end " +
                     std::to_string(loop->end),
                 0};
  }
  if (static_cast<std::uint64_t>(loop->start) >= decodedSamples) {
    return Error{Code::CorruptHeader,
                 "vadpcm: active loop start " + std::to_string(loop->start) +
                     " is past the decoded sample count " + std::to_string(decodedSamples),
                 0};
  }
  if (static_cast<std::uint64_t>(loop->end) > decodedSamples) {
    return Error{Code::CorruptHeader,
                 "vadpcm: active loop end " + std::to_string(loop->end) +
                     " is past the decoded sample count " + std::to_string(decodedSamples),
                 0};
  }
  return {};
}

}  // namespace

std::size_t VadpcmBook::expectedCoefficients() const noexcept {
  if (order <= 0 || predictors <= 0) return 0;
  // 8 * order * predictors, guarded so an arbitrary book record cannot overflow the size computation.
  const std::uint64_t maxSize = std::numeric_limits<std::size_t>::max();
  const std::uint64_t orderValue = static_cast<std::uint64_t>(order);
  const std::uint64_t predictorsValue = static_cast<std::uint64_t>(predictors);
  if (orderValue > maxSize / 8 / predictorsValue) return 0;
  return static_cast<std::size_t>(8 * orderValue * predictorsValue);
}

bool VadpcmBook::valid() const noexcept {
  return order >= 1 && order <= 8 && predictors >= 1 &&
         coefficients.size() == expectedCoefficients();
}

Result<VadpcmPcm> decodeVadpcm(std::span<const std::uint8_t> bytes, const VadpcmBook& book,
                               const VadpcmLoop* loop, const VadpcmDecodeOptions& options) {
  const std::size_t frameBytes = vadpcmFrameBytes(options.format);
  if (frameBytes == 0) {
    return makeError<VadpcmPcm>(
        Code::UnsupportedValue,
        "vadpcm: format value " +
            std::to_string(static_cast<std::uint32_t>(options.format)) +
            " is not Adpcm4Bit or Adpcm2Bit",
        0);
  }
  const Error bookError = validateBook(book);
  if (!bookError.ok()) return makeError<VadpcmPcm>(bookError.code, bookError.detail, bookError.offset);

  if (bytes.size() < frameBytes) {
    return makeError<VadpcmPcm>(
        Code::TooSmall,
        "vadpcm: payload of " + std::to_string(bytes.size()) + " bytes is shorter than one " +
            std::to_string(frameBytes) + "-byte frame",
        bytes.size());
  }
  if (bytes.size() % frameBytes != 0) {
    return makeError<VadpcmPcm>(
        Code::CorruptHeader,
        "vadpcm: payload of " + std::to_string(bytes.size()) + " bytes is not a whole number of " +
            std::to_string(frameBytes) + "-byte frames",
        bytes.size() - bytes.size() % frameBytes);
  }

  const std::size_t frameCount = bytes.size() / frameBytes;
  if (frameCount > static_cast<std::size_t>(options.maxSamples) / kVadpcmFrameSamples) {
    return makeError<VadpcmPcm>(
        Code::UnsupportedValue,
        "vadpcm: payload decodes to " + std::to_string(frameCount * kVadpcmFrameSamples) +
            " samples, over maxSamples " + std::to_string(options.maxSamples),
        0);
  }
  const std::size_t decodedSamples = frameCount * kVadpcmFrameSamples;

  const Error loopError = validateLoop(loop, static_cast<std::uint64_t>(decodedSamples));
  if (!loopError.ok()) return makeError<VadpcmPcm>(loopError.code, loopError.detail, loopError.offset);

  const ExpandedBook expanded = expandBook(book);

  // Resume-at-loop: the stored state is the decoded frame that CONTAINS start (docs/165 §11.4), so it is
  // the predictor history of the frame after it. A sample whose loop starts in its last frame has no such
  // frame to seed and simply decodes linearly.
  std::array<std::int32_t, kVadpcmFrameSamples> seededState{};
  std::size_t seedFrame = std::numeric_limits<std::size_t>::max();
  if (options.useLoopState && loop != nullptr && loop->hasState && loop->count != 0) {
    seedFrame = static_cast<std::size_t>(loop->start / kVadpcmFrameSamples) + 1;
    for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) {
      seededState[i] = static_cast<std::int32_t>(loop->state[i]);
    }
  }

  Result<VadpcmPcm> result;
  result.value.pcm.reserve(decodedSamples);
  result.value.loopStart =
      (loop != nullptr && loop->count != 0) ? static_cast<std::int64_t>(loop->start) : -1;

  std::int32_t state[kVadpcmFrameSamples] = {};
  for (std::size_t frameIndex = 0; frameIndex < frameCount; ++frameIndex) {
    const std::span<const std::uint8_t> frame = bytes.subspan(frameIndex * frameBytes, frameBytes);
    std::size_t pageIndex = static_cast<std::size_t>(frame[0] & 0xF);
    if (pageIndex >= static_cast<std::size_t>(book.predictors)) {
      if (!options.clampPredictorPage) {
        return makeError<VadpcmPcm>(
            Code::CorruptHeader,
            "vadpcm: frame " + std::to_string(frameIndex) + " predictor page " +
                std::to_string(pageIndex) + " is not below npredictors " +
                std::to_string(book.predictors),
            static_cast<std::uint64_t>(frameIndex) * frameBytes);
      }
      pageIndex = static_cast<std::size_t>(book.predictors) - 1u;
    }
    if (frameIndex == seedFrame) {
      for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) state[i] = seededState[i];
    }
    decodeFrameInto(frame, expanded, pageIndex, state);
    for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) {
      result.value.pcm.push_back(clampToInt16(state[i]));
    }
  }
  return result;
}

Result<std::array<std::int16_t, kVadpcmFrameSamples>> decodeVadpcmFrame(
    std::span<const std::uint8_t> frame, const VadpcmBook& book, VadpcmFormat format,
    std::array<std::int32_t, kVadpcmFrameSamples> history) {
  using Output = std::array<std::int16_t, kVadpcmFrameSamples>;
  const std::size_t frameBytes = vadpcmFrameBytes(format);
  if (frameBytes == 0) {
    return makeError<Output>(
        Code::UnsupportedValue,
        "vadpcm: format value " + std::to_string(static_cast<std::uint32_t>(format)) +
            " is not Adpcm4Bit or Adpcm2Bit",
        0);
  }
  const Error bookError = validateBook(book);
  if (!bookError.ok()) return makeError<Output>(bookError.code, bookError.detail, bookError.offset);
  if (frame.size() < frameBytes) {
    return makeError<Output>(
        Code::TooSmall,
        "vadpcm frame: " + std::to_string(frame.size()) + " bytes is shorter than one " +
            std::to_string(frameBytes) + "-byte frame",
        frame.size());
  }
  if (frame.size() > frameBytes) {
    return makeError<Output>(
        Code::CorruptHeader,
        "vadpcm frame: " + std::to_string(frame.size()) + " bytes is longer than one " +
            std::to_string(frameBytes) + "-byte frame",
        frameBytes);
  }
  const std::size_t pageIndex = static_cast<std::size_t>(frame[0] & 0xF);
  if (pageIndex >= static_cast<std::size_t>(book.predictors)) {
    return makeError<Output>(
        Code::CorruptHeader,
        "vadpcm frame: predictor page " + std::to_string(pageIndex) + " is not below npredictors " +
            std::to_string(book.predictors),
        0);
  }

  const ExpandedBook expanded = expandBook(book);
  std::int32_t state[kVadpcmFrameSamples];
  for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) state[i] = history[i];
  decodeFrameInto(frame, expanded, static_cast<std::size_t>(frame[0] & 0xF), state);

  Result<Output> result;
  for (std::size_t i = 0; i < kVadpcmFrameSamples; ++i) {
    result.value[i] = clampToInt16(state[i]);
  }
  return result;
}

}  // namespace akseq::codec::n64
