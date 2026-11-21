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
// NOTE LENGTHS - 15 IN, 11 OUT, EXACTLY, BY SPLITTING FOUR OF THEM. FF4's driver table has fifteen
// lengths {192,144,96,72,64,48,36,32,24,16,12,8,6,4,3}; FF7 packs the length into the note opcode as
// `class * 11 + lengthIndex` over eleven values (docs/24 section 7, guess #7). FF7 lacks exactly four
// of the fifteen - 144, 72, 64 and 36 - and a naive `min(durIndex, 10)` clamp silently rewrites their
// timing (the old bug). The FIRST rewrite of this file replaced the clamp with a running remainder:
// pick the nearest FF7 length, carry the difference into the next note. That is still wrong, and a
// VGMTrans cross-check found it in the music (Prelude track 5, ARAM $22AC):
//
//     $22AC  A6   durIndex 1 -> FF4 length 144
//            exact = 144, nearest is 96 or 192 - a tie - and the tie was broken to 192
//            carry = -48
//     $22AE  05   durIndex 5 -> FF4 length 48
//            exact = 48 - 48 = 0, so the nearest FF7 length is THREE
//            -> a 48-tick note written as a 3-tick note, duration 1, and every later onset 3 ticks late
//
// The remainder does not merely bend the timeline, it mangles the following note, and its error never
// returns to zero. The fix is not a better rounding rule: THE FOUR LENGTHS FF7 LACKS ARE EACH THE SUM
// OF TWO FF7 LENGTHS, SO EVERY FF4 LENGTH IS EXACTLY REPRESENTABLE. A 144-tick note becomes a
// 96-tick note followed by a 48-tick TIE, which is precisely what FF7 uses ties for (0x84-0x8E), and
// the player extends the note by the tie's own delta (player.cpp, the Category::Tie branch). A rest
// splits into two rests, which need no tie semantics at all. The decomposition, greedy on the largest
// FF7 length that fits, is:
//
//     192 = 192        144 = 96 + 48      96 = 96          72 = 48 + 24     64 = 48 + 16
//      48 = 48          36 = 32 + 4       32 = 32          24 = 24          16 = 16
//      12 = 12           8 = 8             6 = 6            4 = 4            3 = 3
//
// so the FF7 clock advances by the FF4 length EXACTLY, the timeline drift is zero rather than
// bounded, no note is ever written with a duration it does not have, and the running remainder
// disappears. It survives only as a safety net for a driver table containing a length that is not
// representable (none in the documented table), and the test asserts that it never moves.
//
// The onsets are what a listener hears, and they now match the FF4 source tick for tick.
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
//   D4 EchoVolume              0xEA ReverbDepth (2)                  EVOL 0..127 scaled onto 0..10240,
//                                                                     the depth the player calls full wet
//   D5 EchoFeedbackFIR         dropped                               BOTH operands: EFB has no PSX
//                                                                     register (the preset fixes the
//                                                                     decay) and the PSX reverb has no
//                                                                     user FIR. See psxReverbFromEchoDelay.
//   D6 PitchSlideOn            0xA4 PitchSlide (2), ONE PER NOTE      an ARM, not an event: the driver
//                                                                     re-loads (delay, length,
//                                                                     semitones) at every key-on while
//                                                                     the command stands ($0B9C-$0BAD),
//                                                                     so every note it covers glides
//                                                                     from its own pitch. The note is
//                                                                     SPLIT at the delay so the `0xA4`
//                                                                     can follow the key-on that clears
//                                                                     it (docs/24 section 13.11)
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
//   E6 PitchSlideOff           ends the arm                         the notes after it get no 0xA4 and
//                                                                     return to their own pitch ($0E8A)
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
#include "akseq/chip/psx_reverb.h"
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
// the value nearest `exactTicks`, resolving a tie to the LONGER length. It is the fallback for a
// length that cannot be decomposed - with the documented FF4 table it is never reached.
[[nodiscard]] int ff7LengthIndexNearest(double exactTicks) noexcept;

