// Akao Sequencer -- Konami SNES LZSS decompressor and ROM upload script runner.

#include "akseq/codec/snes/konami_lzss.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

[[nodiscard]] std::uint16_t rd16Le(std::span<const std::uint8_t> buf, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(buf[at] | (static_cast<std::uint16_t>(buf[at + 1]) << 8));
}

}  // namespace

std::size_t konamiLoRomToFileOffset(std::uint16_t addr, std::uint8_t bank) noexcept {
  if (addr < 0x8000u) return static_cast<std::size_t>(-1);
  return static_cast<std::size_t>(bank & 0x7Fu) * 0x8000u + static_cast<std::size_t>(addr - 0x8000u);
}

base::Result<std::vector<std::uint8_t>> konamiDecompressLzss(
    std::span<const std::uint8_t> rom, std::size_t offset, std::size_t maxOut) {
  if (offset + 2 > rom.size()) {
    return {.error = {.code = base::Code::TooSmall, .detail = "konami lzss: truncated header"}};
  }
  const std::size_t compLen = rd16Le(rom, offset);
  if (compLen < 2 || offset + compLen > rom.size()) {
    return {.error = {.code = base::Code::TooSmall, .detail = "konami lzss: invalid block size"}};
  }
  const std::size_t end = offset + compLen;
  std::size_t pos = offset + 2;

  std::array<std::uint8_t, 0x400> ring{};
  std::size_t r = 0x3DFu;
  std::vector<std::uint8_t> out;
  out.reserve(std::min<std::size_t>(maxOut, compLen * 3u));

  auto emit = [&](std::uint8_t v) {
    ring[r & 0x3FFu] = v;
    ++r;
    out.push_back(v);
  };

  while (pos < end && out.size() < maxOut) {
    const std::uint8_t b = rom[pos++];
    if (b < 0x80u) {
      if (pos >= end) {
        return {.error = {.code = base::Code::TooSmall,
                          .detail = "konami lzss: truncated backreference"}};
      }
      const std::size_t len = (static_cast<std::size_t>(b) >> 2) + 2u;
      const std::uint8_t b2 = rom[pos++];
      std::size_t src = ((static_cast<std::size_t>(b) & 3u) << 8) | b2;
      for (std::size_t i = 0; i < len && out.size() < maxOut; ++i) {
        emit(ring[src & 0x3FFu]);
        ++src;
      }
    } else if (b < 0xA0u) {
      const std::size_t len = static_cast<std::size_t>(b - 0x80u);
      if (pos + len > end) {
        return {.error = {.code = base::Code::TooSmall,
                          .detail = "konami lzss: truncated literal run"}};
      }
      for (std::size_t i = 0; i < len && out.size() < maxOut; ++i) {
        emit(rom[pos++]);
      }
    } else if (b < 0xC0u) {
      const std::size_t pairs = static_cast<std::size_t>(b - 0xA0u) + 2u;
      if (pos + pairs > end) {
        return {.error = {.code = base::Code::TooSmall,
                          .detail = "konami lzss: truncated interleaved run"}};
      }
      for (std::size_t i = 0; i < pairs && out.size() < maxOut; ++i) {
        const std::uint8_t v = rom[pos++];
        emit(0x00u);
        if (out.size() < maxOut) emit(v);
      }
    } else if (b < 0xE0u) {
      if (pos >= end) {
        return {.error = {.code = base::Code::TooSmall, .detail = "konami lzss: truncated RLE"}};
      }
      const std::size_t len = static_cast<std::size_t>(b - 0xC0u) + 2u;
      const std::uint8_t v = rom[pos++];
      for (std::size_t i = 0; i < len && out.size() < maxOut; ++i) {
        emit(v);
      }
    } else if (b == 0xFFu) {
      break;
    } else {
      const std::size_t len = static_cast<std::size_t>(b - 0xE0u) + 2u;
      for (std::size_t i = 0; i < len && out.size() < maxOut; ++i) {
        emit(0x00u);
      }
    }
  }
  return {.value = std::move(out), .error = {}};
}

