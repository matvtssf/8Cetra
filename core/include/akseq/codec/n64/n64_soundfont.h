// Akao Sequencer — Nintendo 64 "Audioseq" family: the Zelda64 AudioTables + Audiobank (soundfont) parser.
//
// WHAT THIS IS. The Zelda64 audio set is four blobs plus four small descriptor tables. This module is the
// READ side of that model: it turns (a) the game's `code` segment plus the per-version table addresses into
// the four descriptor tables (`gSoundFontTable`, `gSequenceTable`, `gSampleBankTable`, and the flat
// `gSequenceFontTable`), and (b) one Audiobank soundfont blob plus the count/bank data from its AudioTable
// entry into fixed, offset-resolved records. It also resolves a sample header to its payload span inside the
// sample bank, which is the last lookup before the VADPCM decoder (`vadpcm.h`).
//
// FILES/LAW (docs/166): AudioTable header + entry layout, the medium/cachePolicy enums and the
// `shortData1/2/3` per-table meanings are docs/166 §3.1-§3.3; pointer (zero-size) entries and the
// `gSequenceFontTable` offset-list law are §3.3/§3.4; the per-version symbol addresses are §2.4 (passed in
// as `AudioTableAddresses`; no ROM version is hardcoded here). The soundfont file layout, its offset-vs-
// pointer form, `Sample`/`TunedSample`/`Instrument`/`Drum`/`SoundEffect` sizes and the sample-bank selection
// law are §7.2/§7.3/§7.4; the measured OoT counts this file is validated against are docs/170 §8. The
// record structs of the bank builder's contract are docs/167 §167.2.5.
//
// WHAT IT IS NOT. No ROM/container handling (n64_rom.h), no sequence decoding (mml_seq.h), no VADPCM decode
// (vadpcm.h), no bank transcode (n64_bank.h) and no `.8CT` wire format (n64_set.h — note that header also
// declares a `parseAudioTables(payload)` for the container's own descriptor blob; the overload here reads
// the ROM's code segment instead). Pure functions of their bytes: no file I/O, no globals, no allocation
// beyond the returned vectors.
//
// TOTALITY. Every read is bounds-checked against the supplied span; a bad offset is a named `base::Result`
// refusal, never an over-read. Refusals are named in the function comments below. Two things are deliberately
// NOT guessed:
//   * an unsupported/undocumented sample codec refuses by name and is counted by the caller (docs/166 §7.3
//     documents 0..5; 4 = CODEC_REVERB has no documented frame geometry, and anything above 5 is not a
//     codec at all);
//   * a zero-size AudioTable entry is a POINTER (another entry's index), not an empty file (docs/166 §3.3).
//
// MEASURED CROSS-CHECK (manual, docs/170 §8): parsing the local OoT ntsc-1.1 extraction with this module
// yields 38 soundfonts / 712 sample headers / 393 real instruments / 1007 real drums / 177 font SFX entries /
// 451 distinct sample payloads across 6 real banks (see `tests/n64_soundfont.cpp`'s opt-in probe; no game
// bytes are committed and CI never depends on them).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/vadpcm.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace akseq::codec::n64 {

using base::Code;
using base::Error;

template <class T>
using Result = base::Result<T>;

// ---- fixed record sizes (docs/166 §3.1, §7.2, §8.5) ---------------------------------------

inline constexpr std::uint32_t kAudioTableHeaderBytes = 0x10;
inline constexpr std::uint32_t kAudioTableEntryBytes = 0x10;
inline constexpr std::uint32_t kSampleRecordBytes = 0x10;    // SoundFontSample
inline constexpr std::uint32_t kTunedSampleBytes = 0x08;     // {u32 sample; f32 tuning}
inline constexpr std::uint32_t kInstrumentBytes = 0x20;      // Instrument
inline constexpr std::uint32_t kDrumBytes = 0x10;            // Drum
inline constexpr std::uint32_t kSoundEffectBytes = 0x08;     // SoundEffect = one TunedSample
inline constexpr std::uint32_t kAdpcmLoopHeaderBytes = 0x10; // AdpcmLoopHeader
inline constexpr std::uint32_t kAdpcmLoopStateBytes = 0x30;  // header + s16 state[16]
inline constexpr std::uint32_t kAdpcmBookHeaderBytes = 0x08; // {s32 order; s32 predictors}
inline constexpr std::uint32_t kEnvelopePointBytes = 0x04;   // {s16 delay; s16 target}

