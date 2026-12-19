// Akao Sequencer — Conker's Bad Fur Day (Nintendo 64): the ROM container, the compact-sequence bank and
// the B1 sound bank.
//
// WHAT THIS IS. Conker is the third N64 audio family this project reads, and it is NOT the EAD
// Audioseq/MML machine the `mml_*` modules decode (docs/165/166): its sequences are a compact MIDI
// dialect driven by `n_csplayer.c`'s compact-sequence engine, and its instruments come from a bank that
// is a `B1` ALBankFile rather than a Zelda64 soundfont or an SM64 `.ctl`. This module is that family's
// READ layer only: the ROM's asset directory, the S1 sequence bank, the RZIP chunk that wraps the bank
// control graph, the decoded compact-sequence event stream, and the parsed B1 bank. It parses no model
// sequence, builds no bank and knows nothing about the canonical model (that is `conker_import.h`).
//
// THE CONTAINER (measured on the user's US ROM, 67,108,864 bytes, game code NFUE):
//   * A directory is a big-endian table at some ROM offset:
//         u32 tableBytes                       (multiple of 8, and it IS record 0's relative offset)
//         (tableBytes/8) x { u32 relativeOffset; u32 sizeAndFlags }
//     size = sizeAndFlags & 0x0FFFFFFF, flags = sizeAndFlags >> 28. Records are relative to the table's
//     own start, non-empty ones are ordered and disjoint and begin after the table, and a size-0 record
//     is an explicitly EMPTY slot (30 banks: 30 records; bank 0x16 is 462 records with 9 empty).
//   * An OUTER bank whose own flags are non-zero is one asset, not a directory (measured on bank 0x1D).
//   * Bank 0x17 is the audio bank: entry 0 = RZIP control graph (`B1`), 1 = external bank data,
//     2 = the VADPCM sample store, 3 = the `S1` compact-sequence bank, 4/5/6 = MP3 tables.
//
// THE LOCATOR IS STRUCTURAL, NEVER A HARD-CODED OFFSET. `locateConkerDirectory` scans the asset region
// for a table that parses as a directory with at least `minBanks` records, whose every unflagged bank's
// own inner directory also parses, and which carries the audio signature: one bank holds an entry that
// begins with the `S1` magic and one bank has an entry 0 that inflates to a `B1` header. That signature
// is what makes the hit Conker and not a table that merely looks like a directory.
//
// THE S1 SEQUENCE BANK (bank 0x17 entry 3, 685,656 bytes):
//   s16 0x5331 'S1'; s16 count (149); count x { u32 offset; u32 size }
// The first offset is the table's own length (0x4AC); payloads begin after it, 4-byte aligned.
//
// THE COMPACT SEQUENCE:
//   +0x00  16 x u32 big-endian track offsets (0 = the track is inactive)
//   +0x40  u32 division (ticks per quarter note: 384 on 117 sequences, 480 on 32)
// A track is a byte stream whose var-length delta precedes each event:
//   * `0xFE hi lo len` is a BACK-REFERENCE: the next `len` bytes are read from
//     `(position after these four code bytes) - (hi<<8 | lo)`. `0xFE 0xFE` is a literal 0xFE. A
//     back-reference source is never itself a back-reference (the driver copies the bytes).
//   * `0xFF type` is a meta event: 0x51 tempo (u24 microseconds per quarter note), 0x2F end of track,
//     0x2E loop start (u16 marker), 0x2D loop end (six PHYSICAL bytes, bypassing the back-reference
//     reader: loop count, current count, u32 backward distance from after the event).
//   * otherwise a MIDI status byte 0x8n..0xEn or running status. The CONSUMER replaces the status's
//     low nibble with the track index (`n_csq.c`: `status = (status & 0xf0) | track`), so the file's
//     channel nibble is not the channel; a note-on carries an extra var-length duration in ticks.
//
// THE B1 BANK. All pointers in the file are stored as OFFSETS; the game adds a base when it patches them
// in RAM. Three bases exist and they are not interchangeable (measured corpus, `conker_bank.py`):
//   * bank record pointers, and instrument 0's record: plain offsets into the CONTROL blob;
//   * instruments 1..n: ENCODED external pointers, `offset = (raw >> 5) & ~7` into the EXTERNAL blob,
//     `tag = raw & 0x1F`;
//   * instrument 0's sound pointers: the same encoding, into the EXTERNAL blob; every inner pointer of
//     those sounds (envelope/keymap/wavetable/loop/book) is SOUND-relative;
//   * instruments >= 1's sound pointers: plain offsets relative to the owning INSTRUMENT; the inner
//     pointers are INSTRUMENT-relative.
// Record layouts (big-endian):
//   ALBank      : s16 instCount; u8 flags; u8 pad; s32 sampleRate; u32 percussion; u32 inst[instCount]
//   ALInstrument: 12 x u8 (volume, pan, priority, flags, trem type/rate/depth/delay, vib type/rate/
//                 depth/delay); s16 bendRange; s16 soundCount; u32 sound[soundCount]
//   ALSound     : u32 envelope, keyMap, wavetable; u8 samplePan, sampleVolume, flags, pad       (16 B)
//   ALEnvelope  : s32 attackTime, decayTime, releaseTime (MICROSECONDS); u8 attackVolume,
//                 decayVolume; 2 pad
//   ALKeyMap    : u8 velocityMin, velocityMax, keyMin, keyMax, keyBase; s8 detune; 2 pad        (8 B)
//   ALWaveTable : u32 base (offset into the SAMPLE blob); s32 len (BYTES); u8 type; u8 flags;
//                 u8 useFlag; u8 pad; u32 loop; u32 book; u32 field14                          (24 B)
//   ALADPCMBook : s32 order; s32 npredictors; s16 coef[npredictors][order*8]
//   ALADPCMloop : u32 start, end, count (samples); s16 state[16]
// `field14` is 0 for 2,761 of the 2,786 sounds and 112 for the other 25; the game's patcher clears it,
// so it is carried but never interpreted. The wave's `useFlag` byte is the driver's own in-use flag and
// is 0 in the file.
//
// THE LAWS THIS PARSE SERVES (from the game's own player, `n_csplayer.c` / `n_seqplayer.c` / `n_csq.c`):
//   * `uspt = tempo / division` microseconds per tick; every sequence in the corpus writes a tempo at
//     tick 0 (`probe_census.py`), so the player's 488 us/tick default is never audible.
//   * a note sounds `uspt * duration` microseconds.
//   * a note's pitch is `2^(((key - keyBase) * 100 + detune + channelPitch) / 1200)`.
//   * a sound is selected by `keyMin <= key <= keyMax` and `velocityMin <= velocity <= velocityMax`.
// These are the import's business (`conker_import.cpp`), not this module's; they are recorded here
// because the record fields above only mean something in their light.
//
// EVIDENCE. Corpus counts in this header and in the tests are measured on the user's own ROM with the
// round's probes (`scratch/conker/tools/conker_rom.py`, `conker_bank.py`, `conker_seq.py`); the record
// layouts and the pointer bases are the game's own reader (`n_load.c`/`bnkf.c`/`n_sndplayer.c`) read as
// a GUIDELINE only — no reference source is copied into this file.
//
// This module is a pure function of its bytes: no file I/O, no UI, no globals (docs/83 section 2).

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/n64/n64_set.h"

