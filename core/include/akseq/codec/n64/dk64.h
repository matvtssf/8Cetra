// Akao Sequencer — Donkey Kong 64 (Nintendo 64): the pointer table, LZB/GZIP containers,
// the two `B1` bank files, and the `AL_FX_CUSTOM` reverb block.
//
// WHAT THIS IS. Donkey Kong 64 is Rareware's N64 compact-MIDI family (same `n_csplayer.c` / `n_csq.c` /
// `ALCMidiHdr` player as Conker, GoldenEye 007, and Banjo-Kazooie). Its sequences are GZIP-compressed
// inside Table 0 of the ROM's Master Pointer Table, and its two `B1` `ALBankFile`s are compressed with
// Rare's BlastCorps LZB bitstream LZSS followed immediately by their 16-byte-aligned raw ADPCM sample tables.
//
// MEASURED ROM LAYOUT (Donkey Kong 64 (USA).z64, 33,554,432 bytes, game code NDOE):
//   * MASTER POINTER TABLE (found structurally, not hard-coded — ROM 0x101C50 on US 1.0):
//     32 big-endian `u32` offsets relative to the table base (`27` active tables `0..26`).
//     Table 0 (`0x101D50`) holds 175 entries (0 is empty Silence; 1..174 are non-empty GZIP `1F 8B 08`
//     chunks). Bit 31 is a flag; `(entry[i] & 0x7FFFFFFF)` .. `(entry[i+1] & 0x7FFFFFFF)` gives each chunk's
//     relative span from the master pointer table base. Every non-empty entry inflates to a 68-byte compact-
//     sequence header (`division = 384`, 16 track offsets) — 174/174 decode cleanly (165,562 notes).
//   * THE TWO `B1` BANK FILES (found structurally via the LZB `B1` prefix `A1 4C 60`, zero false positives):
//     - MUSIC bank (LZB at 0x188AF20 -> 65,992 B `B1` ALBankFile): 95 instruments, 303 sounds, 285 unique
//       ADPCM waves (66 looped), 22,050 Hz; TBL at align16(end) = 0x1897860 (2,095,648 B).
//     - SFX bank (LZB at 0x1A97280 -> 192,776 B `B1` ALBankFile): 1 instrument, 1,126 sounds, 889 unique
//       ADPCM waves (80 looped), 22,050 Hz; TBL at align16(end) = 0x1ABCBF0 (5,440,560 B).
//   * CRITICAL WAVE & LOOP-STATE LAW (measured on all 285 + 889 waves):
//     - Unlike GoldenEye's `+7` prefix, DK64 ADPCM waves start at `+0` (`sampleOffset` directly, 285/285 and
//       889/889 verified at phase 0).
//     - Unlike GoldenEye's mismatched loop states, DK64's `ALADPCMloop.state[16]` matches the decoded VADPCM
//       history bit-exactly (66/66 looped music waves have max diff 0).
//     Therefore both banks are parsed with `ConkerBankPointers::PlainOffsetsDirect`.
//   * THE SFX ENGINE (`n_sndplayer.c`):
//     Same keymap bit-packing as GoldenEye (`keyMax & 0x20` disables detune, `(keyBase*100 + detune) - 6000`
//     cents, `(keyMax & 0xF) * 8` fxmix).
//   * THE REVERB (`D_global_asm_807452D0`, extracted from global_asm `.data` at +0xE70):
//     `AL_FX_CUSTOM` 8-section delay line (`length = 8816` samples at 22,050 Hz, bus 0), driven by CC91
//     equal-power crossfade on the shared aux-bus engine.
//   * NO PER-VOICE FILTER: 0 CC33/CC34/CC35 events across all 174 songs (CC7/CC10/CC91/CC65/CC30 only).
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/conker.h"
#include "akseq/codec/n64/conker_import.h"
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

// =================================================================================================
// The family's own words and defaults (`ConkerFamilyProfile`)
// =================================================================================================

inline constexpr ConkerFamilyProfile kDk64Family{
    "Donkey Kong 64", "Donkey Kong 64 (N64 compact MIDI)", "DK64", "Donkey Kong 64 compact sequence", 24, 0,
    1.0};   // measured at default master 0.5 x 1.0: DK Rap peak 11144 (rms 2166.2, 0 clipped vs oracle 6123.1),
            // Jungle Japes Starting Area peak 10966 (rms 1603.8, 0 clipped vs oracle 2163.6), Cranky's Lab
            // peak 5160 (rms 1219.6, 0 clipped), solo note peak 4299 (0 clipped, post1s_max 0.0)

