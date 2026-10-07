// Akao Sequencer — how many SOURCE samples a voice consumes per second, as a function of its pitch
// register and the output rate.
//
// WHY THIS EXISTS. One-Winged Angel's choir sounded an octave above the hardware and the register was
// demonstrably correct: instrumenting the Player's note-on shows it hands art 53 `pitch = 1882` at
// 48000 Hz, which is `0.5 * 4096 * (44100/48000)` - the sample's own rate halved, which is exactly
// what the hardware's own register log shows (2043 at 44100 = 22012 source samples/s against our
// 22054). So the question stopped being "what does the bank compute" and became "does a voice actually
// CONSUME at the rate its register asks for".
//
// AUDIO CANNOT ANSWER IT. Autocorrelation and the cepstrum both report the strongest periodicity, and
// a sample whose even harmonics dominate is routinely read an octave high - which is the same
// ambiguity that made this region cost several rounds. This measures the thing directly instead: it
// builds a chain of known length, ends it with an END+Mute block, keys one voice, and counts the
// output frames until the voice stops. Frames x rate / chain length IS the consumption rate, with no
// spectral assumption anywhere.
//
// WHAT IT DOES NOT CATCH, recorded so a reader knows the boundary:
//   * the DECODING of the sample data - the blocks here are silence, so this pins timing and not
//     timbre, and a wrong filter or shift would pass;
//   * pitch MODULATION (PMON), the noise generator, and the envelope clocks - `spu_rate.h` owns those;
//   * the loop path: this chain never loops, so the repeat address is not exercised;
//   * resampling quality, which is what `spu_gauss` and `spu_hardware` are for;
//   * the BANK's arithmetic. This starts at the register. `AkaoBank::pitchFor` is checked separately,
//     and the number that matters for the choir - 1882 at 48000 Hz - is asserted here as a rate.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "akseq/chip/spu_voice.h"
#include "test_harness.h"

namespace {

using akseq::chip::spu::kPitchUnity;
using akseq::chip::spu::Ram;
using akseq::chip::spu::Voice;

constexpr unsigned kBlockSamples = 28;
constexpr std::size_t kBlocks = 200;
constexpr std::size_t kChainSamples = kBlocks * kBlockSamples;

// A chain of silence blocks whose LAST block is flagged END+Mute (0x01), so the voice stops exactly
// when it has consumed the whole chain. A silence block is shift 0, filter 0, no flags - legal BRR
// that decodes to zeros, which keeps this a test of timing rather than of timbre.
void buildChain(Ram& ram) {
  std::vector<std::uint8_t> block(16, 0);
  for (std::size_t b = 0; b < kBlocks; ++b) {
    block[1] = (b + 1 == kBlocks) ? 0x01 : 0x00;
    ram.writeFileBlock(static_cast<std::uint32_t>(b), block.data());
  }
}

struct Consumption {
  double sourceRate = 0.0;  // source samples consumed per second of output
  std::size_t frames = 0;   // output frames until the voice stopped
  bool stopped = false;
};

// Key one voice at `pitch` and count the output frames until the chain's END+Mute stops it.
Consumption measure(std::uint16_t pitch, unsigned outputRate) {
  akseq::chip::spu::ChipState state;
  state.outputRate = outputRate;
  state.oversample = 1;
  state.setMainVolume(0x3FFF, 0x3FFF);
  buildChain(state.ram);

  Voice& voice = state.voices[0];
  voice.startBlock = 0;
  voice.pitch = pitch;
  voice.setVolume(0x3FFF, 0x3FFF);
  voice.keyOn(state.ram);

  Consumption out;
  const std::size_t cap = static_cast<std::size_t>(outputRate) * 20;  // 20 s is far past any case here
  std::vector<std::int16_t> frame(2, 0);
  for (std::size_t f = 0; f < cap; ++f) {
    akseq::chip::spu::render(state, frame.data(), 1);
    if (!voice.on) {
      out.frames = f + 1;
      out.stopped = true;
      break;
    }
  }
  if (out.stopped) {
    out.sourceRate = (static_cast<double>(kChainSamples) * outputRate) / static_cast<double>(out.frames);
  }
  return out;
}

bool near(double got, double want, double tolerance) {
  return std::fabs(got - want) <= want * tolerance;
}

}  // namespace

int main() {
  std::printf("test_spu_pitch_rate: source samples consumed per second, against the register\n");

  struct Case {
    std::uint16_t pitch;
    unsigned rate;
    double expected;
    const char* what;
  };

  // UNITY IS THE SAMPLE'S OWN RATE AT THE CHIP'S OWN CLOCK. 0x1000 at 44100 must consume 44100 source
  // samples a second, whatever the output rate - that is the definition the whole bank rests on.
  const Case cases[] = {
      {kPitchUnity, 44100, 44100.0, "unity at 44100 = the sample's own rate"},
      {kPitchUnity, 48000, 48000.0, "unity at 48000 = the sample's own rate at that clock"},
      {2048, 44100, 22050.0, "half - the ratio the HARDWARE plays the choir at (2043/4096)"},
      {1882, 48000, 22054.0, "what AkaoBank::pitchFor writes for the choir at 48000"},
      {4096 / 2, 48000, 24000.0, "half at 48000: the register is a step per OUTPUT sample"},
  };

  int bad = 0;
  for (const Case& c : cases) {
    const Consumption got = measure(c.pitch, c.rate);
    if (!got.stopped) {
      std::printf("  [FAIL] register %u at %u: the voice never stopped in 20 s\n", c.pitch, c.rate);
      ++bad;
      continue;
    }
    const double pct = 100.0 * (got.sourceRate - c.expected) / c.expected;
    const bool ok = near(got.sourceRate, c.expected, 0.01);
    std::printf("  [%s] register %5u at %u Hz: %zu frames -> %.0f source samples/s "
                "(expected %.0f, %+.2f%%)  %s\n",
                ok ? " ok " : "FAIL", c.pitch, c.rate, got.frames, got.sourceRate, c.expected, pct,
                c.what);
    if (!ok) ++bad;
  }

  // THE NUMBER THE CHOIR NEEDS, stated as the ratio it is: the hardware halves the SAMPLE'S OWN RATE,
  // so the voice must consume half as many source samples a second as the sample would at its own
  // clock. That denominator is unity at 44100 (44100 source samples/s), NOT unity at the output rate -
  // the register is a step per OUTPUT sample, so "half" at 48000 Hz is register 2048 and it would
  // consume 24000 source samples/s, which is 0.544 of the sample's rate, i.e. sharp. `pitchFor`
  // computes 1882 precisely so that the source rate lands on the sample's own rate halved.
  const Consumption ownRate = measure(kPitchUnity, 44100);
  const Consumption choir = measure(1882, 48000);
  if (ownRate.stopped && choir.stopped) {
    const double ratio = choir.sourceRate / ownRate.sourceRate;
    const double cents = 1200.0 * std::log2(ratio);
    std::printf("  choir as a fraction of the SAMPLE'S OWN RATE: %.4f  (%+.1f cents; the hardware's "
                "own ratio is 0.4988)\n", ratio, cents);
    AKSEQ_CHECK(near(ratio, 0.5, 0.002));
  }

  std::printf("  %d case(s) outside 1%%\n", bad);
  if (bad != 0) return 1;
  return akseq::chip::test::finish("test_spu_pitch_rate");
}