// One FF4 note length written as FF7 note lengths: one part when FF7 has the length, two when it
// does not (the note takes the first and a tie - or, for a rest, a second rest - takes the second).
// `index` indexes akseq::codec::akao::deltaTimeTable(), so the caller can build the opcode from it.
struct Ff7LengthSplit {
  int parts = 1;
  int ticks[2] = {0, 0};
  int index[2] = {0, 0};

  [[nodiscard]] int totalTicks() const noexcept { return ticks[0] + ticks[1]; }
};

// Split one FF4 note length (a value from the driver's 15-entry table) into FF7 lengths. Every value
// in the documented table splits EXACTLY, which is what makes the converted timeline drift-free; the
// test asserts it for all fifteen.
[[nodiscard]] Ff7LengthSplit splitFf4NoteLength(int length) noexcept;

// --- .spc input -------------------------------------------------------------
// `aram` is heap-backed (`std::vector` of 64 KiB) rather than a 64 KiB inline `std::array` so callers
// returning or chaining `Result<SpcFile>` on deep UI/bank stacks cannot exhaust Windows' default stack.
struct SpcFile {
  bool valid = false;
  std::vector<std::uint8_t> aram = std::vector<std::uint8_t>(kSpcAramSize, 0);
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
  // THE DRIVER'S OWN ECHO STATE, when its stream commands set it: `$D4 EchoVolume`'s EVOL (already
  // halved the way the driver's handler halves it) and `$D5 EchoFeedbackFIR`'s EFB. -1 means the song
  // never issued that command.
  //
  // WHY THE STREAM OUTRANKS THE CAPTURED DSP BLOCK. A `.spc`'s 128 S-DSP registers are the state at the
  // capture instant, and the driver REWRITES them when the song starts - proved by the spcplay oracle on
  // 2026-11-21: rendering an otherwise identical copy of "01 The Prelude" whose DSP block has EON, EVOL
  // and FLG's echo-disable bit zeroed produced a BYTE-IDENTICAL WAV (same peak 8603.0, same RMS 1387.9),
  // while zeroing one sample's BRR data in ARAM changed it (peak 7613.5). So the echo the hardware ends
  // up playing is the one the SONG's commands set, and a captured block can be a moment before (or
  // after) them. `decodeSpcToFf7` therefore prefers these two values and keeps the capture for what no
  // FF4 command states (EDL, the FIR coefficients, the EON instant).
  int commandedEchoVolume = -1;
  int commandedEchoFeedback = -1;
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

  // FF4 SAMPLE ID -> THE SEMITONES THE NOTATION IS TRANSPOSED BY, for the mapping modal's per-instrument
  // transpose box. Empty (the default) applies nothing, so no existing caller changes behaviour.
  //
  // THE SOURCE SOUND IS NOT RETUNED. This moves where the notes are NAMED AND PLACED for the target - the
  // case the user named, "a string sample from FF4 might be sampled at a higher octave than a string
  // sample in FF7" - and it is applied to the FF7 note key only. The FF4 note the decode records keeps the
  // key the source driver played, and nothing here touches a sample's own tuning, so a preview of the
  // source still sounds at the source's pitch.
  std::map<int, int> instrumentTransposeSemitones;

