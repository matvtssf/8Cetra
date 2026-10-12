// Unit test for the Final Fantasy II (NES, 1988) music decoder (docs/37).
//
//  1. THE DURATION TABLE IS THE DRIVER'S (whole = 96 ticks; docs/37 §2.2) and the tempo laws
//     round-trip (BPM = 2 * operand; tick = 75 / (60.0988 * operand) seconds).
//  2. THE ENVELOPE DECODERS read Quantam's own dumps: volume `$BD04`'s plain decay, the loop
//     byte, and pitch `$BEC7`'s delayed vibrato (sign-magnitude: 9 = -1, 8 = 0).
//  3. THE WALK on synthetic streams: notes/ties/rests on the fixed table, the global tempo,
//     per-channel volume, the `$F6` instrument payload, counted `FC` loops with the driver's
//     wrap-to-255 semantics, the `FD` odd break, the `FE`-onto-visited-control cycle stop, and
//     `$FF` termination.
//  4. THE SONG LEVEL: pointer-table indexing, absent channels ($FFFF), and the triangle
//     volume-corruption diagnostic.
//
// Fixture-free: every stream is built inside the test.

#include "akseq/codec/nes/nes_ff2.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using akseq::codec::nes::decodeFf2PitchEnvelope;
using akseq::codec::nes::decodeFf2Song;
using akseq::codec::nes::decodeFf2Track;
using akseq::codec::nes::decodeFf2VolumeEnvelope;
using akseq::codec::nes::ff2Durations;
using akseq::codec::nes::ff2TempoToBpm;
using akseq::codec::nes::ff2TickSeconds;
using akseq::codec::nes::Ff2Channel;
using akseq::codec::nes::kFf2BankBase;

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

void checkClose(double actual, double expected, double tolerance, const std::string& message) {
  ++g_checks;
  const double difference = actual > expected ? actual - expected : expected - actual;
  if (difference > tolerance) {
    ++g_failures;
    std::printf("  FAIL: %s (actual %.3f, expected %.3f)\n", message.c_str(), actual, expected);
  }
}

std::vector<std::uint8_t> makeBank() { return std::vector<std::uint8_t>(0x4000, 0x00); }

std::uint16_t cpu(std::size_t index) { return static_cast<std::uint16_t>(kFf2BankBase + index); }

void tableTests() {
  std::printf(" tables\n");
  const auto durations = ff2Durations();
  checkEq(durations.size(), 16, "one fixed duration table of sixteen");
  checkEq(durations[0], 96, "whole note is 96 ticks");
  checkEq(durations[5], 24, "quarter note is 24 ticks");
  checkEq(durations[15], 1, "shortest duration is 1 tick");
  // The tempo laws (docs/37 2.4): BPM = 2 * operand; one tick is a frame at the default 75.
  constexpr double kFrame = 1.0 / 60.0988;
  checkEq(std::llround(ff2TempoToBpm(75)), 150, "default operand 75 is 150 BPM");
  checkEq(std::llround(ff2TempoToBpm(52)), 104, "operand 52 is 104 BPM (Main Theme)");
  const double tick75 = ff2TickSeconds(75);
  check(tick75 > kFrame * 0.999 && tick75 < kFrame * 1.001,
        "at the default tempo one tick is one NTSC frame");
}