inline constexpr std::uint32_t kDk64MaxInflatedBytes = 16u * 1024u * 1024u;

// =================================================================================================
// Rareware BlastCorps LZB & GZIP containers
// =================================================================================================

// Decompress one BlastCorps-style LZB bitstream (8192-byte ring, 1-bit flag, 8-bit literal or 13-bit
// offset + 3-bit length+3; offset 0 terminates and rounds input position up to even).
[[nodiscard]] Result<std::vector<std::uint8_t>> decompressDk64Lzb(
    std::span<const std::uint8_t> data, std::size_t* bytesConsumed = nullptr,
    std::uint32_t maxOutputBytes = kDk64MaxInflatedBytes);

// Inflate one standard GZIP (`1F 8B 08`) payload with an upper output bound.
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateDk64Gzip(
    std::span<const std::uint8_t> chunk, std::uint32_t maxOutputBytes = kDk64MaxInflatedBytes);

// =================================================================================================
// The music table (Master Pointer Table -> Table 0)
// =================================================================================================

// Song names from dk64_decomp `include/enums.h` (`MUSIC_0_SILENCE .. MUSIC_174_NINTENDO_LOGO`).
[[nodiscard]] const char* dk64MusicName(std::size_t index) noexcept;
[[nodiscard]] std::size_t dk64MusicNameCount() noexcept;

struct Dk64MusicEntry {
  std::uint32_t tableIndex = 0;       // index inside Table 0 (0..174)
  std::uint32_t romOffset = 0;        // absolute in ROM (0 for empty slot)
  std::uint32_t compressedBytes = 0;  // 0 = empty slot
  std::string name;
};

struct Dk64MusicTable {
  std::uint32_t pointerTableOffset = 0;  // Master Pointer Table (e.g. 0x101C50)
  std::uint32_t tableOffset = 0;         // Table 0 offset (e.g. 0x101D50)
  std::vector<Dk64MusicEntry> entries;
  int sequences = 0;  // non-empty entries
  std::string note;
};

// Structural scan for DK64's Master Pointer Table and Table 0.
[[nodiscard]] Result<Dk64MusicTable> locateDk64MusicTable(std::span<const std::uint8_t> rom);

// Inflate entry `index` of a located Table 0.
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateDk64Music(std::span<const std::uint8_t> rom,
                                                                 const Dk64MusicTable& table,
                                                                 std::size_t index);

// =================================================================================================
// The bank files (LZB-compressed `B1` ALBankFiles + raw TBL sample tables)
// =================================================================================================

struct Dk64Bank {
  std::uint32_t controlOffset = 0;          // LZB stream offset in ROM
  std::uint32_t compressedControlBytes = 0; // bytes consumed by LZB (even-aligned)
  std::uint32_t controlBytes = 0;           // decompressed `B1` ALBankFile size
  std::uint32_t sampleOffset = 0;           // align16(controlOffset + compressedControlBytes)
  std::uint32_t sampleBytes = 0;            // align16(furthest wave end)
  int instruments = 0;
  int sounds = 0;
  int sampleRate = 0;
  std::vector<std::uint8_t> ctlBytes;       // decompressed `B1` ALBankFile
};

struct Dk64Banks {
  Dk64Bank music;  // 95 instruments, 303 sounds
  Dk64Bank sfx;    // 1 instrument, 1,126 sounds
  int candidates = 0;
  std::string note;
};

// Structural scan for both LZB-compressed `B1` bank files (`A1 4C 60` prefix) and validation with
// `ConkerBankPointers::PlainOffsetsDirect`.
[[nodiscard]] Result<Dk64Banks> locateDk64Banks(std::span<const std::uint8_t> rom);

// =================================================================================================
// The reverb
// =================================================================================================

// The game's own `AL_FX_CUSTOM` block (`D_global_asm_807452D0`): 8 sections on an 8,816-sample line
// at 22,050 Hz as bus 0 (bus 1 unused).
[[nodiscard]] ConkerFxParameters dk64FxParameters();

// =================================================================================================
// The audio set of a Donkey Kong 64 ROM
// =================================================================================================

// Note: `abiHint` defaults to GoldenEye temporarily until Phase 2 adds `MmlAbiId::Dk64` to `mml_abi.h`.
[[nodiscard]] Result<N64SetImage> buildDk64Set(std::span<const std::uint8_t> rom, std::string* detail = nullptr,
                                               MmlAbiId abiHint = MmlAbiId::GoldenEye);

}  // namespace akseq::codec::n64