  // Convert FF4 volume fades to 0xA9 ExpressionFade. When false they are dropped and counted.
  bool convertSwellsToExpressionFade = true;
  // PSX SPU reverb preset written into the sequence header when `deriveReverbFromEcho` is false.
  int reverbType = 7;
  // THE USER'S "REPLACE SOUNDBANK" BUTTON, carried here because it CHANGES THE CONVERSION and not only
  // the playback. The bank itself is still chosen at playback time (`play::buildFf4BankForImport` +
  // `Playback::load`), because a bank is a sample set and the sequence does not contain one - but which
  // bank plays decides what a `ProgramChange` SELECTS, so the converter has to write the right numbers:
  //
  //   false (the mapped mode) - the FF7 program the mapping chose, resolved against the FF7 bank;
  //   true  (Replace Soundbank) - the FF4 SAMPLE ID, resolved against the FF4 bank's own program map.
  //
  // This field used to be diagnostic-only, and the sentence here used to read "It does NOT change the
  // conversion". That was the defect behind the user's "wrong samples play": the FF4 bank indexes its
  // articulations by sample id, so an FF7 program number selected a different instrument entirely
  // (measured: FF7 program 42 -> `42 % 22` -> a one-shot timbale in place of the looped strings).
  bool replaceSoundbank = false;
  // DERIVE THE REVERB PRESET FROM THE SONG'S OWN ECHO. When true (the default) `reverbType` is chosen by
  // `psxReverbFromEchoDelay` from `echoDelayMs`; when false, `reverbType` above is used as given. True by default
  // because FF4 has echo enabled in 66 of 67 snapshots while the previous default (7) names NO preset at
  // all - `reverbPresetForType` returns null for 0 and for anything >= the table size - so an imported
  // FF4 song played with the echo switched off entirely.
  //
  // WHAT IT GATES, EXACTLY, because the name is narrower than the behaviour: this flag controls the
  // PRESET - `reverbType` in the header - and, with it, whether `decodeSpcToFf7` replaces `echoDelayMs`
  // with the snapshot's own EDL register. The 0xEA DEPTH is NOT affected: it is a function of FF4's echo
  // volume alone, so a caller who turns this off keeps the FF4 volume mapping and only pins the preset.
  bool deriveReverbFromEcho = true;
  // THE FF4 ECHO DELAY, in milliseconds. This is the S-DSP's EDL register, which the sequence does NOT
  // command: the driver sets it, so it comes from the snapshot - `decodeSpcToFf7` reads register $7D and
  // overrides this value with it.
  //
  // DEFAULT 80 ms, MEASURED: EDL is 5 - 5 * 16 ms - in ALL 67 FF4 snapshots on this machine, and the
  // user's recollection of "usually 80ms" was right. An earlier measurement here said "modal 240 ms
  // (EDL=15)"; that came from reading DSP register $4D, which is EON, the per-voice echo ENABLE mask,
  // whose low nibble is 15 in 37 of the 67. `scratch/verify/ff4_echo.py` still has the $4D line.
  double echoDelayMs = 80.0;
  // Value written into the header's `id` field for the SPC path (the ROM path writes the song index).
  std::uint16_t songId = 0;
  // RE-ARM THE 0xDC VOLUME ENVELOPE AT EVERY KEY-ON (sound-effect imports). False for every song caller,
  // so song conversion is byte-for-byte unchanged.
  //
  // The driver re-arms the program at every key-on: `$0C3C` copies the program pointer `$0320/$0321` into
  // the live cursor `$0340/$0341` and zeroes the level `$0360` (`$0C01`), then the stepper `$11D0-$1213`
  // walks one level byte per two main-loop passes (~9 ms). So an instrument whose 0xDC program RISES is a
  // per-note fade-in: FF4's resident-effect samples 12 and 14 are rising ramps, and effect 02's audible
  // attack is exactly that re-arm at each of its three notes (measured on the spcplay oracle: 53% -> 100%
  // over ~270 ms, repeated per note). The song path emits the program ONCE at the 0xDC command (its
  // oracle-verified behaviour); a sound effect needs the per-note chain to reproduce the attack, hence the
  // opt-in. See `SongDecoder::emitVolumeEnvelopeRearm`.
  bool rearmVolumeEnvelopePerNote = false;
  // THE OCTAVE REGISTER ($02C0+X) THE DECODE STARTS FROM. `kFf4OctaveStart` (6) is the song-start state
  // every music path uses and is oracle-verified there. A SOUND EFFECT inherits the SFX channel's octave
  // cell instead: the driver's `$15AD` start does NOT clear `$02C0`, so the value in the reference snapshot
  // is the start state - measured 7 for both SFX channels ($02DC and $02DE) in every FF4 capture. Only 30
  // of the 126 effect streams set `$DA` on every voice before its first note, so a decode that starts at 6
  // plays most effects' opening notes a whole octave low. Only the sound-effect importer changes this;
  // every song caller keeps 6.
  int initialOctave = kFf4OctaveStart;
  // A SOUND EFFECT'S VOICE HOLDS ITS SUSTAIN. The driver writes a FLAT ADSR at every key-on
  // (`$0C5D-$0C66`: ADSR1 = $FF, ADSR2 = $E0 = sustain level 15, sustain RATE 0 = hold), and its `$DD`
  // GAIN byte only becomes active after the note-envelope program ends and the stepper clears ADSR1
  // (`$11F7`) - after which the voice decays on GAIN. The music path folds `$DD` into a SPU sustain decay
  // from the key-on because its 0xDC programs end almost immediately; a sound effect's 0xDC program is the
  // per-note volume envelope and can run for the whole note, so that fold makes its notes decay from the
  // start. Measured: effect 16 sounded 0.95 s against the fixture's 1.40 s and effect 43 1.40 s against
  // 1.70 s; holding the sustain (and keeping the quick-cut release) restores 1.40 s. The post-program GAIN
  // decay is already carried as model data by `recordNoteEnvelope` (`driverExpressionDecays`).
  // False for every song caller, so music conversion is unchanged.
  bool voiceSustainHolds = false;
};

