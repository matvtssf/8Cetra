// Akao Sequencer — the SNES S-DSP ECHO unit (the effect FF4/FF5/FF6 songs carry).
//
// The user, 2026-10-18: "All UI elements that mention 'Reverb' should turn into 'Echo' (with jp locale).
// We will have to start supporting SNES echo too in place of reverb." The rename is a locale change; this
// file is the evidence that the EFFECT behind it is the hardware's, not a renamed PS1 preset.
//
// WHAT IS CHECKED, AND WHY EACH CHECK IS FALSIFIABLE:
//
//   [1] configure()/inert: an absent state must make the unit silent, because presence is the ONE thing
//       that selects the S-DSP path (the model field, no shell switch).
//   [2] the DELAY LENGTH: an impulse must come out exactly EDL*512 samples later at the DSP's 32 kHz.
//       A wrong EDL unit (2048, or 16 ms read as 16 samples) moves the peak, and a bypassed processor
//       would put energy at sample 0.
//   [3] the FIR TAP ORDER: FIR[0] multiplies the OLDEST echo sample and FIR[7] the newest, so the
//       documented 0x7F-at-tap-0 "identity" filter peaks seven samples AFTER the delay, while 0x7F at
//       tap 7 peaks ON it. Reversing the coefficients passes a shape test that only checks magnitude,
//       and fails here.
//   [4] the FIR SHAPE: an impulse through a ramp of coefficients must produce eight consecutive
//       echoes whose amplitudes follow the coefficients ratio, not a single scaled copy.
//   [5] the FEEDBACK: each repeat must be quieter by (127/128)*(EFB/128), the documented feedback law.
//   [6] STABILITY AT EFB=127: the loop gain is below one, so both an impulse and a constant full-scale
//       input must stay bounded and decay, never NaN/Inf or unclamped growth.
//   [7] EVOL=0 silences the wet path, and FLG's write-enable false does too - with an EVOL=127 control
//       beside each, so neither check can pass because the processor was bypassed.
//   [8] 44.1 kHz HOST RATE: the 32 kHz unit is stepped fractionally, so the same EDL must appear at
//       2560 * 44100/32000 = 3528 host samples, plus the band-limited conversion's documented group delay.
//   [9] PLAYER-LEVEL: a synthetic Sequence with `snesEcho.present` must render DIFFERENTLY from the same
//       song without it (echo tail after the note-off, decaying), while an EVOL=0 or FLG-disabled model
//       must render byte-identically to no effect at all. That last pair is the negative control for
//       "the processor was bypassed / the wrong thing was switched on".
//   [11] INPUT ANTI-ALIASING: at 44.1 and 48 kHz a 19 kHz send must NOT fold to 13 kHz. The first version
//       of the unit box-averaged host samples into 32 kHz, which let a bright send alias straight into the
//       echo; the band-limited decimation must put that fold far below the passband, while an 8 kHz control
//       passes at the unit's own level. A regression to the box average fails the fold threshold.
//   [12] WET RECONSTRUCTION: at 44.1 and 48 kHz a 12 kHz tail must NOT carry a 20 kHz image. The old
//       zero-order hold put one there at about -4 dB relative to the tone; the sinc reconstruction must put
//       it below -40 dB, and the 12 kHz component itself must stay at the unit's own level.
//   [16] THE S-DSP MATERIAL JOIN: a bank row that NAMES a DIR slot which does not decode must stay EMPTY
//       (counted missing) instead of falling back to the row's own ordinal DIR entry - the fallback belongs
//       to a row that names NO slot. A drum row that lands on its ordinal sounds an arbitrary sample at the
//       drum's key (the user's "sawtooth waves instead of drums"). This is the negative control for that
//       fallback: the unnamed-row case right beside it must still resolve.
//
// The arithmetic and its sources are documented in `core/include/akseq/chip/snes_echo.h`. Fixture-free:
// the sequence in [9] is hand-built, and every other check is a synthetic impulse or sine.

#include "akseq/chip/snes_echo.h"
#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/codec/snes/akao_snes_v3_convert.h"
#include "akseq/codec/snes/ff6_spc_encode.h"
#include "akseq/codec/snes/snes_spc.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/player.h"
#include "akseq/play/spc_material.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace {

using akseq::chip::SnesEcho;
using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SnesEchoState;
using akseq::codec::akao::Track;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::printf("  FAIL: %s\n", what.c_str());
  }
}

// A whole file as bytes, for the fixture-backed half of check [10]. An absent fixture is reported
// explicitly there; the rest of this test is synthetic and never depends on one.
std::vector<std::uint8_t> readFixture(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
}

constexpr double kDspRate = akseq::chip::kSnesEchoRate;
constexpr std::size_t kEdlSamples = akseq::chip::kSnesEchoSamplesPerEdl;

SnesEchoState echoState(int edl, int feedback, int volume,
                        std::array<std::uint8_t, 8> fir, bool enabled = true) {
  SnesEchoState state;
  state.present = true;
  state.delay = static_cast<std::uint8_t>(edl);
  state.feedback = static_cast<std::uint8_t>(feedback);
  state.volume = static_cast<std::uint8_t>(volume);
  state.fir = fir;
  state.routingMask = 0xFF;  // every voice sends; the Player-level check uses a real 0xC2
  state.enabled = enabled;
  state.source = "snes_echo test";
  return state;
}

// The all-zero filter with one tap: `0x7F` is unity in the S-DSP's 1.7 fixed point, so a test that
// isolates one tap sees a clean delayed copy rather than a coloured one.
std::array<std::uint8_t, 8> oneTap(std::size_t index) {
  std::array<std::uint8_t, 8> fir{};
  fir[index] = 0x7F;
  return fir;
}

// Feed one impulse and collect the WET return (the unit's output only, no dry signal).
std::vector<float> impulseResponse(SnesEcho& echo, float amplitude, std::size_t frames) {
  std::vector<float> wet(frames, 0.0f);
  for (std::size_t f = 0; f < frames; ++f) {
    const float in = f == 0 ? amplitude : 0.0f;
    float left = 0.0f;
    float right = 0.0f;
    echo.process(in, in, &left, &right);
    wet[f] = left;
  }
  return wet;
}

std::size_t firstNonZero(const std::vector<float>& values, float threshold = 1.0e-6f) {
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (std::fabs(values[i]) > threshold) return i;
  }
  return values.size();
}

float peakAbs(const std::vector<float>& values, std::size_t begin, std::size_t end) {
  float peak = 0.0f;
  for (std::size_t i = begin; i < end && i < values.size(); ++i) {
    peak = std::max(peak, std::fabs(values[i]));
  }
  return peak;
}

// The energy of a window, so a decay can be asserted on audio rather than on one sample.
double windowRms(const std::vector<float>& values, std::size_t begin, std::size_t end) {
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t i = begin; i < end && i < values.size(); ++i) {
    sum += static_cast<double>(values[i]) * static_cast<double>(values[i]);
    ++n;
  }
  return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
}

