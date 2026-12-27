// Akao Sequencer -- Konami proprietary SNES SPC700 driver (V1-V6) reader & ROM route.
//
// Scanner patterns and opcode semantics follow VGMTrans `formats/KonamiSnes/*` (zlib), verified
// against all 15 Contra III (V1) and 20 Dracula X (V6) SPCs in `KonamiSNES/` (docs/252 §252.4).

#include "akseq/codec/snes/konami_spc.h"

#include "akseq/codec/snes/konami_lzss.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::codec::snes {
namespace {

using akao::Category;
using akao::Event;
using akao::Sequence;
using akao::Track;

constexpr std::size_t kAramSize = 0x10000u;
constexpr std::size_t kSpcSize = 0x100u + kAramSize + 0x80u;
constexpr std::uint8_t kPercussionNoteCount = 0x60u;

[[nodiscard]] std::uint16_t rd16Le(std::span<const std::uint8_t> buf, std::size_t at) noexcept {
  if (at + 1 >= buf.size()) return 0;
  return static_cast<std::uint16_t>(buf[at] | (static_cast<std::uint16_t>(buf[at + 1]) << 8));
}

struct Pattern {
  const char* bytes;
  const char* mask;
  std::size_t len;
};

[[nodiscard]] std::int32_t findPat(std::span<const std::uint8_t> buf, const Pattern& p) noexcept {
  if (p.len == 0 || buf.size() < p.len) return -1;
  const std::size_t limit = buf.size() - p.len;
  for (std::size_t i = 0; i <= limit; ++i) {
    bool ok = true;
    for (std::size_t j = 0; j < p.len; ++j) {
      if (p.mask[j] == 'x' && buf[i + j] != static_cast<std::uint8_t>(p.bytes[j])) {
        ok = false;
        break;
      }
    }
    if (ok) return static_cast<std::int32_t>(i);
  }
  return -1;
}

// --- VGMTrans KonamiSnesScanner patterns ---
constexpr Pattern kPtnHdrGG4{"\x8f\x00\x0a\x8f\x39\x0b\xcd\x00\xd8\x1c", "x??x??xxx?", 10};
constexpr Pattern kPtnListPNTB{
    "\xc4\x0c\x8f\x1b\x04\x8f\x05\x05\x8d\x05\xcf\x7a\x04\xda\x04\x8d"
    "\x00\xcd\x00\xf7\x04\xc4\x1a\xfc\xf7\x04\xc4\x06\xe4\x0c\x68\x41\xb0\x3b",
    "x?x??x??xxxx?x?xxxxx?x?xx?x?x?x?x?", 34};
constexpr Pattern kPtnListAXE{
    "\xe4\x0c\x8f\xe6\x04\x8f\x03\x05\x9c\x8d\x05\xcf\x7a\x04\xda\x04"
    "\x8d\x00\xcd\x00\xf7\x04\xc4\x20\xfc\xf7\x04\xc4\x06\xe4\x0c\x68"
    "\x4d\xb0\x5a\xcd\x0c\x68\x41\xb0\x4a",
    "x?x??x??xxxxx?x?xxxxx?x?xx?x?x?x?x?x?x?x?", 41};
constexpr Pattern kPtnListCNTR3{
    "\xe4\x0c\x8f\xe6\x04\x8f\x03\x05\x9c\x8d\x05\xcf\x7a\x04\xda\x04"
    "\x8d\x00\xcd\x00\xf7\x04\xc4\x20\xfc\xf7\x04\xc4\x06\xe4\x0c\x68"
    "\x60\xb0\x64\x68\x5c\x90\x0a",
    "x?x??x??xxxxx?x?xxxxx?x?xx?x?x?x?x?x?x?", 39};

constexpr Pattern kPtnVcmdGG4{"\x1c\xfd\xf6\xbc\x1a\x2d\xf6\xbb\x1a\x2d\xf6\xfb\x1a\xf0\x08",
                              "xxx??xx??xx??x?", 15};
constexpr Pattern kPtnVcmdCNTR3{
    "\x80\xa4\x04\x1c\xfd\xf6\xde\x0d\x2d\xf6\xdd\x0d\x2d\xdd\x5c\xfd\xf6\x27\x0e\xf0\x08",
    "xx?xxx??xx??xxxxx??x?", 21};

constexpr Pattern kPtn6xMDR2{
    "\xe4\x08\x8f\xde\x04\x68\xe0\xb0\x0c\x8f\x60\x04\x68\x62\x90\x05",
    "x?x??xxx?x??xxx?", 16};
constexpr Pattern kPtn6xCNTR3{"\xe4\x08\x8f\xdb\x04\x68\xe0\xb0\x0c\x68\x65\x90\x05",
                              "x?x??xxx?xx??", 13};

constexpr Pattern kPtnDirGG4{"\x8f\x5d\xf2\x8f\x04\xf3", "xxxx?x", 6};
constexpr Pattern kPtnDirCNTR3{"\xe8\x50\x8d\x5d\xcc\xf2\x00\xc5\xf3\x00", "x?xxxxxxxx", 10};

constexpr Pattern kPtnInstrJOP{
    "\x09\x11\x10\x68\x24\xb0\x0c\x8f\xa0\x04\x8f\x05\x05\x3f\xf5\x17"
    "\x5f\x12\x15\xa8\x24\x2d\xec\xe0\x01\xf6\x8a\x05\xc4\x04\xf6\x8b"
    "\x05\xc4\x05\xae\x3f\xf5\x17\x5f\x12\x15",
    "x??x?xxx??x??x??x??x?xx??x??x?x??x?xx??x??", 42};
constexpr Pattern kPtnInstrGP{
    "\x09\x11\x10\xfd\xf4\xd1\xd0\x2d\xdd\x68\x1f\xb0\x0c\x8f\x68\x04"
    "\x8f\x05\x05\x3f\x31\x14\x5f\x45\x11\xa8\x1f\x2d\xeb\x25\xf6\x58"
    "\x05\xc4\x04\xf6\x59\x05\xc4\x05\xae\x3f\x31\x14\x5f\x45\x11",
    "x??xx?x?xx?xxx??x??x??x??x?xx?x??x?x??x?xx??x??", 47};
constexpr Pattern kPtnInstrGG4{
    "\x09\x11\x10\xfd\xf5\xa1\x01\xd0\x27\xdd\x68\x28\xb0\x0c\x8f\x3c"
    "\x04\x8f\x0a\x05\x3f\xee\x1b\x5f\xe2\x18\xa8\x28\x2d\xeb\x25\xf6"
    "\x20\x0a\xc4\x04\xf6\x21\x0a\xc4\x05\xae\x3f\xee\x1b\x5f\xe2\x18",
    "x??xx??x?xx?xxx??x??x??x??x?xx?x??x?x??x?xx??x??", 48};
constexpr Pattern kPtnInstrPNTB{
    "\x09\x1a\x11\x68\xf0\xb0\xda\x68\x1d\xb0\x0c\x8f\x00\x04\x8f\x07"
    "\x05\x3f\x3e\x13\x5f\x61\x10\xa8\x1d\x2d\xeb\x24\xf6\xf4\x06\xc4"
    "\x04\xf6\xf5\x06\xc4\x05\xae\x3f\x3e\x13\x5f\x61\x10\x8f\xe8\x04"
    "\x8f\x07\x05\x1c\x1c\x1c\x8d\x00\x7a\x04\xda\x04",
    "x??x?x?x?xxx??x??x??x??x?xx?x??x?x??x?xx??x??x??x??xxxxxx?x?", 60};
constexpr Pattern kPtnInstrCNTR3{
    "\x09\x20\x17\xd5\x97\x02\x68\x19\xb0\x04\x68\x14\xb0\x11\xe8\x36"
    "\xc4\x04\xe8\x06\xc4\x05\xf5\x97\x02\x3f\x36\x0f\x5f\x8c\x0c\xe5"
    "\x05\x02\x1c\xfd\xf6\x28\x06\xc4\x04\xf6\x29\x06\xc4\x05\xf5\x97"
    "\x02\x80\xa8\x14\x3f\x36\x0f\x5f\x8c\x0c\xe8\xfe\xc4\x04\xe8\x06"
    "\xc4\x05\xf5\x97\x02\x8d\x08\xcf\x7a\x04\xda\x04",
    "x??x??x?xxx?xxx?x?x?x?x??x??x??x??xxx??x?x??x?x??xx?x??x??x?x?x?x?x??xxxx?x?", 76};
constexpr Pattern kPtnPercGG4{"\x8f\xe6\x04\x8f\x0d\x05\x8d\x07\xcf\x7a\x04\xda\x04",
                              "x??x??xxxx?x?", 13};
// Dracula X resident SFX 3-byte table loader: `mov $04,#lo; mov $05,#hi; mov y,#3; mul ya; addw ya,$04; movw $04,ya`.
constexpr Pattern kPtnSfxTableMul3{"\x8f\xf2\x04\x8f\x0c\x05\x8d\x03\xcf\x7a\x04\xda\x04",
                                    "x?xx?xxxxx?x?", 13};

// Validate sample DIR entry for instrument/percussion scanning.
[[nodiscard]] bool isValidDirEntry(std::span<const std::uint8_t> aram,
                                   std::uint16_t dirPage, std::uint8_t srcn) noexcept {
  if (srcn == 0xFFu) return false;
  const std::uint32_t at = (static_cast<std::uint32_t>(dirPage) << 8) +
                           static_cast<std::uint32_t>(srcn) * 4u;
  if (at + 4 > aram.size()) return false;
  const std::uint16_t start = rd16Le(aram, at);
  const std::uint16_t loop = rd16Le(aram, at + 2);
  if (start < 0x0100u || start >= 0xFFF0u || loop >= 0xFFF0u) return false;
  if (start < at + 4 || start > loop || ((loop - start) % 9u) != 0) return false;
  return true;
}

[[nodiscard]] bool isValidInstrHeader(std::span<const std::uint8_t> aram,
                                      KonamiSnesVersion ver, std::uint32_t addr,
                                      std::uint16_t dirPage) noexcept {
  const std::uint32_t sz = konamiUsesLegacyInstrumentLayout(ver) ? 8u : 7u;
  if (addr + sz > aram.size()) return false;
  return isValidDirEntry(aram, dirPage, aram[addr]);
}

[[nodiscard]] std::uint8_t percussionPanLimit(KonamiSnesVersion ver) noexcept {
  return konamiUsesLegacyPanRange(ver) ? 0x14u : 0x28u;
}

[[nodiscard]] bool isValidPercHeader(std::span<const std::uint8_t> aram,
                                     KonamiSnesVersion ver, std::uint32_t addr,
                                     std::uint16_t dirPage) noexcept {
  if (!isValidInstrHeader(aram, ver, addr, dirPage)) return false;
  const bool legacy = konamiUsesLegacyInstrumentLayout(ver);
  const std::uint8_t pan = aram[addr + (legacy ? 6u : 5u)];
  const std::uint8_t vol = aram[addr + (legacy ? 7u : 6u)];
  if (pan > percussionPanLimit(ver) || vol > 0x7Fu) return false;
  const std::int8_t rawKey = static_cast<std::int8_t>(aram[addr + 1]);
  const std::int8_t tuning = static_cast<std::int8_t>(aram[addr + 2]);
  const int key = (tuning >= 0) ? rawKey : (rawKey - 1);
  return key >= -40 && key <= 40;
}

[[nodiscard]] KonamiSnesSong::Instrument parseInstrRow(std::span<const std::uint8_t> aram,
                                                       KonamiSnesVersion ver,
                                                       std::uint32_t addr) noexcept {
  KonamiSnesSong::Instrument ins;
  const bool legacy = konamiUsesLegacyInstrumentLayout(ver);
  const std::uint32_t sz = legacy ? 8u : 7u;
  if (addr + sz > aram.size()) return ins;
  ins.srcn = aram[addr];
  ins.rawKey = static_cast<std::int8_t>(aram[addr + 1]);
  ins.tuning = static_cast<std::int8_t>(aram[addr + 2]);
  ins.adsr1 = aram[addr + 3];
  ins.adsr2 = aram[addr + 4];
  ins.gain = legacy ? aram[addr + 5] : aram[addr + 4];
  ins.pan = aram[addr + (legacy ? 6u : 5u)];
  ins.vol = aram[addr + (legacy ? 7u : 6u)];
  ins.valid = true;
  return ins;
}

// Compute operand width table for the given KonamiSnes version.
// Pitfall (docs/252 §252.4): V5/V6 ARAM length table reports (3,3,1) for ($F1,$F3,$FC) because
// those handlers call readNextByte internally; true stream widths are (5,5,2).
void buildOperandWidths(std::span<const std::uint8_t> aram, const KonamiSnesProbe& probe,
                        std::array<std::int8_t, 256>& widths) noexcept {
  widths.fill(-1);
  // $60-$7F defaults
  widths[0x60] = 0;  // PercussionOn
  widths[0x61] = 0;  // PercussionOff
  if (probe.version == KonamiSnesVersion::V1) {
    widths[0x62] = 1;
    widths[0x63] = 1;
    widths[0x64] = 2;
    for (int b = 0x65; b <= 0x7F; ++b) widths[static_cast<std::size_t>(b)] = 0;
  } else {
    widths[0x62] = 1;  // Gain
    for (int b = 0x63; b <= 0x7F; ++b) widths[static_cast<std::size_t>(b)] = 0;
  }
  // Read $E0-$FF from driver table if valid, then enforce VGMTrans semantic overrides.
  if (probe.vcmdLengthTableAram != 0 && probe.vcmdLenItemSize > 0) {
    const std::uint32_t tbl = probe.vcmdLengthTableAram;
    const std::uint32_t stride = probe.vcmdLenItemSize;
    for (std::uint32_t i = 0; i < 32u; ++i) {
      const std::uint32_t at = tbl + (probe.vcmd6xCount + i) * stride;
      if (at < aram.size()) widths[0xE0u + i] = static_cast<std::int8_t>(aram[at]);
    }
  }
  // Canonical semantic overrides (always safe for V1-V6).
  widths[0xE0] = 1;  // Rest
  widths[0xE1] = 2;  // Tie
  widths[0xE2] = 1;  // ProgramChange
  widths[0xE3] = 1;  // Pan
  widths[0xE4] = 3;  // Vibrato
  widths[0xE5] = 3;  // RandomPitch
  widths[0xE6] = 0;  // LoopStart
  widths[0xE7] = 3;  // LoopEnd
  widths[0xE8] = 0;  // LoopStart2
  widths[0xE9] = 3;  // LoopEnd2
  widths[0xEA] = 1;  // Tempo
  widths[0xEB] = 2;  // TempoFade
  widths[0xEC] = 1;  // Transpose
  widths[0xEE] = 1;  // Volume
  widths[0xEF] = 2;  // VolumeFade
  widths[0xF0] = 1;  // Portamento
  widths[0xF2] = 1;  // Tuning
  widths[0xF4] = 3;  // Echo
  widths[0xF5] = 3;  // EchoParam
  widths[0xF6] = 0;  // VoltaStart
  widths[0xF7] = 0;  // VoltaEnd
  widths[0xF8] = 2;  // PanFade
  widths[0xF9] = 1;  // VibratoFade
  widths[0xFA] = 3;  // AdsrGain / Unknown3
  widths[0xFB] = 1;  // Adsr2 / Unknown1
  widths[0xFD] = 2;  // Goto
  widths[0xFE] = 2;  // Call
  widths[0xFF] = 0;  // End
  if (probe.version == KonamiSnesVersion::V1) {
    widths[0xED] = 3;  // Unknown3
    widths[0xF1] = 3;  // PitchEnvV1
    widths[0xF3] = 3;  // PitchSlideV1
    widths[0xFC] = 4;  // ConditionalJumpV1
  } else if (probe.version == KonamiSnesVersion::V2) {
    widths[0xED] = 3;
    widths[0xF1] = 3;
    widths[0xF3] = 3;  // V2 variable (6 when length != 0)
    widths[0xFC] = 2;  // LinearPitchEnvV2
  } else if (probe.version == KonamiSnesVersion::V3) {
    widths[0xED] = 3;
    widths[0xF1] = 3;
    widths[0xF3] = 3;  // V2 variable
    widths[0xFC] = 2;
  } else if (probe.version == KonamiSnesVersion::V4) {
    widths[0xED] = 3;
    widths[0xF1] = 3;
    widths[0xF3] = 3;  // V2 variable
    widths[0xFC] = 2;  // ProgChangeVol
  } else {
    // V5 / V6 (Dracula X, Ganbare Goemon 3, Animaniacs).
    widths[0xED] = 1;  // Adsr1
    widths[0xF1] = 5;  // PitchEnvV2
    widths[0xF3] = 5;  // PitchSlideV3
    widths[0xFC] = 2;  // ProgChangeVol
  }
}

[[nodiscard]] int computeNoteDuration(KonamiSnesVersion ver, std::uint8_t len,
                                      std::uint8_t durRate) noexcept {
  const std::uint8_t maxRate = konamiNoteDurRateMax(ver);
  if (durRate >= maxRate) return std::max<int>(len, 1);
  if (ver == KonamiSnesVersion::V1) {
    if (durRate >= 100u) return std::max<int>(static_cast<int>(len) - 1, 1);
    return std::max<int>((static_cast<int>(len) * durRate) / 100, 1);
  }
  if (durRate >= 0x7Du) return std::max<int>(static_cast<int>(len) - 1, 1);
  return std::max<int>((static_cast<int>(len) * (static_cast<int>(durRate) << 1)) >> 8, 1);
}

[[nodiscard]] int trackCountForHeader(std::span<const std::uint8_t> aram,
                                      std::uint16_t headerAram) noexcept {
  if (headerAram + 2 > aram.size()) return 0;
  int count = 8;
  for (int t = 0; t < count; ++t) {
    const std::uint16_t tp = rd16Le(aram, headerAram + static_cast<std::size_t>(t) * 2u);
    if (tp < headerAram || tp >= 0xFFF0u) return 0;
    const int delta = static_cast<int>(tp - headerAram);
    if (delta < count * 2) count = delta / 2;
  }
  return std::clamp(count, 0, 8);
}

[[nodiscard]] std::vector<std::uint8_t> wrapContra3Spc(std::span<const std::uint8_t> aram,
                                                       const char* title) {
  std::vector<std::uint8_t> spc(kSpcSize, 0);
  static constexpr const char* kMagic = "SNES-SPC700 Sound File Data v0.30";
  std::memcpy(spc.data(), kMagic, 33);
  spc[0x21] = 0x1A;
  spc[0x22] = 0x1A;
  spc[0x23] = 0x1A;
  spc[0x24] = 30;
  if (title != nullptr) {
    std::memcpy(spc.data() + 0x2E, title, std::min<std::size_t>(std::strlen(title), 32));
  }
  static constexpr const char* kGame = "Contra III: The Alien Wars";
  std::memcpy(spc.data() + 0x4E, kGame, std::strlen(kGame));
  std::memcpy(spc.data() + 0x100, aram.data(), kAramSize);
  std::uint8_t* dsp = spc.data() + 0x10100;
  dsp[0x0C] = 0x7F;
  dsp[0x1C] = 0x7F;
  dsp[0x2C] = 0x3C;
  dsp[0x3C] = 0x50;
  dsp[0x0D] = 0x46;
  dsp[0x5D] = 0x50;
  dsp[0x6C] = 0x00;
  dsp[0x6D] = 0xD8;
  dsp[0x7D] = 0x05;
  return spc;
}

[[nodiscard]] std::uint64_t fnv1a64(std::span<const std::uint8_t> bytes) noexcept {
  std::uint64_t h = 0xCBF29CE484222325ULL;
  for (std::uint8_t b : bytes) {
    h ^= static_cast<std::uint64_t>(b);
    h *= 0x100000001B3ULL;
  }
  return h;
}

[[nodiscard]] const char* contra3TitleForHeader(std::span<const std::uint8_t> h) noexcept {
  if (h.size() < 16) return nullptr;
  switch (fnv1a64(h.subspan(0, 16))) {
    case 0xBB1867C4CA1DD09FULL: return "Red Falcon's Revenge";
    case 0x589556AA96EDFA2EULL: return "Ground Zero";
    case 0xD4C3893B6C055100ULL: return "Point of Entry / Tearing Up the Turnpike";
    case 0x22EC9DD760519995ULL: return "Neo Kobe Steel Factory";
    case 0x8A18BDBF91F59CEEULL: return "Road Warriors";
    case 0x532094A810A05EAAULL: return "Nesting in the Sands";
    case 0x461E30AED7B6B6A4ULL: return "Invasion";
    case 0xB181C4A861B993DAULL: return "Casualty of War";
    case 0xCB7098D859DFB468ULL: return "Mission Accomplished";
    case 0x49177D56A3AE712CULL: return "No Man's Land";
    case 0x19C0F2A86285693AULL: return "The Final Gauntlet";
    case 0xF2EFCD489946D282ULL: return "Cease Fire";
    default: return nullptr;
  }
}

}  // namespace

