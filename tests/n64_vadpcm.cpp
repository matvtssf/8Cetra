// Akao Sequencer — N64 VADPCM decoder tests: the analytic vectors, a literal reference decoder and the
// differential test, the refusals, saturation, and the loop-state resume path.
//
// WHAT THIS PINS (docs/168 §168.5 N2a acceptance; docs/167 §167.2.4 (a)-(c)):
//   1. docs/166 §8.6 vectors A-D, byte for byte: exact frame bytes in, exact int16 out, both codecs.
//   2. docs/165 §11.5's hand-built prediction vector (same codec, a book whose prediction is nonzero) plus
//      an order-8 zero-book case: pins the FIR matrix expansion and the 1.0 qs4.11 tap for order > 2.
//   3. A LITERAL slow reference decoder transcribed from docs/166 §8.3/§8.4 (expand_codebook /
//      inner_product with C's truncating division corrected to floor / vdecodeframe / clamp_bits), compared
//      bit for bit with the production decoder on 10,000 seeded random frames over random valid books, both
//      codecs, zero and nonzero predictor histories. It is also run on vectors A-E first, so a broken
//      reference decoder cannot silently agree with a broken production decoder. The floor-correction count
//      is asserted: vector C's seed values do not distinguish trunc from floor division, the random data
//      does, and a production decoder that truncated would fail the differential on those cases.
//   4. Saturation: a frame whose scale pushes the state past int16 clamps to 32767 / -32768.
//   5. Refusals by named code AND a detail substring: malformed book (order/predictors/coefficient count),
//      a truncated payload / one that is not a whole number of frames, an unknown codec, maxSamples, a
//      frame predictor page out of range, and an invalid active loop.
//   6. The loop metadata and the resume-at-loop path: loopStart -1 for one-shot / start for an active loop;
//      the measured law docs/165 §11.4 (the stored state is the decoded frame containing start) is a no-op
//      for the whole-payload decode; a deliberately wrong state changes samples ONLY from the seed frame
//      on; useLoopState=false ignores it; decodeVadpcmFrame is the seek primitive itself.
//
// Everything is built from the format law: no game data, no fixture directory, no ROM. CI-runnable.
// Exit 0 = every check passed, exit 1 = at least one failed. CTest SKIP_RETURN_CODE 3 is never returned.
//
// FALSIFIABILITY (what a deliberate break does to this file):
//   * scale exponent off by one (1<<(header>>4) -> 1<<((header>>4)-1)): vector A expects sample 0 == 1 and
//     would get 512, printed as "expected 1 got 512", exit 1.
//   * truncating division instead of the floor correction in inner_product: vectors A/B/D have zero
//     predictions and cannot tell; the differential's negative-remainder cases print the first differing
//     frame/sample and fail, and the correction counter would read 0 for that build path.
//   * predictor page ignored (header & 0xF fixed to 0): the differential's random multi-page books fail
//     from the first frame whose page != 0.
//   * loop-state seeded at the frame CONTAINING start instead of the frame after it (the docs/166 §8.4
//     wording) or not seeded at all: the "measured law is a no-op" and "wrong state changes only the tail"
//     checks fail.
//   * saturation dropped: the saturation check prints expected 32767 / -32768 against the wrapping value.

#include "akseq/codec/n64/vadpcm.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace base = akseq::base;
namespace n64 = akseq::codec::n64;

int gFailures = 0;
int gChecks = 0;

void check(bool condition, const std::string& what) {
  ++gChecks;
  if (condition) {
    std::printf("PASS %s\n", what.c_str());
  } else {
    std::printf("FAIL %s\n", what.c_str());
    ++gFailures;
  }
}

// Compare two int16 arrays sample for sample and print the first difference, so a broken decoder names the
// sample instead of just "mismatch".
void checkSamples(const std::string& what, const std::vector<std::int16_t>& expected,
                  const std::vector<std::int16_t>& actual) {
  ++gChecks;
  const std::size_t common = std::min(expected.size(), actual.size());
  for (std::size_t i = 0; i < common; ++i) {
    if (expected[i] != actual[i]) {
      std::printf("FAIL %s: sample %zu expected %d got %d\n", what.c_str(), i,
                  static_cast<int>(expected[i]), static_cast<int>(actual[i]));
      ++gFailures;
      return;
    }
  }
  if (expected.size() != actual.size()) {
    std::printf("FAIL %s: %zu expected samples, got %zu\n", what.c_str(), expected.size(),
                actual.size());
    ++gFailures;
    return;
  }
  std::printf("PASS %s\n", what.c_str());
}

template <class T>
void expectRefusal(const std::string& what, const base::Result<T>& result, base::Code code,
                   const char* detailPart) {
  ++gChecks;
  const bool ok = !result.ok() && result.error.code == code &&
                  result.error.detail.find(detailPart) != std::string::npos;
  if (ok) {
    std::printf("PASS %s\n", what.c_str());
    return;
  }
  std::printf("FAIL %s: expected %s with detail containing '%s', got %s '%s'\n", what.c_str(),
              base::codeName(code), detailPart, base::codeName(result.error.code),
              result.error.detail.c_str());
  ++gFailures;
}

// ---- small builders -----------------------------------------------------------------------------------

std::vector<std::uint8_t> bytes(std::initializer_list<int> values) {
  std::vector<std::uint8_t> out;
  out.reserve(values.size());
  for (const int value : values) out.push_back(static_cast<std::uint8_t>(value));
  return out;
}

std::vector<std::int16_t> samples(std::initializer_list<int> values) {
  std::vector<std::int16_t> out;
  out.reserve(values.size());
  for (const int value : values) out.push_back(static_cast<std::int16_t>(value));
  return out;
}