double pcmRms(const std::vector<std::int16_t>& pcm, std::size_t frameBegin, std::size_t frameEnd) {
  const std::size_t samples = pcm.size() / 2;
  const std::size_t end = std::min(frameEnd, samples);
  double sum = 0.0;
  std::size_t n = 0;
  for (std::size_t frame = frameBegin; frame < end; ++frame) {
    for (std::size_t side = 0; side < 2; ++side) {
      const double v = static_cast<double>(pcm[frame * 2 + side]) / 32768.0;
      sum += v * v;
      ++n;
    }
  }
  return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
}

// ---- the host-rate conversion measurements ([11] and [12]) ------------------------------------
constexpr double kPi = 3.14159265358979323846;

// Feed a steady sine through the unit at a host rate and return the WET output after `skip` frames (the
// delay line, the conversion kernels and the reconstruction all have to fill first).
std::vector<float> steadyWet(SnesEcho& echo, double hz, double amplitude, double hostRate,
                             std::size_t frames, std::size_t skip) {
  std::vector<float> wet;
  if (frames > skip) wet.reserve(frames - skip);
  for (std::size_t f = 0; f < frames; ++f) {
    const float in = static_cast<float>(
        amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(f) / hostRate));
    float left = 0.0f;
    float right = 0.0f;
    echo.process(in, in, &left, &right);
    if (f >= skip) wet.push_back(left);
  }
  return wet;
}

double rmsOf(const std::vector<float>& values) {
  if (values.empty()) return 0.0;
  double sum = 0.0;
  for (const float v : values) sum += static_cast<double>(v) * static_cast<double>(v);
  return std::sqrt(sum / static_cast<double>(values.size()));
}

// One Goertzel bin, normalised so a unit-amplitude sine at `cyclesPerSample` reads 1.0. Enough to ask
// "is there energy at the frequency the fold/image lands on, and how much" without a library.
double binMagnitude(const std::vector<float>& samples, double cyclesPerSample) {
  if (samples.empty()) return 0.0;
  const double omega = 2.0 * kPi * cyclesPerSample;
  const double coeff = 2.0 * std::cos(omega);
  double s1 = 0.0;
  double s2 = 0.0;
  for (const float v : samples) {
    const double s0 = static_cast<double>(v) + coeff * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  const double real = s1 - s2 * std::cos(omega);
  const double imag = s2 * std::sin(omega);
  return std::sqrt(real * real + imag * imag) * 2.0 / static_cast<double>(samples.size());
}

std::size_t argmaxAbs(const std::vector<float>& values) {
  std::size_t best = 0;
  for (std::size_t i = 1; i < values.size(); ++i) {
    if (std::fabs(values[i]) > std::fabs(values[best])) best = i;
  }
  return best;
}

// ---- the Player-level sequence ----------------------------------------------------------------
// One track that turns its own echo send on (`0xC2` is the SNES converters' spelling of `$EA`) and plays
// four short notes. 48 ticks per quarter, one tick per 1/96 s at the default 120 BPM: the song's last
// note-off lands at tick 96 = 1.0 s, so a 2 s render leaves a second to hear the echo alone.
Event control(std::uint32_t offset, std::uint8_t opcode, std::int32_t tick) {
  Event event;
  event.offset = offset;
  event.opcode = opcode;
  event.operandBytes = 0;
  event.category = Category::Control;
  event.mnemonic = "Control";
  event.tick = tick;
  return event;
}

Sequence echoSequence(const SnesEchoState& state) {
  Sequence seq;
  seq.ppqn = 48;
  seq.length = 8192;
  seq.size = 8192 - 0x10;
  // No PSX preset: the echo path must stand on `snesEcho` alone, and the dry reference has no reverb.
  seq.reverbType = 0;
  seq.snesEcho = state;
  Track track;
  track.offset = 0x20;
  std::uint32_t offset = 0x20;
  track.events.push_back(control(offset++, 0xC2, 0));  // echo send on for this track
  for (int i = 0; i < 4; ++i) {
    Event note;
    note.offset = offset++;
    note.opcode = 0x0B;
    note.category = Category::Note;
    note.mnemonic = "Note";
    note.tick = i * 24;
    note.duration = 24;
    note.deltaTime = 24;
    note.key = 60 + i * 2;
    track.events.push_back(note);
  }
  track.reachedEnd = true;
  seq.tracks.push_back(std::move(track));
  return seq;
}

std::vector<std::int16_t> renderPcm(const Sequence& seq, std::size_t frames,
                                    double sampleRate = kDspRate) {
  akseq::play::PlayerOptions options;
  options.sampleRate = static_cast<unsigned>(sampleRate);  // the DSP's rate keeps the echo steps exact
  options.playbackSeconds = 0.0;
  options.fadeSeconds = 0.0;
  akseq::play::Player player(seq, options);
  std::vector<std::int16_t> pcm(frames * 2, 0);
  player.render(pcm.data(), frames);
  return pcm;
}

std::size_t differingSamples(const std::vector<std::int16_t>& a, const std::vector<std::int16_t>& b) {
  std::size_t n = 0;
  for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
    if (a[i] != b[i]) ++n;
  }
  return n;
}

int peakPcm(const std::vector<std::int16_t>& pcm) {
  int peak = 0;
  for (const std::int16_t v : pcm) peak = std::max(peak, std::abs(static_cast<int>(v)));
  return peak;
}

}  // namespace