KonamiSnesProbe probeKonamiSnesSpc(std::span<const std::uint8_t> aram,
                                    std::span<const std::uint8_t> dsp) {
  KonamiSnesProbe probe;
  if (aram.size() < kAramSize) {
    probe.reason = "ARAM smaller than 64 KiB";
    return probe;
  }

  std::int32_t ofs = -1;
  if ((ofs = findPat(aram, kPtnHdrGG4)) >= 0) {
    probe.hasSongList = false;
    probe.songHeaderCodeOffset = static_cast<std::uint16_t>(ofs);
    probe.songHeaderAram =
        static_cast<std::uint16_t>(aram[ofs + 1] | (static_cast<std::uint16_t>(aram[ofs + 4]) << 8));
    probe.vcmdLenItemSize = 2;
  } else if ((ofs = findPat(aram, kPtnListPNTB)) >= 0) {
    probe.hasSongList = true;
    probe.songListAram =
        static_cast<std::uint16_t>(aram[ofs + 3] | (static_cast<std::uint16_t>(aram[ofs + 6]) << 8));
    probe.primarySongIndex = aram[ofs + 31];
    probe.vcmdLenItemSize = 1;
  } else if ((ofs = findPat(aram, kPtnListAXE)) >= 0) {
    probe.hasSongList = true;
    probe.songListAram =
        static_cast<std::uint16_t>(aram[ofs + 3] | (static_cast<std::uint16_t>(aram[ofs + 6]) << 8));
    probe.primarySongIndex = aram[ofs + 32];
    probe.vcmdLenItemSize = 2;
  } else if ((ofs = findPat(aram, kPtnListCNTR3)) >= 0) {
    probe.hasSongList = true;
    probe.songListAram =
        static_cast<std::uint16_t>(aram[ofs + 3] | (static_cast<std::uint16_t>(aram[ofs + 6]) << 8));
    probe.primarySongIndex = aram[ofs + 32];
    probe.vcmdLenItemSize = 1;
  } else {
    probe.reason = "no Konami SNES song header or song list pattern found";
    return probe;
  }

  std::int32_t vcmdOfs = -1;
  if ((vcmdOfs = findPat(aram, kPtnVcmdGG4)) >= 0) {
    probe.vcmdLengthTableAram = rd16Le(aram, static_cast<std::size_t>(vcmdOfs) + 11);
    probe.vcmd6xCount = 0;
  } else if ((vcmdOfs = findPat(aram, kPtnVcmdCNTR3)) >= 0) {
    probe.vcmdLengthTableAram = rd16Le(aram, static_cast<std::size_t>(vcmdOfs) + 17);
    if (findPat(aram, kPtn6xCNTR3) >= 0) {
      probe.vcmd6xCount = 5;
    } else if (findPat(aram, kPtn6xMDR2) >= 0) {
      probe.vcmd6xCount = 2;
    } else {
      probe.reason = "Konami SNES vcmd 6x branch pattern not found";
      return probe;
    }
  } else {
    probe.reason = "Konami SNES vcmd jump table pattern not found";
    return probe;
  }

  if (probe.vcmdLengthTableAram + (probe.vcmd6xCount + 0x20u) * probe.vcmdLenItemSize >= kAramSize) {
    probe.reason = "Konami SNES vcmd length table lies outside ARAM";
    return probe;
  }

  if (probe.hasSongList) {
    if (probe.vcmd6xCount == 5) {
      probe.version = KonamiSnesVersion::V1;
    } else if (probe.vcmd6xCount == 2) {
      probe.version = KonamiSnesVersion::V2;
    } else {
      probe.version = KonamiSnesVersion::V3;
    }
  } else {
    const std::uint32_t edOff = probe.vcmdLengthTableAram + (0xEDu - 0xE0u) * probe.vcmdLenItemSize;
    const std::uint32_t fcOff = probe.vcmdLengthTableAram + (0xFCu - 0xE0u) * probe.vcmdLenItemSize;
    if (aram[edOff] == 3) {
      probe.version = KonamiSnesVersion::V4;
    } else if (aram[fcOff] == 2) {
      probe.version = KonamiSnesVersion::V5;
    } else {
      probe.version = KonamiSnesVersion::V6;
    }
  }

  if (probe.hasSongList) {
    std::uint8_t idx = probe.primarySongIndex;
    for (int guard = 0; guard < 32; ++guard) {
      const std::uint32_t entry = probe.songListAram + static_cast<std::uint32_t>(idx) * 5u;
      if (entry + 5 > kAramSize) break;
      const std::uint16_t hdr = rd16Le(aram, entry + 3);
      if (hdr != 0) {
        probe.songHeaderAram = hdr;
        break;
      }
      ++idx;
    }
  }

  // DIR page: pattern first, DSP $5D fallback (essential for Dracula X where 13/20 SPCs overwrite boot code).
  std::int32_t dirOfs = -1;
  if ((dirOfs = findPat(aram, kPtnDirGG4)) >= 0) {
    probe.dirPage = aram[static_cast<std::size_t>(dirOfs) + 4];
  } else if ((dirOfs = findPat(aram, kPtnDirCNTR3)) >= 0) {
    probe.dirPage = aram[static_cast<std::size_t>(dirOfs) + 1];
  } else if (dsp.size() > 0x5Du) {
    probe.dirPage = dsp[0x5Du];
  } else {
    probe.reason = "Konami SNES DIR page not found";
    return probe;
  }

  // Instrument tables.
  std::int32_t insOfs = -1;
  if ((insOfs = findPat(aram, kPtnInstrJOP)) >= 0) {
    probe.commonInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 8] | (static_cast<std::uint16_t>(aram[insOfs + 11]) << 8));
    probe.firstBankedInstr = aram[insOfs + 4];
    probe.currentBankAddr = rd16Le(aram, static_cast<std::size_t>(insOfs) + 23);
    probe.instrBanksTableAram = rd16Le(aram, static_cast<std::size_t>(insOfs) + 26);
    probe.bankedInstrTableAram =
        rd16Le(aram, probe.instrBanksTableAram + aram[probe.currentBankAddr]);
    const std::int32_t perc = findPat(aram, kPtnPercGG4);
    if (perc >= 0) {
      probe.percInstrTableAram = static_cast<std::uint16_t>(
          aram[perc + 1] | (static_cast<std::uint16_t>(aram[perc + 4]) << 8));
    }
  } else if ((insOfs = findPat(aram, kPtnInstrGP)) >= 0) {
    probe.commonInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 14] | (static_cast<std::uint16_t>(aram[insOfs + 17]) << 8));
    probe.firstBankedInstr = aram[insOfs + 10];
    probe.currentBankAddr = aram[static_cast<std::size_t>(insOfs) + 29];
    probe.instrBanksTableAram = rd16Le(aram, static_cast<std::size_t>(insOfs) + 31);
    probe.bankedInstrTableAram =
        rd16Le(aram, probe.instrBanksTableAram + aram[probe.currentBankAddr]);
    const std::int32_t perc = findPat(aram, kPtnPercGG4);
    if (perc >= 0) {
      probe.percInstrTableAram = static_cast<std::uint16_t>(
          aram[perc + 1] | (static_cast<std::uint16_t>(aram[perc + 4]) << 8));
    }
  } else if ((insOfs = findPat(aram, kPtnInstrGG4)) >= 0) {
    probe.commonInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 15] | (static_cast<std::uint16_t>(aram[insOfs + 18]) << 8));
    probe.firstBankedInstr = aram[insOfs + 11];
    probe.currentBankAddr = aram[static_cast<std::size_t>(insOfs) + 30];
    probe.instrBanksTableAram = rd16Le(aram, static_cast<std::size_t>(insOfs) + 32);
    probe.bankedInstrTableAram =
        rd16Le(aram, probe.instrBanksTableAram + aram[probe.currentBankAddr]);
    const std::int32_t perc = findPat(aram, kPtnPercGG4);
    if (perc >= 0) {
      probe.percInstrTableAram = static_cast<std::uint16_t>(
          aram[perc + 1] | (static_cast<std::uint16_t>(aram[perc + 4]) << 8));
    }
  } else if ((insOfs = findPat(aram, kPtnInstrPNTB)) >= 0) {
    probe.commonInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 12] | (static_cast<std::uint16_t>(aram[insOfs + 15]) << 8));
    probe.firstBankedInstr = aram[insOfs + 8];
    probe.currentBankAddr = aram[static_cast<std::size_t>(insOfs) + 27];
    probe.instrBanksTableAram = rd16Le(aram, static_cast<std::size_t>(insOfs) + 29);
    probe.bankedInstrTableAram =
        rd16Le(aram, probe.instrBanksTableAram + aram[probe.currentBankAddr]);
    probe.percInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 46] | (static_cast<std::uint16_t>(aram[insOfs + 49]) << 8));
  } else if ((insOfs = findPat(aram, kPtnInstrCNTR3)) >= 0) {
    probe.commonInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 15] | (static_cast<std::uint16_t>(aram[insOfs + 19]) << 8));
    probe.firstBankedInstr = aram[insOfs + 11];
    probe.currentBankAddr = rd16Le(aram, static_cast<std::size_t>(insOfs) + 32);
    probe.instrBanksTableAram = rd16Le(aram, static_cast<std::size_t>(insOfs) + 37);
    probe.bankedInstrTableAram =
        rd16Le(aram, probe.instrBanksTableAram + static_cast<std::size_t>(aram[probe.currentBankAddr]) * 2u);
    probe.percInstrTableAram = static_cast<std::uint16_t>(
        aram[insOfs + 59] | (static_cast<std::uint16_t>(aram[insOfs + 63]) << 8));
  } else {
    probe.reason = "Konami SNES instrument table pattern not found";
    return probe;
  }

  // Resident SFX table detection.
  if (probe.hasSongList && probe.primarySongIndex > 0) {
    probe.sfxTableAram = probe.songListAram;
    probe.sfxEntryBytes = 5;
    probe.sfxCount = probe.primarySongIndex;
  } else {
    const std::int32_t sfxOfs = findPat(aram, kPtnSfxTableMul3);
    if (sfxOfs >= 0) {
      probe.sfxTableAram = static_cast<std::uint16_t>(
          aram[sfxOfs + 1] | (static_cast<std::uint16_t>(aram[sfxOfs + 4]) << 8));
      probe.sfxEntryBytes = 3;
      probe.sfxCount = 128;
    }
  }

  probe.isKonami = true;
  return probe;
}

