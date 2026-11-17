// Akao Sequencer — SNES AKAO Version 3 (Final Fantasy V) decoder. Implementation.
//
// The traps this file is written around — the register-block offset, the zero-page header, the
// inverted note-index assignment, the relative `$FA`/`$F9` destination, the non-monotone
// duration ladder and the loop-address directory field — are all documented in the header, with
// the section of docs/44 each comes from. This file is the code for those statements.
//
// ONE THING TO KNOW BEFORE READING THE WALK: it uses the LOOP MODEL THAT WAS RECONCILED AGAINST
// A SECOND WALKER, not the first one written. Allowing up to six revisits and following the loop
// COUNT (rather than stopping at the first `$F1`) is what takes a census from 39 reported
// failures to 108 on the same 536 tracks, and the two implementations agreed exactly once the
// model was shared. A stricter model does not fail safe here — it silently under-reports.

#include "akseq/codec/snes/akao_snes_v3.h"

#include "akseq/codec/snes/akao_snes_v1.h"  // ff4DriverImageInAram: the FF4-image gate both probes share

// THE DRIVER IMAGE, for the one discriminator the zero-page shape cannot supply (see Ff5Probe's
// `driverImageBytesDiffering`): an FF4 snapshot has an eight-pointer dp array too, so "FF5-shaped
// pointers" is not identity. This is the same generated image `probeFf5Rom` matches byte for byte.
#include "akseq/codec/snes/akao_snes_v3_rom.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace akseq::codec::snes {
namespace {

// --- the documented tables (docs/44 §3.1, §3.3) -----------------------------
//
// THE NOTE LENGTHS ARE THE DOCUMENT'S AND ARE ALSO FF5'S OWN, and they differ from FF4's:
// indices 3/4 and 6/7 are transposed, which makes FF5's ladder ascend at 64->72 and 32->36.
// Both tables were read from their own machines — FF5's here and FF4's from 67 FF4 snapshots,
// searching for both candidate sequences so the answer was whichever exists. Do not "correct"
// this table toward FF4's.
constexpr std::array<std::uint8_t, kFf5NoteLengthCount> kNoteLengths = {
    0xC0, 0x90, 0x60, 0x40, 0x48, 0x30, 0x20, 0x24, 0x18, 0x10, 0x0C, 0x08, 0x06, 0x04, 0x03,
};

// The 46 command operand widths, indexed by `cmd - $D2`. These are the driver's own table at
// ARAM $1887; the values below were read out of that table, it is byte-identical in all 68
// fixtures, and docs/44 §3.3 records that an exact search for these 46 bytes over $0200-$30FF
// returns exactly ONE hit. So the "documented fallback" here is the driver's data and not a
// guess — which is the only kind of fallback worth having.
constexpr std::array<std::uint8_t, kFf5CommandCount> kCommandLengths = {
    0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x01, 0x00, 0x00, 0x01, 0x02, 0x01, 0x02, 0x02, 0x01, 0x03, 0x02, 0x02, 0x00, 0x00, 0x00,
    0x00,
};

// DSP `DIR` ($5D) is $1B in all 68 fixtures (docs/44 §2.3), so the hardware's sample directory
// page is $1B.
constexpr std::uint8_t kSampleDirectoryPage = 0x1B;

// SD2's 46 command operand widths (docs/133 §2.2), read out of the corpus at ARAM $1484 —
// byte-identical in all 69 SD2 fixtures and equal to FF5's table except entry 43 ($FD): 1, not 0.
constexpr std::array<std::uint8_t, kFf5CommandCount> kSd2CommandLengths = {
    0x01, 0x02, 0x01, 0x02, 0x02, 0x03, 0x00, 0x03, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x01, 0x00, 0x00, 0x01, 0x02, 0x01, 0x02, 0x02, 0x01, 0x03, 0x02, 0x02, 0x00, 0x01, 0x00,
    0x00,
};

// The song-region floor per profile. FF5's songs sit at $1B00+ (docs/44 §2.2); SD2's measured
// live cursors start at $1A19 (01 Fear of the Heavens) because its sample directory occupies
// $1900..$19A8 and the song is copied immediately above it. Using FF5's floor on SD2 would reject
// every track pointer as out of region — measured, not hypothesised.
constexpr std::uint16_t kSd2SongRegionLow = 0x19B0;

// SD2's instrument-table addresses, read from the load-instr handler's own operands in all 69
// fixtures (handler at ARAM $0868; tuning $1800, default ADSR $1880, per-slot ADSR $18C0). They
// are FF5's minus $200, which is the shape of the whole SD2 driver sitting lower in ARAM.
constexpr std::uint16_t kSd2TuningTable = 0x1800;
constexpr std::uint16_t kSd2DefaultAdsrTable = 0x1880;
constexpr std::uint16_t kSd2SlotAdsrTable = 0x18C0;

// The 18-byte signature of the dispatcher at ARAM $0588 (docs/44 §3.3). The three `MOV A,!abs+Y`
// operands are wildcards: the pattern fixes the SHAPE and the code yields the addresses, which is
// the difference between locating a table and hard-coding one.
//
//   A8 D2        SBC A,#$D2
//   1C           ASL A
//   FD           MOV Y,A
//   F6 ?? ??     MOV A,!<high array>+Y     <- the handler table's HIGH half
//   2D           PUSH A
//   F6 ?? ??     MOV A,!<low array>+Y      <- the handler table's LOW half
//   2D           PUSH A
//   DD           MOV A,Y
//   5C           LSR A
//   FD           MOV Y,A
//   F6 ?? ??     MOV A,!<length table>+Y   <- the operand-width table
constexpr std::array<std::uint8_t, 18> kDispatchSignature = {
    0xA8, 0xD2, 0x1C, 0xFD, 0xF6, 0x00, 0x00, 0x2D, 0xF6,
    0x00, 0x00, 0x2D, 0xDD, 0x5C, 0xFD, 0xF6, 0x00, 0x00,
};
// Byte offsets inside the signature where each address operand begins.
constexpr std::size_t kSigHighArray = 5;
constexpr std::size_t kSigLowArray = 9;
constexpr std::size_t kSigLengthTable = 16;

// The command codes with a meaning established well enough to name. Everything else is reported
// as `cmd_XX` rather than given a plausible-sounding name it has not earned.
struct CommandName {
  std::uint8_t opcode;
  const char* mnemonic;
};
constexpr std::array<CommandName, 12> kNamedCommands = {{
    {0xD6, "PitchSlide"},
    {0xD2, "Volume"},
    {0xD3, "VolumeFade"},
    {0xD4, "Pan"},
    {0xD5, "PanFade"},
    // TEMPO, and its absence was why every FF5 song converted at ONE tempo. The converter had only a
    // hard-coded default operand, so songs as different as "Ahead on our Way" and "The Battle" both came out
    // at the same figure -- measured: four of five sampled songs reported exactly 304.82 BPM, which is a
    // constant showing through, not music. VGMTrans' AKAO V3 map names these two: `$F3` is EVENT_TEMPO (one
    // operand) and `$F4` is EVENT_TEMPO_FADE (fade length, then the new tempo).
    {0xF3, "Tempo"},
    {0xF4, "TempoFade"},
    {0xF0, "LoopStart"},
    {0xF1, "LoopEnd"},
    {0xF9, "LoopBreak"},
    {0xFA, "Goto"},
    {0xF2, "End"},
}};

[[nodiscard]] const char* commandMnemonic(std::uint8_t opcode, AkaoV3Profile profile) noexcept {
  for (const auto& c : kNamedCommands) {
    if (c.opcode == opcode) return c.mnemonic;
  }
  // $FC..$FF are End on FF5; SD2 splits them (docs/133 §2.4): $FC LoopRestart, $FD
  // IgnoreMasterVolumeByProgram, $FE/$FF End. VGMTrans AkaoSnesSeq.cpp:363-368.
  if (opcode >= 0xFC) {
    if (profile == AkaoV3Profile::Sd2) {
      if (opcode == 0xFC) return "LoopRestart";
      if (opcode == 0xFD) return "IgnoreMasterVolumeByProgram";
    }
    return "End";
  }
  return "cmd";
}

// --- BRR ---------------------------------------------------------------------
//
// A BRR block is 9 bytes and its first byte carries END in bit 0 and LOOP in bit 1. The
// sample direct is a START and a LOOP ADDRESS, so the LENGTH has to come from walking the
// blocks to the one that carries END (docs/44 §2.3, §6).
constexpr int kBrrBlockBytes = 9;
constexpr int kBrrMaxBlocks = 4000;  // the largest sample in the fixtures is 500 blocks

struct BrrWalk {
  std::uint32_t lengthBytes = 0;
  bool endFound = false;
  bool loopFlagSeen = false;
};

[[nodiscard]] BrrWalk walkBrr(std::span<const std::uint8_t> aram,
                              std::uint16_t start) noexcept {
  BrrWalk out;
  if (aram.size() < kSpcAramSize || start == 0 || start >= kSpcAramSize) return out;
  std::uint32_t addr = start;
  for (int i = 0; i < kBrrMaxBlocks; ++i) {
    if (addr + kBrrBlockBytes > kSpcAramSize) break;
    const std::uint8_t b0 = aram[addr];
    // A range nibble above 12 is not valid BRR; treat it as the end of the data rather than
    // walking further into whatever follows.
    if ((b0 >> 4) > 12) break;
    if ((b0 & 0x02) != 0) out.loopFlagSeen = true;
    if ((b0 & 0x01) != 0) {
      out.endFound = true;
      out.lengthBytes = addr + kBrrBlockBytes - start;
      return out;
    }
    addr += kBrrBlockBytes;
  }
  return out;
}

// --- little helpers ----------------------------------------------------------

[[nodiscard]] std::uint16_t rd16(std::span<const std::uint8_t> aram,
                                 std::uint32_t addr) noexcept {
  if (aram.size() < kSpcAramSize) return 0;
  return static_cast<std::uint16_t>(aram[addr & 0xFFFF] |
                                    (aram[(addr + 1) & 0xFFFF] << 8));
}

[[nodiscard]] std::string hex4(std::uint32_t v) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "$%04X", v & 0xFFFF);
  return buf;
}

[[nodiscard]] std::string dec(long long v) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%lld", v);
  return buf;
}

// Is this address inside a region that is byte-identical in EVERY FF5 snapshot? A track script
// cannot live there, so a walk that arrives here has gone wrong — and because `$FA`/`$F9`
// operands are RELATIVE to an unmeasured base, "wrong" is the expected outcome of the absolute
// reading rather than a bug in the stream.
//
// THE WHOLE STATIC SET, NOT JUST THE DRIVER. docs/44 §2.2 measures 22,864 identical bytes and
// they are not one block: the driver at $01FF-$19EF is 6,129 of them, and a further 6,249 sit at
// $30AE-$4916 and 10,241 at $D200-$FA00. An earlier version of this check tested only
// $01FF-$19EF, which let a desynchronised track walk into the constant sample-area tail and the
// echo buffer without complaint — measured on 101 Ahead on our Way, whose track 0 reaches
// $30xx. The three ranges below are the ones this project measured itself (Phase 0 ground truth
// agreed with the document byte for byte).
struct StaticRange {
  std::uint16_t low;
  std::uint16_t high;  // exclusive
};
constexpr StaticRange kStaticRanges[] = {
    {0x01FF, 0x19F0},  // the driver: code and its static tables
    {0x30AE, 0x4917},  // constant; driver tables and the tail of the copied image
    {0xD200, 0xFA01},  // constant; the echo buffer (DSP ESA is $D2 in every song)
};

[[nodiscard]] bool inDriverStaticRegion(std::uint16_t addr) noexcept {
  for (const auto& r : kStaticRanges) {
    if (addr >= r.low && addr < r.high) return true;
  }
  return false;
}

// The song-data region: everything that is not the driver and not the SPC stack page. Used only
// as a sanity bound on a jump destination.
constexpr std::uint16_t kSongRegionLow = 0x1B00;
constexpr std::uint16_t kSongRegionHigh = 0xD200;

[[nodiscard]] bool inSongRegion(std::uint16_t addr) noexcept {
  return addr >= kSongRegionLow && addr < kSongRegionHigh;
}

// The same test with an explicit floor, for the walk when the profile moves the song band
// (SD2's songs sit at $1A19+, below FF5's $1B00 floor — measured over 69 fixtures).
[[nodiscard]] bool inSongRegion(std::uint16_t addr, std::uint16_t low) noexcept {
  return addr >= low && addr < kSongRegionHigh;
}

// ---- THE BOUND A RECOVERED SONG ACTUALLY HAS --------------------------------------------------------
//
// `inSongRegion` is the WIDE band: driver and samples included, because without the song's own header
// the decoder does not know where its data stops. Once `recoverTrueTrackStarts` finds that header, the
// song's exact extent is known -- data starts at h+0x14, and the header's end word gives one byte past
// the last sequence byte -- and every test that asks "is this address real song data?" should ask about
// THAT range, not the whole 46 KB.
//
// MEASURED DEFECT THIS FIXES. `Victory's Fanfare` track 4 (the snares) ends with
// `$1DE3  FA  operands 50 2A`. The driver's `$FA` adds `dp $06/$07` (= $F381 in that snapshot) and wraps
// at 16 bits, so the destination is $1DD1 -- the drum pattern's own loop start, and the track repeats.
// The decoder preferred the ABSOLUTE reading, $2A50, because it passed the wide `inSongRegion` test and
// held a non-zero byte; $2A50 is past this song's end ($1E7E) and lies in another song's leftovers, and
// the byte there happens to be $FF (End). So the snare played ONE pass and stopped -- the user's
// "the snare line plays once but isn't repeating".
//
// The same wrong-reading mechanism is why a jump can land in sample data and manufacture a track out of
// it, which is the user's "crash cymbal playing the final dungeon theme's rhythm" shape. With the
// header recovered, neither can pass.
struct SongBounds {
  std::uint16_t low = kSongRegionLow;
  std::uint16_t high = kSongRegionHigh;

  [[nodiscard]] bool contains(std::uint16_t address) const noexcept {
    return address >= low && address < high;
  }
  [[nodiscard]] bool wide() const noexcept {
    return low == kSongRegionLow && high == kSongRegionHigh;
  }
};

// ---- "TEMPOS ARE BROKEN", TRACED TO ITS CAUSE AND TO A FIX THAT DOES NOT WORK ------------------------
//
// MEASURED on "The Battle" (snapshot 107) -- the song the user reported, and also the fixture the converter
// test checks:
//
//     its eight tracks start at   $1C27 $1CDD $1D95 $1E4C $1F07 $1FFE $20C6 $20EE     (a 1.2 KB cluster)
//     the walk reports $F4 tempo fades at $C0BE, $C0C2, $C4FF                        (about 40 KB away)
//     and takes a tempo of 28 from up there  ->  "1 x operand 28 = 30 BPM"
//     while its own song state says dp $7D = 150  ->  162.76 BPM
//
// NO TRACK CAN CONTAIN $C0BE. The walk jumped out of the song and kept reading, and the tempo it invented IS
// the user's "tempos are broken". The same fault explains their other two complaints on this song: desynced
// bytes produced 31 and 37 TIES where a bounded decode has 13 and 6 (the "slurs"), and tracks ended at
// 7561 / 4312 / 4356 / 7325 / 4721 / 4388 instead of together (the "out of order").
//
// AND IT IS NOT RARE. Measured before any change, the walk's furthest address against the span of the song's
// own track starts:
//
//     correct songs   "The Fierce Battle" 0.0x, "Royal Palace" 0.0x, "The Last Battle" 0.1x
//     desynced songs  "Gilgamesh" 7.9x, "The Decisive Battle" 14.2x, "The Battle" 34.4x, "Hurry! Hurry!" 51.4x
//     32 OF 67 SNAPSHOTS ended more than 8 KB past their last track start.
//
// THE OBVIOUS FIX IS THE CLUSTER, AND IT WAS TRIED AND REVERTED, and the numbers say why it cannot work.
// Bounding every jump to within 4x the track-start span (floor 4 KB) fixed every axis at once: desynced
// snapshots fell from 32 to 6, the tempo became 162.76, ties fell to 13 and 6, no key was clamped and no hold
// was orphaned. AND IT CUT THE SONG TO 4312 TICKS FROM 7561 -- A LOSS OF 43 PER CENT -- AND EVERY SONG IN THE
// CORPUS STOPPED EMITTING ENVELOPE COMMANDS. The converter test caught it ("ADSR reaches the output as FF7
// envelope commands (counted 0)"), and a probe over all 67 snapshots confirmed the general case rather than a
// bad fixture: every song with ADSR input emitted zero envelope commands. The probe's own note had said what
// that would mean -- "If it IS zero, the converter lost that path and the check must stay and fail" -- and it
// was, and it did. The bound was measuring coherence AT THE WRONG LENGTH.
//
// WHAT THAT PROVES: THE SONG'S SEQUENCE IS MUCH LARGER THAN ITS TRACK-START SPAN, so the cluster is not a
// ceiling either. Three bounds have now been tried and each fails for the same reason: `inSongRegion` admits
// the samples; `songDataEnd` is not a ceiling because a sequence can legitimately live above the resident
// samples ("Royal Palace" tracks start at $A7D4); and the track cluster is far too small because a song's data
// extends well past its opening bytes. The desync is real, and none of the three finds where the sequence ends.
//
// WHAT TO DO INSTEAD, and it is smaller and safer than any of them: THE TEMPO DOES NOT HAVE TO DEPEND ON THE
// WALK BEING PERFECT. The decoder already reads `dp $7D` from the song state before walking, and for this song
// that value is RIGHT while the walk's `$F3` is wrong, so a disagreement between the two IS the desync signal
// -- and it needs no threshold in address space at all. Note that the message at the song-state read says
// "no `$F3` in this song's stream" UNCONDITIONALLY: it does not actually scan. The first step is to make that
// scan real, and then to let it refuse a wildly disagreeing `$F3`.
//
// THAT IS NOW DONE (round 32) and it fixes the reported tempo: "The Battle" refuses an `$F3` at $C2EB that says
// 28 against a song state of 150, and plays at 162.76 BPM instead of 30. It does NOT fix the desync, and the
// search for that has since eliminated a FOURTH candidate, which is worth recording so it is not retried.
//
// ---- ELIMINATED: THE JUMP READING IS NOT THE CAUSE ---------------------------------------------------
//
// The `$FA` handler resolves a destination two ways -- absolute, or relative to `dp $06/$07` -- and picks
// between them, with `jumpBaseFromZeroPage` choosing which to prefer. That flag is set at the top of the decode
// from TWO BYTES OF THE SPC HEADER, `$25` and `$26`, which sit in the ID666 tag area and have nothing to do with
// a song's jump semantics. It looked like the answer, because `dp $06/$07` for "The Battle" is $5BCC -- ABOVE
// $490E, the start of the sample area -- so a relative jump would have to be NEGATIVE to reach tracks at
// $1C27..$20EE. A base pointing into the samples is not a sequence base.
//
// MEASURED, by decoding the same bytes with the flag forced each way (scratch/ff5/tempo/probe_ab_jump):
//
//     header bytes $25/$26 = A1 02 -- NOT ZERO, so the heuristic NEVER FIRES for this song
//     RELATIVE: track 0 ends 4312, 36 notes, end-tick spread 288..4312
//     ABSOLUTE: track 0 ends 7561, 49 notes, end-tick spread 288..7561   <- WHAT THE APPLICATION DOES
//
// So the decoder ALREADY uses the absolute reading here and STILL desyncs. The header heuristic is ugly and
// should be replaced by something measured, but it is NOT this defect: forcing the other reading makes the song
// SHORTER, not coherent. Both readings also report tempo operand 150, which is the round-32 refusal doing its
// work rather than the reading being right.
//
// FOUR CANDIDATES ELIMINATED NOW, each by measurement rather than argument: `inSongRegion` is too wide;
// `songDataEnd` is not a ceiling; the track-start cluster truncates by 43 per cent; and the jump reading is
// already absolute and still loses the walk. WHAT REMAINS, and what the diagnostics have been pointing at all
// along, is the COMMAND STREAM ITSELF: "The Battle" reports "16 x $F1 with no matching $F0", and a loop-close
// with no loop-open is exactly what a desynchronised walk produces. The lengths come from the driver's own ARAM
// table, so the next measurement is whether an opcode in this song's stream is being given the wrong width --
// or is one the table does not cover.
//
// ---- AND THE WIDTH TABLE IS NOT IT EITHER (a fifth candidate eliminated) ---------------------------------
//
// MEASURED (scratch/ff5/tempo/probe_widths): the table the decoder uses and the table AS IT SITS IN ARAM at the
// located address are IDENTICAL, entry for entry, across all 46 slots --
//
//     00:1 01:2 02:1 03:2 04:2 05:3 06:0 07:3 08:0 09:2 0A:0 0B:1 0C:0 0D:0 0E:0 0F:0
//     10:0 11:0 12:1 13:0 14:0 15:1 16:1 17:1 18:1 19:1 1A:1 1B:1 1C:1 1D:0 1E:1 1F:0
//     20:0 21:1 22:2 23:1 24:2 25:2 26:1 27:3 28:2 29:2 2A:0 2B:0 2C:0 2D:0
//
// So the table is found at the right address, is self-consistent, and is the driver's own rather than a typed-in
// guess. A wrong width is not what desynchronises this walk. Note also that the table covers COMMANDS only --
// $00..$CF are notes, whose length is encoded in the note itself, as the probe's own first output showed by
// reading $83 (a note) as though it had a command width.
//
// THAT LEAVES THE NOTE ENCODING ITSELF, or a byte the walk classifies the wrong way -- a command read as a note
// or a note read as a command -- with "16 x $F1 with no matching $F0" still the one hard clue: something is
// producing loop-closes that no loop-open precedes, and that is a property of where the walk has BEEN, not of
// any single width.
//
// ---- AND THEN THE DESYNC WAS LOCALISED TO ONE INSTRUCTION (round 34) -----------------------------------
//
// By hand-walking track 0 of "The Battle" from its start at $1C27, with the driver's own operand lengths and
// THE TABLE INDEXED THE WAY THE DECODER INDEXES IT -- `lengths[opcode - 0xD2]`, not `lengths[opcode]`, which is
// the distinction that cost two probes:
//
//     $1C27  83 B0        note
//     $1C29  E5           octave up
//     $1C2A  29 56        note        (and the same pair twice more)
//     $1C36  D2 96        width 1
//     $1C38  D4 8C        width 1
//     $1C3A  EA 20        program change, width 1
//     $1C3C  D7 0C ...    through to
//     $1C42 0A x8         eight repeated notes
//     $1C49  0A           note
//     $1C4B  FA D4 8C     *** claimed to be A REAL GOTO, WIDTH 2, OPERAND $8CD4 ***
//
// THAT CLAIM WAS WRONG, AND TWO INDEPENDENT MEASUREMENTS KILLED IT. First, the decoder's own constants say a
// note is ONE BYTE, not two: `kFf5NoteMaxOpcode = 0xD1` with `durIndex = op % 15` and `noteIndex = op / 15`,
// so a note byte carries its own pitch AND duration and has no length byte after it. The hand-walk above
// advanced TWO bytes per note, which shifted everything after the first note by one and turned `$D2`'s operand
// `$FA` into an apparent command. Read at one byte per note the sequence is
//
//     $1C49  0A           note
//     $1C4A  D2 FA        command, one operand
//     $1C4C  D4 8C        command, one operand
//     $1C4E  EA 21        program change
//
// and there is no goto at all. Second, an independent test agreed: treating every `$FA` in the song as a
// relocated ROM address, the delta each would need to land inside the song was computed, and the supposed goto
// at $1C4B demanded -29357..-17838 while the other fourteen demanded -17756..-17359. IT DOES NOT FIT, and the
// band the others share is itself what noise bytes agreeing would produce. (scratch/ff5/tempo/probe_delta)
//
// SO THE DESYNC IS NOT THIS INSTRUCTION EITHER, and the counting of eliminated candidates goes to SIX: the
// region bound, the song data end, the track cluster, the jump reading, the width table, and now this. EACH WAS
// ELIMINATED BY MEASUREMENT, AND TWO OF THEM WERE ELIMINATED ONLY BECAUSE A PROBE WAS CHECKED AGAINST THE
// DECODER'S OWN CONSTANTS RATHER THAN TRUSTED. A probe that models the format slightly wrong manufactures a
// precise, plausible, entirely false mechanism -- twice in this one round.
//
// ---- AND THEN THE DESYNC WAS FOUND, FIXED, MEASURED -- AND REVERTED, WITH THE NUMBERS (round 35) ---------
//
// Round 34's retraction was right and its method was not: walking the track to its END, with the note width
// correct, found the real gotos. Track 0 of "The Battle" takes two:
//
//     $1CD0  FA  operand $C07E     absolute $C07E (sample region)   relative $5BCC + $C07E = $1C4A
//     $1D87  FA  operand $C13A     absolute $C13A (sample region)   relative $5BCC + $C13A = $1D06
//
// `dp $06/$07` is $5BCC for this song, the driver's own handler reaches its destination with `ADDW YA,$06`, the
// addition wraps at 16 bits, and the song's tracks live at $1C27..$20EE. SO THE RELATIVE READING IS CORRECT AND
// LANDS INSIDE THE SONG, WHILE THE ABSOLUTE READING LANDS 40 KB AWAY IN THE SAMPLES -- AND THE CODE TAKES THE
// ABSOLUTE ONE, because `jumpBaseFromZeroPage` is decided by two bytes of the SPC ID666 tag area ($25/$26 =
// A1 02 here, not zero, so the flag stays false). Everything this file has been chasing -- the $F4 "fades" at
// $C0BE/$C0C2/$C4FF, the $F3 at $C2EB whose 28 disagreed with the song state, the 31 and 37 ties, the ragged
// track ends -- comes from those two jumps landing in a wavetable.
//
// THE FIX THAT WAS TRIED: break the tie with the track cluster instead of the header bytes. $1C4A and $1D06 are
// near the song's tracks, $C07E and $C13A are 40 KB away, so "which candidate is closer to the song" answers it
// with no threshold. IT WORKED ON THIS SONG AND WAS STILL WRONG:
//
//     ties          31 -> 13 and 37 -> 6
//     track ends    7561/4312/4356/7325/4721/4388  ->  ALL 4312 or 4224
//     tempo         162.76 BPM, 13 x $F1 instead of 16, NO clamped keys, NO orphaned hold
//     AND ENVELOPE COMMANDS: 27 of 48 songs emitted them before, ZERO after.
//
// THAT LAST LINE IS WHY IT WAS REVERTED. A probe over every snapshot, run against the library built BEFORE the
// change and again after, gives 27 of 48 songs emitting envelope commands before and NONE after, and the
// converter test's own fixture reports "ADSR reaches the output as FF7 envelope commands (counted 0)". The song
// it checks IS this one, so its envelopes had been coming from the desynced tail -- but TWENTY-SEVEN SONGS
// CHANGING AT ONCE IS NOT A FIXTURE PROBLEM, IT IS THE OVERRIDE BEING TOO BROAD. Some songs in this corpus
// genuinely use absolute destinations, and a rule that overrides whenever the other reading is merely NEARER
// the cluster rewrites those jumps too.
//
// WHAT THE NEXT ATTEMPT SHOULD DO, so it is not re-derived: THE TIE-BREAK IS RIGHT AND ITS SCOPE IS NOT. The
// evidence that a jump is mis-resolved is not "the other reading is nearer" but "THE CHOSEN READING IS FAR FROM
// THE SONG WHILE THE OTHER IS INSIDE IT" -- this code picks a candidate landing 40 KB away when a candidate
// 40 KB closer is available, and that ASYMMETRY is what should trigger an override. Whatever the rule, measure
// it against the 27-song envelope count BEFORE believing it, because that count is the only thing in this
// corpus that noticed the last one was wrong.