// --- FF4 echo -> PSX reverb (the approximation, and its numbers) ---------------------------------
//
// THESE TWO DEVICES ARE NOT THE SAME SHAPE, and no formula can make them so:
//
//   * the S-DSP echo is ONE delay line with a programmable delay (EDL), a feedback (EFB) and an 8-tap
//     FIR filter on the feedback path, summed back in at a wet volume (EVOL);
//   * the PSX reverb is a network of IIR/comb/all-pass sections whose delays, coefficients and feedback
//     are FIXED BY THE PRESET - `reverbType` in the sequence header selects one of six reachable presets,
//     and the only continuous control AKAO offers is `0xEA`'s wet depth.
//
// So the mapping is: preset -> HALL by default, wet volume -> depth, feedback -> NOT CONVERTIBLE, FIR ->
// NOT CONVERTIBLE. The two drops are properties of the topology rather than of this implementation:
// there is no register on the PSX side to put them in.
//
// WHY HALL, AND NOT THE NEAREST EXTENT. The first version chose by the preset's delay EXTENT - the longest
// delay path its buffer covers, computed from the preset table's address fields (8-byte units, 4 sixteen-bit
// samples per unit at the reverb's 22050 Hz). For FF4's 80 ms echo that lands on Half Echo, whose extent is
// 79.9 ms: exact on the one number it measures, and wrong on the sound. The user's request was "can we
// please make the Hall preset the default reverb for these conversions", and Hall is also what the FF4
// setting actually resembles: a single 80 ms tap with a feedback of ~85 is a long diffuse tail, not a
// 80 ms slap, and Hall's network (extent 504.5 ms) is the only reachable preset whose comb/all-pass
// structure holds a tail of that length. The nearest-extent answer is still COMPUTED and REPORTED - see
// `nearestExtentType` - so the rule that was replaced is on the record rather than deleted.
// THE PSX REVERB CHOOSER MOVED TO `akseq/chip/psx_reverb.h`, because it describes the two CHIPS
// rather than any one game's driver: the source is a driver's echo delay and the target is the six PSX
// presets. FF4 was the first caller, not the owner -- FF5 calls it too and FF6 will. `using` aliases
// keep the FF4-side spelling short in this header's own declarations.
using PsxReverbPreset = chip::PsxReverbPreset;
using PsxReverbChoice = chip::PsxReverbChoice;
using chip::closestHallPathMs;
using chip::kPsxReverbDepthFullWet;
using chip::psxPresets;
using chip::psxReverbFromEchoDelay;
using chip::reverbTypeForDelay;

// The PSX DECAY field (0..15, the low nibble of 0xB0) the converter emits for an FF4 GAIN rate. FITTED
// FROM MEASUREMENT rather than calibrated: the field is the argmin of |the PSX field's own decay time -
// the measured S-DSP GAIN decay law|, using `play::ff4DecayToSilenceMs` and
// `play::ff4GainDecayToSilenceMs`. Exposed so tests/akao_bank_collections.cpp can re-run the sweep and
// assert this is its argmin, which is what pins the table; the derivation and the measured field times are
// in the definition.
[[nodiscard]] unsigned psxDecayFieldForGainRate(unsigned gainRate) noexcept;