n64::VadpcmBook makeBook(std::int32_t order, std::int32_t predictors,
                         std::vector<std::int16_t> coefficients) {
  n64::VadpcmBook book;
  book.order = order;
  book.predictors = predictors;
  book.coefficients = std::move(coefficients);
  return book;
}

n64::VadpcmBook zeroBook(std::int32_t order, std::int32_t predictors) {
  const std::size_t count =
      static_cast<std::size_t>(8) * static_cast<std::size_t>(order) *
      static_cast<std::size_t>(predictors);
  return makeBook(order, predictors, std::vector<std::int16_t>(count, 0));
}

n64::VadpcmDecodeOptions optionsFor(n64::VadpcmFormat format) {
  n64::VadpcmDecodeOptions options;
  options.format = format;
  return options;
}

// ---- the literal slow reference decoder (docs/166 §8.3 / §8.4) -----------------------------------------

// Counts the times inner_product's C division needed the negative-remainder correction. This is the one
// rule vector C cannot distinguish (docs/166 §8.6 says so explicitly); the differential test asserts the
// random data exercises it.
long long gFloorCorrections = 0;

struct RefBook {
  std::int32_t order = 0;
  std::vector<std::vector<std::vector<std::int32_t>>> page;  // [page][row][column], docs/166 §8.3
};

// `expand_codebook` (vadpcm.c:29-71) transcribed literally: the page's s16 coefficients in file order fill
// the first `order` columns, row 0 gets the 1.0 tap, and each further column is a shifted-down copy.
RefBook refExpandCodebook(const n64::VadpcmBook& book) {
  RefBook out;
  out.order = book.order;
  std::size_t at = 0;
  for (std::int32_t page = 0; page < book.predictors; ++page) {
    const std::size_t columns = static_cast<std::size_t>(book.order) + 8;
    std::vector<std::vector<std::int32_t>> matrix(8, std::vector<std::int32_t>(columns, 0));
    for (std::int32_t j = 0; j < book.order; ++j) {
      for (std::int32_t k = 0; k < 8; ++k) {
        matrix[static_cast<std::size_t>(k)][static_cast<std::size_t>(j)] = book.coefficients[at];
        ++at;
      }
    }
    for (std::int32_t k = 1; k < 8; ++k) {
      matrix[static_cast<std::size_t>(k)][static_cast<std::size_t>(book.order)] =
          matrix[static_cast<std::size_t>(k - 1)][static_cast<std::size_t>(book.order - 1)];
    }
    matrix[0][static_cast<std::size_t>(book.order)] = 1 << 11;
    for (std::int32_t k = 1; k < 8; ++k) {
      const std::size_t column = static_cast<std::size_t>(book.order + k);
      std::size_t row = 0;
      for (; row < static_cast<std::size_t>(k); ++row) matrix[row][column] = 0;
      for (; row < 8; ++row) matrix[row][column] = matrix[row - static_cast<std::size_t>(k)]
                                                          [static_cast<std::size_t>(book.order)];
    }
    out.page.push_back(std::move(matrix));
  }
  return out;
}

// `inner_product` (vadpcm.c:178-189) transcribed literally: the s32 sum, then C's division toward zero,
// then the correction that turns it into a floor division when the remainder is negative.
std::int32_t refInnerProduct(std::int32_t length, const std::int32_t* v1, const std::int32_t* v2) {
  std::int32_t out = 0;
  for (std::int32_t i = 0; i < length; ++i) out += v1[i] * v2[i];
  const std::int32_t dout = out / (1 << 11);  // C: toward zero
  const std::int32_t fiout = dout * (1 << 11);
  const std::int32_t remainder = out - fiout;
  if (remainder < 0) ++gFloorCorrections;
  return dout - (remainder < 0 ? 1 : 0);
}

// `clamp_bits(x, 16)` (vadpcm.c:166-176).
std::int16_t refClampBits16(std::int32_t value) {
  const std::int32_t limit = 1 << 15;
  if (value < -limit) return static_cast<std::int16_t>(-limit);
  if (value > limit - 1) return static_cast<std::int16_t>(limit - 1);
  return static_cast<std::int16_t>(value);
}

// `vdecodeframe` (vadpcm.c:191-247) transcribed literally, in place on the 16-sample s32 history. `frame`
// is exactly one frame of `frameSize` bytes; `frameSize` is the hard-coded 9 / 5 from docs/166 §8.2, not the
// production helper, so this stays an independent transcription.
void refDecodeFrame(const std::uint8_t* frame, std::int32_t frameSize,
                    std::array<std::int32_t, 16>& state, const RefBook& book) {
  const std::uint8_t header = frame[0];
  const std::int32_t scale = 1 << ((header >> 4) & 0xF);
  const std::size_t page = static_cast<std::size_t>(header & 0xF);

  std::int32_t ix[16];
  if (frameSize == 5) {
    for (std::int32_t i = 0; i < 16; i += 4) {
      const std::uint8_t packed = frame[1 + i / 4];
      ix[i + 0] = (packed >> 6) & 0x3;
      ix[i + 1] = (packed >> 4) & 0x3;
      ix[i + 2] = (packed >> 2) & 0x3;
      ix[i + 3] = packed & 0x3;
    }
    for (std::int32_t i = 0; i < 16; ++i) {
      if (ix[i] >= 2) ix[i] -= 4;
    }
  } else {
    for (std::int32_t i = 0; i < 16; i += 2) {
      const std::uint8_t packed = frame[1 + i / 2];
      ix[i + 0] = (packed >> 4) & 0xF;
      ix[i + 1] = packed & 0xF;
    }
    for (std::int32_t i = 0; i < 16; ++i) {
      if (ix[i] >= 8) ix[i] -= 16;
    }
  }
  for (std::int32_t i = 0; i < 16; ++i) ix[i] *= scale;

  const auto& coefficients = book.page[page];
  for (std::int32_t j = 0; j < 2; ++j) {
    std::int32_t in_vec[16] = {};
    for (std::int32_t i = 0; i < book.order; ++i) {
      in_vec[i] = state[static_cast<std::size_t>((2 - j) * 8 - book.order + i)];
    }
    for (std::int32_t i = 0; i < 8; ++i) {
      const std::size_t index = static_cast<std::size_t>(j * 8 + i);
      in_vec[static_cast<std::size_t>(book.order + i)] = ix[index];
      state[index] = refInnerProduct(book.order + i, coefficients[static_cast<std::size_t>(i)].data(),
                                     in_vec) +
                     ix[index];
    }
  }
}

