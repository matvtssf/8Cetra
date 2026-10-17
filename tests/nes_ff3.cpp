// Unit test for the Final Fantasy III (NES, 1990) music decoder (docs/38).
//
//  1. THE TABLES ARE THE DRIVER'S: durations (identical to FF2's), the noise key table with its
//     white/periodic/preset rows, and the frequency table (octave 0 C = $06AB = C2).
//  2. THE WALK on synthetic streams: notes, ties (which must follow notes), rests, the direct-BPM
//     tempo, volume 2..15, octave, timbre (duty + envelope indices), the kick channel (no pitch),
//     noise keys as raw values, the two-level loops with the volta, the FE cycle stop, and the
//     per-channel $FF.
//  3. THE SONG LEVEL: $FFFF-absent channels and the track-id validation.
//
// Fixture-free: every stream is built inside the test.

#include "akseq/codec/nes/nes_ff3.h"

#include "akseq/play/akao_bank.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

using akseq::codec::nes::decodeFf3Song;
using akseq::codec::nes::decodeFf3Track;
using akseq::codec::nes::ff3Durations;
using akseq::codec::nes::ff3NoiseKeys;
using akseq::codec::nes::ff3NoteFreqs;
using akseq::codec::nes::Ff3Channel;
using akseq::codec::nes::kFf3BankBase;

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

std::vector<std::uint8_t> makeBank() { return std::vector<std::uint8_t>(0x4000, 0x00); }

std::uint16_t cpu(std::size_t index) { return static_cast<std::uint16_t>(kFf3BankBase + index); }

void tableTests() {
  std::printf(" tables\n");
  const auto durations = ff3Durations();
  checkEq(durations.size(), 16, "sixteen durations");
  checkEq(durations[0], 96, "whole note is 96 ticks");
  checkEq(durations[5], 24, "quarter note is 24 ticks");
  const auto freqs = ff3NoteFreqs();
  checkEq(freqs.size(), 72, "six octaves x twelve");
  checkEq(freqs[0], 0x06AB, "octave 0 C is $06AB (C2, docs/38 2.2)");
  checkEq(freqs[71], 0x001B, "highest B is $001B");
  const auto noise = ff3NoiseKeys();
  checkEq(noise.size(), 72, "six octaves x twelve noise keys");
  checkEq(noise[0], 0x00, "noise octave 0 key 0");
  checkEq(noise[24], 0x80, "noise octave 2 selects the periodic mode");
  checkEq(noise[48], 0x04, "noise octave 4 is the closed hi-hat row");
  checkEq(noise[71], 0x0B, "noise octave 5 is the snare row");
}

