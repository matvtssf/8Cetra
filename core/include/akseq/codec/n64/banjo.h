// Akao Sequencer — Banjo-Kazooie (Nintendo 64): the fifth N64 audio family, and the closest sibling yet.
//
// WHAT THIS IS. Banjo-Kazooie's audio is the SAME compact-sequence family Conker and GoldenEye 007 read: its
// sequences are libaudio ALCSeq "MidiBins" (`n_csq.c`/`n_csplayer.c` in the decomp, the SDK compressed-sequence
// player with Rare's additions), its music bank is the plain-offset `B1` ALBankFile, its reverb is an
// `AL_FX_CUSTOM` six-section chain on the same aux-bus network. So this module is the family's READ layer only -
// the ROM's asset table, the `1172` container (shared with GoldenEye's), the two bank files, the game's own
// effects chain - and everything downstream is Conker's decoder, mapper and bank builder with a
// `ConkerFamilyProfile` that states Banjo-Kazooie's own defaults (`conker_import.h`).
//
// THE ROM LAYOUT (measured on the user's US ROM, 16,777,216 bytes, game code NBKE; decomp
// `n64decomp/banjo-kazooie` read as the GUIDELINE):
//   * THE ASSET TABLE sits at ROM **0x5E90** (found structurally, not hard-coded):
//         u32 count; u32 0xffffffff; count x { u32 relativeOffset; s16 compFlag; s16 unk6 }
//     `count` is 5,575 on this cartridge, the first offset is 0 (the table is entry-indexed, not
//     self-relative like GoldenEye's music table), the payloads are relative to
//     `table + 8 + count*8`, and `compFlag & 1` marks a compressed payload. The game reads exactly
//     this (`assetCache_init`, decomp `src/core2/code_B3A80.c`: a `AssetROMHead` + `AssetFileMeta` walk
//     with `rarezip_inflate` on `compFlag & 1`).
//   * `compFlag & 1` PAYLOADS ARE `1172` CHUNKS: measured byte 0..1 = `11 72`, byte 2..5 = a big-endian
//     u32 uncompressed size, then the raw deflate stream - the same container GoldenEye's music table
//     carries (`inflateGoldenEye1172`, with the size read from the chunk instead of a table column).
//   * THE MUSIC TRACKS are assets **0x1516 .. 0x15C2** (`MUSIC_TRACK_ASSET_BASE_ID 0x1516` for US 1.0,
//     `COMUSIC_NUM_TRACKS` = 0xAD = 173 tracks; decomp `src/core1/code_11AC0.c`). Every one of the 173
//     carries `compFlag & 1`, and each inflates to a compact-sequence header: division 384 at +64 and
//     16 track offsets exactly like Conker's and GoldenEye's. The track NAMES are the decomp's
//     `musicTrackInfo` table (the game's own music ids), carried here like GoldenEye's `music.s` list.
//   * THE BANKS are two uncompressed `B1` ALBankFiles, each followed by its sample table (the game DMAs
//     them whole and hands them to `alBnkfNew`; decomp `musicInstruments_init`/`sfxInstruments_init`):
//     the MUSIC bank (86 instruments) and the SOUND bank (1 instrument - the sound-effect engine's list,
//     `sfxInstruments_getSoundCount`, indexed `sfx_id + 1`). `locateBanjoBanks` finds both by the `B1`
//     revision and validates each with the plain-offset parser; the one with the most instruments is the
//     music bank. All the sequences' program changes play through ONE music bank (`bankArray[0]`,
//     shared by all six slot players).
//
// THE PLAYER (decomp `n_csplayer.c` + `musicInstruments_init`; the laws the import must reproduce):
//   * SIX MUSIC SLOTS (`NUM_MUSIC_SLOTS = 6`), each an `n_alCSPNew` compressed-sequence player with
//     maxVoices 24, maxEvents 85, maxChannels 16, ALL bound to the same music bank - the game layers
//     simultaneous tracks into slots (the CC-mask pair CC 0x7E / CC 0x7F mutes/unmutes a channel mask,
//     and CC 0x6A..0x77 are the game's own "music slot" hooks, counted by the import like Conker's
//     unmapped controllers).
//   * the synth config is `maxVVoices = maxPVoices = 24` and `outputRate = osAiSetFrequency(22000)`
//     (22,000 requested; the measured AI rate is 21,998 Hz - the oracle renders 21,998).
//   * per-note pitch, velocity, volume/pan/reverb and the note-with-inline-duration law are the compact
//     family's own (`conker_import.h`); instrument tremolo/vibrato ride the game's `initOsc` (types 1
//     and 0x80, period `259 - rate` audio frames, depth through `depth2Cents` - carried in the bank, not
//     the songs).
//
// THE REVERB IS THE GAME'S OWN `AL_FX_CUSTOM` CHAIN (`code_1D00.c`'s `sEffectsChain`): six sections on a
// 0x1900 = 6,400-sample line at 22 kHz - the same per-section network the Conker/GoldenEye bus implements
// (feed-forward, feedback, gain, one-pole low-pass; section 6 adds the chorus rate/depth pair). The
// cartridge does not store it as bytes: it is initialized data, so it is carried as the documented
// constant (`banjoFxParameters`), not located. The songs' CC91 is the engine's `fxmix` (the equal-power
// crossfade the bus already applies).
//
// EVIDENCE. Every layout fact above was probed on the user's own ROM (asset table walk, `1172` inflates,
// bank headers, compact-sequence headers) and the player laws are the decomp's own sources read as a
// GUIDELINE - no reference source is copied into this file.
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

// =================================================================================================
// The family's own words and defaults (`ConkerFamilyProfile`)
// =================================================================================================