#include <array>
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
// The container: the ROM's asset directory and the RZIP chunk
// =================================================================================================

// One record of a directory table. An EMPTY slot is a record whose size field is 0; the game's own
// loader walks the index space, so the slot's POSITION is what addresses it and `empty` says nothing
// lives there. `offset` is absolute in the ROM (the probe's relative offset + the table's start).
struct ConkerAssetRecord {
  bool empty = false;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  std::uint8_t flags = 0;
};

// One bank of the outer directory. `flags != 0` means the bank is ONE asset whose payload is
// [offset, offset+size) and it has no inner table (measured on bank 0x1D); such a bank gets exactly one
// record covering it, so a caller always indexes records the same way.
struct ConkerAssetBank {
  int index = 0;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  std::uint8_t flags = 0;
  std::vector<ConkerAssetRecord> records;
  int emptySlots = 0;
};

struct ConkerAssetDirectory {
  std::uint32_t tableOffset = 0;
  std::uint32_t tableBytes = 0;
  std::vector<ConkerAssetBank> banks;
  std::string note;  // how the table was found/validated (report only)
};

// The asset directory at `tableOffset`. Refusals by name: TooSmall (no room for the length word),
// CorruptHeader (a length that is not a multiple of 8, an empty outer record, a record out of order,
// a record past the image, or an inner table that does not parse inside its bank's span).
[[nodiscard]] Result<ConkerAssetDirectory> parseConkerDirectory(std::span<const std::uint8_t> rom,
                                                               std::uint32_t tableOffset);