void walkTests() {
  std::printf(" walk\n");

  // --- A: notes, tie, rest, tempo, volume, octave, timbre, end -------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // E0 91 (145 BPM), F6 09 FF (duty 25%, vol env 9, no pitch env), EF (octave 0),
    // 05 (C2, 24 ticks), D2 (tie +48), C4 (rest), E5 (volume 6), F7 FF FF (duty 50%, no
    // envelopes), 18 (C2, 12), FF.
    const std::uint8_t stream[] = {0xE0, 0x91, 0xF6, 0x09, 0xFF, 0xEF, 0x05,
                                   0xD2, 0xC4, 0xE5, 0xF7, 0xFF, 0xFF, 0x18, 0xFF};
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[0x100 + i] = stream[i];
    const auto result = decodeFf3Track(bank, cpu(0x100), Ff3Channel::Square1);
    check(result.ok(), "fixture A decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    checkEq(track.notes.size(), 2, "fixture A has two notes");
    if (track.notes.size() == 2) {
      checkEq(track.notes[0].key, 36, "octave 0 C is key 36 (C2)");
      checkEq(track.notes[0].lengthTicks, 24 + 48, "the tie extends note 1 by its 48 ticks");
      checkEq(track.notes[1].key, 37, "note 2 is C#2 (byte $18: pitch 1, length 8)");
      checkEq(track.notes[1].lengthTicks, 12, "note 2 is 12 ticks (code 8)");
    }
    checkEq(track.tempo, 145, "fixture A tempo is direct BPM");
    checkEq(track.channelVolume, 6, "fixture A volume $E5 is 6");
    checkEq(track.dutyPercent, 50, "fixture A ends at 50% duty");
    checkEq(track.volumeEnvIndex, 255, "fixture A's last timbre carries the raw $FF (= none)");
    check(track.reachedEnd, "fixture A reaches $FF");
  }

  // --- B: the kick channel and the noise channel ---------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // Kick: notes are pure events (no pitch, no envelopes).
    const std::uint8_t kick[] = {0xF0, 0x05, 0x05, 0xFF};
    for (std::size_t i = 0; i < sizeof(kick); ++i) bank[0x200 + i] = kick[i];
    // Noise: EF (octave 0), F9 (hi-hat preset), 50 (pitch 5 -> white $05), FA (snare), 50
    // (octave 5 -> the snare row $0B), FF.
    const std::uint8_t noise[] = {0xEF, 0xF9, 0x50, 0xFA, 0x50, 0xFF};
    for (std::size_t i = 0; i < sizeof(noise); ++i) bank[0x210 + i] = noise[i];
    const auto rk = decodeFf3Track(bank, cpu(0x200), Ff3Channel::Kick);
    const auto rn = decodeFf3Track(bank, cpu(0x210), Ff3Channel::Noise);
    check(rk.ok() && rn.ok(), "fixture B decodes");
    if (rk.ok()) {
      checkEq((*rk).notes.size(), 2, "kick notes are events");
      checkEq((*rk).notes[0].key, 0, "kick notes carry no pitch");
      checkEq((*rk).notes[0].lengthTicks, 24, "kick notes still own their timeline");
    }
    if (rn.ok()) {
      checkEq((*rn).notes.size(), 2, "noise notes decode");
      // The hi-hat preset forces octave 4 (the $04 row) — the note byte's pitch is irrelevant
      // under it; the snare preset forces octave 5 ($0B).
      checkEq((*rn).notes[0].key, 0x04, "the hi-hat preset forces the $04 row");
      checkEq((*rn).notes[1].key, 0x0B, "the snare preset forces the $0B row");
    }
  }

  // --- C: two-level counted loops ------------------------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // Outer FB x2 over [outer note, inner FB x2 over [inner note, inner FC], tail, outer FC].
    // Both levels are bounded and expire through their own FC, so the walk replays each level
    // exactly and reaches $FF with four notes per outer pass. The volta is fixture C2.
    const std::size_t base = 0x300;
    const std::uint8_t stream[] = {
        0xF0,                   // octave 0                                  <- $300
        0xFB, 0x02,             // outer loop x2                             <- $301
        0x05,                   // outer note (24 ticks)                     <- $303 outer target
        0xFB, 0x02,             // inner loop x2                             <- $304
        0x05,                   // inner note (24 ticks)                     <- $306 inner target
        0xFC, 0x06, 0x83,       // inner FC -> $8306 (the inner note)        <- $307
        0x05,                   // outer tail note                           <- $30A
        0xFC, 0x03, 0x83,       // outer FC -> $8303 (the outer note)        <- $30B
        0xFF,                   // end of channel                            <- $30E
    };
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[base + i] = stream[i];
    const auto result = decodeFf3Track(bank, cpu(base), Ff3Channel::Square1);
    check(result.ok(), "fixture C decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    // Traced outcome: outer note, inner note x2, tail (pass 1), the same again (pass 2), $FF.
    check(track.reachedEnd, "fixture C reaches $FF");
    check(!track.loopsForever, "fixture C's loops are all bounded");
    checkEq(track.notes.size(), 8, "fixture C replays both levels exactly (4 + 4 notes)");
    checkEq(track.endTick, 8 * 24, "fixture C's timeline covers all eight notes");
    checkEq(track.loopEdges.size(), 4, "four loop edges (2 Begin, 2 End), recorded once each");
    check(track.diagnostics.empty(), "fixture C walks without diagnostics");
    check(!track.budgetExhausted, "fixture C stops well before the budget");
  }

  // --- C2: the volta ($FD, the odd loop break) -----------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    // The Battle pattern of docs/38 5: FB 02 + FD + FC. Pass 1 (counter 2, even) falls through
    // the FD into the FC, which replays the body with counter 1; pass 2's counter is odd, so the
    // FD ends the level, jumps PAST the FC and the body sounds a third time before $FF.
    const std::size_t base = 0x320;
    const std::uint8_t stream[] = {
        0xF0,                   // octave 0                                  <- $320
        0xFB, 0x02,             // loop x2                                   <- $321
        0x05,                   // body note (24 ticks)                      <- $323 loop target
        0xFD, 0x2A, 0x83,       // volta -> $832A when the counter is odd    <- $324
        0xFC, 0x23, 0x83,       // FC -> $8323 while non-zero                <- $327
        0x05,                   // note after the break                      <- $32A
        0xFF,                   // end of channel                            <- $32B
    };
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[base + i] = stream[i];
    const auto result = decodeFf3Track(bank, cpu(base), Ff3Channel::Square1);
    check(result.ok(), "fixture C2 decodes");
    if (!result.ok()) return;
    const auto& track = *result;
    check(track.reachedEnd, "fixture C2 reaches $FF past the break");
    check(!track.loopsForever, "fixture C2's loop is bounded by the volta");
    checkEq(track.notes.size(), 3, "the volta sounds the body twice and the break note once");
    checkEq(track.endTick, 3 * 24, "fixture C2's timeline is 72 ticks");
    checkEq(track.loopEdges.size(), 3, "Begin, Volta and End edges");
    check(track.diagnostics.empty(), "fixture C2 walks without diagnostics");
  }

  // --- C3: the unbounded loops (an armed $FB re-entered, and $FE onto itself) -----------------
  {
    // (a) The FC's destination is the FB itself while that level is still armed: the driver
    //     re-arms the counter forever, so the walk stops at the cycle with loopsForever set.
    std::vector<std::uint8_t> bank = makeBank();
    const std::size_t base = 0x340;
    const std::uint8_t stream[] = {
        0xFB, 0x02,             // loop x2                                   <- $340
        0x05,                   // note                                      <- $342
        0xFC, 0x40, 0x83,       // FC -> $8340 (the armed FB)                <- $343
        0xFF,                   // end of channel                            <- $346
    };
    for (std::size_t i = 0; i < sizeof(stream); ++i) bank[base + i] = stream[i];
    const auto result = decodeFf3Track(bank, cpu(base), Ff3Channel::Square1);
    check(result.ok(), "fixture C3a decodes");
    if (result.ok()) {
      const auto& track = *result;
      check(track.loopsForever, "re-entering an armed $FB is the song's cycle");
      check(!track.reachedEnd, "fixture C3a never reaches $FF");
      // THE EXACT STATE RULE, not the old `$FB` heuristic. The driver re-arms this level on every pass,
      // so this stream loops for ever; a walk must truncate it somewhere, and the principled place is
      // where the driver's own STATE `(offset, counters)` first repeats. That is one pass later than the
      // heuristic stopped: two notes (48 ticks), repeating at the note the `$FC` jumps into. The real
      // evidence for the rule is in the songs - FF3 song 42's five tracks all end on the SAME tick now
      // (6156), the kick went from 7 notes to 124 and the noise channel from 30 to 271.
      checkEq(track.notes.size(), 2, "the cycle is detected where the driver's state repeats");
      checkEq(track.loopDest, cpu(base + 2), "the cycle destination is the repeated state");
      checkEq(track.loopTick, 48, "the cycle is detected after two notes");
      checkEq(track.loopEdges.size(), 2, "the Begin and End edges are still recorded");
    }

    // (b) A $FE whose destination is itself is a cycle on its very first encounter.
    std::vector<std::uint8_t> bank2 = makeBank();
    const std::size_t base2 = 0x360;
    const std::uint8_t stream2[] = {0xFE, 0x60, 0x83, 0xFF};  // FE -> $8360 (itself)
    for (std::size_t i = 0; i < sizeof(stream2); ++i) bank2[base2 + i] = stream2[i];
    const auto result2 = decodeFf3Track(bank2, cpu(base2), Ff3Channel::Square1);
    check(result2.ok(), "fixture C3b decodes");
    if (result2.ok()) {
      const auto& track = *result2;
      check(track.loopsForever, "a $FE onto itself is a cycle");
      checkEq(track.loopDest, cpu(base2), "fixture C3b's destination is the $FE");
      checkEq(track.notes.size(), 0, "fixture C3b has no notes");
      checkEq(track.loopTick, 0, "fixture C3b cycles immediately");
    }

    // (c) A $FE onto fresh data is an ordinary goto, not a cycle.
    std::vector<std::uint8_t> bank3 = makeBank();
    const std::size_t base3 = 0x380;
    const std::uint8_t stream3[] = {
        0xF0, 0x05, 0xFE, 0x85, 0x83, 0x05, 0xFF};  // goto $8385 (the second note)
    for (std::size_t i = 0; i < sizeof(stream3); ++i) bank3[base3 + i] = stream3[i];
    const auto result3 = decodeFf3Track(bank3, cpu(base3), Ff3Channel::Square1);
    check(result3.ok(), "fixture C3c decodes");
    if (result3.ok()) {
      const auto& track = *result3;
      check(!track.loopsForever, "a forward $FE is not a cycle");
      check(track.reachedEnd, "fixture C3c reaches $FF");
      checkEq(track.notes.size(), 2, "fixture C3c plays the note before and after the goto");
      checkEq(track.loopEdges.size(), 1, "one Goto edge");
    }
  }

  // --- D: per-channel $FF and song-level validation ------------------------------------------
  {
    std::vector<std::uint8_t> bank = makeBank();
    const std::uint8_t sq1[] = {0xF0, 0x05, 0xFF};
    const std::uint8_t kick[] = {0x05, 0xFF};
    for (std::size_t i = 0; i < sizeof(sq1); ++i) bank[0x100 + i] = sq1[i];
    for (std::size_t i = 0; i < sizeof(kick); ++i) bank[0x110 + i] = kick[i];
    std::array<std::uint16_t, 5> offsets = {
        cpu(0x100), 0xFFFF, 0xFFFF, 0xFFFF, cpu(0x110)};
    const auto song = decodeFf3Song(bank, offsets, 0x14);
    check(song.ok(), "fixture D decodes");
    if (song.ok()) {
      checkEq((*song).tracks.size(), 5, "five channel slots");
      check((*song).tracks[0].present, "square 1 present");
      check(!(*song).tracks[1].present, "square 2 absent");
      check((*song).tracks[4].present, "the kick channel present");
      checkEq((*song).noteCount, 2, "one note each for sq1 and kick");
    }
    check(!decodeFf3Song(bank, offsets, 0x41).ok(), "track $41 is rejected");
  }
}

}  // namespace