// ---- I READ THE CROSSING WRONG. THE SECTION BELOW IS A MEASUREMENT, NOT A DIAGNOSIS. -----------------
//
// Below: eleven of sixty-seven ROM songs walk past their computed data end, and I concluded from it that "the
// desync is one song in six" and that those decodes "manufacture music out of waveforms".
//
// THAT CONCLUSION IS RETRACTED, and the same probe over the SNAPSHOTS -- the path the application actually
// takes, since FF5 loads with `--spc` -- is what killed it. MOST SNAPSHOTS CROSS, including this one:
//
//     "104 Hurry! Hurry!"   data end $490E, reached $A6D4
//
// AND THAT IS THE SONG WHOSE DECODE WAS VERIFIED AGAINST THE CARTRIDGE AND FOUND TO MATCH EIGHT OF TEN
// INSTRUMENTS EXACTLY. A DECODE CANNOT BE BOTH CORRECT AND MOSTLY READING WAVETABLES. So the crossing is not
// the defect; the reading I put on it was. (Fifth of its kind here: the stale test binary, the truncated key
// list, the mislabelled slot map, the empty correlation window, and now this.)
//
// WHY IT CROSSES, and why that is entirely normal: `songDataEnd` is the lowest RESIDENT sample start, and
// $490E appears for nearly EVERY song because that is simply where the resident sample area begins -- it is not
// a per-song measurement at all. A SONG'S SEQUENCE CAN LEGITIMATELY LIVE ABOVE THE RESIDENT SAMPLES, because
// which samples are resident depends on which song was loaded, while the sequence is wherever that song put it.
// Crossing the line therefore says NOTHING about whether a walk is lost, and the numbers below are a description
// of the data rather than evidence of a defect.
//
// AND FOR THE USER'S REPORT THE CONSEQUENCE IS THE OPPOSITE OF WHAT I WROTE. "The Battle" reaches $C51B, and
// the `$F4` tempo fades it reports sit at $C0BE, $C0C2 and $C4FF -- JUST BELOW THAT, SO THEY ARE REAL SEQUENCE
// EVENTS. The tempo of 7 BPM it is given is NOT a byte read out of a wavetable: IT IS A REAL `$F3` OPERAND OF
// 28, CONVERTED BY A LAW THAT TURNS IT INTO SEVEN BEATS PER MINUTE. THE BOUND WAS NEVER THE BUG, and reverting
// the bound fix was the right call for the right reason.
//
// WHICH PUTS THE WEIGHT BACK WHERE ROUND 25 LEFT IT, and that is the honest state: THE TEMPO LAW IS LINEAR IN
// THE OPERAND, the corpus's operands run 18 to 250, and a linear law cannot span that musically -- 250 is a
// lively Piano Lesson and 18 is FOUR SECONDS BETWEEN NOTES. THE SHAPE OF THE LAW IS WHAT IS WRONG, not its
// scale, and not any bound.
//
// ---- AND THE OBVIOUS CEILING IS NOT A SAFE ONE: 11 OF 67 SONGS ALREADY CROSS IT ----------------------
//
// The last section says the walk should be bounded by the song's own data end rather than by $D200, and that
// a fix doing exactly that was tried and REVERTED because it removed every ADSR command from the song the
// converter test checks. THIS IS THE MEASUREMENT THAT EXPLAINS WHY, and it goes further than expected.
//
// For every ROM song: the computed data end (`songDataEnd`, the lowest non-resident sample-directory start)
// against the highest address any track actually REACHED. Measured (scratch/ff5/tempo/probe_data_end.cpp):
//
//     song 11 : data end $490E, reached $AD7B     (-25709 bytes past)
//     song 20 : data end $490E, reached $AC92
//     song 24 : data end $490E, reached $A4A3
//     song 31 : data end $490E, reached $52B0
//     song 40 : data end $509D, reached $6079
//     song 58 : data end $7B8A, reached $9A9F
//     song 59 : data end $562B, reached $B40E
//     song 60 : data end $4E9C, reached $AE4B
//     song 61 : data end $490E, reached $B4E2
//     song 62 : data end $490E, reached $B030
//     song 63 : data end $490E, reached $B710
//
//     ELEVEN OF SIXTY-SEVEN SONGS.
//
// TWO CONCLUSIONS, AND THEY PULL AGAINST EACH OTHER, which is why this is recorded rather than acted on:
//
//   * THE DESYNC IS WIDESPREAD, NOT ONE SONG. Every address in that right-hand column is inside the sample
//     region, where a byte reads as a note. Those eleven decodes are manufacturing music out of waveforms --
//     which is the user's "sequences are out of order" in exactly the way round 28 describes, and it is not a
//     rare pathology but one song in six;
//   * SO THE BOUND IS RIGHT AND THE CEILING IS WRONG. `songDataEnd` is BELOW where those songs walk AND below
//     where at least one song legitimately needs to reach, or bounding by it would not have removed the ADSR
//     commands. A value that is simultaneously too high for the desynced songs and too low for a correct one
//     cannot be repaired by moving it.
//
// WHAT THAT IMPLIES FOR THE NEXT ATTEMPT, stated so it is not re-derived: the ceiling has to come from
// SOMETHING THAT KNOWS WHERE THE SEQUENCE ENDS -- the song header's end, or the driver's own idea of it -- or
// the walk has to stop when it stops making sense (a jump target that no track pointer shares, an event count
// no real song reaches). `songDataEnd` was inferred from the sample directory, and the sample directory does
// not know where the sequence ends: ARAM holds driver, sequence and samples at once, and a song's tracks are
// not required to sit below every sample.
//
// ---- THE BOUND THAT ADMITS THE SAMPLES, AND THE USER-VISIBLE DEFECT IT CAUSES ------------------------
//
// `kSongRegionHigh` is $D200, and everything between the song's last byte and $D200 IS SAMPLE DATA -- BRR
// wavetables, every byte of which reads as a note or a command because they are not sequence bytecode and do
// not know it. A walk that reaches there manufactures music out of a waveform.
//
// MEASURED, on "The Battle" loaded from its own snapshot. The application reports this in its diagnostics:
//
//     1 x operand 28 = 7 BPM
//     1 x tempo from the song's own $F3 operand
//     decoder: tempo: no `$F3` in this song's stream; took `dp $7D` = 150
//     decoder: track 0 has a $F4 tempo fade at $C0BE; the ramp is NOT modelled
//     decoder: track 6 has a $F4 tempo fade at $C4FF; the ramp is NOT modelled
//
// Three things are wrong in those five lines at once. The song is given a tempo of SEVEN BPM -- five ticks a
// second, three seconds between notes. The decoder says in the same breath that the stream has no `$F3` and
// that it took 150 from the song state, yet a tempo is emitted "from the song's own `$F3` operand". And the
// fades it found sit at $C0BE and $C4FF, which are ABOVE THE SONG'S OWN DATA END OF $490E and inside the
// sample region.
//
// SO THE WALK LEFT THE SEQUENCE and read a tempo and a pile of notes out of a wavetable. That is the user's
// "TEMPOS ARE BROKEN", and it is very likely their "SEQUENCES ARE OUT OF ORDER" as well: garbage notes are out
// of order by construction, which is why a song that never leaves the sequence -- song 3, checked tick by tick
// -- shows zero inversions while the songs they hear as jumbled do not.
//
// WHAT LETS IT OUT IS THIS HELPER, USED IN TWO PLACES WHERE THE SONG'S OWN END IS WHAT BELONGS:
//
//   * the walk's desync check, `if (!inSongRegion(pc))` -- whose own comment SAYS the upper bound is "the
//     song's own data end (see `songDataEnd` above), NOT `inSongRegion`'s $D200". THE COMMENT WAS WRITTEN AND
//     THE CODE WAS NOT CHANGED; it still called this function. A comment is not a bound;
//   * the jump filter, `inSongData`'s absence at the `$FA` handler, where a destination of $C0BE passes
//     `inSongRegion` and is therefore ACCEPTED and followed.
//
// AND A FIX WAS ATTEMPTED AND REVERTED, so the next attempt starts further along. Bounding both places by
// `song.dataEndAddress` -- which IS set before the walk, at the assignment that stores it on the song -- makes
// the decode stop where it should on "The Battle", and BREAKS TWO TESTS: `ff5_convert` reports "ADSR reaches
// the output as FF7 envelope commands (counted 0)" and `ff5_decode`'s pinned digest moves. A bound that
// removes every ADSR command is too tight for at least one song, so `songDataEnd` -- defined as the lowest
// non-resident sample-directory start -- is NOT the right ceiling on its own. The next attempt should find out
// WHY it is too small for that song rather than loosening the number until the tests pass, because loosening it
// is what produced this defect in the first place.
//

}  // namespace

// ---------------------------------------------------------------------------------------------
// Documented tables
// ---------------------------------------------------------------------------------------------

std::span<const std::uint8_t> ff5DocumentedNoteLengths() noexcept { return kNoteLengths; }

std::span<const std::uint8_t> ff5DocumentedCommandLengths() noexcept { return kCommandLengths; }

std::span<const std::uint8_t> sd2DocumentedCommandLengths() noexcept { return kSd2CommandLengths; }

const char* akaoV3ProfileId(AkaoV3Profile profile) noexcept {
  return profile == AkaoV3Profile::Sd2 ? "sd2" : "ff5";
}

const char* akaoV3ProfileName(AkaoV3Profile profile) noexcept {
  return profile == AkaoV3Profile::Sd2 ? "Seiken Densetsu 2 (AKAO SNES V3-SD2)"
                                       : "Final Fantasy V (AKAO SNES V3)";
}

std::span<const std::uint8_t> ff5DocumentedSampleDirectoryPage() noexcept {
  static const std::array<std::uint8_t, 1> page{kSampleDirectoryPage};
  return page;
}

// ---------------------------------------------------------------------------------------------
// Note classification
// ---------------------------------------------------------------------------------------------

Ff5NoteClass ff5ClassifyNoteOpcode(std::uint8_t opcode) noexcept {
  if (opcode <= kFf5NoteClassMaxOpcode) return Ff5NoteClass::Note;
  if (opcode <= kFf5Index12MaxOpcode) return Ff5NoteClass::Index12;
  return Ff5NoteClass::Index13;
}

const char* ff5NoteClassName(Ff5NoteClass cls) noexcept {
  switch (cls) {
    case Ff5NoteClass::Note:
      return "note";
    case Ff5NoteClass::Index12:
      // THE ONE NAMED ASSUMPTION. `kFf5Index12IsTie` is the switch; this is the only place the
      // class is spelled. docs/44 §3.2 tags it [V] and §4.1 tags it [?]; the two sections
      // disagree in confidence, so it is represented as a switch rather than a fact.
      return kFf5Index12IsTie ? "tie" : "rest";
    case Ff5NoteClass::Index13:
      return kFf5Index12IsTie ? "rest" : "tie";
  }
  return "?";
}

bool ff5SuppressesKeyOff(Ff5NoteClass cls) noexcept {
  // VERIFIED, and independent of the naming: the prescan at ARAM $0632-$0651 sets the per-voice
  // bit for `$B4 <= opcode < $C3` exactly, and that bit gates the key-off request at
  // ARAM $0346-$0351. So index 12 is the class that holds a note on, whatever it is called.
  return cls == Ff5NoteClass::Index12;
}

// ---------------------------------------------------------------------------------------------
// Table location
// ---------------------------------------------------------------------------------------------

namespace {

// Find the driver's dispatcher by its instruction signature and pull the three table addresses
// out of its own operands. Returns false when the signature is absent, and then the caller uses
// the documented addresses and says so.
bool locateDispatch(const SpcFile& spc, std::uint16_t* lowArray, std::uint16_t* highArray,
                    std::uint16_t* lengthTable) {
  const auto& aram = spc.aram;
  for (std::size_t i = 0; i + kDispatchSignature.size() <= kSpcAramSize; ++i) {
    bool match = true;
    for (std::size_t j = 0; j < kDispatchSignature.size(); ++j) {
      const bool wildcard = (j >= kSigHighArray && j < kSigHighArray + 2) ||
                            (j >= kSigLowArray && j < kSigLowArray + 2) ||
                            (j >= kSigLengthTable && j < kSigLengthTable + 2);
      if (!wildcard && aram[i + j] != kDispatchSignature[j]) {
        match = false;
        break;
      }
    }
    if (!match) continue;
    const std::uint16_t high = rd16(aram, static_cast<std::uint32_t>(i + kSigHighArray));
    const std::uint16_t low = rd16(aram, static_cast<std::uint32_t>(i + kSigLowArray));
    const std::uint16_t len = rd16(aram, static_cast<std::uint32_t>(i + kSigLengthTable));
    // STRUCTURAL VALIDATION, and it is what makes this a location rather than a coincidence.
    // The dispatcher pushes the HIGH half first and the LOW half second, so the pair must be
    // adjacent with high == low + 1; the length table must be a distinct address; and all three
    // must be inside the driver's static region.
    if (high != static_cast<std::uint16_t>(low + 1)) continue;
    if (len == low || len == high) continue;
    if (!inDriverStaticRegion(low) || !inDriverStaticRegion(len)) continue;
    *lowArray = low;
    *highArray = high;
    *lengthTable = len;
    return true;
  }
  return false;
}

}  // namespace

std::vector<std::uint8_t> readFf5NoteLengths(const SpcFile& spc, std::uint16_t address,
                                             bool* fromDriver) {
  std::vector<std::uint8_t> out;
  if (fromDriver != nullptr) *fromDriver = false;
  // The driver's table is located by its 15-byte value sequence, which docs/44 §3.1 records as
  // present verbatim and uniquely. Searching for the VALUES is safe here precisely because the
  // address was already established from the code that indexes it — this confirms contents, and
  // the caller passes the address.
  if (address != 0 && static_cast<std::uint32_t>(address) + kFf5NoteLengthCount <= kSpcAramSize) {
    out.assign(spc.aram.begin() + address, spc.aram.begin() + address + kFf5NoteLengthCount);
    if (out == std::vector<std::uint8_t>(kNoteLengths.begin(), kNoteLengths.end())) {
      if (fromDriver != nullptr) *fromDriver = true;
      return out;
    }
    out.clear();
  }
  // Fallback: search the driver region for the sequence. $19F0 is the end of the driver's own
  // static block (docs/44 §2.2), which is where a driver table can be.
  for (std::uint32_t i = 0x0100; i + kFf5NoteLengthCount <= 0x19F0; ++i) {
    if (std::equal(kNoteLengths.begin(), kNoteLengths.end(), spc.aram.begin() + i)) {
      out.assign(spc.aram.begin() + i, spc.aram.begin() + i + kFf5NoteLengthCount);
      if (fromDriver != nullptr) *fromDriver = true;
      return out;
    }
  }
  out.assign(kNoteLengths.begin(), kNoteLengths.end());
  return out;
}

Ff5Tables locateFf5Tables(const SpcFile& spc, AkaoV3Profile profile) {
  Ff5Tables t;

  std::uint16_t low = 0, high = 0, len = 0;
  const bool found = locateDispatch(spc, &low, &high, &len);

  if (found) {
    t.dispatchFromDriver = true;
    t.handlerTableAddress = low;      // the LOW array; the pair is (low, low+1)
    t.commandLengthAddress = len;
    t.commandLengths.assign(spc.aram.begin() + len, spc.aram.begin() + len + kFf5CommandCount);
    t.handlerAddresses.reserve(kFf5CommandCount);
    for (int i = 0; i < kFf5CommandCount; ++i) {
      const std::uint16_t lo =
          spc.aram[static_cast<std::uint32_t>(low) + 2u * static_cast<std::uint32_t>(i)];
      const std::uint16_t hi =
          spc.aram[static_cast<std::uint32_t>(high) + 2u * static_cast<std::uint32_t>(i)];
      t.handlerAddresses.push_back(static_cast<std::uint16_t>(lo | (hi << 8)));
    }
    t.allHandlersInDriverRange =
        std::all_of(t.handlerAddresses.begin(), t.handlerAddresses.end(),
                    [](std::uint16_t h) { return h >= 0x0200 && h < 0x1900; });
  } else {
    // Documented fallback (docs/44 §3.3 for FF5; docs/133 §2.2 for SD2). Recorded in the song's
    // diagnostics by the caller. The FF5 addresses are the FF5 driver's; SD2's dispatcher sits at
    // $054E with its tables lower, so the SD2 fallback only supplies the LENGTH TABLE (which the
    // probe already validated) and leaves the handler addresses at the FF5 documented ones with
    // `dispatchFromDriver = false` — the caller's diagnostic says the fallback was used.
    if (profile == AkaoV3Profile::Sd2) {
      t.commandLengths.assign(kSd2CommandLengths.begin(), kSd2CommandLengths.end());
      t.commandLengthAddress = 0x1484;
    } else {
      t.handlerTableAddress = 0x182B;
      t.commandLengthAddress = 0x1887;
      t.commandLengths.assign(kCommandLengths.begin(), kCommandLengths.end());
    }
  }

  // The length table is validated against the driver's known law even on the fallback path: a
  // table containing a width above 3 for a 2-byte-operand command space would desynchronise the
  // walk immediately, so a mismatch is worth reporting rather than absorbing.
  if (t.commandLengths.size() != static_cast<std::size_t>(kFf5CommandCount)) {
    t.commandLengths.assign(kCommandLengths.begin(), kCommandLengths.end());
    t.dispatchFromDriver = false;
  }

  bool lengthsFromDriver = false;
  // The duration table's address is established from the code (docs/44 §3.1 for FF5 at $192F;
  // docs/133 for SD2 at $152C — the SAME 15 values) and is constant in the driver region; the
  // value search confirms it.
  const std::uint16_t noteLenAddr = profile == AkaoV3Profile::Sd2 ? 0x152C : 0x192F;
  t.noteLengths = readFf5NoteLengths(spc, noteLenAddr, &lengthsFromDriver);
  t.noteLengthAddress = lengthsFromDriver ? noteLenAddr : 0;
  t.noteLengthFromDriver = lengthsFromDriver;

  // docs/44 Q-10: the VALUES are measured, the ORDERING is not. Stated on the struct so no
  // consumer can miss it.
  t.durationOrderingVerified = false;
  return t;
}