// Structural scan for the Conker asset directory (see the header comment). `scanFrom` is where the
// scan starts (default 4 MiB: below it live the code and boot data, no asset table); `maxBanks`
// bounds a candidate's record count. A refusal is NoSequence ("no Conker asset table") with the
// candidate count in `detail`; an image too small to hold one is TooSmall.
[[nodiscard]] Result<ConkerAssetDirectory> locateConkerDirectory(std::span<const std::uint8_t> rom,
                                                                std::uint32_t scanFrom = 0x400000u,
                                                                int maxBanks = 128);

// RZIP = big-endian u32 decoded size followed by a RAW DEFLATE stream (zlib window bits -15).
// Refusals: TooSmall (under 5 bytes), Inflate (a stream that does not decode, does not reach its
// end, or whose length contradicts the declared size), UnsupportedValue (a declared size above
// `maxBytes`, so a malformed chunk cannot drive the allocation).
[[nodiscard]] Result<std::vector<std::uint8_t>> inflateRzip(std::span<const std::uint8_t> chunk,
                                                           std::uint32_t maxBytes = 64u * 1024u * 1024u);

// =================================================================================================
// The S1 compact-sequence bank
// =================================================================================================

inline constexpr std::uint16_t kConkerSequenceBankMagic = 0x5331u;  // 'S1'
inline constexpr std::uint16_t kConkerBankMagic = 0x4231u;          // 'B1'
inline constexpr std::uint32_t kConkerSequenceHeaderBytes = 68u;    // 16 offsets + division
inline constexpr int kConkerMaxTracks = 16;
inline constexpr int kBanjoTooieMaxTracks = 32;

enum class ConkerSequenceLayout : std::uint8_t {
  Standard16 = 0,     // 16 x u32 track offsets, u32 division (68-byte header)
  BanjoTooie32 = 1,   // u32 division, u32 trackCount (1..32), trackCount x u32 offsets
};

// One sequence's span inside the S1 bank.
struct ConkerSequenceEntry {
  std::uint32_t offset = 0;  // from the S1 bank's start
  std::uint32_t size = 0;
};

// Parse the S1 bank's table. Refusals: TooSmall (no header), BadSignature (not 'S1'),
// CorruptHeader (a negative/zero count, a table longer than the blob, a span outside the blob).
[[nodiscard]] Result<std::vector<ConkerSequenceEntry>> parseConkerSequenceBank(
    std::span<const std::uint8_t> s1);

// =================================================================================================
// The decoded compact sequence
// =================================================================================================

enum class ConkerEventKind : std::uint8_t {
  NoteOn = 0,        // 0x9n with a var-length duration; `durationTicks` is that duration
  NoteOff = 1,       // 0x8n (none in the corpus, but the reader must not invent one)
  PolyPressure = 2,  // 0xAn
  ControlChange = 3, // 0xBn
  ProgramChange = 4, // 0xCn (one data byte)
  ChannelPressure = 5,  // 0xDn (one data byte)
  PitchBend = 6,     // 0xEn
  Tempo = 7,         // meta 0x51: `tempoMicrosPerQuarter`
  LoopStart = 8,     // meta 0x2E: `loopMarker`
  LoopEnd = 9,       // meta 0x2D: `loopCount`, `loopCurrent`, `loopBackDistance`
  EndOfTrack = 10,   // meta 0x2F
};

struct ConkerEvent {
  ConkerEventKind kind = ConkerEventKind::EndOfTrack;
  std::int32_t tick = 0;       // source ticks from the track's start
  std::int32_t durationTicks = 0;  // NoteOn only: the var-length duration
  int status = 0;              // the status NIBBLE as stored (0x90, 0xB0, ...)
  int data1 = 0;
  int data2 = 0;
  std::int32_t tempoMicrosPerQuarter = 0;  // Tempo
  int loopMarker = 0;                      // LoopStart: the u16 marker
  int loopCount = 0;                       // LoopEnd
  int loopCurrent = 0;                     // LoopEnd
  std::uint32_t loopBackDistance = 0;      // LoopEnd: backward distance from after the event
  std::uint32_t byteOffset = 0;            // where the event's status byte started (track-relative)
};

