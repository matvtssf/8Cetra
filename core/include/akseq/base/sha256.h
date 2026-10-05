// Akao Sequencer — SHA-256 (FIPS 180-4).
//
// Used for content digests: decode goldens, fixture manifests, and later release artifacts.
// Verified against the published test vectors in tests/unit_checks.cpp, so the correctness of
// the digest does not rest on our own reasoning about the algorithm.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace akseq::base {

class Sha256 {
 public:
  Sha256();

  void update(std::span<const std::uint8_t> data);
  void update(std::string_view text);

  // Finalizes the digest. The object must not be updated afterwards.
  [[nodiscard]] std::array<std::uint8_t, 32> finish();
  [[nodiscard]] std::string hex();

  [[nodiscard]] static std::string hexOf(std::span<const std::uint8_t> data);
  [[nodiscard]] static std::string hexOf(std::string_view text);

 private:
  void transform(const std::uint8_t* block);

  std::uint32_t h_[8];
  std::uint8_t buffer_[64];
  std::size_t buffered_;
  std::uint64_t totalBits_;
};

}  // namespace akseq::base