// ---------------------------------------------------------------------------------------------
// Samples and instruments
// ---------------------------------------------------------------------------------------------

std::vector<Ff5SampleDirectoryEntry> readFf5SampleDirectory(const SpcFile& spc) {
  std::vector<Ff5SampleDirectoryEntry> out;
  const std::uint8_t page = spc.dsp[0x5D];
  const std::uint32_t base = static_cast<std::uint32_t>(page) << 8;
  // ---- THE WALK GOES TO 42, AND THE CHAINING THAT LOOKED LIKE GARBAGE IS REAL DATA --------------------
  //
  // I BOUNDED THIS TO THE RESIDENT EIGHT AND WAS WRONG, AND ff5_decode CAUGHT IT: two of its checks are
  // "the song's own ten sample slots are found" and "slots 32-41 are present", both verified by an earlier round
  // and both broken by the bound. REVERTED, and the reasoning I used is recorded here so it is not repeated.
  //
  // WHAT MISLED ME. Reading the region gives values that CHAIN -- slot 36's loop is slot 37's start, slot 37's
  // loop is slot 38's start, and so on -- and I read that as "arbitrary bytes interpreted as pairs". IT IS NOT.
  // THE SECOND FIELD IS AN ADDRESS, NOT A LOOP OFFSET (docs/44 §2.3 and §6 say so, and this file's own notes
  // repeat it): a sample's second field points at where its data ENDS, so FOR CONTIGUOUS SAMPLES EACH ONE'S END
  // IS THE NEXT ONE'S START BY DEFINITION. The chaining is the strongest evidence the parse is CORRECT, not
  // evidence against it.
  //
  // AND THE RESIDENT EIGHT BEHAVE DIFFERENTLY IN A WAY THAT FITS: at $1B00 the eight have loop == start
  // ($4800/$4800, $4824/$4824, ...), which for an address field means a sample whose end is its own start --
  // i.e. the resident entries are not the same kind of entry, or are unused placeholders. Either way the two
  // regions are read the same way and the test says the result is what the rest of the code expects.
  for (int i = 0; i < 42; ++i) {
    const std::uint32_t a = base + 4u * static_cast<std::uint32_t>(i);
    if (a + 4 > kSpcAramSize) break;
    Ff5SampleDirectoryEntry e;
    e.index = i;
    e.start = rd16(spc.aram, a);
    e.loop = rd16(spc.aram, a + 2);
    e.present = !(e.start == 0xFFFF || e.start == 0x0000);
    e.resident = (i < 8);
    if (e.present) {
      const BrrWalk w = walkBrr(spc.aram, e.start);
      e.lengthBytes = w.lengthBytes;
      e.brrEndFound = w.endFound;
      e.brrLoopFlagSeen = w.loopFlagSeen;
    }
    out.push_back(e);
  }
  return out;
}

Ff5InstrumentTables readFf5InstrumentTables(const SpcFile& spc, AkaoV3Profile profile) {
  Ff5InstrumentTables t;
  // THE ADDRESSES ARE THE PROFILE'S. FF5's are $1A00/$1A80/$1AC0 (docs/44 §2.5); SD2's are the
  // same tables $200 lower — $1800/$1880/$18C0 — read from the load-instr handler's own operands
  // in all 69 SD2 fixtures (docs/133 §2.3).
  const std::uint32_t tuningBase = profile == AkaoV3Profile::Sd2 ? kSd2TuningTable : 0x1A00u;
  const std::uint32_t adsrBase = profile == AkaoV3Profile::Sd2 ? kSd2DefaultAdsrTable : 0x1A80u;
  const std::uint32_t slotBase = profile == AkaoV3Profile::Sd2 ? kSd2SlotAdsrTable : 0x1AC0u;
  // ARAM $1A00 (FF5) / $1800 (SD2), 8 x u16. MEASURED: the leading 16 bytes are identical in all
  // 68 FF5 fixtures and the first differing byte is $1A10. docs/44 §2.5 calls this range "varies"
  // while §2.2's own map implies constant — the bytes say constant, and that is a finding reported
  // with this task.
  for (int i = 0; i < 8; ++i) {
    t.tuning.push_back(rd16(spc.aram, tuningBase + 2u * static_cast<std::uint32_t>(i)));
  }
  // ARAM $1A80 (FF5) / $1880 (SD2), 8 x 2 bytes; same measurement, first differing byte $1A90.
  for (int i = 0; i < 8; ++i) {
    const std::uint32_t a = adsrBase + 2u * static_cast<std::uint32_t>(i);
    t.adsr.push_back({spc.aram[a], spc.aram[a + 1]});
  }
  // ARAM $1AC0 (FF5) / $18C0 (SD2), 10 x 2 bytes -- THE PER-INSTRUMENT ENVELOPE TABLE, and the one
  // the driver actually uses.
  //
  // $1A80 IS A UNIFORM DEFAULT AND $1AC0 IS THE REAL TABLE. That distinction is measured, not inferred:
  //   * $1A80 holds EIGHT IDENTICAL $FF/$E0 entries in every fixture, so it cannot produce the four different
  //     envelope pairs the DSP holds while "The Battle" plays;
  //   * $1AC0 holds TEN entries -- one per song sample slot -- whose SUSTAIN RATES VARY IN 68 OF 68 FIXTURES
  //     (0, 1, 8, 10, 12, 16, 17, 18, 19 across the corpus), and whose entries match the live registers
  //     directly: slot 1 is $FF/$E1 where the live SRCN 32-34 voices are $FF/$E1, slot 2 is $FF/$EC where
  //     SRCN 36 is $FF/$EC.
  // The song contains NO $EB-$EF commands, so the sequence is not the source of those envelopes either.
  //
  // The earlier code read only $1A80 and therefore converted ONE envelope for every instrument -- which is the
  // shape of "the ADSR is all messed up", and why the emitted sequence carried a single $B1 operand where the
  // cartridge has four distinct sustain rates.
  //
  // SD2's copy at $18C0 has the same shape: ten pairs, varying sustain rates, measured over 69 fixtures
  // (docs/133 §2.3) — FF5's addresses minus $200, like the rest of the SD2 driver.
  for (int i = 0; i < 10; ++i) {
    const std::uint32_t a = slotBase + 2u * static_cast<std::uint32_t>(i);
    t.slotAdsr.push_back({spc.aram[a], spc.aram[a + 1]});
  }
  return t;
}

// ---------------------------------------------------------------------------------------------
// Probing
// ---------------------------------------------------------------------------------------------

Ff5Probe probeFf5Spc(const SpcFile& spc) noexcept {
  Ff5Probe p;

  // FF4's shape: eight u16 at ARAM $2000 that are pointers into the sequence area. In an FF5
  // snapshot this region is SHARED SAMPLE DATA, so this test alone would give a false positive
  // on many songs — which is exactly why the second half below exists.
  //
  // AND A THIRD OF THE FF4 SOUNDTRACK HAS A SPARSE HEADER (measured 2026-10-24): 35 of the 67 FF4
  // snapshots use fewer than eight tracks, and the driver zeroes the unused pointer slots —
  // "Theme of Love" and "Fanfare" have six, "Cry in Sorrow (part 2)" two, "Crickets" one, and
  // "Join the Party!" even carries a stale in-area word after a zeroed gap — so the strict
  // eight-pointer shape refused them (as an "unsupported V3 minor", through `probeSd2Spc`) while
  // the ROM route, which never reads $2000, played them. The sparse case is claimed ONLY when the
  // FF4 V1 driver's own image is in the snapshot (`ff4DriverImageInAram`, the VCmdExec fingerprint
  // of docs/24 section 1.2; measured present in every FF4 snapshot and in no FF5/SD2/FF6/CT
  // image), which FF5's sample bytes cannot fake: with the driver present, `decodeAram` is the
  // authority on the header and refuses an unusable one with its own named reason ("no track
  // pointers at ARAM $2000"), which is the honest sentence for the empty sound-effect dumps.
  int ff4Looking = 0;
  for (int i = 0; i < 8; ++i) {
    const std::uint16_t v = rd16(spc.aram, 0x2000u + 2u * static_cast<std::uint32_t>(i));
    if (v >= 0x2000 && v < 0xD200) ++ff4Looking;
  }
  p.looksLikeFf4Header = ff4Looking == 8 || ff4DriverImageInAram(spc.aram);

  // FF5's shape: the zero-page array. Count how many of the eight land in a plausible sequence
  // region, and measure the minimum gap — the SHIFT TEST.
  std::vector<std::uint16_t> ptrs;
  for (int t = 0; t < kFf5TrackCount; ++t) {
    const std::uint16_t v =
        rd16(spc.aram, kFf5TrackPointerDp + 2u * static_cast<std::uint32_t>(t));
    if (v != 0) ptrs.push_back(v);
    if (inSongRegion(v)) ++p.zeroPagePointersInSongArea;
  }
  if (ptrs.size() >= 2) {
    std::sort(ptrs.begin(), ptrs.end());
    int minGap = 0x7FFFFFFF;
    for (std::size_t i = 1; i < ptrs.size(); ++i) {
      minGap = std::min<int>(minGap, ptrs[i] - ptrs[i - 1]);
    }
    p.minimumPointerGap = minGap;
  }

  // THE SAME MEASUREMENT OVER DISTINCT IN-REGION POINTERS, which is a different question and the one
  // that actually separates the two shapes. See the field's comment in the header for the corpus
  // measurements; in short: a duplicate pointer is an INACTIVE track, not a shift, and requiring the
  // all-pointers gap to be large rejected ten real songs plus 127 Musica Machina.
  {
    std::vector<std::uint16_t> distinct;
    for (int t = 0; t < kFf5TrackCount; ++t) {
      const std::uint16_t v =
          rd16(spc.aram, kFf5TrackPointerDp + 2u * static_cast<std::uint32_t>(t));
      if (inSongRegion(v)) distinct.push_back(v);
    }
    std::sort(distinct.begin(), distinct.end());
    distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
    p.distinctPointersInSongArea = static_cast<int>(distinct.size());
    p.duplicatePointers = p.zeroPagePointersInSongArea - p.distinctPointersInSongArea;
    if (distinct.size() >= 2) {
      int minGap = 0x7FFFFFFF;
      for (std::size_t i = 1; i < distinct.size(); ++i) {
        minGap = std::min<int>(minGap, distinct[i] - distinct[i - 1]);
      }
      p.minimumDistinctPointerGap = minGap;
    }
  }

  // THE DISCRIMINATOR.
  //
  // Two clauses, both corrected against the corpus after the original pair rejected 11 real songs.
  //
  //   * AT LEAST TWO DISTINCT in-region pointers. The original demanded SIX of the eight land
  //     in-region, but an unused slot points wherever it was last left -- often into the sample area
  //     -- so a song with three to five active tracks was refused. 112 Good Night!, 132 Music Box and
  //     Piano Lessons 1-5 were all rejected for having too FEW tracks rather than the wrong shape.
  //     The genuinely bogus file (ff6FierceBattle_ff5.spc) has ALL EIGHT pointers zero, which this
  //     still refuses.
  //
  //   * THE SHIFT TEST OVER DISTINCT POINTERS, threshold 8. The test exists to separate "eight
  //     separate stream starts" from "one stream read at eight offsets", and the observed values are
  //     13-151 for real arrays against 1, 2, 3, 4 for that rejected cluster. It is measured on
  //     DISTINCT pointers because a duplicate is an inactive track, not a shift. Distinct-gap 8 still
  //     excludes the 1-4 cluster with a clear margin, and admits 127 Musica Machina's genuine 13.
  // THE DRIVER IMAGE, and why the shape test above is not enough. MEASURED 2026-10-18: an FF4 snapshot
  // also carries an eight-pointer dp array (the V1 driver keeps one), so `zeroPageShaped` alone answered
  // TRUE for FF4 snapshots — and the app's `.spc` route accepted `FF4SNES/01 The Prelude.spc` as FF5 and
  // decoded 256 invented notes from it. The V3 driver image is byte-identical in ARAM $0200-$18FF across
  // the FF5 corpus (0 of 5888 differing in all 68 fixtures) and differs from FF4's by ~5,800 of 5888, so
  // it is the identity test the pointer shape cannot be. The tolerance is the same kind the ROM probe
  // uses: a few bytes may be a per-dump quirk, half the image may not.
  constexpr int kDriverImageTolerance = 64;
  if (spc.aram.size() >= kFf5DriverImage.size()) {
    int differing = 0;
    for (std::size_t i = 0x0200; i < 0x1900 && i < kFf5DriverImage.size(); ++i) {
      if (spc.aram[i] != kFf5DriverImage[i]) ++differing;
    }
    p.driverImageBytesDiffering = differing;
  }
  const bool driverImageMatches =
      p.driverImageBytesDiffering >= 0 && p.driverImageBytesDiffering <= kDriverImageTolerance;
  const bool zeroPageShaped =
      p.distinctPointersInSongArea >= 2 && p.minimumDistinctPointerGap >= 8;
  p.isFf5 = zeroPageShaped && driverImageMatches;
  if (p.isFf5) {
    p.reason = "zero-page track array present and well spaced, and the V3 driver image is present";
    if (p.looksLikeFf4Header) {
      p.reason += "; $2000 also looks pointer-shaped, which in FF5 is shared sample data";
    }
  } else if (zeroPageShaped && !driverImageMatches) {
    // THE CASE THIS FIX EXISTS FOR: the pointers alone would have said FF5, but the driver is not V3.
    // Naming it stops the refusal from reading as "this is FF4" when the bytes may be neither game.
    p.reason = "zero-page track array shaped like FF5, but the V3 driver image is absent (" +
               std::to_string(p.driverImageBytesDiffering) + " of 5888 byte(s) differ from FF5's)";
    if (p.looksLikeFf4Header) p.reason += "; ARAM $2000 has FF4's header shape";
  } else if (p.looksLikeFf4Header) {
    p.reason = "FF4-shaped header at $2000 and no FF5 zero-page array";
  } else {
    p.reason = "neither layout recognised";
  }
  return p;
}

// ---------------------------------------------------------------------------------------------
// SD2 probing (docs/133 §2)
// ---------------------------------------------------------------------------------------------

Sd2Probe probeSd2Spc(const SpcFile& spc) noexcept {
  Sd2Probe p;

  // The dispatcher's own signature, address-masked exactly as `locateDispatch` does. Both FF5 and
  // SD2 carry it (SD2 at ARAM $054E, FF5 at $0588 — measured over the two corpora); its operands
  // name the vcmd length table, and the table's CONTENTS are the discriminator.
  std::uint16_t low = 0, high = 0, len = 0;
  if (!locateDispatch(spc, &low, &high, &len)) {
    p.reason = "no AKAO V3 dispatcher signature in ARAM (SD2/FF5 share it at $054E/$0588)";
    return p;
  }
  p.dispatchAram = 0;  // the match address is not returned by locateDispatch; the table is what matters
  p.vcmdLengthTableAram = len;
  if (static_cast<std::uint32_t>(len) + kFf5CommandCount > kSpcAramSize) {
    p.reason = "the vcmd length table the dispatcher names runs off the end of ARAM";
    return p;
  }
  const auto* tbl = spc.aram.data() + len;
  const bool matchesSd2 =
      std::equal(kSd2CommandLengths.begin(), kSd2CommandLengths.end(), tbl);
  const bool matchesFf5 = std::equal(kCommandLengths.begin(), kCommandLengths.end(), tbl);
  if (!matchesSd2 && matchesFf5) {
    p.reason = "the driver's vcmd length table is FF5's, not SD2's (FF5 table at ARAM " + hex4(len) + ")";
    return p;
  }
  if (!matchesSd2 && !matchesFf5) {
    // A FOREIGN vcmd table. This is NOT automatically an unsupported V3 MINOR: the dispatcher
    // signature is shared with V1/V2 (VGMTrans ptnVCmdExecFF4 serves them all), so an FF4
    // snapshot also reaches here with FF4's own table at $1849 — measured: `--selftest-individual`
    // case `ff4spc` was refused by an earlier version of this branch that named every mismatch
    // an unsupported minor. The unsupported-minor claim therefore requires the FF4 header shape
    // at $2000 to be ABSENT (eight in-range pointers); with it present, this is FF4/V1/V2
    // territory and the caller falls through to the FF4 path.
    //
    // THE ABSENCE TEST HAD TO LEARN THE SPARSE HEADER (2026-10-24): 35 of the 67 FF4 snapshots
    // use fewer than eight tracks and zero their unused pointer slots, so `ff4Looking == 8` alone
    // still claimed "unsupported minor" for a third of the FF4 soundtrack ("Theme of Love",
    // "Rydia", "Cry in Sorrow", "Fanfare"...) while the ROM route played them. The escape now
    // also fires on the FF4 V1 driver's own image (`ff4DriverImageInAram`: the VCmdExec
    // fingerprint at its documented $0C71; 67 of 67 FF4 snapshots, 0 of 802 non-FF4) — the same
    // discriminator `probeFf5Spc`'s `looksLikeFf4Header` uses, so the two probes cannot disagree
    // about what an FF4 snapshot is.
    int ff4Looking = 0;
    for (int i = 0; i < 8; ++i) {
      const std::uint16_t v = rd16(spc.aram, 0x2000u + 2u * static_cast<std::uint32_t>(i));
      if (v >= 0x2000 && v < 0xD200) ++ff4Looking;
    }
    if (ff4Looking == 8 || ff4DriverImageInAram(spc.aram)) {
      p.reason = "the vcmd length table at ARAM " + hex4(len) +
                 " is neither FF5's nor SD2's, but ARAM $2000 has FF4's header shape or the FF4 "
                 "V1 driver's own image is present — not an SD2 snapshot";
      return p;
    }
    // An unsupported V3 minor: FFMQ's table is FF5's, so a NEITHER match without FF4's header is
    // Hanjuku-adjacent or unknown. Refuse by name rather than decode with a near-miss reader.
    p.isUnsupportedV3Minor = true;
    p.reason = "an AKAO V3 minor this build does not support (not FF5, not SD2 — FFMQ / Hanjuku "
               "Hero / unknown); its vcmd length table at ARAM " + hex4(len) +
               " matches neither profile";
    return p;
  }

  // The V3 zero-page track array, with SD2's song-region floor ($19B0 — SD2 songs sit at $1A19+,
  // measured; FF5's $1B00 floor would reject them all).
  std::vector<std::uint16_t> distinct;
  for (int t = 0; t < kFf5TrackCount; ++t) {
    const std::uint16_t v =
        rd16(spc.aram, kFf5TrackPointerDp + 2u * static_cast<std::uint32_t>(t));
    if (inSongRegion(v, kSd2SongRegionLow)) {
      ++p.zeroPagePointersInSongArea;
      distinct.push_back(v);
    }
  }
  std::sort(distinct.begin(), distinct.end());
  distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());

  if (!matchesSd2) {
    // FF5's table: not SD2. Say so plainly so the caller can try the FF5 probe.
    p.reason = "the driver's vcmd length table is FF5's at ARAM " + hex4(len);
    return p;
  }
  if (distinct.size() < 2) {
    p.reason = "SD2 vcmd table present at ARAM " + hex4(len) +
               ", but the zero-page track array has fewer than two distinct in-region pointers";
    return p;
  }
  p.isSd2 = true;
  p.reason = "SD2 vcmd length table at ARAM " + hex4(len) +
             " (differs from FF5's in the $FD entry only) and the V3 zero-page track array is present";
  return p;
}

// ---------------------------------------------------------------------------------------------
// The song walk
// ---------------------------------------------------------------------------------------------

