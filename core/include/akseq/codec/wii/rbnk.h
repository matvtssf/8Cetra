// Akao Sequencer — Wii JAudio2 sample side: the RBNK bank, the RWAR wave archive (BRWAV waves) and the
// RWSD wave-sound file, decoded to PCM and to an instrument map.
//
// WHAT THIS IS. Mega Man 9's music lives in a Wii BRSAR (docs/196 §196.4): 132 RSEQ sequences, ONE RBNK
// bank (`BANK_BGM`), five RWSD wave-sound files and six RWAR wave archives. This module is the sample half of
// that archive: it parses the bank's instrument table, resolves it to wave indices, parses each wave's INFO
// (encoding, rate, loop, channels, ADPCM predictor book) and decodes the samples to 16-bit PCM. The sequence
// half is RSEQ and is a separate module.
//
// THE LAYOUTS ARE [C] FROM BrawlLib (BrawlLib/SSBB/Types/Audio/RBNK.cs, RWSD.cs, RWAV.cs and Common.cs) AND
// [V] VALIDATED against this archive byte by byte. Nothing here is assumed from a sibling format:
//
//   RBNK header (0x20): 'RBNK', 0xFEFF, u16 version (MM9: 0x0102), u32 length, u16 headerSize (0x20),
//     u16 numEntries, then s32 dataOffset, dataLength, waveOffset, waveLength. MM9's bank has waveOffset 0:
//     its waves are the RWAR_004 archive of the BRSAR, not an appended block.
//   DATA (at dataOffset): 'DATA', s32 length, then a `RuintList` at DATA+8: s32 count followed by count
//     `ruint` (8 bytes each). MM9: count = 128 (one slot per program).
//   ruint: u8 refType (0 = absolute address, 1 = offset), u8 dataType, u16 reserved, s32 offset. An OFFSET is
//     relative to the RuintList address (DATA+8) — the list, not the entry.
//   dataType: 0 invalid, 1 InstParam, 2 RangeTable, 3 IndexTable, 4 null [C].
//   RangeTable: u8 count, u8 keys[count], pad to 4, then count ruints. Entry i is the node for keys
//     0..keys[i] (the key byte is the range's UPPER bound; measured: MM9's melodic programs use keys 47 and
//     127, i.e. two ranges).
//   IndexTable: u8 min, u8 max, u16 reserved, then (max-min+1) ruints (MM9's drum kit: min 0, max 127).
//   InstParam (0x30): s32 waveIndex; u8 attack, decay, sustain, release, hold, waveDataLocationType,
//     noteOffType, alternateAssign, originalKey, volume, pan, surroundPan; f32 pitch; ruint lfoTableRef,
//     graphEnvTableRef, randomizerTableRef; s32 reserved.
//
//   RWAR header (0x20): 'RWAR', 0xFEFF, u16 version (MM9: 0x0100), u32 size, u16 headerSize, u16 numEntries,
//     then (u32 offset, u32 size) per section: 'TABL' and the wave-data section.
//   TABL: 'TABL', u32 size, s32 count, then count × { u8 present, 3 pad, u32 offset, u32 size }; the offset is
//     relative to the WAVE DATA section's start. Every wave is a complete BRWAV file:
//   RWAV header (0x20): 'RWAV', 0xFEFF, u16 version (0x0102), u32 size, u16 headerSize, u16 numEntries, then
//     (u32 offset, u32 size) for INFO and DATA.
//   INFO: 'INFO', u32 size, then WaveInfo (0x1C): u8 encoding, u8 looped, u8 channels, u8 sampleRate24;
//     u16 sampleRate; u8 dataLocationType, u8 pad; s32 loopStart; s32 nibbles; u32 channelInfoTableOffset;
//     u32 dataLocation; u32 reserved. Then a u32 per channel (ChannelInfo offsets, relative to WaveInfo),
//     then ChannelInfo (0x1C) per channel: s32 channelDataOffset, s32 adpcmInfoOffset (relative to WaveInfo),
//     4 × s32 channel volumes, s32 reserved; then ADPCMInfo (0x30) for encoding 2: s16 coefficients[16]
//     (EIGHT predictor pairs), u16 gain, u16 startState, s16 yn1, s16 yn2, u16 loopState, s16 loopYn1,
//     s16 loopYn2, s16 pad.
//   DATA: 'DATA', u32 size, then the sample bytes at DATA+8.
//
// THE ENCODINGS (measured on this corpus: six archives, 168 waves — 166 PCM8 and 2 ADPCM4, 15 looped):
//   * encoding 0 = PCM8 **signed**, one byte per sample, scaled to int16 as `int8 << 8`. [V] EXACT against the
//     user's WAV oracle: seven waves (RWAR_004 #1, #19, #36..#41) decode to the oracle's int16 frames with
//     correlation 1.0000 and RMS error 0.
//   * encoding 1 = PCM16 big-endian (declared by the format; no such wave in this corpus).
//   * encoding 2 = ADPCM4, and its FRAME IS 8 BYTES / 14 SAMPLES, not the 9-byte/16-sample DSP frame:
//     1 header byte + 7 data bytes. The header's HIGH nibble is the predictor-pair index (0..7) and its LOW
//     nibble is the scale exponent (measured: every block header in this corpus then addresses an existing
//     pair and gives a continuous waveform; the reverse reading addresses pair 8 of an 8-pair book and is
//     refused). Decode: s = clamp16(nibble * (1 << scale) + ((c1*yn1 + c2*yn2 + 1024) >> 11)), the history
//     carried across blocks. [V] The ADPCMInfo's loop history lands exactly on decoded[loop-1]/decoded[loop-2]
//     for both ADPCM waves (RWAR_004 #6 loop 167 history (1037, 493); #7 loop 43 history (1308, 7)), which is
//     the check that the rounding, the nibble order and the block framing are all right.
//   * `nibbles` (WaveInfo +0x0C) is the sample count for PCM and a NIBBLE count for ADPCM; both become samples
//     through one law: PCM → value; ADPCM → (n/16)*14 + max(0, n%16 - 2). `loopStart` uses the same law.
//
// WHAT THIS MODULE DOES NOT DO (each a named report line, never a silent default):
//   * the bank's LFO / graph-envelope / randomizer tables (their ruints are carried raw, not interpreted);
//   * velocity LAYERS: an InstParam found directly under a key range is used as the region; a nested table is
//     walked, but only its first InstParam layer is projected into the material;
//   * `waveDataLocationType` 1/2 (address/callback) — this corpus is all 0 (index into the bank's archive);
//   * the ADPCMInfo `gain` law (0 in this corpus) and the channel-volume fixed-point law below;
//   * a wave's own `dataLocation`/`channelDataOffset` are reported, but the corpus stores every channel at
//     DATA+8 with channelDataOffset 0, which is what the decoder follows.
//
// Pure functions of bytes: no file I/O, no UI, no globals (docs/83 §2). The WAV writer is a byte function.

