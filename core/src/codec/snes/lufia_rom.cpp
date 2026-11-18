#include "akseq/codec/snes/lufia_rom.h"

#include "akseq/codec/snes/lufia_spc.h"  // decodeLufiaSpc: the ROM upload prioritises the song's own SRCNs

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <string_view>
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

void writeBe16(std::uint8_t* dst, std::uint16_t v) noexcept {
  dst[0] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
  dst[1] = static_cast<std::uint8_t>(v & 0xFFu);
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

    // 3. THE SAMPLE UPLOAD, IN THE ORDER THE GAME'S BOOT USES (docs/211).
    //
    // MEASURED across all 35 Lufia 1 snapshots: DIR is $6000, slot 0 starts at $6200, slot 15 at $A04A,
    // slot 48 at $A052 and slot 63 at $E7E4 - i.e. the game uploads **slots 0..15 and then 48..63** (its music
    // bank; the sums match byte-for-byte: 15954 + 18330 = 34284) and leaves 16..47 for the SFX/resident engine.
    // The old loader walked 0..63 in slot order, so by slot 53 it had filled ARAM (cursor $FF71, sample 54
    // needs 2286 more bytes) and silently dropped **the whole kit**: samples 54 (the kit's kick/snare SRCN) and
    // 56..61 never reached ARAM, their DIR entries stayed invalid, `buildLufiaSpcBankForImport` skipped them,
    // and Journey's End's percussion rows 0/1 (notes 49 and 55) mapped to -1. The user's "crash cymbals aren't
    // playing ... I don't even see the sample in our load" is that upload, not the song data.
    //
    // The order below is therefore: the samples THIS SONG references (its `$F7` programs, its kit's SRCNs and
    // the boot default 0), then the game's music bank (0..15, 48..63), then the rest of 16..47 if they fit.
    // A slot that does not fit keeps DIR $FFFF - a named absence, never a stale pointer into another sample.
    // The song's own instruments are read from a preliminary decode of the image built so far, the same decoder
    // the session uses, so the priority list cannot drift from what the sequence really selects.
    for (int s = 0; s < 64; ++s) writeLe16(aram.data() + 0x6000 + s * 4, 0xFFFF);
    for (int s = 0; s < 64; ++s) {
      const std::size_t sp = info.sampleTableOffset + static_cast<std::size_t>(s) * 3u;
      if (sp + 3 > rom.size()) break;
      const std::uint8_t b1 = rom[sp + 1];
      const std::uint8_t b2 = rom[sp + 2];
      if (b2 < 0x09 || b2 > 0x1F || (b1 & 0x80u) == 0) continue;
      const std::size_t sfoff =
          (static_cast<std::size_t>(b2 & 0x7Fu) << 15) |
          (static_cast<std::size_t>(b1 & 0x7Fu) << 8) | rom[sp];
      if (sfoff + 8 > rom.size()) continue;
      std::memcpy(aram.data() + 0x6100 + static_cast<std::size_t>(s) * 4, rom.data() + sfoff + 4, 4);
    }

    std::vector<int> priority;
    {
      const std::vector<std::uint8_t> prelim = buildSpcContainer(aram, dsp, 0x16C3);
      const auto decoded = decodeLufiaSpc(prelim);
      if (decoded.ok()) {
        for (const auto& track : decoded.value.sequence.tracks) {
          for (const auto& event : track.events) {
            if (event.mnemonic != nullptr && std::string_view(event.mnemonic) == "prog" &&
                event.operand >= 0) {
              priority.push_back(static_cast<int>(event.operand) & 0x3F);
            }
          }
        }
        for (const auto& p : decoded.value.percussion) {
          if (p.valid) priority.push_back(static_cast<int>(p.prog));
        }
      }
      priority.push_back(0);
      for (int s = 0; s < 16; ++s) priority.push_back(s);
      for (int s = 48; s < 64; ++s) priority.push_back(s);
      for (int s = 16; s < 48; ++s) priority.push_back(s);
    }

    std::array<bool, 64> loaded{};
    std::uint16_t aramCursor = 0x6200;
    for (const int slot : priority) {
      if (slot < 0 || slot >= 64 || loaded[static_cast<std::size_t>(slot)]) continue;
      const std::size_t sp = info.sampleTableOffset + static_cast<std::size_t>(slot) * 3u;
      if (sp + 3 > rom.size()) continue;
      const std::uint8_t b1 = rom[sp + 1];
      const std::uint8_t b2 = rom[sp + 2];
      if (b2 < 0x09 || b2 > 0x1F || (b1 & 0x80u) == 0) continue;
      const std::size_t sfoff =
          (static_cast<std::size_t>(b2 & 0x7Fu) << 15) |
          (static_cast<std::size_t>(b1 & 0x7Fu) << 8) | rom[sp];
      if (sfoff + 8 > rom.size()) continue;
      const std::uint16_t brrLen = readLe16(rom, sfoff);
      const std::uint16_t loopOff = readLe16(rom, sfoff + 2);
      if (brrLen == 0 || sfoff + 8 + brrLen > rom.size() ||
          static_cast<std::size_t>(aramCursor) + brrLen > 0x10000u) {
        continue;  // no room: DIR stays $FFFF
      }
      writeLe16(aram.data() + 0x6000 + static_cast<std::size_t>(slot) * 4, aramCursor);
      writeLe16(aram.data() + 0x6000 + static_cast<std::size_t>(slot) * 4 + 2,
                static_cast<std::uint16_t>(aramCursor + loopOff));
      std::memcpy(aram.data() + aramCursor, rom.data() + sfoff + 8, brrLen);
      aramCursor = static_cast<std::uint16_t>(aramCursor + brrLen);
      loaded[static_cast<std::size_t>(slot)] = true;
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

  // 3. Load resident samples 0..31 into slots 0..31, plus song samples from S2C +0x30..+0x4F into slots 0x20+
  std::uint16_t aramCursor = 0x5800u;

  auto loadSampleSlot = [&](std::uint8_t targetSlot, std::uint8_t sampleId) {
    const std::uint8_t masked = static_cast<std::uint8_t>(sampleId & 0x7Fu);
    if (masked >= 57 || targetSlot >= 64) return;
    const std::size_t ep = info.sampleTableOffset + static_cast<std::size_t>(masked) * 3u;
    if (ep + 3 > rom.size()) return;
    const std::uint32_t srel = static_cast<std::uint32_t>(rom[ep]) |
                               (static_cast<std::uint32_t>(rom[ep + 1]) << 8) |
                               (static_cast<std::uint32_t>(rom[ep + 2]) << 16);
    const std::size_t sfoff = info.sampleTableOffset + srel;
    if (sfoff + 8 > rom.size()) return;
    const std::uint16_t brrLen = readLe16(rom, sfoff);
    const std::uint16_t loopOff = readLe16(rom, sfoff + 2);
    std::memcpy(aram.data() + 0x08D2 + targetSlot * 4, rom.data() + sfoff + 4, 4);
    writeLe16(aram.data() + 0x0200 + targetSlot * 4, aramCursor);
    writeLe16(aram.data() + 0x0200 + targetSlot * 4 + 2,
              static_cast<std::uint16_t>(aramCursor + loopOff));
    if (brrLen > 0 && sfoff + 8 + brrLen <= rom.size() &&
        static_cast<std::size_t>(aramCursor) + brrLen <= 0x10000u) {
      std::memcpy(aram.data() + aramCursor, rom.data() + sfoff + 8, brrLen);
      aramCursor = static_cast<std::uint16_t>(aramCursor + brrLen);
    }
  };

  for (std::uint8_t sid = 0; sid < 32; ++sid) loadSampleSlot(sid, sid);
  for (int k = 0; k < 32; ++k) {
    const std::uint8_t sid = aram[0x4430 + k];
    if (sid == 0xFF) break;
    loadSampleSlot(static_cast<std::uint8_t>(0x20 + k), sid);
  }
  dsp[0x5D] = 0x02;
  return {buildSpcContainer(aram, dsp, 0x356E), {}};
}

base::Result<std::vector<LufiaRomSfxEntry>> listLufiaRomSoundEffects(
    std::span<const std::uint8_t> romBytes) {
  const LufiaRomInfo info = probeLufiaRom(romBytes);
  if (info.version == LufiaVersion::Unknown) {
    return {{},
            {base::Code::BadSignature,
             "not a recognized Lufia 1/2 (Estpolis Denki 1/2) SNES ROM"}};
  }
  const auto rom = romBytes.subspan(info.headerOffset);
  std::vector<LufiaRomSfxEntry> out;

  if (info.version == LufiaVersion::Lufia1) {
    constexpr std::uint32_t kSfxAramBase = 0x05E8u;
    constexpr std::uint32_t kDelta = 0x1000u - kSfxAramBase;
    if (info.driverRomOffset < kDelta) return {std::move(out), {}};
    const std::size_t sfxRomBase = info.driverRomOffset - kDelta;
    for (int i = 0; i < 64; ++i) {
      const std::uint16_t off = readLe16(rom, sfxRomBase + static_cast<std::size_t>(i) * 2u);
      if (off >= 0x0080u && kSfxAramBase + off < 0x1000u) {
        out.push_back(LufiaRomSfxEntry{i, static_cast<std::uint16_t>(kSfxAramBase + off)});
      }
    }
  } else {
    constexpr std::uint32_t kSfxAramBase = 0x09D2u;
    constexpr std::uint32_t kDelta = 0x3500u - kSfxAramBase;
    if (info.driverRomOffset < kDelta) return {std::move(out), {}};
    const std::size_t sfxRomBase = info.driverRomOffset - kDelta;
    for (int i = 0; i < 143; ++i) {
      const std::uint16_t off = readLe16(rom, sfxRomBase + static_cast<std::size_t>(i) * 2u);
      if (off >= 0x011Eu && kSfxAramBase + off < 0x3500u) {
        out.push_back(LufiaRomSfxEntry{i, static_cast<std::uint16_t>(kSfxAramBase + off)});
      }
    }
  }
  return {std::move(out), {}};
}

base::Result<std::vector<std::uint8_t>> buildLufiaSfxSpcFromRom(
    std::span<const std::uint8_t> romBytes, int sfxIndex) {
  const LufiaRomInfo info = probeLufiaRom(romBytes);
  if (info.version == LufiaVersion::Unknown) {
    return {{},
            {base::Code::BadSignature,
             "not a recognized Lufia 1/2 (Estpolis Denki 1/2) SNES ROM"}};
  }
  const auto list = listLufiaRomSoundEffects(romBytes);
  if (!list.ok()) return {{}, list.error};
  std::uint16_t targetAram = 0;
  bool found = false;
  for (const auto& e : *list) {
    if (e.index == sfxIndex) {
      targetAram = e.aramAddress;
      found = true;
      break;
    }
  }
  if (!found) return {{}, {base::Code::TrackOutOfRange, "Lufia SFX index out of range"}};

  const auto rom = romBytes.subspan(info.headerOffset);
  std::vector<std::uint8_t> aram(0x10000, 0);
  std::vector<std::uint8_t> dsp(0x80, 0);
  dsp[0x0C] = 0x7F;
  dsp[0x1C] = 0x7F;
  dsp[0x6C] = 0x20;

  if (info.version == LufiaVersion::Lufia1) {
    constexpr std::uint32_t kSfxAramBase = 0x05E8u;
    constexpr std::uint32_t kDelta = 0x1000u - kSfxAramBase;
    const std::size_t sfxRomBase = info.driverRomOffset - kDelta;
    std::memcpy(aram.data() + 0x1000, rom.data() + info.driverRomOffset, 0x1000);

    // Lufia 1 SFX entry layout: +0..+3 = 4 voice bytes (0xFF = unused), +4..+11 = 4 LE16 relative offsets.
    const std::size_t srcOff = sfxRomBase + (targetAram - kSfxAramBase);
    const std::size_t copyLen = std::min<std::size_t>(0x0A00u, (info.driverRomOffset + 0x1000u) - srcOff);
    if (copyLen < 12) {
      return {{}, {base::Code::CorruptHeader, "Lufia 1 SFX entry truncated"}};
    }
    std::memcpy(aram.data() + 0x2850, rom.data() + srcOff, copyLen);

    aram[0x2800] = 'S';
    aram[0x2801] = 'F';
    aram[0x2802] = 'C';
    aram[0x2803] = 0x3C;
    std::memcpy(aram.data() + 0x2804, "SFX         ", 12);
    std::memset(aram.data() + 0x2810, 0xFF, 8);

    std::uint16_t plCursor = 0x2830u;
    int activeTracks = 0;
    for (int v = 0; v < 4; ++v) {
      const std::uint8_t voice = rom[srcOff + v];
      const std::uint16_t rel = readLe16(rom, srcOff + 4 + static_cast<std::size_t>(v) * 2u);
      if (voice == 0xFFu || rel == 0xFFFFu || rel >= copyLen) continue;
      aram[0x2810 + activeTracks] = 0x00;
      writeLe16(aram.data() + 0x2820 + activeTracks * 2, plCursor);
      writeBe16(aram.data() + plCursor, static_cast<std::uint16_t>(0x2850u + rel));
      aram[plCursor + 2] = 0xFF;
      plCursor = static_cast<std::uint16_t>(plCursor + 3);
      ++activeTracks;
    }
    if (activeTracks == 0) {
      return {{}, {base::Code::CorruptHeader, "Lufia 1 SFX entry has no active voices"}};
    }

    std::uint16_t aramCursor = 0x6200;
    for (int s = 0; s < 64; ++s) {
      const std::size_t sp = info.sampleTableOffset + static_cast<std::size_t>(s) * 3u;
      if (sp + 3 > rom.size()) break;
      const std::uint8_t b0 = rom[sp], b1 = rom[sp + 1], b2 = rom[sp + 2];
      if (b2 < 0x09 || b2 > 0x1F || (b1 & 0x80u) == 0) break;
      const std::size_t sfoff =
          (static_cast<std::size_t>(b2 & 0x7Fu) << 15) |
          (static_cast<std::size_t>(b1 & 0x7Fu) << 8) | b0;
      if (sfoff + 8 > rom.size()) break;
      const std::uint16_t brrLen = readLe16(rom, sfoff);
      const std::uint16_t loopOff = readLe16(rom, sfoff + 2);
      std::memcpy(aram.data() + 0x6100 + s * 4, rom.data() + sfoff + 4, 4);
      writeLe16(aram.data() + 0x6000 + s * 4, aramCursor);
      writeLe16(aram.data() + 0x6000 + s * 4 + 2, static_cast<std::uint16_t>(aramCursor + loopOff));
      if (brrLen > 0 && sfoff + 8 + brrLen <= rom.size() &&
          static_cast<std::size_t>(aramCursor) + brrLen <= 0x10000u) {
        std::memcpy(aram.data() + aramCursor, rom.data() + sfoff + 8, brrLen);
        aramCursor = static_cast<std::uint16_t>(aramCursor + brrLen);
      }
    }
    dsp[0x5D] = 0x60;
    return {buildSpcContainer(aram, dsp, 0x16C3), {}};
  }

  // Lufia 2 SFX entry layout: +0 = trackCount (1..8), +1..+N = voice bytes, +1+N.. = N LE16 relative offsets.
  constexpr std::uint32_t kSfxAramBase = 0x09D2u;
  constexpr std::uint32_t kDelta = 0x3500u - kSfxAramBase;
  const std::size_t sfxRomBase = info.driverRomOffset - kDelta;
  std::memcpy(aram.data() + 0x3500, rom.data() + info.driverRomOffset, 0xF00);

  const std::size_t srcOff = sfxRomBase + (targetAram - kSfxAramBase);
  const std::size_t copyLen = std::min<std::size_t>(0x1000u, info.driverRomOffset - srcOff);
  if (copyLen < 4) {
    return {{}, {base::Code::CorruptHeader, "Lufia 2 SFX entry truncated"}};
  }
  const int trackCount = std::clamp<int>(rom[srcOff], 1, 8);
  const std::size_t headerLen = 1u + static_cast<std::size_t>(trackCount) * 3u;
  if (copyLen < headerLen) {
    return {{}, {base::Code::CorruptHeader, "Lufia 2 SFX header truncated"}};
  }
  std::memcpy(aram.data() + 0x4480, rom.data() + srcOff, copyLen);

  aram[0x4400] = 'S';
  aram[0x4401] = '2';
  aram[0x4402] = 'C';
  aram[0x4403] = 0x3C;
  std::memcpy(aram.data() + 0x4404, "SFX         ", 12);
  std::memset(aram.data() + 0x4410, 0xFF, 8);

  std::uint16_t plCursor = 0x4450u;
  int activeTracks = 0;
  for (int v = 0; v < trackCount; ++v) {
    const std::uint16_t rel = readLe16(
        rom, srcOff + 1u + static_cast<std::size_t>(trackCount) + static_cast<std::size_t>(v) * 2u);
    if (rel == 0xFFFFu || rel >= copyLen) continue;
    aram[0x4410 + activeTracks] = 0x00;
    writeLe16(aram.data() + 0x4420 + activeTracks * 2,
              static_cast<std::uint16_t>(plCursor - 0x4400u));
    writeBe16(aram.data() + plCursor, static_cast<std::uint16_t>(0x0080u + rel));
    aram[plCursor + 2] = 0xFF;
    plCursor = static_cast<std::uint16_t>(plCursor + 3);
    ++activeTracks;
  }
  if (activeTracks == 0) {
    return {{}, {base::Code::CorruptHeader, "Lufia 2 SFX entry has no active tracks"}};
  }

  std::uint16_t aramCursor = 0x5800u;
  for (std::uint8_t sid = 0; sid < 32; ++sid) {
    const std::size_t ep = info.sampleTableOffset + static_cast<std::size_t>(sid) * 3u;
    if (ep + 3 > rom.size()) break;
    const std::uint32_t srel = static_cast<std::uint32_t>(rom[ep]) |
                               (static_cast<std::uint32_t>(rom[ep + 1]) << 8) |
                               (static_cast<std::uint32_t>(rom[ep + 2]) << 16);
    const std::size_t sfoff = info.sampleTableOffset + srel;
    if (sfoff + 8 > rom.size()) break;
    const std::uint16_t brrLen = readLe16(rom, sfoff);
    const std::uint16_t loopOff = readLe16(rom, sfoff + 2);
    std::memcpy(aram.data() + 0x08D2 + sid * 4, rom.data() + sfoff + 4, 4);
    writeLe16(aram.data() + 0x0200 + sid * 4, aramCursor);
    writeLe16(aram.data() + 0x0200 + sid * 4 + 2, static_cast<std::uint16_t>(aramCursor + loopOff));
    if (brrLen > 0 && sfoff + 8 + brrLen <= rom.size() &&
        static_cast<std::size_t>(aramCursor) + brrLen <= 0x10000u) {
      std::memcpy(aram.data() + aramCursor, rom.data() + sfoff + 8, brrLen);
      aramCursor = static_cast<std::uint16_t>(aramCursor + brrLen);
    }
  }
  dsp[0x5D] = 0x02;
  return {buildSpcContainer(aram, dsp, 0x356E), {}};
}

}  // namespace akseq::codec::snes
