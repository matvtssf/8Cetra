// Akao Sequencer — SNES AKAO Version 3 (Final Fantasy V) decoder.
//
// This module decodes an FF5 `.spc` snapshot into FF5's OWN note/event model. It is the V3
// twin of `akao_snes_v1.h`/`.cpp` (FF4), and it mirrors that module's shape deliberately: the
// same `SpcFile`, the same tables-located-by-pattern rule, the same "nothing is dropped
// silently" contract, and diagnostics for everything that could not be established.
//
// WHY THIS FILE REUSES FF4'S `SpcFile` AND `loadSpc` INSTEAD OF DUPLICATING THEM.
// An `.spc` is an `.spc`: the container layout is a property of the SPC file format and not of
// the driver inside it. `akao_snes_v1.h` already defines `SpcFile`, `loadSpc`, and the six
// `kSpc*` layout constants, and they are correct for FF5 apart from where V3 differs — which
// is the register block being one byte later (see below). Duplicating them here would create a
// second `SpcFile` type in the same namespace and a second loader to keep in step, so this
// header includes `akao_snes_v1.h` and builds on it. The brief said "mirror loadSpc"; reusing
// it is the same intent without the second copy, and the probe below is the FF5-specific part
// that v1 cannot supply.
//
// ---------------------------------------------------------------------------------------------
// THE SIX TRAPS, ALL OF THEM MEASURED, NONE OF THEM OBVIOUS
// ---------------------------------------------------------------------------------------------
//
// 1. THE REGISTER BLOCK IS ONE BYTE LATER THAN THE LAYOUT USUALLY PUBLISHED (docs/44 §2.1).
//    Bytes 0x1E-0x20 are literally `2E 33 30` = ".30", 0x21-0x23 are `1A 1A 1A`, and 0x24 is
//    $1E in all 68 fixtures — the version-minor byte, not the ID666 flag. So:
//        pc = raw[0x25] | (raw[0x26] << 8)     -> $02A1 in 61 of 68
//        A @0x27  X @0x28  Y @0x29  PSW @0x2A  SP @0x2B
//    Reading `LE16 @0x26` gives $8002/$0202/$4002 and reads $02A1 in ZERO of 68 files. The
//    corroboration does not depend on the PC: under this layout SP reads $FF/$FD/$FB, which is
//    what a stack pointer looks like; under the published layout SP would be $00 in all 68.
//    `SpcFile::pc` from v1 already uses the right offset, so this file inherits the fix.
//
// 2. THE SONG HEADER IS THE ZERO PAGE, NOT A BLOCK (docs/44 §2.4).
//    FF4 puts eight u16 track pointers at ARAM $2000. FF5 does not, and assuming it does
//    produces plausible garbage — which is why this is spelled out. Two independent refutations:
//    many FF5 songs are byte-identical across the whole eight-word sequence at $2000 (107/108/
//    109 are word-identical), and a 128-byte window from $2040 matches ONE ROM offset for
//    EIGHTEEN different songs; only shared content can do that.
//    The real header is `dp $0C + 2t`, t = 0..7, proved by the interpreter at ARAM $05A7:
//    `MOV A,$0C+X / MOV Y,$0D+X / MOVW $2C,YA` with X = 2t. All eight pointers resolve to ONE
//    ROM base per song, which is the test that discriminates.
//    **A SHIFT TEST, NOT A BASE TEST, IS WHAT SETTLES IT**, because a window taken from ANY
//    address inside a chunk copied from ROM matches at that chunk's base — so the base test
//    tests "is this inside a copied region", not "is this a pointer". An earlier draft named
//    `dp $5E/$60/$62/$64/$66/$68/$6A/$DC`; those read one stream at four offsets (targets
//    $2207/$2209/$220A/$220D, sorted gaps [2,1,3,516,4,4,4]). The real array's minimum gap is
//    119 bytes. docs/44 §5A.6 records the lesson.
//
// 3. THE NOTE-INDEX ASSIGNMENT IS INVERTED FROM FF4 (docs/44 §3.2).
//        $00-$B3  notes,  index 0..11
//        $B4-$C2  index 12
//        $C3-$D1  index 13
//    FF4 has rest at 12 and tie at 13; V3 has them the other way round (VGMTrans's V3 constants
//    `NOTEINDEX_TIE = 12`, `NOTEINDEX_REST = 13` agree with the driver). Carrying FF4's
//    assignment across swaps every rest and tie in the score.
//    **AND SEE `kFf5Index12IsTie` BELOW — the ASSIGNMENT is verified but the NAME is an
//    assumption, and it is named in exactly one place on purpose.**
//
// 4. `$FA` AND `$F9` TAKE A RELATIVE DESTINATION, NOT AN ABSOLUTE ONE (docs/44 §3.3, §5.1).
//    Both handlers contain `ADDW YA,$06`: the operand is added to a 16-bit base held in
//    dp $06/$07 and the sum is the destination. A walk that reads the operand as absolute
//    computes a destination wrong by the base — which is what made an earlier census report
//    108 tracks as "desynced into static data" and made a shared phrase look unreachable.
//    Operand layouts, settled from the handlers themselves rather than by analogy to FF4:
//        $FA  dest_lo, dest_hi                 (handler $0996)
//        $F9  count, dest_lo, dest_hi          (handler $09A8: count into dp $36 FIRST)
//    `$F0` is loop start (1 operand: count) and `$F1` is loop end (0 operands).
//    **THE BASE IS A RUNTIME VALUE AND CANNOT BE READ FROM A SNAPSHOT.** dp $06/$07 holds 65
//    distinct values across 67 songs and is not a plausible copy base; the snapshot's value is
//    the value at the moment of the dump, not at the moment of the jump. So this decoder does
//    NOT invent one: it follows an `$FA`/`$F9` only when the destination is already inside the
//    track's own region, and otherwise records the jump in diagnostics and stops the track
//    rather than walking somewhere wrong. `ff5JumpBaseUnresolved` counts those.
//
// 5. THE DURATION TABLE IS FF5'S OWN AND IS NOT MONOTONE (docs/44 §3.1).
//    ARAM $192F, 15 bytes: `C0 90 60 40 48 30 20 24 18 10 0C 08 06 04 03` = 192 144 96 64 72
//    48 32 36 24 16 12 8 6 4 3 ticks at PPQN 48. FF4's is `C0 90 60 48 40 30 24 20 …`: the two
//    are permutations of the same fifteen values differing by two adjacent transpositions, and
//    FF5's ASCENDS at 64->72 and 32->36. Both were read from their own machines (this was
//    settled against 67 FF4 snapshots, searching for BOTH sequences so the answer is whichever
//    exists), so the difference is real and the non-monotonicity is in the DATA.
//    The address is confirmed from the code that indexes it (`MOV A,!$192F+Y`, Y = op%15), not
//    from the values: a value-level match can confirm contents while leaving the base off by
//    one, which is exactly what happened once already (the earlier draft said $1930, and
//    `$192E` turned out to be the tail of the preceding instruction).
//    **[?] WHETHER `durIndex` ORDERS THIS LADDER BY LENGTH IS UNVERIFIED.** The values are
//    measured; the ordering assumption is not. Every note length this decoder reports therefore
//    carries `Ff5Tables::durationOrderingVerified == false` until a trace of one note's tick
//    span against `$192F[op % 15]` lands.
//
// 6. THE SAMPLE DIRECTORY'S SECOND FIELD IS A LOOP ADDRESS, NOT A LENGTH (docs/44 §2.3, §6).
//    4-byte entries at ARAM $1B00: `(start, loop)` little-endian u16 each. DSP `DIR` ($5D) is
//    $1B in all 68 files. Entries 0-7 are RESIDENT (identical in every song), 8-31 are empty
//    ($FFFF), 32+ are the song's own. **$1B80 is NOT a second table** — it is entry 32
//    ($1B00 + 32*4); reading it as its own table is the defect docs/24 §4.0 records for FF4.
//    Measured over 1221 non-empty entries: **978 put the field strictly BELOW the measured data
//    end**, where it cannot be a length, and 966 have a BRR LOOP flag with the field strictly
//    inside the range — which is what a loop address predicts. So sample LENGTH must come from
//    walking 9-byte BRR blocks to the block carrying the END flag, and this file does that.
//
// ---------------------------------------------------------------------------------------------
// TWO HONESTY REQUIREMENTS FROM THE BRIEF, BOTH IMPLEMENTED AS CODE AND NOT AS COMMENTS
// ---------------------------------------------------------------------------------------------
//
// (a) THE `$B4-$C2` CLASS NAME IS AN ASSUMPTION AND IS NAMED IN ONE PLACE. See
//     `kFf5Index12IsTie`. The BEHAVIOUR is verified — the class suppresses key-off for the
//     voice, through the gate at ARAM $0346-$0351, and the branch arithmetic that makes it a
//     gate was computed from the bytes and checked against the SPC700's relative-branch rule.
//     What is NOT observed is which class the driver's author called the tie. If the trace
//     lands and flips it, that one constant changes and `ff5ClassifyNoteOpcode` follows.
//
// (b) THE `$D6` INTERVAL OPERAND DOES NOT MATCH THE HARDWARE MEASUREMENT. The phrase reads as
//     +12 semitones; the hardware measures six glides of +5.02 semitones with zero KON and zero
//     KOFF on the gliding voice. **NO SCALING FACTOR IS INVENTED HERE.** The operands are
//     exposed exactly as they appear in the stream, `Ff5Track::pitchSlides` carries both raw
//     bytes, and the discrepancy is recorded once per song in diagnostics.
//
// ---------------------------------------------------------------------------------------------
// WHAT THIS MODULE DOES *NOT* DO
// ---------------------------------------------------------------------------------------------
//
// It does not convert to FF7. That is a separate workstream, and it is deliberately not here:
// a converter built on an unverified duration ordering and an unmeasured jump base would be
// built on sand. This module's job is to establish what the FF5 stream SAYS, with every
// uncertainty named, so the converter's decisions can be argued from facts.