// Sanity bounds so a corrupt count cannot drive an allocation or an O(n) loop over a megabyte of zeroes.
inline constexpr std::int32_t kMaxAudioTableEntries = 1 << 20;
inline constexpr std::int32_t kMaxSoundfontRecords = 1 << 16;
inline constexpr std::int32_t kMaxBookOrder = 8;        // docs/166 §8.3 (vadpcm.h "order = 1..8")
inline constexpr std::int32_t kMaxBookPredictors = 16;  // the frame header's predictor field is 4 bits

// A sample bank/table offset is a 32-bit byte offset; this keeps `romAddr + size` checkable.
inline constexpr std::uint32_t kMaxSegmentBytes = 0xFFFF'FFFFu;

// ---- AudioTable (docs/166 §3) -------------------------------------------------------------

// `medium` (docs/166 §3.1); the numeric values are the ROM's own.
enum class AudioStorageMedium : std::int8_t { Ram = 0, Reserved = 1, Cart = 2, DiskDrive = 3 };

// `cachePolicy` (docs/166 §3.1); the numeric values are the ROM's own.
enum class AudioCachePolicy : std::int8_t {
  LoadPermanent = 0,
  LoadPersistent = 1,
  LoadTemporary = 2,
  LoadEither = 3,
  LoadEitherNoSync = 4,
};

// The sample codecs (docs/166 §7.3). The numeric values are the ROM's own (`Sample.codec`).
enum class SampleCodec : std::int32_t {
  Adpcm = 0,        // 4-bit VADPCM, 9-byte frames of 16 samples
  S8 = 1,           // uncompressed 8-bit
  S16InMemory = 2,  // uncompressed 16-bit, must live in RDRAM
  SmallAdpcm = 3,   // 2-bit VADPCM, 5-byte frames of 16 samples
  Reverb = 4,       // reverb impulse sample (frame geometry not documented -> see resolveSampleSpan)
  S16 = 5,          // uncompressed 16-bit stream
};

// "Adpcm", "S8", ...; "Invalid" for a value outside 0..5.
[[nodiscard]] const char* sampleCodecName(int codec) noexcept;

// The payload bytes per VADPCM frame for a codec: 9 (Adpcm), 5 (SmallAdpcm); 1/2 for the uncompressed
// codecs (bytes per sample); -1 when this module refuses the codec. Codec 4 (Reverb) and any value > 5
// return -1: docs/166 §7.3 names CODEC_REVERB but does not state its frame geometry, and guessing a length
// is exactly what this parser must not do.
[[nodiscard]] std::int32_t sampleFrameBytes(int codec) noexcept;

// One 16-byte AudioTableEntry (docs/166 §3.1): the raw record fields only; the per-table meaning of
// `shortData1..3` lives in the accessors below (docs/166 §3.2). For the sequence table all three are 0; for
// the sample-bank table all three are 0; a soundfont entry packs sample-bank ids and record counts.
struct AudioTableEntry {
  std::uint32_t romAddr = 0;   // offset inside the table's data segment (or a target entry index when pointer)
  std::uint32_t size = 0;      // byte length; 0 => pointer entry (docs/166 §3.3)
  std::int8_t medium = 0;      // AudioStorageMedium
  std::int8_t cachePolicy = 0; // AudioCachePolicy
  std::int16_t shortData1 = 0;
  std::int16_t shortData2 = 0;
  std::int16_t shortData3 = 0;

  // Zero-size entry: `romAddr` is another entry's index, not a file offset (docs/166 §3.3).
  [[nodiscard]] bool isPointer() const noexcept { return size == 0; }

  // Soundfont-table short data: shortData1 = (normal << 8) | dd (docs/166 §3.2). 0xFF = "none".
  [[nodiscard]] int normalSampleBankId() const noexcept { return (shortData1 >> 8) & 0xFF; }
  [[nodiscard]] int ddSampleBankId() const noexcept { return shortData1 & 0xFF; }
  // Soundfont-table record counts: shortData2 = (numInstruments << 8) | numDrums, shortData3 = numSfx.
  [[nodiscard]] int numInstruments() const noexcept { return (shortData2 >> 8) & 0xFF; }
  [[nodiscard]] int numDrums() const noexcept { return shortData2 & 0xFF; }
  [[nodiscard]] int numSfx() const noexcept { return shortData3; }
};

// One decoded descriptor table: the AudioTable header fields plus its entries. `codeOffset`/`romAddr` are
// kept for provenance and for the entry-base law `data offset = table.romAddr + entry.romAddr`
// (docs/166 §3.5); both are 0 in the measured OoT tables.
struct AudioTable {
  std::uint32_t codeOffset = 0;    // where this table starts in the code segment
  std::int32_t numEntries = 0;
  std::int32_t unkMediumParam = 0; // header field; 0 in the measured OoT tables
  std::uint32_t romAddr = 0;       // header base added to every entry's romAddr
  std::vector<AudioTableEntry> entries;
};

