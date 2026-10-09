// Akao Sequencer — SNES AKAO Version 1 (Final Fantasy IV / FF2us) decoder and FF4 -> FF7 converter.
//
// WHY THIS FILE WAS REWRITTEN. The first version of this decoder was a guess stack: it read a ROM
// with a 16-bit length prefix, split the note byte as `durIndex = op / 14` against a 15-entry table,
// gave 0xD3 one operand byte, skipped every opcode it did not know by ONE byte (which desynchronised
// the rest of the track), and produced a Sequence the FF7 encoder could not write at all - seq.size,
// seq.length, seq.trackBits, Track::offset and every Event::operandBytes were left at zero. It could
// not be imported, exported or played. docs/24-ff4-snes-akao-reference.md lists each guess and the
// evidence that kills it; every claim below is checked against that document or against a primary
// source, and the sections it cites are named in the comment.
//
// THE INPUT. A `.spc` is a 64 KiB snapshot of the SPC700's ARAM plus the DSP's 128 registers, taken
// while the song was loaded, so the driver's own tables, the sequence and the song's samples are all
// present at the addresses the hardware used (docs/24 section 1):
//
//   ARAM (64 KiB)      file offset 0x100
//   DSP registers      file offset 0x10100  (128 bytes)
//   song title (32 B)  file offset 0x2E
//   song header        ARAM 0x2000: EIGHT little-endian u16 track pointers and nothing else.
//                      0x0000 means the track is unused. There is NO length field here; the ROM copy
//                      of the same song has one, and looking for it in an SPC is guess #9 of docs/24
//                      section 7.
//
// THE DRIVER'S OWN TABLES ARE USED, NOT COPIED CONSTANTS (docs/24 section 1.2). The note-length
// table (15 entries), the VCmd operand-length table (48 entries indexed by `cmd - 0xD2`) and the
// tuning table are located by byte pattern inside the snapshot. Only when a pattern is absent does
// this file fall back to the documented values, and that fallback is recorded in diagnostics.
//
// NOTES (docs/24 section 3):
//   noteIndex = opcode / 15      (0..13)   0..11 = C..B, 12 = rest, 13 = tie
//   durIndex  = opcode % 15      (0..14)   index into the driver's note-length table, PPQN 48
//   clock     += length                    a rest and a tie advance it too
//   sounding   = length - 2                (the driver's release overlap)
//   key        = octave * 12 + noteIndex + transpose, octave starts at 6
// `14 * 15 = 210 = 0xD2`, which is exactly why the note range ends there.
//
// LOOPS AND JUMPS (docs/24 section 2.1): E0 count pushes a loop (count 0 = forever), F0 closes it,
// F5 count,dest is a loop break, F4 is an unconditional jump, F1 ends the track. Nesting is four
// deep. Every FF4 song in the set loops forever, so a bounded walk is mandatory: this decoder stops
// at the first wrap (an F0 whose count is infinite, or an F4/F5 that returns to an address already
// executed) and records the loop point rather than spinning.
//
// ---------------------------------------------------------------------------------------------
// THE CONVERSION TO FF7 AKAO
// ---------------------------------------------------------------------------------------------
//
// The converted Sequence is laid out so that `akao::encode()` accepts it with ZERO unclaimed bytes:
// the header scalars (id, size, length, trackBits), every Track::offset and every Event::offset are
// assigned, events within a track are contiguous, tracks follow one another with no gap, each
// Event::operandBytes matches its opcode, and every byte of [0x14 + 2*tracks, length) is claimed by
// exactly one event. `akao_encode.cpp` reads exactly those fields (see scratch/arch-recon/REPORT.md
// section A "What the ENCODER actually consumes").
//
// NOTE LENGTHS - 15 IN, 11 OUT, A RUNNING REMAINDER. FF4's driver table has fifteen lengths
// {192,144,96,72,64,48,36,32,24,16,12,8,6,4,3}; FF7 packs the length into the note opcode as
// `class * 11 + lengthIndex` over eleven values (docs/24 section 7, guess #7). The two sets are not
// nested, so a naive `min(durIndex, 10)` clamp silently rewrites the timing of the 11th-15th lengths
// and the timeline drifts. This converter instead keeps the error in a running remainder:
//
//     exact   = ff4Length + carry
//     chosen  = the FF7 length nearest `exact` (ties take the LONGER value)
//     carry   = exact - chosen            // carried into the next note of the same track
//
// so the accumulated error never exceeds half the gap between two FF7 lengths (~2 ticks) and the
// onsets stay aligned for the whole song. The remainder is per track and resets with it. The chosen
// index is written into the opcode and the FF7 clock advances by the chosen length, so the model,
// the encoder and the player all agree on the timeline.
//
// TEMPO (docs/24 section 5). FF4: `bpm = 60000000 / (48 * 125 * 0x24) * tempo / 256`, i.e.
// `277.7778 * tempo / 256`. FF7 stores a 16-bit PERIOD and the player converts it with
// `bpm = period * 0.0046512` at PPQN 48 (core/src/play/player.cpp:498-508).
//
// THE TASK BRIEF GAVE THIS INVERSE AS `period = round(60000000 / (bpm * 48))`, AND THAT IS WRONG.
// It is not the inverse of the formula the player uses: for 120 BPM it yields 10416, which the player
// reads back as 48.4 BPM - the very bug scratch/arch-recon/REPORT.md section F14 item 7 records in
// the old code. This file uses the actual inverse, `period = round(bpm / kBpmPerPeriod)` with
// kBpmPerPeriod = 60 * 4233600 / (48 * 65536 * 17361) = 0.004651162..., so that the mandated tempo
// round-trip (encode a tempo, decode it, agree within 0.5%) can hold, and both helpers are exposed so
// a test can check it without re-deriving the constant.
//
// COMMAND MAPPING. Every FF4 command is either converted to its closest FF7 equivalent or dropped,
// never skipped: the operand width always comes from the driver's table, so the walk cannot desync.
// Every drop, every folded command and every clamped operand is counted and written to
// `Sequence::diagnostics` (and to Ff4Song::commandCounts), so nothing is lost silently. The mapping:
//
//   FF4                        FF7                                   note
//   D2 TempoFade len==0        0xE8 Tempo (2)                        period from section 5
//   D2 TempoFade len!=0        0xE9 TempoFade (3)                    length clamped to 255
//   D3 NOP1                    dropped                               three operand bytes, consumed
//   D4 EchoVolume              0xEA ReverbDepth (2)                  depth = the byte
//   D5 EchoFeedbackFIR         0xEA ReverbDepth (2)                  FIR index dropped
//   D6 PitchSlideOn            0xA4 PitchSlide (2)                   delay dropped
//   D7 TremoloOn               0xB8 Tremolo (3) + 0xB9 depth (1)     depth goes to 0xB9, not 0xB8
//   D8 VibratoOn               0xB4 Vibrato (3) + 0xB5 depth (1)     same reason
//   D9 PanLfoOnWithDelay       0xBC PanLfo (2) + 0xBD depth (1)      delay dropped
//   DA Octave                  folded into the note bytes            exact, not approximate
//   DB ProgramChange           0xA1 ProgramChange (1)                instrument mapping, see below
//   DC VolumeEnvelope          dropped                               FF4's envelope preset table is
//                                                                     not established anywhere here
//   DD GainRelease             0xB2 AdsrReleaseRate (1)
//   DE DurationRate            dropped                               a percentage FF7 cannot express
//   DF NoiseFreq               0xAC NoiseClock (1)
//   E0 LoopStart               folded into the unrolled walk
//   E1/E2 OctaveUp/Down        folded into the note bytes
//   E3/E4/E5 NOP               dropped
//   E6 PitchSlideOff           dropped                               FF7's 0xA4 is one-shot
//   E7/E8/E9 off               0xBA / 0xB6 / 0xBE
//   EA/EB EchoOn/Off           0xC2 / 0xC3 ReverbOn/Off
//   EC/ED NoiseOn/Off          0xC4 / 0xC5 NoiseOn/Off
//   EE/EF PitchModOn/Off       0xC6 / 0xC7 PitchModOn/Off
//   F0 LoopEnd                 folded into the unrolled walk
//   F1 End                     0xA0 End                             one per FF7 track
//   F2 VolumeFade len==0       0xA3 Volume (1)                      volume >> 1 (docs/24 reference)
//   F2 VolumeFade len!=0       0xA9 ExpressionFade (2)              length clamped to 255
//   F3 PanFade len==0          0xAA Pan (1)
//   F3 PanFade len!=0          0xAB PanFade (2)                     length clamped to 255
//   F4 Goto                    control flow, followed               an F4 loop becomes 0xC8/0xC9
//   F5 LoopBreak               control flow (branch when the count matches), followed
//   F6 Unknown                 fall-through, counted as undetermined
//   F7..FF End                 0xA0 End
//
// PAN UNIT. FF4's pan byte spans 0..255 with 128 as the centre (the set contains 64, 128 and 255),
// so it is scaled linearly onto FF7's 0..127. Volume is NOT guessed: the reference decoder converts
// it with `>> 1`, and so does this file.
//
// AN INFINITE FF4 LOOP BECOMES 0xC8 LoopStart / 0xC9 LoopUntil. FF7's LoopUntil operand 0 means 256
// passes, not forever - the format has no infinite count - so a track that loops forever is encoded
// as 256 passes and the shortfall is recorded in diagnostics rather than hidden.
//
// TWO THINGS THE CONVERTER ADDS THAT FF4 DOES NOT HAVE, both because a stream that leaves them out
// is ambiguous or unrecognisable rather than merely different:
//
//   * 0xFD TimeSignature (48 ticks per beat, 4 beats per measure) and 0xFE Measure 1 at tick 0 on
//     the first track. FF4 V1 has no time-signature command and its songs are 4/4, so this states
//     what the driver assumed. Tools that identify a sequence as an AKAO driver look for that pair
//     near the tempo; without it a converted file renders but is not recognised as an AKAO driver.
//   * 0xA5 Octave before the FIRST note of every track, even when the octave is 0. The FF7 decoder's
//     implicit initial octave is 0, so omitting it is legal, but then a reader cannot tell a note
//     whose pitch class is known from one emitted before its octave was set - psfinfo reports
//     exactly that ("note(s) decoded before any Octave event"). Three bytes per track buys a stream
//     whose octave is stated rather than assumed.
//
// INSTRUMENTS (docs/24 section 4). The sequence selects instruments as `0x40 + n`, and the k-th entry
// of the song's sample manifest is the sample used by program `0x40 + k`. SnesConvertOptions carries
// that manifest for the SPC path (a snapshot does not contain it), the ROM path reads it from the
// ROM, and `SnesConvertOptions::instrumentMapping` (FF4 sample id -> FF7 program) is authoritative.
// Where it has no entry, the closest FF7 program BY NAME is chosen from
// `SnesConvertOptions::ff7ProgramNames`; where not even that is available, the sample id is used
// unchanged. There is no hand-written `switch` of magic program numbers anywhere in this file.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/akao/akao_seq.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// --- SPC layout (docs/24 section 1) ----------------------------------------
inline constexpr std::size_t kSpcAramOffset = 0x100;
inline constexpr std::size_t kSpcAramSize = 0x10000;
inline constexpr std::size_t kSpcDspOffset = 0x10100;
inline constexpr std::size_t kSpcDspSize = 0x80;
inline constexpr std::size_t kSpcTitleOffset = 0x2E;
inline constexpr std::size_t kSpcTitleSize = 32;
inline constexpr std::size_t kSpcMinSize = kSpcDspOffset + kSpcDspSize;