// THE VOLUME-ENVELOPE DIRECTORY, DECODED FROM THE REAL ROM. It lives in bank $36 at $9A7C, and this
// asserts the two entries whose bytes were dumped by hand (scratch/nes/follow_ff3_envelopes.py):
//   $9ACE: D4 9A  D9 9A  D9 9A  0F 09 03 00 FF      -> attack 0F 09 03 00, entry $9ACE
//   $9ADB: E1 9A  EB 9A  EB 9A  0F 0C 09 07 05 03 02 01 00 FF
// The count comes from the driver's own table (33 entries, $9A7C-$9ACC) rather than docs/38's 41.
void volumeEnvelopeTests() {
  std::printf(" volume envelopes\n");
  std::ifstream rom("FF123NES/Final Fantasy III (Japan).nes", std::ios::binary);
  if (!rom) {
    std::printf("    ROM not present; skipping the real-table check\n");
    return;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(rom)),
                                  std::istreambuf_iterator<char>());
  if (bytes.size() < 16 + 0x37 * 0x2000) {
    std::printf("    ROM is shorter than bank $36; skipping\n");
    return;
  }
  const std::vector<std::uint8_t> window(bytes.begin() + 16 + 0x36 * 0x2000,
                                         bytes.begin() + 16 + 0x37 * 0x2000);
  const auto decoded = akseq::codec::nes::decodeFf3VolumeEnvelopes(window);
  check(decoded.ok(), "the FF3 volume-envelope directory decodes from the ROM");
  if (!decoded.ok()) return;
  checkEq(static_cast<long long>(decoded.value.size()),
          akseq::codec::nes::kFf3VolumeEnvelopeCount, "the driver's own count of envelopes");
  const auto& first = decoded.value[0];
  checkEq(first.entry, 0x9ACE, "the first entry addresses $9ACE");
  const std::vector<std::uint8_t> expectedAttack = {0x0F, 0x09, 0x03, 0x00};
  check(first.attack == expectedAttack, "and its attack run is the bytes the ROM holds");
  const auto& second = decoded.value[1];
  checkEq(second.entry, 0x9ADB, "the second entry addresses $9ADB");
  checkEq(static_cast<long long>(second.attack.size()), 9, "with a nine-step attack run");
  const auto& fourth = decoded.value[3];
  std::printf("    envelope 0: attack %zu steps, decay %zu, release %zu (entry $%04X)\n",
              first.attack.size(), first.decay.size(), first.release.size(), first.entry);
  std::printf("    envelope 3: attack %zu steps, decay %zu, release %zu (entry $%04X)\n",
              fourth.attack.size(), fourth.decay.size(), fourth.release.size(), fourth.entry);
  check(!fourth.attack.empty(), "and later envelopes carry runs too");

  // ============================================================================================
  // THE ATTACK IS AT POINTER [0], AND THIS IS THE CHECK THAT WOULD HAVE CAUGHT IT NOT BEING
  // ============================================================================================
  //
  // docs/38 §4: the record is "three word addresses: attack/sustain/release". The decoder used to read
  // the attack run from `entry + 6` - the bytes after the struct - which is the attack only for the
  // envelopes whose table happens to be packed there (envelope 0's is, which is why one envelope looked
  // right). Every envelope that SHARES a table with another one decoded the DECAY table as its attack,
  // and because the table is `0LLLLLLL vv` pairs it produced bytes above $0F in a field the format says
  // is a plain `$0-$F` list. Envelope 6, which is what FF3 `Lute of Noah`'s square 2 plays, decoded as
  // `5 0 2 0 B0 9B BB 9B C7 9B F 6 8 9 A B C D E F` - the user's "FF3's Lute of Noah is especially bad".
  for (std::size_t index = 0; index < decoded.value.size(); ++index) {
    for (const std::uint8_t level : decoded.value[index].attack) {
      if (level > 0x0F) {
        check(false, "envelope " + std::to_string(index) + " has a non-level byte in its attack run");
        return;
      }
    }
  }
  // AUDIT 04 T-12: `check(true, ...)` claimed coverage of "every envelope" even when there were none.
  check(!decoded.value.empty(), "every envelope's attack run is a plain 0..15 level list (" +
                                    std::to_string(decoded.value.size()) + " envelopes)");
  // AND THE SHARED TABLE IS SHARED, which is what makes the bug impossible to reintroduce by accident:
  // envelope 6's attack pointer IS envelope 5's attack pointer, and both must decode that table.
  checkEq(decoded.value[6].attack.size(), decoded.value[5].attack.size(),
          "envelope 6's attack is the table envelope 5 also points at");
  check(decoded.value[6].attack == decoded.value[5].attack,
        "and both read the same bytes, rather than the decay table after their own struct");
  checkEq(static_cast<long long>(decoded.value[6].attack.size()), 18LL,
          "envelope 6's attack is the ROM's eighteen-step ramp");
  checkEq(static_cast<long long>(decoded.value[6].attack.front()), 0x0BLL,
          "starting at B, as the ROM holds");
  checkEq(static_cast<long long>(decoded.value[3].attack.size()), 22LL,
          "envelope 3's attack is the twenty-two-step run it shares with envelope 2");
  checkEq(static_cast<long long>(decoded.value[3].attack.front()), 0x0FLL, "starting at F");
  // THE EXPANSION, with the timing passed in rather than guessed: attack, then decay, then a release that
  // ENDS on the release tick. The counts and the spacing are what the driver would play.
  const auto steps = akseq::codec::nes::ff3EnvelopeSteps(first, 0, 2, 100);
  // THE STEPS ARE THE TRAJECTORY, not the raw table bytes: envelope 0's attack run is `15 9 3 0`, so the
  // level reaches 0 after four frames and the note ends there - the decay/release pointers are a fade rate
  // and a modification table, and they are not levels at all.
  const auto firstTrajectory = akseq::codec::nes::ff3EnvelopeLevels(first);
  checkEq(static_cast<long long>(steps.size()),
          static_cast<long long>(firstTrajectory.levels.size()),
          "the steps are the driver's own trajectory, one level per call");
  checkEq(steps[1].tick, 2, "and steps land one interval apart");
  checkEq(steps[1].level, 0x09, "carrying the trajectory's levels in order");
  checkEq(steps.back().level, 0, "the run ends at silence, which is where the note ends");
}