base::Result<KonamiSnesSong> decodeKonamiSnesAram(std::span<const std::uint8_t> aram,
                                                  std::span<const std::uint8_t> dsp,
                                                  const KonamiSnesProbe& probe,
                                                  std::uint16_t overrideHeaderAram) {
  if (aram.size() < kAramSize) {
    return {.error = {.code = base::Code::TooSmall, .detail = "konami snes: ARAM < 64 KiB"}};
  }
  if (!probe.isKonami || probe.version == KonamiSnesVersion::Unknown) {
    return {.error = {.code = base::Code::UnsupportedVersion,
                      .detail = probe.reason.empty() ? "not Konami SNES" : probe.reason}};
  }
  const std::uint16_t headerAram = overrideHeaderAram != 0 ? overrideHeaderAram : probe.songHeaderAram;
  const int nTracks = trackCountForHeader(aram, headerAram);
  if (nTracks <= 0) {
    return {.error = {.code = base::Code::CorruptHeader,
                      .detail = "konami snes: invalid sequence header track pointers"}};
  }

  std::array<std::int8_t, 256> widths{};
  buildOperandWidths(aram, probe, widths);

  KonamiSnesSong song;
  song.probe = probe;
  song.sequence.driver = akao::SourceDriver::KonamiSnes;
  song.sequence.konamiVersion = static_cast<std::uint8_t>(probe.version);
  song.sequence.ppqn = 48;
  song.sequence.tracks.resize(static_cast<std::size_t>(nTracks));
  song.trackLoopStartTick.assign(static_cast<std::size_t>(nTracks), -1);
  song.trackLoopEndTick.assign(static_cast<std::size_t>(nTracks), -1);

  // Baseline echo state from captured DSP registers.
  if (dsp.size() >= 0x80u) {
    song.sequence.snesEcho.present = true;
    song.sequence.snesEcho.delay = dsp[0x7Du] & 0x0Fu;
    song.sequence.snesEcho.feedback = dsp[0x0Du];
    song.sequence.snesEcho.volume = dsp[0x2Cu];
    song.sequence.snesEcho.volumeSplit = true;
    song.sequence.snesEcho.volumeLeft = static_cast<std::int8_t>(dsp[0x2Cu]);
    song.sequence.snesEcho.volumeRight = static_cast<std::int8_t>(dsp[0x3Cu]);
    for (int i = 0; i < 8; ++i) {
      song.sequence.snesEcho.fir[static_cast<std::size_t>(i)] = dsp[0x0Fu + static_cast<std::size_t>(i) * 0x10u];
    }
    song.sequence.snesEcho.routingMask = dsp[0x4Du];
    song.sequence.snesEcho.enabled = (dsp[0x6Cu] & 0x20u) == 0;
    song.sequence.snesEcho.source = "Konami SNES snapshot DSP registers";
  }

  // Parse melodic instrument tables.
  const std::uint32_t instrSz = konamiUsesLegacyInstrumentLayout(probe.version) ? 8u : 7u;
  song.instruments.resize(128);
  for (int i = 0; i < 128; ++i) {
    const std::uint32_t base = (i < probe.firstBankedInstr)
                                   ? static_cast<std::uint32_t>(probe.commonInstrTableAram) +
                                         static_cast<std::uint32_t>(i) * instrSz
                                   : static_cast<std::uint32_t>(probe.bankedInstrTableAram) +
                                         static_cast<std::uint32_t>(i - probe.firstBankedInstr) * instrSz;
    if (base + instrSz > kAramSize) break;
    if (!isValidInstrHeader(aram, probe.version, base, probe.dirPage)) {
      if (i < probe.firstBankedInstr) continue;
      break;
    }
    song.instruments[static_cast<std::size_t>(i)] = parseInstrRow(aram, probe.version, base);
  }

  // Parse percussion table (up to 0x60 entries).
  if (probe.percInstrTableAram != 0) {
    const std::uint8_t panLim = percussionPanLimit(probe.version);
    const bool legacy = konamiUsesLegacyInstrumentLayout(probe.version);
    for (std::uint8_t note = 0; note < kPercussionNoteCount; ++note) {
      const std::uint32_t addr = probe.percInstrTableAram + static_cast<std::uint32_t>(note) * instrSz;
      if (addr + instrSz > kAramSize) break;
      if (!isValidPercHeader(aram, probe.version, addr, probe.dirPage)) {
        const std::uint8_t pan = aram[addr + (legacy ? 6u : 5u)];
        if (pan > panLim) break;
        const std::int8_t rawKey = static_cast<std::int8_t>(aram[addr + 1]);
        const std::int8_t tuning = static_cast<std::int8_t>(aram[addr + 2]);
        const int key = (tuning >= 0) ? rawKey : (rawKey - 1);
        if (key < -40 || key > 40) break;
        continue;
      }
      song.percussion.push_back(KonamiSnesSong::PercInstrument{note, parseInstrRow(aram, probe.version, addr)});
    }
  }

  const std::uint8_t durMax = konamiNoteDurRateMax(probe.version);
  bool sawHeadTempo = false;
  int totalNotes = 0;

  for (int t = 0; t < nTracks; ++t) {
    const std::uint16_t startPc = rd16Le(aram, headerAram + static_cast<std::size_t>(t) * 2u);
    Track& trk = song.sequence.tracks[static_cast<std::size_t>(t)];
    std::uint32_t pc = startPc;
    std::int32_t tick = 0;
    std::uint8_t noteLen = 0;
    std::uint8_t durRate = durMax;
    bool percussion = false;
    bool prevSlurred = false;
    int prevKey = -1;
    int transpose = 0;
    std::uint32_t subRet = 0;
    bool inSub = false;
    std::uint32_t loopRet[2] = {0, 0};
    int loopCnt[2] = {0, 0};
    int loopVolDelta[2] = {0, 0};
    int loopPitchDelta[2] = {0, 0};
    std::uint32_t voltaStart = 0;
    std::uint32_t voltaEnd = 0;
    bool voltaToStart = false;
    bool voltaToNext = false;

    std::map<std::uint32_t, std::int32_t> visitedTick;
    using StateKey = std::tuple<std::uint32_t, int, int, std::uint32_t, bool, bool, std::uint32_t, std::uint32_t>;
    std::set<StateKey> seenStates;

    auto emitCtrl = [&](std::uint32_t opAt, std::uint8_t op, Category cat, const char* mn,
                        std::initializer_list<std::uint8_t> raw, std::int32_t delta = 0) {
      Event e;
      e.opcode = op;
      e.category = cat;
      e.mnemonic = mn;
      e.tick = tick;
      e.offset = opAt;
      e.deltaTime = delta;
      e.operandBytes = static_cast<std::uint8_t>(raw.size());
      std::size_t k = 0;
      for (std::uint8_t v : raw) {
        if (k < e.raw.size()) e.raw[k++] = v;
      }
      if (e.operandBytes == 1) {
        e.operand = e.raw[0];
        e.signedOperand = static_cast<std::int8_t>(e.raw[0]);
      } else if (e.operandBytes >= 2) {
        e.operand = e.raw[0] | (static_cast<std::uint32_t>(e.raw[1]) << 8);
      }
      trk.events.push_back(e);
      tick += delta;
    };

    bool hitDrum = false;
    bool hitMelody = false;

    for (int step = 0; step < 60000 && pc < kAramSize; ++step) {
      const StateKey sk{pc, loopCnt[0], loopCnt[1], inSub ? subRet : 0,
                        voltaToStart, voltaToNext, voltaStart, voltaEnd};
      if (!seenStates.insert(sk).second && visitedTick.count(pc) != 0) {
        song.trackLoopStartTick[static_cast<std::size_t>(t)] = visitedTick[pc];
        song.trackLoopEndTick[static_cast<std::size_t>(t)] = tick;
        trk.loops = true;
        break;
      }
      if (visitedTick.find(pc) == visitedTick.end()) {
        visitedTick[pc] = tick;
      }

      const std::uint32_t opAt = pc;
      const std::uint8_t status = aram[pc++];

      // Note ($00..$5F or $80..$DF)
      if ((status & 0x7Fu) < 0x60u) {
        const bool hasLen = (status & 0x80u) == 0;
        const std::uint8_t rawKey = static_cast<std::uint8_t>(status & 0x7Fu);
        if (hasLen) {
          if (pc >= kAramSize) break;
          noteLen = aram[pc++];
        }
        if (pc >= kAramSize) break;
        std::uint8_t vel = aram[pc++];
        if ((vel & 0x80u) == 0) {
          durRate = std::min<std::uint8_t>(vel, durMax);
          if (pc >= kAramSize) break;
          vel = aram[pc++];
        }
        vel &= 0x7Fu;
        if (vel == 0) vel = 1;
        const int effVel = std::clamp<int>(vel + loopVolDelta[0] + loopVolDelta[1], 1, 127);
        const int dur = computeNoteDuration(probe.version, noteLen, durRate);
        const bool isTie = prevSlurred && (static_cast<int>(rawKey) == prevKey);
        const bool slurred = (durRate >= durMax) && !percussion;
        const int key = percussion ? static_cast<int>(rawKey)
                                   : std::clamp<int>(static_cast<int>(rawKey) + transpose, 0, 127);

        Event e;
        e.opcode = status;
        e.category = isTie ? Category::Tie : Category::Note;
        e.mnemonic = isTie ? "Tie" : (percussion ? "Percussion" : "Note");
        e.tick = tick;
        e.offset = opAt;
        e.deltaTime = noteLen;
        e.duration = dur;
        e.key = key;
        e.velocity = effVel;
        e.operandBytes = 3;
        e.raw = {durRate,
                 static_cast<std::uint8_t>(slurred ? 1 : 0),
                 static_cast<std::uint8_t>((prevSlurred && !percussion) ? 1 : 0)};
        trk.events.push_back(e);
        tick += noteLen;
        if (!isTie) {
          ++totalNotes;
          prevKey = rawKey;
          if (percussion) hitDrum = true;
          else hitMelody = true;
        }
        prevSlurred = slurred;
        continue;
      }

      // Control / Loop / End
      if (status == 0x60u) {
        percussion = true;
        emitCtrl(opAt, status, Category::Control, "PercussionOn", {});
      } else if (status == 0x61u) {
        percussion = false;
        emitCtrl(opAt, status, Category::Control, "PercussionOff", {});
      } else if (status == 0x62u && probe.version != KonamiSnesVersion::V1) {
        if (pc >= kAramSize) break;
        const std::uint8_t g = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "Gain", {g});
      } else if (status >= 0x70u && status <= 0x7Fu &&
                 (probe.version == KonamiSnesVersion::V5 || probe.version == KonamiSnesVersion::V6)) {
        emitCtrl(opAt, status, Category::Control, "InstantTuning", {static_cast<std::uint8_t>(status & 0x0Fu)});
      } else if (status == 0xE0u) {
        if (pc >= kAramSize) break;
        noteLen = aram[pc++];
        Event e;
        e.opcode = status;
        e.category = Category::Rest;
        e.mnemonic = "Rest";
        e.tick = tick;
        e.offset = opAt;
        e.deltaTime = noteLen;
        e.key = -1;
        e.operandBytes = 1;
        e.raw[0] = noteLen;
        trk.events.push_back(e);
        tick += noteLen;
        prevSlurred = false;
      } else if (status == 0xE1u) {
        if (pc + 2 > kAramSize) break;
        noteLen = aram[pc++];
        durRate = std::min<std::uint8_t>(aram[pc++], durMax);
        const int dur = computeNoteDuration(probe.version, noteLen, durRate);
        Event e;
        e.opcode = status;
        e.category = Category::Tie;
        e.mnemonic = "Tie";
        e.tick = tick;
        e.offset = opAt;
        e.deltaTime = noteLen;
        e.duration = dur;
        e.operandBytes = 2;
        e.raw = {noteLen, durRate};
        trk.events.push_back(e);
        tick += noteLen;
        if (prevSlurred) prevSlurred = (durRate >= durMax);
      } else if (status == 0xE2u) {
        if (pc >= kAramSize) break;
        const std::uint8_t prog = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "ProgramChange", {prog});
      } else if (status == 0xE3u) {
        if (pc >= kAramSize) break;
        const std::uint8_t pan = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "Pan", {pan});
      } else if (status == 0xE4u) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t a = aram[pc++], b = aram[pc++], c = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "Vibrato", {a, b, c});
      } else if (status == 0xE5u) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t a = aram[pc++], b = aram[pc++], c = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "RandomPitch", {a, b, c});
      } else if (status == 0xE6u) {
        loopRet[0] = pc;
        emitCtrl(opAt, status, Category::Loop, "LoopStart", {});
      } else if (status == 0xE7u) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t times = aram[pc++];
        const std::int8_t vd = static_cast<std::int8_t>(aram[pc++]);
        const std::int8_t pd = static_cast<std::int8_t>(aram[pc++]);
        emitCtrl(opAt, status, Category::Loop, "LoopEnd",
                 {times, static_cast<std::uint8_t>(vd), static_cast<std::uint8_t>(pd)});
        if (times == 0) {
          song.trackLoopStartTick[static_cast<std::size_t>(t)] =
              visitedTick.count(loopRet[0]) ? visitedTick[loopRet[0]] : 0;
          song.trackLoopEndTick[static_cast<std::size_t>(t)] = tick;
          trk.loops = true;
          break;
        }
        ++loopCnt[0];
        if (loopCnt[0] != times && loopRet[0] != 0) {
          loopVolDelta[0] += vd;
          loopPitchDelta[0] += pd;
          pc = loopRet[0];
        } else {
          loopCnt[0] = 0;
          loopVolDelta[0] = 0;
          loopPitchDelta[0] = 0;
        }
        {
          const std::int16_t lp256 =
              static_cast<std::int16_t>((loopPitchDelta[0] + loopPitchDelta[1]) * 8);
          emitCtrl(opAt, status, Category::Control, "LoopPitchDelta",
                   {static_cast<std::uint8_t>(lp256 & 0xFFu),
                    static_cast<std::uint8_t>((static_cast<std::uint16_t>(lp256) >> 8) & 0xFFu)});
        }
      } else if (status == 0xE8u) {
        loopRet[1] = pc;
        emitCtrl(opAt, status, Category::Loop, "LoopStart2", {});
      } else if (status == 0xE9u) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t times = aram[pc++];
        const std::int8_t vd = static_cast<std::int8_t>(aram[pc++]);
        const std::int8_t pd = static_cast<std::int8_t>(aram[pc++]);
        emitCtrl(opAt, status, Category::Loop, "LoopEnd2",
                 {times, static_cast<std::uint8_t>(vd), static_cast<std::uint8_t>(pd)});
        if (times == 0) {
          song.trackLoopStartTick[static_cast<std::size_t>(t)] =
              visitedTick.count(loopRet[1]) ? visitedTick[loopRet[1]] : 0;
          song.trackLoopEndTick[static_cast<std::size_t>(t)] = tick;
          trk.loops = true;
          break;
        }
        ++loopCnt[1];
        if (loopCnt[1] != times && loopRet[1] != 0) {
          loopVolDelta[1] += vd;
          loopPitchDelta[1] += pd;
          pc = loopRet[1];
        } else {
          loopCnt[1] = 0;
          loopVolDelta[1] = 0;
          loopPitchDelta[1] = 0;
        }
        {
          const std::int16_t lp256 =
              static_cast<std::int16_t>((loopPitchDelta[0] + loopPitchDelta[1]) * 8);
          emitCtrl(opAt, status, Category::Control, "LoopPitchDelta",
                   {static_cast<std::uint8_t>(lp256 & 0xFFu),
                    static_cast<std::uint8_t>((static_cast<std::uint16_t>(lp256) >> 8) & 0xFFu)});
        }
      } else if (status == 0xEAu) {
        if (pc >= kAramSize) break;
        const std::uint8_t tm = aram[pc++];
        if (!sawHeadTempo) {
          song.headTempo = tm;
          song.headBpm = konamiBpmFor(probe.version, tm);
          sawHeadTempo = true;
        }
        emitCtrl(opAt, status, Category::Tempo, "Tempo", {tm});
      } else if (status == 0xEBu) {
        if (pc + 2 > kAramSize) break;
        const std::uint8_t a = aram[pc++], b = aram[pc++];
        emitCtrl(opAt, status, Category::Tempo, "TempoFade", {a, b});
      } else if (status == 0xECu) {
        if (pc >= kAramSize) break;
        const std::int8_t tr = static_cast<std::int8_t>(aram[pc++]);
        transpose = tr;
        emitCtrl(opAt, status, Category::Control, "Transpose", {static_cast<std::uint8_t>(tr)});
      } else if (status == 0xEEu) {
        if (pc >= kAramSize) break;
        const std::uint8_t vol = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "Volume", {vol});
      } else if (status == 0xEFu) {
        if (pc + 2 > kAramSize) break;
        const std::uint8_t a = aram[pc++], b = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "VolumeFade", {a, b});
      } else if (status == 0xF0u) {
        if (pc >= kAramSize) break;
        const std::uint8_t p = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "Portamento", {p});
      } else if (status == 0xF2u) {
        if (pc >= kAramSize) break;
        const std::uint8_t tu = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "Tuning", {tu});
      } else if (status == 0xF4u) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t eon = aram[pc++], vl = aram[pc++], vr = aram[pc++];
        song.sequence.snesEcho.present = true;
        song.sequence.snesEcho.enabled = eon != 0;
        song.sequence.snesEcho.routingMask = eon;
        song.sequence.snesEcho.volume = vl;
        song.sequence.snesEcho.volumeSplit = true;
        song.sequence.snesEcho.volumeLeft = static_cast<std::int8_t>(vl);
        song.sequence.snesEcho.volumeRight = static_cast<std::int8_t>(vr);
        emitCtrl(opAt, status, Category::Control, "Echo", {eon, vl, vr});
      } else if (status == 0xF5u) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t edl = aram[pc++], efb = aram[pc++], a3 = aram[pc++];
        song.sequence.snesEcho.present = true;
        song.sequence.snesEcho.delay = edl & 0x0Fu;
        song.sequence.snesEcho.feedback = efb;
        emitCtrl(opAt, status, Category::Control, "EchoParam", {edl, efb, a3});
      } else if (status == 0xF6u) {
        voltaStart = pc;
        voltaToStart = false;
        voltaToNext = false;
        emitCtrl(opAt, status, Category::Loop, "VoltaStart", {});
      } else if (status == 0xF7u) {
        emitCtrl(opAt, status, Category::Loop, "VoltaEnd", {});
        if (voltaToStart) {
          voltaToStart = false;
          voltaToNext = true;
          voltaEnd = pc;
          pc = voltaStart;
        } else if (voltaToNext) {
          voltaToStart = true;
          voltaToNext = false;
          pc = voltaEnd;
        } else {
          voltaToStart = true;
        }
      } else if (status == 0xF8u) {
        if (pc + 2 > kAramSize) break;
        const std::uint8_t a = aram[pc++], b = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "PanFade", {a, b});
      } else if (status == 0xF9u) {
        if (pc >= kAramSize) break;
        const std::uint8_t len = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "VibratoFade", {len});
      } else if (status == 0xFDu) {
        if (pc + 2 > kAramSize) break;
        const std::uint16_t dst = rd16Le(aram, pc);
        pc += 2;
        emitCtrl(opAt, status, Category::Jump, "Goto",
                 {static_cast<std::uint8_t>(dst & 0xFFu), static_cast<std::uint8_t>(dst >> 8)});
        if (visitedTick.count(dst) != 0) {
          song.trackLoopStartTick[static_cast<std::size_t>(t)] = visitedTick[dst];
          song.trackLoopEndTick[static_cast<std::size_t>(t)] = tick;
          trk.loops = true;
          break;
        }
        pc = dst;
      } else if (status == 0xFEu) {
        if (pc + 2 > kAramSize) break;
        const std::uint16_t dst = rd16Le(aram, pc);
        pc += 2;
        emitCtrl(opAt, status, Category::Loop, "Call",
                 {static_cast<std::uint8_t>(dst & 0xFFu), static_cast<std::uint8_t>(dst >> 8)});
        subRet = pc;
        inSub = true;
        pc = dst;
      } else if (status == 0xFFu) {
        if (inSub) {
          emitCtrl(opAt, status, Category::Loop, "EndPattern", {});
          inSub = false;
          pc = subRet;
        } else {
          emitCtrl(opAt, status, Category::End, "End", {});
          trk.reachedEnd = true;
          break;
        }
      } else if (status == 0xFCu && probe.version == KonamiSnesVersion::V1) {
        if (pc + 4 > kAramSize) break;
        const std::uint16_t dst = rd16Le(aram, pc);
        pc += 4;
        emitCtrl(opAt, status, Category::Jump, "ConditionalJump",
                 {static_cast<std::uint8_t>(dst & 0xFFu), static_cast<std::uint8_t>(dst >> 8)});
        if (visitedTick.count(dst) != 0) {
          song.trackLoopStartTick[static_cast<std::size_t>(t)] = visitedTick[dst];
          song.trackLoopEndTick[static_cast<std::size_t>(t)] = tick;
          trk.loops = true;
          break;
        }
        pc = dst;
      } else if (status == 0xFCu &&
                 (probe.version == KonamiSnesVersion::V4 || probe.version == KonamiSnesVersion::V5 ||
                  probe.version == KonamiSnesVersion::V6)) {
        if (pc + 2 > kAramSize) break;
        const std::uint8_t vol = aram[pc++], prog = aram[pc++];
        emitCtrl(opAt, status, Category::Control, "ProgramChangeVol", {vol, prog});
      } else if (status == 0xF3u &&
                 (probe.version == KonamiSnesVersion::V2 || probe.version == KonamiSnesVersion::V3 ||
                  probe.version == KonamiSnesVersion::V4)) {
        if (pc + 3 > kAramSize) break;
        const std::uint8_t d = aram[pc++], len = aram[pc++], note = aram[pc++];
        if (len != 0) {
          if (pc + 3 > kAramSize) break;
          pc += 3;
        }
        emitCtrl(opAt, status, Category::Control, "PitchSlide", {d, len, note});
      } else {
        const std::int8_t w = widths[status];
        if (w < 0 || pc + static_cast<std::size_t>(w) > kAramSize) {
          return {.error = {.code = base::Code::UndefinedOpcode,
                            .detail = "konami snes: unknown or truncated opcode"}};
        }
        std::uint8_t ops[5] = {};
        for (int i = 0; i < w && i < 5; ++i) ops[i] = aram[pc + static_cast<std::size_t>(i)];
        pc += static_cast<std::size_t>(w);
        const char* mn = (status == 0xED) ? "Adsr1"
                         : (status == 0xF1) ? "PitchEnvelope"
                         : (status == 0xF3) ? "PitchSlide"
                         : (status == 0xFA) ? "AdsrGain"
                         : (status == 0xFB) ? "Adsr2"
                                            : "Unknown";
        Event e;
        e.opcode = status;
        e.category = Category::Control;
        e.mnemonic = mn;
        e.tick = tick;
        e.offset = opAt;
        const std::uint8_t stored =
            static_cast<std::uint8_t>(std::min<int>(w, static_cast<int>(e.raw.size())));
        e.operandBytes = stored;
        for (std::uint8_t i = 0; i < stored; ++i) e.raw[i] = ops[i];
        if (w == 5) {
          const std::uint16_t delta =
              static_cast<std::uint16_t>(ops[3] | (static_cast<std::uint16_t>(ops[4]) << 8));
          e.operand = delta;
          e.signedOperand = static_cast<std::int16_t>(delta);
        } else if (w == 1) {
          e.operand = ops[0];
          e.signedOperand = static_cast<std::int8_t>(ops[0]);
        }
        trk.events.push_back(e);
      }
    }

    trk.endTick = tick;
    trk.voiceKind = (hitDrum && !hitMelody) ? akao::VoiceKind::Percussion : akao::VoiceKind::Melodic;
    if (song.loopStartTick < 0 && song.trackLoopStartTick[static_cast<std::size_t>(t)] >= 0) {
      song.loopStartTick = song.trackLoopStartTick[static_cast<std::size_t>(t)];
      song.loopEndTick = song.trackLoopEndTick[static_cast<std::size_t>(t)];
    }
  }

  song.sequence.noteCount = totalNotes;
  if (totalNotes == 0 && overrideHeaderAram == 0 && probe.sfxTableAram != 0 &&
      aram.size() >= 0x32u) {
    // SFX fanfare capture (e.g. Dracula X `91 Chosen Fate.spc`): the music header holds empty
    // `70 FF` tracks while the active SFX is running in zero-page `$30..$3F`.
    const std::uint16_t zp30 = rd16Le(aram, 0x30u);
    if (zp30 >= 0x0100u && zp30 < kAramSize) {
      std::uint16_t bestHdr = 0;
      std::uint16_t bestDist = 0x100u;
      for (const KonamiSnesSfx& sfx : scanKonamiSnesSfx(aram, probe)) {
        if (sfx.headerAram < zp30) {
          const std::uint16_t dist = static_cast<std::uint16_t>(zp30 - sfx.headerAram);
          if (dist < bestDist) {
            bestDist = dist;
            bestHdr = sfx.headerAram;
          }
        }
      }
      if (bestHdr != 0) {
        auto sfxRes = decodeKonamiSnesAram(aram, dsp, probe, bestHdr);
        if (sfxRes.ok() && sfxRes.value.sequence.noteCount > 0) return sfxRes;
      }
    }
  }
  return {.value = std::move(song), .error = {}};
}