// --- AKAO SNES V1 constants (docs/24 sections 1.1, 2, 3) -------------------
inline constexpr std::uint16_t kFf4SongHeaderAddress = 0x2000;
inline constexpr std::size_t kFf4TrackCount = 8;
inline constexpr int kFf4Ppqn = 48;
inline constexpr int kFf4NoteLengthCount = 15;
inline constexpr int kFf4NoteIndexCount = 15;
inline constexpr std::uint8_t kFf4NoteMaxOpcode = 0xD1;
inline constexpr int kFf4RestIndex = 12;
inline constexpr int kFf4TieIndex = 13;
inline constexpr int kFf4OctaveStart = 6;
inline constexpr int kFf4LoopLevelMax = 4;
inline constexpr std::uint8_t kFf4FirstCommand = 0xD2;
inline constexpr int kFf4CommandLengthCount = 48;

// The documented tables of docs/24 sections 1.2 and 2, used ONLY when the driver's own copy cannot
// be located in the snapshot. Exposed so a test can compare the driver's table with the document.
[[nodiscard]] std::span<const std::uint16_t> ff4DocumentedNoteLengths() noexcept;
[[nodiscard]] std::span<const std::uint8_t> ff4DocumentedCommandLengths() noexcept;

// --- tempo (docs/24 section 5) ---------------------------------------------
// `bpm = period * kBpmPerPeriod` is the FF7 player's own conversion (player.cpp:498-508), derived
// from 0x43D1 / (33868800 / 8) at 48 PPQN. The period is the exact inverse, rounded.
inline constexpr double kBpmPerPeriod = 60.0 * 4233600.0 / (48.0 * 65536.0 * 17361.0);

