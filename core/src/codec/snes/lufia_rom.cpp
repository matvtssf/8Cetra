#include "akseq/codec/snes/lufia_rom.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

constexpr std::array<std::uint8_t, 16> kL1DriverSig = {
    0x8F, 0x10, 0x08, 0x8F, 0x28, 0x09, 0xCD, 0x04,
    0xE8, 0x00, 0xD5, 0x18, 0x03, 0x3D, 0xC8, 0x08};

constexpr std::array<std::uint8_t, 16> kL2DriverSig = {
    0x8F, 0x10, 0x18, 0x8F, 0x44, 0x19, 0xCD, 0x00,
    0x8D, 0x00, 0xF4, 0x3D, 0x28, 0x02, 0xD4, 0x3D};

constexpr std::array<std::uint8_t, 9> kL2SongTableSig = {
    0xFB, 0x07, 0x00, 0xF8, 0x0C, 0x00, 0x5E, 0x11, 0x00};

constexpr std::array<std::uint8_t, 6> kL2SamplePackSig = {
    0x19, 0x07, 0x00, 0x21, 0x10, 0x00};

std::size_t findBytes(std::span<const std::uint8_t> haystack,
                      std::span<const std::uint8_t> needle) noexcept {
  if (needle.empty() || haystack.size() < needle.size()) return std::string::npos;
  auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end());
  if (it == haystack.end()) return std::string::npos;
  return static_cast<std::size_t>(it - haystack.begin());
}

std::uint16_t readLe16(std::span<const std::uint8_t> b, std::size_t off) noexcept {
  return static_cast<std::uint16_t>(b[off] | (static_cast<std::uint16_t>(b[off + 1]) << 8));
}