// Decode the `.spc` snapshot's song and convert it to an FF7 AKAO Sequence the encoder can write.
//
// `rom` IS FOR DATA THE SNAPSHOT MAY NOT CARRY. The 0xDC volume-envelope programs live in ROM at the
// pointer table 0x022214 and the program blob (`pointer + 0x12510`); a real snapshot has the driver's own
// boot-copied copy at ARAM $1D00/$F900, but a SYNTHESISED image (the sound-effect decoder builds one from
// the ROM) does not. Pass the ROM and the programs resolve from it; leave it empty and the SPC-path
// behaviour is unchanged. Only FF4's 0xDC handler reads it.
//
// AN IMAGE THAT DOES NOT CARRY FF4'S V1 DRIVER IMAGE IS REFUSED (`ff4DriverImageInAram`, below): ARAM
// $2000 read as FF4 track pointers can be satisfied by accident by another driver's data, and one
// measurably is -- `CTSNES/999 Ozzie Laugh.spc`, a pure V4-CT sound-effect capture, decoded as 8 tracks /
// 32 notes and played as a click train by any caller that reached this function without the open path's
// probe (the Song List preview did; docs/175 WP-K). Every image this entry point legitimately decodes
// carries the fingerprint: a real snapshot, a project export on an FF4 base, and the FF4 sound-effect
// decoder's synthesised image.
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeSpcToFf7(
    std::span<const std::uint8_t> spcBytes, const SnesConvertOptions& options = {},
    std::span<const std::uint8_t> rom = {});

// THE FF4 V1 DRIVER IMAGE TEST for a 64 KiB ARAM image: the 20-byte VCmdExec fingerprint (docs/24
// section 1.2) AT ITS DOCUMENTED ADDRESS `kDriverPatternAram` ($0C71) — the driver uploads to a
// fixed base, so the address is part of the identity, not an optimisation. Censused 2026-10-24 over
// every corpus in this tree: 67 of 67 FF4 snapshots match, 0 of 802 non-FF4 snapshots (a looser
// whole-image pattern search plus a table-plausibility gate matched 180 of the 802 — the shared
// AKAO dispatcher makes the loose form useless as identity). The shared SNES probes use it to
// accept FF4's SPARSE song headers: 35 of 67 FF4 snapshots use fewer than eight tracks and the
// driver zeroes (or leaves stale words in) the unused $2000 pointer slots, so the
// eight-in-range-pointer shape alone refused a third of the FF4 soundtrack — "Theme of Love",
// "Rydia", "Cry in Sorrow", "Fanfare" among them — as an "unsupported V3 minor" while the ROM
// route, which never reads $2000, played them. The fingerprint is the discriminator that makes
// the sparse header safe to claim: an FF5 image's $2000 is shared sample data that can parse as
// pointers, but it cannot carry FF4's driver code at FF4's driver address.
[[nodiscard]] bool ff4DriverImageInAram(std::span<const std::uint8_t> aram) noexcept;

// The FF4 short names, mirroring FF4SNES/names.json (which is owned elsewhere in the tree and may be
// extended: pass SnesConvertOptions::ff4SampleNames to override). Empty for an unknown id.
[[nodiscard]] std::string ff4SampleName(int sampleId);