int main() {
  std::printf("snes_echo: the S-DSP echo unit, its impulse response and its Player integration\n");

  std::printf("[1] an absent state is inert\n");
  {
    SnesEcho echo;
    SnesEchoState state = echoState(5, 70, 127, oneTap(7));
    state.present = false;
    check(!echo.configure(state, kDspRate), "configure() reports that the unit is not present");
    check(!echo.present(), "present() is false");
    float left = 0.5f;
    float right = 0.5f;
    echo.process(0.5f, 0.5f, &left, &right);
    check(left == 0.0f && right == 0.0f, "an absent unit returns silence");
  }

  std::printf("[2] the impulse arrives exactly EDL*512 samples later\n");
  {
    // FIR[7] is the newest echo sample, so this filter passes the delayed copy with no tap latency and
    // the first non-zero wet sample IS the delay line's length.
    SnesEcho echo;
    check(echo.configure(echoState(5, 0, 127, oneTap(7)), kDspRate), "configure() accepts a present state");
    check(echo.delaySamples() == 5 * kEdlSamples, "delaySamples() is EDL*512");
    const std::size_t frames = echo.delaySamples() + 64;
    const std::vector<float> wet = impulseResponse(echo, 0.5f, frames);
    const std::size_t first = firstNonZero(wet);
    check(first == 5 * kEdlSamples, "the first non-zero wet sample is 2560 (EDL=5 at 32 kHz), got " +
                                        std::to_string(first));
    check(peakAbs(wet, 0, 5 * kEdlSamples) == 0.0f, "nothing comes out before the delay line has filled");
    // Unity tap: 0.5 * 127/128 (FIR) * 127/128 (EVOL), so a little under 0.5 - not 0 (bypassed) and not
    // 2x (a SAR-6-only reading of the coefficient normalisation).
    const float peak = peakAbs(wet, 5 * kEdlSamples, frames);
    check(peak > 0.4f && peak < 0.53f, "the delayed copy is near unity, got " + std::to_string(peak));
  }

  std::printf("[3] the FIR tap order: FIR[0] is the OLDEST sample, FIR[7] the newest\n");
  {
    SnesEcho echo;
    check(echo.configure(echoState(5, 0, 127, oneTap(0)), kDspRate), "configure() for a tap-0 filter");
    const std::size_t frames = echo.delaySamples() + 64;
    const std::vector<float> wet = impulseResponse(echo, 0.5f, frames);
    // The identity preset is `7F 00 ...`: FIR[0] multiplies the value read seven steps ago, so the peak
    // sits at delay + 7. A reversed coefficient order would put it at delay + 0.
    check(firstNonZero(wet) == 5 * kEdlSamples + 7,
          "tap 0 (oldest) peaks seven samples after the delay, got " +
              std::to_string(firstNonZero(wet)));
    check(peakAbs(wet, 5 * kEdlSamples, 5 * kEdlSamples + 7) == 0.0f,
          "the samples between the delay and the tap's own position are silent");
  }

  std::printf("[4] the eight taps shape eight consecutive echoes\n");
  {
    // Coeffs 8,16,...,64. Output sample delay+j follows FIR[7-j], so the echo train must DECREASE in
    // exactly that ratio - a single scaled copy would not produce eight distinct samples at all.
    const std::array<std::uint8_t, 8> fir = {8, 16, 24, 32, 40, 48, 56, 64};
    SnesEcho echo;
    check(echo.configure(echoState(5, 0, 127, fir), kDspRate), "configure() for the ramp filter");
    const std::size_t delay = echo.delaySamples();
    const std::vector<float> wet = impulseResponse(echo, 0.5f, delay + 32);
    const float first = peakAbs(wet, delay, delay + 1);
    const float last = peakAbs(wet, delay + 7, delay + 8);
    check(first > 0.0f && last > 0.0f, "both ends of the filter respond");
    check(first > last * 6.0f && first < last * 10.0f,
          "the echo train is 64/8 = 8x from first to last, got " + std::to_string(first / last));
    bool monotone = true;
    for (std::size_t j = 1; j < 8; ++j) {
      if (std::fabs(wet[delay + j]) > std::fabs(wet[delay + j - 1]) + 1.0e-6f) monotone = false;
    }
    check(monotone, "the eight echoes decrease with the coefficient they belong to");
    check(firstNonZero(wet) == delay && firstNonZero(wet) > 0,
          "the echo train starts at the delay line's own length");
  }

  std::printf("[5] feedback: each repeat is (127/128)*(EFB/128) of the one before\n");
  {
    const int efb = 64;
    SnesEcho echo;
    check(echo.configure(echoState(2, efb, 127, oneTap(7)), kDspRate), "configure() with feedback");
    const std::size_t delay = echo.delaySamples();  // 1024 samples
    const std::vector<float> wet = impulseResponse(echo, 0.5f, delay * 5);
    const double expected = (127.0 / 128.0) * (static_cast<double>(efb) / 128.0);
    const float p1 = peakAbs(wet, delay, delay * 2);
    const float p2 = peakAbs(wet, delay * 2, delay * 3);
    const float p3 = peakAbs(wet, delay * 3, delay * 4);
    check(p1 > 0.0f && p2 > 0.0f && p3 > 0.0f, "at least three repeats are present");
    const double ratio = static_cast<double>(p2) / static_cast<double>(p1);
    check(std::fabs(ratio - expected) < 0.01,
          "the decay ratio is the documented feedback law, expected 0.496, got " + std::to_string(ratio));
    check(p3 < p2 && p2 < p1, "the repeats decay monotonically");
  }

  std::printf("[6] EFB=127 is stable, on an impulse and on a sustained input\n");
  {
    SnesEcho echo;
    check(echo.configure(echoState(2, 127, 127, oneTap(7)), kDspRate), "configure() at maximum feedback");
    const std::size_t delay = echo.delaySamples();
    const std::vector<float> wet = impulseResponse(echo, 0.9f, delay * 12);
    bool finite = true;
    bool bounded = true;
    for (const float v : wet) {
      if (!std::isfinite(v)) finite = false;
      if (std::fabs(v) > 1.0f) bounded = false;
    }
    check(finite, "every impulse-response sample is finite at EFB=127");
    check(bounded, "every impulse-response sample stays within full scale at EFB=127");
    const float early = peakAbs(wet, delay, delay * 2);
    const float late = peakAbs(wet, delay * 10, delay * 12);
    // At EFB=127 the loop gain is (127/128)^2 = 0.9846, so the tail decays SLOWLY - about 15% over ten
    // repeats, which is the hardware behaviour rather than a fault. What must hold is that it decays at
    // all and stays bounded; a wrapping (rather than clamped) feedback adder grows instead.
    check(late > 0.0f && late < early * 0.95f, "the tail decays rather than growing (early " +
                                                  std::to_string(early) + ", late " +
                                                  std::to_string(late) + ")");

    // A sustained full-scale send is the case a wrapping feedback adder can turn into an oscillator:
    // run two seconds of it, then release, and require both boundedness and a real decay.
    SnesEcho sustained;
    check(sustained.configure(echoState(2, 127, 127, oneTap(7)), kDspRate), "configure() for the stress run");
    const std::size_t stressFrames = static_cast<std::size_t>(kDspRate) * 2;
    std::vector<float> out(stressFrames, 0.0f);
    for (std::size_t f = 0; f < stressFrames; ++f) {
      float left = 0.0f;
      float right = 0.0f;
      sustained.process(0.9f, -0.9f, &left, &right);
      out[f] = left;
    }
    bool stressBounded = true;
    for (const float v : out) {
      if (!std::isfinite(v) || std::fabs(v) > 1.0f) stressBounded = false;
    }
    check(stressBounded, "a sustained full-scale send stays bounded at EFB=127");
    const double driven = windowRms(out, stressFrames / 2, stressFrames);
    check(driven > 0.01, "the stress run actually produced echo energy, got " + std::to_string(driven));
    // TWO SECONDS OF SILENCE after the drive, then compare its first half-second with its last: at the
    // EFB=127 loop gain the decay is slow but a genuine one (0.9846 per 80 ms pass), so the two windows
    // differ by about 0.45x. A holding oscillator would show equal RMS and a wrapping adder would grow.
    const std::size_t releaseFrames = static_cast<std::size_t>(kDspRate) * 2;
    std::vector<float> release(releaseFrames, 0.0f);
    for (std::size_t f = 0; f < releaseFrames; ++f) {
      float left = 0.0f;
      float right = 0.0f;
      sustained.process(0.0f, 0.0f, &left, &right);
      release[f] = left;
    }
    bool releaseFinite = true;
    for (const float v : release) {
      if (!std::isfinite(v) || std::fabs(v) > 1.0f) releaseFinite = false;
    }
    check(releaseFinite, "the release after a sustained full-scale drive stays finite and bounded");
    const double firstRelease = windowRms(release, 0, 16000);                            // 0..0.5 s
    const double lastRelease = windowRms(release, releaseFrames - 16000, releaseFrames);  // 1.5..2 s
    check(lastRelease < firstRelease * 0.95,
          "the sustained echo decays once the input stops (" + std::to_string(lastRelease) +
              " below " + std::to_string(firstRelease) + ")");
  }

  std::printf("[7] EVOL=0 and FLG-disabled silence the wet path; the controls do not\n");
  {
    SnesEcho zeroVolume;
    check(zeroVolume.configure(echoState(5, 70, 0, oneTap(7)), kDspRate), "configure() with EVOL=0");
    const std::vector<float> silent =
        impulseResponse(zeroVolume, 0.5f, zeroVolume.delaySamples() + 64);
    check(firstNonZero(silent) == silent.size(), "EVOL=0 produces no wet output at all");

    SnesEcho control;
    check(control.configure(echoState(5, 70, 127, oneTap(7)), kDspRate), "configure() as the EVOL=127 control");
    const std::vector<float> audible = impulseResponse(control, 0.5f, control.delaySamples() + 64);
    check(firstNonZero(audible) == control.delaySamples(),
          "the EVOL=127 control DOES produce the echo, so the silence above is real");

    SnesEcho disabled;
    check(disabled.configure(echoState(5, 70, 127, oneTap(7), /*enabled=*/false), kDspRate),
          "configure() with the FLG write-enable clear");
    const std::vector<float> muted = impulseResponse(disabled, 0.5f, disabled.delaySamples() + 64);
    check(firstNonZero(muted) == muted.size(), "a disabled echo writes nothing and returns silence");
  }

  std::printf("[8] the 32 kHz unit is stepped at the host rate\n");
  {
    // AT 44.1 AND 48 kHz the unit converts, so the echo carries the conversion's own group delay on top of
    // EDL. The delay is measured at the impulse peak (the leading edge appears earlier because the input
    // kernel is symmetric), which is why `wetDelayHostSamples()` exists rather than a hard-coded length.
    for (const double rate : {44100.0, 48000.0}) {
      SnesEcho echo;
      check(echo.configure(echoState(5, 0, 127, oneTap(7)), rate),
            "configure() at " + std::to_string(rate) + " Hz");
      check(echo.delaySamples() == 5 * kEdlSamples, "the DSP-side delay is still 2560 samples");
      check(echo.hostRateConverted(), "the host rate takes the band-limited conversion path");
      check(echo.wetDelayHostSamples() > 40 && echo.wetDelayHostSamples() < 100,
            "the reported conversion delay is tens of host samples, got " +
                std::to_string(echo.wetDelayHostSamples()));
      const double increment = rate / kDspRate;  // host samples per DSP step
      const std::size_t delayed = static_cast<std::size_t>(5.0 * kEdlSamples * increment + 0.5);
      const std::vector<float> wet = impulseResponse(echo, 0.5f, delayed + 400);
      const std::size_t peak = argmaxAbs(wet);
      const std::size_t expectedPeak = delayed + echo.wetDelayHostSamples();
      check(peak + 4 >= expectedPeak && peak <= expectedPeak + 4,
            "at " + std::to_string(rate) + " Hz, 80 ms of DSP delay appears at " +
                std::to_string(expectedPeak) + " host samples (peak), got " + std::to_string(peak));
      // The leading edge cannot precede the EDL delay itself, and with the input kernel's half-length it
      // starts about H_in host samples after the nominal EDL position.
      const std::size_t first = firstNonZero(wet);
      const std::size_t expectedFirst = delayed + akseq::chip::kSnesEchoInputHalf;
      // The threshold-crossing edge is within a few host samples: the kernels' leading taps are tiny, and at
      // 48 kHz the step grid lands a little differently. Six samples is still far inside one DSP step.
      check(first + 6 >= expectedFirst && first <= expectedFirst + 6,
            "at " + std::to_string(rate) + " Hz, the echo's leading edge is at " +
                std::to_string(expectedFirst) + " host samples, got " + std::to_string(first));
    }

    // AT 32 kHz there is no conversion and no latency: the class runs the hardware arithmetic. This is
    // the control that keeps every sample-exact check above on the exact path.
    SnesEcho exact;
    check(exact.configure(echoState(5, 0, 127, oneTap(7)), kDspRate), "configure() at 32 kHz");
    check(!exact.hostRateConverted(), "32 kHz is the exact hardware path, not the conversion");
    check(exact.wetDelayHostSamples() == 0, "the exact path has no conversion delay");
    const std::vector<float> exactWet = impulseResponse(exact, 0.5f, exact.delaySamples() + 64);
    check(firstNonZero(exactWet) == exact.delaySamples(),
          "at 32 kHz the first wet sample is still exactly EDL*512");
  }

  std::printf("[9] Player: the model field ALONE switches the S-DSP echo on\n");
  {
    const std::size_t frames = static_cast<std::size_t>(kDspRate) * 2;  // 2 s: music to 1 s, tail after
    const std::size_t half = frames / 2;

    SnesEchoState state = echoState(5, 90, 127, oneTap(7));
    const std::vector<std::int16_t> dry = renderPcm(echoSequence(SnesEchoState{}), frames);
    const std::vector<std::int16_t> echo = renderPcm(echoSequence(state), frames);
    check(peakPcm(dry) > 1000, "the dry reference is audible (peak " + std::to_string(peakPcm(dry)) + ")");
    check(peakPcm(echo) > 1000, "the echo render is audible (peak " + std::to_string(peakPcm(echo)) + ")");
    const std::size_t differ = differingSamples(dry, echo);
    check(differ > 1000, "the echo render differs from the same song without the model (differing samples " +
                             std::to_string(differ) + ")");

    // The echo must outlast the notes and decay. Windows are output frames at 32 kHz.
    const double echoEarly = pcmRms(echo, half + 1000, half + 3000);        // 1.03..1.09 s
    const double echoLate = pcmRms(echo, half + 6000, half + 8000);         // 1.19..1.25 s
    const auto diffWindowRms = [&](std::size_t begin, std::size_t end) {
      double sum = 0.0;
      std::size_t n = 0;
      for (std::size_t frame = begin; frame < end && frame * 2 + 1 < echo.size(); ++frame) {
        const double l = (static_cast<double>(echo[frame * 2]) - dry[frame * 2]) / 32768.0;
        const double r = (static_cast<double>(echo[frame * 2 + 1]) - dry[frame * 2 + 1]) / 32768.0;
        sum += l * l + r * r;
        n += 2;
      }
      return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
    };
    std::printf("  [9] measured: peak dry=%d echo=%d; music-window rms dry=%.5f echo=%.5f diff=%.5f; "
                "late-window rms dry=%.5f echo=%.5f diff=%.5f; echo decay first=%.5f second=%.5f; differ=%zu\n",
                peakPcm(dry), peakPcm(echo), pcmRms(dry, 6400, 12800), pcmRms(echo, 6400, 12800),
                diffWindowRms(6400, 12800), pcmRms(dry, half + 1000, half + 3000), echoEarly,
                diffWindowRms(half + 1000, half + 3000), echoEarly, echoLate, differ);
    // THE ECHO ADDS ENERGY OVERALL, but a single window is allowed to phase-cancel: the wet is a delayed
    // copy, so against a decaying periodic release it can be ~147 degrees out of phase (MEASURED: wet RMS
    // 0.085 in this window against dry 0.080 produced a total of 0.047). The invariant that cannot be
    // faked by interference is the whole-render energy and the PEAK: the render was 11,531 against the
    // dry 6,045, i.e. 1.9x. That is the "the effect is actually switched on" check.
    const double dryTotal = pcmRms(dry, 0, frames);
    const double echoTotal = pcmRms(echo, 0, frames);
    check(peakPcm(echo) > peakPcm(dry) * 13 / 10,
          "the echo raises the render's peak (" + std::to_string(peakPcm(echo)) + " against " +
              std::to_string(peakPcm(dry)) + ")");
    check(echoTotal > dryTotal * 1.1,
          "the echo raises the whole render's energy (" + std::to_string(echoTotal) + " against " +
              std::to_string(dryTotal) + ")");
    check(echoLate < echoEarly, "the echo tail decays (" + std::to_string(echoLate) + " below " +
                                    std::to_string(echoEarly) + ")");
    check(echoLate > 0.0005, "the tail is still measurable a quarter of a second later, got " +
                                 std::to_string(echoLate));

    // THE NEGATIVE CONTROLS: a model that is present but silent (EVOL=0) and one whose FLG write-enable
    // is clear must render EXACTLY the dry reference. If the Player had switched the effect on by
    // guessing - or forgot to honour the volume/enable fields - these differ.
    SnesEchoState zeroVolume = state;
    zeroVolume.volume = 0;
    const std::vector<std::int16_t> silent = renderPcm(echoSequence(zeroVolume), frames);
    check(differingSamples(dry, silent) == 0, "EVOL=0 renders byte-identically to no effect");
    SnesEchoState disabled = state;
    disabled.enabled = false;
    const std::vector<std::int16_t> flgOff = renderPcm(echoSequence(disabled), frames);
    check(differingSamples(dry, flgOff) == 0, "an FLG-disabled model renders byte-identically to no effect");
  }

  std::printf("[10] the importers carry a real snapshot's registers into Sequence::snesEcho\n");
  {
    // THE SNAPSHOT PATH IS THE ONE THAT CAN BE EXACT, and this is where it is measured: a real `.spc`
    // decoded through the real importer must land the file's own DSP registers on the model. The
    // expected values are read HERE from the file's raw DSP block (`.spc` = header, 64 KiB ARAM, then
    // the 128 registers at 0x10100), not from the constants the implementation uses.
    const auto checkSnapshot = [](const char* driver, const std::vector<std::uint8_t>& spc,
                                  const akseq::codec::akao::SnesEchoState& echo) {
      if (spc.size() < static_cast<std::size_t>(0x10100) + 0x80) {
        std::printf("  %s fixture unavailable: the snapshot half of [10] is skipped, the rest of this "
                    "test never skips\n", driver);
        return;
      }
      const std::uint8_t* dsp = spc.data() + 0x10100;
      check(echo.present, std::string(driver) + " sets snesEcho.present");
      check(echo.delay == (dsp[0x7D] & 0x0Fu), std::string(driver) + " delay is the snapshot's EDL ($7D)");
      check(echo.feedback == dsp[0x0D], std::string(driver) + " feedback is the snapshot's EFB ($0D)");
      check(echo.volume == std::max(dsp[0x2C] & 0x7F, dsp[0x3C] & 0x7F),
            std::string(driver) + " volume is the snapshot's EVOL ($2C/$3C)");
      bool firMatches = true;
      for (std::size_t tap = 0; tap < 8; ++tap) {
        if (echo.fir[tap] != dsp[0x0F + tap * 0x10]) firMatches = false;
      }
      check(firMatches, std::string(driver) + " FIR taps are $0F..$7F");
      check(echo.routingMask == dsp[0x4D], std::string(driver) + " routing mask is EON ($4D)");
      check(echo.enabled == ((dsp[0x6C] & 0x20u) == 0u),
            std::string(driver) + " enabled is FLG bit 5 clear");
      // THE MAIN VOLUME IS NOT AN ECHO REGISTER, BUT THE ECHO'S BALANCE DEPENDS ON IT (docs/175 WP-G):
      // the S-DSP output stage scales the dry voice mix by MVOL and leaves the echo send/return alone, so
      // a model that drops this number renders every song's echo at the wrong level against the notes.
      check(echo.mainVolume == std::max(dsp[0x0C] & 0x7Fu, dsp[0x1C] & 0x7Fu),
            std::string(driver) + " main volume is the snapshot's MVOL ($0C/$1C), got " +
                std::to_string(echo.mainVolume));
      check(!echo.source.empty(), std::string(driver) + " source string is set");
    };
    const auto ff4 = readFixture(std::string(AKSEQ_FF4_DIR) + "/01 The Prelude.spc");
    if (ff4.size() >= static_cast<std::size_t>(0x10100) + 0x80) {
      const auto decoded = akseq::codec::snes::decodeSpcToFf7(
          ff4, akseq::codec::snes::SnesConvertOptions{});
      check(decoded.ok(), "FF4 decodeSpcToFf7 accepts a real .spc snapshot");
      if (decoded.ok()) checkSnapshot("FF4", ff4, decoded.value.snesEcho);
      if (decoded.ok()) {
        check(decoded.value.snesEcho.delay == 5 && decoded.value.snesEcho.feedback == 85 &&
                  decoded.value.snesEcho.volume == 35,
              "the FF4 corpus fixture decodes to EDL 5 / EFB 85 / EVOL 35 (the docs/31 measurements)");
      }
    } else {
      std::printf("  FF4 fixture unavailable: the snapshot half of [10] is skipped, the rest of this "
                  "test never skips\n");
    }
    const auto ff5 = readFixture(std::string(AKSEQ_FF5_DIR) + "/101 Ahead on our Way.spc");
    if (ff5.size() >= static_cast<std::size_t>(0x10100) + 0x80) {
      const auto decoded = akseq::codec::snes::decodeFf5SpcToFf7(
          ff5, akseq::codec::snes::Ff5ConvertOptions{});
      check(decoded.ok(), "FF5 decodeFf5SpcToFf7 accepts a real .spc snapshot");
      if (decoded.ok()) checkSnapshot("FF5", ff5, decoded.value.snesEcho);
      if (decoded.ok()) {
        check(decoded.value.snesEcho.delay == 5,
              "the FF5 corpus fixture decodes to EDL 5 = 80 ms (docs/44 section 5.2.1)");
      }
    } else {
      std::printf("  FF5 fixture unavailable: the snapshot half of [10] is skipped, the rest of this "
                  "test never skips\n");
    }
    // THE FF6 PRELUDE, the docs/175 WP-G fixture: its snapshot is where the main-volume law was measured
    // (MVOL $0C/$1C = $3F = 63, and the echo return is only at the oracle's level once the model carries
    // it). The register values are read from the file's own DSP block here, not from constants.
    const auto ff6 = readFixture(std::string(AKSEQ_FF6_DIR) + "/316 The Prelude.spc");
    if (ff6.size() >= static_cast<std::size_t>(0x10100) + 0x80) {
      const auto parsed = akseq::codec::snes::SpcSnapshot::fromBytes(ff6);
      check(parsed.ok(), "the FF6 Prelude snapshot parses");
      if (parsed.ok()) {
        const auto decoded = akseq::codec::snes::decodeFf6SpcToFf7(parsed.value);
        check(decoded.ok(), "decodeFf6SpcToFf7 accepts the FF6 Prelude snapshot");
        if (decoded.ok()) checkSnapshot("FF6", ff6, decoded.value.snesEcho);
        if (decoded.ok()) {
          check(decoded.value.snesEcho.mainVolume == 63,
                "the FF6 Prelude's snapshot runs MVOL $3F = 63 (the oracle's echo/dry balance needs it)");
          check(decoded.value.snesEcho.delay == 5 && decoded.value.snesEcho.feedback == 0x46 &&
                    decoded.value.snesEcho.volume == 25,
                "its echo state decodes to EDL 5 / EFB 70 / EVOL 25 (the snapshot's own registers)");
        }
      }
    } else {
      std::printf("  FF6 fixture unavailable: the snapshot half of [10] is skipped\n");
    }
  }

  std::printf("[11] the host-rate input is anti-aliased: 19 kHz cannot fold to 13 kHz\n");
  {
    // A 19 kHz component in the echo send is above the S-DSP's 16 kHz Nyquist. Decimating to 32 kHz folds
    // it to |32000 - 19000| = 13 kHz. The old box average let that fold through at almost the passband
    // level - MEASURED from the old algorithm: 0.9 dB below an 8 kHz control at 44.1 kHz and 2.1 dB below
    // at 48 kHz, because a step that received a single host sample passed the alias at unity. The
    // band-limited input kernel must put it more than 45 dB below the control (Blackman's -58 dB
    // sidelobe floor is what the kernel can reach, and 48 kHz has less room in the transition).
    constexpr std::size_t kFrames = 30000;
    constexpr std::size_t kSkip = 12000;
    const auto wetRms = [](double hostRate, double hz) {
      SnesEcho echo;
      const bool ok = echo.configure(echoState(2, 0, 127, oneTap(7)), hostRate);
      check(ok, "configure() for the anti-alias check");
      return rmsOf(steadyWet(echo, hz, 0.5, hostRate, kFrames, kSkip));
    };
    for (const double rate : {44100.0, 48000.0}) {
      const double pass = wetRms(rate, 8000.0);
      const double fold = wetRms(rate, 19000.0);
      std::printf("  at %.0f Hz: 8 kHz control rms %.4f; 19 kHz fold rms %.6f (%.1f dB below control)\n",
                  rate, pass, fold,
                  20.0 * std::log10(std::max(pass, 1.0e-12) / std::max(fold, 1.0e-12)));
      check(pass > 0.30 && pass < 0.40,
            "the 8 kHz control passes at the unit's own level (" + std::to_string(pass) + ")");
      check(fold < pass * 0.0056,
            "the 19 kHz fold is more than 45 dB below the passband control, got " +
                std::to_string(fold));
    }
  }

  std::printf("[12] the wet return is reconstructed: no 20 kHz image of a 12 kHz tail\n");
  {
    // The old zero-order hold emitted each 32 kHz wet value for one or two host samples, which put an
    // image of a 12 kHz component at 20 kHz at -4.8 dB relative to the tone (measured from the old
    // algorithm). The sinc reconstruction must put that image more than 40 dB down while leaving the
    // 12 kHz component itself at unity.
    constexpr std::size_t kFrames = 30000;
    constexpr std::size_t kSkip = 12000;
    for (const double rate : {44100.0, 48000.0}) {
      SnesEcho echo;
      check(echo.configure(echoState(2, 0, 127, oneTap(7)), rate),
            "configure() for the wet-reconstruction check");
      const std::vector<float> wet = steadyWet(echo, 12000.0, 0.5, rate, kFrames, kSkip);
      const double signal = binMagnitude(wet, 12000.0 / rate);
      const double image = binMagnitude(wet, (kDspRate - 12000.0) / rate);
      const double imageDb =
          20.0 * std::log10(std::max(image, 1.0e-12) / std::max(signal, 1.0e-12));
      std::printf("  at %.0f Hz: 12 kHz tail %.4f, 20 kHz image %.6f (%.1f dB)\n", rate, signal,
                  image, imageDb);
      check(signal > 0.30, "the 12 kHz tail passes at the unit's own level (" +
                               std::to_string(signal) + ")");
      check(imageDb < -40.0,
            "the 20 kHz image is more than 40 dB down, got " + std::to_string(imageDb) + " dB");
    }
  }

  std::printf("[13] Player at 44.1 kHz: the converted echo is audible, decays, and the dry path stays\n");
  {
    // The unit's own checks above are synthetic; this is the integration one. At 44.1 kHz the Player
    // renders through the band-limited conversion, so the echo must still be present, positive on the
    // peak, and decaying after the notes - a conversion that accidentally returns zeros would pass all
    // the arithmetic checks above and fail this.
    const std::size_t frames = static_cast<std::size_t>(44100.0) * 2;
    SnesEchoState state = echoState(5, 90, 127, oneTap(7));
    const std::vector<std::int16_t> dry = renderPcm(echoSequence(SnesEchoState{}), frames, 44100.0);
    const std::vector<std::int16_t> echo = renderPcm(echoSequence(state), frames, 44100.0);
    check(peakPcm(dry) > 1000, "the 44.1 kHz dry reference is audible (peak " +
                                   std::to_string(peakPcm(dry)) + ")");
    check(differingSamples(dry, echo) > 1000,
          "the 44.1 kHz echo render differs from the same song without the model (" +
              std::to_string(differingSamples(dry, echo)) + " differing samples)");
    check(peakPcm(echo) > peakPcm(dry) * 13 / 10,
          "the converted echo raises the render's peak (" + std::to_string(peakPcm(echo)) +
              " against " + std::to_string(peakPcm(dry)) + ")");
    const auto diffWindowRms = [&](std::size_t begin, std::size_t end) {
      double sum = 0.0;
      std::size_t n = 0;
      for (std::size_t frame = begin; frame < end && frame * 2 + 1 < echo.size(); ++frame) {
        const double l = (static_cast<double>(echo[frame * 2]) - dry[frame * 2]) / 32768.0;
        const double r =
            (static_cast<double>(echo[frame * 2 + 1]) - dry[frame * 2 + 1]) / 32768.0;
        sum += l * l + r * r;
        n += 2;
      }
      return n == 0 ? 0.0 : std::sqrt(sum / static_cast<double>(n));
    };
    const double early = diffWindowRms(44100 + 1000, 44100 + 3000);  // 1.02..1.07 s
    const double late = diffWindowRms(44100 + 6000, 44100 + 8000);   // 1.14..1.18 s
    std::printf("  44.1 kHz echo tail: early %.5f, late %.5f\n", early, late);
    check(late < early, "the 44.1 kHz echo tail decays (" + std::to_string(late) + " below " +
                            std::to_string(early) + ")");
    check(late > 0.0005, "the 44.1 kHz tail is still measurable, got " + std::to_string(late));
  }

  std::printf("[14] a real FF5 snapshot: the echo's level at 32, 44.1 and 48 kHz\n");
  {
    // The synthetic checks above are the unit's arithmetic. THIS is the real-song integration: the same
    // FF5 import the app plays, rendered through the Player at the hardware rate and at the two host
    // rates, with the echo soloed (wet only) and bypassed (dry reference). It catches the case the unit
    // tests cannot: a host-rate conversion that is correct in isolation but wired at the wrong level or
    // the wrong time in the Player.
    const auto ff5 = readFixture(std::string(AKSEQ_FF5_DIR) + "/101 Ahead on our Way.spc");
    if (ff5.size() < 0x10100) {
      std::printf("  FF5 fixture unavailable: the real-song half of [14] is skipped\n");
    } else {
      const auto decoded = akseq::codec::snes::decodeFf5SpcToFf7(
          ff5, akseq::codec::snes::Ff5ConvertOptions{});
      check(decoded.ok(), "FF5 decodeFf5SpcToFf7 accepts the echo fixture");
      if (decoded.ok()) {
        const auto renderMode = [&](double rate, bool bypass, bool solo) {
          akseq::play::PlayerOptions options;
          options.sampleRate = static_cast<unsigned>(rate);
          options.playbackSeconds = 0.0;
          options.fadeSeconds = 0.0;
          akseq::play::Player player(decoded.value, options);
          player.setReverbBypassed(bypass);
          player.setReverbSoloed(solo);
          const std::size_t frames = static_cast<std::size_t>(rate) * 2;  // 2 s of the song
          std::vector<std::int16_t> pcm(frames * 2, 0);
          player.render(pcm.data(), frames);
          return pcm;
        };
        double hardwareWet = 0.0;
        for (const double rate : {32000.0, 44100.0, 48000.0}) {
          const auto dry = renderMode(rate, /*bypass=*/true, /*solo=*/false);
          const auto wet = renderMode(rate, /*bypass=*/false, /*solo=*/true);
          const auto full = renderMode(rate, /*bypass=*/false, /*solo=*/false);
          const std::size_t frames = dry.size() / 2;
          const double dryRms = pcmRms(dry, 0, frames);
          const double wetRms = pcmRms(wet, 0, frames);
          const double fullRms = pcmRms(full, 0, frames);
          std::printf("  at %.0f Hz: dry %.5f, echo-only %.5f (%.3f x dry), full %.5f\n", rate,
                      dryRms, wetRms, wetRms / std::max(dryRms, 1.0e-9), fullRms);
          check(wetRms > 0.001, "the real song's echo is audible at " + std::to_string(rate) +
                                    " Hz (" + std::to_string(wetRms) + ")");
          check(fullRms > dryRms * 1.01,
                "the echo raises the whole render at " + std::to_string(rate) + " Hz (" +
                    std::to_string(fullRms) + " against " + std::to_string(dryRms) + ")");
          if (rate == 32000.0) {
            hardwareWet = wetRms;
          } else {
            check(wetRms > hardwareWet * 0.5 && wetRms < hardwareWet * 2.0,
                  "the converted echo's level at " + std::to_string(rate) +
                      " Hz is within 6 dB of the 32 kHz path (" + std::to_string(wetRms) +
                      " against " + std::to_string(hardwareWet) + ")");
          }
        }
      }
    }
  }

  std::printf("[15] FF6 316: the S-DSP main volume (MVOL) sets the wet/dry balance\n");
  {
    // THE LAW, MEASURED AGAINST THE ORACLE AND THE HARDWARE (docs/175 WP-G, 2026-11-11). The S-DSP's output
    // stage is `out = MVOL * voiceSum + echoReturn`: the main volume scales the DRY path only, while the
    // echo SEND is tapped from the voice sum BEFORE it and the echo return is added unscaled. The FF6
    // Prelude snapshot runs MVOL $0C/$1C = $3F = 63, i.e. the dry is at 63/128 = -6.16 dB, so its echo is
    // that much MORE prominent than a model that applies no main volume at all.
    //
    // THE ORACLE NUMBER: spcplay renders the snapshot, and a measurement-only copy of the .spc whose driver
    // FIR shadow (ARAM $66..$6D) is zeroed gives the same song with the echo return exactly zero (the two
    // independent dry references -- FIR zeroed and EVOL shadow $4C/$4D zeroed -- render identically). On
    // that pair, echo/dry = 0.015621/0.033779 = -6.70 dB. THIS RENDER measured -11.89 dB before the law was
    // carried into the model: exactly 20*log10(128/63) = 6.16 dB of it missing, plus the fixture's own
    // statistical difference.
    const std::string path = std::string(AKSEQ_FF6_DIR) + "/316 The Prelude.spc";
    const auto spc = readFixture(path);
    if (spc.size() < static_cast<std::size_t>(0x10100) + 0x80) {
      std::printf("  FF6 fixture unavailable: [15] is skipped\n");
    } else {
      const auto parsed = akseq::codec::snes::SpcSnapshot::fromBytes(spc);
      check(parsed.ok(), "[15] the FF6 Prelude snapshot parses");
      if (parsed.ok()) {
        const auto decoded = akseq::codec::snes::decodeFf6SpcToFf7(parsed.value);
        check(decoded.ok(), "[15] decodeFf6SpcToFf7 accepts it");
        if (decoded.ok()) {
          const std::size_t frames = static_cast<std::size_t>(kDspRate) * 6;  // 6 s is enough for the ratio
          const auto render = [&](bool bypass) {
            akseq::play::PlayerOptions options;
            options.sampleRate = static_cast<unsigned>(kDspRate);
            options.playbackSeconds = 0.0;
            options.fadeSeconds = 0.0;
            akseq::play::Player player(decoded.value, options);
            player.setReverbBypassed(bypass);
            std::vector<std::int16_t> pcm(frames * 2, 0);
            player.render(pcm.data(), frames);
            return pcm;
          };
          const auto dry = render(/*bypass=*/true);
          const auto full = render(/*bypass=*/false);
          double echoEnergy = 0.0;
          double dryEnergy = 0.0;
          std::size_t n = 0;
          for (std::size_t i = 0; i < dry.size(); ++i) {
            const double d = static_cast<double>(full[i] - dry[i]) / 32768.0;
            const double r = static_cast<double>(dry[i]) / 32768.0;
            echoEnergy += d * d;
            dryEnergy += r * r;
            ++n;
          }
          const double echoRms = std::sqrt(echoEnergy / static_cast<double>(n));
          const double dryRms = std::sqrt(dryEnergy / static_cast<double>(n));
          const double ratioDb = 20.0 * std::log10(std::max(echoRms, 1.0e-12) /
                                                   std::max(dryRms, 1.0e-12));
          std::printf("  [15] measured: echo rms %.6f, dry rms %.6f, echo/dry %+.2f dB "
                      "(oracle -6.70 dB, and MVOL 63 predicts the no-MVOL model is 6.16 dB low)\n",
                      echoRms, dryRms, ratioDb);
          check(std::fabs(ratioDb - (-6.70)) < 2.0,
                "[15] the fixture's echo/dry balance is within 2 dB of the oracle's -6.70 dB, got " +
                    std::to_string(ratioDb));
          // THE MODEL MUST CARRY THE REGISTER, or the balance is right only by accident of this render
          // path: the law is the snapshot's MVOL, read from $0C/$1C of the real file.
          const int mvol = std::max(spc[0x10100 + 0x0C] & 0x7F, spc[0x10100 + 0x1C] & 0x7F);
          check(mvol == 63 && decoded.value.snesEcho.mainVolume == 63,
                "[15] the model carries the snapshot's MVOL 63 (decoded " +
                    std::to_string(decoded.value.snesEcho.mainVolume) + ")");
        }
      }
    }
  }

  // ---- [16] THE S-DSP MATERIAL JOIN: A ROW THAT NAMES A DIR SLOT MUST NOT FALL BACK TO ITS ORDINAL --------
  //
  // Defect (measured 2026-11-15, the SMRPG drum report; `buildSpcSdspMaterial` in play/sdsp_engine.cpp): the
  // legacy-ordinal fallback fired for ANY row whose sample had not resolved - including a row that NAMES a DIR
  // slot whose entry did not decode. Such a row then sounded whatever sample occupied the row's own ORDINAL
  // instead of being counted missing: for a drum row that is an arbitrary melodic or wave sample at the drum's
  // key, a pitched buzzy hit with no counter saying anything was missing ("a ton of sawtooth waves instead of
  // drums"). The fallback belongs to a row that names NO slot (an articulation with sourceDirSlot 0xFFFF, the
  // Suzuki/N-SPC program-order builds), which is the second half of this check.
  //
  // The fixture is a 64 KiB ARAM whose DIR page 0x20 holds ONE valid entry (slot 0: a single END+LOOP block at
  // $1000) and one refused entry (slot 5: start $FFFF, past the image). Two one-row banks drive it.
  {
    std::printf("== [16] the S-DSP material join: named-but-undecodable rows stay empty ==\n");
    std::vector<std::uint8_t> aram(0x10000, 0);
    // A one-block BRR stream at $1000: header $03 = END + LOOP, all sample nibbles zero.
    aram[0x1000] = 0x03;
    const std::size_t dirAddress = 0x20 * 256;
    aram[dirAddress + 0] = 0x00;  // start $1000
    aram[dirAddress + 1] = 0x10;
    aram[dirAddress + 2] = 0x00;  // loop $1000
    aram[dirAddress + 3] = 0x10;
    aram[dirAddress + 5 * 4 + 0] = 0xFF;  // slot 5: start $FFFF, past the image -> refused
    aram[dirAddress + 5 * 4 + 1] = 0xFF;
    const std::span<const std::uint8_t> aramSpan(aram.data(), aram.size());
    check(akseq::play::sdspSampleFromAram(aramSpan, 0x20, 0).has_value(),
          "[16] the fixture's DIR slot 0 decodes");
    check(!akseq::play::sdspSampleFromAram(aramSpan, 0x20, 5).has_value(),
          "[16] the fixture's DIR slot 5 is refused (start past the image)");

    const std::vector<std::uint8_t> dsp(0x80, 0);
    akseq::play::AkaoBank namedBank;
    akseq::play::AkaoArticulation named;
    named.sourceDirSlot = 5;  // NAMES slot 5, which does not decode
    named.percussionIndex = 3;
    named.drumUnityKey = 63;
    namedBank.articulations.push_back(named);
    namedBank.articulationNames.push_back("drum with an undecodable slot");
    const akseq::play::SpcSdspMaterial namedMaterial =
        akseq::play::buildSpcSdspMaterial(aramSpan, 0x20, &namedBank, dsp);
    check(namedMaterial.rows == 1 && namedMaterial.resolved == 0 &&
              namedMaterial.samples[0].brr.empty(),
          "[16] a row that NAMES an undecodable DIR slot stays EMPTY (counted missing), it does not sound its "
          "ordinal's sample");

    akseq::play::AkaoBank unnamedBank;
    akseq::play::AkaoArticulation unnamed;
    unnamed.sourceDirSlot = 0xFFFF;  // names NO slot: the Suzuki/N-SPC program-order build
    unnamedBank.articulations.push_back(unnamed);
    unnamedBank.articulationNames.push_back("program-order row");
    const akseq::play::SpcSdspMaterial unnamedMaterial =
        akseq::play::buildSpcSdspMaterial(aramSpan, 0x20, &unnamedBank, dsp);
    check(unnamedMaterial.resolved == 1 && !unnamedMaterial.samples[0].brr.empty(),
          "[16] a row that names NO slot still uses the legacy ordinal (row 0 -> DIR slot 0)");
  }

  std::printf("\nchecks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