std::array<std::int16_t, 16> refFrameSamples(const std::uint8_t* frame, std::int32_t frameSize,
                                             std::array<std::int32_t, 16>& state,
                                             const RefBook& book) {
  refDecodeFrame(frame, frameSize, state, book);
  std::array<std::int16_t, 16> out{};
  for (std::size_t i = 0; i < 16; ++i) out[i] = refClampBits16(state[i]);
  return out;
}

// The whole-payload reference decode, with an explicit initial history (docs/165 §11.5's script started the
// decoder from a nonzero state; the docs/166 §8.4 law says the first frame starts from zeros).
std::vector<std::int16_t> refDecodePayload(const std::vector<std::uint8_t>& payload,
                                           const n64::VadpcmBook& book, n64::VadpcmFormat format,
                                           std::array<std::int32_t, 16> history = {}) {
  const std::int32_t frameSize = (format == n64::VadpcmFormat::Adpcm2Bit) ? 5 : 9;
  const RefBook expanded = refExpandCodebook(book);
  std::vector<std::int16_t> out;
  const std::size_t frameCount = payload.size() / static_cast<std::size_t>(frameSize);
  out.reserve(frameCount * 16);
  for (std::size_t frame = 0; frame < frameCount; ++frame) {
    const std::array<std::int16_t, 16> decoded = refFrameSamples(
        payload.data() + frame * static_cast<std::size_t>(frameSize), frameSize, history, expanded);
    out.insert(out.end(), decoded.begin(), decoded.end());
  }
  return out;
}

// ---- 1/2: the analytic vectors ------------------------------------------------------------------------

void checkVector(const std::string& label, const n64::VadpcmBook& book, n64::VadpcmFormat format,
                 std::vector<std::uint8_t> frame, const std::vector<std::int16_t>& expected) {
  const auto decoded = n64::decodeVadpcm(frame, book, nullptr, optionsFor(format));
  if (!decoded.ok()) {
    std::printf("FAIL %s: refused %s '%s'\n", label.c_str(), base::codeName(decoded.error.code),
                decoded.error.detail.c_str());
    ++gChecks;
    ++gFailures;
    return;
  }
  checkSamples(label + " (decoder)", expected, decoded.value.pcm);
  check(decoded.value.loopStart == -1, label + " one-shot: loopStart == -1");

  // The same frame through the literal reference decoder, so the reference is pinned by the same vectors.
  checkSamples(label + " (reference decoder)", expected, refDecodePayload(frame, book, format));
}

void testBookHelpers() {
  const n64::VadpcmBook zero = zeroBook(2, 1);
  check(zero.expectedCoefficients() == 16u,
        "book: expectedCoefficients(8*order*npredictors) == 16");
  check(zero.valid(), "book: a zero order-2 np-1 book is valid");

  check(!makeBook(2, 1, std::vector<std::int16_t>(15, 0)).valid(),
        "book: 15 coefficients for order 2 np 1 is invalid");
  check(!makeBook(0, 1, {}).valid(), "book: order 0 is invalid");
  check(!makeBook(9, 1, std::vector<std::int16_t>(8 * 9, 0)).valid(), "book: order 9 is invalid");
  check(!makeBook(2, 0, {}).valid(), "book: npredictors 0 is invalid");
  check(makeBook(2, 1, std::vector<std::int16_t>(16, 0)).valid(), "book: 16 coefficients is valid");
}