// One track. `endTick` is the tick of its EndOfTrack (0 for a track that has none, which the decoder
// reports as an error rather than a truncation).
struct ConkerTrack {
  int index = 0;
  std::uint32_t startOffset = 0;
  std::int32_t startTick = 0;  // the leading var-length delta
  std::int32_t endTick = 0;
  bool reachedEnd = false;
  int backReferences = 0;
  std::vector<ConkerEvent> events;
};

struct ConkerSequence {
  std::int32_t division = 0;  // ticks per quarter note
  std::int32_t lengthTicks = 0;  // the last EndOfTrack
  std::vector<ConkerTrack> tracks;  // always 16; `events` empty for an inactive track
  int activeTracks = 0;
  int notes = 0;
  int tempos = 0;
  int loopStarts = 0;
  int loopEnds = 0;
  std::vector<std::string> diagnostics;
};

// Decode one compact sequence. Refusals by name (never a partial timeline): TooSmall,
// CorruptHeader (division 0, a track offset outside the sequence or before the header, a track whose
// back-reference leaves the sequence, a meta type the format does not define), TrackOutOfRange (a
// track that reads past its own span), EventLimit (more than `maxEventsPerTrack` events, i.e. a loop
// in the byte stream), UnknownOpcode (a status byte outside 0x8n..0xEn).
[[nodiscard]] Result<ConkerSequence> decodeConkerSequence(
    std::span<const std::uint8_t> sequence, int maxEventsPerTrack = 100000,
    ConkerSequenceLayout layout = ConkerSequenceLayout::Standard16);

// =================================================================================================
// The player's own walk of ONE track: the loops followed
// =================================================================================================
//
// `decodeConkerSequence` reads each track LINEARLY, which is what a census wants but not what the engine
// plays. A loop end (`meta 0x2D`) is TRACK-LOCAL: `current == 0` falls through, `0xFF` jumps that track's
// cursor back FOREVER, and any other value decrements and jumps, so the section plays `count` times. A song
// whose drum track repeats a two-bar pattern while the lead plays through (GoldenEye 007's whole corpus,
// `goldeneye.h`) therefore decodes to a timeline nothing like what sounds. This is the compact-sequence
// machine's own law (`cseq.c`'s `__alCSeqGetTrackEvent`, the same code Conker's `n_csq.c` derives from):
// the walk follows every jump and stamps each event with the tick it PLAYS at.

// The section a track repeats forever, as the walk first met it.
struct ConkerPatternLoop {
  std::int32_t startTick = 0;  // the track's clock when the cursor stands at the jump target
  std::int32_t endTick = 0;    // the clock at the loop end (one period later on every later pass)
  // The section's events on their LAST first-pass play, ticks RELATIVE to `startTick` (0 <= tick <=
  // period). Inner finite loops are already expanded in it.
  std::vector<ConkerEvent> pattern;
  [[nodiscard]] std::int32_t period() const noexcept { return endTick - startTick; }
};

struct ConkerPlayedTrack {
  std::vector<ConkerEvent> events;  // played ticks, up to the stop; loop metas are consumed, not listed
  bool reachedEnd = false;          // an end-of-track stopped the walk
  std::int32_t endTick = 0;         // the end-of-track's played tick (`reachedEnd`)
  bool loops = false;               // an infinite loop stopped the walk
  ConkerPatternLoop loop;           // valid when `loops`
  int finitePasses = 0;             // jumps made by counted loops (each one is a pass the linear decode lacks)
  int backReferences = 0;
};

// Walk track `trackIndex` (0..15) the way the player does. The walk stops at the track's end-of-track or at
// the FIRST infinite loop end - the point from which the track repeats `loop` forever - so the result is the
// track's first pass and nothing speculative. Refusals are the decoder's own, by name.
[[nodiscard]] Result<ConkerPlayedTrack> playConkerTrack(
    std::span<const std::uint8_t> sequence, int trackIndex, int maxEvents = 2000000,
    ConkerSequenceLayout layout = ConkerSequenceLayout::Standard16);

