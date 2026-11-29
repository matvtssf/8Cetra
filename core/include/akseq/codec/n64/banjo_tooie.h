// Akao Sequencer — Banjo-Tooie (Nintendo 64): the FST asset table, bt_zip container, flat sound bank,
// dynamic channel-masked multi-variation sequences, and 8-section effects chain.
//
// WHAT THIS IS. Banjo-Tooie uses Rare's evolved N64 compact-sequence engine (ABI2 "banjo" RSP ucode,
// 24 voices, 22,050 Hz AI rate) over:
//   * A 4-byte-entry FST asset table (`0x5180` on US 1.0, 13,927 entries):
//         u32 count; u32 0xffffffff; count x u32 ((relDiv4 << 8) | flags)
//     Payloads begin at `table + 8 + count * 4` (`0x12B24`). Compressed entries carry `bt_zip` chunks:
//     { u16 BE blocks16; raw deflate (-15) } where `blocks16 * 16` is the uncompressed size ceiling.
//   * 145 music sequences (`flags == 0x19`) in FST slots `0x1DDD .. 0x1E7D` (16 empty `0x04` gaps):
//         u32 division (384); u32 trackCount (1..32); trackCount x u32 trackOffset
//     Track streams use the same ALCSeq bytecode (`FE` back-reference, `FE FE` literal, `FF 51` tempo,
//     `FF 2E`/`FF 2D` loop pair, `FF 2F` end, inline VLQ durations) with track index `0..31` as channel.
//     13 world/area sequences pack multiple area mixes into 16..32 tracks, selected at runtime by the
//     player's 32-bit `chanMask` (`ALCSPlayer+0x30`); `maskBanjoTooieSequence` materializes each variation
//     while preserving track-0 tempo and all relative offsets.
//   * One flat sound bank immediately following FST asset data (`0x1A14580` on US 1.0):
//         u16 instCount (119); u16 pad (0); s32 sampleRate (22050)
//         instCount x 18B ALInstrument-like header (with `soundCount`, `firstSoundIndex`)
//         align4: totalSounds (938) x 216B fixed sound+envelope+keymap+wave+book+loop records
//         align16: VADPCM sample table (`0x1A46560`..`0x1E29B60`, +0 frame alignment, 99/99 exact loopState)
//     Instrument 0 holds the 695 sound effects (`0..694`); instruments `1..118` hold the 243 music sounds.
//   * One 8-section `AL_FX_CUSTOM` chain on a `0x1A40` = 6,720-sample line at 22,050 Hz (`core1` `0x8003CA44`).
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 section 2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_import.h"
#include "akseq/codec/n64/goldeneye.h"
#include "akseq/codec/n64/n64_set.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

inline constexpr ConkerFamilyProfile kBanjoTooieFamily{
    "Banjo-Tooie", "Banjo-Tooie (N64 compact MIDI)", "Banjo-Tooie", "Banjo-Tooie compact sequence", 24, 1,
    1.0};   // Calibrated against 8 lazyusf2 44.1 kHz oracle WAVs (median our/ref RMS moved from 0.719 at 0.7 to ~1.0 at 1.0, 0% clipped).

inline constexpr std::uint32_t kBanjoTooieMusicBaseAssetId = 0x1DDDu;
inline constexpr std::uint32_t kBanjoTooieMusicSlotCount = 0xA1u;  // 0x1DDD..0x1E7D (145 active, 16 empty)
inline constexpr std::uint32_t kBanjoTooieMaxInflatedBytes = kGoldenEyeMaxInflatedBytes;

struct BanjoTooieAssetTable {
  std::uint32_t tableOffset = 0;  // absolute in ROM (0x5180 on US 1.0)
  std::uint32_t count = 0;        // entries (13,927 on US 1.0)
  std::uint32_t dataBase = 0;     // tableOffset + 8 + count * 4
  std::uint32_t dataEnd = 0;      // end offset derived from the final FST entry
  int activeMusicSlots = 0;       // count of `flags == 0x19` entries in music range (145)
  std::string note;
};

