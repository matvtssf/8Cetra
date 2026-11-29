// Akao Sequencer — GoldenEye 007 (Nintendo 64): the ROM's music table, the SDK bank file and the aux-bus
// reverb.
//
// WHAT THIS IS. GoldenEye 007 is the fourth N64 audio family this project reads, and it needs the least new
// machinery of any of them, because it is the STOCK Silicon Graphics player: its sequences are the libultra
// COMPACT SEQUENCE (`csplayer.c` / `cseq.c`) that Conker's `n_csplayer.c` is a derivation of, and its bank is
// the SDK's own `ALBankFile`, which is what Conker's `B1` blob is an encoding of. So this module is the
// family's READ layer only - the ROM's music table, the `1172` container, the two bank files, the game's
// reverb block - and everything downstream is Conker's decoder, mapper and bank builder with a
// `ConkerFamilyProfile` that states GoldenEye's own two defaults (conker_import.h).
//
// THE CONTAINER (measured on the user's US ROM, 12,582,912 bytes, game code NGEE):
//   * THE MUSIC TABLE is a big-endian table at some ROM offset:
//         u16 count; u16 0; count x { u32 relativeOffset; u16 decompressedBytes; u16 compressedBytes }
//     The first offset IS the table's own length (4 + 8*count: 508 on 63 entries), and every payload is
//     `1172` data. The table is the family's structural signature: nothing else in the cartridge is 59
//     chunks that each inflate to a 68-byte compact-sequence header.
//   * `1172` IS RARE'S GZIP WRAPPER (`tools/1172compress.sh` in the decomp): two magic bytes, then the raw
//     DEFLATE stream of a gzip member with its 10-byte header and 8-byte trailer removed. It is NOT Conker's
//     RZIP (a u32 size and then the stream). The table's `decompressedBytes` is the size the stream must reach.
//   * THE MUSIC NAMES come from the decomp's own table order (`assets/music/music.s`, `Mdam`, ...): the ROM
//     carries no titles, and the order is the game's music ids, so `goldenEyeMusicName` is that list.
//
// THE BANKS. Two `ALBankFile`s ride in the cartridge, each followed by its sample table at the next 16-byte
// boundary (`music.c` DMAs `_instrumentsctlSegmentRomStart .. _instrumentstblSegmentRomStart`):
//   * the MUSIC bank (75 instruments, 138 sounds, 22050 Hz) - every pointer a plain file-relative offset, every
//     wave `base` an offset into the sample table, `len` in bytes; 136 ADPCM waves and 2 raw16 waves;
//   * the SOUND bank (1 instrument, 261 sounds) - the effect engine's own list (`snd.c`). Both are validated by
//     the same parser; the set image carries the second as blob pair 1 so the Sound Effects tab can enumerate
//     and play it (`n64_sfx.h`).
// `locateGoldenEyeBanks` finds both by the `B1` revision and validates each with the plain-offset parser, and
// the one with the most instruments is the music bank.
//
// THE REVERB IS THE GAME'S OWN `AL_FX_CUSTOM` BLOCK (`audi.c`, `CUSTOM_FX_PARAMS_N`): six sections on a
// 6,400-sample line - the `alFxNew` grammar Conker's two buses use, so it feeds the same aux-bus engine. The
// cartridge does not store it as bytes: the whole initialized data segment is one `1172` chunk (ROM 0x21990,
// inflating to 247,120 bytes) and the block is at its +0x2370, measured byte-exact against the decomp on
// 2026-11-28. It is therefore carried as the documented constant (`goldenEyeFxParameters`), not located.
// The songs' CC91 is the engine's `fxmix`: an equal-power crossfade (`env.c`'s `eqpower`), not an additive send.
//
// NO FILTER. The corpus's 738 tracks state three controllers only - CC7 (4,881), CC10 (1,508) and CC91 (779)
// - plus program changes, tempo and the loop metas. There is no pitch bend, no CC1, no CC11 and nothing
// like Conker's CC33/CC34/CC35, so Conker's per-voice resonant filter is NOT used for this family.
//
// THE LOOPS ARE THE REASON `expandConkerLoops` EXISTS (conker.h). A compact sequence's loops are track-local
// and Rare's composers used them as pattern loops: 693 of the corpus's tracks repeat a section forever, 54 on
// a period that does not divide the song loop, and 12 songs carry counted loops. A linear decode both
// misplaces everything after a counted loop and names the wrong song loop, so the import plays the expanded
// timeline.
//
// EVIDENCE. Corpus counts are measured on the user's own ROM with the round's probes
// (`scratch/goldeneye/tools/ge_probe.py`, `ge_bank.py`, `ge_loops.py`); the laws are the decomp's own player
// (`src/libultra/audio/cseq.c`, `csplayer.c`, `seqplayer.c`, `src/audi.c`) read as a GUIDELINE only - no
// reference source is copied into this file.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 section 2).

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
// The family's own words and defaults (conker_import.h's `ConkerFamilyProfile`)
// =================================================================================================

// The SDK player starts every channel on the FIRST NON-NULL instrument (`__initFromBank`), which is
// instrument 0 in this bank. The bank label's prefix is "GoldenEye".
//
// THE VOICE POOL IS THE SYNTH'S 24, NOT ONE PLAYER'S 16. `music.c` builds THREE `ALCSPlayer`s, each with
// `MUSIC_SEQ_CONFIG_MAX_VOICES = 0x10` voice STATES - but all three feed ONE synth whose
// `MUSIC_SYN_CONFIG_MAX_P_VOICES = 0x18` = **24 physical voices**, and 24 is what can actually sound. A 16-voice
// engine steals eight notes the game keeps sounding, which is the user's "the first note or two I can hear release
// and then the notes after I just hear truncated shortened cut notes" (2026-11-28). 48 (3 x 16) would exceed the
// hardware; 24 is the decomp's own ceiling.
inline constexpr ConkerFamilyProfile kGoldenEyeFamily{
    "GoldenEye 007", "GoldenEye 007 (N64 compact MIDI)", "GoldenEye", "GoldenEye 007 compact sequence", 24, 0,
    0.7};   // the measured mix headroom: 0.5 default master x 0.7 = 0.35, 0% of samples clipped, RMS 0.115
          // against the USF oracle's 0.137 (re-measured after the FIFO note-off fix restored the note tails; the
          // first calibration, 0.12, was taken against a render that still clipped and was 6 dB too quiet)