// Per-version code-segment offsets of the four descriptor symbols (docs/166 §2.4). The caller derives them
// from the decomp's `version_config`/`config.yml` data (`symbol_vram - code_vram`); nothing here is
// version-specific. `sequenceFontTableLength` 0 means "derive it as sequenceTable - sequenceFontTable",
// which is exactly how the decomp computes it (docs/166 §3.1/§3.4); supply it when the addresses are not
// monotonic.
struct AudioTableAddresses {
  std::uint32_t soundFontTable = 0;
  std::uint32_t sequenceFontTable = 0;
  std::uint32_t sequenceTable = 0;
  std::uint32_t sampleBankTable = 0;
  std::uint32_t sequenceFontTableLength = 0;
};

// Follow pointer entries to the real entry index (docs/166 §3.3). A chain of at most 8 hops is accepted (the
// real tables chain once); a cycle, a negative/out-of-range index, or a dangling pointer is
// `CorruptHeader`, named with the index.
[[nodiscard]] Result<int> resolveAudioTableEntry(const AudioTable& table, int index);

// One per-sequence font list from `gSequenceFontTable` (docs/166 §3.4): the law is
//   offset = be16(sequenceFontTable[2 * seqId]);
//   numFonts = sequenceFontTable[offset];
//   fontIds  = sequenceFontTable[offset + 1 .. offset + numFonts];
struct SequenceFontList {
  std::uint16_t offset = 0;
  std::vector<std::uint8_t> fontIds;

  // The channel `font`/`fontinstr` operand maps in REVERSE through this list (docs/166 §7.4):
  //   realFontId = fontIds[numFonts - operand]
  // Returns that id, or -1 when `operand` is outside 1..numFonts (an operand of 0 names the last id:
  // docs/166's `realFontId = list[numFonts - operand]` is 1-based).
  [[nodiscard]] int resolveFontOperand(int operand) const noexcept;
};

// The four decoded descriptor tables plus the parsed sequence-font lists (docs/166 §3.5). The sequence-token
// tables' fonts are per sequence, and a pointer sequence entry (size 0) reuses the target's list; a caller
// that needs a pointer entry's fonts should resolve the entry first (docs/166 §3.3).
struct AudioTables {
  AudioTable soundFontTable;
  AudioTable sampleBankTable;
  AudioTable sequenceTable;
  std::uint32_t sequenceFontTableOffset = 0;  // code-segment offset of the raw font table
  std::uint32_t sequenceFontTableBytes = 0;
  std::vector<SequenceFontList> sequenceFonts;  // one per sequenceTable entry
};

// Parse the four descriptor tables out of the `code` segment (docs/166 §3). Every header field, enum value,
// pad byte, entry count, pointer target, sequence-font offset and font id is validated; refusals are named:
//   TooSmall        a table, the font table or an entry array starts/extends past the code segment
//   CorruptHeader   negative/oversized numEntries, non-zero pad, an out-of-range medium/cachePolicy enum, an
//                   entry whose romAddr+size overflows, a pointer target outside the table, a malformed
//                   gSequenceFontTable (offset past the blob, list past the blob, font id >= font count), or
//                   a font-table length that cannot be derived/supplied
[[nodiscard]] Result<AudioTables> parseAudioTables(std::span<const std::uint8_t> codeSegment,
                                                   const AudioTableAddresses& addresses);

// ---- soundfont (Audiobank/MML-font) file records (docs/166 §7.2, docs/167 §167.2.5) ------

// What a soundfont needs from its AudioTable entry (docs/166 §3.2/§7.2): the counts and the two sample-bank
// ids are NOT in the soundfont file. Also carries the Audiobank span and the provenance policy bytes.
struct SoundfontDescriptor {
  int fontId = 0;                       // the row in the game's soundfont table
  int numInstruments = 0;               // entry.numInstruments()
  int numDrums = 0;                     // entry.numDrums()
  int numSfx = 0;                       // entry.numSfx()
  int sampleBankIds[2] = {-1, -1};      // {normal, dd}; 0xFF/ -1 = none
  int medium = 2;                       // AudioStorageMedium value (2 = cart in every measured OoT entry)
  int cachePolicy = 2;                  // AudioCachePolicy value
  std::uint32_t segmentOffset = 0;      // offset of this soundfont inside the Audiobank segment
  std::uint32_t segmentSize = 0;        // its byte length
};