base::Result<KonamiSnesSong> decodeKonamiSnesSpc(std::span<const std::uint8_t> spcBytes) {
  if (spcBytes.size() < kSpcSize) {
    return {.error = {.code = base::Code::CorruptHeader,
                      .detail = "konami snes: file smaller than 66048 bytes"}};
  }
  const auto aram = spcBytes.subspan(0x100u, kAramSize);
  const auto dsp = spcBytes.subspan(0x10100u, 0x80u);
  const KonamiSnesProbe probe = probeKonamiSnesSpc(aram, dsp);
  if (!probe.isKonami) {
    return {.error = {.code = base::Code::UnsupportedVersion, .detail = probe.reason}};
  }
  auto res = decodeKonamiSnesAram(aram, dsp, probe);
  if (res.ok() && spcBytes.size() >= 0x4Eu) {
    char nameBuf[33] = {};
    std::memcpy(nameBuf, spcBytes.data() + 0x2E, 32);
    std::string nm(nameBuf);
    while (!nm.empty() && (nm.back() == ' ' || nm.back() == '\0')) nm.pop_back();
    res.value.songName = std::move(nm);
  }
  return res;
}

std::vector<KonamiSnesSfx> scanKonamiSnesSfx(std::span<const std::uint8_t> aram,
                                              const KonamiSnesProbe& probe) {
  std::vector<KonamiSnesSfx> out;
  if (!probe.isKonami || probe.sfxTableAram == 0 || probe.sfxEntryBytes == 0 ||
      aram.size() < kAramSize) {
    return out;
  }
  if (probe.sfxEntryBytes == 5) {
    // V1-V3 song list entries 0..primarySongIndex-1 (Contra III: 93 valid headers).
    for (int i = 0; i < probe.sfxCount; ++i) {
      const std::uint32_t at = probe.sfxTableAram + static_cast<std::uint32_t>(i) * 5u;
      if (at + 5 > kAramSize) break;
      const std::uint16_t hdr = rd16Le(aram, at + 3);
      if (hdr < 0x0800u || hdr >= 0x4000u) continue;
      const int trks = trackCountForHeader(aram, hdr);
      if (trks <= 0) continue;
      out.push_back(KonamiSnesSfx{i, hdr, aram[at + 2], trks});
    }
  } else if (probe.sfxEntryBytes == 3) {
    // V4-V6 3-byte SFX table [flags, ptrLo, ptrHi] (Dracula X $0CF2: 77 valid headers).
    for (int i = 1; i < probe.sfxCount; ++i) {
      const std::uint32_t at = probe.sfxTableAram + static_cast<std::uint32_t>(i) * 3u;
      if (at + 3 > kAramSize) break;
      const std::uint8_t flags = aram[at];
      const std::uint16_t hdr = rd16Le(aram, at + 1);
      if (hdr < 0x1D00u || hdr >= 0x3400u) break;
      const int trks = trackCountForHeader(aram, hdr);
      if (trks <= 0) break;
      out.push_back(KonamiSnesSfx{i, hdr, flags, trks});
    }
  }
  return out;
}