base::Result<KonamiUploadResult> runKonamiUploadScript(
    std::span<const std::uint8_t> rom, std::size_t scriptOffset,
    std::span<std::uint8_t> aram, int maxOps) {
  if (aram.size() < 0x10000u) {
    return {.error = {.code = base::Code::CorruptHeader,
                      .detail = "konami upload: ARAM buffer smaller than 64 KiB"}};
  }
  KonamiUploadResult result;
  std::size_t pos = scriptOffset;
  while (result.ops < maxOps) {
    if (pos + 2 > rom.size()) {
      return {.error = {.code = base::Code::TooSmall,
                        .detail = "konami upload: truncated script command"}};
    }
    const std::uint16_t word = rd16Le(rom, pos);
    if (word == 0xFFFFu) {
      result.endOffset = pos + 2;
      return {.value = result, .error = {}};
    }
    if (word == 0xFFFEu) {
      if (pos + 9 > rom.size()) {
        return {.error = {.code = base::Code::TooSmall,
                          .detail = "konami upload: truncated raw copy entry"}};
      }
      const std::uint16_t dest = rd16Le(rom, pos + 2);
      const std::uint16_t srcAddr = rd16Le(rom, pos + 4);
      const std::uint8_t srcBank = rom[pos + 6];
      const std::uint16_t len = rd16Le(rom, pos + 7);
      const std::size_t srcOff = konamiLoRomToFileOffset(srcAddr, srcBank);
      if (srcOff == static_cast<std::size_t>(-1) || srcOff + len > rom.size()) {
        return {.error = {.code = base::Code::TrackOutOfRange,
                          .detail = "konami upload: raw source out of ROM bounds"}};
      }
      if (static_cast<std::size_t>(dest) + len > aram.size()) {
        return {.error = {.code = base::Code::TrackOutOfRange,
                          .detail = "konami upload: raw dest out of ARAM bounds"}};
      }
      std::copy_n(rom.data() + srcOff, len, aram.data() + dest);
      pos += 9;
      ++result.ops;
    } else {
      if (pos + 5 > rom.size()) {
        return {.error = {.code = base::Code::TooSmall,
                          .detail = "konami upload: truncated LZSS entry"}};
      }
      const std::uint16_t dest = word;
      const std::uint16_t srcAddr = rd16Le(rom, pos + 2);
      const std::uint8_t srcBank = rom[pos + 4];
      const std::size_t srcOff = konamiLoRomToFileOffset(srcAddr, srcBank);
      if (srcOff == static_cast<std::size_t>(-1) || srcOff >= rom.size()) {
        return {.error = {.code = base::Code::TrackOutOfRange,
                          .detail = "konami upload: LZSS source out of ROM bounds"}};
      }
      auto dec = konamiDecompressLzss(rom, srcOff, aram.size() - dest);
      if (!dec.ok()) {
        return {.error = dec.error};
      }
      std::copy(dec.value.begin(), dec.value.end(), aram.begin() + dest);
      pos += 5;
      ++result.ops;
    }
  }
  return {.error = {.code = base::Code::TrackOutOfRange,
                    .detail = "konami upload: exceeded max script commands"}};
}

base::Result<KonamiUploadResult> runKonamiTmnt4UploadScript(
    std::span<const std::uint8_t> rom, std::size_t scriptOffset,
    std::span<std::uint8_t> aram, int maxOps) {
  if (aram.size() < 0x10000u) {
    return {.error = {.code = base::Code::CorruptHeader,
                      .detail = "konami tmnt4 upload: ARAM buffer smaller than 64 KiB"}};
  }
  KonamiUploadResult result;
  std::size_t pos = scriptOffset;
  while (result.ops < maxOps) {
    if (pos + 2 > rom.size()) {
      return {.error = {.code = base::Code::TooSmall,
                        .detail = "konami tmnt4 upload: truncated command"}};
    }
    const std::uint16_t dest = rd16Le(rom, pos);
    if (dest == 0xFFFFu) {
      result.endOffset = pos + 2;
      return {.value = result, .error = {}};
    }
    if (pos + 5 > rom.size()) {
      return {.error = {.code = base::Code::TooSmall,
                        .detail = "konami tmnt4 upload: truncated entry"}};
    }
    const std::uint16_t srcAddr = rd16Le(rom, pos + 2);
    const std::uint8_t srcBank = rom[pos + 4];
    const std::size_t srcOff = konamiLoRomToFileOffset(srcAddr, srcBank);
    if (srcOff == static_cast<std::size_t>(-1) || srcOff + 2 > rom.size()) {
      return {.error = {.code = base::Code::TrackOutOfRange,
                        .detail = "konami tmnt4 upload: source out of ROM bounds"}};
    }
    if ((srcBank & 0x80u) != 0) {
      const std::size_t total = rd16Le(rom, srcOff);
      if (total < 2 || srcOff + total > rom.size()) {
        return {.error = {.code = base::Code::TooSmall,
                          .detail = "konami tmnt4 upload: invalid raw block size"}};
      }
      const std::size_t payload = total - 2u;
      if (static_cast<std::size_t>(dest) + payload > aram.size()) {
        return {.error = {.code = base::Code::TrackOutOfRange,
                          .detail = "konami tmnt4 upload: raw dest out of ARAM bounds"}};
      }
      std::copy_n(rom.data() + srcOff + 2, payload, aram.data() + dest);
    } else {
      auto dec = konamiDecompressLzss(rom, srcOff, aram.size() - dest);
      if (!dec.ok()) {
        return {.error = dec.error};
      }
      std::copy(dec.value.begin(), dec.value.end(), aram.begin() + dest);
    }
    pos += 5;
    ++result.ops;
  }
  return {.error = {.code = base::Code::TrackOutOfRange,
                    .detail = "konami tmnt4 upload: exceeded max script commands"}};
}

}  // namespace akseq::codec::snes