#pragma once

#include "akseq/base/error.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::wii {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// ---------------------------------------------------------------- wave archives (RWAR / BRWAV) ----------

// `encoding` as stored in WaveInfo byte 0. This corpus uses Pcm8 and Adpcm4 only; Pcm16 is decoded from the
// same law it would use in any other JAudio2 file (big-endian int16, one sample count per frame).
enum class WaveEncoding : std::uint8_t {
  Pcm8 = 0,
  Pcm16 = 1,
  Adpcm4 = 2,
};

[[nodiscard]] std::string_view waveEncodingName(WaveEncoding encoding) noexcept;

// One wave of a wave archive: its BRWAV INFO, decoded, plus where its bytes are.
struct Wave {
  int index = 0;                            // the wave's slot in the archive (the bank's waveIndex)
  WaveEncoding encoding = WaveEncoding::Pcm8;
  bool loops = false;
  std::uint8_t channels = 1;
  std::uint32_t sampleRate = 0;             // the 24-bit field: byte 3 << 16 | u16 at WaveInfo+0x04
  std::uint32_t sampleCount = 0;            // samples the decoder yields (the `nibbles` law above)
  std::uint32_t loopStart = 0;              // in samples; 0 when the wave does not loop
  std::uint32_t loopEnd = 0;                // = sampleCount (a loop runs to the end of the wave)
  std::uint32_t nibbles = 0;                // WaveInfo+0x0C as stored (not converted)
  std::uint32_t loopStartNibbles = 0;       // WaveInfo+0x08 as stored (not converted)
  std::uint32_t dataLocation = 0;           // WaveInfo+0x14: offset from WaveInfo to the DATA section
  std::uint32_t payloadOffset = 0;          // absolute offset of the first sample byte (DATA + 8)
  std::uint32_t payloadBytes = 0;           // bytes the decoder may read from payloadOffset
  std::array<std::uint32_t, 4> channelVolumes{};  // as stored (0x01000000 == 1 in 8.24 fixed point)
  // ADPCM only (`encoding == Adpcm4`); zeros for PCM.
  std::array<std::int16_t, 16> coefficients{};  // eight predictor pairs, the file's order
  std::uint16_t adpcmGain = 0;
  std::uint16_t adpcmStartState = 0;        // repeats the first block header (measured: 0x0076/0x0038)
  std::int16_t adpcmStartYn1 = 0;
  std::int16_t adpcmStartYn2 = 0;
  std::uint16_t adpcmLoopState = 0;         // repeats the loop block header (measured: 0x0036/0x0017)
  std::int16_t adpcmLoopYn1 = 0;
  std::int16_t adpcmLoopYn2 = 0;
};