void writeLe16(std::uint8_t* dst, std::uint16_t v) noexcept {
  dst[0] = static_cast<std::uint8_t>(v & 0xFFu);
  dst[1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
}

// Shared Lufia 1 / Lufia 2 65816 LZSS decompressor.
std::vector<std::uint8_t> decompressLufiaLzss(std::span<const std::uint8_t> rom,
                                              std::size_t off) {
  if (off + 3 >= rom.size()) return {};
  const std::uint16_t size = readLe16(rom, off);
  if (size == 0 || size > 0x10000u) return {};
  std::size_t p = off + 2;
  std::uint8_t flags = rom[p++];
  int bits = 8;
  std::vector<std::uint8_t> out;
  out.reserve(size);

  while (out.size() < size && p < rom.size()) {
    const std::uint8_t b = rom[p++];
    if (b < 0x80) {
      out.push_back(b);
      continue;
    }
    const bool c = (flags & 0x80u) != 0;
    flags = static_cast<std::uint8_t>((flags << 1) & 0xFFu);
    --bits;
    if (!c) {
      out.push_back(b);
    } else {
      if (p >= rom.size()) return {};
      const std::uint8_t b2 = rom[p++];
      const std::uint8_t x = static_cast<std::uint8_t>(b2 & 0x0Fu);
      int ln = 0;
      std::int32_t disp = 0;
      if (x != 0) {
        ln = static_cast<int>(x) + 2;
        const std::uint16_t val =
            static_cast<std::uint16_t>((((static_cast<std::uint16_t>(b) << 8) | b2) >> 4) | 0xF000u);
        disp = static_cast<std::int32_t>(val) - 0x10000;
      } else {
        if (p >= rom.size()) return {};
        const std::uint8_t b3 = rom[p++];
        ln = static_cast<int>(b3 & 0x3Fu) + 3;
        std::uint16_t val =
            static_cast<std::uint16_t>((((static_cast<std::uint16_t>(b) << 8) | b2) >> 4) | 0xF000u);
        val = static_cast<std::uint16_t>(((val << 2) | (b3 >> 6)) & 0xFFFFu);
        disp = static_cast<std::int32_t>(val) - 0x10000;
      }
      if (static_cast<std::int32_t>(out.size()) + disp < 0) return {};
      for (int i = 0; i < ln; ++i) {
        const std::size_t srcIdx =
            static_cast<std::size_t>(static_cast<std::int32_t>(out.size()) + disp);
        out.push_back(out[srcIdx]);
      }
    }
    if (bits == 0 && out.size() < size && p < rom.size()) {
      flags = rom[p++];
      bits = 8;
    }
  }
  if (out.size() != size) return {};
  return out;
}

std::string trimHeaderTitle(std::span<const std::uint8_t> bytes) {
  std::string out;
  for (std::uint8_t b : bytes) {
    if (b == 0) break;
    if (b >= 0x20 && b < 0x7F) {
      out.push_back(static_cast<char>(b));
    } else {
      out.push_back(' ');
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::vector<std::uint8_t> buildSpcContainer(std::span<const std::uint8_t> aram,
                                            std::span<const std::uint8_t> dsp,
                                            std::uint16_t pc) {
  std::vector<std::uint8_t> spc(0x10200, 0);
  constexpr char kMagic[] = "SNES-SPC700 Sound File Data v0.30";
  std::memcpy(spc.data(), kMagic, 33);
  spc[0x21] = 26;
  spc[0x22] = 26;
  spc[0x23] = 26;
  spc[0x24] = 30;
  writeLe16(spc.data() + 0x25, pc);
  spc[0x2B] = 0xFF;  // SP
  if (aram.size() >= 0x10000) {
    std::memcpy(spc.data() + 0x100, aram.data(), 0x10000);
  }
  if (dsp.size() >= 0x80) {
    std::memcpy(spc.data() + 0x10100, dsp.data(), 0x80);
  }
  return spc;
}

}  // namespace

LufiaRomInfo probeLufiaRom(std::span<const std::uint8_t> romBytes) {
  LufiaRomInfo info;
  if (romBytes.size() < 0x80000) return info;
  info.headerOffset = ((romBytes.size() % 0x8000u) == 512u) ? 512u : 0u;
  const auto rom = romBytes.subspan(info.headerOffset);
  if (rom.size() >= 0x8000u) {
    info.isJapan = (rom[0x7FD9] == 0x00);
  }

  // Lufia 1 / Estpolis Denki 1
  if (const std::size_t sig1 = findBytes(rom, kL1DriverSig); sig1 != std::string::npos &&
      sig1 >= 0x6C3 && rom.size() >= 0x60100) {
    info.version = LufiaVersion::Lufia1;
    info.driverRomOffset = static_cast<std::uint32_t>(sig1 - 0x6C3);
    info.songTableOffset = 0x060000u;
    info.sampleTableOffset = 0x048000u;
    return info;
  }

  // Lufia 2 / Estpolis Denki 2
  if (const std::size_t sig2 = findBytes(rom, kL2DriverSig); sig2 != std::string::npos &&
      sig2 >= 0x6E) {
    const std::size_t stbl = findBytes(rom, kL2SongTableSig);
    const std::size_t ptbl = findBytes(rom, kL2SamplePackSig);
    if (stbl != std::string::npos && ptbl != std::string::npos && ptbl >= 3) {
      info.version = LufiaVersion::Lufia2;
      info.driverRomOffset = static_cast<std::uint32_t>(sig2 - 0x6E);
      info.songTableOffset = static_cast<std::uint32_t>(stbl);
      info.sampleTableOffset = static_cast<std::uint32_t>(ptbl - 3);
      return info;
    }
  }

  return info;
}

base::Result<std::vector<LufiaRomSongEntry>> listLufiaRomSongs(
    std::span<const std::uint8_t> romBytes) {
  const LufiaRomInfo info = probeLufiaRom(romBytes);
  if (info.version == LufiaVersion::Unknown) {
    return {{},
            {base::Code::BadSignature,
             "not a recognized Lufia 1/2 (Estpolis Denki 1/2) SNES ROM"}};
  }
  const auto rom = romBytes.subspan(info.headerOffset);
  std::vector<LufiaRomSongEntry> songs;

  if (info.version == LufiaVersion::Lufia1) {
    for (int i = 0; i < 64; ++i) {
      const std::size_t p = info.songTableOffset + static_cast<std::size_t>(i) * 3u;
      if (p + 3 > rom.size()) break;
      const std::uint8_t b0 = rom[p];
      const std::uint8_t b1 = rom[p + 1];
      const std::uint8_t b2 = rom[p + 2];
      const std::uint8_t bank = static_cast<std::uint8_t>(b2 & 0x7Fu);
      if (bank == 0 || bank > 0x3Fu || (b1 & 0x80u) == 0) break;
      const std::size_t foff =
          (static_cast<std::size_t>(bank) << 15) |
          (static_cast<std::size_t>(b1 & 0x7Fu) << 8) | b0;
      if (foff + 4 >= rom.size()) break;
      const std::vector<std::uint8_t> dec = decompressLufiaLzss(rom, foff);
      if (dec.size() < 0x42 || dec[2] != 'S' || dec[3] != 'F' || dec[4] != 'C') continue;
      bool hasTrack = false;
      for (int t = 0; t < 8; ++t) {
        if (dec[2 + 0x10 + t] != 0xFF) {
          hasTrack = true;
          break;
        }
      }
      if (!hasTrack) continue;
      LufiaRomSongEntry entry;
      entry.index = i;
      entry.romOffset = static_cast<std::uint32_t>(foff);
      entry.title = trimHeaderTitle(std::span<const std::uint8_t>(dec.data() + 6, 12));
      if (entry.title.empty()) entry.title = "Song " + std::to_string(i);
      songs.push_back(std::move(entry));
    }
  } else {
    for (int i = 0; i < 128; ++i) {
      const std::size_t p = info.songTableOffset + static_cast<std::size_t>(i) * 3u;
      if (p + 3 > rom.size()) break;
      const std::uint32_t rel = static_cast<std::uint32_t>(rom[p]) |
                                (static_cast<std::uint32_t>(rom[p + 1]) << 8) |
                                (static_cast<std::uint32_t>(rom[p + 2]) << 15);
      if (rel < 0x100u || info.songTableOffset + rel + 4 >= rom.size()) break;
      const std::size_t foff = info.songTableOffset + rel;
      const std::vector<std::uint8_t> dec = decompressLufiaLzss(rom, foff);
      if (dec.size() < 0x52 || dec[2] != 'S' || dec[3] != '2' || dec[4] != 'C') continue;
      bool hasTrack = false;
      for (int t = 0; t < 8; ++t) {
        if (dec[2 + 0x10 + t] != 0xFF) {
          hasTrack = true;
          break;
        }
      }
      if (!hasTrack) continue;
      LufiaRomSongEntry entry;
      entry.index = i;
      entry.romOffset = static_cast<std::uint32_t>(foff);
      entry.title = trimHeaderTitle(std::span<const std::uint8_t>(dec.data() + 6, 12));
      if (entry.title.empty()) entry.title = "Song " + std::to_string(i);
      songs.push_back(std::move(entry));
    }
  }

  return {std::move(songs), {}};
}

base::Result<std::vector<std::uint8_t>> buildLufiaSpcFromRom(
    std::span<const std::uint8_t> romBytes, int songIndex) {
  const LufiaRomInfo info = probeLufiaRom(romBytes);
  if (info.version == LufiaVersion::Unknown) {
    return {{},
            {base::Code::BadSignature,
             "not a recognized Lufia 1/2 (Estpolis Denki 1/2) SNES ROM"}};
  }
  if (songIndex < 0) {
    return {{}, {base::Code::UnsupportedValue, "invalid song index"}};
  }
  const auto rom = romBytes.subspan(info.headerOffset);

  std::vector<std::uint8_t> aram(0x10000, 0);
  std::vector<std::uint8_t> dsp(0x80, 0);
  dsp[0x0C] = 0x7F;
  dsp[0x1C] = 0x7F;
  dsp[0x6C] = 0x20;  // echo write disabled by default unless song enables

  if (info.version == LufiaVersion::Lufia1) {
    // 1. Copy driver ($1000..$2000)
    if (info.driverRomOffset + 0x1000u > rom.size()) {
      return {{}, {base::Code::CorruptHeader, "Lufia 1 driver out of range"}};
    }
    std::memcpy(aram.data() + 0x1000, rom.data() + info.driverRomOffset, 0x1000);

    // 2. Decompress SFC song to $2800
    const std::size_t tp = info.songTableOffset + static_cast<std::size_t>(songIndex) * 3u;
    if (tp + 3 > rom.size()) {
      return {{}, {base::Code::TrackOutOfRange, "Lufia 1 song index out of range"}};
    }
    const std::size_t foff =
        (static_cast<std::size_t>(rom[tp + 2] & 0x7Fu) << 15) |
        (static_cast<std::size_t>(rom[tp + 1] & 0x7Fu) << 8) | rom[tp];
    const std::vector<std::uint8_t> dec = decompressLufiaLzss(rom, foff);
    if (dec.size() < 0x42 || dec[2] != 'S' || dec[3] != 'F' || dec[4] != 'C') {
      return {{}, {base::Code::CorruptHeader, "Lufia 1 song failed to decompress to SFC"}};
    }
    const std::size_t payloadLen = std::min<std::size_t>(dec.size() - 2, 0x10000 - 0x2800);
    std::memcpy(aram.data() + 0x2800, dec.data() + 2, payloadLen);

    // 3. Load 64 resident samples from $048000 into DIR=$6000, instr=$6100, BRR=$6200+
    std::uint16_t aramCursor = 0x6200;
    for (int s = 0; s < 64; ++s) {
      const std::size_t sp = info.sampleTableOffset + static_cast<std::size_t>(s) * 3u;
      if (sp + 3 > rom.size()) break;
      const std::uint8_t b0 = rom[sp];
      const std::uint8_t b1 = rom[sp + 1];
      const std::uint8_t b2 = rom[sp + 2];
      if (b2 < 0x09 || b2 > 0x1F || (b1 & 0x80u) == 0) break;
      const std::size_t sfoff =
          (static_cast<std::size_t>(b2 & 0x7Fu) << 15) |
          (static_cast<std::size_t>(b1 & 0x7Fu) << 8) | b0;
      if (sfoff + 8 > rom.size()) break;
      const std::uint16_t brrLen = readLe16(rom, sfoff);
      const std::uint16_t loopOff = readLe16(rom, sfoff + 2);
      std::memcpy(aram.data() + 0x6100 + s * 4, rom.data() + sfoff + 4, 4);
      writeLe16(aram.data() + 0x6000 + s * 4, aramCursor);
      writeLe16(aram.data() + 0x6000 + s * 4 + 2,
                static_cast<std::uint16_t>(aramCursor + loopOff));
      if (brrLen > 0 && sfoff + 8 + brrLen <= rom.size() &&
          static_cast<std::size_t>(aramCursor) + brrLen <= 0x10000u) {
        std::memcpy(aram.data() + aramCursor, rom.data() + sfoff + 8, brrLen);
        aramCursor = static_cast<std::uint16_t>(aramCursor + brrLen);
      }
    }
    dsp[0x5D] = 0x60;
    return {buildSpcContainer(aram, dsp, 0x16C3), {}};
  }

  // Lufia 2 / Estpolis Denki 2
  // 1. Copy driver ($3500..$4400)
  if (info.driverRomOffset + 0xF00u > rom.size()) {
    return {{}, {base::Code::CorruptHeader, "Lufia 2 driver out of range"}};
  }
  std::memcpy(aram.data() + 0x3500, rom.data() + info.driverRomOffset, 0xF00);

  // 2. Decompress S2C song to $4400
  const std::size_t tp = info.songTableOffset + static_cast<std::size_t>(songIndex) * 3u;
  if (tp + 3 > rom.size()) {
    return {{}, {base::Code::TrackOutOfRange, "Lufia 2 song index out of range"}};
  }
  const std::uint32_t rel = static_cast<std::uint32_t>(rom[tp]) |
                            (static_cast<std::uint32_t>(rom[tp + 1]) << 8) |
                            (static_cast<std::uint32_t>(rom[tp + 2]) << 15);
  const std::size_t foff = info.songTableOffset + rel;
  const std::vector<std::uint8_t> dec = decompressLufiaLzss(rom, foff);
  if (dec.size() < 0x52 || dec[2] != 'S' || dec[3] != '2' || dec[4] != 'C') {
    return {{}, {base::Code::CorruptHeader, "Lufia 2 song failed to decompress to S2C"}};
  }
  const std::size_t payloadLen = std::min<std::size_t>(dec.size() - 2, 0x10000 - 0x4400);
  std::memcpy(aram.data() + 0x4400, dec.data() + 2, payloadLen);

  // 3. Load resident samples 0..6 plus song samples from S2C +0x30..+0x4F into DIR=$0200, instr=$08D2
  std::uint16_t aramCursor = static_cast<std::uint16_t>(0x4400u + payloadLen);
  aramCursor = static_cast<std::uint16_t>((aramCursor + 0xFFu) & ~0xFFu);
  if (aramCursor < 0x5800u) aramCursor = 0x5800u;

  auto loadSampleSlot = [&](std::uint8_t sid) {
    const std::uint8_t masked = static_cast<std::uint8_t>(sid & 0x7Fu);
    if (masked >= 57) return;
    const std::size_t ep = info.sampleTableOffset + static_cast<std::size_t>(masked) * 3u;
    if (ep + 3 > rom.size()) return;
    const std::uint32_t srel = static_cast<std::uint32_t>(rom[ep]) |
                               (static_cast<std::uint32_t>(rom[ep + 1]) << 8) |
                               (static_cast<std::uint32_t>(rom[ep + 2]) << 16);
    const std::size_t sfoff = info.sampleTableOffset + srel;
    if (sfoff + 8 > rom.size()) return;
    const std::uint16_t brrLen = readLe16(rom, sfoff);
    const std::uint16_t loopOff = readLe16(rom, sfoff + 2);
    std::memcpy(aram.data() + 0x08D2 + masked * 4, rom.data() + sfoff + 4, 4);
    writeLe16(aram.data() + 0x0200 + masked * 4, aramCursor);
    writeLe16(aram.data() + 0x0200 + masked * 4 + 2,
              static_cast<std::uint16_t>(aramCursor + loopOff));
    if (brrLen > 0 && sfoff + 8 + brrLen <= rom.size() &&
        static_cast<std::size_t>(aramCursor) + brrLen <= 0x10000u) {
      std::memcpy(aram.data() + aramCursor, rom.data() + sfoff + 8, brrLen);
      aramCursor = static_cast<std::uint16_t>(aramCursor + brrLen);
    }
  };

  for (std::uint8_t sid = 0; sid < 7; ++sid) loadSampleSlot(sid);
  for (int k = 0; k < 32; ++k) {
    const std::uint8_t sid = aram[0x4430 + k];
    if (sid == 0xFF) break;
    loadSampleSlot(sid);
  }
  dsp[0x5D] = 0x02;
  return {buildSpcContainer(aram, dsp, 0x356E), {}};
}

}  // namespace akseq::codec::snes