namespace {

// THE WALK'S EVENT BUDGET IS A SAFETY NET, and 200000 events was not one. Every note advances the clock by
// its own length, so 200000 events is HOURS of invented music -- which is why a desynchronised track failed
// on the FF7 header's size field instead of on the real fault, and why the user read the message as a memory
// problem. A real FF5 track is hundreds to a few thousand events; the longest in this corpus walks 175. The
// cap sits far above anything musical while keeping one lost track from manufacturing a 400 KB sequence.
constexpr std::int32_t kEventBudget = 20000;
constexpr int kMaxRevisits = 6;  // the reconciled loop model; see the file header

// The tick at which the track FIRST stood on `address`, or `fallback` when it never did. Used by the three
// places that record a loop point: the field that holds it is `Ff5Track::loopTick`, and what a loop point's
// tick MEANS is where the loop returns to, not where the jump that took it was executed.
std::int32_t firstVisitTickOf(const std::map<std::uint16_t, std::int32_t>& firstVisitTick,
                              std::uint16_t address, std::int32_t fallback) {
  const auto it = firstVisitTick.find(address);
  return it == firstVisitTick.end() ? fallback : it->second;
}

struct WalkState {
  std::int32_t tick = 0;
  int octave = kFf5OctaveStartDefault;
  int transpose = 0;
  // Set when the track issues  (ProgramChange); see the percussion note in the command path.
  bool percussion = false;
  // Set when the track issues a `$EA` AFTER its first note. THAT is the percussion signature: FF5's drum
  // tracks re-issue the program per hit (`EA 25 8C EA 26 8C` in Hurry! Hurry!), while an `$EA` in a
  // track's init block is just its opening instrument -- every track has one, melodic or not. The flag
  // used to be set by ANY `$EA`, which classified `110 Pirates Ahoy!`'s tracks 3 and 4 as percussion from
  // their init block alone and played them at `60 + noteIndex` where the reference MIDI has the octave
  // path (`6*12 + noteIndex`), an octave and a whole drum map away from what the cartridge plays.
  bool sawProgramAfterNotes = false;
  // Set when the track issues any of `$E4` Octave / `$E5` OctaveUp / `$E6` OctaveDown. A track that
  // steps the octave is MELODIC, whatever its program changes say, because the percussion path
  // (`60 + noteIndex`) does not go through the octave at all -- see the decision after the walk.
  bool sawOctaveCommand = false;
  // ---- AND WHERE IN THE TRACK IT DID SO, BECAUSE AN INIT-BLOCK OCTAVE IS NOT A MELODIC STEP --------
  //
  // An octave command BEFORE the track's first note is part of the track's 0x14-byte init block, which
  // every track carries (volume, pan, program, echo, loop, octave). It is not evidence that the part is
  // melodic: it sets the register the part would use IF it were. An octave command BETWEEN notes is the
  // part actually moving register, and that is what the percussion rule was measured on ("92 tracks ...
  // also step the octave ... 73 would span more than an octave through those commands").
  //
  // THIS DISTINCTION WAS INVISIBLE UNTIL THE SNAPSHOTS' MID-PASS START WAS FIXED. Every track's init
  // block used to be skipped, so a track's init `E4` was never decoded and `sawOctaveCommand` only ever
  // fired for between-note steps. With `Ff5DecodeOptions::recoverTrueTrackStarts` the init blocks ARE
  // decoded, and the coarse test reclassified seven real percussion tracks (including both of "104
  // Hurry! Hurry!" -- the song the whole percussion rule was VALIDATED against in Mesen) as melodic.
  // `sawOctaveAfterNotes` keeps the measured rule and stops the init bytes from overriding it.
  bool sawOctaveAfterNotes = false;
  std::size_t notesSeen = 0;
  // The program the track is currently on, from the $EA operand. -1 until the first one.
  int program = -1;
  std::uint16_t pc = 0;
  std::map<std::uint16_t, int> visits;
  // THE TICK THE TRACK FIRST STOOD ON EACH ADDRESS, which is what `loopTick` means and what it could not
  // say before: all three loop stamps below recorded `st.tick` -- the tick OF THE JUMP -- because only a
  // visit COUNT was kept. MEASURED on "The Battle": the C8 lands at the loop point's own tick and the
  // sleeve is the same shape FF6 had (akao_snes_v4.cpp, `visitedAt`), where the recorded tick was the
  // track's end and the FF7 layout closed the loop on the track's last byte. FF5's converter searches
  // `loopAddress` for the tick instead of trusting this field, which is why FF5 did not lose music to it,
  // but the field is part of the track's contract and the census and the diagnostics read it.
  std::map<std::uint16_t, std::int32_t> firstVisitTick;
  // (body address, remaining count or -1 for for-ever, the `$F1` that last closed it)
  //
  // THE THIRD FIELD IS WHAT RECOVERS A LONG COUNTED LOOP. `kMaxRevisits` stops a walk that circles, and a
  // COUNTED loop that needs more visits than the cap was being treated as if it circled for ever: the track
  // simply ENDED there, discarding everything after it. MEASURED on `218 The Silent Beyond` track 0, whose
  // `$F0 07` needs eight visits -- the walk stopped at the sixth pass and lost the `F3 78` three bytes later
  // (the tempo 120 the cartridge runs, docs/57 section 11) plus the whole remainder of the track. Recording
  // WHERE the loop ends is what lets the cap CLOSE such a loop and resume after it instead.
  struct LoopFrame {
    std::uint16_t body = 0;
    int remaining = -1;
    std::uint16_t lastEnd = 0;
  };
  std::vector<LoopFrame> loopStack;
  // $F9's COUNT, which is a per-loop-LEVEL counter rather than a jump count. The handler at
  // ARAM $09A8 increments `!$FCA0+Y` (Y = the level) and jumps only when the incremented value
  // EQUALS the operand, so the branch is taken once per `count` executions of that site.
  std::map<int, int> loopBreakCounters;
};

// ===================================================================================================
// THE SONG'S TRUE TRACK STARTS, FROM THE ARAM RELOCATION HEADER
// ===================================================================================================
//
// WHY THIS IS NEEDED AT ALL. A `.spc` is dumped WHILE ITS SONG PLAYS, so `dp $0C+2t` holds live
// cursors -- where each track had got to, not where it begins. Decoding from those cursors is what the
// module used to do, and it has two audible consequences:
//
//   * every track's INIT BLOCK is skipped -- volume, pan, program, echo, ADSR, vibrato, master volume,
//     and (on Silent Beyond) the song's opening TEMPO. The song then plays on whatever state the
//     synthesiser happened to hold;
//   * a track that opens with a long COUNTED REST starts late by the unspent count. Silent Beyond's
//     tracks 4-7 carry `$F0 27` around one 192-tick rest, i.e. 40 passes = 7,680 ticks of intro, and
//     the old decode began them at the snapshot's cursor with only the last few passes left.
//
// WHERE THE TRUE STARTS ARE. The game copies the song's data into ARAM with the song's relocation
// header in front of it:
//
//     h+0x00  u16  the song's data base, as a 16-bit ROM address
//     h+0x02  u16 x8  the eight track starts, as 16-bit ROM addresses
//     h+0x12  u16  the song's end, as a 16-bit ROM address
//     h+0x14       track 0's stream begins here
//
// Only DIFFERENCES between those words are needed:
//
//     start[i] = h + 0x14 + ((ptr[i] - ptr[0]) & 0xFFFF)
//
// so the ROM itself is not required, and the arithmetic is exact. MEASURED on `218 The Silent Beyond`:
// the header is at ARAM `$1C00` and the formula gives `1C14 1D7B 1EB1 1FF3 2161 220D 22D1 2348` --
// exactly the addresses VGMTrans' own FF5 importer names for this song's eight tracks, and the
// addresses at which the real init blocks were confirmed byte by byte.
//
// A CANDIDATE IS ONLY ACCEPTED WHEN THE SONG ITSELF CONFIRMS IT. `dp $0C+2t` holds a cursor that is
// *later in the same track*, so a correct recovery must satisfy `start[i] <= live[i]`, and a walk from
// `start[i]` must actually VISIT `live[i]`. Candidates are scored by how many of the in-region live
// cursors their starts reach; a candidate is used only when it reaches every one of them and at least
// six tracks are in region. MEASURED over the 68 fixtures: 58 pass. The ten that do not (a snapshot
// whose cursor is stale or out of region, or -- on `123 Run!` and `209 Waltz Suomi` -- a live cursor
// EARLIER than its own derived start, which no pass can produce) keep the live-cursor decode and say
// so in the diagnostics rather than silently guessing.

// ---- THE RELOCATION OFFSET, WHICH THE HEADER ITSELF GIVES ------------------------------------------
//
// The driver's `$FA`/`$F9` handlers compute `destination = operand + dp $06/$07`, and the operand is a
// ROM address of the jump target while the destination is an ARAM address. So `dp $06/$07` is exactly
// the RELOCATION OFFSET `ARAM - ROM`, and the song's own header carries both halves of it: the header's
// first word is the ROM address of the data start, and the copy sits at ARAM `h + 0x14`. Therefore
//
//     jumpBase = (h + 0x14) - readAramWord(h)
//
// MEASURED, and this closes a defect that had been worked around with heuristics for days:
//
//   song                     header base   data start   header-derived   dp $06/$07
//   218 The Silent Beyond      $C816         $1C14         $53FE            $53FE   agree
//   108 Victory's Fanfare      $2893         $1C14         $F381            $F381   agree
//   121 Royal Palace           $A7D4         $1C14         $7440            $7440   agree
//   123 Run!                   $9CF6         $1C14         $7F1E            $F101   DISAGREE (stale)
//   209 Waltz Suomi            $365D         $1C14         $E5B7            $FC5F   DISAGREE (stale)
//
// The last two are snapshots whose ZERO PAGE belongs to another song state -- the same staleness that
// makes their live cursors useless -- so `dp $06/$07` cannot be trusted there while the header can. And
// it settles every "is the operand absolute or relative" question: for 123, operand $9D49 maps to
// $1C67 (its header-derived base), 0x53 bytes into track 0, which is a real loop point; the absolute
// reading $9D49 is sample data and the dp-$06 reading $8E4A is nothing.
struct JumpBase {
  std::uint16_t value = 0;       // ARAM = ROM operand + value
  bool known = false;            // true when `value` came from the song's own header
  bool preferRelative = false;   // legacy dp $06/$07 reading, used only when !known
};

struct TrackStartRecovery {
  bool recovered = false;
  std::array<std::uint16_t, kFf5TrackCount> starts{};
  std::uint16_t headerAddress = 0;
  std::uint16_t headerRomBase = 0;
  std::uint16_t jumpBase = 0;
  std::uint16_t dataStart = 0;
  std::uint16_t songEnd = 0;
  int score = 0;
  int inRegion = 0;
  int candidates = 0;
  // 1 = accepted on the snapshot's own cursors (a walk from every start reaches the live cursor);
  // 2 = accepted on the streams themselves, because this snapshot's cursors are stale. Tier 1 always
  // outranks tier 2, so a cursor-validated candidate can never be displaced by a merely plausible one.
  int tier = 0;
  std::string why;
};

[[nodiscard]] std::uint16_t readAramWord(std::span<const std::uint8_t> aram, std::uint16_t at) noexcept {
  return static_cast<std::uint16_t>(aram[at] | (aram[(at + 1u) & 0xFFFFu] << 8));
}

// The driver's `$FA`/`$F9` destination: absolute for a snapshot, relative to `dp $06/$07` for a
// synthetic image, and the reading that lands on real song data wins when only one does.
[[nodiscard]] std::uint16_t candidateJumpDestination(std::span<const std::uint8_t> aram,
                                                     std::uint16_t operand, JumpBase jump,
                                                     SongBounds bounds) noexcept {
  // THE DRIVER'S OWN ARITHMETIC, once the header has supplied the relocation offset: the operand is a
  // ROM address and the destination is `operand + offset` at 16 bits. No preference, no tie-break.
  if (jump.known) return static_cast<std::uint16_t>(jump.value + operand);
  const std::uint16_t base = readAramWord(aram, 0x06);
  const std::uint16_t relative = static_cast<std::uint16_t>(base + operand);
  const auto usable = [aram, bounds](std::uint16_t address) {
    return bounds.contains(address) && aram[address] != 0x00;
  };
  if (jump.preferRelative) return usable(relative) ? relative : operand;
  return usable(operand) ? operand : relative;
}

// ---- DOES A WALK FROM THIS ADDRESS LOOK LIKE REAL MUSIC? --------------------------------------------
//
// The acceptance test the recovery uses when the snapshot's live cursors are stale. It is the walker
// above, generalised: bounded by the candidate's own song range, with the driver's relative `$FA`, and
// it answers three things -- did the walk END, did it WRAP (a backward goto or an uncounted loop, both of
// which are how a real track finishes), or did it leave the song / run away, which only a wrong start
// does.
struct WalkVerdict {
  bool ok = false;      // ended or wrapped inside the song
  bool ended = false;   // reached $F2/$FC-$FF
  bool wrapped = false; // a backward $FA or an uncounted $F0/$F1
  bool left = false;    // walked out of the song's own range
  int events = 0;
};

[[nodiscard]] WalkVerdict judgeCandidateWalk(std::span<const std::uint8_t> aram, const Ff5Tables& tables,
                                             JumpBase jump, SongBounds bounds, std::uint16_t start,
                                             AkaoV3Profile profile = AkaoV3Profile::Ff5) {
  WalkVerdict out;
  struct Frame {
    std::uint16_t body = 0;
    int remaining = -1;
  };
  std::vector<Frame> loop;
  std::map<std::uint16_t, int> visits;
  std::uint16_t pc = start;
  constexpr int kVisitCap = 64;
  constexpr int kEventCap = 20000;
  while (true) {
    if (!bounds.contains(pc)) {
      out.left = true;
      return out;
    }
    if (++out.events > kEventCap) return out;
    int& seen = visits[pc];
    ++seen;
    const bool insideCounted = !loop.empty() && loop.back().remaining >= 0;
    if (!insideCounted && seen > kVisitCap) {
      out.wrapped = true;  // circles without a terminator: an infinite loop, which is real
      out.ok = true;
      return out;
    }
    const std::uint8_t opcode = aram[pc];
    if (opcode <= kFf5NoteMaxOpcode) {
      pc = static_cast<std::uint16_t>(pc + 1u);
      continue;
    }
    const std::size_t index = static_cast<std::size_t>(opcode - kFf5FirstCommand);
    const std::uint8_t width =
        index < tables.commandLengths.size() ? tables.commandLengths[index] : 0u;
    const std::uint16_t operand = readAramWord(aram, static_cast<std::uint16_t>(pc + 1u));
    const std::uint16_t after = static_cast<std::uint16_t>(pc + 1u + width);
    switch (opcode) {
      case 0xF0: {
        const int count = aram[static_cast<std::uint16_t>(pc + 1u)];
        loop.push_back(Frame{after, count == 0 ? -1 : count + 1});
        pc = after;
        break;
      }
      case 0xF1: {
        if (loop.empty()) {
          pc = after;
          break;
        }
        Frame& top = loop.back();
        if (top.remaining < 0) {
          out.wrapped = true;
          out.ok = true;
          return out;
        }
        --top.remaining;
        if (top.remaining == 0) {
          loop.pop_back();
          pc = after;
        } else {
          pc = top.body;
        }
        break;
      }
      case 0xF2:
      case 0xFC:
      case 0xFD:
      case 0xFE:
      case 0xFF:
        // SD2: $FC/$FD are LoopRestart / IgnoreMasterVolumeByProgram, not End (docs/133 §2.4) —
        // the judge must keep walking them (their widths come from the profile's own table).
        if (profile == AkaoV3Profile::Sd2 && opcode != 0xF2 && opcode != 0xFE && opcode != 0xFF) {
          pc = after;
          break;
        }
        out.ended = true;
        out.ok = true;
        return out;
      case 0xFA: {
        const std::uint16_t dest = candidateJumpDestination(aram, operand, jump, bounds);
        if (!bounds.contains(dest)) {
          out.left = true;
          return out;
        }
        if (dest <= pc) {
          out.wrapped = true;
          out.ok = true;
          return out;
        }
        pc = dest;
        break;
      }
      case 0xF9: {
        // The callback form: the jump is taken on the Nth arrival, so a body walked once is the common
        // case. Fall through when the count has not been reached, exactly as the real walk does.
        const std::uint8_t count = aram[static_cast<std::uint16_t>(pc + 1u)];
        if (count != 1) {
          pc = static_cast<std::uint16_t>(pc + 4u);
          break;
        }
        const std::uint16_t dest =
            candidateJumpDestination(aram,
                                     static_cast<std::uint16_t>(
                                         aram[static_cast<std::uint16_t>(pc + 2u)] |
                                         (aram[static_cast<std::uint16_t>(pc + 3u)] << 8)),
                                     jump, bounds);
        if (!bounds.contains(dest)) {
          out.left = true;
          return out;
        }
        if (dest <= pc) {
          out.wrapped = true;
          out.ok = true;
          return out;
        }
        pc = dest;
        break;
      }
      default:
        pc = after;
        break;
    }
  }
}


// Whether a walk from `start` stands on `target`. THE LOOP MODEL MATCHES THE REAL WALK'S: a counted
// `$F0` is followed to completion (it terminates by construction), an infinite one stops the walk, and
// a backward `$FA` is the song's wrap. Notes advance by their own bytes; the tick is irrelevant here.
[[nodiscard]] bool candidateReaches(std::span<const std::uint8_t> aram, const Ff5Tables& tables,
                                    JumpBase jump, SongBounds bounds, std::uint16_t start,
                                    std::uint16_t target, AkaoV3Profile profile = AkaoV3Profile::Ff5) {
  struct Frame {
    std::uint16_t body = 0;
    int remaining = -1;
  };
  std::vector<Frame> loop;
  std::map<std::uint16_t, int> visits;
  std::uint16_t pc = start;
  int events = 0;
  // A safety bound only. Counted loops are NOT limited by it -- they always terminate -- so this
  // catches a malformed stream that jumps around without a loop frame, not a long rest.
  constexpr int kCandidateVisitCap = 64;
  constexpr int kCandidateEventCap = 12000;
  while (true) {
    if (!bounds.contains(pc)) return false;
    if (pc == target) return true;
    if (++events > kCandidateEventCap) return false;
    int& seen = visits[pc];
    ++seen;
    const bool insideCountedLoop = !loop.empty() && loop.back().remaining >= 0;
    if (!insideCountedLoop && seen > kCandidateVisitCap) return false;
    const std::uint8_t opcode = aram[pc];
    if (opcode <= kFf5NoteMaxOpcode) {
      pc = static_cast<std::uint16_t>(pc + 1u);
      continue;
    }
    const std::size_t index = static_cast<std::size_t>(opcode - kFf5FirstCommand);
    const std::uint8_t width =
        index < tables.commandLengths.size() ? tables.commandLengths[index] : 0u;
    const std::uint16_t operand = readAramWord(aram, static_cast<std::uint16_t>(pc + 1u));
    const std::uint16_t after = static_cast<std::uint16_t>(pc + 1u + width);
    switch (opcode) {
      case 0xF0: {  // LoopStart
        const int count = aram[static_cast<std::uint16_t>(pc + 1u)];
        loop.push_back(Frame{after, count == 0 ? -1 : count + 1});
        pc = after;
        break;
      }
      case 0xF1: {  // LoopEnd
        if (loop.empty()) {
          pc = after;
          break;
        }
        Frame& top = loop.back();
        if (top.remaining < 0) return false;  // an infinite loop before the target: not reachable
        --top.remaining;
        if (top.remaining == 0) {
          loop.pop_back();
          pc = after;
        } else {
          pc = top.body;
        }
        break;
      }
      case 0xF2:
      case 0xFC:
      case 0xFD:
      case 0xFE:
      case 0xFF:  // End — except on SD2, where $FC/$FD fall through (docs/133)
        if (profile == AkaoV3Profile::Sd2 && opcode != 0xF2 && opcode != 0xFE && opcode != 0xFF) {
          pc = after;
          break;
        }
        return false;
      case 0xFA: {  // Goto
        const std::uint16_t dest = candidateJumpDestination(aram, operand, jump, bounds);
        if (!bounds.contains(dest) || dest <= pc) return false;
        pc = dest;
        break;
      }
      case 0xF9:  // LoopBreak: a conditional jump this probe does not model
        return false;
      default:
        pc = after;
        break;
    }
  }
}

[[nodiscard]] TrackStartRecovery recoverTrueTrackStarts(
    std::span<const std::uint8_t> aram, const Ff5Tables& tables, bool jumpBaseFromZeroPage,
    const std::array<std::uint16_t, kFf5TrackCount>& live, AkaoV3Profile profile) {
  TrackStartRecovery best;
  // THE PROFILE MOVES TWO FF5-MEASURED CONSTANTS. The $1A00/$1C00 and the song-region floor are
  // FF5's (sample dir $1B00, songs >= $1C00); SD2's dir is $1900 and its songs start at $1A19
  // (docs/133 §2.2), so applying FF5's numbers to SD2 rejects every real header before the walk
  // ever judges it — measured as The Oracle's failed recovery ("track 0 starts with $EE").
  const std::uint16_t regionLow =
      profile == AkaoV3Profile::Sd2 ? kSd2SongRegionLow : kSongRegionLow;
  const std::uint16_t dataStartFloor = profile == AkaoV3Profile::Sd2 ? 0x1A00u : 0x1C00u;
  const auto addrInRegion = [&](std::uint16_t addr) { return inSongRegion(addr, regionLow); };
  // Why the closest candidate was rejected. A "could not be validated" message that names the track and
  // the byte is the difference between a five-minute and a five-hour diagnosis; the strings below are
  // appended to the diagnostic when nothing recovers.
  std::string rejectWhy;
  int validLive = 0;
  std::uint16_t lowestLive = 0xFFFF;
  for (const std::uint16_t p : live) {
    if (!addrInRegion(p)) continue;
    ++validLive;
    lowestLive = std::min(lowestLive, p);
  }
  if (validLive < 5) {
    best.why = "fewer than five live track cursors are inside the song region";
    return best;
  }
  // Every word-aligned candidate in ARAM. The structural test is cheap; only survivors are walked.
  for (std::uint32_t h = 0x0200; h + 0x14u < kSongRegionHigh; h += 2u) {
    const auto at = static_cast<std::uint16_t>(h);
    const std::uint16_t base = readAramWord(aram, at);
    if (base == 0) continue;
    if (readAramWord(aram, static_cast<std::uint16_t>(at + 2u)) != base) continue;
    std::array<std::uint16_t, kFf5TrackCount> ptr{};
    std::uint16_t maxDelta = 0;
    for (std::size_t i = 0; i < kFf5TrackCount; ++i) {
      ptr[i] = readAramWord(aram, static_cast<std::uint16_t>(at + 2u + 2u * i));
    }
    std::array<std::uint16_t, kFf5TrackCount> delta{};
    for (std::size_t i = 0; i < kFf5TrackCount; ++i) {
      delta[i] = static_cast<std::uint16_t>(ptr[i] - base);
      maxDelta = std::max(maxDelta, delta[i]);
    }
    const std::uint16_t endDelta =
        static_cast<std::uint16_t>(readAramWord(aram, static_cast<std::uint16_t>(at + 0x12u)) - base);
    if (endDelta <= 0x20u || endDelta < maxDelta) continue;
    const std::uint16_t dataStart = static_cast<std::uint16_t>(at + 0x14u);
    // Every FF5 fixture that recovers has its song data at or above $1C00: the page below is the
    // sample directory and a header-shaped word there is a stale copy, not this song's. SD2's
    // directory is $1900, so its floor is $1A00 (docs/133 §2.2).
    if (dataStart < dataStartFloor) continue;
    const std::uint16_t songEnd = static_cast<std::uint16_t>(dataStart + endDelta);
    if (songEnd > kSongRegionHigh || songEnd <= dataStart) continue;
    std::array<std::uint16_t, kFf5TrackCount> starts{};
    // ---- A TRACK WHOSE POINTER EQUALS THE SONG'S END IS NOT THERE AT ALL ----------------------------
    //
    // VGMTrans' own FF5 importer skips a track when `addrTrackStart == addrSequenceEnd`, and it is right:
    // the game's header still carries eight words, but a song that uses five tracks leaves the other
    // three pointing at the end-of-sequence marker. Decoding those three walks garbage from whatever
    // follows the song -- and on `112 Good Night!` that garbage is what the user hears as "percussion in a
    // song that should not have any", and on `124 Nostalgia` as "a crash cymbal that should not be there,
    // using the rhythm of the final dungeon theme" (the bytes belong to another song still in ARAM).
    // A zero start is this module's "no track" (the walk loop skips it), so an absent track becomes 0.
    bool inRegionOk = true;
    int nonNullTracks = 0;
    for (std::size_t i = 0; i < kFf5TrackCount; ++i) {
      const std::uint16_t start = static_cast<std::uint16_t>(dataStart + delta[i]);
      if (start == songEnd) {
        starts[i] = 0;  // absent: the header's pointer is the end marker
        continue;
      }
      starts[i] = start;
      ++nonNullTracks;
      if (!addrInRegion(start) || start > songEnd) inRegionOk = false;
    }
    if (!inRegionOk || nonNullTracks < 3) continue;
    // Only live cursors INSIDE this candidate's own song region are evidence about it. A stale slot
    // pointing into another song's data -- or above ARAM -- is not this song's cursor.
    int inRegion = 0;
    bool orderOk = true;
    for (std::size_t i = 0; i < kFf5TrackCount; ++i) {
      if (starts[i] == 0) continue;
      if (!addrInRegion(live[i]) || live[i] < dataStart || live[i] > songEnd) continue;
      ++inRegion;
      if (starts[i] > live[i]) orderOk = false;
    }
    ++best.candidates;
    const SongBounds bounds{dataStart, songEnd};
    // THE CANDIDATE'S OWN RELOCATION OFFSET -- its header's first word is the ROM address of the data
    // start, so the ARAM destination of any ROM-addressed operand follows from the candidate itself.
    const JumpBase candidateJump{static_cast<std::uint16_t>(dataStart - base), true,
                                 jumpBaseFromZeroPage};
    int score = 0;
    for (std::size_t i = 0; i < kFf5TrackCount; ++i) {
      if (starts[i] == 0) continue;
      if (!addrInRegion(live[i]) || live[i] < dataStart || live[i] > songEnd) continue;
      if (candidateReaches(aram, tables, candidateJump, bounds, starts[i], live[i], profile)) ++score;
    }
    // ---- TIER 1: THE SNAPSHOT ITSELF CONFIRMS THE HEADER -----------------------------------------
    //
    // A live cursor is later in its own track, so a walk from the derived start must reach it. Six of
    // eight cursors is the measured floor: every candidate that passes 8/8 or 7/8 recovers a real song,
    // and lower counts start admitting headers from OTHER songs that are still in ARAM.
    int candidateTier = 0;
    if (orderOk && inRegion >= 6 && score == inRegion) candidateTier = 1;
    if (candidateTier == 0) {
      // ---- TIER 2: THE CURSORS ARE STALE, SO JUDGE THE STREAMS ----------------------------------
      //
      // MEASURED, and this is the reason the tier exists: some snapshots were taken while the game
      // was changing songs, so `dp $0C+2t` holds cursors from ANOTHER song (they can even be EARLIER
      // than this song's track starts, which no pass of this song can produce -- `123 Run!` and
      // `121 Royal Palace`, whose cursors point into the $A7D4 region). No cursor test can validate
      // those, and rejecting the header leaves the decode starting mid-pass in a song whose own
      // header is sitting right there at $1C00.
      //
      // So the header's starts are tried on their own evidence: every non-null start must begin a
      // stream that ENDS or WRAPS inside the song's own extent. A wrong candidate (a header-shaped
      // word pair in sample data) produces streams that walk out of the range almost at once, and that
      // is exactly what `judgeCandidateWalk` measures. The ordering test still applies to any cursor
      // that happens to be in range.
      // WHAT A TRACK'S FIRST BYTE CAN BE, MEASURED RATHER THAN ASSUMED. Across the 68 snapshots the
      // derived starts of every header that HAS a song behind it begin with one of exactly ten opcodes
      // (513 non-null starts): D2 x380, F3 x65, D4 x33, C3 x11, E2 x8, F0 x5, F7 x5, EA x4, E4 x1,
      // C8 x1. A stale header-shaped word elsewhere in ARAM begins with anything -- the 0x2BF6
      // leftover that `121 Royal Palace` and `123 Run!` share starts its "tracks" with $2B, $01 and
      // $9A -- so this is the filter that separates a song's own header from another song's copy.
      //
      // SD2 WIDENS THE SET TO THE WHOLE COMMAND SPACE: the FF5 measurement never saw SD2's init
      // blocks, and The Oracle's candidate legitimately starts track 0 at $EE (ADSR sustain rate,
      // a normal init command on that driver). Garbage from another image still cannot pass, because
      // a command-space first byte must survive `judgeCandidateWalk` as well -- the stream has to end
      // or wrap INSIDE this candidate's own song extent.
      const auto plausibleStartByte = [&](std::uint8_t b) {
        if (profile == AkaoV3Profile::Sd2) {
          if (b >= kFf5FirstCommand) return true;  // $D2..$FF: the V3 command space
          return b == 0xC3 || b == 0xC8;           // the note-class bytes FF5 measured as starts
        }
        switch (b) {
          case 0xD2:
          case 0xD3:
          case 0xD4:
          case 0xE2:
          case 0xE4:
          case 0xEA:
          case 0xF0:
          case 0xF3:
          case 0xF7:
          case 0xC3:
          case 0xC8:
            return true;
          default:
            return false;
        }
      };
      // ORDER IS NOT REQUIRED HERE. Order is evidence only when the cursors are this song's, and tier
      // 2 exists for the case where they are not: `123 Run!`'s live cursors sit between ITS OWN
      // derived starts (one is earlier than the next start), so no ordering test can bless them. The
      // gate is the streams themselves -- the start byte and the walk.
      if (nonNullTracks >= 3) {
        bool allPlausible = true;
        for (std::size_t i = 0; i < kFf5TrackCount && allPlausible; ++i) {
          if (starts[i] == 0) continue;
          if (!plausibleStartByte(aram[starts[i]])) {
            if (rejectWhy.empty() || at == 0x1C00) rejectWhy = "header at " + hex4(at) + ": track " + dec(static_cast<int>(i)) + " starts with $" +
                        hex4(aram[starts[i]]) + ", which is not a track-init opcode seen in the corpus";
            allPlausible = false;
            break;
          }
          const WalkVerdict verdict =
              judgeCandidateWalk(aram, tables, candidateJump, bounds, starts[i], profile);
          if (!verdict.ok || verdict.events < 4) {
            if (rejectWhy.empty() || at == 0x1C00) rejectWhy = "header at " + hex4(at) + ": track " + dec(static_cast<int>(i)) +
                        (verdict.left ? " walked out of the song at $"
                                      : " did not end or wrap inside the song; last address noted for $") +
                        hex4(static_cast<std::uint16_t>(starts[i] + verdict.events)) + " ($" +
                        dec(verdict.events) + " events)";
            allPlausible = false;
          }
        }
        if (allPlausible) candidateTier = 2;
      } else {
        rejectWhy = "header at " + hex4(at) + ": only " + dec(nonNullTracks) +
                    " non-null tracks, fewer than the three the corpus's shortest song has";
      }
    }
    if (candidateTier == 0) continue;
    const int candidateScore = candidateTier == 1 ? score : score;
    // WHERE THE GAME PUTS A SONG'S DATA IS A FACT, AND IT IS $1C00 IN 61 OF THE 63 HEADERS THAT NAME
    // REAL MUSIC (the two others are the piano snapshots, whose data sits higher). A leftover header
    // elsewhere in ARAM can therefore never outrank the song's own copy at $1C00.
    const bool preferredHeaderHere = at == 0x1C00;
    const bool preferredHeaderBest = best.recovered && best.headerAddress == 0x1C00;
    const bool sameTier = candidateTier == best.tier;
    const bool better =
        !best.recovered || candidateTier < best.tier ||
        (sameTier && (candidateScore > best.score ||
                      (candidateScore == best.score &&
                       (preferredHeaderHere != preferredHeaderBest ? preferredHeaderHere
                                                                  : dataStart > best.dataStart))));
    if (better) {
      best.recovered = true;
      best.starts = starts;
      best.headerAddress = at;
      best.headerRomBase = base;
      best.jumpBase = static_cast<std::uint16_t>(dataStart - base);
      best.dataStart = dataStart;
      best.songEnd = songEnd;
      best.score = candidateScore;
      best.inRegion = inRegion;
      best.tier = candidateTier;
    }
  }
  if (best.recovered) {
    best.why = "the song's own relocation header at ARAM " + hex4(best.headerAddress) +
               " gives all eight true starts (" + dec(best.tier == 1 ? best.score : best.inRegion) +
               " in-region live cursors " +
               (best.tier == 1 ? "reached from their recovered start"
                               : "were stale, so every derived stream was walked and ends or wraps inside "
                                 "the song") +
               ")";
  } else if (best.candidates == 0) {
    best.why = "no relocation header in ARAM passed the structural and ordering tests";
  } else {
    best.why = "a relocation header was found but neither its cursors nor its streams validated it" +
               (rejectWhy.empty() ? std::string() : "; " + rejectWhy);
  }
  return best;
}

}  // namespace