// One wave archive: the waves in their table order. `notProjected` names what the parser saw and did not carry.
struct WaveArchive {
  std::uint16_t version = 0;
  std::string name;                          // the caller's name for the archive (the BRSAR member stem)
  std::vector<Wave> waves;
  std::vector<std::string> notProjected;
};

struct WaveArchiveOptions {
  // A corrupt archive claiming millions of waves must be a named refusal, not an allocation.
  std::uint32_t maxWaves = 4096;
  std::uint32_t maxPayloadBytes = 64u * 1024u * 1024u;
};

// Parse a wave archive. Named refusals: TooSmall, BadSignature, UnsupportedVersion (a version whose layout is
// not the one above), CorruptHeader (a table or a wave leaving the file), UnsupportedValue (a wave count over
// the budget). A wave whose INFO is not a BRWAV header is named in `notProjected` and skipped, so one broken
// member does not discard the archive.
[[nodiscard]] Result<WaveArchive> parseWaveArchive(std::span<const std::uint8_t> bytes,
                                                  const WaveArchiveOptions& options = {});

struct WavePcm {
  std::vector<std::int16_t> samples;        // mono
  std::int16_t peak = 0;
  double rms = 0.0;
  std::size_t loopStart = 0;
  std::size_t loopEnd = 0;
  bool loops = false;
};

// Decode one wave to 16-bit PCM. Named refusals: UnsupportedValue (a multi-channel wave — this decoder is
// mono and the corpus is mono), CorruptHeader (the payload leaves the file, or an ADPCM block header addresses
// a predictor pair this wave does not store).
[[nodiscard]] Result<WavePcm> decodeWave(std::span<const std::uint8_t> bytes, const Wave& wave);

// A 16-bit mono RIFF/WAVE file around `samples` (the audition/verification path, and what the oracle WAVs are).
[[nodiscard]] std::vector<std::uint8_t> encodeWav16Mono(std::span<const std::int16_t> samples,
                                                        std::uint32_t sampleRate);

// ---------------------------------------------------------------- banks (RBNK) ----------------------------