// WHICH CARTRIDGE SAMPLE A RECORD'S BYTES ARE, by content. `brr` is one `.spc` record's payload
// (the BRR blocks from the record's start through its END-flagged block, a whole number of 9-byte
// blocks). Returns the FF4 sample id 1..22, or -1 when the bytes are not one of the cartridge's own
// samples - which is the honest answer for the leftovers a snapshot carries from the previously
// loaded song, since the APU's `$1F00` record table is not cleared between songs.
//
// The keys are baked from the cartridge by `tools/make_ff4_sample_content_ids.py`; see that tool and
// the generated header for the measurement (414 of 521 non-empty records over the 67 snapshots
// resolve, and The Prelude comes out 4, 1, 7 as docs/24 section 4 records).
[[nodiscard]] std::int32_t ff4SampleIdForBrr(std::span<const std::uint8_t> brr);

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
  // WHERE THE SONG IS, in the terms that are true for the driver that listed it: a ROM file offset for
  // FF4 (its catalog is in the cartridge), an ARAM base for FF5 (the ROM has no song table at all and the
  // song IS ARAM state — see `SnesImportSong::address` for the authority), a ROM file offset for FF6.
  std::uint32_t romOffset = 0;
  std::size_t length = 0;
  // True when `romOffset` is really an ARAM address. The Song List relabels the row for it rather than
  // printing an address that claims to be in the cartridge, which is what `0x0` for every song implied.
  bool addressIsAram = false;
  // THE USED SAMPLES, in slot order, zeros removed. This is the list the mapping UI shows and the
  // scorer maps; it is NOT positional - see `sampleSlots`.
  std::vector<int> sampleIds;
  // THE RAW 16-SLOT MANIFEST, POSITIONALLY: `sampleSlots[k]` is the sample id `0xDB 0x40+k` selects, and
  // 0 means the slot holds no instrument. Sibling to `sampleIds` rather than a replacement, because most
  // consumers (the modal's rows, the scorer) want the used list and only the ones that speak in
  // `0x40+k` - the `--snes-song` report and the SPC conversion's `songSampleIds` - need the positions.
  // Kept separate because pre-filtering for everyone silently broke the positional contract: a song whose
  // manifest had a zero before a used slot would shift every later slot by one (measured over the USA
  // ROM: no song has that shape, so this is latent, not live - but the contract is the contract).
  std::vector<int> sampleSlots;
};

// Probe and validate an SNES ROM image. `songCount` is measured by walking the song catalog, not
// assumed; `sampleCount` is the 22-entry BRR pointer table that tools/snes_sample_extract.py reads.
//
// IDENTITY IS THE DRIVER, NOT THE GAME. Acceptance requires the driver's own code (`kDriverPattern`, the
// VCmdExec fingerprint this file already uses to place the driver in ARAM) to be present AND the song
// catalog to resolve at least `kMinPlausibleRomSongs` entries. The cartridge's internal title and its CRC
// are still REPORTED in `SnesRomInfo` -- they label the Song List -- but neither is a gate any more, so an
// image that carries the same AKAO SNES V1 driver under a different name is importable.
[[nodiscard]] SnesRomInfo probeSnesRom(std::span<const std::uint8_t> romBytes);

// List all song routines available in the ROM, with the verified title and the sample manifest.
[[nodiscard]] std::vector<SnesSongEntry> listSnesSongs(std::span<const std::uint8_t> romBytes);

// THE SONG'S RAW SAMPLE MANIFEST, SLOT FOR SLOT - the ground truth a `0xDB 0x40+k` operand indexes.
//
// It is 16 entries because the ROM stores sixteen u16 per song, and a ZERO means "this slot has no
// instrument". The entries are POSITIONAL: slot k is `manifest[k]`, and a caller that compacts the zeros
// away is indexing a different array than the driver is. Exposed so a check can compare the id a slot
// names with the sample data a note actually plays, which is the only way to see a cross-wire - a NAME
// agreeing with an id proves nothing about which BRR came out.
[[nodiscard]] std::vector<int> ff4RomSampleManifest(std::span<const std::uint8_t> romBytes,
                                                    int songIndex);

// Decode a ROM song by index and convert it to an FF7 AKAO Sequence. The ROM copy of a song carries
// the 16-bit length prefix the SPC copy does not; everything else is the same walk, and the two agree
// note-for-note (scratch/snes-decoder/rom_spc_crosscheck.py).
[[nodiscard]] base::Result<akseq::codec::akao::Sequence> decodeSnesSongToFf7(
    std::span<const std::uint8_t> romBytes, int songIndex, const SnesConvertOptions& options = {});

// The verified ROM song index -> title table of docs/24 section 4.1. The previous table in this file
// was wrong from index 1 onward.
[[nodiscard]] std::string defaultTitleForFf4Song(int songIndex);

}  // namespace akseq::codec::snes
