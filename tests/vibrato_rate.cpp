// Akao Sequencer — the AKAO vibrato RATE code, pinned.
//
// 0xB4's second operand is a rate code, not a frequency. Reading it as a frequency made `rate 1` a
// 1 Hz LFO, and the user's recording of a real PSF SPU player says rate 1 is ~160 ms - measured with a
// parabolic-interpolated autocorrelation pitch track on the solo flute (scratch/vib_measure.py), which
// is a 1051 ms period on our side before this fix. The anchor and the reason codes 2..10 are NOT
// derived are recorded in player.h beside the function; what this file pins is the numbers.
//
// WHAT THIS TEST CATCHES NOW, measured rather than assumed (audit 04 T-13). It used to test only the
// conversion function, so reverting the call site in player.cpp to `static_cast<double>(cue.a)` did NOT fail
// it. It now also builds a real 0xB4 event (rate code 3, shape 6), renders it through Player, and asserts the
// rate the Player reports for the track is the SHAPE-AWARE LFO frequency (6.25/3 Hz) and not the raw operand
// 3. Proven by mutation: with the reverted cast the test reports "player reports 3.000000 Hz" and fails two
// checks; with the real call site it reports 2.083333 Hz and passes.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "akseq/play/player.h"
#include "test_harness.h"

using akseq::play::kAkaoVibratoRate1Hz;
using akseq::play::lfoRateHzForCode;
using akseq::play::vibratoRateHzForCode;

