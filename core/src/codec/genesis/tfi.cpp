#include "akseq/codec/genesis/tfi.h"

#include <array>

namespace akseq::codec::genesis {
namespace {

// TFI operator order (register order) in terms of the stored logical order.
constexpr std::array<std::size_t, 4> kTfiToPatch{{0, 2, 1, 3}};

std::uint8_t detuneFromTfi(std::uint8_t value) noexcept {
  const int signedDetune = static_cast<int>(value) - 3;
  if (signedDetune >= 0) return static_cast<std::uint8_t>(signedDetune);
  return static_cast<std::uint8_t>(4 + (-signedDetune));
}

std::uint8_t detuneToTfi(std::uint8_t value) noexcept {
  const int magnitude = static_cast<int>(value & 3u);
  if ((value & 4u) != 0) return static_cast<std::uint8_t>(3 - magnitude);
  return static_cast<std::uint8_t>(3 + magnitude);
}

void fail(std::string* error, const char* message) {
  if (error != nullptr) *error = message;
}

}  // namespace

std::optional<config::FmPatch> parseTfi(const std::uint8_t* bytes, std::size_t size,
                                      std::string* error) {
  if (error != nullptr) error->clear();
  if (bytes == nullptr || size != 42) {
    fail(error, "a TFI instrument is exactly 42 bytes");
    return std::nullopt;
  }
  config::FmPatch patch;
  patch.algorithm = bytes[0];
  patch.feedback = bytes[1];
  if (patch.algorithm > 7 || patch.feedback > 7) {
    fail(error, "TFI algorithm and feedback must be in 0..7");
    return std::nullopt;
  }
  for (std::size_t slot = 0; slot < 4; ++slot) {
    const std::uint8_t* op = bytes + 2 + slot * 10;
    if (op[0] > 15 || op[1] > 6 || op[2] > 127 || op[3] > 3 || op[4] > 31 ||
        op[5] > 31 || op[6] > 31 || op[7] > 15 || op[8] > 15 || op[9] > 15) {
      fail(error, "TFI operator field is out of range");
      return std::nullopt;
    }
    config::FmOperator converted;
    converted.mul = op[0];
    converted.detune = detuneFromTfi(op[1]);
    converted.totalLevel = op[2];
    converted.rateScaling = op[3];
    converted.attackRate = op[4];
    converted.decayRate = op[5];
    converted.sustainRate = op[6];
    converted.releaseRate = op[7];
    converted.sustainLevel = op[8];
    converted.ssgEg = op[9];
    patch.operators[kTfiToPatch[slot]] = converted;
  }
  patch.lfoEnabled = false;
  patch.lfoRate = 0;
  patch.ams = 0;
  patch.pms = 0;
  return patch;
}

std::optional<config::FmPatch> parseTfi(const std::vector<std::uint8_t>& bytes,
                                      std::string* error) {
  return parseTfi(bytes.data(), bytes.size(), error);
}

std::array<std::uint8_t, 42> writeTfi(const config::FmPatch& patch) noexcept {
  std::array<std::uint8_t, 42> out{};
  out[0] = static_cast<std::uint8_t>(patch.algorithm & 7u);
  out[1] = static_cast<std::uint8_t>(patch.feedback & 7u);
  for (std::size_t slot = 0; slot < 4; ++slot) {
    const config::FmOperator& op = patch.operators[kTfiToPatch[slot]];
    std::uint8_t* dst = out.data() + 2 + slot * 10;
    dst[0] = static_cast<std::uint8_t>(op.mul & 15u);
    dst[1] = detuneToTfi(op.detune);
    dst[2] = static_cast<std::uint8_t>(op.totalLevel & 127u);
    dst[3] = static_cast<std::uint8_t>(op.rateScaling & 3u);
    dst[4] = static_cast<std::uint8_t>(op.attackRate & 31u);
    dst[5] = static_cast<std::uint8_t>(op.decayRate & 31u);
    dst[6] = static_cast<std::uint8_t>(op.sustainRate & 31u);
    dst[7] = static_cast<std::uint8_t>(op.releaseRate & 15u);
    dst[8] = static_cast<std::uint8_t>(op.sustainLevel & 15u);
    dst[9] = static_cast<std::uint8_t>(op.ssgEg & 15u);
  }
  return out;
}

}  // namespace akseq::codec::genesis