void testVectors() {
  // Vector A — zero book, scale 1. 4-bit codes 0x12..0xF0 sign-extended: the 4-bit fold is visible.
  checkVector("vector A: zero book scale 1", zeroBook(2, 1), n64::VadpcmFormat::Adpcm4Bit,
              bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}),
              samples({1, 2, 3, 4, 5, 6, 7, -8, -7, -6, -5, -4, -3, -2, -1, 0}));

  // Vector B — zero book, scale 4 (header 0x20). The zero book ignores the history, so the output is the
  // sign-extended codes times 4; the docs' script started from state[14]=100, state[15]=-100, which this
  // second form pins through the seek primitive's history argument.
  checkVector("vector B: zero book scale 4", zeroBook(2, 1), n64::VadpcmFormat::Adpcm4Bit,
              bytes({0x20, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF}),
              samples({0, 4, 8, 12, 16, 20, 24, 28, -32, -28, -24, -20, -16, -12, -8, -4}));
  {
    std::array<std::int32_t, 16> nonzeroHistory{};
    nonzeroHistory[14] = 100;
    nonzeroHistory[15] = -100;
    const std::vector<std::int16_t> expected =
        samples({0, 4, 8, 12, 16, 20, 24, 28, -32, -28, -24, -20, -16, -12, -8, -4});
    checkSamples("vector B with a nonzero history (zero book ignores it)", expected,
                 refDecodePayload(bytes({0x20, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF}),
                                  zeroBook(2, 1), n64::VadpcmFormat::Adpcm4Bit, nonzeroHistory));
    const auto frame = n64::decodeVadpcmFrame(bytes({0x20, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF}),
                                              zeroBook(2, 1), n64::VadpcmFormat::Adpcm4Bit,
                                              nonzeroHistory);
    if (frame.ok()) {
      checkSamples("vector B seek primitive with a nonzero history", expected,
                   std::vector<std::int16_t>(frame.value.begin(), frame.value.end()));
    } else {
      check(false, "vector B seek primitive with a nonzero history: refused");
    }
  }

  // Vector C — a non-trivial book: c_k = 2048, d_k = 0 (order-2 "previous-previous" prediction), header
  // 0x10 (scale 2). Exercises page selection, the FIR shift and the rounding rule.
  n64::VadpcmBook bookC = makeBook(2, 1, std::vector<std::int16_t>(8, 2048));
  bookC.coefficients.resize(16, 0);
  checkVector("vector C: nonzero book scale 2", bookC, n64::VadpcmFormat::Adpcm4Bit,
              bytes({0x10, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}),
              samples({2, 2, 4, 4, 6, 6, 8, 8, 18, 18, 20, 20, 22, 22, -8, -8}));

  // Vector D — the 2-bit "small ADPCM" codec: 5-byte frame, 2-bit sign extension (>= 2 -> -4).
  checkVector("vector D: 2-bit small ADPCM", zeroBook(2, 1), n64::VadpcmFormat::Adpcm2Bit,
              bytes({0x00, 0x1B, 0x93, 0x6C, 0xF0}),
              samples({0, 1, -2, -1, -2, 1, 0, -1, 1, -2, -1, 0, -1, -1, 0, 0}));

  // docs/165 §11.5 — the SM64 hand-built vector: same codec, a book whose 1.0 tap predicts from history
  // (sample 8 = 56 from state[6] + 0, the docs' own hand-verified numbers).
  n64::VadpcmBook bookE = makeBook(2, 1, std::vector<std::int16_t>(8, 2048));
  bookE.coefficients.resize(16, 0);
  checkVector("vector E (docs/165 §11.5): predicted frame scale 8", bookE,
              n64::VadpcmFormat::Adpcm4Bit,
              bytes({0x30, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}),
              samples({8, 16, 24, 32, 40, 48, 56, -64, 0, 8, 16, 24, 32, 40, 48, 56}));

  // Order 8: the expansion has to stay right for the maximum order (the in_vec is full at 16 entries).
  checkVector("order 8 zero book: codes pass through", zeroBook(8, 1), n64::VadpcmFormat::Adpcm4Bit,
              bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}),
              samples({1, 2, 3, 4, 5, 6, 7, -8, -7, -6, -5, -4, -3, -2, -1, 0}));

  // Frame geometry helpers.
  check(n64::vadpcmFrameBytes(n64::VadpcmFormat::Adpcm4Bit) == 9u,
        "geometry: 4-bit frame is 9 bytes");
  check(n64::vadpcmFrameBytes(n64::VadpcmFormat::Adpcm2Bit) == 5u,
        "geometry: 2-bit frame is 5 bytes");
  check(n64::vadpcmFrameBytes(static_cast<n64::VadpcmFormat>(9)) == 0,
        "geometry: an unknown codec has no frame size");
}

// ---- 4: saturation ------------------------------------------------------------------------------------