int main() {
  std::printf("test_vibrato_rate: the rate operand is a code, not a frequency\n");

  const double hz1 = vibratoRateHzForCode(1);
  const double periodMs1 = 1000.0 / hz1;
  std::printf("    rate 1 -> %.2f Hz -> %.1f ms per cycle\n", hz1, periodMs1);
  std::printf("      reference recordings (real PSF SPU player, both rate 1):\n");
  std::printf("        Tifa's Theme flute  160 ms   (handover: 140-156 ms cluster)\n");
  std::printf("        Barret's Theme horn 144 ms\n");

  // THE ANCHOR. rate 1 must land inside the measured band, and it must not be 1 Hz.
  AKSEQ_CHECK(std::fabs(hz1 - kAkaoVibratoRate1Hz) < 1e-12);
  AKSEQ_CHECK(periodMs1 > 140.0 && periodMs1 < 165.0);
  // The bug this test exists to catch: the old code returned the operand itself.
  AKSEQ_CHECK(hz1 > 2.0);
  AKSEQ_CHECK(std::fabs(periodMs1 - 1000.0) > 500.0);
  // And it is close to the reference rather than merely inside a wide band: the anchor is 151.5 ms
  // against a measured 160 ms, a 5.6% difference, where the old behaviour was 567% out.
  AKSEQ_CHECK(std::fabs(periodMs1 - 160.0) < 15.0);

  // Code 0 does not occur; it is treated as the slowest setting (code 1) rather than silencing.
  AKSEQ_CHECK(std::fabs(vibratoRateHzForCode(0) - kAkaoVibratoRate1Hz) < 1e-12);

  // Driver routine 0x8002ED74 uses the rate operand as a tick countdown divisor at 120($s0).
  // Each step takes `code` driver ticks, so frequency is kAkaoVibratoRate1Hz / code.
  // Higher rate operands make vibrato SLOWER monotonically.
  for (int code = 2; code <= 10; ++code) {
    AKSEQ_CHECK(std::fabs(vibratoRateHzForCode(code) - (kAkaoVibratoRate1Hz / static_cast<double>(code))) < 1e-12);
  }

  std::printf("    code -> Hz:");
  for (int code = 0; code <= 10; ++code) std::printf(" %d:%.2f", code, vibratoRateHzForCode(code));
  std::printf("\n");

  // Strictly monotonic decreasing: code 2 is half speed of code 1, code 3 is 1/3 speed, etc.
  for (int code = 1; code < 10; ++code) {
    AKSEQ_CHECK(vibratoRateHzForCode(code + 1) < vibratoRateHzForCode(code));
  }

  // --- lfoRateHzForCode: shape-aware driver tick calculation ---
  // For Shape 6 (loopLength = 39), lfoRateHzForCode matches vibratoRateHzForCode exactly.
  for (int code = 1; code <= 10; ++code) {
    AKSEQ_CHECK(std::fabs(lfoRateHzForCode(code, 6) - vibratoRateHzForCode(code)) < 1e-12);
  }

  // For 2-step alternating flutter shapes (Shape 5 and Shape 3, loopLength = 2),
  // as used in Hurry, Faster! BSine/Moog lead (B4 rate 3 shape 3, B8 rate 3 shape 5):
  // Table steps at (6.25 * 39) / 3 = 81.25 steps/sec -> frequency = 81.25 / 2 = 40.625 Hz flutter.
  const double flutterHz5 = lfoRateHzForCode(3, 5);
  const double flutterHz3 = lfoRateHzForCode(3, 3);
  std::printf("    flutter rate 3 shape 5 (tremolo) -> %.2f Hz\n", flutterHz5);
  std::printf("    flutter rate 3 shape 3 (vibrato) -> %.2f Hz\n", flutterHz3);
  AKSEQ_CHECK(std::fabs(flutterHz5 - 40.625) < 1e-3);
  AKSEQ_CHECK(std::fabs(flutterHz3 - 40.625) < 1e-3);

  // --- AUDIT 04 T-13: THE CALL SITE, not only the conversion function -------------------------------
  //
  // The header comment above records that reverting `player.cpp` to `static_cast<double>(cue.a)` does not
  // fail the checks above. It does fail THIS one: the Player is given a real 0xB4 event (rate code 3, shape
  // 6), rendered for a few modulation steps, and the rate it reports for the track must be the SHAPE-AWARE
  // LFO frequency (6.25/3 Hz here), not the raw operand 3. A regression to the bare cast reports 3.0.
  {
    using akseq::codec::akao::Category;
    using akseq::codec::akao::Event;
    using akseq::codec::akao::Sequence;
    using akseq::codec::akao::Track;

    Sequence seq;
    seq.ppqn = 48;
    seq.length = 8192;
    seq.size = 8192 - 0x10;
    Track track;
    track.offset = 0x20;
    std::uint32_t offset = 0x20;
    Event note;
    note.offset = offset++;
    note.opcode = 0x0B;
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.tick = 0;
    note.duration = 96;
    note.deltaTime = 96;
    note.key = 60;
    track.events.push_back(note);
    Event vibrato;
    vibrato.offset = offset++;
    vibrato.opcode = 0xB4;  // Vibrato: raw[1] = rate CODE, raw[2] = shape
    vibrato.operandBytes = 2;
    vibrato.category = Category::Unknown;
    vibrato.mnemonic = "Vibrato";
    vibrato.tick = 0;
    vibrato.raw[1] = 3;
    vibrato.raw[2] = 6;
    track.events.push_back(vibrato);
    track.reachedEnd = true;
    seq.tracks.push_back(std::move(track));

    akseq::play::PlayerOptions options;
    options.sampleRate = 44100;
    options.playbackSeconds = 0.0;
    options.fadeSeconds = 0.0;
    options.loop = false;
    akseq::play::Player player(seq, options);
    std::vector<std::int16_t> pcm(512 * 2, 0);
    player.render(pcm.data(), 512);

    const double got = player.vibratoRateHzOf(0);
    const double want = lfoRateHzForCode(3, 6);
    std::printf("    call-site vibrato rate: player reports %.6f Hz (raw operand 3, shape 6)\n", got);
    AKSEQ_CHECK(player.vibratoArmedOf(0));
    AKSEQ_CHECK(std::fabs(got - want) < 1e-9);
    AKSEQ_CHECK(std::fabs(got - 3.0) > 1e-6);  // the exact shape of the reverted-cast regression
  }

  return akseq::chip::test::finish("test_vibrato_rate");
}
