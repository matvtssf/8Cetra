// FF4 effect .spc export straight from the cartridge streams. See the header for what this is and is not.
#include "akseq/codec/snes/ff4_sfx_raw_spc.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace akseq::codec::snes {
namespace {

constexpr std::size_t kSpcHeaderBytes = 0x100;
constexpr std::size_t kSpcAramBytes = 0x10000;
constexpr std::size_t kSpcFileBytes = kSpcHeaderBytes + kSpcAramBytes + 0x80;
// Where the raw streams are written in the snapshot: after the eight-pointer header, in ARAM the base's
// own song bytes occupy. The base song is replaced wholesale, so this is free; the bound keeps the write
// below the driver's tables at $1900+ of the FF4 image and any captured sample data.
constexpr std::uint16_t kRawStreamAram = 0x2100;
constexpr std::size_t kRawStreamLimit = 0x400;

[[nodiscard]] std::uint16_t readU16(std::span<const std::uint8_t> bytes, std::size_t at) {
  return static_cast<std::uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

// V1 command operand counts, indexed by opcode (docs/24 section 2). Notes are 0x00-0xD1.
[[nodiscard]] int operandCount(std::uint8_t opcode) {
  switch (opcode) {
    case 0xD2: case 0xD3: case 0xD6: case 0xD7: case 0xD8: case 0xD9:
    case 0xF2: case 0xF3: case 0xF5:
      return 3;
    case 0xD5: case 0xF4:
      return 2;
    case 0xD4: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: case 0xE0:
      return 1;
    default:
      return 0;
  }
}

[[nodiscard]] bool isEnd(std::uint8_t opcode) { return opcode == 0xF1 || opcode >= 0xF7; }

}  // namespace

Ff4RawEffect readFf4EffectRawStreams(std::span<const std::uint8_t> rom, int effectIndex) {
  Ff4RawEffect out;
  if (effectIndex < 0 || effectIndex > 0x7F) {
    out.detail = "effect index out of range";
    return out;
  }
  const std::size_t entry = kFf4EffectTableRom + 4u * static_cast<std::size_t>(effectIndex);
  if (entry + 4u > rom.size() || kFf4EffectBankRom + kFf4EffectBankBytes > rom.size()) {
    out.detail = "the ROM is shorter than its effect table/bank";
    return out;
  }
  const std::uint16_t first = readU16(rom, entry);
  const std::uint16_t second = readU16(rom, entry + 2);
  // The driver's own empty-slot rule: equal words (and a null word) mean this voice is not used.
  const std::uint16_t words[2] = {first, second};
  for (std::uint16_t word : words) {
    if (word == 0 || word == first && word == second) {
      out.streams.emplace_back();
      continue;
    }
    if (word < kFf4EffectBankAram || word >= kFf4EffectBankAram + kFf4EffectBankBytes) {
      out.detail = "an effect stream pointer is outside the $B300 bank";
      out.streams.emplace_back();
      continue;
    }
    std::vector<std::uint8_t> stream;
    std::uint32_t at = static_cast<std::uint32_t>(kFf4EffectBankRom) + (word - kFf4EffectBankAram);
    bool ended = false;
    for (int guard = 0; guard < 0x1000; ++guard) {
      if (at >= rom.size()) break;
      const std::uint8_t opcode = rom[at];
      stream.push_back(opcode);
      const int operands = operandCount(opcode);
      for (int i = 0; i < operands && at + 1 + i < rom.size(); ++i) {
        stream.push_back(rom[at + 1 + static_cast<std::size_t>(i)]);
      }
      at += 1 + static_cast<std::uint32_t>(operands);
      if (isEnd(opcode)) {
        ended = true;
        break;
      }
    }
    if (!ended) out.detail = "an effect stream did not reach an End opcode";
    out.streams.push_back(std::move(stream));
  }
  return out;
}

bool patchFf4SpcWithRawEffect(std::vector<std::uint8_t>& spc, std::span<const std::uint8_t> rom,
                              int effectIndex, std::string* detail) {
  if (detail != nullptr) detail->clear();
  if (spc.size() != kSpcFileBytes) {
    if (detail != nullptr) *detail = "the snapshot is not the expected size";
    return false;
  }
  const Ff4RawEffect effect = readFf4EffectRawStreams(rom, effectIndex);
  std::size_t total = 0;
  for (const auto& stream : effect.streams) total += stream.size();
  if (total == 0 || total + 4 > kRawStreamLimit) {
    if (detail != nullptr) *detail = effect.detail.empty() ? "the effect has no streams to write" : effect.detail;
    return false;
  }
  // THE BANK IS NOT COPIED HERE, AND THAT IS DELIBERATE. The streams are executed from their relocated
  // ARAM addresses, and FF4 effect streams contain no absolute jumps into the bank (the V1 effect streams
  // end with F1/F7-FF only), so nothing executes from $B300. Copying the bank anyway clobbered whatever the
  // supplied base snapshot keeps at $B300 - for a song capture that can be sample data, which is exactly
  // the "pitches way off" and bleeding the user heard.
  //
  // THE VOICES ARE 6 AND 7. The game's `$15AD` effect-start routine starts its one or two voices from the
  // last slots (the live Mesen capture of Rosa's spell showed the sound on S-DSP voices 6 and 7), so the
  // header's track 6/7 pointers are used and ALL eight are zeroed first: leaving the base song's other six
  // track pointers in place made the base song play underneath the effect - the "sound effects bleeding
  // into each other" report.
  for (std::size_t i = 0; i < 8; ++i) {
    const std::size_t p = kSpcHeaderBytes + kFf4SongHeaderAram + i * 2u;
    spc[p] = 0;
    spc[p + 1] = 0;
  }
  std::uint32_t cursor = kRawStreamAram;
  for (std::size_t voice = 0; voice < 2; ++voice) {
    const std::uint16_t pointer = static_cast<std::uint16_t>(cursor);
    const std::size_t p = kSpcHeaderBytes + kFf4SongHeaderAram + (voice == 0 ? 6u : 7u) * 2u;
    spc[p] = static_cast<std::uint8_t>(pointer & 0xFF);
    spc[p + 1] = static_cast<std::uint8_t>(pointer >> 8);
    const auto& stream = effect.streams[voice];
    if (stream.empty()) continue;
    if (voice == 0) {
      // THE EFFECT STREAMS CARRY NO TEMPO COMMAND. In-game the effect runs on the song's driver tick, so
      // its speed comes from whatever tempo is already set; through the song-start loader in the base
      // snapshot, the captured mid-song tempo state is whatever the reference capture happened to hold.
      // Measured consequence of leaving it alone: the exported file plays at a crawl (the user's "1%
      // speed"). `$D2` with length 0 is FF4's instant tempo set (docs/24 section 2); 0x6F is the same
      // 120 BPM the model exporter's sequence uses (tempo = 277.78 * 0x6F / 256), so the raw file runs at
      // the speed the effect was authored for rather than an inherited capture artefact.
      const std::uint8_t tempo[4] = {0xD2, 0x00, 0x00, 0x6F};
      std::copy(tempo, tempo + 4,
                spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + cursor));
      cursor += 4;
    }
    std::copy(stream.begin(), stream.end(),
              spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + cursor));
    cursor += static_cast<std::uint32_t>(stream.size());
  }
  if (detail != nullptr) {
    char text[160];
    std::snprintf(text, sizeof text, "raw ROM streams: %zu + %zu byte(s) at ARAM $%04X",
                  effect.streams[0].size(), effect.streams[1].size(),
                  static_cast<unsigned>(kRawStreamAram));
    *detail = text;
  }
  return true;
}

}  // namespace akseq::codec::snes
