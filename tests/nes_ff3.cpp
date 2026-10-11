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
  // THE EXPANSION, with the timing passed in rather than guessed: attack, then decay, then a release that
  // ENDS on the release tick. The counts and the spacing are what the driver would play.
  const auto steps = akseq::codec::nes::ff3EnvelopeSteps(first, 0, 2, 100);
  checkEq(static_cast<long long>(steps.size()),
          static_cast<long long>(first.attack.size() + first.decay.size() + first.release.size()),
          "every level in the three runs becomes a step");
  checkEq(steps[1].tick, 2, "and steps land one interval apart");
  checkEq(steps[1].level, 0x09, "carrying the run levels in order");
  checkEq(steps.back().tick, 100, "the release run ends ON the release tick");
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
  // fall to zero. 16 steps at 7.5757 ms is 121 ms - the FF3 tick, from Battle 2's own tempo.
  akseq::codec::nes::Ff3AsrEnvelope fade;
  fade.attack = {15, 15};
  fade.decay = {13, 11, 9, 7, 5, 3, 1, 0};
  const double stepSeconds = 0.0075757;
  const double noteSeconds = 0.3;
  const auto fitted =
      akseq::codec::nes::adsrForFf3Envelope(fade, stepSeconds, noteSeconds);
  const double targetSeconds = static_cast<double>(fade.attack.size() + fade.decay.size()) * stepSeconds;
  std::printf("    target fall %.0f ms, fitted fields [%u %u %u %u %u %u %u %u], miss %.4f\n",
              targetSeconds * 1000.0, fitted.fields[0], fitted.fields[1], fitted.fields[2],
              fitted.fields[3], fitted.fields[4], fitted.fields[5], fitted.fields[6], fitted.fields[7],
              fitted.missSeconds);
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
  checkEq(akseq::codec::nes::adsrFallToSilenceMs(neutral), -1.0,
          "the neutral full-sustain envelope never reaches silence (the control)");

  // A HELD envelope is not turned into a fade: a flat full-level run must stay a hold, or every sustained
  // FF3 note would be given a decay the source does not have.
  akseq::codec::nes::Ff3AsrEnvelope held;
  held.attack = {15, 15, 15, 15, 15, 15, 15, 15};
  const auto heldFit = akseq::codec::nes::adsrForFf3Envelope(held, stepSeconds, 0.12);
  std::printf("    held envelope fitted as [%u %u %u ...] sustain %u, miss %.4f\n", heldFit.fields[1],
              heldFit.fields[2], heldFit.fields[3], heldFit.fields[2], heldFit.missSeconds);
  check(heldFit.fields[2] >= 12, "a full-level run keeps a high sustain level, not a fade");
}

int main() {
  volumeEnvelopeTests();
  envelopeAdsrTests();
  std::printf("nes_ff3: FF3 (NES) decoder\n");
  tableTests();
  walkTests();
  std::printf("nes_ff3: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