// =================================================================================================
// The song the engine PLAYS: the track-local loops expanded to one linear timeline
// =================================================================================================
//
// THE MODEL HAS ONE SONG LOOP; the compact sequence has one PER TRACK. This is the honest translation, and it
// is a STEADY-STATE one (measured on GoldenEye 007's 63 songs: 693 tracks loop forever, 54 of them on a period
// that does not divide the song loop - a drum pattern against a longer lead):
//   * the HORIZON `H` is the latest point any track loops back from (the outermost loop), and the LOOP START
//     `S` is an outermost track's own section start - the candidate that aligns the most periods;
//   * the INTRO `[0, S)` is every track's first pass, counted loops expanded;
//   * the LOOP `[S, H)` is the steady state: each looping track repeats its section anchored where the
//     engine anchors it, a track that ended is silent, and a pattern whose period divides `H - S` is exactly
//     what the engine keeps playing there;
//   * what the engine plays ONCE inside `[S, H)` - a track's own intro before its pattern starts, a one-shot
//     track's tail - cannot live in a loop that repeats forever: the steady state replaces it, and every such
//     event is COUNTED in the facts, never silently kept or dropped.
// The result is a `ConkerSequence` whose tracks carry the played ticks and, on every looping track, exactly
// one `LoopStart`/`LoopEnd` pair at `S`/`H` - the shape the Conker mapper reads as the song loop.

struct ConkerLoopFacts {
  bool hasSongLoop = false;
  std::int32_t loopStartTick = -1;  // S, source ticks
  std::int32_t loopEndTick = -1;    // H
  int patternTracks = 0;        // tracks that repeat a section forever
  int finitePasses = 0;         // counted-loop passes the linear decode does not have
  int patternCycles = 0;        // pattern cycles unrolled into `[S, H)`
  int misalignedTracks = 0;     // patterns whose period does not divide the song loop (a seam at `H`)
  int onceOnlyEvents = 0;       // first-pass events inside `[S, H)` the steady state replaces
  int onceOnlyNotes = 0;        //   ... of which note-ons
  int oneShotTailTracks = 0;    // one-shot tracks whose first pass runs past `S` (they go silent at the loop)
  int oneShotTailNotes = 0;     //   ... note-ons lost with their tails
  int linearNotes = 0;          // the first passes' note-ons (what a linear decode counts)
  int playedNotes = 0;          // the expanded timeline's note-ons
  std::vector<std::string> diagnostics;
};

// `expandConkerLoops`: walk every track (`playConkerTrack`), then build the timeline above. The refusal is the
// walk's own, by name.
[[nodiscard]] Result<ConkerSequence> expandConkerLoops(
    std::span<const std::uint8_t> sequence, ConkerLoopFacts* facts = nullptr,
    ConkerSequenceLayout layout = ConkerSequenceLayout::Standard16);

// =================================================================================================
// The B1 sound bank
// =================================================================================================

struct ConkerEnvelope {
  std::int32_t attackTime = 0;   // microseconds
  std::int32_t decayTime = 0;
  std::int32_t releaseTime = 0;
  int attackVolume = 0;  // 0..127
  int decayVolume = 0;   // 0..127
};

struct ConkerKeyMap {
  int velocityMin = 0;
  int velocityMax = 127;
  int keyMin = 0;
  int keyMax = 127;
  int keyBase = 60;
  int detune = 0;  // signed cents
};

struct ConkerLoop {
  std::uint32_t start = 0;  // samples
  std::uint32_t end = 0;    // samples
  std::uint32_t count = 0;  // 0xFFFFFFFF on every looped wave in the corpus
  std::array<std::int16_t, 16> state{};
};

struct ConkerBook {
  int order = 0;
  int npredictors = 0;
  std::vector<std::int16_t> coefficients;  // npredictors * order * 8, file order
};