// Build the descriptor for one soundfont-table row (docs/166 §3.2/§7.2). `segmentOffset` is copied as the
// entry's romAddr; a caller whose table header has a non-zero romAddr adds it before slicing (docs/166 §3.5).
[[nodiscard]] SoundfontDescriptor describeSoundfont(const AudioTableEntry& entry, int fontId);

// A `TunedSample` (docs/166 §7.2): `sample` is the index into the parsed `Soundfont::samples` vector, -1 =
// none; `tuning` is the frequency scale factor (1.0 = the sample's base rate).
struct TunedSample {
  int sample = -1;
  double tuning = 1.0;
};

// A sample header as the soundfont states it (docs/166 §7.2 `Sample`, 0x10 bytes). The payload itself lives
// in the sample bank selected by `medium` (`resolveSampleSpan` below); `sampleBank` is the resolved bank id
// from the descriptor for the report. `loop`/`book` are resolved from their file offsets; `book` is the only
// addition to docs/167's shape (the bank builder's decoder needs the predictor coefficients).
struct SoundfontSample {
  int codec = 0;                    // SampleCodec value; may be outside 0..5 in corrupt data (callers refuse)
  int medium = 0;                   // 0 => sampleBankId[0], else sampleBankId[1] (docs/166 §7.2)
  std::uint32_t size = 0;           // payload bytes (9 or 5 per VADPCM frame, docs/166 §8.2)
  std::uint32_t sampleOffset = 0;   // Sample.sampleAddr: byte offset into the selected sample bank
  std::uint32_t loopOffset = 0;     // file offset of the AdpcmLoop, 0 = no loop record
  std::uint32_t bookOffset = 0;     // file offset of the AdpcmBook (never 0 in a valid file)
  std::uint32_t loopNumFrames = 0;  // AdpcmLoopHeader field at +0x0C (total decoded samples, docs/166 §8.5)
  int sampleBank = -1;              // resolved sample-bank id (for the report)
  VadpcmLoop loop;                  // 0x10 (no loop) or 0x30 bytes (with predictor state)
  VadpcmBook book;                  // order/predictors/coefficients (docs/166 §8.3)
};

// An `Instrument` (docs/166 §7.2, 0x20 bytes): a normal key range plus three TunedSamples.
struct SoundfontInstrument {
  int normalLow = 0;   // below this note use `low` (0 = unused)
  int normalHigh = 127; // above this note use `high` (127 = unused)
  TunedSample low;
  TunedSample normal;
  TunedSample high;
  int envelope = 0;    // file offset of the EnvelopePoint list (0 = default envelope)
  int decayIndex = 0;  // adsrDecayIndex (docs/166 §7.2)
};

// A `Drum` (docs/166 §7.2, 0x10 bytes). `semitone` is the drum's position in the font's drum list, which is
// the key that selects it when the channel's instrument operand is 0x7F (docs/166 §7.2).
struct SoundfontDrum {
  int semitone = 0;
  TunedSample sample;
  int envelope = 0;   // file offset of the EnvelopePoint list
  int decayIndex = 0; // adsrDecayIndex (the decomp's Drum calls it releaseRate; docs/166 §7.2)
  int pan = 64;       // 0..127 per-drum pan
};

// One parsed soundfont (docs/167 §167.2.5): the descriptor it was parsed with, its sampled records in the
// order the decomp's extractor discovers them (drums, then SFX, then instruments — docs/166 §7.2), its
// instrument slots MINUS the null program slots (docs/170 §8 counts "slots" from the descriptor and "real"
// from this vector), and the font's SFX list (SoundEffect entries, selected by operand 0x7E).
struct Soundfont {
  SoundfontDescriptor descriptor;
  std::vector<SoundfontSample> samples;        // deduplicated by file offset, first-reference order
  std::vector<SoundfontInstrument> instruments; // real entries only (null instrument slots skipped)
  std::vector<SoundfontDrum> drums;             // real entries only (null drum slots skipped)
  std::vector<TunedSample> soundEffects;        // exactly descriptor.numSfx entries
};