base::Result<std::vector<std::uint8_t>> buildKonamiSnesSfxSpc(
    std::span<const std::uint8_t> baseSpc, std::uint16_t sfxHeaderAram) {
  if (baseSpc.size() < kSpcSize) {
    return {.error = {.code = base::Code::CorruptHeader,
                      .detail = "konami snes sfx: base SPC smaller than 66048 bytes"}};
  }
  std::vector<std::uint8_t> out(baseSpc.begin(), baseSpc.end());
  std::span<std::uint8_t> aram(out.data() + 0x100u, kAramSize);
  const auto dsp = std::span<const std::uint8_t>(out.data() + 0x10100u, 0x80u);
  const KonamiSnesProbe probe = probeKonamiSnesSpc(aram, dsp);
  if (!probe.isKonami) {
    return {.error = {.code = base::Code::UnsupportedVersion, .detail = probe.reason}};
  }
  if (trackCountForHeader(aram, sfxHeaderAram) <= 0) {
    return {.error = {.code = base::Code::CorruptHeader,
                      .detail = "konami snes sfx: target address is not a valid header"}};
  }
  if (probe.hasSongList) {
    const std::uint32_t entry = probe.songListAram + static_cast<std::uint32_t>(probe.primarySongIndex) * 5u;
    if (entry + 5 > kAramSize) {
      return {.error = {.code = base::Code::TrackOutOfRange,
                        .detail = "konami snes sfx: song list entry out of ARAM"}};
    }
    aram[entry + 3] = static_cast<std::uint8_t>(sfxHeaderAram & 0xFFu);
    aram[entry + 4] = static_cast<std::uint8_t>((sfxHeaderAram >> 8) & 0xFFu);
  } else {
    const std::size_t ofs = probe.songHeaderCodeOffset;
    if (ofs + 5 > kAramSize) {
      return {.error = {.code = base::Code::TrackOutOfRange,
                        .detail = "konami snes sfx: header code offset out of ARAM"}};
    }
    aram[ofs + 1] = static_cast<std::uint8_t>(sfxHeaderAram & 0xFFu);
    aram[ofs + 4] = static_cast<std::uint8_t>((sfxHeaderAram >> 8) & 0xFFu);
  }
  return {.value = std::move(out), .error = {}};
}

