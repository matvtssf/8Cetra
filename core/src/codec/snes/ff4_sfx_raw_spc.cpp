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
  if (total == 0) {
    if (detail != nullptr) *detail = effect.detail.empty() ? "the effect has no streams" : effect.detail;
    return false;
  }
  // ---- RUN THE GAME'S OWN SFX START ROUTINE, NOT THE MUSIC TRACK PATH ----
  //
  // The previous version relocated the two streams into the song header's tracks and let the song-start
  // loader play them as music. That is not how the game starts an effect: the driver's `$15AD` routine
  // reads the effect id, indexes the effect table at ARAM $FD00, points the effect voice slots at the
  // ORIGINAL bank streams ($B300+), sets the effect voice state and DSP flags, then returns to the main
  // loop. Playing the same bytes as music tracks left the driver's effect state (and the sample/tuning
  // path) wrong, which is what the user heard as a pitch curve that was too steep and cycling the pitch
  // register - the slide's absolute period offset was being applied in a state it was not authored for.
  //
  // The supplied FF4 base snapshot already has the driver, the effect table ($FD00) and the effect bank
  // ($B300) exactly as the game boots them (verified byte-for-byte against the ROM here), so the routine
  // only needs to be entered once with the effect id. A copy of `$15AD` is placed in free ARAM, its
  // CPU-handshake prologue is replaced by a branch past it, its `MOV A,$F5` ("read effect id from the
  // CPU") is replaced by `MOV A,#id`, and a six-byte stub `CALL copy; JMP $0861` becomes the SPC700 PC.
  // The main loop then ticks the effect exactly as it does in the game.
  constexpr std::uint32_t kDriverRom = 0x020687;
  constexpr std::uint16_t kDriverAram = 0x0800;
  constexpr std::uint16_t kSfxStartAram = 0x15AD;
  constexpr std::uint16_t kSfxStartEnd = 0x1653;  // the routine's RET
  constexpr std::uint16_t kPatchAram = 0x2100;
  constexpr std::uint16_t kStubAram = 0x2300;
  constexpr std::uint16_t kMainLoopAram = 0x0861;
  constexpr std::size_t kRoutineBytes = kSfxStartEnd - kSfxStartAram;
  if (kPatchAram + kRoutineBytes > 0x2F00 || kStubAram + 6 > 0x2F00) {
    if (detail != nullptr) *detail = "internal: patch does not fit the free ARAM window";
    return false;
  }
  // The base must carry the game's effect table and bank. It does (the reference capture is taken after
  // InitSound), but write them if a different base is ever supplied; nothing is touched when they match.
  const std::uint32_t tableRom = kFf4EffectTableRom;
  const std::uint32_t bankRom = kFf4EffectBankRom;
  const std::size_t tableAram = 0xFD00;
  const bool tableMatches = std::equal(rom.begin() + tableRom, rom.begin() + tableRom + 4 * 128,
                                       spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + tableAram));
  const bool bankMatches =
      std::equal(rom.begin() + bankRom, rom.begin() + bankRom + kFf4EffectBankBytes,
                 spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + kFf4EffectBankAram));
  if (!tableMatches) {
    std::copy_n(rom.begin() + tableRom, 4 * 128,
                spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + tableAram));
  }
  if (!bankMatches) {
    std::copy_n(rom.begin() + bankRom, kFf4EffectBankBytes,
                spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + kFf4EffectBankAram));
  }
  // Copy the routine byte-for-byte: its relative branches keep their meaning because the whole block moves
  // together, and its CALL/JMP targets are absolute ARAM addresses that are still valid.
  const std::size_t routineRom = kDriverRom + (kSfxStartAram - kDriverAram);
  std::copy_n(rom.begin() + routineRom, kRoutineBytes,
              spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + kPatchAram));
  auto patchAt = [&](std::uint16_t aram, std::uint8_t value) {
    spc[kSpcHeaderBytes + kPatchAram + (aram - kSfxStartAram)] = value;
  };
  // Skip the CPU handshake: `MOV $F4,Y / CMP $F4,Y / BEQ / MOV $00,#$F4` (9 bytes) -> BRA past it.
  patchAt(kSfxStartAram, 0x2F);
  patchAt(kSfxStartAram + 1, 0x07);
  for (std::uint16_t a = 2; a < 9; ++a) patchAt(kSfxStartAram + a, 0xEA);
  // `MOV A,$F5` (read the effect id from the CPU port) -> `MOV A,#id`.
  patchAt(0x15C4, 0xE8);
  patchAt(0x15C5, static_cast<std::uint8_t>(effectIndex & 0xFF));
  // Stub: CALL the patched routine once, then enter the driver's main loop.
  const std::uint8_t stub[6] = {0x3F, static_cast<std::uint8_t>(kPatchAram & 0xFF),
                                static_cast<std::uint8_t>(kPatchAram >> 8), 0x5F,
                                static_cast<std::uint8_t>(kMainLoopAram & 0xFF),
                                static_cast<std::uint8_t>(kMainLoopAram >> 8)};
  std::copy(std::begin(stub), std::end(stub),
            spc.begin() + static_cast<std::ptrdiff_t>(kSpcHeaderBytes + kStubAram));
  // Silence whatever song the base capture was playing: `$42/$43` is the song master volume and the
  // driver skips it for effect voices (CMP X,#$10 / BCS), so only music goes quiet.
  spc[kSpcHeaderBytes + 0x42] = 0;
  spc[kSpcHeaderBytes + 0x43] = 0;
  spc[kSpcHeaderBytes + 0x46] = 0;
  spc[kSpcHeaderBytes + 0x47] = 0;
  // Resume the APU at the stub with the driver's own stack page.
  spc[0x25] = static_cast<std::uint8_t>(kStubAram & 0xFF);
  spc[0x26] = static_cast<std::uint8_t>(kStubAram >> 8);
  spc[0x2B] = 0xCF;
  if (detail != nullptr) {
    char text[160];
    std::snprintf(text, sizeof text,
                  "SFX start routine $15AD patched for effect id %d at ARAM $%04X; stub PC $%04X",
                  effectIndex, static_cast<unsigned>(kPatchAram), static_cast<unsigned>(kStubAram));
    *detail = text;
  }
  return true;
}

}  // namespace akseq::codec::snes