void envelopeTests() {
  std::printf(" envelope decoders\n");
  std::vector<std::uint8_t> bank = makeBank();
  // A plain decay (docs/37's $BD04 shape): 15 for 2, 14 for 2, ... 0 for 1, end.
  {
    const std::size_t at = 0x100;
    bank[at + 0] = 0x2F; bank[at + 1] = 0x2E; bank[at + 2] = 0x10; bank[at + 3] = 0x00;
    const auto env = decodeFf2VolumeEnvelope(bank, cpu(at));
    check(env.ok(), "volume envelope decodes");
    if (env.ok()) {
      check((*env).present, "volume envelope present");
      checkEq((*env).steps.size(), 3, "three steps");
      if ((*env).steps.size() == 3) {
        checkEq((*env).steps[0].value, 15, "step 0 value 15");
        checkEq((*env).steps[0].waitFrames, 2, "step 0 waits 2 frames");
        checkEq((*env).steps[2].value, 0, "step 2 value 0");
      }
      checkEq((*env).loopOffset, -1, "no loop");
    }
  }
  // A loop byte at the second step: 15:1, 15:2, then loop back 2 bytes (to the first).
  {
    const std::size_t at = 0x120;
    bank[at + 0] = 0x1F; bank[at + 1] = 0x2F; bank[at + 2] = 0x02;  // wait 0 is the loop byte $02
    const auto env = decodeFf2VolumeEnvelope(bank, cpu(at));
    check(env.ok(), "looping volume envelope decodes");
    if (env.ok()) {
      checkEq((*env).steps.size(), 2, "two steps before the loop");
      checkEq((*env).loopOffset, 0, "the loop returns to the envelope's first byte");
    }
  }
  // AN FF2 PITCH ENVELOPE ENTRY IS ONE BYTE: `LLLL nooo` — high nibble = frames to wait, bit 3 of
  // the low nibble = the sign, bits 0-2 = the magnitude in period units. Read out of the driver's own
  // stepper (bank $0D `$9BB6`; nes_ff2.h quotes it), where `$9BE8 INC $6F16,X` is the one-byte step.
  //
  // THE FIXTURES BELOW ARE THE GAME'S REAL BYTES. The two-byte reading this replaces made (+9, +32)
  // out of `F0 49 41 02`, i.e. a 32-unit amplitude where the driver makes a 1-unit one, so every FF2
  // import carried a maximum-depth vibrato at the wrong rate.
  {
    const std::size_t at = 0x140;
    // $BEC7, the most-used vibrato in the game: "+0 for 15 frames, -1 for 4, +1 for 4, loop".
    const std::uint8_t example[] = {0xF0, 0x49, 0x41, 0x02, 0x00};
    for (std::size_t i = 0; i < sizeof(example); ++i) bank[at + i] = example[i];
    const auto env = decodeFf2PitchEnvelope(bank, cpu(at));
    check(env.ok(), "the driver's own vibrato envelope decodes");
    if (env.ok()) {
      checkEq((*env).steps.size(), 3, "three entries, then the loop byte");
      if ((*env).steps.size() == 3) {
        checkEq((*env).steps[0].delta, 0, "`F0` is the arming delay: offset zero");
        checkEq((*env).steps[0].waitFrames, 15, "held for 15 frames");
        checkEq((*env).steps[1].delta, -1, "`49` is -1: bit 3 set, magnitude 1");
        checkEq((*env).steps[1].waitFrames, 4, "held 4 frames");
        checkEq((*env).steps[2].delta, 1, "`41` is +1");
        checkEq((*env).steps[2].waitFrames, 4, "held 4 frames");
      }
      checkEq((*env).loopOffset, 1, "`02` loops back two bytes, to the second entry");
    }
  }
  // THE MAGNITUDE IS THREE BITS, so an entry's offset cannot exceed 7 either way - which is the
  // property the two-byte reading broke. `17` = wait 1, +7; `1F` = wait 1, -7.
  {
    const std::size_t at = 0x160;
    const std::uint8_t example[] = {0x17, 0x1F, 0x00};
    for (std::size_t i = 0; i < sizeof(example); ++i) bank[at + i] = example[i];
    const auto env = decodeFf2PitchEnvelope(bank, cpu(at));
    check(env.ok(), "the magnitude extremes decode");
    if (env.ok() && (*env).steps.size() == 2) {
      checkEq((*env).steps[0].waitFrames, 1, "wait 1 frame");
      checkEq((*env).steps[0].delta, 7, "`17` is +7, the largest positive magnitude");
      checkEq((*env).steps[1].delta, -7, "`1F` is -7, the largest negative");
    }
  }
  // A LOOP BYTE is a zero high nibble with a nonzero low nibble, and it returns into the envelope.
  {
    const std::size_t at = 0x180;
    const std::uint8_t example[] = {0x14, 0x14, 0x02, 0x00};
    for (std::size_t i = 0; i < sizeof(example); ++i) bank[at + i] = example[i];
    const auto env = decodeFf2PitchEnvelope(bank, cpu(at));
    check(env.ok(), "the looping pitch envelope decodes");
    if (env.ok()) {
      checkEq((*env).steps.size(), 2, "two entries before the loop byte");
      checkEq((*env).loopOffset, 0, "`02` returns to the envelope's first byte");
    }
  }
  // $00 ends the envelope wherever it appears.
  {
    const std::size_t at = 0x1A0;
    const std::uint8_t example[] = {0x11, 0x00};
    for (std::size_t i = 0; i < sizeof(example); ++i) bank[at + i] = example[i];
    const auto env = decodeFf2PitchEnvelope(bank, cpu(at));
    check(env.ok() && (*env).steps.size() == 1, "one entry, then the terminator");
  }
  // $FFFF is "none" and is not an error.
  {
    const auto env = decodeFf2VolumeEnvelope(bank, 0xFFFF);
    check(env.ok() && !(*env).present, "$FFFF decodes as absent");
  }
}