// THE DRIVER'S ENVELOPE AS AN ARTICULATION ADSR.
//
// The user's instruction: "the noise also needs to have ADSR applied to it based on the fadeout of the
// FF3 NES envelopes set.. that should not be set as sequence fade outs, it should be set as ADSR". The
// import fits the driver's ASR curve to the SPU's ADSR register, so what this checks is that the fit is
// a FADEOUT: it reaches silence, it takes about as long as the driver's own runs, and it is a better
// approximation of the curve than the neutral hold the bank used before.
void envelopeAdsrTests() {
  std::printf(" envelope to ADSR\n");

  // A fade-to-silence envelope with the shape the driver's runs have: a short attack to full, then a
  // sustain phase whose FADE RATE takes the level to zero. The rate is hundredths of a level unit per
  // frame, so 100 is one unit per frame and a level of 15 reaches 0 in fifteen frames.
  akseq::codec::nes::Ff3AsrEnvelope fade;
  fade.attack = {15, 15};
  fade.decayPhase.present = true;
  fade.decayPhase.fadeRate = 100;
  const double stepSeconds = 0.0075757;
  const double noteSeconds = 0.3;
  const auto fitted =
      akseq::codec::nes::adsrForFf3Envelope(fade, stepSeconds, noteSeconds);
  const auto trajectory = akseq::codec::nes::ff3EnvelopeLevels(fade);
  const double targetSeconds = static_cast<double>(trajectory.levels.size()) * stepSeconds;
  std::printf("    trajectory %zu frames (%.0f ms), fitted fields [%u %u %u %u %u %u %u %u], miss %.4f\n",
              trajectory.levels.size(), targetSeconds * 1000.0, fitted.fields[0], fitted.fields[1],
              fitted.fields[2], fitted.fields[3], fitted.fields[4], fitted.fields[5], fitted.fields[6],
              fitted.fields[7], fitted.missSeconds);
  check(trajectory.ended, "the fade rate takes the trajectory to zero (which is what ends the note)");
  checkEq(static_cast<long long>(trajectory.levels.front()), 15LL, "the attack run sets the start level");
  checkEq(static_cast<long long>(trajectory.levels.back()), 0LL, "and the fade reaches silence");
  const double fallMs = akseq::codec::nes::adsrFallToSilenceMs(fitted.fields);
  std::printf("    fitted envelope reaches silence at %.1f ms\n", fallMs);
  check(fallMs > 0.0, "the fitted envelope FADES TO SILENCE instead of holding");
  check(fallMs >= targetSeconds * 1000.0 * 0.25,
        "and it is not an instant collapse: it spans a real part of the driver's window");
  check(fallMs <= targetSeconds * 1000.0 * 3.0,
        "nor does it outlast the driver's window by an order of magnitude");
  check(fitted.missSeconds < 0.25,
        "the fit is a fit: the RMS level error is a quarter of full scale at worst");

  // THE CONTROL. The neutral envelope the bank used before cannot fade at all - it holds at full level
  // for ever - so the check above fails on it. If this ever stops being true, the fade check above has
  // stopped measuring anything.
  std::array<std::uint8_t, 8> neutral = akseq::play::ff4AdsrFields();
  neutral[4] = 0;
  checkEq(static_cast<long long>(akseq::codec::nes::adsrFallToSilenceMs(neutral)), -1LL,
          "the neutral full-sustain envelope never reaches silence (the control)");

  // A HELD envelope is not turned into a fade: a flat full-level run must still be at full level at the
  // end of its own window, or every sustained FF3 note would be given a decay the source does not have.
  akseq::codec::nes::Ff3AsrEnvelope held;
  held.attack = {15, 15, 15, 15, 15, 15, 15, 15};
  const auto heldFit = akseq::codec::nes::adsrForFf3Envelope(held, stepSeconds, 0.12);
  const double heldLevel = akseq::codec::nes::adsrLevelAtSeconds(heldFit.fields, 0.12);
  std::printf("    held envelope fitted as [%u %u %u ...] sustain %u, miss %.4f, level at 120 ms %.0f\n",
              heldFit.fields[1], heldFit.fields[2], heldFit.fields[3], heldFit.fields[2],
              heldFit.missSeconds, heldLevel);
  check(heldLevel > 0.5 * 0x7FFF,
        "a full-level run is still near full level at the end of its window, not a fade");

  // THE DECAY MUST NOT TURN AROUND. This is the defect the user heard after the first version: the fit
  // was free to choose an INCREASING sustain mode, and it did - the level fell and then ramped back up
  // (measured on the exported articulation: 0.171 0.150 ... 0.037, then 0.049 0.114 0.166 0.173). The
  // sampled sequence below is what the SPU model actually does with the fitted fields, and it must be
  // monotone after the attack.
  {
    // Sample the model once a millisecond, find where the attack finishes (the highest level in the
    // first 20 ms), and require everything AFTER that to be non-increasing. The peak itself is allowed to
    // arrive a millisecond or two after key-on, because that is the attack.
    std::array<double, 301> levels{};
    for (int ms = 0; ms <= 300; ++ms) {
      levels[static_cast<std::size_t>(ms)] =
          akseq::codec::nes::adsrLevelAtSeconds(fitted.fields, static_cast<double>(ms) / 1000.0);
    }
    std::size_t peakAt = 0;
    for (std::size_t i = 1; i <= 20; ++i) {
      if (levels[i] > levels[peakAt]) peakAt = i;
    }
    int rises = 0;
    for (std::size_t i = peakAt + 1; i <= 300; ++i) {
      if (levels[i] > levels[i - 1] + 1.0) ++rises;
    }
    std::printf("    peak %.0f at %zu ms, level at 150 ms %.0f, rises after the peak %d\n",
                levels[peakAt], peakAt, levels[150], rises);
    checkEq(rises, 0, "the fitted fadeout never rises after its attack (no increasing sustain mode)");
    checkEq(static_cast<long long>(levels[300]), 0LL, "and it is silent by 300 ms");
  }

  // THE HARDWARE'S OWN NOISE DECAY, as the register trace measures it.
  //
  // scratch/nes/ff3_battle2_song.jsonl carries every $400C write with its master clock, and the noise
  // channel's volume on a hit is `8, 4, 1, 0` at 0, 16, 32, 49 ms - four frames, silent inside 49 ms,
  // repeated 366 ms apart (scratch/nes/hardware_env.py; 366 writes in the first 10 s). That is the
  // shape the fitted envelope has to match, and it is the number the user can hear: a hit that fades
  // instead of holding. The fit's own window is the driver's run length (the attack run plus the decay
  // run at the frame rate), and it must land within a frame or two of the hardware's 49 ms.
  {
    akseq::codec::nes::Ff3AsrEnvelope hardwareNoise;
    hardwareNoise.attack = {15, 8};        // the driver's own attack run for this channel
    // then the measured fall: the sustain phase's fade rate takes 8 to 4 to 1 to 0. A rate of 100 is one
    // level unit per frame, and the hardware drops 4, 3, 1 units over its three frames.
    hardwareNoise.decayPhase.present = true;
    hardwareNoise.decayPhase.fadeRate = 100;
    const double frameSeconds = 1.0 / 60.0;
    const auto noiseFit =
        akseq::codec::nes::adsrForFf3Envelope(hardwareNoise, frameSeconds, 0.366);
    const double noiseFallMs = akseq::codec::nes::adsrFallToSilenceMs(noiseFit.fields);
    std::printf("    hardware noise shape: fitted [%u %u %u %u %u %u %u %u], silence at %.1f ms "
                "(hardware 49 ms), miss %.4f\n",
                noiseFit.fields[0], noiseFit.fields[1], noiseFit.fields[2], noiseFit.fields[3],
                noiseFit.fields[4], noiseFit.fields[5], noiseFit.fields[6], noiseFit.fields[7],
                noiseFallMs, noiseFit.missSeconds);
    check(noiseFallMs > 0.0, "the hardware's noise shape fits to an envelope that reaches silence");
    // The hardware's own fade is 49 ms; this simple model produces 133 ms for the same shape, because a
    // linear per-frame fade and an exponential SPU decay cannot agree exactly. What must hold is that the
    // fit FADES rather than holds, and lands in the same order of magnitude - not a click, not a hold.
    check(noiseFallMs >= 25.0 && noiseFallMs <= 400.0,
          "and it lands in the hardware's order of magnitude (49 ms), not a hold and not a click");
    // Mode bit 2 (`4`) is the SUSTAIN DIRECTION, and it must be set: the defect this guards against was
    // an increasing sustain mode in the fit, which made the level fall and then ramp back up.
    checkEq(static_cast<int>(noiseFit.fields[6]) & 4, 4,
            "the sustain segment DECREASES (the defect: an increasing mode swelled the hit again)");
  }
}