// One wavetable record plus the records it points at. `sampleOffset`/`sampleBytes` are the payload's
// span inside the SAMPLE blob; `hasLoop`/`hasBook` are false when the record's pointer is 0.
struct ConkerWaveTable {
  std::uint32_t sampleOffset = 0;
  std::int32_t sampleBytes = 0;
  int type = 0;   // 0 = ADPCM (every wave in the corpus)
  int flags = 0;
  int useFlag = 0;  // byte +0xA: the driver's in-use flag; 0 in the file
  std::uint32_t field14 = 0;  // carried, never interpreted (see the header comment)
  bool hasLoop = false;
  ConkerLoop loop;
  bool hasBook = false;
  ConkerBook book;
  // WHERE THE SAMPLE'S OWN BYTES START, AND HOW THE SDK'S BANK FILE PHRASES THEM.
  //
  // MEASURED (2026-11-28, GoldenEye 007's two bank files): in the SDK's OWN `ALBankFile` - the layout that
  // `ConkerBankPointers::PlainOffsets` reads, which is the only place this applies - every wave's frame stream
  // begins SEVEN bytes after the offset its `base` field states. The phase is not a guess: at exactly +7,
  // 136/136 of the music bank's waves and 261/261 of the effects bank's carry a 9-byte frame header whose
  // predictor page is inside the book for >= 99% of their frames (all of them for 131 and 256 respectively),
  // while every other phase in 0..15 scores about 1/16 - random data. The seven bytes are the tail of the
  // preceding asset (the sample segment's real origin sits 7 bytes past the 16-byte boundary this reader derives
  // from the control graph's extent); they are carried, never decoded. Conker's Rare-encoded bank has no such
  // prefix, so `payloadOffset == sampleOffset` there.
  //
  // `plainOffsets` also tells the transcode that a handful of frames may name a predictor page past its book
  // (measured: < 1% of frames). The hardware indexes the book without a bounds check, so those frames are
  // CLAMPED into the last predictor rather than refused - refusing the sample would cost the song its bank over
  // a handful of frames, which is the wrong trade for audio.
  std::uint32_t payloadOffset = 0;
  std::int32_t payloadBytes = 0;
  bool plainOffsets = false;
  bool seedLoopState = true;
  bool clampPredictor = false;
  // The whole-frame count the ADPCM decoder can read: payloadBytes / 9 frames of 16 samples.
  std::uint32_t vadpcmFrames = 0;
  std::uint32_t vadpcmSamples = 0;
};

// One ALSound plus the records it names. `envelope`/`keyMap`/`wave` index the bank's vectors.
struct ConkerSound {
  int index = 0;  // index in the bank's flat sound list (instrument order, then sound order)
  int instrument = 0;
  int soundInInstrument = 0;
  int tag = 0;  // the encoded pointer's low-5-bit tag (0 for a plain pointer)
  int envelope = -1;
  int keyMap = -1;
  int wave = -1;
  int samplePan = 0;     // 0..128, 64 = centre (added to the channel pan)
  int sampleVolume = 0;  // 0..127
  int flags = 0;
  int soundOffset = 0;   // absolute offset inside the EXTERNAL blob
};

struct ConkerInstrument {
  int index = 0;
  bool present = false;
  int volume = 0;
  int pan = 64;
  int priority = 0;
  int flags = 0;
  std::array<int, 4> tremolo{};  // type, rate, depth, delay
  std::array<int, 4> vibrato{};
  int bendRange = 200;  // cents; a pitch bend spans +-bendRange
  std::vector<int> sounds;  // indices into ConkerBank::sounds
  int tag = 0;
  std::uint32_t offset = 0;  // where the record sits (CONTROL for instrument 0, EXTERNAL otherwise)
  bool inControl = false;
};

struct ConkerBank {
  int revision = 0;
  int sampleRate = 22050;
  int percussion = 0;
  std::vector<ConkerInstrument> instruments;
  std::vector<ConkerSound> sounds;
  std::vector<ConkerEnvelope> envelopes;
  std::vector<ConkerKeyMap> keyMaps;
  std::vector<ConkerWaveTable> waves;
  int nullInstruments = 0;  // an instrument pointer of 0: the engine mutes it
  int parseErrors = 0;      // sounds whose records could not be read; each named in `diagnostics`
  int loopSpanAnomalies = 0;  // a loop whose end is past the payload's whole-frame length
  std::vector<std::string> diagnostics;
};