[[nodiscard]] double ff4TempoToBpm(int tempoByte) noexcept;
[[nodiscard]] std::uint16_t ff7PeriodForBpm(double bpm) noexcept;
[[nodiscard]] double ff7BpmForPeriod(std::uint16_t period) noexcept;

// The FF7 note-length set, in `opcode % 11` order, is `akao::deltaTimeTable()`; this is the index of
// the value nearest `exactTicks`, resolving a tie to the LONGER length. Public because the header
// documents the mapping and a test should be able to check it without a private copy.
[[nodiscard]] int ff7LengthIndexNearest(double exactTicks) noexcept;

// --- .spc input -------------------------------------------------------------
struct SpcFile {
  bool valid = false;
  std::array<std::uint8_t, kSpcAramSize> aram{};
  std::array<std::uint8_t, kSpcDspSize> dsp{};
  std::string title;   // the 32 bytes at 0x2E, up to the first NUL, latin-1
  std::uint16_t pc = 0;
};

// Parse the header, ARAM and DSP registers. Fails with CorruptHeader when the file is too short or
// does not begin with the SPC signature.
[[nodiscard]] base::Result<SpcFile> loadSpc(std::span<const std::uint8_t> spcBytes);

// --- the decoded FF4 side ---------------------------------------------------
struct Ff4Note {
  std::int32_t tick = 0;      // FF4 ticks, PPQN 48
  std::int32_t key = 0;       // octave * 12 + noteIndex + transpose
  std::int32_t duration = 0;  // sounding ticks (length - 2), extended by ties
};