// Parse one Audiobank soundfont file (docs/166 §7.2; the file's own 3-u32 header points at the drum pointer
// list, the SFX list and the instrument pointer list). Every internal offset is validated by name:
//   TooSmall        the 8-byte file header or a referenced record is shorter than its fixed size
//   CorruptHeader   a list pointer off its 16-byte alignment, a list/pad extending past the blob, non-zero
//                   pointer-list padding, a struct pointer not 16-byte aligned, an out-of-range
//                   instrument/drum/SFX/sample/loop/book/envelope offset, a malformed book
//                   (order/predictors/coefficient count), a sample header flagged relocated, a book whose
//                   8-byte tail padding is missing/non-zero, or a count above the sanity bounds
//   UnsupportedValue a sample header whose codec is outside 0..5 (parsed codec ids are kept for the caller,
//                   but a header naming no documented codec is corrupt by the format's own enum)
[[nodiscard]] Result<Soundfont> parseSoundfont(std::span<const std::uint8_t> blob,
                                              const SoundfontDescriptor& descriptor);

// ---- sample payload resolution (docs/166 §7.3, §7.4) --------------------------------------

// A resolved sample payload: where it starts in the chosen bank, how many bytes, and what that means for the
// decoder. `vadpcmFrames`/`pcmSamples` are 0 for a codec that this module refuses (it reports none).
struct SampleSpan {
  int codec = 0;                 // SampleCodec value (docs/166 §7.3)
  int sampleBank = -1;           // the resolved bank id (or -1 when the caller supplied raw spans)
  std::uint64_t bankOffset = 0;  // byte offset of the payload inside the chosen bank blob
  // WHERE THE CHOSEN BANK STARTS INSIDE THE AUDIOTABLE SEGMENT (0 when the caller supplied raw bank spans, or
  // when the descriptor names bank table entry 0). `bankOffset` is bank-RELATIVE for both overloads, so a
  // caller that slices the whole Audiotable must add this first: doing so is the fix for the 2026-11-14
  // "bad intro samples" report (fonts whose normal bank is 2/3/5/6 - OoT's Deku Tree, Spirit Temple,
  // Jabu-Jabu and Goron City - decoded ANOTHER bank's bytes and refused the sample, so the whole bank
  // came out EMPTY and the song played with wrong material).
  std::uint64_t bankBase = 0;
  std::uint64_t bytes = 0;       // payload length (SoundfontSample::size)
  std::uint32_t vadpcmFrames = 0;   // whole frames the decoder consumes (payload / 9 or / 5)
  std::uint32_t pcmSamples = 0;     // decoded sample count (frames * 16 or uncompressed bytes per sample)
  std::uint32_t remainderBytes = 0; // payload bytes after the last whole frame; real OoT samples are ragged
};

// Resolve one sample against the two sample-bank blobs the descriptor names. `medium == 0` selects
// `sampleBank1` (sampleBankId[0]); any other medium value selects `sampleBank2` (sampleBankId[1]) — the law
// the decomp extractor applies (docs/166 §7.2 "bank1 if Sample.medium == 0 else bank2").
// Refusals by name:
//   UnsupportedValue  codec 4 (CODEC_REVERB: docs/166 §7.3 does not state its frame geometry) or any codec
//                     outside 0..5 ("not a documented SampleCodec"); the caller counts these
//   CorruptHeader     the selected bank is empty, or the payload would extend past the bank blob
//
// RAGGED PAYLOAD LAW. docs/166 §8.2 simplifies `Sample.size` to "9*nFrames", but the measured OoT corpus
// contradicts that: sample sizes are arbitrary byte counts and the decoders consume whole frames only (the
// decomp's `vadpcm_dec` reads `floor(size / frameBytes)` frames; docs/170 §8 measures 4,544,790 B /
// 548,660 frames). This function therefore accepts a ragged size and reports `vadpcmFrames` = whole frames
// plus `remainderBytes` = the ignored tail; it never refuses a size for not being frame-aligned.
[[nodiscard]] Result<SampleSpan> resolveSampleSpan(const SoundfontSample& sample,
                                                   std::span<const std::uint8_t> sampleBank1,
                                                   std::span<const std::uint8_t> sampleBank2);

// The same resolution at set level: pick the descriptor's bank id for the sample's medium, follow the
// sample-bank AudioTable (pointer aliases included, docs/166 §3.3), slice the Audiotable segment, then call
// the overload above. Refusals add: the descriptor names no bank for this medium, the bank id is outside the
// table, or the table's base/offset/size leaves the Audiotable segment (docs/166 §3.5:
// `base = table.romAddr + entry.romAddr`).
[[nodiscard]] Result<SampleSpan> resolveSampleSpan(const SoundfontSample& sample,
                                                   const SoundfontDescriptor& descriptor,
                                                   const AudioTables& tables,
                                                   std::span<const std::uint8_t> audiotableSegment);

}  // namespace akseq::codec::n64