// The four node kinds a bank table entry can name [C] (BrawlLib's RegionTableType).
enum class RbnkNodeKind : std::uint8_t {
  Null = 0,
  InstParam = 1,
  RangeTable = 2,
  IndexTable = 3,
  Invalid = 4,  // an entry with dataType 0: the program exists but has no instrument
};

// One instrument parameter block (0x30 bytes): the wave a note plays and how it plays it.
struct RbnkInstParam {
  int waveIndex = 0;                 // index into the bank's wave archive (RWAR_004 for MM9's BANK_BGM)
  std::uint8_t attack = 0;
  std::uint8_t decay = 0;
  std::uint8_t sustain = 0;
  std::uint8_t release = 0;
  std::uint8_t hold = 0;
  std::uint8_t waveDataLocationType = 0;  // 0 = index, 1 = address, 2 = callback [C]
  std::uint8_t noteOffType = 0;           // 0 = release, 1 = ignore
  std::uint8_t alternateAssign = 0;
  std::uint8_t originalKey = 60;          // the key the wave plays at 1.0 pitch
  std::uint8_t volume = 127;              // 0..127
  std::uint8_t pan = 64;                  // 0..127, 64 = centre
  std::uint8_t surroundPan = 0;
  float pitch = 1.0F;
  std::uint32_t offset = 0;          // where the record sits in the bank (evidence for the report)
};

// One region of a bank tree: a key range (upper bound `keyHigh`, lower bound = the previous entry's key + 1)
// that either plays an InstParam or splits again into nested regions.
struct RbnkRegion {
  std::uint8_t keyHigh = 127;
  RbnkNodeKind kind = RbnkNodeKind::Null;
  RbnkInstParam param;                    // kind == InstParam
  std::vector<RbnkRegion> children;       // kind == RangeTable / IndexTable
};

// One program slot of the bank's list. `regions` is the key-range tree when `kind` is a table.
struct RbnkProgram {
  int program = 0;
  RbnkNodeKind kind = RbnkNodeKind::Null;
  RbnkInstParam param;                    // kind == InstParam
  std::vector<RbnkRegion> regions;        // kind == RangeTable / IndexTable
};

struct RbnkBank {
  std::uint16_t version = 0;
  std::uint16_t declaredEntries = 0;      // the header's numEntries (MM9: 1 — the DATA section)
  int listCount = 0;                      // the DATA list's count (MM9: 128 program slots)
  std::vector<RbnkProgram> programs;      // only the slots that name something (Null/Invalid ones dropped)
  int drumProgram = -1;                   // the program whose top-level node is an IndexTable (-1 = none)
  std::vector<int> usedWaveIndices;       // every waveIndex the tree references, ascending, unique
  std::vector<std::string> notProjected;
};

struct RbnkOptions {
  // Guards for a hostile tree: a cyclic or absurdly deep table is a named refusal.
  int maxDepth = 8;
  int maxNodes = 4096;
};

// Parse a bank. Named refusals: TooSmall, BadSignature, UnsupportedVersion, CorruptHeader (a table or an
// InstParam leaving the file, or a repeated/cyclic table), UnsupportedValue (depth or node budget).
[[nodiscard]] Result<RbnkBank> parseBank(std::span<const std::uint8_t> bytes,
                                        const RbnkOptions& options = {});

// The InstParam a program plays for `key`: the first region whose upper bound is >= key, else the last region
// (JAudio clamps a key outside every region to the nearest one — the same rule the GC engine measured,
// sdsp_engine.h). nullptr when the program has no instrument (a null/invalid slot), and a table-only program
// resolves through its first region. This is the lookup a renderer or a hub projection needs.
[[nodiscard]] const RbnkInstParam* instrumentForProgramKey(const RbnkBank& bank, int program, int key);

// ---------------------------------------------------------------- wave sounds (RWSD) -----------------------