// ---------------------------------------------------------------------------
// Contra III: The Alien Wars (V1) LoROM cartridge route (docs/252 §252.2)
// ---------------------------------------------------------------------------

namespace {

constexpr std::size_t kC3BootScriptOff = 0x2F55Du;
constexpr std::size_t kC3ScriptPtrTblOff = 0x2F360u;
constexpr int kC3ScriptCount = 20;

[[nodiscard]] bool probeContra3Boot(std::span<const std::uint8_t> rom,
                                    std::vector<std::uint8_t>& aramOut,
                                    KonamiSnesProbe& probeOut) {
  if (rom.size() < 0x100000u) return false;
  // Verify script at 0x2F55D starts with `FE FF 00 50 CA A8 1A`.
  if (kC3BootScriptOff + 9 > rom.size()) return false;
  if (rd16Le(rom, kC3BootScriptOff) != 0xFFFEu ||
      rd16Le(rom, kC3BootScriptOff + 2) != 0x5000u) {
    return false;
  }
  aramOut.assign(kAramSize, 0);
  auto r = runKonamiUploadScript(rom, kC3BootScriptOff, aramOut);
  if (!r.ok()) return false;
  std::array<std::uint8_t, 0x80> fakeDsp{};
  fakeDsp[0x5Du] = 0x50u;
  probeOut = probeKonamiSnesSpc(aramOut, fakeDsp);
  return probeOut.isKonami && probeOut.version == KonamiSnesVersion::V1;
}

}  // namespace