// =================================================================================================
// The `1172` container
// =================================================================================================

inline constexpr std::uint16_t kGoldenEye1172Magic = 0x1172u;
inline constexpr std::uint32_t kGoldenEyeMaxInflatedBytes = 16u * 1024u * 1024u;

// Inflate one `1172` chunk to EXACTLY `expectedBytes` (the music table states it). Refusals: TooSmall (no room
// for the magic), BadSignature (not `11 72`), UnsupportedValue (an expectation above the bound, so a malformed
// table cannot drive the allocation), Inflate (a stream that does not decode, ends early, or runs past the
// expectation).
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateGoldenEye1172(std::span<const std::uint8_t> chunk,
                                                                     std::uint32_t expectedBytes);

// =================================================================================================
// The music table
// =================================================================================================

// The decomp's table order (`assets/music/music.s`), which is the game's music id. "" past the list.
[[nodiscard]] const char* goldenEyeMusicName(std::size_t index) noexcept;
[[nodiscard]] std::size_t goldenEyeMusicNameCount() noexcept;

struct GoldenEyeMusicEntry {
  std::uint32_t romOffset = 0;         // absolute in the ROM (0 for an empty slot)
  std::uint16_t compressedBytes = 0;   // 0 = an EMPTY slot
  std::uint16_t decompressedBytes = 0;
  std::string name;                    // `goldenEyeMusicName`, or "Music <n>" past the list
};

struct GoldenEyeMusicTable {
  std::uint32_t tableOffset = 0;
  std::vector<GoldenEyeMusicEntry> entries;
  int sequences = 0;  // non-empty entries
  std::string note;   // how the table was found/validated (report only)
};

// Structural scan for the music table (see the header comment). A candidate must have the self-relative first
// offset, ordered disjoint payloads inside the image, and its first non-empty entries must each be a `1172`
// chunk inflating to the stated size and opening on a compact-sequence header. A refusal is NoSequence ("no
// GoldenEye music table") with the candidate count in `detail`; more than one table that passes is
// CorruptHeader (ambiguous - refuse rather than pick one).
[[nodiscard]] Result<GoldenEyeMusicTable> locateGoldenEyeMusicTable(std::span<const std::uint8_t> rom);

// Inflate entry `index` of a located table. Refusals are `inflateGoldenEye1172`'s own.
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateGoldenEyeMusic(std::span<const std::uint8_t> rom,
                                                                      const GoldenEyeMusicTable& table,
                                                                      std::size_t index);

// =================================================================================================
// The bank files
// =================================================================================================

struct GoldenEyeBank {
  std::uint32_t controlOffset = 0;  // the `B1` ALBankFile
  std::uint32_t controlBytes = 0;   // through the bank record's own pointer table
  std::uint32_t sampleOffset = 0;   // the sample table, at the next 16-byte boundary
  std::uint32_t sampleBytes = 0;    // align16(the furthest wave end)
  int instruments = 0;
  int sounds = 0;
  int sampleRate = 0;
};

struct GoldenEyeBanks {
  GoldenEyeBank music;   // the bank with the most instruments: what the sequences' program changes name
  GoldenEyeBank sfx;     // the effect engine's list (blob pair 1 of the set image)
  int candidates = 0;
  std::string note;
};

// Locate and validate both `ALBankFile`s (see the header comment). Refusals: NoSequence ("no GoldenEye bank
// file") when no candidate parses cleanly with the plain-offset parser.
[[nodiscard]] Result<GoldenEyeBanks> locateGoldenEyeBanks(std::span<const std::uint8_t> rom);

// =================================================================================================
// The reverb
// =================================================================================================

// The game's `AL_FX_CUSTOM` block as bus 0 (`audi.c`'s `CUSTOM_FX_PARAMS_N`; bus 1 is empty and the song never
// selects it). Four of the six sections are audible taps (320, 2,560, 5,600 and 4,800 samples at 22,050 Hz,
// each behind a one-pole low-pass); the other two, and the chorus section, have no output gain and only
// diffuse the line.
[[nodiscard]] ConkerFxParameters goldenEyeFxParameters();

// =================================================================================================
// The audio set of a GoldenEye ROM (the one in-memory container the driver contract reads)
// =================================================================================================
//
// WHAT IT CARRIES. The set image is `n64_set.h`'s `N64S` container with `abiHint == MmlAbiId::GoldenEye`:
//   * one `ConkerControl` blob - the music bank's `B1` ALBankFile (read with `ConkerBankPointers::PlainOffsets`,
//     so it is its own external data and no `Soundfont` blob is needed);
//   * one `SampleBank` blob   - the music bank's sample table;
//   * one `Sequence` blob per non-empty music entry, in table order, named from `goldenEyeMusicName` - so the
//                               Song List, the `sequenceIndex` selection and `importN64Set` all work as they do
//                               for the other N64 families.
[[nodiscard]] Result<N64SetImage> buildGoldenEyeSet(std::span<const std::uint8_t> rom, std::string* detail = nullptr);

}  // namespace akseq::codec::n64