// The SDK player starts every channel on the FIRST NON-NULL instrument (`__n_initFromBank`), which is
// instrument 0 in this bank. The bank label's prefix is "Banjo-Kazooie". The mix headroom starts at
// GoldenEye's measured 0.7 and is re-calibrated against the oracle render like GoldenEye's was.
inline constexpr ConkerFamilyProfile kBanjoKazooieFamily{
    "Banjo-Kazooie", "Banjo-Kazooie (N64 compact MIDI)", "Banjo-Kazooie", "Banjo-Kazooie compact sequence", 24, 0,
    0.7};

// The music-track asset ids: `MUSIC_TRACK_ASSET_BASE_ID` (US 1.0) and `COMUSIC_NUM_TRACKS`.
inline constexpr std::uint32_t kBanjoMusicBaseAssetId = 0x1516u;
inline constexpr std::uint32_t kBanjoMusicTrackCount = 0xADu;  // 173

// =================================================================================================
// The asset table
// =================================================================================================

struct BanjoAssetTable {
  std::uint32_t tableOffset = 0;      // absolute in the ROM
  std::uint32_t count = 0;            // entries (5,575 on the US ROM)
  std::uint32_t dataBase = 0;         // table + 8 + count*8: where the relative offsets start
  int compressedEntries = 0;          // entries with compFlag & 1
  std::string note;                   // how the table was found/validated (report only)
};

// Structural scan for the asset table (see the header comment). A candidate must have the `0xffffffff`
// second word, ordered offsets that stay inside the image, mostly `compFlag & 1`, and its music-track
// assets must each inflate from a `1172` chunk to a compact-sequence header. More than one passing table
// is CorruptHeader (ambiguous - refuse rather than pick one).
[[nodiscard]] Result<BanjoAssetTable> locateBanjoAssetTable(std::span<const std::uint8_t> rom);

struct BanjoMusicEntry {
  std::uint32_t romOffset = 0;       // absolute; the `1172` chunk's start
  std::uint32_t compressedBytes = 0;
  std::uint32_t inflatedBytes = 0;   // the chunk's own stated size (u32 at +2)
  std::string name;                  // `banjoMusicName`, or "Track <n>" past the list
};

// The decomp's `musicTrackInfo` order (`src/core1/code_11AC0.c`): the game's track id. "" past the list.
[[nodiscard]] const char* banjoMusicName(std::size_t index) noexcept;
[[nodiscard]] std::size_t banjoMusicNameCount() noexcept;

// One music track's asset record, resolved through the asset table. `index` is the track id (0..172).
// Refusals: UnsupportedValue (out of range), NoSequence (the table entry is absent or uncompressed),
// and `locateBanjoAssetTable`'s own.
[[nodiscard]] Result<BanjoMusicEntry> locateBanjoMusicEntry(std::span<const std::uint8_t> rom,
                                                            const BanjoAssetTable& table,
                                                            std::uint32_t trackId);

// Inflate one music track's `1172` chunk (the container law is `inflateGoldenEye1172`'s; the expected size
// is the chunk's own stated u32). The inflated bytes open on a compact-sequence header.
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateBanjoMusic(std::span<const std::uint8_t> rom,
                                                                  const BanjoAssetTable& table,
                                                                  std::uint32_t trackId);

// =================================================================================================
// The bank files
// =================================================================================================

struct BanjoBank {
  std::uint32_t controlOffset = 0;  // the `B1` ALBankFile
  std::uint32_t controlBytes = 0;   // through the bank record's own pointer table
  std::uint32_t sampleOffset = 0;   // the sample table, at the next 16-byte boundary
  std::uint32_t sampleBytes = 0;    // align16(the furthest wave end)
  int instruments = 0;
  int sounds = 0;
  int sampleRate = 0;
};

struct BanjoBanks {
  BanjoBank music;   // the bank with the most instruments: what the sequences' program changes name
  BanjoBank sfx;     // the sound-effect engine's list (blob pair 1 of the set image)
  int candidates = 0;
  std::string note;
};

// Locate and validate both `ALBankFile`s (see the header comment). Refusals: NoSequence ("no Banjo-Kazooie
// bank file") when no candidate parses cleanly with the plain-offset parser.
[[nodiscard]] Result<BanjoBanks> locateBanjoBanks(std::span<const std::uint8_t> rom);

// =================================================================================================
// The reverb
// =================================================================================================

// The game's `AL_FX_CUSTOM` chain as bus 0 (`code_1D00.c`'s `sEffectsChain`): six sections on a 6,400-sample
// line at 22 kHz - four audible taps behind one-pole low-passes, one diffusion-only section, and the chorus
// section. The songs' CC91 is the engine's `fxmix`: the equal-power crossfade the Conker/GoldenEye bus
// already applies.
[[nodiscard]] ConkerFxParameters banjoFxParameters();

// =================================================================================================
// The audio set of a Banjo-Kazooie ROM (the one in-memory container the driver contract reads)
// =================================================================================================
//
// WHAT IT CARRIES. The set image is `n64_set.h`'s `N64S` container with `abiHint == MmlAbiId::BanjoKazooie`:
//   * one `ConkerControl` blob - the music bank's `B1` ALBankFile (read with `ConkerBankPointers::PlainOffsets`);
//   * one `SampleBank` blob   - the music bank's sample table;
//   * the SOUND bank pair     - the sound-effect engine's own `B1` list and its sample table (blob pair 1, the
//                               Sound Effects tab's material, read with the same plain-offset parser);
//   * one `Sequence` blob per music track (173), in track-id order, named from `banjoMusicName`.
[[nodiscard]] Result<N64SetImage> buildBanjoSet(std::span<const std::uint8_t> rom, std::string* detail = nullptr);

}  // namespace akseq::codec::n64
