// Unit test for the Final Fantasy (NES, 1987) music decoder (docs/36).
//
// WHAT THIS ASSERTS, and why each part is here:
//
//  1. THE TABLES ARE THE DRIVER'S. The frequency, length, envelope-speed and envelope-pattern
//     tables are verbatim copies of bank $0D's LUTs (docs/36 quotes them from
//     Entroper/FF1Disassembly bank_0D.asm); these asserts pin the transcription so a mistyped
//     byte fails here instead of as a detuned note. The all-values-<=-0x0F check on the envelope
//     patterns is the disassembly's own observation ("no duty bits in the envelope tables are
//     set") — it is what lets the converter treat a pattern byte as pure volume.
//
//  2. THE ENVELOPE TRAVERSAL IS THE DRIVER'S LAW. ff1EnvelopeVolumeAt() implements the 8.3
//     fixed-point walk with the $1F cap; the expected values below are read off the E0 table by
//     hand (position = floor(speed/8 · steps), clamped) so the law and the table cannot drift
//     apart.
//
//  3. THE WALK. Synthetic streams assembled byte by byte from the documented command set: notes
//     and their frame lengths, per-channel tempo independence (FF1's length-table pointer is per
//     channel), rests advancing the timeline, counted `$Dn` loops REPLAYING n+1 times (the
//     driver's own counter semantics, re-arming after expiry inside an outer loop), the infinite
//     `$D0` stopping the walk at its first return, the bugged `$DC-$DF` octaves decoding notes
//     with key -1, and `$FF` termination. Every stop is a named state.
//
// Fixture-free: every stream is built inside the test, so it runs on any machine.

#include "akseq/codec/nes/nes_ff1.h"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using akseq::codec::nes::decodeFf1Song;
using akseq::codec::nes::decodeFf1Track;
using akseq::codec::nes::ff1EnvPatterns;
using akseq::codec::nes::ff1EnvSpeeds;
using akseq::codec::nes::ff1EnvelopeVolumeAt;
using akseq::codec::nes::ff1NoteFreqs;
using akseq::codec::nes::ff1TempoLengths;
using akseq::codec::nes::Ff1Channel;
using akseq::codec::nes::kFf1BankBase;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& message) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", message.c_str());
  }
}

void checkEq(long long actual, long long expected, const std::string& message) {
  ++g_checks;
  if (actual != expected) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %lld, expected %lld)\n", message.c_str(), actual, expected);
  }
}

// A bank image with index 0 = CPU $8000, which is what the decoder takes.
std::vector<std::uint8_t> makeBank() { return std::vector<std::uint8_t>(0x4000, 0x00); }

std::uint16_t cpu(std::size_t index) {
  return static_cast<std::uint16_t>(kFf1BankBase + index);
}

// ---------------------------------------------------------------------------------------------
// 1. The tables are the driver's.
// ---------------------------------------------------------------------------------------------

void tableTests() {
  std::printf(" tables\n");
  const auto freqs = ff1NoteFreqs();
  checkEq(freqs.size(), 48, "frequency table is 4 octaves x 12");
  checkEq(freqs[0], 0x0357, "lowest C is $0357 (C3, docs/36 2.2)");
  checkEq(freqs[9], 0x01FC, "octave 0 A is $01FC");
  checkEq(freqs[47], 0x0039, "highest B is $0039 (B6)");
  checkEq(freqs[24], 0x00D6, "octave 2 C is $00D6");
  for (std::size_t octave = 0; octave < 4; ++octave) {
    for (std::size_t note = 1; note < 12; ++note) {
      check(freqs[octave * 12 + note] < freqs[octave * 12 + note - 1],
            "frequency table descends within octave " + std::to_string(octave));
    }
  }

  const auto lengths = ff1TempoLengths();
  checkEq(lengths.size(), 96, "six tempo tables of sixteen");
  checkEq(lengths[0], 0xC0, "tempo $F9 length 0 is the 192-frame whole");
  checkEq(lengths[0 * 16 + 2], 0x30, "tempo $F9 quarter is 48 frames");
  checkEq(lengths[2 * 16 + 8], 0x09, "tempo $FB dotted-16th is 9 frames");
  checkEq(lengths[4 * 16 + 0x0D], 0x60, "tempo $FD's irregular tail starts at $60 (docs/36 3)");
  checkEq(lengths[5 * 16 + 0x0C], 0x0B, "tempo $FE tail code C is $0B");
  checkEq(lengths[1 * 16 + 0], 0x78, "tempo $FA whole is 120 frames");

  const auto speeds = ff1EnvSpeeds();
  checkEq(speeds[0], 0x80, "env speed 0 is 16 steps/frame");
  checkEq(speeds[7], 0x0C, "env speed 7 is 1.5 steps/frame (docs/36 4)");
  checkEq(speeds[14], 0x00, "env speeds 14/15 are zero (frozen envelope)");

  const auto patterns = ff1EnvPatterns();
  checkEq(patterns.size(), 512, "sixteen 32-entry envelope patterns");
  // $E0's first half, verbatim.
  const std::uint8_t e0First[16] = {0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C,
                                    0x0B, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08};
  for (std::size_t i = 0; i < 16; ++i) {
    checkEq(patterns[i], e0First[i], "pattern $E0 byte " + std::to_string(i));
  }
  // $EC's zigzag: the decay-with-tremolo pattern (docs/36 4). Pattern $EC is INDEX 0x0C — the
  // opcode's low nibble, not its numeric value.
  checkEq(patterns[0x0C * 32 + 8], 0x09, "pattern $EC zigzags up at entry 8");
  checkEq(patterns[0x0C * 32 + 31], 0x00, "pattern $EC ends at silence");
  // $EE sustains at $0B (docs/36 5: "ends, sustained, at $0B"). Pattern $EE is index 0x0E.
  checkEq(patterns[0x0E * 32 + 31], 0x0B, "pattern $EE sustains at $0B");
  // The disassembly's own observation: no duty bits anywhere in the envelope tables.
  for (std::size_t i = 0; i < patterns.size(); ++i) {
    if (patterns[i] > 0x0F) {
      check(false, "envelope pattern byte " + std::to_string(i) + " exceeds $0F");
      break;
    }
  }
}

