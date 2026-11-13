// Akao Sequencer — Nintendo 64 ROM container (implementation).
//
// The laws are the format docs', not memory: docs/166 §2.1 (byte orders + header fields), §2.2 (Yaz0), and
// docs/165 §2 (SM64's header/asset chain). The locator that walks a game's own audio tables lives in a later
// increment; this unit is only the container half, so it can be tested with synthetic bytes.

#include "akseq/codec/n64/n64_rom.h"

#include <algorithm>
#include <cstring>

namespace akseq::codec::n64 {
namespace {

constexpr std::uint32_t readBe32(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

// The documented magic words, compared as the 4 header bytes in the three orders (docs/166 §2.1).
constexpr std::uint8_t kZ64Magic[4] = {0x80, 0x37, 0x12, 0x40};
constexpr std::uint8_t kV64Magic[4] = {0x37, 0x80, 0x40, 0x12};
constexpr std::uint8_t kN64Magic[4] = {0x40, 0x12, 0x37, 0x80};

N64RomOrder orderFromMagic(std::span<const std::uint8_t> image) noexcept {
  if (image.size() < 4) return N64RomOrder::Unknown;
  if (std::memcmp(image.data(), kZ64Magic, 4) == 0) return N64RomOrder::Z64;
  if (std::memcmp(image.data(), kV64Magic, 4) == 0) return N64RomOrder::V64;
  if (std::memcmp(image.data(), kN64Magic, 4) == 0) return N64RomOrder::N64;
  return N64RomOrder::Unknown;
}

std::string headerText(const std::uint8_t* p, std::size_t n) {
  std::string out;
  out.reserve(n);
  for (std::size_t i = 0; i < n; ++i) {
    const std::uint8_t c = p[i];
    if (c == 0) break;
    out.push_back((c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?');
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '?')) out.pop_back();
  return out;
}

}  // namespace

N64RomProbe probeN64Rom(std::span<const std::uint8_t> image) noexcept {
  N64RomProbe probe;
  probe.order = orderFromMagic(image);
  if (probe.order == N64RomOrder::Unknown || image.size() < 0x40) {
    probe.order = N64RomOrder::Unknown;
    return probe;
  }
  // Read the header in the console's own order: normalise only the 0x40-byte header, not the image.
  std::uint8_t header[0x40];
  std::memcpy(header, image.data(), sizeof(header));
  switch (probe.order) {
    case N64RomOrder::V64:
      for (std::size_t i = 0; i + 1 < sizeof(header); i += 2) std::swap(header[i], header[i + 1]);
      break;
    case N64RomOrder::N64:
      for (std::size_t i = 0; i + 3 < sizeof(header); i += 4) {
        std::swap(header[i], header[i + 3]);
        std::swap(header[i + 1], header[i + 2]);
      }
      break;
    case N64RomOrder::Z64:
    case N64RomOrder::Unknown:
      break;
  }
  probe.clockRate = readBe32(header + 0x04);
  probe.entryPoint = readBe32(header + 0x08);
  probe.title = headerText(header + 0x20, 0x14);
  probe.gameCode = headerText(header + 0x3B, 4);
  probe.version = header[0x3F];
  return probe;
}

std::vector<std::uint8_t> normaliseN64Rom(std::span<const std::uint8_t> image, N64RomOrder order) {
  std::vector<std::uint8_t> out(image.begin(), image.end());
  switch (order) {
    case N64RomOrder::V64:
      for (std::size_t i = 0; i + 1 < out.size(); i += 2) std::swap(out[i], out[i + 1]);
      break;
    case N64RomOrder::N64:
      for (std::size_t i = 0; i + 3 < out.size(); i += 4) {
        std::swap(out[i], out[i + 3]);
        std::swap(out[i + 1], out[i + 2]);
      }
      break;
    case N64RomOrder::Z64:
    case N64RomOrder::Unknown:
      break;
  }
  return out;
}

Result<std::vector<std::uint8_t>> yaz0Decompress(std::span<const std::uint8_t> blob, Yaz0Stats* stats,
                                                  std::uint32_t maxBytes) {
  if (stats != nullptr) *stats = Yaz0Stats{};
  Result<std::vector<std::uint8_t>> result;
  if (blob.size() < 0x10) {
    result.error = Error{Code::TooSmall, "yaz0: header needs 0x10 bytes", blob.size()};
    return result;
  }
  if (std::memcmp(blob.data(), "Yaz0", 4) != 0) {
    result.error = Error{Code::BadSignature, "yaz0: missing 'Yaz0' magic", 0};
    return result;
  }
  const std::uint32_t declared = readBe32(blob.data() + 0x04);
  if (declared > maxBytes) {
    result.error = Error{Code::CorruptHeader,
                         "yaz0: declared size " + std::to_string(declared) + " exceeds the limit", 0x04};
    return result;
  }
  std::vector<std::uint8_t> out;
  // Cap the initial reservation by a generous expansion factor of the input so a tiny corrupt
  // header cannot force a multi-megabyte allocation before the stream is even read.
  const std::size_t initialReserve = std::min<std::size_t>(declared, blob.size() * 128u);
  out.reserve(initialReserve);
  std::size_t in = 0x10;
  int copies = 0;
  int literals = 0;
  while (out.size() < declared) {
    if (in >= blob.size()) {
      result.error = Error{Code::CorruptHeader,
                           "yaz0: stream ended at output byte " + std::to_string(out.size()), in};
      return result;
    }
    const std::uint8_t control = blob[in++];
    for (int bit = 0; bit < 8 && out.size() < declared; ++bit) {
      if ((control & (0x80u >> bit)) != 0) {
        if (in >= blob.size()) {
          result.error = Error{Code::CorruptHeader, "yaz0: truncated literal", in};
          return result;
        }
        out.push_back(blob[in++]);
        ++literals;
        continue;
      }
      if (in + 1 >= blob.size()) {
        result.error = Error{Code::CorruptHeader, "yaz0: truncated back-reference", in};
        return result;
      }
      const std::uint8_t b1 = blob[in++];
      const std::uint8_t b2 = blob[in++];
      std::size_t length = static_cast<std::size_t>(b1 >> 4) + 2;
      if ((b1 >> 4) == 0) {
        if (in >= blob.size()) {
          result.error = Error{Code::CorruptHeader, "yaz0: truncated long back-reference", in};
          return result;
        }
        length = static_cast<std::size_t>(blob[in++]) + 0x12;
      }
      const std::size_t distance = ((static_cast<std::size_t>(b1 & 0x0F) << 8) | b2) + 1;
      if (distance > out.size()) {
        result.error = Error{Code::CorruptHeader,
                             "yaz0: back-reference distance " + std::to_string(distance) +
                                 " before output start",
                             in - 2};
        return result;
      }
      if (out.size() + length > declared) {
        result.error = Error{Code::CorruptHeader,
                             "yaz0: back-reference overruns the declared output size", in - 2};
        return result;
      }
      // Overlapping copy is legal and required (docs/166 §2.2): copy byte by byte from the growing output.
      for (std::size_t i = 0; i < length; ++i) out.push_back(out[out.size() - distance]);
      ++copies;
    }
  }
  if (stats != nullptr) {
    stats->decompressedBytes = static_cast<std::uint32_t>(out.size());
    stats->copies = copies;
    stats->literals = literals;
  }
  result.value = std::move(out);
  return result;
}

}  // namespace akseq::codec::n64
