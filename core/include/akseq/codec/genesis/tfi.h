#pragma once

#include "akseq/config/fm_patch.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

// TFI (TFM Music Maker) is 42 bytes: algorithm, feedback, then four 10-byte
// operator records in S1, S3, S2, S4 order.  Detune 0..6 means -3..+3; the
// stored FmOperator keeps the YM2612 three-bit value, so the conversion is
// explicit here.
[[nodiscard]] std::optional<config::FmPatch> parseTfi(const std::uint8_t* bytes,
                                                      std::size_t size,
                                                      std::string* error = nullptr);
[[nodiscard]] std::optional<config::FmPatch> parseTfi(const std::vector<std::uint8_t>& bytes,
                                                      std::string* error = nullptr);

[[nodiscard]] std::array<std::uint8_t, 42> writeTfi(const config::FmPatch& patch) noexcept;

}  // namespace akseq::codec::genesis