bool isKonamiSnesRom(std::span<const std::uint8_t> romBytes) {
  std::vector<std::uint8_t> aram;
  KonamiSnesProbe probe;
  return probeContra3Boot(romBytes, aram, probe);
}

base::Result<std::vector<KonamiRomSong>> scanKonamiRomSongs(
    std::span<const std::uint8_t> romBytes) {
  std::vector<std::uint8_t> bootAram;
  KonamiSnesProbe probe;
  if (!probeContra3Boot(romBytes, bootAram, probe)) {
    return {.error = {.code = base::Code::UnsupportedVersion,
                      .detail = "not a Contra III (Konami V1) ROM"}};
  }
  auto inspectScriptBank = [&](std::size_t scriptOff, bool& hasDir, std::uint8_t& bankIdx) {
    hasDir = false;
    bankIdx = 0;
    if (scriptOff + 9 <= romBytes.size() && rd16Le(romBytes, scriptOff) == 0xFFFEu &&
        rd16Le(romBytes, scriptOff + 2) == 0x5000u && romBytes[scriptOff + 6] == 0x1Du) {
      hasDir = true;
      const std::uint16_t srcAddr = rd16Le(romBytes, scriptOff + 4);
      if (srcAddr >= 0x8002u) {
        const std::uint32_t b = (static_cast<std::uint32_t>(srcAddr) - 0x8002u) / 0x102u;
        bankIdx = static_cast<std::uint8_t>(std::min<std::uint32_t>(b, 6u));
      }
    }
  };

  std::vector<KonamiRomSong> songs;
  std::set<std::uint32_t> seenScripts;
  std::map<std::array<std::uint8_t, 16>, std::size_t> seenHeaderIdx;
  std::vector<bool> songHasDir;

  for (int i = 0; i < kC3ScriptCount; ++i) {
    const std::uint16_t ptr = rd16Le(romBytes, kC3ScriptPtrTblOff + static_cast<std::size_t>(i) * 2u);
    if (ptr < 0xF3A0u || ptr >= 0xF55Du) continue;
    std::size_t scriptOff = konamiLoRomToFileOffset(ptr, 0x05u);
    if (scriptOff == static_cast<std::size_t>(-1) || scriptOff >= romBytes.size()) continue;
    // Contra III song scripts start with a 2-byte prefix (`02 00`) before `FE FF 00 50 ...`.
    if (scriptOff + 4 <= romBytes.size() && rd16Le(romBytes, scriptOff) == 0x0002u &&
        rd16Le(romBytes, scriptOff + 2) == 0xFFFEu) {
      scriptOff += 2;
    }
    if (!seenScripts.insert(static_cast<std::uint32_t>(scriptOff)).second) continue;

    bool hasDir = false;
    std::uint8_t bankIdx = 0;
    inspectScriptBank(scriptOff, hasDir, bankIdx);

    std::vector<std::uint8_t> aram = bootAram;
    auto run = runKonamiUploadScript(romBytes, scriptOff, aram);
    if (!run.ok()) continue;
    const int nTrk = trackCountForHeader(aram, 0x3000u);
    if (nTrk <= 0) continue;

    std::array<std::uint8_t, 16> hdrKey{};
    std::memcpy(hdrKey.data(), aram.data() + 0x3000u, 16);
    const auto dup = seenHeaderIdx.find(hdrKey);
    if (dup != seenHeaderIdx.end()) {
      // Prefer the upload script that carries its own $5000 DIR + $B08E BRR bank over BGM-only duplicates.
      if (hasDir && !songHasDir[dup->second]) {
        songs[dup->second].scriptOffset = static_cast<std::uint32_t>(scriptOff);
        songs[dup->second].bankIndex = bankIdx;
        songHasDir[dup->second] = true;
      }
      continue;
    }

    KonamiRomSong s;
    s.index = static_cast<int>(songs.size());
    s.scriptOffset = static_cast<std::uint32_t>(scriptOff);
    s.bankIndex = bankIdx;
    const char* title = contra3TitleForHeader(hdrKey);
    if (title != nullptr) {
      s.title = title;
    } else {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "Song %02d", s.index + 1);
      s.title = buf;
    }
    seenHeaderIdx.emplace(hdrKey, songs.size());
    songHasDir.push_back(hasDir);
    songs.push_back(std::move(s));
  }
  if (songs.empty()) {
    return {.error = {.code = base::Code::NoSequence,
                      .detail = "konami snes rom: no valid song scripts found"}};
  }
  return {.value = std::move(songs), .error = {}};
}