#pragma once

#include "akseq/base/error.h"
#include "akseq/codec/snes/akao_snes_v1.h"  // SpcFile, loadSpc, the kSpc* layout constants

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::snes {

// --- AKAO SNES V3 constants (docs/44 §2.4, §3.1, §3.2, §3.3) ---------------

inline constexpr int kFf5Ppqn = 48;
inline constexpr int kFf5TrackCount = 8;

// The track stream pointers are the eight u16 at `dp $0C + 2t`. NOT ARAM $2000 (see trap 2).
inline constexpr std::uint16_t kFf5TrackPointerDp = 0x0C;

// The jump base the `$FA`/`$F9` handlers add. Exposed so a caller can report it, and so the
// trace that eventually measures it has a named place to land (see trap 4).
inline constexpr std::uint16_t kFf5JumpBaseDp = 0x06;

// WHERE THE SONG'S TEMPO ACTUALLY LIVES: `dp $7D`, the 16-bit tempo divider's integer part
// (`dp $7C` is its fraction). docs/44 §6 and the driver reference §5.2 record the storage from the
// `$F3` handler, and the driver's own tempo arithmetic at `$0304` (`MOV A,$9C / EOR #$80 /
// MOV Y,$7D / MUL`) reads `$7D` on EVERY main-loop pass, not only when a `$F3` arrives.
//
// WHY THIS CONSTANT EXISTS. Only 19 of 67 ROM songs carry a `$F3` the walk can reach, and the
// converter used to give the other 48 ONE constant tempo. The value the game itself put in `$7D`
// was sitting in the snapshot all along: measured over the 67 snapshots it takes 27 distinct
// values, 1..170, and for songs the walk reaches a `$F3` in it agrees with that `$F3`. So `$7D` is
// per-song SONG STATE rather than a leftover, and it is the right answer for a song whose sequence
// never issues `$F3`. `kFf5TempoInitOperand` below is the one value that is a reset rather than a
// tempo; the decoder refuses it and says so.
inline constexpr std::uint16_t kFf5TempoDp = 0x7D;

// What the driver leaves in the divider when it initialises a song (`$0E10 MOV $7D,#$01`). It is a
// RESET rather than a tempo: at operand 1 the tempo law gives 1.085 BPM, which is what the converter's
// header records as the number that rejects it. The decoder therefore refuses it as a song tempo and
// says so, instead of passing a reset on as music.
inline constexpr int kFf5TempoInitOperand = 1;

// `$00..$D1` is note/rest/tie; `$D2..$FF` is the 46-entry command space.
inline constexpr std::uint8_t kFf5NoteMaxOpcode = 0xD1;
inline constexpr std::uint8_t kFf5FirstCommand = 0xD2;
inline constexpr int kFf5CommandCount = 46;
inline constexpr int kFf5NoteIndexCount = 15;
inline constexpr int kFf5NoteLengthCount = 15;

// The three note classes (docs/44 §3.2). The boundaries are the driver's own compares at
// ARAM $0402 (`CMP $04,#$B4 / BCC` then `CMP $04,#$C3 / BCS`).
inline constexpr std::uint8_t kFf5NoteClassMaxOpcode = 0xB3;   // index 0..11
inline constexpr std::uint8_t kFf5Index12MinOpcode = 0xB4;
inline constexpr std::uint8_t kFf5Index12MaxOpcode = 0xC2;
inline constexpr std::uint8_t kFf5Index13MinOpcode = 0xC3;     // .. $D1

// FF5's octave origin is NOT assumed from FF4. FF4 starts at octave 6 (docs/24 §3); the V3
// driver's octave handling was not reduced to a constant in docs/44, so this is left as a
// named, overridable default rather than a silent carry-over, and `Ff5Song::diagnostics`
// states that it was used. A wrong octave origin transposes every track by whole octaves.
inline constexpr int kFf5OctaveStartDefault = 6;

// Loop nesting. docs/44 does not establish V3's depth the way docs/24 §2.1 does for FF4, so
// this is the FF4 value used as a BOUND (not as a claim) and recorded in diagnostics.
inline constexpr int kFf5LoopLevelMax = 4;

// ---------------------------------------------------------------------------------------------
// THE ONE NAMED ASSUMPTION (docs/44 §3.2 [V] vs §4.1 [?], and Q-14)
// ---------------------------------------------------------------------------------------------
//
// `noteIndex == 12` covers opcodes $B4-$C2. Its BEHAVIOUR is verified: the class sets a bit in
// the per-voice bitmap at absolute $00CF/$00D0 through the prescan at ARAM $0632-$0651 (which
// tests `$B4 <= Y < $C3` exactly), and that bit gates the key-off request at ARAM $0346-$0351 —
// `CBNE $3C+X` and `BNE` both skip `OR $BF,$BD`, so the request is issued only when the class
// bit is clear. So index 12 DOES suppress key-off.
//
// What is NOT verified is that the driver's author called that class the TIE. docs/44 §3.2 tags
// the table `[V]` and cites VGMTrans's V3 constants; §4.1 tags the same question `[?]` because
// no live trace has ever observed which class the key-off gate fires from. The two sections
// disagree in confidence, and this constant is where that disagreement is resolved into one
// switch instead of being spread through the decoder.
//
// IF THIS FLIPS: set it to false. `ff5ClassifyNoteOpcode` then reports index 12 as `Rest` and
// index 13 as `Tie` — the FF4 assignment — and nothing else in this module changes. Every
// consumer reads `Ff5Note::cls`, never the raw opcode, so exactly one line moves.
inline constexpr bool kFf5Index12IsTie = true;

// ---------------------------------------------------------------------------------------------
// THE V3 MINOR PROFILES: FF5 AND SEIKEN DENSETSU 2 (docs/133)
// ---------------------------------------------------------------------------------------------
//
// SD2 (Secret of Mana) runs a minor variant of the same AKAO SNES V3 generation as FF5 — VGMTrans
// classifies it `AKAOSNES_V3_SD2`. The walk, the note classes, the loop rules and the length
// decomposition are the V3 ones; what differs is measured over all 69 SD2 fixtures against the 67
// FF5 controls (scratch/sd2/probe_sd2_suzuki.py, 2026-10-23):
//
//   * the 46-entry command-length table differs in EXACTLY ONE entry: $FD is 0 on FF5 and 1 on SD2;
//     the discriminator is that table's exact bytes at the address the dispatcher names (SD2:
//     ARAM $1484, FF5: $1849 — both read from the snapshot, never hard-coded);
//   * the note-length table is the SAME 15 VALUES at a different address ($152C vs $192F), so the
//     value-search fallback locates it with no profile branch;
//   * the instrument tables shift by $200 ($1800/$1880/$18C0 vs $1A00/$1A80/$1AC0), and the sample
//     directory page is DSP DIR $19 (read from the snapshot, not assumed);
//   * $F5/$F6/$F7 (echo volume / fade / feedback+FIR) are NO-OPS in the SD2 driver — VGMTrans
//     documents this; the commands still exist in the stream and consume their operands, but they
//     change nothing, so the converter must NOT emit echo cues from them;
//   * $FC is EVENT_LOOP_RESTART (resets the innermost loop's count, 0 operands), $FD is
//     EVENT_IGNORE_MASTER_VOLUME_BY_PROGNUM (1 operand), and $FE/$FF are End — where FF5 treats
//     all four as End.
//
// FFMQ and Hanjuku Hero are the other V3 minors; both are OUT OF SCOPE and refused by name —
// their vcmd tables match neither FF5's nor SD2's, so the probes below decline them with a
// sentence rather than decoding them with a near-miss reader.
enum class AkaoV3Profile : std::uint8_t {
  Ff5 = 0,  // Final Fantasy V — the reference V3 driver this module was measured on
  Sd2 = 1,  // Seiken Densetsu 2 (Secret of Mana) — AKAOSNES_V3_SD2
};

[[nodiscard]] const char* akaoV3ProfileId(AkaoV3Profile profile) noexcept;   // "ff5" / "sd2"
[[nodiscard]] const char* akaoV3ProfileName(AkaoV3Profile profile) noexcept; // display name

// SD2's documented 46-entry command-length table, read out of the corpus at ARAM $1484 (69/69
// fixtures byte-identical). Used as the fallback when a dispatcher cannot be located and as the
// probe's expected literal. Differs from `ff5DocumentedCommandLengths()` in entry 43 ($FD) only.
[[nodiscard]] std::span<const std::uint8_t> sd2DocumentedCommandLengths() noexcept;

// The documented tables, used ONLY when the driver's own copy cannot be located, exactly as v1
// does. Exposed so a test can compare the driver's table against the document.
[[nodiscard]] std::span<const std::uint8_t> ff5DocumentedNoteLengths() noexcept;
[[nodiscard]] std::span<const std::uint8_t> ff5DocumentedCommandLengths() noexcept;
[[nodiscard]] std::span<const std::uint8_t> ff5DocumentedSampleDirectoryPage() noexcept;

// --- note classification ----------------------------------------------------

enum class Ff5NoteClass : std::uint8_t {
  Note,   // index 0..11, a real pitch
  Index12,  // $B4-$C2 — see kFf5Index12IsTie; the class that suppresses key-off
  Index13,  // $C3-$D1
};

// Classify by the driver's own boundaries. Pure, and the only place the boundaries appear.
[[nodiscard]] Ff5NoteClass ff5ClassifyNoteOpcode(std::uint8_t opcode) noexcept;

// What the class is CALLED, following `kFf5Index12IsTie`. Kept separate from the enum so the
// naming assumption is visible at the point a caller prints it and not only in the constant.
[[nodiscard]] const char* ff5NoteClassName(Ff5NoteClass cls) noexcept;

// True when the class is the one whose key-off gate is suppressed — the behaviour, which is
// verified, independent of what it is called.
[[nodiscard]] bool ff5SuppressesKeyOff(Ff5NoteClass cls) noexcept;

// --- the decoded FF5 side ---------------------------------------------------

// One note, rest or tie. `cls` is authoritative; `opcode` is kept so a consumer can print the
// raw byte, and so a flipped `kFf5Index12IsTie` can be seen against what the stream said.
struct Ff5Note {
  std::int32_t tick = 0;       // FF5 ticks, PPQN 48
  // THE ARAM ADDRESS OF THE NOTE'S OWN BYTE. It costs two bytes and its ABSENCE has now blocked measurement
  // twice: the hardware's track pointer advances by ONE BYTE PER NOTE, so the distribution of pointer step sizes
  // on the cartridge IS the distribution of instruction widths -- and there is no way to compute the decode's own
  // distribution to set beside it unless a note remembers where it came from. A probe in round 53 printed a
  // misleading table for exactly this reason, showing huge steps because it could only see the gaps between
  // COMMANDS and had to skip every note in between.
  std::uint16_t address = 0;
  std::int32_t key = 0;        // octave * 12 + noteIndex + transpose, for Ff5NoteClass::Note
  std::int32_t duration = 0;   // ticks from the duration table; NOT "sounding" length
  std::int32_t sounding = 0;   // duration - 2, the driver's release overlap
  std::uint8_t opcode = 0;
  Ff5NoteClass cls = Ff5NoteClass::Note;
  // The PROGRAM in force when this note was emitted: the $EA operand of the most recent
  // ProgramChange on the track, or -1 if the track has issued none. A percussion track changes
  // program PER HIT, so a note cannot be attributed to an instrument from the track alone.
  int program = -1;
  int noteIndex = 0;
  int durationIndex = 0;
  bool durationOrderingVerified = false;  // false while docs/44 Q-10 is open
};

struct Ff5Event {
  std::uint16_t address = 0;      // ARAM address of the opcode byte
  std::int32_t tick = 0;
  std::uint8_t opcode = 0;
  std::uint8_t operandBytes = 0;
  std::array<std::uint8_t, 3> raw{};
  const char* mnemonic = "?";
};

// A pitch slide, decoded but NOT interpreted. `semitoneOperand` is the raw signed byte; the
// hardware measures +5.02 semitones where the phrase reads as +12, and no scaling is applied
// here. Both numbers are exposed so the discrepancy is inspectable per event.
struct Ff5PitchSlide {
  std::int32_t tick = 0;
  std::uint16_t address = 0;
  std::uint8_t lengthOperand = 0;
  std::int8_t semitoneOperand = 0;
  bool hardwareDisagrees = true;  // docs/44 §4.1; constant until the trace lands
};

struct Ff5Track {
  int index = 0;
  std::uint16_t startAddress = 0;
  std::vector<Ff5Note> notes;
  std::vector<Ff5Event> events;
  std::vector<Ff5PitchSlide> pitchSlides;

  bool reachedEnd = false;
  bool loopsForever = false;      // stopped at the first wrap rather than spinning
  bool budgetExhausted = false;   // the event budget ran out; NOT the same as a loop
  // A relative jump whose base could not be resolved from the snapshot (trap 4). The track is
  // STOPPED here and the reason is recorded, rather than followed to a guessed destination.
  // The track issues $EA (ProgramChange), i.e. it changes instrument per hit: a percussion track, whose
  // notes come from 60 + noteIndex rather than through the octave. See the note in the walk.
  bool percussion = false;
  // True when the track moves its OCTAVE REGISTER BETWEEN NOTES (`$E4`/`$E5`/`$E6` after at least one
  // note byte has run). That, not "contains an octave command", is what marks a part melodic: every
  // track's init block carries an octave command, and counting that as a melodic step misclassified
  // real percussion tracks once the mid-pass snapshot start was fixed. Exposed so tests and views can
  // ask the same question the decoder asked rather than re-deriving it from a tick ordering that
  // cannot see note bytes (they live in `notes`, not `events`).
  bool movesOctaveBetweenNotes = false;
  bool stoppedOnUnresolvedJump = false;
  std::uint16_t loopAddress = 0;
  std::int32_t loopTick = 0;
  std::int32_t endTick = 0;

  int octaveAtEnd = kFf5OctaveStartDefault;
  int transpose = 0;

  // The driver's own per-track state that the zero page holds (docs/44 §2.5): the loop level at
  // `dp $5C + t` and the SRCN/sample number at `dp $5D + t`. Exposed because the mapping UI
  // needs the sample a track actually plays, which is NOT the same as the program number.
  std::uint8_t loopLevelDp = 0;
  std::uint8_t srcnDp = 0;
};

struct Ff5Tables {
  // Where each table was FOUND, and whether that came from the snapshot or the document.
  std::uint16_t noteLengthAddress = 0;
  std::uint16_t handlerTableAddress = 0;
  std::uint16_t commandLengthAddress = 0;

  bool noteLengthFromDriver = false;
  bool dispatchFromDriver = false;

  // 15 entries, always populated.
  std::vector<std::uint8_t> noteLengths;
  // 46 entries for $D2..$FF, always populated.
  std::vector<std::uint8_t> commandLengths;
  // 46 handler addresses, resolved from the driver's split table (low at base+2i, high at
  // base+1+2i). Every one must land inside $0200-$18FF or the pair is rejected.
  std::vector<std::uint16_t> handlerAddresses;

  bool allHandlersInDriverRange = false;

  // docs/44 §3.1 [?], Q-10: the VALUES are measured, the ORDERING assumption is not.
  bool durationOrderingVerified = false;
};

// One entry of the sample directory at ARAM $1B00.
struct Ff5SampleDirectoryEntry {
  int index = 0;
  bool present = false;
  std::uint16_t start = 0;
  std::uint16_t loop = 0;      // A LOOP ADDRESS. Not a length — see trap 6.
  bool resident = false;       // slots 0-7, identical in every song
  // Measured by walking 9-byte BRR blocks from `start`. `lengthBytes` is
  // `brrEnd - start`; 0 when the walk could not reach an END-flagged block.
  std::uint32_t lengthBytes = 0;
  bool brrEndFound = false;
  bool brrLoopFlagSeen = false;
};

struct Ff5InstrumentTables {
  // ARAM $1A00, 8 x u16. MEASURED: the leading 16 bytes are identical in all 68 fixtures and the
  // first differing byte is $1A10. docs/44 §2.5 calls this range "varies" and §2.2's map implies
  // constant; the bytes say CONSTANT, and this decoder says so.
  //
  // THESE ARE PITCH SCALES, AND AN EARLIER COMMENT HERE SAID THEY WERE POINTERS. THAT WAS WRONG and the rest of
  // this project already knew it: `ff5Tuning` in akao_bank.cpp decodes each word with the documented law --
  // scale = (t1 <= 0x7F ? 1 + t1/256 : t1/256) + t2/65536, semitones = 12*log2(scale), unityKey = 69 - coarse.
  // For $A0E0 that gives 224/256 + 160/65536 = 0.87744, i.e. -2.263 SEMITONES, which the bank applies as
  // unityKey 71 -- and the same word read by the decoder gives the same -2.264, which is the agreement that
  // fixes the law, the endianness and the stride.
  //
  // THE MISTAKE IS WORTH NAMING BECAUSE IT WAS MADE FROM A REAL OBSERVATION: $A0E0 repeated seven times with one
  // $0000 does LOOK like a pointer table for eight resident samples, and 10.05 times unity is not a frequency IF
  // you read the word as a 12.4 rate. IT IS NOT A 12.4 RATE -- it is a two-byte scale with its own encoding, and
  // judging it by the wrong one produced a confident, wrong conclusion. Judge a field by its documented law, not
  // by the units you happen to have in mind.
  std::vector<std::uint16_t> tuning;   // 8 entries, PITCH SCALES -- see the law above, not a 12.4 rate
  // ARAM $1A80, 8 x 2 bytes. Measured: EIGHT IDENTICAL $FF/$E0 ENTRIES in every fixture -- a uniform default,
  // which is why it cannot be the source of the envelopes the DSP actually holds.
  std::vector<std::array<std::uint8_t, 2>> adsr;  // 8 entries
  // ARAM $1AC0, 10 x 2 bytes -- THE PER-INSTRUMENT ENVELOPE TABLE. Long treated as one uniform default because
  // $1A80 is uniform; this is the table that actually varies per sample slot.
  //
  // MEASURED, and it is what "the ADSR on the samples" turned out to mean. Reading the DSP's own registers while
  // "The Battle" plays gives FOUR different envelope pairs on sounding voices -- $FF/$F1 on SRCN 35, $FF/$E1 on
  // SRCN 32-34, $FF/$EC on SRCN 36, $FF/$E0 on SRCN 37 -- with the SUSTAIN RATE the only field that differs, and
  // the ENVX trace matches: SRCN 35 decays fastest, 36 slowly, 37 holds flat. The song contains NO $EB-$EF
  // commands, so the sequence is not the source, and $1A80 is eight identical entries, so it is not either.
  //
  // $1AC0 IS: ten entries for the ten song slots, whose sustain rates VARY IN 68 OF 68 FIXTURES (values 0, 1, 8,
  // 10, 12, 16, 17, 18, 19 across the corpus), and whose entries match the live registers directly -- slot 1 is
  // $FF/$E1 where the live SRCN 32-34 voices are $FF/$E1, slot 2 is $FF/$EC where SRCN 36 is $FF/$EC.
  std::vector<std::array<std::uint8_t, 2>> slotAdsr;  // 10 entries, one per song sample slot 32-41
  bool tuningIdenticalAcrossCorpus = true;
  bool adsrIdenticalAcrossCorpus = true;
};

struct Ff5Song {
  // WHICH V3 MINOR this decode came from. Set by `decodeFf5SpcSong` from the options; the
  // converter reads it to apply SD2's no-op echo commands and nothing else differs.
  AkaoV3Profile profile = AkaoV3Profile::Ff5;

  // Eight entries, 0 = unused, in track order. These are the values at `dp $0C + 2t`.
  //
  // THEY ARE LIVE CURSORS, NOT TRACK STARTS. A `.spc` is dumped while a song plays, so each word is
  // where that track had got to at the instant of the dump -- mid-pass, and for Silent Beyond 6 to 27
  // bytes into its track (and, for four tracks, 7,680 ticks of counted rest past the start). See
  // `trueTrackStarts` for what the song's own start actually is.
  std::vector<std::uint16_t> trackPointers;

  // ---- THE SONG'S TRUE TRACK STARTS, RECOVERED FROM THE ARAM RELOCATION HEADER --------------------
  //
  // THE DEFECT THIS EXISTS FOR. A snapshot's `dp $0C+2t` holds LIVE positions; decoding from them
  // starts every track mid-pass, which drops each track's init block (volume, pan, program, echo,
  // ADSR, vibrato, master volume, and for Silent Beyond its opening TEMPO) and, where a track opens
  // with a long counted rest, shifts its first note by the whole unspent count. On `218 The Silent
  // Beyond` that is 7,680 ticks for tracks 4-7 -- the song's intro -- and the difference between the
  // 251.5 s window the converter used to declare and the cartridge's own structure.
  //
  // WHERE THE TRUE STARTS ARE. The game copies each song's data to ARAM with the song's relocation
  // header in front of it:
  //
  //     h+0x00  u16  the song's data base, as a 16-bit ROM address
  //     h+0x02  u16 x8  track starts, as 16-bit ROM addresses
  //     h+0x12  u16  the song's end, as a 16-bit ROM address
  //     h+0x14       track 0's stream begins here
  //
  // so `start[i] = h + 0x14 + ((ptr[i] - ptr[0]) & 0xFFFF)` -- only DIFFERENCES are used, which is
  // why the ROM itself is not needed. MEASURED on all 68 fixtures: a header is found and validated
  // for 58 of them; the 10 that fail (stale or out-of-region pointers, or a live pointer that is
  // EARLIER than its derived start, which no pass can produce) fall back to the live cursors and
  // are reported. On `218 The Silent Beyond` the derived starts are
  // `1C14 1D7B 1EB1 1FF3 2161 220D 22D1 2348` -- exactly the addresses VGMTrans' own FF5 importer
  // names for this song's eight tracks.
  std::array<std::uint16_t, kFf5TrackCount> trueTrackStarts{};
  bool trueTrackStartsRecovered = false;
  std::uint16_t songHeaderAddress = 0;   // where the relocation header was found in ARAM
  std::uint16_t songDataStartAddress = 0;  // header + 0x14, i.e. track 0's true start
  std::uint16_t songEndAddress = 0;      // the header's own end word, relocated

  std::vector<Ff5Track> tracks;

  // The song's own ten directory entries, i.e. slots 32-41 (docs/44 §6).
  std::vector<Ff5SampleDirectoryEntry> songSamples;
  // The used sample numbers, zeros removed, in slot order — what the mapping modal lists.
  std::vector<int> sampleIds;

  Ff5Tables tables;
  Ff5InstrumentTables instruments;

  std::size_t noteCount = 0;
  std::size_t unresolvedJumpCount = 0;

  // WHERE THIS SONG'S OWN DATA ENDS IN ARAM, i.e. where the samples begin -- the lowest non-resident
  // sample-directory start, or `kSongRegionHigh` when the directory yields nothing usable. A track can
  // never legitimately read past it, so it is the upper bound a desynchronised walk is stopped at.
  //
  // WHY IT IS NOT `kSongRegionHigh`: that band's upper half IS the sample area, and every sample byte below
  // $D2 reads as a note. Measured on song 38, whose tracks each manufactured 20,000 phantom notes by
  // walking sample data -- which is what made four songs need more bytes than the FF7 header can express.
  std::uint16_t dataEndAddress = 0;

  // THE SONG'S TEMPO OPERAND, from `$F3` when the sequence carries one, and otherwise from the
  // SONG STATE at `dp $7D` (see `kFf5TempoDp`). Zero means NEITHER was available, and the converter
  // must then fall back to its documented default rather than treating 0 as a tempo of zero.
  //
  // VGMTrans' AKAO V3 map names `$F3` EVENT_TEMPO with one operand and `$F4` EVENT_TEMPO_FADE with a fade
  // length then the new tempo. The FIRST `$F3` wins here, because AKAO's tempo is SEQUENCER state: the driver
  // stores it once and every track reads it, so a `$F3` in one track is the whole song's tempo rather than
  // that track's. A `$F4` fade is recorded as a diagnostic instead of being applied, because a fade is a
  // RAMP and this model carries one tempo per song -- pretending otherwise would be a worse lie than an
  // honest note that the ramp was not modelled.
  //
  // `$F3` OUTRANKS `dp $7D`. They are the same variable, so the sequence's own write is the later and
  // therefore the live one; the measured disagreement is visible in the census (song 1 "A Presentiment"
  // sits at `$7D` = 80 with a first `$F3` of 100), which is exactly what a tempo CHANGE looks like.
  int tempoOperand = 0;

  // WHICH SOURCE `tempoOperand` CAME FROM. A caller that reports the tempo has to be able to say
  // whether the song declared it or the game's song state supplied it -- those are different claims,
  // and before this flag the second one was not available at all.
  bool tempoFromSongState = false;
  // True once a `$F3` in the stream has supplied the operand, which outranks the song state above.
  bool tempoFromSequence = false;

  // opcode -> times seen, over every track. This is the census the conversion policy is
  // written from.
  std::map<int, std::size_t> commandCounts;

  std::string title;
  std::uint16_t loadPc = 0;

  std::vector<std::string> diagnostics;
};

// --- probing ----------------------------------------------------------------

// What an FF5 snapshot looks like, and what an FF4 one looks like, so a caller can tell them
// apart. FF4's shape is eight u16 at ARAM $2000 that are track pointers; FF5's is the zero-page
// array and FF4's shape ABSENT. Both halves are checked, because either alone is a weak test:
// an FF4 snapshot's $2000 is a live header, while an FF5 snapshot's $2000 is shared sample data
// that can easily look pointer-shaped.
struct Ff5Probe {
  bool isFf5 = false;
  bool looksLikeFf4Header = false;   // eight in-range pointers at ARAM $2000
  int zeroPagePointersInSongArea = 0;  // of the eight at dp $0C+2t, duplicates included
  int minimumPointerGap = 0;         // over ALL non-zero pointers; 0 when fewer than two
  // THE SAME GAP OVER DISTINCT IN-REGION POINTERS, and it is a DIFFERENT MEASUREMENT from the one
  // above — which is the whole reason it exists. An UNUSED track slot repeats a neighbour's pointer,
  // so a duplicate makes the all-pointers gap 0 while the live tracks are perfectly spaced. A zero
  // gap is therefore the NORMAL encoding of an inactive track, not the "one stream read at several
  // offsets" pattern the shift test exists to catch.
  //
  // Measured over all 68 fixtures: the all-pointers rule rejected 10 REAL songs this way — 109
  // Requiem, 112 Good Night!, 125 The Ancient Library, 132 Music Box, and Piano Lessons 1-5 — every
  // one of which has 1-4 duplicates and distinct gaps of 17-119. The rejected cluster's signature is
  // gaps of 1, 2, 3, 4 with NO duplicates. 127 Musica Machina is the other false rejection: all eight
  // pointers distinct and in-region with gaps [19,15,151,126,16,13,70], so its 13 is a real track
  // spacing and the old threshold of 16 was simply too tight.
  int minimumDistinctPointerGap = 0;
  int distinctPointersInSongArea = 0;
  int duplicatePointers = 0;
  // HOW MUCH OF THE V3 DRIVER IMAGE IS ABSENT, over ARAM $0200-$18FF against the generated
  // `kFf5DriverImage` (docs/44 §1: the driver image is byte-identical there in all 68 snapshots).
  // MEASURED, and the reason this field exists: the zero-page array test above is NOT FF5-exclusive —
  // an FF4 snapshot carries an eight-pointer dp array shaped exactly the same way, so `isFf5` used to
  // be TRUE for FF4 snapshots and the `.spc` open route decoded one as FF5 (measured: 256 invented
  // notes on `01 The Prelude.spc`, empty tracks 3-7). The driver image is the discriminator: FF5
  // snapshots measure 0 of 5888 bytes differing; FF4 snapshots measured 5,815 and 5,809 on two
  // fixtures. -1 means not measured (the caller gave no ARAM).
  int driverImageBytesDiffering = -1;
  std::string reason;
};

[[nodiscard]] Ff5Probe probeFf5Spc(const SpcFile& spc) noexcept;

// What an SD2 snapshot looks like (docs/133 §2). The discriminator is the driver's OWN 46-byte
// command-length table at the address its dispatcher names — SD2's differs from FF5's in exactly
// one entry ($FD), and the match is exact over all 46 bytes, so a false positive would require a
// different driver to carry SD2's table verbatim. The zero-page track-pointer shape is checked
// as well (the same V3 live-cursor array FF5 uses at dp $0C), because the table alone proves the
// driver family while the pointers prove a song is loaded.
struct Sd2Probe {
  bool isSd2 = false;
  // A V3 dispatcher is present and its vcmd table matched NEITHER FF5's NOR SD2's: an unsupported
  // V3 minor (FFMQ, Hanjuku Hero). `reason` names that refusal; `isSd2` stays false.
  bool isUnsupportedV3Minor = false;
  std::uint16_t vcmdLengthTableAram = 0;  // where the 46-byte table was found
  std::uint16_t dispatchAram = 0;         // where the dispatcher signature matched
  int zeroPagePointersInSongArea = 0;     // of the eight at dp $0C, SD2's song-region bounds
  std::string reason;
};

[[nodiscard]] Sd2Probe probeSd2Spc(const SpcFile& spc) noexcept;

// --- decoding ---------------------------------------------------------------

// Locate the driver's own tables inside a snapshot. Returns the addresses found and whether
// each came from the driver or from the documented fallback. Never throws; a failure to locate
// is reported in the result rather than guessed at.
[[nodiscard]] Ff5Tables locateFf5Tables(const SpcFile& spc,
                                       AkaoV3Profile profile = AkaoV3Profile::Ff5);

// Read the sample directory, the tuning table and the ADSR table, and walk each present sample's
// BRR blocks to get its real length (trap 6).
[[nodiscard]] std::vector<Ff5SampleDirectoryEntry> readFf5SampleDirectory(const SpcFile& spc);
[[nodiscard]] Ff5InstrumentTables readFf5InstrumentTables(const SpcFile& spc,
                                                          AkaoV3Profile profile = AkaoV3Profile::Ff5);

// Decode the song in a snapshot. This is the FF5 side on its own, with no conversion.
//
// TWO INPUTS, TWO JUMP MODELS, and they cannot be told apart from the bytes alone -- so the caller says
// which it holds rather than the decoder guessing.
//
// A `$FA`/`$F9` destination is computed by the driver as `(romAddress - addrROMRelocBase) + addrAPURelocBase`
// (VGMTrans' `AkaoSnesSeq::getShortAddress`). In a SNAPSHOT the operand is already the APU address, so the
// ABSOLUTE reading is correct and taking the relative one changes a verified decode. In a SYNTHESISED ROM
// image the bytes were copied verbatim, so the operands are still ROM-side values the synthesis never
// relocated and the reading relative to `dp $06/$07` is what reaches a real target.
//
// MEASURED, which is why this is a parameter and not a heuristic: relative-only raised ROM coverage from 34
// to 61 of 67 songs but moved the snapshot's pinned digest and dropped every ADSR event; absolute-only kept
// the snapshot byte-identical and cost 13 ROM songs. Preference orders, tie-breaks on non-zero data, and
// region tests were each tried and each failed to separate the two.
struct Ff5DecodeOptions {
  // WHICH V3 MINOR this snapshot is. Default FF5 keeps every existing caller unchanged; a caller
  // that has run `probeSd2Spc` passes Sd2 so the walk takes SD2's $FC/$FD/$FE/$FF semantics and
  // the instrument tables read from SD2's addresses. The decoder does NOT auto-detect: detection
  // is the probe's job, and a decoder that guessed would be a second detector to keep in step.
  AkaoV3Profile profile = AkaoV3Profile::Ff5;

  // True for an image this project synthesised from a cartridge (see `buildFf5SpcFromRom`), whose operands
  // still need relocating. False -- the default -- for a real snapshot, preserving VGMTrans' semantics.
  bool jumpBaseFromZeroPage = false;

  // ---- RECOVER THE SONG'S TRUE TRACK STARTS FROM THE ARAM RELOCATION HEADER -------------------------
  //
  // A `.spc` snapshot's zero-page track pointers are LIVE CURSORS (the dump is taken mid-song), so
  // walking from them starts every track part-way through a pass. The game also copies the song's own
  // relocation header into ARAM -- `[base u16][8 track u16][end u16]`, followed by track 0's data --
  // and that header names the song's real starts. `trueTrackStarts` in the result carries them.
  //
  // DEFAULT ON because it is the correct reading of a snapshot: the alternative plays a song from the
  // middle of a phrase and drops every init command that precedes the cursor. A caller that wants the
  // old mid-pass behaviour (a diff against an old decode, or a fixture that pins it) turns it off.
  bool recoverTrueTrackStarts = true;
};

[[nodiscard]] base::Result<Ff5Song> decodeFf5SpcSong(
    std::span<const std::uint8_t> spcBytes, const Ff5DecodeOptions& options = {});

// --- helpers exposed for tests ----------------------------------------------

// The driver's own note-length table read from the snapshot at its located address, or the
// documented values when it could not be located. `fromDriver` reports which.
[[nodiscard]] std::vector<std::uint8_t> readFf5NoteLengths(const SpcFile& spc, std::uint16_t address,
                                                           bool* fromDriver);

// True when `opcode` is a command ($D2..$FF).
[[nodiscard]] constexpr bool ff5IsCommand(std::uint8_t opcode) noexcept {
  return opcode >= kFf5FirstCommand;
}

}  // namespace akseq::codec::snes