void testSaturation() {
  // Header 0xF0: scale = 1 << 15 = 32768, predictor page 0. Codes 7 and 8 -> 229376 and -262144, both far
  // past int16; with a zero book the output is the saturated code*scale.
  {
    const auto decoded = n64::decodeVadpcm(bytes({0xF0, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
                                           zeroBook(2, 1), nullptr, optionsFor(n64::VadpcmFormat::Adpcm4Bit));
    if (!decoded.ok()) {
      check(false, "saturation: 4-bit decode refused");
    } else {
      const std::vector<std::int16_t> expected =
          samples({32767, -32768, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
      checkSamples("saturation: 4-bit clamps to [-32768, 32767]", expected, decoded.value.pcm);
      checkSamples("saturation: 4-bit reference clamps the same", expected,
                   refDecodePayload(bytes({0xF0, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
                                    zeroBook(2, 1), n64::VadpcmFormat::Adpcm4Bit));
    }
  }
  // 2-bit: 0x60 packs codes 1,2,0,0 -> 32768 and -65536, clamped.
  {
    const auto decoded = n64::decodeVadpcm(bytes({0xF0, 0x60, 0x00, 0x00, 0x00}), zeroBook(2, 1),
                                           nullptr, optionsFor(n64::VadpcmFormat::Adpcm2Bit));
    if (!decoded.ok()) {
      check(false, "saturation: 2-bit decode refused");
    } else {
      const std::vector<std::int16_t> expected =
          samples({32767, -32768, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
      checkSamples("saturation: 2-bit clamps to [-32768, 32767]", expected, decoded.value.pcm);
    }
  }
}

// ---- 3: the differential test -------------------------------------------------------------------------

// A deterministic xorshift64: the differential has to reproduce on every machine/compiler run, so the test
// carries its own generator and its own fixed seed instead of using <random>'s engine choices.
struct Rng {
  std::uint64_t state = 0x9E3779B97F4A7C15ull;

  std::uint64_t next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  }

  std::uint32_t below(std::uint32_t bound) { return static_cast<std::uint32_t>(next() % bound); }

  std::int32_t inRange(std::int32_t low, std::int32_t high) {
    return low + static_cast<std::int32_t>(below(static_cast<std::uint32_t>(high - low + 1)));
  }
};

void testDifferential() {
  // 500 seeded payloads of 20 frames = 10,000 frames per codec half; every frame is also decoded through
  // the seek primitive with a random nonzero history, so the history/first-frame path is covered too.
  constexpr std::size_t kPayloads = 500;
  constexpr std::size_t kFramesPerPayload = 20;

  Rng rng;
  gFloorCorrections = 0;
  std::size_t framesCompared = 0;
  std::size_t framePrimitiveComparisons = 0;
  std::size_t payloadMismatches = 0;
  std::size_t primitiveMismatches = 0;
  std::string firstMismatch;

  for (std::size_t caseIndex = 0; caseIndex < kPayloads; ++caseIndex) {
    const n64::VadpcmFormat format =
        (caseIndex % 2 == 0) ? n64::VadpcmFormat::Adpcm4Bit : n64::VadpcmFormat::Adpcm2Bit;
    const std::int32_t frameSize =
        (format == n64::VadpcmFormat::Adpcm2Bit) ? 5 : 9;  // literal geometry, not the helper
    const std::int32_t order = rng.inRange(1, 8);
    const std::int32_t predictors = rng.inRange(1, 4);

    // Small coefficients keep the random book stable (sum |c| < 2048 for every page), so the reference's s32
    // accumulator is exercised without overflow and the states stay well inside int16.
    std::vector<std::int16_t> coefficients;
    coefficients.reserve(static_cast<std::size_t>(8 * order * predictors));
    for (std::int32_t i = 0; i < 8 * order * predictors; ++i) {
      coefficients.push_back(static_cast<std::int16_t>(rng.inRange(-128, 128)));
    }
    const n64::VadpcmBook book = makeBook(order, predictors, std::move(coefficients));

    std::vector<std::uint8_t> payload;
    payload.reserve(static_cast<std::size_t>(frameSize) * kFramesPerPayload);
    for (std::size_t frame = 0; frame < kFramesPerPayload; ++frame) {
      const std::uint8_t scaleExponent = static_cast<std::uint8_t>(rng.below(3));  // 1..4
      const std::uint8_t page = static_cast<std::uint8_t>(rng.below(static_cast<std::uint32_t>(predictors)));
      payload.push_back(static_cast<std::uint8_t>((scaleExponent << 4) | page));
      for (std::int32_t i = 0; i < frameSize - 1; ++i) {
        payload.push_back(static_cast<std::uint8_t>(rng.below(256)));
      }
    }

    const auto production = n64::decodeVadpcm(payload, book, nullptr, optionsFor(format));
    const std::vector<std::int16_t> reference = refDecodePayload(payload, book, format, {});
    if (!production.ok()) {
      if (firstMismatch.empty()) {
        firstMismatch = "payload " + std::to_string(caseIndex) + " refused (" +
                        std::string(base::codeName(production.error.code)) + ": " +
                        production.error.detail + ")";
      }
      ++payloadMismatches;
      continue;
    }
    if (production.value.pcm != reference) {
      if (firstMismatch.empty()) {
        firstMismatch = "payload " + std::to_string(caseIndex) + ": production/ref differ";
      }
      ++payloadMismatches;
    }
    framesCompared += kFramesPerPayload;

    // The seek primitive with an explicit nonzero history, frame by frame.
    const RefBook expanded = refExpandCodebook(book);
    for (std::size_t frame = 0; frame < kFramesPerPayload; ++frame) {
      std::array<std::int32_t, 16> history{};
      for (std::size_t i = 0; i < 16; ++i) history[i] = rng.inRange(-300, 300);
      std::array<std::int32_t, 16> referenceState = history;
      const std::array<std::int16_t, 16> referenceFrame = refFrameSamples(
          payload.data() + frame * static_cast<std::size_t>(frameSize), frameSize, referenceState,
          expanded);
      const auto productionFrame = n64::decodeVadpcmFrame(
          std::span<const std::uint8_t>(payload.data() + frame * static_cast<std::size_t>(frameSize),
                                        static_cast<std::size_t>(frameSize)),
          book, format, history);
      ++framePrimitiveComparisons;
      if (!productionFrame.ok() ||
          std::vector<std::int16_t>(productionFrame.value.begin(), productionFrame.value.end()) !=
              std::vector<std::int16_t>(referenceFrame.begin(), referenceFrame.end())) {
        if (firstMismatch.empty()) {
          firstMismatch = "payload " + std::to_string(caseIndex) + " frame " +
                          std::to_string(frame) + ": seek primitive differs";
        }
        ++primitiveMismatches;
      }
    }
  }

  if (payloadMismatches != 0 || primitiveMismatches != 0) {
    std::printf("FAIL differential: first difference: %s\n", firstMismatch.c_str());
  }
  check(payloadMismatches == 0 && primitiveMismatches == 0,
        "differential: production == literal reference on " + std::to_string(framesCompared) +
            " whole-payload frames and " + std::to_string(framePrimitiveComparisons) +
            " seek-primitive frames over " + std::to_string(kPayloads) +
            " seeded books (both codecs, order 1..8, pages 1..4, zero and nonzero histories)");
  check(gFloorCorrections > 0,
        "differential: random data exercised the negative-remainder floor correction " +
            std::to_string(gFloorCorrections) +
            " times (a truncating decoder would fail the comparisons above)");
}

// ---- 5: named refusals --------------------------------------------------------------------------------

void testRefusals() {
  const n64::VadpcmDecodeOptions fourBit = optionsFor(n64::VadpcmFormat::Adpcm4Bit);
  const n64::VadpcmDecodeOptions twoBit = optionsFor(n64::VadpcmFormat::Adpcm2Bit);
  const std::vector<std::uint8_t> twoFrames =
      bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x00, 0x12, 0x34, 0x56,
             0x78, 0x9A, 0xBC, 0xDE, 0xF0});

  // Malformed books.
  expectRefusal<n64::VadpcmPcm>(
      "refusal: book order 0", n64::decodeVadpcm(twoFrames, makeBook(0, 1, {}), nullptr, fourBit),
      base::Code::CorruptHeader, "outside 1..8");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: book order 9",
      n64::decodeVadpcm(twoFrames, makeBook(9, 1, std::vector<std::int16_t>(8 * 9, 0)), nullptr, fourBit),
      base::Code::CorruptHeader, "outside 1..8");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: book npredictors 0",
      n64::decodeVadpcm(twoFrames, makeBook(2, 0, {}), nullptr, fourBit), base::Code::CorruptHeader,
      "npredictors 0");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: book coefficient count",
      n64::decodeVadpcm(twoFrames, makeBook(2, 1, std::vector<std::int16_t>(15, 0)), nullptr, fourBit),
      base::Code::CorruptHeader, "coefficients, expected 8*order*npredictors = 16");

  // Truncated / not-whole payloads.
  expectRefusal<n64::VadpcmPcm>("refusal: empty payload",
                                n64::decodeVadpcm({}, zeroBook(2, 1), nullptr, fourBit),
                                base::Code::TooSmall, "shorter than one 9-byte frame");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: 8-byte payload (one byte short of a 4-bit frame)",
      n64::decodeVadpcm(bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE}), zeroBook(2, 1),
                        nullptr, fourBit),
      base::Code::TooSmall, "shorter than one 9-byte frame");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: 10-byte payload (not whole 4-bit frames)",
      n64::decodeVadpcm(bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x00}),
                        zeroBook(2, 1), nullptr, fourBit),
      base::Code::CorruptHeader, "not a whole number of 9-byte frames");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: 4-byte payload (one byte short of a 2-bit frame)",
      n64::decodeVadpcm(bytes({0x00, 0x1B, 0x93, 0x6C}), zeroBook(2, 1), nullptr, twoBit),
      base::Code::TooSmall, "shorter than one 5-byte frame");
  expectRefusal<n64::VadpcmPcm>(
      "refusal: 6-byte payload (not whole 2-bit frames)",
      n64::decodeVadpcm(bytes({0x00, 0x1B, 0x93, 0x6C, 0xF0, 0x00}), zeroBook(2, 1), nullptr, twoBit),
      base::Code::CorruptHeader, "not a whole number of 5-byte frames");

  // An unknown codec value (the frame geometry has no answer for it).
  n64::VadpcmDecodeOptions unknown = fourBit;
  unknown.format = static_cast<n64::VadpcmFormat>(9);
  expectRefusal<n64::VadpcmPcm>("refusal: unknown codec",
                                n64::decodeVadpcm(twoFrames, zeroBook(2, 1), nullptr, unknown),
                                base::Code::UnsupportedValue, "not Adpcm4Bit or Adpcm2Bit");

  // maxSamples: 2 frames = 32 samples; 16 is the limit that must refuse.
  {
    n64::VadpcmDecodeOptions limited = fourBit;
    limited.maxSamples = 16;
    expectRefusal<n64::VadpcmPcm>(
        "refusal: decoded length over maxSamples",
        n64::decodeVadpcm(twoFrames, zeroBook(2, 1), nullptr, limited), base::Code::UnsupportedValue,
        "over maxSamples 16");
    // Exactly at the limit is accepted (boundary).
    limited.maxSamples = 32;
    check(n64::decodeVadpcm(twoFrames, zeroBook(2, 1), nullptr, limited).ok(),
          "maxSamples: exactly the decoded length is accepted");
  }

  // A frame predictor page that the book does not have (header 0x01: scale 1, page 1).
  expectRefusal<n64::VadpcmPcm>(
      "refusal: frame predictor page out of range",
      n64::decodeVadpcm(bytes({0x01, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}), zeroBook(2, 1),
                        nullptr, fourBit),
      base::Code::CorruptHeader, "predictor page 1 is not below npredictors 1");

  // Loop records.
  {
    n64::VadpcmLoop loop;
    loop.start = 16;
    loop.end = 16;
    loop.count = -1;
    expectRefusal<n64::VadpcmPcm>(
        "refusal: active loop start == end",
        n64::decodeVadpcm(twoFrames, zeroBook(2, 1), &loop, fourBit), base::Code::CorruptHeader,
        "not before end");
  }
  {
    n64::VadpcmLoop loop;
    loop.start = 32;  // decoded samples are 32: start is one past the end
    loop.end = 48;
    loop.count = -1;
    expectRefusal<n64::VadpcmPcm>(
        "refusal: active loop start past the decoded end",
        n64::decodeVadpcm(twoFrames, zeroBook(2, 1), &loop, fourBit), base::Code::CorruptHeader,
        "loop start 32 is past the decoded sample count 32");
  }
  {
    n64::VadpcmLoop loop;
    loop.start = 0;
    loop.end = 48;  // decoded samples are 32
    loop.count = -1;
    expectRefusal<n64::VadpcmPcm>(
        "refusal: active loop end past the decoded end",
        n64::decodeVadpcm(twoFrames, zeroBook(2, 1), &loop, fourBit), base::Code::CorruptHeader,
        "loop end 48 is past the decoded sample count 32");
  }
  {
    // docs/165 §11.4: a one-shot's `end` is its playable length, not a decode bound, so it is not validated
    // against the payload and loopStart stays -1.
    n64::VadpcmLoop loop;
    loop.start = 16;
    loop.end = 904;  // deliberately beyond the payload
    loop.count = 0;
    const auto decoded = n64::decodeVadpcm(twoFrames, zeroBook(2, 1), &loop, fourBit);
    check(decoded.ok() && decoded.value.loopStart == -1,
          "loop: count 0 is one-shot (end not a decode bound, loopStart -1)");
  }

  // The seek primitive's own frame-size and page refusals.
  const n64::VadpcmBook book = zeroBook(2, 1);
  {
    std::array<std::int32_t, 16> history{};
    expectRefusal<std::array<std::int16_t, 16>>(
        "refusal: seek primitive with a short frame",
        n64::decodeVadpcmFrame(bytes({0x00, 0x12, 0x34}), book, n64::VadpcmFormat::Adpcm4Bit, history),
        base::Code::TooSmall, "shorter than one 9-byte frame");
    expectRefusal<std::array<std::int16_t, 16>>(
        "refusal: seek primitive with a long frame",
        n64::decodeVadpcmFrame(bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0, 0x00}), book,
                               n64::VadpcmFormat::Adpcm4Bit, history),
        base::Code::CorruptHeader, "longer than one 9-byte frame");
    expectRefusal<std::array<std::int16_t, 16>>(
        "refusal: seek primitive predictor page out of range",
        n64::decodeVadpcmFrame(bytes({0x01, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}), book,
                               n64::VadpcmFormat::Adpcm4Bit, history),
        base::Code::CorruptHeader, "predictor page 1 is not below npredictors 1");
    expectRefusal<std::array<std::int16_t, 16>>(
        "refusal: seek primitive unknown codec",
        n64::decodeVadpcmFrame(bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}), book,
                               static_cast<n64::VadpcmFormat>(9), history),
        base::Code::UnsupportedValue, "not Adpcm4Bit or Adpcm2Bit");
    expectRefusal<std::array<std::int16_t, 16>>(
        "refusal: seek primitive malformed book",
        n64::decodeVadpcmFrame(bytes({0x00, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0}),
                               makeBook(2, 1, std::vector<std::int16_t>(15, 0)),
                               n64::VadpcmFormat::Adpcm4Bit, history),
        base::Code::CorruptHeader, "coefficients, expected 8*order*npredictors = 16");
  }
}