// HOW THE BANK FILE'S POINTERS ARE WRITTEN. The record layouts above are the AL family's, but Conker's
// build RE-ENCODES its pointers (the three bases listed above). A game that ships the SDK's own bank file
// untouched (GoldenEye 007's `instruments.ctl`, `goldeneye.h`) has every pointer be a PLAIN offset from the
// file's start, so the same record graph is read through this switch rather than a second parser.
enum class ConkerBankPointers : std::uint8_t {
  RareEncoded = 0,       // Conker's own three bases (`control` and `external` are different blobs)
  PlainOffsets = 1,      // file-relative pointers, 7-byte ADPCM frame prefix, no loop-state seeding (GoldenEye)
  PlainOffsetsDirect = 2, // file-relative pointers, +0 ADPCM frame stream, loop-state seeding enabled (DK64)
  // Banjo-Kazooie (2026-11-28, docs/223): plain file-relative pointers like GoldenEye's, but its frame
  // streams start AT the wave's base (244/244 music waves and 402/402 sfx waves score a perfect frame
  // header at +0, ~1/16 at every other phase - the probe is scratch/banjo/tools/bk_align.cpp), and the
  // file's ALADPCMloop states do not fit its decode (the audit's least-squares gain ~0, GoldenEye's
  // finding too), so no loop-state seeding either.
  PlainOffsetsAtBase = 3,
  // Banjo-Tooie (2026-11-29): flat bank table (u16 instCount, u16 pad, s32 sampleRate, instCount x 18B
  // instruments, aligned 216-byte sound+envelope+keymap+wave+book+loop records) with +0 ADPCM frame
  // streams, verified loop-state seeding (99/99 exact), and predictor clamping.
  BanjoTooieFlat = 4,
};

// The 7-byte prefix the SDK's OWN bank file puts between a wave's `base` and its frame stream
// (`ConkerWaveTable::payloadOffset` carries the measurement). Applies to `PlainOffsets` only.
inline constexpr std::uint32_t kPlainBankWavePrefixBytes = 7u;

// Parse the three bank blobs: `control` (the inflated RZIP entry 0, a `B1` ALBankFile), `external`
// (bank 0x17 entry 1) and `samples` (entry 2, the VADPCM store). The sample bytes are NOT copied into the
// bank: a wave names its span, and the caller keeps the sample blob (the set image carries it).
// Refusals: TooSmall, BadSignature (not 'B1'), CorruptHeader (an instrument/sound/record pointer
// outside its blob, a negative count). A malformed SOUND is not a refusal: it is counted, named in
// `diagnostics`, and left out of `sounds` (one bad record must not make a 2,786-sound bank unreadable).
[[nodiscard]] Result<ConkerBank> parseConkerBank(std::span<const std::uint8_t> control,
                                                 std::span<const std::uint8_t> external,
                                                 std::span<const std::uint8_t> samples,
                                                 ConkerBankPointers pointers = ConkerBankPointers::RareEncoded);

// The bank's own key/velocity search, as the player performs it (`__n_lookupSoundQuick`): the sound
// whose keymap covers BOTH the key and the velocity, or -1. A linear scan so a bank whose sounds are
// not sorted by key still resolves (the player's binary search assumes they are; the parse measures
// the difference in `diagnostics`).
[[nodiscard]] int conkerLookupSound(const ConkerBank& bank, int instrument, int key, int velocity);

// Every (instrument, key) pair the corpus's music reaches, resolved against the bank: the bank
// builder's input. Kept here so the import does not walk two graphs.
struct ConkerUse {
  int instrument = 0;
  int key = 0;
  int velocity = 0;
  int sound = -1;  // -1: the bank has no sound for this pair (the engine plays silence)
};

// =================================================================================================
// The game's default aux-bus FX parameters (the reverb the songs actually play through)
// =================================================================================================
//
// WHAT THIS IS. The driver builds its two aux buses from ONE parameter block per bus (`n_alFxNew`,
// `config.params[2]`, `fxTypes = {6,6}` = AL_FX_CUSTOM): `{ sectionCount, length, then per section
// input, output, feedback, feedforward, gain, chorusRate, chorusGain, lowpassCutoff }` - 2 + 8*8 = 66
// ints. The block lives in the game's data segment; `config/profiles/us.yaml` maps the main segment as
// RAM = ROM + 0x80000000, so the decomp's `D_8002AE54` is ROM `0x2AE54`, and the MEASURED block there
// (2026-11-28, `scratch/conker/tools/probe_fx_dump.py`) is:
//
//   bus 0: 8 sections, delay line 6,712 samples (0.30 s at 22,050 Hz) - a parallel delay network whose
//          sections tap 192/392, 880/2816, 1056/2112, 3520/6160, 3696/5280 and 5280/5944 samples, plus a
//          chorus section (chorusRate 380, chorusGain 10) and a low-pass on every voiced tap;
//   bus 1: 1 section, 1,760 samples, feedback 13,108/16,384 (0.80), gain 29,493/16,384 (1.80) - a simple
//          echo.
//
// THE LOCATOR IS STRUCTURAL, NOT AN ADDRESS: a candidate block must parse as the whole parameter grammar
// (1..16 sections, a delay length, and per section input < output <= length, coefficients within +-1.0, a
// Q14 gain, a chorus pair and an LPF cutoff) AND the block exactly 66 ints later must parse too. On the
// retail ROM that predicate has EXACTLY ONE hit, and it is the address the decomp names.
//
// WHAT IT IS FOR. The Effects tab's reverb page: these are the values the songs play through, so a page
// that showed anything else would be a second opinion. The unit is the driver's, not the Player's PSX
// preset model; carrying it into PLAYBACK is a separate increment, so nothing here claims the current
// render sounds these.
struct ConkerFxSection {
  int inputSamples = 0;   // tap point, in samples of the delay line
  int outputSamples = 0;
  int feedback = 0;       // Q15 (+-1.0 = +-16384)
  int feedforward = 0;    // Q15
  int gain = 0;           // Q14 (16384 = 1.0)
  int chorusRate = 0;     // 0 = no chorus; else the resample increment's numerator
  int chorusGain = 0;
  int lowpassCutoff = 0;  // 0 = no low-pass; else the normalized coefficient (Q15)
};