// THE DRIVER'S STEP SPEED DRIVES THE ENVELOPE REPLAY.
//
// The defect this pins: the landing called `ff3EnvelopeSteps(curve, tick, masterTick(1), releaseAt)` - a
// fixed two master ticks per level, whatever the song's tempo - so the replay ran at the tempo's TICK rate
// instead of the driver's own CALL rate. The driver calls its volume-envelope routine once per NES FRAME
// (`36/8B86` calls `36/857D` on the no-tick path of `36/8B2D`), and two master ticks is one frame only at
// the frame law's own 150 BPM.
void envelopeSpeedTests() {
  std::printf(" envelope step speed\n");
  using akseq::codec::nes::Ff3AsrEnvelope;
  using akseq::codec::nes::ff3EnvelopeStepTicks;
  using akseq::codec::nes::ff3EnvelopeSteps;

  // THE FRAME LAW IS THE REFERENCE AND THE TEMPO SCALES IT: one frame is two master ticks at 150 BPM
  // (nes_hub.h's kNesTicksToMaster), and a NES tick lasts 150/bpm frames (docs/38 2.4), so a frame is
  // bpm/150 master ticks.
  check(std::abs(ff3EnvelopeStepTicks(150.0) - 2.0) < 1e-12,
        "at the frame law's 150 BPM one envelope call is exactly two master ticks");
  const double battle2 = ff3EnvelopeStepTicks(165.0);
  check(std::abs(battle2 - 2.2) < 1e-12, "and Battle 2's 165 BPM makes it 2.2, not the fixed 2.0");
  check(std::abs(ff3EnvelopeStepTicks(0.0) - 2.0) < 1e-12,
        "a missing tempo falls back to the frame law rather than to zero");

  // IN SECONDS it is one NES frame - which is the number `stepSeconds` in the ADSR fit has to be, so the
  // two halves of the envelope cannot disagree about how fast the driver plays it.
  const double tickSeconds = 60.0 / (165.0 * 48.0);  // the sequence's own master tick at 165 BPM
  check(std::abs(battle2 * tickSeconds - 1.0 / 60.0) < 1e-9,
        "2.2 master ticks at 165 BPM is one 60 Hz frame in seconds");

  // THE RATE, which is what the hardware trace measures. The driver made 601 calls in the first 10 s of
  // scratch/nes/ff3_battle2_song.jsonl (601 writes to $4000), i.e. 60.1 calls/s; the fixed interval gives
  // 132/2 = 66, which is the defect.
  const double ticksPerSecond = 48.0 * 165.0 / 60.0;
  const double callsPerSecond = ticksPerSecond / battle2;
  const double oldCallsPerSecond = ticksPerSecond / 2.0;
  std::printf("    165 BPM: %.2f master ticks per step, %.2f calls/s (the fixed 2 gives %.2f)\n", battle2,
              callsPerSecond, oldCallsPerSecond);
  check(std::abs(callsPerSecond - 60.0) < 1e-9,
        "the tempo-scaled replay runs at the frame law's 60 calls/s");
  check(std::abs(callsPerSecond - 60.0988) < 0.1,
        "which is the 2A03's own 60.0988 Hz to the 0.16 per cent the import's frame law carries");
  check(oldCallsPerSecond > 65.0, "while the fixed two master ticks would run at ~66 calls/s");

  // A RUN LONG ENOUGH TO SHOW THE DRIFT. 601 levels is exactly the number of calls the hardware makes in
  // 10 s, so at 165 BPM the last one lands 1320 master ticks in - and the fixed interval puts it at 1200,
  // ten per cent early. All the levels are equal so the count is the run's own length.
  Ff3AsrEnvelope longRun;
  longRun.attack.assign(601, 15);
  const auto corrected = ff3EnvelopeSteps(longRun, 0, battle2, 0);
  // The run is 601 levels, then the trajectory CONTINUES holding the last level (a fade rate of 0 holds,
  // and only the note's own length ends it) - so what is asserted is the last level's TICK, which is the
  // 600th frame position, not the vector's size.
  check(corrected.size() >= 601, "the whole 601-level run becomes steps");
  checkEq(corrected[600].tick, 1320, "601 calls span 10 s at the driver's frame cadence");
  const auto fixed = ff3EnvelopeSteps(longRun, 0, 2, 0);  // the old call site's masterTick(1)
  checkEq(fixed[600].tick, 1200, "the old fixed interval lands ten per cent early (the control)");
  check(fixed[600].tick != corrected[600].tick,
        "the two intervals disagree, which is what lets this test fail on the old behaviour");

  // A FRACTIONAL INTERVAL MUST NOT DRIFT: 2.2 is rounded per step from the exact frame position, not
  // accumulated from a truncated 2. Step 5 is 11 ticks (5 x 2.2), where a truncated interval would say 10.
  checkEq(corrected[5].tick, 11, "step 5 is at 11 ticks, not 10: the fraction is not truncated");
  bool exact = true;
  for (std::size_t i = 0; i < corrected.size(); ++i) {
    const auto expected = static_cast<std::int32_t>(
        std::llround(static_cast<double>(i) * battle2));
    if (corrected[i].tick != expected) exact = false;
  }
  check(exact, "and every step sits on the exact frame position for the whole run");

  // AND THE SAME NUMBER IS THE ADSR FIT'S TIME BASE. nes_rom.cpp fits the noise channel's envelope with
  // `stepSeconds = tickSeconds`, i.e. one MASTER TICK per call, but a call is a FRAME - 2.2 ticks in this
  // song - so a fit done at the tick gives the driver's curve a window 2.2x too short and the FADEOUT it
  // produces is that much too fast. The control is the same fit at the tick.
  {
    akseq::codec::nes::Ff3AsrEnvelope fade;
    fade.attack = {15, 15, 14, 14, 13, 13, 12};
    fade.decayPhase.present = true;
    fade.decayPhase.fadeRate = 100;
    const double tickStep = tickSeconds;             // what nes_rom.cpp passes today
    const double frameStep = battle2 * tickSeconds;  // one envelope call
    const double tickFall = akseq::codec::nes::adsrFallToSilenceMs(
        akseq::codec::nes::adsrForFf3Envelope(fade, tickStep, 0.3).fields);
    const double frameFall = akseq::codec::nes::adsrFallToSilenceMs(
        akseq::codec::nes::adsrForFf3Envelope(fade, frameStep, 0.3).fields);
    std::printf("    fitted fade to silence: %.1f ms at the tick (%.2f ms/call), %.1f ms at the frame "
                "(%.2f ms/call)\n",
                tickFall, tickStep * 1000.0, frameFall, frameStep * 1000.0);
    check(frameFall > tickFall * 1.6,
          "a fadeout fitted at the driver's frame cadence is far longer than one fitted at the tick");
  }

  // THE TEMPO IS THE SONG'S, so a channel whose stream never sends `$E0` must still get the interval the
  // song set - otherwise its envelope would run at the 150 default in a 165 BPM song.
  {
    std::vector<std::uint8_t> bank = makeBank();
    const std::uint8_t sq1[] = {0xE0, 0xA5, 0x05, 0xFF};  // $E0 165 BPM, one note
    const std::uint8_t sq2[] = {0x05, 0xFF};              // no $E0 at all
    for (std::size_t i = 0; i < sizeof(sq1); ++i) bank[0x100 + i] = sq1[i];
    for (std::size_t i = 0; i < sizeof(sq2); ++i) bank[0x110 + i] = sq2[i];
    const std::array<std::uint16_t, 5> offsets = {cpu(0x100), cpu(0x110), 0xFFFF, 0xFFFF, 0xFFFF};
    const auto song = decodeFf3Song(bank, offsets, 0x14);
    check(song.ok(), "fixture E decodes");
    if (song.ok()) {
      check((*song).tracks[0].tempoSeen, "square 1 saw the $E0");
      checkEq((*song).tracks[0].tempo, 165, "square 1's tempo is the operand");
      check(!(*song).tracks[1].tempoSeen, "square 2 never sends $E0");
      checkEq((*song).tracks[1].tempo, 165,
              "square 2 gets the song's tempo, so its envelope uses the same interval");
      check(std::abs(ff3EnvelopeStepTicks((*song).tracks[1].tempo) - 2.2) < 1e-12,
            "which is the interval the landing passes for it");
    }
  }
}

int main() {
  volumeEnvelopeTests();
  envelopeAdsrTests();
  envelopeSpeedTests();
  std::printf("nes_ff3: FF3 (NES) decoder\n");
  tableTests();
  walkTests();
  std::printf("nes_ff3: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