// ---- 6: loop metadata and the resume-at-loop path ------------------------------------------------------

void testLoopMetadataAndSeek() {
  // A 4-frame sample through a predicting book (docs/165 §11.5's c=2048/d=0 book), so a change of history
  // actually changes the decoded samples: the prediction for the first 8 samples of a frame is state[14].
  n64::VadpcmBook book = makeBook(2, 1, std::vector<std::int16_t>(8, 2048));
  book.coefficients.resize(16, 0);
  const std::vector<std::uint8_t> frameBytes = bytes({0x30, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0});
  std::vector<std::uint8_t> payload;
  for (int frame = 0; frame < 4; ++frame) payload.insert(payload.end(), frameBytes.begin(), frameBytes.end());
  const n64::VadpcmFormat format = n64::VadpcmFormat::Adpcm4Bit;

  const auto linear = n64::decodeVadpcm(payload, book, nullptr, optionsFor(format));
  if (!linear.ok()) {
    check(false, "loop seek: linear decode refused");
    return;
  }
  const std::vector<std::int16_t>& pcm = linear.value.pcm;
  check(pcm.size() == 64u, "loop metadata: 4 frames decode to 64 samples");
  check(linear.value.loopStart == -1, "loop metadata: no loop record -> loopStart -1");
  checkSamples("loop seek: linear decode matches the literal reference decoder", pcm,
               refDecodePayload(payload, book, format));

  // The measured law (docs/165 §11.4, 135/135 real samples): the stored state is the decoded output of the
  // 16-sample frame that CONTAINS loop.start. loop.start = 16 -> frame 1; its 16 samples become the state.
  constexpr std::size_t kStartSample = 16;
  const std::size_t startFrame = kStartSample / 16;  // 1
  std::vector<std::int16_t> storedFrame(pcm.begin() + static_cast<std::ptrdiff_t>(startFrame * 16),
                                        pcm.begin() + static_cast<std::ptrdiff_t>(startFrame * 16 + 16));
  n64::VadpcmLoop loop;
  loop.start = static_cast<std::uint32_t>(kStartSample);
  loop.end = static_cast<std::uint32_t>(pcm.size());
  loop.count = -1;
  for (std::size_t i = 0; i < 16; ++i) loop.state[i] = storedFrame[i];
  loop.hasState = true;

  // (a) The state the docs measured is a no-op on the whole-payload decode: it is exactly the history the
  //     frame AFTER frame 1 already has, so a valid loop state never changes a sample.
  {
    const auto seeded = n64::decodeVadpcm(payload, book, &loop, optionsFor(format));
    check(seeded.ok() && seeded.value.pcm == pcm,
          "loop seek: a measured-law loop state leaves the whole decode unchanged");
    check(seeded.ok() && seeded.value.loopStart == static_cast<std::int64_t>(kStartSample),
          "loop metadata: active loop -> loopStart == start");
    n64::VadpcmDecodeOptions ignoreState = optionsFor(format);
    ignoreState.useLoopState = false;
    const auto ignored = n64::decodeVadpcm(payload, book, &loop, ignoreState);
    check(ignored.ok() && ignored.value.pcm == pcm,
          "loop seek: useLoopState=false decodes linearly");
  }

  // (b) The seek primitive: decoding frame startFrame+1 with the stored state as history reproduces that
  //     frame exactly. This is the frame the hardware continues at after a loop restart.
  {
    const std::size_t seedFrame = startFrame + 1;
    std::array<std::int32_t, 16> history{};
    for (std::size_t i = 0; i < 16; ++i) history[i] = static_cast<std::int32_t>(storedFrame[i]);
    const std::span<const std::uint8_t> frameSpan(payload.data() + seedFrame * 9, 9);
    const auto frame = n64::decodeVadpcmFrame(frameSpan, book, format, history);
    const std::vector<std::int16_t> expected(
        pcm.begin() + static_cast<std::ptrdiff_t>(seedFrame * 16),
        pcm.begin() + static_cast<std::ptrdiff_t>(seedFrame * 16 + 16));
    if (!frame.ok()) {
      check(false, "loop seek: seek primitive refused");
    } else {
      checkSamples("loop seek: decodeVadpcmFrame(seed frame, stored state) == linear frame", expected,
                   std::vector<std::int16_t>(frame.value.begin(), frame.value.end()));
    }
    // The relation the state encodes: the CORRECT history of frame 1 is frame 0's output, not frame 1's.
    // A decoder that seeded at startFrame with the stored state (the docs/166 §8.4 wording) would be wrong
    // and the check above would differ; this pins the one-frame offset the measured law implies.
    std::array<std::int32_t, 16> historyBefore{};
    for (std::size_t i = 0; i < 16; ++i) historyBefore[i] = static_cast<std::int32_t>(pcm[i]);
    const std::span<const std::uint8_t> startFrameSpan(payload.data() + startFrame * 9, 9);
    const auto startFrameDecoded = n64::decodeVadpcmFrame(startFrameSpan, book, format, historyBefore);
    const std::vector<std::int16_t> startFrameExpected(
        pcm.begin() + static_cast<std::ptrdiff_t>(startFrame * 16),
        pcm.begin() + static_cast<std::ptrdiff_t>(startFrame * 16 + 16));
    if (!startFrameDecoded.ok()) {
      check(false, "loop seek: seek primitive refused the start frame");
    } else {
      checkSamples("loop seek: the state's frame decodes from the frame before it", startFrameExpected,
                   std::vector<std::int16_t>(startFrameDecoded.value.begin(),
                                             startFrameDecoded.value.end()));
    }
  }

  // (c) A state that is NOT the measured law: the decoder must use it (a live path, not dead code) and it
  //     must only alter samples from the seed frame onward — never the prefix.
  {
    n64::VadpcmLoop wrong = loop;
    wrong.state[14] = static_cast<std::int16_t>(wrong.state[14] + 1000);  // c-column tap, so it predicts
    const auto seeded = n64::decodeVadpcm(payload, book, &wrong, optionsFor(format));
    if (!seeded.ok()) {
      check(false, "loop seek: wrong-state decode refused");
    } else {
      const std::vector<std::int16_t> prefix(seeded.value.pcm.begin(),
                                             seeded.value.pcm.begin() + static_cast<std::ptrdiff_t>((startFrame + 1) * 16));
      const std::vector<std::int16_t> linearPrefix(pcm.begin(),
                                                   pcm.begin() + static_cast<std::ptrdiff_t>((startFrame + 1) * 16));
      check(prefix == linearPrefix, "loop seek: a wrong state does not change samples before the seed frame");
      check(seeded.value.pcm != pcm, "loop seek: a wrong state DOES change samples from the seed frame on");
      n64::VadpcmDecodeOptions ignoreState = optionsFor(format);
      ignoreState.useLoopState = false;
      const auto ignored = n64::decodeVadpcm(payload, book, &wrong, ignoreState);
      check(ignored.ok() && ignored.value.pcm == pcm,
            "loop seek: useLoopState=false ignores a wrong state");
    }
  }

  // (d) A loop that starts in the last frame has no frame to seed; it still reports its loopStart.
  {
    n64::VadpcmLoop tailLoop;
    tailLoop.start = static_cast<std::uint32_t>(pcm.size() - 8);
    tailLoop.end = static_cast<std::uint32_t>(pcm.size());
    tailLoop.count = -1;
    tailLoop.hasState = true;
    const auto decoded = n64::decodeVadpcm(payload, book, &tailLoop, optionsFor(format));
    check(decoded.ok() && decoded.value.pcm == pcm &&
              decoded.value.loopStart == static_cast<std::int64_t>(pcm.size() - 8),
          "loop metadata: a loop starting in the last frame keeps its loopStart and decodes linearly");
  }

  // (e) Loop end shorter than the payload is legal: the decode covers every payload frame, loopStart is start.
  {
    n64::VadpcmLoop shortLoop;
    shortLoop.start = 16;
    shortLoop.end = 48;  // 3 of the 4 decoded frames
    shortLoop.count = 2;  // a finite count is still a loop
    shortLoop.hasState = false;
    const auto decoded = n64::decodeVadpcm(payload, book, &shortLoop, optionsFor(format));
    check(decoded.ok() && decoded.value.pcm.size() == 64u &&
              decoded.value.loopStart == 16,
          "loop metadata: finite count with end inside the payload -> loopStart == start");
  }
}

}  // namespace

int main() {
  std::printf(
      "n64_vadpcm: docs/166 §8.6 vectors A-D + docs/165 §11.5, differential vs literal reference, "
      "refusals, loop seek\n");
  testBookHelpers();
  testVectors();
  testSaturation();
  testDifferential();
  testRefusals();
  testLoopMetadataAndSeek();
  std::printf("n64_vadpcm: %s - %d check(s), %d failure(s)\n", gFailures == 0 ? "PASS" : "FAIL",
              gChecks, gFailures);
  return gFailures == 0 ? 0 : 1;
}