base::Result<std::vector<KonamiSnesSfx>> locateKonamiRomSfx(
    std::span<const std::uint8_t> romBytes) {
  std::vector<std::uint8_t> bootAram;
  KonamiSnesProbe probe;
  if (!probeContra3Boot(romBytes, bootAram, probe)) {
    return {.error = {.code = base::Code::UnsupportedVersion,
                      .detail = "not a Contra III (Konami V1) ROM"}};
  }
  return {.value = scanKonamiSnesSfx(bootAram, probe), .error = {}};
}

base::Result<std::vector<std::uint8_t>> buildKonamiRomSongSpc(
    std::span<const std::uint8_t> romBytes, int songIndex) {
  auto list = scanKonamiRomSongs(romBytes);
  if (!list.ok()) return {.error = list.error};
  if (songIndex < 0 || static_cast<std::size_t>(songIndex) >= list.value.size()) {
    return {.error = {.code = base::Code::NoSequence,
                      .detail = "konami snes rom: song index out of range"}};
  }
  std::vector<std::uint8_t> aram;
  KonamiSnesProbe probe;
  if (!probeContra3Boot(romBytes, aram, probe)) {
    return {.error = {.code = base::Code::UnsupportedVersion,
                      .detail = "konami snes rom: boot script failed"}};
  }
  const KonamiRomSong& song = list.value[static_cast<std::size_t>(songIndex)];
  auto run = runKonamiUploadScript(romBytes, song.scriptOffset, aram);
  if (!run.ok()) return {.error = run.error};
  // Select the song's banked instrument table (0..6) so instruments >= 20 resolve accurately.
  if (probe.currentBankAddr != 0 && probe.currentBankAddr < kAramSize) {
    aram[probe.currentBankAddr] = song.bankIndex;
  }
  // Point active song slot to $3000 so decodeKonamiSnesSpc picks it up cleanly.
  const std::uint32_t entry = probe.songListAram + static_cast<std::uint32_t>(probe.primarySongIndex) * 5u;
  if (entry + 5 <= kAramSize) {
    aram[entry + 3] = 0x00u;
    aram[entry + 4] = 0x30u;
  }
  return {.value = wrapContra3Spc(aram, song.title.c_str()), .error = {}};
}

base::Result<std::vector<std::uint8_t>> buildKonamiRomSfxSpc(
    std::span<const std::uint8_t> romBytes, std::uint16_t sfxHeaderAram) {
  std::vector<std::uint8_t> aram;
  KonamiSnesProbe probe;
  if (!probeContra3Boot(romBytes, aram, probe)) {
    return {.error = {.code = base::Code::UnsupportedVersion,
                      .detail = "not a Contra III (Konami V1) ROM"}};
  }
  auto baseSpc = wrapContra3Spc(aram, "SFX");
  return buildKonamiSnesSfxSpc(baseSpc, sfxHeaderAram);
}

}  // namespace akseq::codec::snes
