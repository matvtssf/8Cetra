// Akao Sequencer — Wii JAudio2 wave sounds (RWSD): implementation. Contract: rbnk.h.
//
// Measured on the five RWSD members of MM9's BRSAR (scratch/mm9/brsar/RWSD_000..004):
//
//   header 0x20: 'RWSD', 0xFEFF, u16 version (0x0103 here), u32 length, u16 headerSize (0x20), u16 numEntries,
//     then s32 dataOffset, dataLength, waveOffset, waveLength. The five files declare ONE section (DATA);
//     waveOffset/waveLength are 0 — the samples live in the paired RWAR, not here.
//   DATA: 'DATA', s32 length, then a RuintList at DATA+8 (s32 count, count × 8-byte ruint; an offset is
//     relative to the LIST address). MM9: 20/19/14/34/9 entries.
//   Each entry points at a 0xA4-byte wave-sound record holding three references:
//     +0x00 → wave-sound info (0x20): f32 pitch, u8 pan, u8 surroundPan, u8 fxSendA, fxSendB, fxSendC,
//             u8 mainSend, 2 pad, ruint graphEnvRef, ruint randomizerRef, s32 reserved;
//     +0x08 → track table (a RuintList; 1 track in every MM9 sound — the records themselves are not decoded,
//             which is named in `notProjected`);
//     +0x10 → note table (a RuintList of 0x30-byte note records): s32 waveIndex, attack, decay, sustain,
//             release, hold, 3 pad, originalKey, volume, pan, surroundPan, f32 pitch, ruint lfo, graphEnv,
//             randomizer, s32 reserved.
//
// Every MM9 sound is a single note. The note's waveIndex indexes the RWAR paired with this file by wave count:
// RWSD_000/001/002/003/004 hold 20/19/14/34/9 sounds and RWAR_000/001/002/003/005 hold 20/19/14/34/9 waves;
// the sixth archive (RWAR_004, 72 waves) pairs with no RWSD because it is the BGM bank's archive.

#include "akseq/codec/wii/rbnk.h"

#include <cstring>
#include <utility>

namespace akseq::codec::wii {
namespace {

constexpr std::uint16_t kBigEndianBom = 0xFEFFu;
constexpr std::uint16_t kRwsdVersion = 0x0103u;

[[nodiscard]] bool inRange(std::size_t offset, std::size_t length, std::size_t size) noexcept {
  return offset <= size && length <= size - offset;
}

[[nodiscard]] std::uint16_t be16(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(bytes[offset]) << 8) | bytes[offset + 1]);
}

[[nodiscard]] std::uint32_t be32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) | static_cast<std::uint32_t>(bytes[offset + 3]);
}

[[nodiscard]] std::int32_t bes32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  return static_cast<std::int32_t>(be32(bytes, offset));
}

[[nodiscard]] float bef32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
  const std::uint32_t bits = be32(bytes, offset);
  float value = 0.0F;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

[[nodiscard]] bool magicIs(std::span<const std::uint8_t> bytes, std::size_t offset, const char* magic) noexcept {
  if (!inRange(offset, 4, bytes.size())) return false;
  return bytes[offset] == static_cast<std::uint8_t>(magic[0]) &&
         bytes[offset + 1] == static_cast<std::uint8_t>(magic[1]) &&
         bytes[offset + 2] == static_cast<std::uint8_t>(magic[2]) &&
         bytes[offset + 3] == static_cast<std::uint8_t>(magic[3]);
}

[[nodiscard]] Error fail(Code code, std::string detail, std::uint64_t offset) {
  return Error{code, std::move(detail), offset};
}

// Resolve the reference at `at` (8 bytes: refType, dataType, reserved, s32 offset) against `listBase`.
// Returns false when the target leaves the file.
[[nodiscard]] bool resolveRef(std::span<const std::uint8_t> bytes, std::size_t at, std::size_t listBase,
                              std::size_t length, std::size_t* target) noexcept {
  const std::uint8_t refType = bytes[at];
  const std::int64_t offset = bes32(bytes, at + 4);
  const std::int64_t absolute = refType == 0 ? offset : static_cast<std::int64_t>(listBase) + offset;
  if (absolute < 0) return false;
  const auto at64 = static_cast<std::size_t>(absolute);
  if (!inRange(at64, length, bytes.size())) return false;
  *target = at64;
  return true;
}

// A RuintList: s32 count then count 8-byte references. Refuses a count over the budget or a list leaving the
// file, so the caller can report the sound by index instead of trusting the bytes.
[[nodiscard]] bool readRefList(std::span<const std::uint8_t> bytes, std::size_t listAt, std::size_t maxEntries,
                              std::int32_t* count) noexcept {
  if (!inRange(listAt, 4, bytes.size())) return false;
  const std::int32_t entries = bes32(bytes, listAt);
  if (entries < 0 || static_cast<std::uint32_t>(entries) > maxEntries) return false;
  if (!inRange(listAt + 4, static_cast<std::size_t>(entries) * 8, bytes.size())) return false;
  *count = entries;
  return true;
}

}  // namespace