// ---------------------------------------------------------------------------------------------
// 2. The envelope traversal is the driver's law.
// ---------------------------------------------------------------------------------------------

void envelopeTests() {
  std::printf(" envelope traversal\n");
  // Pattern $E0, speed index 7 ($0C = 1.5 steps/frame): position = floor(1.5 * steps), capped 31.
  // Position 3 sits on E0's THIRD entry, which is $0E (the table repeats each value in pairs).
  checkEq(ff1EnvelopeVolumeAt(0, 7, 0), 0x0F, "E0 at step 0 is full volume");
  checkEq(ff1EnvelopeVolumeAt(0, 7, 2), 0x0E, "E0 at step 2 sits at position 3");
  checkEq(ff1EnvelopeVolumeAt(0, 7, 16), 0x03, "E0 at step 16 sits at position 24");
  checkEq(ff1EnvelopeVolumeAt(0, 7, 21), 0x00, "E0 at step 21 reaches silence");
  checkEq(ff1EnvelopeVolumeAt(0, 7, 100), 0x00, "E0 stays at the sustained last entry");
  // Speed index 0 ($80 = 16 steps/frame): one frame is half the table.
  checkEq(ff1EnvelopeVolumeAt(0, 0, 1), 0x07, "E0 at 16 steps/frame reaches position 16");
  checkEq(ff1EnvelopeVolumeAt(0, 0, 2), 0x00, "E0 at 16 steps/frame ends at step 2");
  // A zero speed freezes the envelope at its first entry.
  checkEq(ff1EnvelopeVolumeAt(0, 14, 50), 0x0F, "a frozen envelope holds its first entry");
  // Pattern $E4 (F->8->F) at speed index 3 ($30 = 6 steps/frame): ONE frame advances six
  // positions, and eight frames are long past the $1F cap — full volume, sustained.
  checkEq(ff1EnvelopeVolumeAt(4, 3, 1), 0x0C, "E4 at step 1 sits at position 6");
  checkEq(ff1EnvelopeVolumeAt(4, 3, 8), 0x0F, "E4 is capped at its sustained full volume by step 8");
  // Out-of-range guards fail closed.
  checkEq(ff1EnvelopeVolumeAt(16, 7, 0), 0x00, "an out-of-range pattern is silence");
}

// ---------------------------------------------------------------------------------------------
// 3. The walk.
// ---------------------------------------------------------------------------------------------