struct Ff4Event {
  std::uint16_t address = 0;         // ARAM address of the opcode byte
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  std::uint8_t operandBytes = 0;
  std::array<std::uint8_t, 3> raw{};
  const char* mnemonic = "?";
};

struct Ff4Track {
  int index = 0;
  std::uint16_t startAddress = 0;
  std::vector<Ff4Note> notes;
  std::vector<Ff4Event> events;
  bool reachedEnd = false;      // terminated at F1 (or an F7..FF duplicate)
  bool loopsForever = false;    // stopped at the first wrap rather than spinning
  std::uint16_t loopAddress = 0;
  std::int32_t loopTick = 0;
  bool budgetExhausted = false; // the event budget ran out; not the same as a loop
  std::int32_t endTick = 0;
  int octaveAtEnd = kFf4OctaveStart;
  int transpose = 0;
};

struct Ff4Tables {
  std::uint16_t noteLengthAddress = 0;
  std::uint16_t commandLengthAddress = 0;
  std::uint16_t tuningAddress = 0;
  bool noteLengthFromDriver = false;
  bool commandLengthFromDriver = false;
  bool tuningFromDriver = false;
  std::vector<std::uint16_t> noteLengths;    // 15 entries, always populated
  std::vector<std::uint8_t> commandLengths;  // 48 entries, always populated
};

struct Ff4Song {
  std::vector<std::uint16_t> trackPointers;  // eight, 0 = unused
  std::vector<Ff4Track> tracks;              // one per non-zero pointer, in track order
  Ff4Tables tables;
  std::size_t noteCount = 0;
  // opcode -> times seen, over every track. This is the census the mapping policy is written from.
  std::map<int, std::size_t> commandCounts;
  std::vector<std::string> diagnostics;
};