// One note of an RWSD wave sound: the sample it plays and its tuning (the 0x30-byte record the note table
// points at, the same shape as an InstParam minus the lfo/env ruints).
struct RwsdNote {
  int waveIndex = 0;
  std::uint8_t originalKey = 60;
  std::uint8_t volume = 127;
  std::uint8_t pan = 64;
  std::uint8_t surroundPan = 0;
  float pitch = 1.0F;
  std::uint8_t attack = 0;
  std::uint8_t decay = 0;
  std::uint8_t sustain = 0;
  std::uint8_t release = 0;
  std::uint8_t hold = 0;
};

// One wave sound: its mixer settings (the 0x20-byte wave-sound info) and the notes it plays.
struct RwsdSound {
  int index = 0;
  float pitch = 1.0F;
  std::uint8_t pan = 64;
  std::uint8_t surroundPan = 0;
  std::uint8_t fxSendA = 0;
  std::uint8_t fxSendB = 0;
  std::uint8_t fxSendC = 0;
  std::uint8_t mainSend = 127;
  std::vector<RwsdNote> notes;
};

struct RwsdFile {
  std::uint16_t version = 0;
  std::vector<RwsdSound> sounds;
  std::vector<std::string> notProjected;
};

// Parse an RWSD wave-sound file. MM9's five RWSDs hold 20/19/14/34/9 one-note sounds whose wave indices are
// 0..count-1, matching the wave counts of RWAR_000/001/002/003/005 — i.e. RWSD_n belongs to RWAR_n and
// RWAR_004 (72 waves) is the BGM bank's archive. Named refusals as for the bank.
[[nodiscard]] Result<RwsdFile> parseWaveSound(std::span<const std::uint8_t> bytes);

// ---------------------------------------------------------------- hub material -----------------------------

// One sample in its SOURCE encoding, as the hub will carry it — the `gc_hub_material` precedent (docs/189
// D189-2/D189-4: material keeps the source encoding until an engine needs it). `frames` are the wave's bytes
// exactly as stored, so nothing is converted at input; `encoding` names how to read them.
struct WiiHubSample {
  std::string id;            // "wii:<bankId>:<archive>#<waveIndex>"
  std::string name;          // "<archive>#<waveIndex>" — the source's own naming, never invented
  std::string encoding;      // "pcm_s8", "pcm_s16" or "adpcm4"
  std::uint32_t sampleRate = 44100;
  int rootKey = 60;          // the originalKey of the first region that selects this wave
  bool loops = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t sampleCount = 0;
  std::uint32_t encodedBytes = 0;
  std::vector<std::uint8_t> frames;  // the wave's stored bytes (payload), unchanged
};

// One key span of an instrument, selecting a sample.
struct WiiHubRegion {
  int lowKey = 0;
  int highKey = 127;
  std::string sample;        // matches a WiiHubSample::id
  double volume = 1.0;       // the InstParam's 0..127 volume scaled to 0..1
  double pitchRatio = 1.0;   // InstParam's f32 frequency ratio
  int originalKey = 60;      // the region's own tuning key
  int waveIndex = 0;
};

struct WiiHubInstrument {
  std::string id;            // "wii:<bankId>:program<program>"
  int program = 0;
  bool percussion = false;
  std::vector<WiiHubRegion> regions;
};

struct WiiHubMaterial {
  std::vector<WiiHubSample> samples;
  std::vector<WiiHubInstrument> instruments;
  std::vector<std::string> notProjected;
};

// Build the hub material for one bank: its samples in source encoding, one instrument per program with the
// key regions the bank's tree defines. `archiveBytes` are the SAME bytes `archive` was parsed from (the sample
// frames are copied out of them, verbatim). `archiveName` names the RWAR the bank's wave indices refer to
// (MM9: the sixth archive, RWAR_004); `bankId` is the BRSAR bank index when the caller has one.
[[nodiscard]] Result<WiiHubMaterial> buildHubMaterial(const RbnkBank& bank, const WaveArchive& archive,
                                                      std::span<const std::uint8_t> archiveBytes, int bankId,
                                                      std::string_view archiveName = "RWAR");

}  // namespace akseq::codec::wii