struct ConkerFxBus {
  int sectionCount = 0;
  int lengthSamples = 0;
  std::vector<ConkerFxSection> sections;
};

struct ConkerFxParameters {
  ConkerFxBus bus[2];
  // WHICH BUS THE SONG'S CHANNELS SELECT (CC92, filled from the import): the source pulls a bus only for the
  // voices that name it, so a song on bus 0 must not hear bus 1's single-tap echo. 0 when never selected.
  int activeBus = 0;
  std::string note;  // where they were found
};

// Parse a parameter block pair at `romOffset` (bus 0, then bus 1 exactly 66 ints later). Refusals:
// TooSmall / CorruptHeader naming the bus and the section that failed.
[[nodiscard]] Result<ConkerFxParameters> parseConkerFxParameters(std::span<const std::uint8_t> rom,
                                                                 std::uint32_t romOffset);

// The structural finder described above. Refusals: NoSequence ("no aux-bus parameter block") with the
// candidate count named, or CorruptHeader when more than one block passes (ambiguous - refuse rather than
// pick one).
[[nodiscard]] Result<ConkerFxParameters> locateConkerFxParameters(std::span<const std::uint8_t> rom,
                                                                 std::uint32_t scanFrom = 0x1000u,
                                                                 std::uint32_t scanTo = 0x40000u);

// THE MEASURED RETAIL AUX-BUS TEMPLATE (docs/220): the values at ROM 0x2AE54 (bus 0 8 sections on a
// 6712-sample line, bus 1 1 section on 1760), offered by the Reverb tab's N64 template catalogue so a
// template can name the game without a cartridge loaded. Playback of a Conker song still uses the block
// located in the user's own ROM (`locateConkerFxParameters`), not this constant.
[[nodiscard]] ConkerFxParameters conkerTemplateFxParameters();

// =================================================================================================
// The audio set of a Conker ROM (the one in-memory container the driver contract reads)
// =================================================================================================
//
// WHAT IT CARRIES. The set image is `n64_set.h`'s `N64S` container with `abiHint == MmlAbiId::Conker`:
//   * one `ConkerControl` blob - bank 0x17 entry 0 after its RZIP step (the `B1` ALBankFile);
//   * one `Soundfont` blob    - entry 1, the external bank data (1,762 SFX + 1,024 music sound records);
//   * one `SampleBank` blob   - entry 2, the 21.7 MB VADPCM store (a copy: the set must not alias the
//                               user's ROM buffer, which the driver contract does not keep alive);
//   * one `Sequence` blob per compact sequence, in S1 order, named "Sequence <n>" - so the Song List, the
//                               `sequenceIndex` selection and `importN64Set` all work as they do for the
//                               extracted-set and USF routes.
// The directory is located structurally (`locateConkerDirectory`); the options' `directory` overload lets a
// caller that already located it (the UI open route) reuse the walk instead of scanning twice.
[[nodiscard]] Result<N64SetImage> buildConkerSet(std::span<const std::uint8_t> rom, MmlAbiId abiHint,
                                                 std::string* detail = nullptr);
[[nodiscard]] Result<N64SetImage> buildConkerSet(std::span<const std::uint8_t> rom,
                                                 const ConkerAssetDirectory& directory,
                                                 std::string* detail = nullptr);

}  // namespace akseq::codec::n64