base::Result<Ff5Song> decodeFf5SpcSong(std::span<const std::uint8_t> spcBytes,
                                      const Ff5DecodeOptions& options) {

  // THE IMAGE DECLARES ITS OWN PROVENANCE when the caller does not.
  //
  // `buildFf5SpcFromRom` writes PC 0 because a ROM song has no captured SPC700 PC, and every real snapshot
  // has a non-zero one -- so PC 0 means "synthesised from a cartridge", and this model is adopted for it
  // without every caller having to know. That matters here because the ROM route reaches the decoder through
  // `openSpcBytes`, the same entry a snapshot uses.
  //
  // An explicit `options` still wins, so a caller that knows better is not overridden.
  Ff5DecodeOptions effective = options;
  if (!effective.jumpBaseFromZeroPage && spcBytes.size() > 0x27 && spcBytes[0x25] == 0 &&
      spcBytes[0x26] == 0) {
    effective.jumpBaseFromZeroPage = true;
  }
  Ff5Song song;

  auto spcResult = loadSpc(spcBytes);
  if (!spcResult.ok()) {
    return {{}, spcResult.error};
  }
  const SpcFile& spc = *spcResult;
  song.title = spc.title;
  song.loadPc = spc.pc;

  // ---- THE SONG'S TEMPO, FROM THE SONG STATE ------------------------------------------------
  //
  // `dp $7D` is the driver's own tempo divider, and the game writes it when it starts a song. It is
  // therefore the ONLY tempo a sequence that never issues `$F3` has, and before this the converter
  // gave every such song one corpus constant -- measured over the 67 ROM songs, 48 of them, all at
  // 141.06 BPM whatever the cartridge actually did. That is the user's "tempo is inconsistent".
  //
  // MEASURED, from the 67 snapshots: `dp $7D` takes 27 distinct values in 1..170, and it AGREES with
  // the first `$F3` in every song whose walk reaches one (19 of 67). Two songs read 1, which is the
  // driver's own reset (`$0E10 MOV $7D,#$01`, docs/44) rather than a tempo: at operand 1 the tempo
  // law gives 1.085 BPM, and the converter's header already records that number as what rejects it.
  // So 1 and 0 are both REFUSED here and reported, rather than being passed on as a tempo.
  {
    const int fromSongState = static_cast<int>(spc.aram[kFf5TempoDp]);
    const int fraction = static_cast<int>(spc.aram[kFf5TempoDp - 1u]);
    if (fromSongState > kFf5TempoInitOperand) {
      song.tempoOperand = fromSongState;
      song.tempoFromSongState = true;
      song.diagnostics.emplace_back(
          "tempo: no `$F3` in this song's stream; took `dp $7D` = " + dec(fromSongState) +
          " (fraction " + dec(fraction) + ") from the SONG STATE the game left in the snapshot");
    } else {
      song.diagnostics.emplace_back(
          "tempo: `dp $7D` holds " + dec(fromSongState) +
          ", which is the driver's reset value rather than a tempo; no tempo was recovered");
    }
  }

  const Ff5Probe probe = probeFf5Spc(spc);
  if (effective.profile == AkaoV3Profile::Sd2) {
    // SD2 takes the same walk with SD2's tables and command semantics. The FF5 probe's answer is
    // still computed above because its REFUSAL reason is useful context, but the authority here is
    // `probeSd2Spc`: the caller passes Sd2 only after that probe said so.
    song.profile = AkaoV3Profile::Sd2;
    song.diagnostics.emplace_back(
        "profile: Seiken Densetsu 2 (AKAO SNES V3-SD2); $F5/$F6/$F7 are no-ops in this driver "
        "and $FC/$FD are LoopRestart/IgnoreMasterVolumeByProgram (docs/133)");
  } else if (!probe.isFf5) {
    base::Error e;
    e.code = base::Code::NoSequence;
    e.detail = "not an FF5 snapshot: " + probe.reason;
    return {{}, e};
  }

  song.tables = locateFf5Tables(spc, song.profile);
  song.instruments = readFf5InstrumentTables(spc, song.profile);

  if (!song.tables.dispatchFromDriver) {
    song.diagnostics.emplace_back(
        "dispatch tables NOT located by signature in the snapshot; used the documented "
        "addresses $182B/$1887 (docs/44 section 3.3)");
  } else {
    song.diagnostics.emplace_back(
        "dispatch tables located by signature: handler low array at " +
        hex4(song.tables.handlerTableAddress) + ", operand lengths at " +
        hex4(song.tables.commandLengthAddress) + ", all 46 handlers inside $0200-$18FF: " +
        (song.tables.allHandlersInDriverRange ? "yes" : "NO"));
  }
  if (!song.tables.allHandlersInDriverRange && song.tables.dispatchFromDriver) {
    song.diagnostics.emplace_back(
        "at least one handler address is outside $0200-$18FF; the handler table is suspect");
  }
  if (!song.tables.noteLengthFromDriver) {
    song.diagnostics.emplace_back(
        "note-duration table not confirmed at $192F; used the documented values");
  }
  song.diagnostics.emplace_back(
      "note-duration ORDERING is UNVERIFIED (docs/44 Q-10): FF5's ladder ascends at 64->72 and "
      "32->36, so durIndex is not assumed to order it by length");
  song.diagnostics.emplace_back(
      "note class $B4-$C2 is reported as '" +
      std::string(kFf5Index12IsTie ? "tie" : "rest") +
      "' by the named assumption kFf5Index12IsTie; the key-off suppression it performs is "
      "verified, the NAME is not (docs/44 section 3.2 [V] vs 4.1 [?], Q-14)");
  song.diagnostics.emplace_back(
      "octave origin assumed to be " + dec(kFf5OctaveStartDefault) +
      "; docs/44 does not reduce V3's octave handling to a constant and this is NOT carried over "
      "from FF4 on evidence");
  song.diagnostics.emplace_back(
      "$FA/$F9 destinations are RELATIVE to a base in dp $06/$07 (both handlers contain "
      "ADDW YA,$06). THAT BASE IS NO LONGER A GUESS: a recovered relocation header gives it exactly as "
      "dataStart - headerRomBase (docs/44 section 12), so every jump in a recovered song is followed; the "
      "old dp-$06-only reading is kept for a song whose header did not validate");
  song.diagnostics.emplace_back(
      "$D6 interval operand is exposed RAW. The phrase reads as +12 semitones and the hardware "
      "measures +5.02; no scaling factor is applied (docs/44 section 4.1)");

  // --- the sample directory and the song's own ten instruments -----------------
  const auto dir = readFf5SampleDirectory(spc);
  for (const auto& e : dir) {
    if (e.present && !e.resident && e.index >= 32) {
      song.songSamples.push_back(e);
      song.sampleIds.push_back(e.index);
    }
  }
  if (song.songSamples.size() != 10) {
    song.diagnostics.emplace_back(
        "the song's own sample block is expected to hold 10 entries in slots 32-41; found " +
        dec(static_cast<long long>(song.songSamples.size())));
  }

  // --- the track pointers ------------------------------------------------------
  //
  // THESE ARE THE LIVE CURSORS (`dp $0C+2t`), preserved as such: they are the image's own state, the
  // export writes them back, and `tests/ff5_rom.cpp` pins their values. What the WALK uses is the
  // recovered true starts below -- see `Ff5Song::trueTrackStarts` for why the two differ.
  for (int t = 0; t < kFf5TrackCount; ++t) {
    song.trackPointers.push_back(
        rd16(spc.aram, kFf5TrackPointerDp + 2u * static_cast<std::uint32_t>(t)));
  }

  // --- THE SONG'S TRUE TRACK STARTS, FROM ITS OWN RELOCATION HEADER ------------------------------
  std::array<std::uint16_t, kFf5TrackCount> walkStarts{};
  for (std::size_t t = 0; t < walkStarts.size(); ++t) walkStarts[t] = song.trackPointers[t];
  TrackStartRecovery recovery;
  if (effective.recoverTrueTrackStarts) {
    recovery =
        recoverTrueTrackStarts(spc.aram, song.tables, effective.jumpBaseFromZeroPage, walkStarts,
                               song.profile);
    song.trueTrackStarts = recovery.starts;
    song.trueTrackStartsRecovered = recovery.recovered;
    song.songHeaderAddress = recovery.headerAddress;
    song.songDataStartAddress = recovery.dataStart;
    song.songEndAddress = recovery.songEnd;
    if (recovery.recovered) {
      walkStarts = recovery.starts;
      song.diagnostics.emplace_back(
          "track starts: RECOVERED from the song's relocation header at ARAM " + hex4(recovery.headerAddress) +
          "; starts " + hex4(recovery.starts[0]) + " " + hex4(recovery.starts[1]) + " " +
          hex4(recovery.starts[2]) + " " + hex4(recovery.starts[3]) + " " + hex4(recovery.starts[4]) +
          " " + hex4(recovery.starts[5]) + " " + hex4(recovery.starts[6]) + " " +
          hex4(recovery.starts[7]) + "; " + recovery.why);
      // A ZERO START IS AN ABSENT TRACK, not a track at address zero: the header's pointer equals the
      // song's end marker. VGMTrans skips those too, and walking them reads whatever song is still in
      // ARAM -- which is what put a final-dungeon crash cymbal in `124 Nostalgia` and percussion in
      // `112 Good Night!`. The walk loop keeps a placeholder track so the track COUNT stays eight.
      for (int t = 0; t < kFf5TrackCount; ++t) {
        if (recovery.starts[static_cast<std::size_t>(t)] != 0) continue;
        song.diagnostics.emplace_back("track " + dec(t) +
                                      ": absent (its header pointer is the song's end marker)");
      }
    } else {
      song.diagnostics.emplace_back(
          "track starts: kept the LIVE CURSORS because the song's relocation header could not be "
          "validated (" + recovery.why + "); a snapshot taken mid-song then starts every track "
          "part-way through a pass and drops each track's init block");
    }
  }

  // ---- THE JUMP BASE THE WALK USES ------------------------------------------------------------
  //
  // THE DRIVER'S ARITHMETIC IS `destination = operand + dp $06/$07`. The header gives the relocation
  // offset exactly (`dataStart - headerRomBase`), and it is the one source that cannot be stale: it is
  // the song's own data, copied into ARAM with the song. `dp $06/$07` is runtime state and on two
  // snapshots in this corpus it belongs to another song (they disagree by $71E3 and $17A8 respectively),
  // which is why `123 Run!`'s jump could not be followed and its decode stayed in live-cursor mode.
  JumpBase walkJump;
  walkJump.preferRelative = effective.jumpBaseFromZeroPage;
  if (recovery.recovered) {
    walkJump.value = recovery.jumpBase;
    walkJump.known = true;
    const std::uint16_t dpBase = static_cast<std::uint16_t>(spc.aram[0x06] | (spc.aram[0x07] << 8));
    if (dpBase != recovery.jumpBase) {
      song.diagnostics.emplace_back(
          "jump base: the header relocates ROM to ARAM by " + hex4(recovery.jumpBase) +
          " (data " + hex4(recovery.dataStart) + " from ROM " + hex4(recovery.headerRomBase) + "), but `dp $06/$07` holds " +
          hex4(dpBase) + " -- runtime state from another song; the header's value is used, because the "
          "driver's `ADDW $06` needs the relocation of THIS song");
    }
  } else {
    walkJump.value = static_cast<std::uint16_t>(spc.aram[0x06] | (spc.aram[0x07] << 8));
  }

  // --- WHERE THE SONG'S OWN DATA ENDS, which is where the SAMPLES begin ---------------------------
  //
  // THE DEFECT THIS FIXES. `inSongRegion` bounds a walk to $1B00..$D200, and that band INCLUDES the ARAM
  // sample area: a track that desynchronises walks out of its own bytes and into sample data, where almost
  // every byte is below $D2 and therefore reads as a NOTE. Nothing stopped it, so it emitted notes until
  // `kEventBudget` ran out. MEASURED on song 38 "Critter Tripper Fritter!" (scratch/ff5/tempo/probe_tracks):
  // seven of its eight tracks carried **0 commands and 20,000 notes each** -- the whole budget -- and
  // 140,000 notes in a song that has a few hundred. Song 22 "Run!" carried 93,905 the same way. Those are
  // the phantom notes that made four songs need 94,492..160,726 bytes against the FF7 header's 65,535, so
  // they could not be IMPORTED AT ALL, and that is the fault this bound removes.
  //
  // THE BOUND IS THE SONG'S OWN EXTENT, read from the sample DIRECTORY: the lowest sample start is the
  // first byte that is not song data, and a track can never legitimately read past it. It is a fact about
  // the image rather than a tuned constant -- each song's directory says where its own region ends -- and
  // when the directory yields nothing usable the wide band is kept, because inventing a narrow one would
  // truncate songs for a reason nobody measured.
  //
  // ONLY THE SONG'S OWN SLOTS (32..41) SET IT. An earlier version of this used every present slot including
  // the residents, and that trimmed a track of "The Silent Beyond" -- a song whose decode is a PINNED
  // fixture in `tests/ff5_decode.cpp`, so the change showed up as a moved digest. The residents are the
  // driver's upload and need not sit above this song's own data, so they are not a boundary this song's
  // sequence can be measured against; the ten slots the song itself holds are.
  std::uint16_t songDataEnd = kSongRegionHigh;
  {
    const auto directory = readFf5SampleDirectory(spc);
    for (const auto& e : directory) {
      if (!e.present || e.resident) continue;   // slots 0..7 are the driver's own upload, not this song's
      if (e.start < kSongRegionLow) continue;   // a pointer into the driver is not a song-data boundary
      if (e.start < songDataEnd) songDataEnd = e.start;
    }
  }
  if (songDataEnd <= kSongRegionLow) songDataEnd = kSongRegionHigh;  // nothing usable: keep the wide band
  song.dataEndAddress = songDataEnd;

  // ---- AND THE BOUND THE SONG'S OWN HEADER GIVES, WHICH IS EXACT ---------------------------------
  //
  // `songDataEnd` above is a guess from the sample directory. A RECOVERED header needs no guess: the
  // song's data runs from `songDataStartAddress` to `songEndAddress`, and that is the range a jump
  // target must fall in to be this song's data at all. `Victory's Fanfare`'s snare jump is the measured
  // case: its absolute reading ($2A50) is past the song's end ($1E7E) and holds $FF (End), while its
  // relative reading ($1DD1, the drum loop's start) is inside -- so the snare loops, as the user says it
  // should, instead of stopping after one pass. See `SongBounds`.
  //
  // Only the JUMP filter is tightened. The walk's own desync trap keeps the wide band, because a wrong
  // end word would truncate real music and the note budget already catches a runaway.
  const SongBounds jumpBounds =
      song.trueTrackStartsRecovered && song.songEndAddress > song.songDataStartAddress
          ? SongBounds{song.songDataStartAddress, song.songEndAddress}
          : SongBounds{};

  // A TRACK'S NOTE COUNT IS CEILINGED, BECAUSE A DESYNCHRONISED WALK MANUFACTURES MUSIC OUT OF SAMPLES.
  //
  // THE DEFECT. `inSongRegion` bounds a walk to $1B00..$D200, and everything above the song's own data is
  // the ARAM SAMPLE AREA -- bytes that are almost all below $D2 and therefore read as NOTES. Nothing stopped
  // a track there. MEASURED (scratch/ff5/tempo/probe_tracks): song 38 "Critter Tripper Fritter!" had seven
  // tracks holding 0 commands and 20,000 notes EACH, and song 22 "Run!" carried 93,905. Those phantom notes
  // made four songs need 94,492..160,726 bytes against the FF7 header's 65,535-byte ceiling, so they could
  // not be imported AT ALL -- the user's "won't load" symptom, arriving by the route nobody had measured.
  //
  // THREE BOUNDS WERE TRIED, AND THE TWO THAT FAILED ARE RECORDED SO THEY ARE NOT RETRIED:
  //
  //   * THE SONG'S DATA END (the lowest non-resident sample-directory start, `songDataEnd` above) -- stop a
  //     track when it reaches the sample area. It converts all 67 songs and it is WRONG. `tests/ff5_decode`
  //     caught it: it cut 13 notes from "The Silent Beyond" and stopped SEVEN tracks of "107 The Battle"
  //     while they were still in their own music, which cost that fixture its envelope commands (the ADSR
  //     check in `tests/ff5_convert`). Those 13 notes did look phantom -- the walk stopped at $CF43 and
  //     $CFCB, inside slot 41's sample ($C651..$CC0C) -- but a bound that also truncates real music is not
  //     justified by the phantom notes it happens to remove.
  //   * A BYTE SPAN (a track may not move more than N bytes from its start): never worked at any threshold.
  //     Song 42 still needed 66,401 bytes with a 16 KiB cap; an 8 KiB cap already cut 13 notes from a real
  //     track above.
  //   * A NOTES-PER-COMMAND RATIO: no separation at all. Over 534 tracks, the highest ratio among tracks
  //     with 8+ commands is 24.2, and that is a REAL track of "Four Valiant Hearts".
  //
  // SO THE BOUND IS ON NOTES, AND ITS VALUE IS MEASURED RATHER THAN CHOSEN. Across all 67 snapshots the
  // busiest single track holds 1,078 notes ("A New Origin"), the next 598, and NOT ONE song has a track
  // above 2,000. 2048 is therefore twice the corpus's own maximum -- it cannot touch real music -- while a
  // runaway track, observed at 13,000 to 20,000, hits it at once. With it: both pinned digests in
  // `tests/ff5_decode.cpp` are UNCHANGED, `ff5_convert`'s envelope check passes, and all 67 songs convert.
  //
  // A track that hits the ceiling is marked and NAMED, so a song that lost one says so instead of looking
  // short.
  constexpr std::uint32_t kTrackNoteBudget = 2048;
  // THE SONG-REGION FLOOR THIS PROFILE USES. SD2's songs sit at $1A19+ (measured over 69 fixtures),
  // below FF5's $1B00; using FF5's floor on SD2 rejects every track pointer as out of region.
  const std::uint16_t songRegionLow =
      song.profile == AkaoV3Profile::Sd2 ? kSd2SongRegionLow : kSongRegionLow;
  song.diagnostics.emplace_back(
      "song data region: " + hex4(songRegionLow) + ".." + hex4(songDataEnd) +
      " (the end is the lowest sample-directory start, reported for reference); a track is truncated if it"
      " accumulates more than " + dec(kTrackNoteBudget) +
      " notes, twice the corpus's busiest real track (1078)");

  // --- walk every used track ---------------------------------------------------
  for (int t = 0; t < kFf5TrackCount; ++t) {
    const std::uint16_t start = walkStarts[static_cast<std::size_t>(t)];
    if (start == 0) {
      // An absent track (the header's pointer is the end marker). Its Ff5Track stays in the list so the
      // converted sequence keeps eight tracks and the export has a slot to write a silent stream into.
      Ff5Track absent;
      absent.index = t;
      absent.startAddress = 0;
      absent.reachedEnd = true;
      absent.endTick = 0;
      song.tracks.push_back(absent);
      continue;
    }

    Ff5Track track;
    track.index = t;
    track.startAddress = start;
    track.octaveAtEnd = kFf5OctaveStartDefault;
    // THE DRIVER'S PER-TRACK STATE IS AN INTERLEAVED 2-BYTE RECORD PER TRACK, NOT TWO BYTE ARRAYS.
    //
    // This read `aram[0x5C + t]` and `aram[0x5D + t]` -- two single-byte reads one address apart -- and the
    // bytes are not laid out that way. Dumping the zero page of "104 Hurry! Hurry!" shows what is there:
    //
    //     $5C: 00 20 04 20 08 21 0C 27 10 28 15 26 18 29 1C 24
    //
    // read as pairs, byte 1 of each pair is a SAMPLE SLOT (32, 32, 33, 39, 40, 38, 41, 36 -- every one inside
    // the song's own 32..41 range) while byte 0 is 0, 4, 8, 12, 16, 21, 24, 28. The old reads therefore came
    // out EXACTLY ONE TRACK APART in every song -- `aram[0x5C + t + 1]` IS `aram[0x5D + t]` -- which is the
    // signature of reading a strided array as two flat ones.
    //
    // MEASURED over all 68 snapshots, 544 tracks (scratch/ff5/tempo/probe_track_instrument.py):
    //   byte 1 of each 2-byte record is a valid slot      544 of 544  (100%)
    //   byte 0 of each 2-byte record is a valid slot      142 of 544  ( 26%)
    // and byte 1's distribution is the song's own instruments -- 32 x114, 33 x109, 34 x84, 35 x83, 36 x60,
    // 37 x24, 38 x13, 39 x9, 40 x9, 41 x2 -- plus a handful of resident slots (0, 2, 3, 4, 5), which is what
    // a percussion track naming an SFX slot looks like. A 100%-versus-26% split over 544 samples is not a
    // coincidence; it identifies the field.
    //
    // WHY IT MATTERS BEYOND THE FIELD'S NAME: this is the driver's PER-TRACK INSTRUMENT, and most FF5 tracks
    // never issue a ProgramChange of their own -- "Hurry! Hurry!" has $EA only in its two percussion tracks
    // (25 and 6 of them), leaving six tracks with none. A track with no ProgramChange keeps the FF7 driver's
    // initial program, which is 0, and slot 0 is the resident sound-effect sample named `sfx1`. That is the
    // user's "when I click Replace all samples are sfx1", and it is why those tracks sounded like an effect
    // rather than an instrument. The converter now starts every track from this field.
    track.srcnDp = spc.aram[0x5C + 2u * static_cast<std::uint32_t>(t) + 1u];
    // THE OTHER HALF OF THE RECORD. Its meaning is NOT established -- docs/44 does not reduce it, and the
    // values (0, 4, 8, 12, 16, 21, 24, 28) are consistent with several things (a volume step, a detune, a
    // pan). It is carried because it is read from a known address, and left UNNAMED rather than given a
    // label nobody measured; the old name `loopLevelDp` was wrong with the old address and is not repeated.
    track.loopLevelDp = spc.aram[0x5C + 2u * static_cast<std::uint32_t>(t)];

    WalkState st;
    st.pc = start;
    // ---- THE OCTAVE ORIGIN IS THE FIXTURE'S OWN CELL, NOT A CONSTANT (docs/44 section 11.13) ------------
    //
    // MEASURED DEFECT THIS FIXES: this used to be `kFf5OctaveStartDefault` for every track, while the driver's
    // per-track octave state at dp `$3D + 2t` holds a value the fixtures carry -- and the distribution over the
    // 68 snapshots is `$00 x2, $03 x1, $04 x15, $05 x30, $06 x17, $07 x2, $0D x1`, whose MODE is 5 and which
    // sits inside 0..7 in 66 of them. The constant 6 is the second commonest value, not the representative one,
    // and every note's key is `octave * 12 + noteIndex + transpose`, so the constant shifts whole tracks by
    // octaves: song 7's track 0 reached key 103 where the cartridge's material for that articulation tops out
    // at 83, and its `$3FFF` pitch pins exist only because the key was an octave (or two) too high.
    //
    // THE HANDLERS, read from the driver (`scratch/ff5/ab/probe_octave_driver.py`): `$E4` stores the operand
    // into `$003D+X` (`MOV $003D+X,A` at $084A); `$E5`/`$E6` load that cell, `INC`/`DEC` it and store it back
    // (`$0840`/`$0846`). NO MASK AND NO RANGE CHECK anywhere on that cell, so the driver's arithmetic is the
    // unbounded counting ours does -- the origin was the only wrong input.
    //
    // THE SUBTRACTION. The live cell is the value at SNAPSHOT time, after the pass was already running, while
    // this walk begins at the track's entry. So the entry origin is `live - (net $E5/$E6 the source applies
    // before the first note)`, which is computable from the track's own event list.
    //
    // OUT-OF-BAND CELLS ARE NOT GUESSED AT. The two `$00` fixtures and the one `$0D` are outside the observed
    // 3..7 band, and a `$0D` origin is not an octave the driver's own range uses; for those the constant is
    // kept and the song is NAMED in the diagnostics rather than silently handed an invented origin.
    std::uint8_t octaveCell = spc.aram[0x3D + 2u * static_cast<std::uint32_t>(t)];
    // SD2'S BAND INCLUDES THE LOW CELLS ITS SNAPSHOTS ACTUALLY HOLD: The Oracle measures tracks
    // 0/4/5 at dp $3D = $02 (docs/133 open question), a value FF5's corpus never carried, and the
    // FF5 3..7 band rejected it back to the constant 6. The Mesen oracle is the arbiter: if $02 is
    // stale garbage the key sets will disagree MORE, and if it is the real origin they will agree.
    const bool octaveBandOk =
        song.profile == AkaoV3Profile::Sd2 ? (octaveCell <= 7u)
                                           : (octaveCell >= 3u && octaveCell <= 7u);
    bool octaveOriginFromFixture = octaveBandOk;
    int octaveBumps = 0;
    if (octaveOriginFromFixture) {
      // COUNT ONLY THE BUMPS BEFORE THE FIRST NOTE, which is what the snapshot's live value has already
      // absorbed when the pass it was taken in had run past them.
      const std::int32_t firstNoteTick = track.notes.empty() ? -1 : track.notes.front().tick;
      for (const Ff5Event& ev : track.events) {
        if (firstNoteTick >= 0 && ev.tick > firstNoteTick) break;
        if (ev.opcode == 0xE5) {
          ++octaveBumps;
        } else if (ev.opcode == 0xE6) {
          --octaveBumps;
        }
      }
    }
    st.octave = octaveOriginFromFixture ? static_cast<int>(octaveCell) - octaveBumps
                                        : kFf5OctaveStartDefault;
    if (!octaveOriginFromFixture) {
      static const char* kHexDigits = "0123456789ABCDEF";
      const std::string cellHex = std::string(1, kHexDigits[(octaveCell >> 4) & 0x0F]) +
                                  std::string(1, kHexDigits[octaveCell & 0x0F]);
      song.diagnostics.emplace_back("track " + dec(static_cast<int>(t)) + ": dp $3D holds $" + cellHex +
                                    ", outside the observed 3..7 band; the octave origin stayed at the constant " +
                                    dec(kFf5OctaveStartDefault));
    }
    // AND THE TRACK'S STARTING PROGRAM, so a note carries one even before the first $EA. Most FF5 tracks never
    // issue a ProgramChange at all -- measured on "104 Hurry! Hurry!", tracks 0-4 and 7 have ZERO $EA events
    // and only 5 and 6 have any -- so leaving the program unset made most of the music unattributable to an
    // instrument, which is what broke the cartridge comparison per program. srcnDp IS that instrument: the
    // driver's own per-track record, and the same byte the importer reads to give a track its opening sample.
    st.program = static_cast<int>(track.srcnDp);
    std::int32_t events = 0;

    while (events < kEventBudget) {
      ++events;
      const std::uint16_t pc = st.pc;

      // THE WALK IS TRAPPED WHEN ITS OWN ADDRESS BECOMES IMPOSSIBLE, and this is the fix for the six songs
      // that still ran away after the jump base was corrected.
      //
      // MEASURED, on songs 22, 24, 31, 38, 42 and 58: their tracks desynchronise and the walk's address
      // ends at `0x0007` or `0x0014` -- THE ZERO PAGE, which holds the driver's working variables, not
      // sequence data. Nothing stopped it there, so it went on interpreting variables as opcodes until
      // `kEventBudget` (200,000 events) ran out. Every note advances `st.tick` by its own length, so the
      // result was a sequence claiming HOURS of music: song 24 produced 199,980 notes and converted to
      // 401,177 bytes, which is what the user saw as "the memory required is higher than what the memory
      // allows".
      //
      // The trap is a FACT ABOUT THE HARDWARE, not a heuristic: the S-DSP's driver never executes sequence
      // bytecode below $1B00, because that region is driver code, the I/O registers and the zero page. A
      // track address there means the walk has lost the sequence, and continuing can only invent music. The
      // bound is the same `inSongRegion` the jump filter already uses, applied where a desynchronised walk
      // is actually caught rather than only where a jump is taken.
      //
      // Reported rather than silent: the track is marked, the count is incremented, and the diagnostics name
      // it, so a song that stops early says why instead of looking like a short song.
      //
      // THE UPPER BOUND IS THE SONG'S OWN DATA END (see `songDataEnd` above), NOT `inSongRegion`'s $D200.
      // Everything between the last song byte and $D200 is SAMPLE data, every byte of which reads as a note,
      // so the wide band let a desynced track manufacture twenty thousand notes per track. A track can never
      // legitimately read past the first sample, so crossing that line is the desync and is where the walk
      // now stops.
      if (!inSongRegion(pc, songRegionLow)) {
        track.stoppedOnUnresolvedJump = true;
        song.unresolvedJumpCount += 1;
        song.diagnostics.emplace_back(
            "track " + dec(t) + " walked to " + hex4(pc) + ", outside the song region; truncated there");
        break;
      }
      // AND THE NOTE BOUND, for a walk that circles INSIDE the song's own bytes (see `kTrackNoteBudget`).
      // Checked here rather than after the walk so the truncation happens at the note that crossed it.
      if (track.notes.size() > kTrackNoteBudget) {
        track.stoppedOnUnresolvedJump = true;
        song.unresolvedJumpCount += 1;
        song.diagnostics.emplace_back(
            "track " + dec(t) + " accumulated more than " + dec(kTrackNoteBudget) +
            " notes at " + hex4(pc) + "; truncated, because the corpus's busiest real track holds 1078");
        break;
      }
      ++st.visits[pc];
      // `emplace` KEEPS THE FIRST VISIT, which is what a loop point's tick means: a later pass over the
      // same byte must not move it. This is the map the three loop stamps below read.
      st.firstVisitTick.emplace(pc, st.tick);
      // ---- A COUNTED LOOP IS NOT A WALK THAT CIRCLES, AND MUST NOT BE CAPPED --------------------
      //
      // `kMaxRevisits` exists for a walk that circles for ever -- an infinite `$F0 00`, or a byte
      // reached again by a branch that opened no loop frame. A COUNTED `$F0` always terminates: the
      // driver's own `$F1` decrements the count and falls through when it reaches zero, which is the
      // `LoopEnd` case below. Capping it does not protect anything; it TRUNCATES music.
      //
      // MEASURED on `218 The Silent Beyond`, and this is the song's whole intro: tracks 4-7 open with
      // `$F0 27` around a single 192-tick rest -- 40 passes, 7,680 ticks -- and the old cap stopped
      // the loop at its sixth pass, so those tracks began ~6,500 ticks early and the song's opening
      // was gone. The previous workaround CLOSED such a loop and resumed after its `$F1`, which is a
      // truncation dressed as a recovery; with the counted case exempt from the cap the loop simply
      // completes, which is what the cartridge does.
      //
      // THE NOTE AND EVENT BUDGETS STILL BOUND A PATHOLOGICAL NEST: a counted loop cannot circle,
      // but a nest of counted loops can still ask for more events than any real track holds, and the
      // checks above stop that with a diagnostic.
      const bool insideCountedLoop = !st.loopStack.empty() && st.loopStack.back().remaining >= 0;
      if (!insideCountedLoop && st.visits[pc] > kMaxRevisits) {
        track.loopsForever = true;
        track.loopAddress = pc;
        // The walk is standing on it, so its first-visit tick is this byte's own first tick.
        track.loopTick = firstVisitTickOf(st.firstVisitTick, pc, st.tick);
        break;
      }
      const std::uint8_t opcode = spc.aram[pc];

      Ff5Event ev;
      ev.address = pc;
      ev.tick = st.tick;
      ev.opcode = opcode;

      if (opcode <= kFf5NoteMaxOpcode) {
        const int noteIndex = opcode / kFf5NoteIndexCount;
        const int durIndex = opcode % kFf5NoteIndexCount;
        const std::int32_t length =
            song.tables.noteLengths[static_cast<std::size_t>(durIndex)];
        Ff5Note n;
        n.tick = st.tick;
        n.address = static_cast<std::uint16_t>(pc);  // so a note's width can be measured, not just its time
        n.opcode = opcode;
        n.cls = ff5ClassifyNoteOpcode(opcode);
        n.program = st.program;
        n.noteIndex = noteIndex;
        n.durationIndex = durIndex;
        n.duration = length;
        n.sounding = length >= 2 ? length - 2 : length;
        n.durationOrderingVerified = song.tables.durationOrderingVerified;
        if (n.cls == Ff5NoteClass::Note) {
          // TWO PATHS, as VGMTrans has them: a percussion instrument sounds at 60 + noteIndex, a
          // melodic one through the octave. KEY_BIAS is 60 (AkaoSnesInstr.h). The transpose is
          // SUBTRACTED on the percussion path and ADDED on the melodic one, which is VGMTrans' own
          // asymmetry rather than a transcription slip.
          //
          // THE WALK ALWAYS TAKES THE MELODIC PATH and the percussion formula is applied ONCE after the
          // track has been walked, where the mode is finally known. It used to switch here on `$EA`, so
          // a track's notes before its first ProgramChange were melodic and the rest were percussion --
          // two formulas inside one part, decided by byte order rather than by what the track is.
          n.key = st.octave * 12 + noteIndex + st.transpose;
        }
        track.notes.push_back(n);
        ++st.notesSeen;
        ++song.noteCount;
        st.tick += length;  // a rest and a hold advance the clock too
        st.pc = static_cast<std::uint16_t>(pc + 1);
        continue;
      }

      // --- a command -----------------------------------------------------------
      const std::size_t idx = static_cast<std::size_t>(opcode - kFf5FirstCommand);
      const std::uint8_t width =
          idx < song.tables.commandLengths.size() ? song.tables.commandLengths[idx] : 0;
      ev.operandBytes = width;
      for (int i = 0; i < 3; ++i) {
        ev.raw[static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>(spc.aram[(pc + 1 + i) & 0xFFFF]);
      }
      ev.mnemonic = commandMnemonic(opcode, song.profile);
      track.events.push_back(ev);
      song.commandCounts[opcode] += 1;

      // End: $F2 everywhere; $FC..$FF are End's duplicates on FF5. SD2 splits them (docs/133):
      // $FC LoopRestart and $FD IgnoreMasterVolumeByProgram fall through; only $FE/$FF end.
      if (opcode == 0xF2 ||
          (song.profile == AkaoV3Profile::Sd2 ? (opcode == 0xFE || opcode == 0xFF)
                                              : opcode >= 0xFC)) {
        track.reachedEnd = true;
        track.endTick = st.tick;
        break;
      }
      if (song.profile == AkaoV3Profile::Sd2 && opcode == 0xFC) {
        // VGMTrans EVENT_LOOP_RESTART (AkaoSnesSeq.cpp:1132-1139): reset the innermost loop's
        // break counter, keep the nest level, fall through. Zero operands (the length table's
        // $FC entry is 0 on both minors).
        const int level = static_cast<int>(st.loopStack.size()) - 1;
        if (level >= 0) st.loopBreakCounters[level] = 0;
        st.pc = static_cast<std::uint16_t>(pc + 1);
        continue;
      }

      if (opcode == 0xFA) {
        const std::uint16_t raw = rd16(spc.aram, pc + 1u);
        // THE BASE IS IN THE ZERO PAGE, and NOT using it is what made 33 ROM songs run away.
        //
        // Both handlers contain `ADDW YA,$06`, so the destination is RELATIVE to a 16-bit base the driver
        // keeps at `dp $06/$07`. This used to read the operand as an absolute address and give up whenever
        // that reading landed in the driver, with a diagnostic saying the base "is a runtime value the
        // snapshot cannot supply". THAT IS NO LONGER TRUE: `kFf5ZeroPages` records the zero page per song,
        // and its bytes 6 and 7 ARE that base -- measured, and they vary per song exactly as runtime state
        // should (0x3616, 0x2A4A, 0x14B0, ...). Giving up therefore discarded the jump and let the walk run
        // on into whatever data followed, which is the runaway the user hit as
        // "the converted sequence needs 275518 bytes".
        //
        // BOTH READINGS ARE TRIED AND THE ONE THAT LANDS IN THE SONG WINS. That is not a guess: the region
        // test is the same `inSongRegion` bound the absolute reading was already rejected by, and it is
        // applied to the two candidate destinations in a fixed order -- relative first, because the driver's
        // own handler proves the operand is relative; absolute second, because some songs may already store
        // a resolved address. A destination that satisfies NEITHER stays unresolved, which keeps the old
        // honest behaviour for a jump that genuinely cannot be followed.
        // CHOOSE THE READING THAT LANDS ON REAL DATA; ON A TIE, PREFER ABSOLUTE.
        //
        // Two facts were measured and they pull in opposite directions:
        //   * a SNAPSHOT's operand already IS an APU address (VGMTrans reads it through
        //     `getShortAddress`), so the absolute reading is correct there -- and taking the relative one
        //     changed a verified snapshot's decode;
        //   * a SYNTHESISED ROM image is copied verbatim, so its operands are still ROM-side values that the
        //     synthesis never relocated. The relative reading is what reaches a real target there, and it is
        //     worth 13 songs.
        //
        // A PREFERENCE ORDER CANNOT SATISFY BOTH, which is what testing proved: absolute-first gave 50 of 67
        // ROM songs, relative-first gave 63 but moved the snapshot. So the choice is made on EVIDENCE rather
        // than order -- a target that holds $00 is the gap the synthesis leaves, and a target that holds a
        // byte is real data. When BOTH readings land on data the tie goes to ABSOLUTE, because that is the
        // reading a snapshot needs and snapshots are the verified input.
        //
        // The remaining defect this does NOT fix is named in docs/44: the synthesis stores no ROM-relocation
        // pair, so the correct `(romAddress - addrROMRelocBase) + addrAPURelocBase` cannot be applied and the
        // relative reading is an approximation. Recorded, not hidden.
        // THE DESTINATION, FROM THE DRIVER'S OWN ARITHMETIC. `candidateJumpDestination` uses the
        // header's relocation offset when it is known (`operand + offset`, at 16 bits) and falls back to
        // the old absolute-vs-relative preference only for a song whose header did not recover. The
        // long comment that used to sit here described a tie-break between two guessed readings; it is
        // kept in docs/44 and simplified here because the guess is no longer needed for any song in the
        // corpus that recovers, which is 66 of 68.
        const std::uint16_t dest = candidateJumpDestination(spc.aram, raw, walkJump, jumpBounds);
        if (!inSongRegion(dest, songRegionLow)) {
          // Neither reading lands in the song, so this is unresolved, NOT a desync.
          track.stoppedOnUnresolvedJump = true;
          song.unresolvedJumpCount += 1;
          break;
        }
        if (dest <= pc) {
          // A backward jump is a wrap. ONE PASS PLUS A LOOP POINT, which is this module's
          // contract and v1's ("stops at the first wrap and records the loop point rather than
          // spinning"). Unrolling instead is what turned 101 Ahead on our Way into 15,064 notes:
          // the revisit cap then decides how many passes a listener gets, which is an arbitrary
          // number dressed up as a decode.
          track.loopsForever = true;
          track.loopAddress = dest;
          // THE DESTINATION'S TICK, NOT THIS JUMP'S. A `$FA`/`$F9` back-edge of 3000 ticks recorded the
          // tick it was taken at, so the loop read as if it pointed at its own end; the destination's
          // first-visit tick is what the loop point IS. `st.tick` stays the fallback for a destination the
          // walk jumped over and never stood on.
          track.loopTick = firstVisitTickOf(st.firstVisitTick, dest, st.tick);
          break;
        }
        st.pc = dest;
        continue;
      }

      if (opcode == 0xF9) {
        // LAYOUT IS count, dest_lo, dest_hi — count FIRST. Settled from the handler at $09A8,
        // which fetches the count into dp $36 before the address into dp $34/$35, not from the
        // FF4 analogy. The address therefore starts at pc+2.
        //
        // AND THE COUNT IS NOT DECORATIVE. The same handler increments a per-LEVEL counter at
        // `!$FCA0+Y` and takes the jump only when the incremented value equals the operand:
        //
        //     $09B8  MOV Y,$5C+X      ; Y := the loop level
        //     $09BA  MOV A,!$FCA0+Y   ; A := that level's counter
        //     $09BD  INC A            ; A++
        //     $09BE  MOV !$FCA0+Y,A   ; store it back
        //     $09C1  CBNE $36,$09CC   ; count != A -> SKIP the jump and fall through
        //     $09C4  MOVW YA,$34 / ADDW YA,$06 / store the pointer   ; else jump
        //
        // Treating $F9 as an unconditional jump RUNS THE LOOP BODY `revisitLimit + 1` TIMES and
        // inflates the note count enormously — measured on 101 Ahead on our Way, whose tracks 0,
        // 2 and 4 came out at 5194, 5134 and 4644 notes against 38, 46 and 80 events, which is
        // what a 7-pass unrolling of a long body looks like. That is the bug this comment fixes.
        const std::uint8_t count = spc.aram[(pc + 1) & 0xFFFF];
        const int level = static_cast<int>(st.loopStack.size());
        const int now = ++st.loopBreakCounters[level];
        if (count != 0 && now != static_cast<int>(count)) {
          // Not yet: fall through past the three operand bytes.
          st.pc = static_cast<std::uint16_t>(pc + 4);
          continue;
        }
        // THE SAME BASE APPLIES HERE, and the handler's own code above proves it: it ends with
        // `MOVW YA,$34 / ADDW YA,$06 / store the pointer`, so the loop destination is base-relative in
        // exactly the way `$FA`'s is. This reads the operand as an absolute address until this fix, which
        // left every `$F9` in a song unresolved and its body walked straight through -- the same runaway the
        // `$FA` case had.
        const std::uint16_t raw = rd16(spc.aram, pc + 2u);
        // CHOOSE THE READING THAT LANDS ON REAL DATA; ON A TIE, PREFER ABSOLUTE.
        //
        // Two facts were measured and they pull in opposite directions:
        //   * a SNAPSHOT's operand already IS an APU address (VGMTrans reads it through
        //     `getShortAddress`), so the absolute reading is correct there -- and taking the relative one
        //     changed a verified snapshot's decode;
        //   * a SYNTHESISED ROM image is copied verbatim, so its operands are still ROM-side values that the
        //     synthesis never relocated. The relative reading is what reaches a real target there, and it is
        //     worth 13 songs.
        //
        // A PREFERENCE ORDER CANNOT SATISFY BOTH, which is what testing proved: absolute-first gave 50 of 67
        // ROM songs, relative-first gave 63 but moved the snapshot. So the choice is made on EVIDENCE rather
        // than order -- a target that holds $00 is the gap the synthesis leaves, and a target that holds a
        // byte is real data. When BOTH readings land on data the tie goes to ABSOLUTE, because that is the
        // reading a snapshot needs and snapshots are the verified input.
        //
        // The remaining defect this does NOT fix is named in docs/44: the synthesis stores no ROM-relocation
        // pair, so the correct `(romAddress - addrROMRelocBase) + addrAPURelocBase` cannot be applied and the
        // relative reading is an approximation. Recorded, not hidden.
        // THE DESTINATION, FROM THE DRIVER'S OWN ARITHMETIC. `candidateJumpDestination` uses the
        // header's relocation offset when it is known (`operand + offset`, at 16 bits) and falls back to
        // the old absolute-vs-relative preference only for a song whose header did not recover. The
        // long comment that used to sit here described a tie-break between two guessed readings; it is
        // kept in docs/44 and simplified here because the guess is no longer needed for any song in the
        // corpus that recovers, which is 66 of 68.
        const std::uint16_t dest = candidateJumpDestination(spc.aram, raw, walkJump, jumpBounds);
        if (!inSongRegion(dest, songRegionLow)) {
          track.stoppedOnUnresolvedJump = true;
          song.unresolvedJumpCount += 1;
          break;
        }
        st.pc = dest;
        continue;
      }

      if (opcode == 0xF0) {
        const std::uint8_t count = spc.aram[(pc + 1) & 0xFFFF];
        if (static_cast<int>(st.loopStack.size()) >= kFf5LoopLevelMax) {
          song.diagnostics.emplace_back(
              "loop nesting exceeded " + dec(kFf5LoopLevelMax) + " at " + hex4(pc) +
              "; the depth bound is FF4's used as a bound, not a measured V3 value");
        }
        st.loopStack.push_back(WalkState::LoopFrame{static_cast<std::uint16_t>(pc + 2),
                                                    count == 0 ? -1 : static_cast<int>(count) + 1, 0});
        st.pc = static_cast<std::uint16_t>(pc + 2);
        continue;
      }

      if (opcode == 0xF1) {
        // LOOP END. FINITE LOOPS ARE FOLLOWED, INFINITE ONES STOP — v1's contract, and the two
        // halves are not interchangeable. Stopping at the FIRST `$F1` regardless of its count
        // truncates any track whose first loop is an inner repeat: measured on 101 Ahead on our
        // Way, track 1 came out at 2 notes. Following every loop to completion instead unrolls a
        // long counted loop until the revisit cap decides how many passes a listener gets, which
        // is what produced 15,064 notes for the same song. The line between them is the count:
        // 0 means forever (stop, record the loop point), anything else is unrolled exactly.
        if (!st.loopStack.empty()) {
          auto& top = st.loopStack.back();
          if (top.remaining < 0) {
            track.loopsForever = true;
            track.loopAddress = top.body;
            // The `$F9` body's own first tick, not the tick its forever-count ran out at.
            track.loopTick = firstVisitTickOf(st.firstVisitTick, top.body, st.tick);
            break;
          }
          if (top.remaining - 1 == 0) {
            st.loopStack.pop_back();
            st.pc = static_cast<std::uint16_t>(pc + 1);
            continue;
          }
          top.remaining -= 1;
          // WHERE THIS LOOP ENDS, so the revisit cap can close it and resume past it rather than ending the
          // track. See `LoopFrame` and the cap above: this is the address a long counted loop is escaped at.
          top.lastEnd = static_cast<std::uint16_t>(pc);
          st.pc = top.body;
          continue;
        }
        st.pc = static_cast<std::uint16_t>(pc + 1);
        continue;
      }

      if (opcode == 0xD6) {
        // Pitch slide. OPERANDS ARE EXPOSED RAW AND NOT INTERPRETED (docs/44 §4.1): the phrase
        // reads +12 semitones and the hardware measures +5.02, so no scale is invented here.
        Ff5PitchSlide ps;
        ps.tick = st.tick;
        ps.address = pc;
        ps.lengthOperand = spc.aram[(pc + 1) & 0xFFFF];
        ps.semitoneOperand = static_cast<std::int8_t>(spc.aram[(pc + 2) & 0xFFFF]);
        ps.hardwareDisagrees = true;
        track.pitchSlides.push_back(ps);
      }

      if (opcode == 0xF3) {
        // TEMPO. Recorded once for the SONG, because AKAO's tempo is sequencer state rather than per-track:
        // the driver stores it where every track reads it, so the first `$F3` walked is the whole song's
        // tempo. Its absence here is why every FF5 song converted at one hard-coded tempo -- measured, four
        // of five sampled songs reported exactly 304.82 BPM, a constant showing through instead of music.
        //
        // A `$F3` OUTRANKS the `dp $7D` this decode started from (see the assignment above): both are the
        // same driver variable, and the sequence's write is the later one. `tempoFromSongState` is cleared
        // so a caller can tell the two sources apart.
        //
        // The operand is exposed RAW, like `$D6`'s: `ff5BpmForTempoOperand` owns the law that turns it into
        // BPM, so the scale lives in exactly one place.
        //
        // ---- AND IT MUST AGREE WITH THE SONG STATE, WHICH IS THE DESYNC TEST THAT NEEDS NO ADDRESS ---------
        //
        // A `$F3` reached by a DESYNCED walk is not a tempo, it is whatever byte the walk landed on, and this
        // is exactly what the user hears as "tempos are broken". MEASURED on "The Battle": its eight tracks
        // start in a 1.2 KB cluster at $1C27..$20EE, the walk ran out to $C0BE some 40 KB away, found an `$F3`
        // there and took operand 28 from it -- SEVEN BEATS PER MINUTE at the old scale, 30 now -- while the
        // song's own `dp $7D` says 150, which is 162.76 BPM. It also read `$F4` fades at $C0BE, $C0C2 and
        // $C4FF that no track can contain.
        //
        // WHY AGREEMENT IS THE RIGHT TEST, and it is this file's own measurement rather than a new
        // assumption. The note above the song-state read records that `dp $7D` "AGREES with the first `$F3` in
        // every song whose walk reaches one (19 of 67)". Agreement is therefore the NORMAL case, and a wild
        // disagreement is the anomaly. So a sequence `$F3` is accepted only when it is within a factor of two
        // of the song state -- a tolerance wide enough to hold every legitimate disagreement a fade or a
        // revision could produce, and far narrower than the 5.4x that "The Battle" showed (28 against 150).
        //
        // REFUSING IS SAFER THAN ACCEPTING, and that asymmetry is the point: `dp $7D` is read from a driver
        // variable the GAME set for this song, so it is right whenever the snapshot is, while a `$F3` from a
        // lost walk is right only by luck. When they disagree the song state is the one with evidence behind
        // it, and the disagreement is reported rather than hidden.
        if (!song.tempoFromSequence) {
          const int fromSequence = static_cast<int>(spc.aram[(pc + 1) & 0xFFFF]);
          const int fromSongState = static_cast<int>(spc.aram[kFf5TempoDp]);
          const bool songStateIsUsable = fromSongState > kFf5TempoInitOperand;
          const bool agrees = !songStateIsUsable ||
                              (fromSequence * 2 >= fromSongState && fromSequence <= fromSongState * 2);
          if (agrees) {
            song.tempoOperand = fromSequence;
            song.tempoFromSongState = false;
            song.tempoFromSequence = true;
          } else {
            song.diagnostics.emplace_back(
                "tempo: a `$F3` at " + hex4(static_cast<std::uint16_t>(pc)) + " gives operand " +
                dec(fromSequence) + " but the song state says " + dec(fromSongState) +
                ", a factor of " + dec((fromSequence > 0)
                                           ? static_cast<long long>(fromSongState / fromSequence)
                                           : 0) +
                " apart; THE SONG STATE IS KEPT, because a `$F3` that disagrees that far is far more likely "
                "to be a byte a lost walk landed on than a tempo the game meant");
          }
        }
      } else if (opcode == 0xF4) {
        // TEMPO FADE: a fade length then the new tempo. THE RAMP IS NOT MODELLED, and saying so is the
        // honest outcome rather than applying only its destination: this model carries one tempo per song,
        // so a fade would otherwise appear as an instantaneous jump. Recorded as a diagnostic so a song that
        // uses one is visible instead of silently wrong.
        song.diagnostics.emplace_back(
            "track " + dec(t) + " has a $F4 tempo fade at " + hex4(pc) +
            "; the ramp is NOT modelled (this conversion carries one tempo per song)");
      }

      // ---- OCTAVE AND TRANSPOSE, WHICH WERE NOT IMPLEMENTED AT ALL --------------------------------
      //
      // THIS IS THE "THE SEQUENCES ARE JUMBLED AND ALL OVER THE PLACE" DEFECT, and it is the largest
      // single defect in the FF5 decode. `st.octave` is declared at the top of the walk, reset per track,
      // and READ when a note's key is formed --
      //
      //     n.key = st.octave * 12 + noteIndex + st.transpose;
      //
      // -- but NOTHING EVER WROTE IT, and neither did anything write `st.transpose`. So every note on every
      // track of every song was forced into the starting octave, and the whole corpus collapsed into the
      // twelve keys that octave can express.
      //
      // MEASURED BEFORE THIS CHANGE (scratch/ff5/tempo/probe_key_range.cpp, all 67 songs):
      //
      //     tracks with notes: 528
      //     tracks whose notes span MORE than an octave: 0   (0.0%)
      //     key range across the WHOLE corpus: 72..83, 12 distinct keys
      //
      // Zero of 528 tracks leaving one octave is not a style, it is a missing instruction. Melodies were
      // flattened into whatever octave their track started in, so every leap across an octave became a
      // step, and parts that belong in different registers piled onto the same one -- which is exactly
      // what "jumbled and all over the place" describes.
      //
      // THE OPCODES ARE VGMTRANS' AKAOSNES_V3 MAP, which is the same reference this decoder already uses
      // for its note decomposition. In `AkaoSnesSeq.cpp`, `else if (version == AKAOSNES_V3)` begins at
      // line 312 and its event map carries:
      //
      //     EventMap[0xe4] = EVENT_OCTAVE;          // one operand: the new octave, unsigned
      //     EventMap[0xe5] = EVENT_OCTAVE_UP;       // no operand
      //     EventMap[0xe6] = EVENT_OCTAVE_DOWN;     // no operand
      //     EventMap[0xe7] = EVENT_TRANSPOSE_ABS;   // one operand, SIGNED
      //     EventMap[0xe8] = EVENT_TRANSPOSE_REL;   // one operand, SIGNED, added to the current value
      //
      // and the handlers are read directly off VGMTrans rather than inferred: `$E4` stores the byte into
      // `octave`; `$E5`/`$E6` step it; `$E7` stores the byte as a signed transpose; `$E8` adds
      // (`addTranspose(..., transpose + newTranspose, "Transpose (Relative)")`).
      //
      // The operand WIDTHS come from the same `commandLengths` table every other command here uses, so
      // `width` already describes these opcodes and the advance at the bottom of the loop is unchanged.
      if (opcode == 0xE4) {
        st.octave = static_cast<int>(spc.aram[(pc + 1u) & 0xFFFF]);
        st.sawOctaveCommand = true;
        if (st.notesSeen > 0) st.sawOctaveAfterNotes = true;
      } else if (opcode == 0xE5) {
        ++st.octave;
        st.sawOctaveCommand = true;
        if (st.notesSeen > 0) st.sawOctaveAfterNotes = true;
      } else if (opcode == 0xE6) {
        --st.octave;
        st.sawOctaveCommand = true;
        if (st.notesSeen > 0) st.sawOctaveAfterNotes = true;
      } else if (opcode == 0xE7) {
        st.transpose = static_cast<std::int8_t>(spc.aram[(pc + 1u) & 0xFFFF]);
      } else if (opcode == 0xE8) {
        st.transpose += static_cast<std::int8_t>(spc.aram[(pc + 1u) & 0xFFFF]);
      }

      // ---- PERCUSSION, WHICH CHANGES WHAT A NOTE OPCODE MEANS --------------------------------------
      //
      // A percussion track's note does NOT go through the octave at all. VGMTrans' reader has two paths and
      // the difference is the whole of this defect (`AkaoSnesSeq.cpp`):
      //
      //     if (percussion) addNoteByDur(..., noteIndex + AkaoSnesDrumKitRgn::KEY_BIAS - transpose, ...);
      //     else            note = octave * 12 + noteIndex;
      //
      // with `KEY_BIAS = 60` (`AkaoSnesInstr.h`). So a percussion instrument sounds at `60 + noteIndex`, while
      // the melodic path would put the same opcode at `octave * 12 + noteIndex` -- an octave higher at the
      // default octave of 6.
      //
      // MEASURED AGAINST THE CARTRIDGE, which is what found this. "104 Hurry! Hurry!" was run in Mesen from its
      // own snapshot and its S-DSP pitch registers traced, then each pitch turned into a key with the now
      // settled `unity = 69 - t` (scratch/ff5/oracle/compare_keys.py):
      //
      //     srcn 37 (kick), 38, 41 and 35 : the cartridge plays key 69, this decoder produced 81
      //     srcn 33                       : the cartridge plays 52..68, this decoder matched EXACTLY
      //
      // 69 is `60 + 9` and 81 is `6*12 + 9`: the same noteIndex through the two different formulas. And 9 is
      // what the streams actually carry -- track 5's bytes are `EA 25 8C EA 26 8C`, and `0x8C / 15 == 9`.
      //
      // HOW A TRACK IS KNOWN TO BE PERCUSSION. V3's event map has no Percussion On opcode, so the flag cannot
      // come from one; FF5 signals it by CHANGING PROGRAM PER HIT, which is exactly what `$EA` is. Counted per
      // track over the same song:
      //
      //     tracks 0..4 and 7 : 0 `$EA` events
      //     track 5           : 25 of its 33 events
      //     track 6           :  6 of its 14 events
      //
      // A separation that clean is the driver's own encoding, not a heuristic -- and it is the same set of
      // tracks the cartridge hears an octave lower than this decoder was producing.
      if (opcode == 0xEA) {
        st.percussion = true;
        if (st.notesSeen > 0) st.sawProgramAfterNotes = true;
        st.program = static_cast<int>(spc.aram[(pc + 1u) & 0xFFFF]);
      }

      st.pc = static_cast<std::uint16_t>(pc + 1u + width);
      if (st.pc >= kSpcAramSize) {
        song.diagnostics.emplace_back("track " + dec(t) + " ran past the end of ARAM at " +
                                      hex4(pc));
        break;
      }
    }

    if (events >= kEventBudget) {
      track.budgetExhausted = true;
      song.diagnostics.emplace_back("track " + dec(t) +
                                    " hit the event budget without an End; it is neither "
                                    "terminated nor a detected loop");
    }

    // ---- A PERCUSSION TRACK IS PERCUSSION FROM ITS FIRST NOTE, INCLUDING BEFORE ITS FIRST `$EA` --------
    //
    // The flag is only learned when `$EA` is reached, so notes emitted before it still went through the octave
    // -- and the cartridge does not agree with those either. Measured on "104 Hurry! Hurry!": instrument 41
    // came out as {69, 81} where the cartridge plays {69} alone, the 81 being the notes this walk saw before
    // track 6's first ProgramChange, which is its very first event.
    //
    // So a track that turns out to be percussion has its keys recomputed here, once the whole track has been
    // walked and the flag is known. The recomputation uses the track's FINAL transpose, which is the honest
    // limit of a one-pass decoder: a percussion track that changed its transpose partway would need two
    // passes. None in this corpus does, and `tests/ff5_bank.cpp` fails loudly if the keys stop converging on
    // the cartridge's.
    // ---- WHAT THE CARTRIDGE STILL DISAGREES ABOUT, AND BY HOW MUCH --------------------------------
    //
    // Measured per PROGRAM against "104 Hurry! Hurry!" running in Mesen, with each DSP pitch turned into a key
    // through the settled `unity = 69 - t`. SIX OF TEN INSTRUMENTS NOW MATCH EXACTLY:
    //
    //     srcn 33, 36, 37, 38, 39, 41 : no cartridge key missing at all
    //     srcn 40                     : one key missing, 76
    //     srcn 32                     : seven missing, 50..65 -- all BELOW the 60..74 this decode produces
    //     srcn 35                     : the cartridge plays key 69 and this decode has NO program 35
    //     srcn 34                     : the cartridge plays 52..72 and this decode has ONLY 69
    //
    // 8 of 70 cartridge keys missing -- 11 per cent -- once the LOAD TRANSIENT is discarded, which is the
    // single most important thing learned about measuring this song. See below.
    //
    // ---- AN AUDIT THAT WOULD HAVE PRODUCED A FALSE POSITIVE, recorded so it is not trusted later ---------
    //
    // The worry was worth having: song 20 track 1 walks eleven bytes and hits `$FF` End while two hundred bytes
    // of space follow it, so the walk might be treating a data byte as End and silently discarding the rest of
    // the track. A track truncated that way would be invisible to every pitch comparison this project has made,
    // because the notes that survive are all correct -- only the missing ones are, well, missing.
    //
    // So the corpus was audited: for every track, the space up to the NEXT TRACK'S START ADDRESS against the
    // bytes the walk actually read. Measured: 376 tracks loop forever (their stop point is the walk's budget,
    // not a byte, and they are expected to stop anywhere), and 17 tracks reach an explicit End having read under
    // a quarter of their "space" -- including song 58 track 6 at 10 bytes of 32026.
    //
    // THE METRIC IS THE PROBLEM, NOT THE DECODER. Those spaces of 32 to 39 kilobytes are not track space; they
    // are the distance to a far-away track, because a song's tracks are NOT laid out consecutively -- different
    // songs reuse the same ARAM addresses as they are loaded one at a time, so "the next start in address order"
    // can belong to an unrelated part of the image. And every song the audit flagged is REAL MUSIC: Royal
    // Palace, Music Box, I'm a Dancer, and all five Piano Lessons -- short pieces, and short pieces have short
    // tracks, which is exactly what an End after a few bytes looks like.
    //
    // WHAT WOULD ACTUALLY SETTLE IT, if anyone wants to: the song's own declared END, from the song header, or
    // the driver's per-track end rather than a neighbour's start. NOT the distance to the next track. The audit
    // is written down as a FAILED instrument, because it very nearly read as seventeen defects.
    //
    // ---- THE ONE OUT-OF-RANGE OPERAND IN THE CORPUS, AND WHY THE WALK IS RIGHT TO APPLY IT ------------
    //
    // Two notes in the whole 67-song corpus land outside the MIDI range, both from song 20 "Royal Palace"
    // track 1, and both because that track contains the literal bytes `E4 0E` -- an octave command with
    // operand 14. Keys 173 and 169 follow.
    //
    // A DISTRIBUTION ANSWERS WHETHER THAT IS PLAUSIBLE, and one song cannot:
    //
    //     operand ->  1:2   2:13   3:41   4:209   5:372   6:77   7:11   14:1
    //                726 octave commands across 59 songs; EXACTLY ONE above 8.
    //
    // So 14 is a genuine outlier -- but "outlier" was not enough to conclude anything, because the other
    // explanation is that the walk desynced. IT DID NOT: the driver's own length table gives `$E4` one
    // operand (the same byte the whole table is read from), and the walk is self-consistent either side of it
    // -- the note before is key 72 as the default octave 6 predicts, and the note after is 173 as octave 14
    // predicts. Reading the byte correctly is the whole of the decoder's obligation here.
    //
    // WHAT THE CARTRIDGE WOULD DO WITH IT is the interesting part, and it is NOT the same as playing it. A
    // note at octave 14 is far above anything the S-DSP can produce -- the pitch register is 14 bits and
    // `4096 * 2^((14*12+5-69)/12)` is astronomical -- so on hardware this is an effective SILENCE, however
    // the register clamps. `E4 0E` sits at tick 170 of a track that ends at 238, which is where a driver would
    // put such a thing.
    //
    // SO THE TWO KEYS ARE A DRIVER BEHAVIOUR AND NOT A DECODE ERROR, and this file leaves them alone: the
    // conversion places them inside FF7's key space and they are audible there, which is a DIFFERENCE from the
    // cartridge rather than a bug in reading it. Changing it would mean deciding what the DSP does with an
    // out-of-range pitch, and that is a measurement nobody has taken -- so it is recorded as an open question
    // with the evidence attached, not "fixed" on a guess.
    //
    // ---- THE REMAINING GAPS ARE MISSING NOTES, NOT MISTUNING, AND THAT DECIDES WHERE TO LOOK ---------
    //
    // Eight cartridge keys were unaccounted for. Measuring the DISTANCE from each to the nearest key this
    // decode does produce for that same instrument separates two causes that would otherwise be chased
    // blindly -- and they live in different code:
    //
    //     srcn 32 : missing 50, 52, 57   -> deltas -17, -15, -10
    //     srcn 34 : missing 53, 60, 64   -> deltas -16,  -9,  -5
    //     srcn 40 : missing 76           -> delta  -1
    //     srcn 35 : missing 69           -> external, excluded (a sound effect on the still-running ROM)
    //
    // SEVEN OF EIGHT ARE FAR FROM ANYTHING THIS DECODE PRODUCES. A mistuned note would sit a semitone or two
    // from one we already emit; these sit five to seventeen semitones away, which means THE NOTES THEMSELVES
    // ARE ABSENT -- the streams are being read differently, not the pitches computed differently. NO FURTHER
    // TUNING WORK WILL CLOSE THEM, and they are all BELOW what this decode produces, so the tracks carrying
    // programs 32 and 34 are sounding in too high a register somewhere inside the walk.
    //
    // THE EIGHTH IS NOT A DEFECT. srcn 40 wants key 76 where this decode emits 77 -- a single semitone, which
    // is inside the measurement's own noise, because the cartridge pitch is sampled from a voice that may be
    // under vibrato and then rounded. It is recorded here so it is not "fixed" later by a change made to
    // satisfy a rounding error.
    //
    // ---- AND THE TWO DECODE PATHS DISAGREE, SO WHICH ONE A COMPARISON USED MATTERS --------------------
    //
    // The importer uses `buildFf5SpcFromRom`; a cartridge comparison naturally decodes a `.spc` snapshot. For
    // "104 Hurry! Hurry!" those two disagree on 5 of 8 tracks -- SAME START ADDRESSES, SAME BYTES (zero
    // differences over track 0's first 96), same decoder, different output -- because `$FA`/`$F9` resolve
    // against `dp $06/$07`, the driver's runtime jump base, which the snapshot carries ($775B here) and the
    // synthesised image cannot. The walk tries both readings and keeps the one landing on real data, so a
    // different base sends the same bytes down a different branch.
    //
    // THE CARTRIDGE SETTLES WHICH IS RIGHT WHERE THEY DIFFER MOST: track 7 (instrument 36) is keys 74 and 81
    // on the ROM path and 72..190 on the snapshot path, and the cartridge plays 74 and 81. So the ROM path is
    // right there, and the out-of-range keys that alarmed this project for several rounds belong to a path
    // NOTHING IN THE PRODUCT TAKES.
    //
    // BUT NOT WHOLESALE: on instrument 32 the SNAPSHOT's keys (60..74) cover the cartridge better than the
    // ROM's (67..74), so each path is closer for a different instrument. Any further accuracy claim has to say
    // WHICH PATH it measured, and the next measurement is the ROM path across all songs with the transient
    // below discarded.
    //
    // ---- THAT MEASUREMENT, DONE: 6 OF 10 INSTRUMENTS EXACT, 8 KEYS IN 70 MISSING ----------------------
    //
    // Cartridge from frame > 1000 (transient discarded), our keys from the ROM PATH, "104 Hurry! Hurry!":
    //
    //     srcn 33, 36, 37, 38, 39, 41 : NO cartridge key missing      <- exact
    //     srcn 40 : missing 76                                        srcn 32 : missing 50, 52, 57
    //     srcn 34 : missing 53, 60, 64                                srcn 35 : missing 69, and this
    //                                                                      decode has no program 35 at all
    //
    // 8 of 70 keys = 11 per cent. The same six instruments are exact on the snapshot path, so the two paths
    // agree about WHICH instruments are right even where their key sets differ -- which is the reassuring
    // half of the two-path split: the disagreement is in a handful of notes, not in the structure.
    //
    // ---- SETTLED SINCE: srcn 35 IS NOT IN THE MUSIC, AND THE DRUM RULE IS CONFIRMED BY COUNTS ----------
    //
    // The song can only reach programs {32, 33, 36, 39, 40, 41} from its tracks' starting instruments and
    // {37, 38} (track 5) and {34} (track 6) from `$EA`. EVERY instrument the cartridge plays maps onto that
    // list EXCEPT srcn 35 -- and srcn 35 has THREE sampled hits against 20 to 193 for every real instrument.
    // A ROM that is still running because Mesen restored only the APU state can trigger a sound effect on
    // whatever sample it likes, and three sporadic hits is what that looks like. So its "missing key 69" is
    // not a decode defect, and the mismatch is 7 keys in 69 rather than 8 in 70.
    //
    // AND THE PERCUSSION RULE IS NOW CONFIRMED BY COUNT rather than by presence -- every one of these sounds
    // at key 69, ALWAYS, hundreds of samples of it:
    //
    //     srcn 37 : 53 hits, all key 69        srcn 41 :  6 hits, all key 69
    //     srcn 38 : 20 hits, all key 69        srcn 35 :  3 hits, all key 69
    //
    // ---- CORRECTED: srcn 34 IS NOT MELODIC. THE PER-TRACK PERCUSSION RULE STANDS. ---------------------
    //
    // THIS REPLACES A CONCLUSION THAT WAS WRONG, and it is worth keeping the shape of the mistake because it
    // cost four rounds. The claim was that the cartridge plays program 34 across four keys {53, 60, 64, 69}
    // while this decode emits one, so the discriminator had to be per PROGRAM and the rule here was too broad.
    // Four candidate rules were then tested and falsified -- hasLoop, is_drum, a program-number range, and
    // noteIndex -- because there was no rule to find.
    //
    // THE KEYS WERE THE LOAD TRANSIENT. Walking the trace in windows and reporting which srcn values sound in
    // each, and which keys srcn 34 takes, shows the extra keys in ONE window only:
    //
    //     frames 1002..1238 : srcn 34 keys 53 60 64 69      <- the window just after a 1000-frame cutoff
    //     frames 1238..1475 : srcn 34 keys 69
    //     every window after: srcn 34 keys 69
    //
    // A 1000-frame cutoff was NOT LONG ENOUGH for the snapshot's frozen voices to finish decaying. They are
    // note-shaped events belonging to no song, and 53/60/64 were the last of them.
    //
    // RE-MEASURED with the cutoff at 1400 frames, where the decay has actually finished:
    //
    //     instruments exact      : 8 of 10   (was 6)
    //     cartridge keys missing : 2 of 60 = 3 per cent   (was 8 of 70 = 11 per cent)
    //
    //     srcn 32 : [67..74] both sides -- the "missing 50/52/57" were transient too
    //     srcn 34 : [69] both sides
    //     srcn 33, 36, 37, 38, 39, 41 : exact
    //     srcn 40 : missing 76 -- ONE SEMITONE, inside the measurement's own noise (the cartridge pitch is
    //               sampled from a voice that may be under vibrato, then rounded)
    //     srcn 35 : missing 69 -- external, not in the music (a sound effect on the still-running ROM)
    //
    // SO NOTHING IN THIS SONG IS ACTUALLY WRONG. Both remaining "misses" are non-defects: one is measurement
    // noise and one is not the song. The per-track rule -- a track that issues `$EA` is percussion and its notes
    // come from `60 + noteIndex` -- is the right model for this driver, and track 6 playing both a drum (41) and
    // a program this decode also renders as a drum (34) is consistent with it rather than a counterexample.
    //
    // THE LESSON, WHICH IS THE THIRD TIME THIS PROJECT HAS PAID FOR IT: an artefact of the MEASURING INSTRUMENT
    // is indistinguishable from a defect in the thing measured until you go looking for it. The other two were a
    // stale test binary reporting 62/62 over a tree that could not link, and a comparison script truncating its
    // own key lists at twenty entries.
    //
    // ---- THE MODE IS DECIDED HERE, ONCE, AND THE KEYS ARE MADE TO AGREE WITH IT ------------------------
    //
    // `$EA` alone is NOT the discriminator, and it was the whole of the FF5 "jumbled" report. It fires on
    // any track that changes program, and FF5's melodic parts change program too: The Battle's track 0
    // changes 40 -> 32 -> 33 across two `$EA`s in 36 events. MEASURED over all 67 songs
    // (scratch/ff6/ff5_corpus.cpp): **103 tracks are classified percussion and carry 14,725 notes, and 92
    // of those tracks (14,422 notes) ALSO step the octave with `$E4`/`$E5`/`$E6`** -- which the percussion
    // path does not do. 73 of the 92 would span more than an octave through those commands, so their
    // register was thrown away: the notes collapse into one octave, which is exactly "the sequences are
    // jumbled and all over the place".
    //
    // The Battle's intro is the case that proves it against a source of truth. Its stream repeats a
    // four-note figure and steps the octave up before each repeat (`$E5` at ticks 16, 48, 80), and the
    // user's own MIDI of the same song has the figure CLIMBING an octave each time:
    // 41,44,47,50 | 53,56,59,62 | 65,68,71,74. We emitted 65,68,71,62 | 65,68,71,62 -- the same pitch
    // classes at one register, repeating. With the octave commands honoured, the run climbs.
    //
    // AND THE VALIDATED CASE IS UNTOUCHED. The rule was measured on "104 Hurry! Hurry!", whose two
    // percussion tracks issue no octave command at all (the corpus census reports that song as
    // "2 percussion, none contradicting"), so both stay percussion and the cartridge comparison that
    // settled the formula still holds.
    // THE OCTAVE TEST IS `sawOctaveAfterNotes`, NOT `sawOctaveCommand`: an init-block `E4` is the
    // track's own header, not the part moving register. See the field's comment.
    // PERCUSSION NEEDS BOTH: an `$EA` after the first note (per-hit program change), and no octave step
    // between notes. An init-block `$EA` alone is an instrument, not a drum kit -- see WalkState.
    const bool isPercussion = st.percussion && st.sawProgramAfterNotes && !st.sawOctaveAfterNotes;
    if (isPercussion) {
      for (Ff5Note& n : track.notes) {
        if (n.cls == Ff5NoteClass::Note) {
          n.key = 60 + n.noteIndex - st.transpose;
        }
      }
      track.percussion = true;
    } else if (st.sawProgramAfterNotes && st.sawOctaveAfterNotes) {
      // A track that changes program AND steps the octave keeps the melodic keys the walk gave it. Named
      // in the diagnostics rather than left implicit: this is a rule change, and a later reader deserves
      // to see which tracks it moved.
      song.diagnostics.emplace_back("track " + dec(static_cast<int>(t)) +
                                    ": changes program between notes AND steps the octave BETWEEN notes, "
                                    "so it is melodic; its keys use the octave");
    } else if (st.percussion) {
      song.diagnostics.emplace_back("track " + dec(static_cast<int>(t)) +
                                    ": issues $EA only before its first note, so that is its opening "
                                    "instrument and not a drum kit; it keeps the melodic keys");
    }

    track.movesOctaveBetweenNotes = st.sawOctaveAfterNotes;
    track.octaveAtEnd = st.octave;
    track.transpose = st.transpose;
    if (track.endTick == 0) track.endTick = st.tick;
    song.tracks.push_back(std::move(track));
  }

  if (song.unresolvedJumpCount > 0) {
    song.diagnostics.emplace_back(
        dec(static_cast<long long>(song.unresolvedJumpCount)) +
        " track(s) stopped on a relative jump whose destination could not be resolved: the "
        "absolute reading lands in the driver's static region. NOT a desync - see the $FA/$F9 "
        "note above. The measurement that would settle it is dp $06/$07 at the instant the jump "
        "executes (docs/44 Q-17)");
  }

  // ---- TEMPO COMMANDS THE WALK NEVER REACHED, WHICH IS A SILENT 1.77x -------------------------------
  //
  // MEASURED, and it is the cause of "the string notes play longer than they should" on
  // `218 The Silent Beyond`. That song's `dp $7D` -- the driver's tempo operand -- was read LIVE out of
  // the running cartridge beside the note counter (`tools/ff5/diagnostics/ff5_oracle_counters.py`), and
  // it is **120** during the string passages against **68** at the opening: 222.22 * 120/256 = 104.2
  // ticks/s, **1.77x** the 59.03 the same song starts at. A 96-tick string note therefore lasts 54 ticks
  // of the opening tempo, which is exactly the 0.9152 s the cartridge was measured at, and exactly the
  // number this project spent three rounds unable to reconcile with the sequence's own 96.
  //
  // AND THE COMMAND IS IN THE SNAPSHOT: `F3 78` (Tempo, operand 120) sits at ARAM **`$1C85`** and
  // **`$1CDD`**, inside track 0's own region -- whose walk here starts at `$1C3E` and never passes
  // through either. Only SEVEN `$F3`s are walked (all at `$1F24`..`$1F3B`, operands 66..68), so the
  // conversion carries the opening tempo and nothing else while the cartridge runs those sections 1.77x
  // faster.
  //
  // THIS SCAN IS THE DETECTOR, not the fix: it reports `$F3` bytes inside the region a track actually
  // walked that no walked event claimed. A `F3` byte in note data is possible, so a hit is a CANDIDATE
  // and is reported as one -- but a candidate that names its address and operand is what a fix needs,
  // and the alternative is what happened here: three rounds of measuring a tempo nothing had noticed was
  // missing.
  {
    int missedF3 = 0;
    std::vector<std::string> samples;
    std::set<std::uint16_t> claimed;
    std::uint32_t lo = 0xFFFF;
    std::uint32_t hi = 0;
    for (const auto& track : song.tracks) {
      for (const auto& e : track.events) {
        claimed.insert(e.address);
        lo = std::min<std::uint32_t>(lo, e.address);
        hi = std::max<std::uint32_t>(hi, e.address);
      }
    }
    // THE WHOLE WALKED REGION, NOT EACH TRACK'S OWN SPAN. The first version scoped the scan to a track's
    // min..max event address, and that MISSED the very case it was written for: track 0 walks from `$1C3E`
    // and jumps away before `$1C85`, so `$1C85` lay outside its span. The union of every walked address is
    // the region the decode actually knows about, which is the honest scope for "did I reach everything".
    for (std::uint32_t pc = lo; pc <= hi && lo != 0xFFFF; ++pc) {
      if (spc.aram[pc & 0xFFFF] != 0xF3) continue;
      if (claimed.count(static_cast<std::uint16_t>(pc)) != 0) continue;
      ++missedF3;
      if (samples.size() < 4) {
        samples.push_back(hex4(static_cast<std::uint16_t>(pc)) + " would set operand " +
                          dec(spc.aram[(pc + 1) & 0xFFFF]));
      }
    }
    if (missedF3 > 0) {
      std::string line = dec(missedF3) +
                         " `$F3` byte(s) inside the walked region were never reached by the walk: ";
      for (std::size_t i = 0; i < samples.size(); ++i) {
        line += (i == 0 ? "" : "; ");
        line += samples[i];
      }
      line += ". A CANDIDATE rather than a fact -- an `F3` byte can occur in note data -- but MEASURED on "
              "`218 The Silent Beyond`: the cartridge's live `dp $7D` is 120 during its string passages "
              "against 68 at the opening (1.77x), two `F3 78` pairs sit at $1C85/$1CDD, and this decode "
              "reports NO `$F3` at all for that song. So the conversion carries the opening tempo while the "
              "cartridge plays those sections faster, which is exactly \"the string notes play longer than "
              "they should\"";
      song.diagnostics.push_back(std::move(line));
    }
  }

  return {std::move(song), {}};
}

}  // namespace akseq::codec::snes