struct BanjoTooieMusicEntry {
  std::uint32_t assetId = 0;      // absolute FST id (0x1DDD..0x1E7D)
  std::uint32_t relIndex = 0;     // assetId - kBanjoTooieMusicBaseAssetId
  std::uint32_t romOffset = 0;
  std::uint32_t compressedBytes = 0;
  std::uint32_t blocks16 = 0;     // u16 at +0; uncompressed size ceiling = blocks16 * 16
  std::uint8_t flags = 0;
  std::string name;
};

struct BanjoTooieVariation {
  std::uint32_t relIndex = 0;
  std::uint32_t chanMask = 0xFFFFFFFFu;
  const char* name = "";
};

struct BanjoTooieBank {
  std::uint32_t controlOffset = 0;
  std::uint32_t controlBytes = 0;
  std::uint32_t sampleOffset = 0;
  std::uint32_t sampleBytes = 0;
  int instruments = 0;
  int sounds = 0;
  int sfxSounds = 0;
  int sampleRate = 22050;
  std::string note;
};

// Decompress one `bt_zip` payload: { u16 BE blocks16, raw deflate (-15) }.
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateBanjoTooieZip(std::span<const std::uint8_t> chunk);

// Structural scan for Banjo-Tooie's FST asset table. Refuses NoSequence if none matches,
// CorruptHeader if more than one candidate passes.
[[nodiscard]] Result<BanjoTooieAssetTable> locateBanjoTooieAssetTable(std::span<const std::uint8_t> rom);

// Enumerate all active `0x19` music entries inside `kBanjoTooieMusicBaseAssetId + [0, kBanjoTooieMusicSlotCount)`.
[[nodiscard]] Result<std::vector<BanjoTooieMusicEntry>> listBanjoTooieMusicEntries(
    std::span<const std::uint8_t> rom, const BanjoTooieAssetTable& table);

// Inflate one music entry via `bt_zip`.
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateBanjoTooieMusic(
    std::span<const std::uint8_t> rom, const BanjoTooieMusicEntry& entry);

// Apply a 32-bit runtime `chanMask` to a Banjo-Tooie sequence without altering active track offsets.
// If the mask mutes the track that holds the `FF 51` tempo event(s), a tiny tempo-only track is appended
// in a muted slot so the variation retains its exact tempo.
[[nodiscard]] Result<std::vector<std::uint8_t>> maskBanjoTooieSequence(
    std::span<const std::uint8_t> sequenceBytes, std::uint32_t chanMask);

// Known song title for `relIndex = assetId - kBanjoTooieMusicBaseAssetId` (empty when unnamed or multi-variation).
[[nodiscard]] const char* banjoTooieMusicName(std::uint32_t relIndex) noexcept;

// Known area variations (`chanMask` + title) for `relIndex`, or empty span when none.
[[nodiscard]] std::span<const BanjoTooieVariation> banjoTooieVariations(std::uint32_t relIndex) noexcept;

// Locate and validate the flat sound bank immediately following `table.dataEnd`.
[[nodiscard]] Result<BanjoTooieBank> locateBanjoTooieBank(std::span<const std::uint8_t> rom,
                                                          const BanjoTooieAssetTable& table);

// The game's 8-section `AL_FX_CUSTOM` chain on a `0x1A40` (6,720-sample) line at 22,050 Hz (`core1` `0x8003CA44`).
[[nodiscard]] ConkerFxParameters banjoTooieFxParameters();

// Build the full `N64SetImage` (`abiHint = MmlAbiId::BanjoTooie`) for a Banjo-Tooie ROM.
[[nodiscard]] Result<N64SetImage> buildBanjoTooieSet(std::span<const std::uint8_t> rom,
                                                     std::string* detail = nullptr);

}  // namespace akseq::codec::n64