void walkTests() {
  std::printf(" walk\n");

  // --- A: notes, ties, rests, tempo, volume, octave, end -------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // E0 34 (104 BPM), F0 (octave 0), 05 (C2, 96 ticks), D2 (tie, +2), C4 (rest, 4), E5 (volume
    // 5), 1B (C#2, length B = 12), FF. FF2 ties are $D0-$DF.
    const std::uint8_t stream[] = {0xE0, 0x34, 0xF0, 0x05, 0xD2, 0xC4, 0xE5, 0x1B, 0xFF};
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x100 + i] = stream[i];
    const auto result = decodeFf2Track(bank, cpu(0x100), Ff2Channel::Square1);
    check(result.ok(), "fixture A decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    checkEq(track.notes.size(), 2, "fixture A has two notes");
    if (track.notes.size() == 2) {
      checkEq(track.notes[0].key, 36, "octave 0 C is key 36 (C2)");
      // The tie extends the sounding note: 24 (code 5) + 48 (the tie's code 2) = 72.
      checkEq(track.notes[0].lengthTicks, 72, "the tie extends note 1 to 72 ticks");
      checkEq(track.notes[0].tick, 0, "note 1 starts at tick 0");
      checkEq(track.notes[1].key, 37, "note 2 is C#2");
      checkEq(track.notes[1].tick, 24 + 48 + 32, "note 2 starts after the tie and the rest");
    }
    checkEq(track.tempoOperand, 0x34, "fixture A tempo operand");
    checkEq(track.channelVolume, 5, "fixture A channel volume");
    check(track.reachedEnd, "fixture A reaches $FF");
    checkEq(track.endTick, 24 + 48 + 32 + 6, "fixture A end tick (length $0B = 6)");
  }

  // --- B: the $F6 instrument payload and the triangle trap -----------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // Square 1: F6 ctrl=$B0, vol env at $BD04, pitch env at $BEC7.
    const std::uint8_t sq1[] = {0xF6, 0xB0, 0x04, 0xBD, 0xC7, 0xBE, 0xFF};
    for (std::size_t i = 0; i < sizeof(sq1); ++i) bank[0x200 + i] = sq1[i];
    // Triangle: F6 with $FF volume but a real pitch envelope — and a rogue volume address to
    // exercise the alias diagnostic.
    const std::uint8_t tri[] = {0xF6, 0x80, 0x04, 0xBD, 0xFF, 0xFF, 0xFF};
    for (std::size_t i = 0; i < sizeof(tri); ++i) bank[0x210 + i] = tri[i];
    const auto r1 = decodeFf2Track(bank, cpu(0x200), Ff2Channel::Square1);
    const auto r2 = decodeFf2Track(bank, cpu(0x210), Ff2Channel::Triangle);
    check(r1.ok() && r2.ok(), "fixture B decodes");
    if (r1.ok()) {
      checkEq((*r1).instrument.ctrl, 0xB0, "fixture B ctrl byte");
      checkEq((*r1).instrument.volumeEnvelope, 0xBD04, "fixture B volume envelope address");
      checkEq((*r1).instrument.pitchEnvelope, 0xBEC7, "fixture B pitch envelope address");
      checkEq((*r1).notesBeforeInstrument, 0, "no notes before the $F6");
    }
    if (r2.ok()) {
      check((*r2).diagnostics.size() > 0, "the triangle's rogue volume address is diagnosed");
    }
  }

  // --- C1: the counted loop replays under its counter; the FE cycle stops the walk -----------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // F8 (arm 2) at $301, two notes, FC back to the body start (the Main Theme's `FC 0A A0`
    // shape), FE back onto the F8 itself — the song loop, where the walk stops.
    const std::size_t base = 0x300;
    const std::uint8_t stream[] = {
        0xF0,                   // octave 0
        0xF8,                   // arm 2                                        <- FE's target
        0x05, 0x05,             // two notes (C, C), 96 ticks each              <- FC's target
        0xFC, 0x02, 0x83,       // decrement; jump to $8302 (the body start) while non-zero
        0xFE, 0x01, 0x83,       // goto $8301 (the F8 itself): the song loop -> the walk stops
        0xFF,                   // never reached on the walked pass
    };
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[base + i] = stream[i];
    const auto result = decodeFf2Track(bank, cpu(base), Ff2Channel::Square1);
    check(result.ok(), "fixture C1 decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    check(track.loopsForever, "fixture C1 stops at the FE cycle");
    check(!track.reachedEnd, "fixture C1 never reaches $FF on the walked pass");
    checkEq(track.loopDest, cpu(base + 1), "fixture C1's cycle closes onto the F8");
    // Driver-exact replay: pass 1 plays the two notes, FC 2->1 jumps, pass 2 plays them again,
    // FC 1->0 falls through, FE closes the cycle. Four notes, 384 ticks.
    checkEq(track.notes.size(), 4, "fixture C1 replays the body once (2 + 2 notes)");
    // The body's notes are code 5 = 24 ticks each (FF2's table), so four of them are 96.
    checkEq(track.endTick, 4 * 24, "fixture C1's walked timeline covers four notes");
    std::size_t ends = 0;
    for (const auto& edge : track.loopEdges) {
      if (edge.kind == akseq::codec::nes::Ff2LoopEdge::Kind::End) ++ends;
    }
    checkEq(ends, 1, "the FC edge is recorded once");
  }

  // --- C2: the odd break ends the loop and jumps to the tail ---------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // F8 (arm 2), note, FD (2 = even -> fall through), FC back to the note, note, FD (1 = odd ->
    // END the loop and jump to the tail), FF. This is the Main Theme's "different second pass".
    const std::size_t base = 0x380;
    const std::uint8_t stream[] = {
        0xF8,                   // arm 2
        0x05,                   // note                                          <- FC's target
        0xFD, 0x88, 0x83,       // odd break -> the tail at $8388
        0xFC, 0x81, 0x83,       // decrement; jump to $8381 (the note) while non-zero
        0xFF,                   // the tail
    };
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[base + i] = stream[i];
    const auto result = decodeFf2Track(bank, cpu(base), Ff2Channel::Square1);
    check(result.ok(), "fixture C2 decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    // Pass 1: note (96), FD sees 2 (even) -> fall through, FC 2->1 -> jump; pass 2: note, FD sees
    // 1 (odd) -> END the loop and jump to the tail; $FF.
    check(track.reachedEnd, "fixture C2 reaches the tail's $FF");
    check(!track.loopsForever, "fixture C2's walk terminates normally");
    checkEq(track.notes.size(), 2, "fixture C2 plays the body twice");
    bool oddJumped = false;
    for (const auto& edge : track.loopEdges) {
      if (edge.kind == akseq::codec::nes::Ff2LoopEdge::Kind::OddBreak &&
          edge.destOffset == cpu(base + 8)) {
        oddJumped = true;
      }
    }
    check(oddJumped, "fixture C2 records the odd break to the tail");
    // The body's notes are code 5 = 24 ticks; two plays = 48.
    checkEq(track.endTick, 2 * 24, "fixture C2's timeline covers both plays");
  }

  // --- D: the FE cycle stop, isolated --------------------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // FE at $402 jumping to $401 (a control byte? no — a note). The cycle must be detected by the
    // GOTO's own revisit, so make the destination a GOTO: FE $404 -> $401; $401 is FE $402...
    const std::uint8_t stream[] = {0xFE, 0x04, 0x84, 0xFF, 0xFE, 0x00, 0x84};
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x400 + i] = stream[i];
    // $400: FE -> $8404; $404: FE -> $8400 (the first FE, already processed) -> the cycle closes.
    const auto result = decodeFf2Track(bank, cpu(0x400), Ff2Channel::Square1);
    check(result.ok(), "fixture D decodes");
    if (result.ok()) {
      check((*result).loopsForever, "fixture D stops at the goto cycle");
      // The cycle closes when a goto targets already-processed control code: FE@$8404 jumps to
      // $8400 (the first FE), so that is the recorded destination.
      checkEq((*result).loopDest, cpu(0x400), "fixture D's cycle destination");
    }
  }

  // --- E: song level — pointer table, absent channels, id validation -------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // The pointer table at $9E0D (bank offset 0x1E0D): entry 0 -> header at $8300 with all three
    // $FFFF (the Silence track); entry 1 -> header at $8310 with three real streams.
    const std::size_t table = 0x1E0D;
    bank[table + 0] = 0x00; bank[table + 1] = 0x83;              // entry 0: header $8300
    bank[table + 2] = 0x10; bank[table + 3] = 0x83;              // entry 1: header $8310
    for (std::size_t i = 0; i < 6; ++i) bank[0x300 + i] = 0xFF;  // silence header: all absent
    bank[0x310 + 0] = 0x20; bank[0x310 + 1] = 0x83;              // sq1 stream at $8320
    bank[0x310 + 2] = 0xFF; bank[0x310 + 3] = 0xFF;              // sq2 absent
    bank[0x310 + 4] = 0x30; bank[0x310 + 5] = 0x83;              // tri stream at $8330
    bank[0x320 + 0] = 0xF0; bank[0x320 + 1] = 0x05; bank[0x320 + 2] = 0xFF;
    bank[0x330 + 0] = 0xF0; bank[0x330 + 1] = 0x05; bank[0x330 + 2] = 0xFF;
    const auto song = decodeFf2Song(bank, 0);
    check(song.ok(), "fixture E track 0 decodes");
    if (song.ok()) {
      checkEq((*song).tracks.size(), 3, "three tracks");
      check(!(*song).tracks[0].present, "the silence track's square 1 is absent");
      checkEq((*song).noteCount, 0, "the silence track has no notes");
    }
    const auto song1 = decodeFf2Song(bank, 1);
    check(song1.ok(), "fixture E track 1 decodes");
    if (song1.ok()) {
      check((*song1).tracks[0].present, "square 1 present");
      check(!(*song1).tracks[1].present, "square 2 absent");
      checkEq((*song1).noteCount, 2, "two notes total");
    }
    check(!decodeFf2Song(bank, 31).ok(), "track 31 is rejected");
  }
}

}  // namespace

int main() {
  std::printf("nes_ff2: FF2 (NES) decoder\n");
  tableTests();
  envelopeTests();
  walkTests();
  std::printf("nes_ff2: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