// Decode the song in a snapshot: locate the driver's tables, read the eight track pointers at ARAM
// 0x2000 and walk every used track. This is the FF4 side on its own, with no FF7 conversion.
[[nodiscard]] base::Result<Ff4Song> decodeSpcSong(std::span<const std::uint8_t> spcBytes);

// --- conversion options -----------------------------------------------------
struct SnesConvertOptions {
  // FF4 sample id (1..22, or 100..106 for the resident boot effects) -> FF7 program (0..127).
  // Authoritative: consulted before any name-based fallback.
  std::map<int, int> instrumentMapping;

  // The song's per-song sample manifest, index k = the sample id used by program `0x40 + k`
  // (docs/24 section 4). A snapshot does not carry it, so the caller supplies it for the SPC path;
  // the ROM path reads it from the ROM and ignores this field. Empty means the converter has to
  // treat the instrument slot number itself as the sample id, and it records that in diagnostics.
  std::vector<int> songSampleIds;

  // FF7 program -> name, used ONLY for the name-based fallback when `instrumentMapping` has no entry
  // for a sample id. Empty means there is nothing to match against and the sample id is used as the
  // program unchanged (recorded in diagnostics).
  std::map<int, std::string> ff7ProgramNames;

  // FF4 sample id -> name, overriding the built-in mirror of FF4SNES/names.json.
  std::map<int, std::string> ff4SampleNames;

  // Convert FF4 volume fades to 0xA9 ExpressionFade. When false they are dropped and counted.
  bool convertSwellsToExpressionFade = true;
  // PSX SPU reverb preset written into the sequence header.
  int reverbType = 7;
  // Value written into the header's `id` field for the SPC path (the ROM path writes the song index).
  std::uint16_t songId = 0;
};

// Decode the `.spc` snapshot's song and convert it to an FF7 AKAO Sequence the encoder can write.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeSpcToFf7(
    std::span<const std::uint8_t> spcBytes, const SnesConvertOptions& options = {});

// The FF4 short names, mirroring FF4SNES/names.json (which is owned elsewhere in the tree and may be
// extended: pass SnesConvertOptions::ff4SampleNames to override). Empty for an unknown id.
[[nodiscard]] std::string ff4SampleName(int sampleId);

// The FF7 program whose name is closest to `wantedName`, or -1 when `programs` is empty. Case- and
// separator-insensitive; exact match wins, then whole-token overlap, then longest common prefix.
[[nodiscard]] int closestFf7ProgramForName(const std::map<int, std::string>& programs,
                                           const std::string& wantedName);

// --- ROM input (the catalog side; kept because the UI lists songs from a ROM) ----------------
struct SnesRomInfo {
  bool valid = false;
  std::string title;
  std::uint32_t crc32 = 0;
  std::size_t songCount = 0;
  std::size_t sampleCount = 0;
  bool isHeadered = false;
};

struct SnesSongEntry {
  int index = 0;
  std::string title;
  std::uint32_t romOffset = 0;
  std::size_t length = 0;
  std::vector<int> sampleIds;
};

// Probe and validate an SNES ROM image. `songCount` is measured by walking the song catalog, not
// assumed; `sampleCount` is the 22-entry BRR pointer table that tools/snes_sample_extract.py reads.
[[nodiscard]] SnesRomInfo probeSnesRom(std::span<const std::uint8_t> romBytes);

// List all song routines available in the ROM, with the verified title and the sample manifest.
[[nodiscard]] std::vector<SnesSongEntry> listSnesSongs(std::span<const std::uint8_t> romBytes);

// Decode a ROM song by index and convert it to an FF7 AKAO Sequence. The ROM copy of a song carries
// the 16-bit length prefix the SPC copy does not; everything else is the same walk, and the two agree
// note-for-note (scratch/snes-decoder/rom_spc_crosscheck.py).
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeSnesSongToFf7(
    std::span<const std::uint8_t> romBytes, int songIndex, const SnesConvertOptions& options = {});

// The verified ROM song index -> title table of docs/24 section 4.1. The previous table in this file
// was wrong from index 1 onward.
[[nodiscard]] std::string defaultTitleForFf4Song(int songIndex);

}  // namespace akseq::codec::snes