Result<RwsdFile> parseWaveSound(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 0x20) return {.error = fail(Code::TooSmall, "shorter than a RWSD header", 0)};
  if (!magicIs(bytes, 0, "RWSD")) return {.error = fail(Code::BadSignature, "not a RWSD wave-sound file", 0)};
  if (be16(bytes, 4) != kBigEndianBom) {
    return {.error = fail(Code::UnsupportedVersion, "not a big-endian RWSD", 4)};
  }
  RwsdFile file;
  file.version = be16(bytes, 6);
  if (file.version != kRwsdVersion) {
    return {.error = fail(Code::UnsupportedVersion,
                "RWSD version 0x" + std::to_string(file.version) + " is not measured (0x0103 is)", 6)};
  }
  const std::size_t dataOffset = be32(bytes, 0x10);
  if (!inRange(dataOffset, 12, bytes.size()) || !magicIs(bytes, dataOffset, "DATA")) {
    return {.error = fail(Code::CorruptHeader, "the RWSD has no DATA section at its declared offset", dataOffset)};
  }
  const std::size_t listBase = dataOffset + 8;
  std::int32_t soundCount = 0;
  if (!readRefList(bytes, listBase, 4096, &soundCount)) {
    return {.error = fail(Code::CorruptHeader, "the RWSD sound list leaves the file", listBase)};
  }
  file.sounds.reserve(static_cast<std::size_t>(soundCount));
  for (std::int32_t i = 0; i < soundCount; ++i) {
    const std::size_t entryAt = listBase + 4 + static_cast<std::size_t>(i) * 8;
    std::size_t record = 0;
    // The entry's own record is a 0xA4-byte block of three references; require the whole block.
    if (!resolveRef(bytes, entryAt, listBase, 0xA4, &record)) {
      file.notProjected.push_back("sound " + std::to_string(i) + ": record leaves the file");
      continue;
    }
    RwsdSound sound;
    sound.index = i;
    std::size_t info = 0;
    if (resolveRef(bytes, record, listBase, 0x20, &info)) {
      sound.pitch = bef32(bytes, info);
      sound.pan = bytes[info + 4];
      sound.surroundPan = bytes[info + 5];
      sound.fxSendA = bytes[info + 6];
      sound.fxSendB = bytes[info + 7];
      sound.fxSendC = bytes[info + 8];
      sound.mainSend = bytes[info + 9];
    } else {
      file.notProjected.push_back("sound " + std::to_string(i) + ": wave-sound info leaves the file");
    }
    std::size_t trackTable = 0;
    if (resolveRef(bytes, record + 8, listBase, 4, &trackTable)) {
      std::int32_t tracks = 0;
      if (!readRefList(bytes, trackTable, 256, &tracks)) {
        file.notProjected.push_back("sound " + std::to_string(i) + ": track table is unusable");
      }
    }
    std::size_t noteTable = 0;
    if (!resolveRef(bytes, record + 0x10, listBase, 4, &noteTable)) {
      file.notProjected.push_back("sound " + std::to_string(i) + ": note table leaves the file");
      file.sounds.push_back(std::move(sound));
      continue;
    }
    std::int32_t notes = 0;
    if (!readRefList(bytes, noteTable, 256, &notes)) {
      file.notProjected.push_back("sound " + std::to_string(i) + ": note table is unusable");
      file.sounds.push_back(std::move(sound));
      continue;
    }
    for (std::int32_t n = 0; n < notes; ++n) {
      std::size_t note = 0;
      if (!resolveRef(bytes, noteTable + 4 + static_cast<std::size_t>(n) * 8, listBase, 0x30, &note)) {
        file.notProjected.push_back("sound " + std::to_string(i) + ": note " + std::to_string(n) +
                                    " leaves the file");
        continue;
      }
      RwsdNote decoded;
      decoded.waveIndex = bes32(bytes, note);
      decoded.attack = bytes[note + 4];
      decoded.decay = bytes[note + 5];
      decoded.sustain = bytes[note + 6];
      decoded.release = bytes[note + 7];
      decoded.hold = bytes[note + 8];
      decoded.originalKey = bytes[note + 0x0C];
      decoded.volume = bytes[note + 0x0D];
      decoded.pan = bytes[note + 0x0E];
      decoded.surroundPan = bytes[note + 0x0F];
      decoded.pitch = bef32(bytes, note + 0x10);
      sound.notes.push_back(decoded);
    }
    file.sounds.push_back(std::move(sound));
  }
  if (file.sounds.empty()) {
    return {.error = fail(Code::CorruptHeader, "the wave-sound file holds no sound", 0)};
  }
  file.notProjected.push_back(
      "the track records a wave sound points at are counted but not decoded (every MM9 sound is one note)");
  file.notProjected.push_back(
      "the wave-sound and note LFO / graph-envelope / randomizer references are carried, not interpreted");
  return {.value = std::move(file)};
}

}  // namespace akseq::codec::wii