void walkTests() {
  std::printf(" walk\n");

  // --- A: notes, rests, tempo, octave, end --------------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // CPU $8100: tempo $F9 (table 0), octave $D8, C with length 5, rest 3, C# with length $B, end.
    const std::uint8_t stream[] = {0xF9, 0xD8, 0x05, 0xC3, 0x1B, 0xFF};
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x100 + i] = stream[i];
    const auto result = decodeFf1Track(bank, cpu(0x100), Ff1Channel::Square1);
    check(result.ok(), "fixture A decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    checkEq(track.notes.size(), 2, "fixture A has two notes");
    if (track.notes.size() == 2) {
      checkEq(track.notes[0].tick, 0, "fixture A note 1 starts at tick 0");
      checkEq(track.notes[0].key, 48, "fixture A note 1 is C3 (key 48)");
      checkEq(track.notes[0].lengthFrames, 0x90, "fixture A note 1 is 144 frames (table 0, code 5)");
      checkEq(track.notes[1].tick, 0x90 + 0x18, "fixture A note 2 starts after note+rest");
      checkEq(track.notes[1].key, 49, "fixture A note 2 is C#3");
      checkEq(track.notes[1].lengthFrames, 0x18, "fixture A note 2 is 24 frames (table 0, code B)");
    }
    check(track.reachedEnd, "fixture A reaches $FF");
    check(!track.loopsForever, "fixture A does not loop");
    checkEq(track.endTick, 0x90 + 0x18 + 0x18, "fixture A end tick");
    checkEq(track.tempoTable, 0, "fixture A tempo table");
    checkEq(track.octave, 0, "fixture A octave");
  }

  // --- B: per-channel tempo independence ----------------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // sq1: tempo $F9 (table 0) then C code 0 (192 frames); sq2: tempo $FB (table 2) then C code 0
    // (144 frames); tri: no tempo command at all — the model's default is table 0 (192 frames),
    // which matches the driver's zeroed RAM. The same note byte, three different clocks. Code 0
    // is the pair where tables 0 and 2 actually differ (192 vs 144).
    const std::uint8_t sq1[] = {0xF9, 0x00, 0xFF};
    const std::uint8_t sq2[] = {0xFB, 0x00, 0xFF};
    const std::uint8_t tri[] = {0x00, 0xFF};
    for (std::size_t i = 0; i < sizeof(sq1); ++i) bank[0x200 + i] = sq1[i];
    for (std::size_t i = 0; i < sizeof(sq2); ++i) bank[0x210 + i] = sq2[i];
    for (std::size_t i = 0; i < sizeof(tri); ++i) bank[0x220 + i] = tri[i];
    const auto t1 = decodeFf1Track(bank, cpu(0x200), Ff1Channel::Square1);
    const auto t2 = decodeFf1Track(bank, cpu(0x210), Ff1Channel::Square2);
    const auto t3 = decodeFf1Track(bank, cpu(0x220), Ff1Channel::Triangle);
    check(t1.ok() && t2.ok() && t3.ok(), "fixture B decodes");
    if (t1.ok() && t2.ok() && t3.ok()) {
      checkEq((*t1).notes[0].lengthFrames, 0xC0, "sq1 note is 192 frames (table 0)");
      checkEq((*t2).notes[0].lengthFrames, 0x90, "sq2 note is 144 frames (table 2)");
      checkEq((*t3).notes[0].lengthFrames, 0xC0, "tri note defaults to table 0");
    }
  }

  // --- C: a counted loop replays n+1 times; an outer $D0 stops the walk ---------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // Layout at $8300: tempo, note (C code 4), counted loop $D2 back to the note (plays 3),
    // rest, then $D0 back to the note — the song's infinite loop. The counted loop's counter
    // must RE-ARM on each outer pass (docs/36 2.2: one counter per channel, re-armed at 0).
    const std::size_t base = 0x300;
    const std::uint8_t stream[] = {
        0xF9,                   // tempo table 0
        0x04,                   // note C, length code 4 = 12 frames   <- loop target
        0xD2, 0x00, 0x00,       // counted loop x2 back to the note (lo/hi patched below)
        0xC4,                   // rest, 12 frames
        0xD0, 0x00, 0x00,       // infinite loop back to the note       (lo/hi patched below)
    };
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[base + i] = stream[i];
    const std::uint16_t noteAddr = cpu(base + 1);
    // The `$D2` sits at stream index 2, so its operand bytes are at base+3 and base+4; the `$D0`
    // at index 6 has them at base+7 and base+8. Both point back at the note (absolute CPU).
    bank[base + 3] = static_cast<std::uint8_t>(noteAddr & 0xFF);
    bank[base + 4] = static_cast<std::uint8_t>(noteAddr >> 8);
    bank[base + 7] = static_cast<std::uint8_t>(noteAddr & 0xFF);
    bank[base + 8] = static_cast<std::uint8_t>(noteAddr >> 8);

    const auto result = decodeFf1Track(bank, cpu(base), Ff1Channel::Square1);
    check(result.ok(), "fixture C decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    check(track.loopsForever, "fixture C stops at the infinite loop");
    check(!track.reachedEnd, "fixture C never reaches $FF");
    checkEq(track.loopEdges.size(), 2, "fixture C records both loop edges once each");
    if (track.loopEdges.size() == 2) {
      checkEq(track.loopEdges[0].plays, 3, "counted $D2 plays its body 3 times (n+1)");
      check(!track.loopEdges[0].infinite, "the $D2 edge is not infinite");
      check(track.loopEdges[1].infinite, "the $D0 edge is infinite");
      checkEq(track.loopEdges[1].bodyBegin, noteAddr, "the $D0 returns to the note");
    }
    // Counted-loop replay: the note sounds 3 times per outer pass before the rest. The walk's
    // first outer pass therefore holds 3 notes, then the rest, then the $D0 jump replays — the
    // stop happens on the SECOND arrival at the $D0, i.e. during the second outer pass's counted
    // loop. Notes at the stop: pass 1 = 3, pass 2 = 3 - the walk stops when it returns to the
    // $D0, which is after pass 2's rest: 3 + 3 = 6 notes, and the walk never starts a third.
    checkEq(track.notes.size(), 6, "fixture C replays the counted body and stops on the second $D0");
    checkEq(track.loopDest, noteAddr, "fixture C loop destination");
    // Ticks: pass 1 = 3 notes x12 + rest 12 = 48; pass 2 reaches the $D0 again at tick 48+48=96.
    checkEq(track.loopTick, 96, "fixture C's wrap lands at tick 96");
  }

  // --- D: a bugged octave decodes notes with key -1 -----------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    const std::uint8_t stream[] = {0xDC, 0x05, 0xFF};  // octave $DC (=4), note C, end
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x400 + i] = stream[i];
    const auto result = decodeFf1Track(bank, cpu(0x400), Ff1Channel::Square1);
    check(result.ok(), "fixture D decodes");
    if (result.ok()) {
      checkEq((*result).notes.size(), 1, "fixture D has its note");
      checkEq((*result).notes[0].key, -1, "fixture D's note has no representable pitch");
      checkEq((*result).buggedNotes, 1, "fixture D counts its bugged note");
      checkEq((*result).octave, 4, "fixture D's octave state is the bugged one");
      check((*result).diagnostics.size() > 0, "fixture D carries a diagnostic");
    }
  }

  // --- E: envelope state and the $F0-$F7 no-ops ---------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    const std::uint8_t stream[] = {0xF8, 0x07, 0xE4, 0xF0, 0xF5, 0x05, 0xFF};
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x500 + i] = stream[i];
    const auto result = decodeFf1Track(bank, cpu(0x500), Ff1Channel::Square1);
    check(result.ok(), "fixture E decodes");
    if (result.ok()) {
      const auto& track = *result;
      checkEq(track.envPattern, 4, "fixture E envelope pattern $E4");
      checkEq(track.envSpeedIndex, 7, "fixture E envelope speed index 7");
      checkEq(track.notes.size(), 1, "fixture E's F0/F5 no-ops are consumed without notes");
      std::size_t nops = 0;
      for (const auto& event : track.events) {
        if (event.mnemonic == std::string("NOP")) ++nops;
      }
      checkEq(nops, 2, "both $F0 and $F5 decode as NOPs");
    }
  }

  // --- F: decodeFf1Song validates pointers and ids ------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    const std::uint8_t stream[] = {0xF9, 0x05, 0xFF};
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x600 + i] = stream[i];
    const std::array<std::uint16_t, 3> offsets = {cpu(0x600), cpu(0x600), cpu(0x600)};
    const auto song = decodeFf1Song(bank, offsets, 1);
    check(song.ok(), "fixture F decodes as track 1");
    if (song.ok()) {
      checkEq((*song).tracks.size(), 3, "fixture F has three tracks");
      checkEq((*song).noteCount, 3, "fixture F counts one note per track");
      checkEq((*song).trackNumber, 1, "fixture F track number");
    }
    check(!decodeFf1Song(bank, offsets, 0).ok(), "track 0 is rejected");
    check(!decodeFf1Song(bank, offsets, 25).ok(), "track 25 is rejected");
    const std::array<std::uint16_t, 3> bad = {0x1234, cpu(0x600), cpu(0x600)};
    check(!decodeFf1Song(bank, bad, 1).ok(), "a pointer outside the bank window is rejected");
  }
}

}  // namespace

int main() {
  std::printf("nes_ff1: FF1 (NES) decoder\n");
  tableTests();
  envelopeTests();
  walkTests();
  std::printf("nes_ff1: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
