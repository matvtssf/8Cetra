// NES (2A03) sample-bank synthesis — see nes_bank.h for why this exists and where each law comes
// from (docs/35 §1.2-1.3, docs/38 §3, docs/39 §3.1 and §5, docs/40 Phase 2).

#include "akseq/codec/nes/nes_bank.h"
#include "akseq/codec/nes/nes_kick_recording.h"

#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include "akseq/chip/spu_adpcm.h"
#include <vector>

namespace akseq::codec::nes {
namespace {

constexpr double kPi = 3.14159265358979323846;

// docs/39 §5.3's filter shapes. The two high-passes are what turn the DAC's DC step into the tight
// double transient with the low thump tail; the low-pass stands in for the console's own roll-off.
struct OnePoleHighPass {
  double coefficient = 0.0;
  double lastInput = 0.0;
  double lastOutput = 0.0;

  void setup(double cutoffHz, double sampleRate) {
    const double rc = 1.0 / (2.0 * kPi * cutoffHz);
    const double dt = 1.0 / sampleRate;
    coefficient = rc / (rc + dt);
  }

  double process(double input) noexcept {
    const double output = coefficient * (lastOutput + input - lastInput);
    lastInput = input;
    lastOutput = output;
    return output;
  }
};

struct OnePoleLowPass {
  double coefficient = 0.0;
  double lastOutput = 0.0;

  void setup(double cutoffHz, double sampleRate) {
    const double rc = 1.0 / (2.0 * kPi * cutoffHz);
    const double dt = 1.0 / sampleRate;
    coefficient = dt / (rc + dt);
  }

  double process(double input) noexcept {
    lastOutput += coefficient * (input - lastOutput);
    return lastOutput;
  }
};

std::int16_t clampToPcm(double value) {
  const long rounded = std::lround(value);
  if (rounded > 32767) return 32767;
  if (rounded < -32768) return -32768;
  return static_cast<std::int16_t>(rounded);
}

// A generated cycle is a whole number of samples, so its realizable pitch is not exactly the law's
// frequency. This is that residual, as the correction to ADD (positive = the cycle plays flat).
int measuredFineTune(double intendedHz, double realizedHz) {
  if (intendedHz <= 0.0 || realizedHz <= 0.0) return 0;
  return static_cast<int>(std::lround(1200.0 * std::log2(intendedHz / realizedHz)));
}

void finishWaveformSample(NesBankSample& sample) {
  const double realized = sample.pcm.empty()
                              ? 0.0
                              : sample.sampleRate / static_cast<double>(sample.pcm.size());
  sample.fineTuneCents = measuredFineTune(sample.hz, realized);
}

std::string kindName(NesVoiceKind kind) {
  switch (kind) {
    case NesVoiceKind::Pulse12: return "Pulse12";
    case NesVoiceKind::Pulse25: return "Pulse25";
    case NesVoiceKind::Pulse50: return "Pulse50";
    case NesVoiceKind::Pulse75: return "Pulse75";
    case NesVoiceKind::Triangle: return "Triangle";
    case NesVoiceKind::NoisePlaceholder: return "NoisePlaceholder";
    case NesVoiceKind::NoiseCode: return "NoiseCode";
    case NesVoiceKind::NoiseCodePeriodic: return "NoiseCodePeriodic";
    case NesVoiceKind::Kick: return "Kick";
  }
  return "Voice";
}

NesPulseDuty dutyForKind(NesVoiceKind kind) noexcept {  switch (kind) {
    case NesVoiceKind::Pulse12: return NesPulseDuty::Duty12;
    case NesVoiceKind::Pulse25: return NesPulseDuty::Duty25;
    case NesVoiceKind::Pulse75: return NesPulseDuty::Duty75;
    default: return NesPulseDuty::Duty50;
  }
}

const char* dutyName(NesPulseDuty duty) noexcept {
  switch (duty) {
    case NesPulseDuty::Duty12: return "Pulse12";
    case NesPulseDuty::Duty25: return "Pulse25";
    case NesPulseDuty::Duty50: return "Pulse50";
    case NesPulseDuty::Duty75: return "Pulse75";
  }
  return "Pulse50";
}

// The generator's own voice kinds (how a cycle was synthesized) mapped onto the program contract's
// voice indices (what a program number names). Two enums because they answer two questions: this one
// says how to make the sound, the contract's says how the sequence asks for it.
NesVoiceIndex contractVoiceOf(NesVoiceKind kind) noexcept {
  switch (kind) {
    case NesVoiceKind::Pulse12: return NesVoiceIndex::Pulse12;
    case NesVoiceKind::Pulse25: return NesVoiceIndex::Pulse25;
    case NesVoiceKind::Pulse50: return NesVoiceIndex::Pulse50;
    case NesVoiceKind::Pulse75: return NesVoiceIndex::Pulse75;
    case NesVoiceKind::Triangle: return NesVoiceIndex::Triangle;
    case NesVoiceKind::NoisePlaceholder:
    case NesVoiceKind::NoiseCode: return NesVoiceIndex::Noise;
    case NesVoiceKind::NoiseCodePeriodic: return NesVoiceIndex::NoisePeriodic;
    case NesVoiceKind::Kick: return NesVoiceIndex::Kick;
  }
  return NesVoiceIndex::Pulse50;
}

}  // namespace

NesVoiceIndex nesVoiceIndexOf(NesVoiceKind kind) noexcept { return contractVoiceOf(kind); }

std::array<std::uint8_t, 8> nesDutySteps(NesPulseDuty duty) noexcept {
  // The 2A03's own sequences (docs/35 §1.2). The high-step counts are 1/2/4/6, which is where the
  // duty-cycle names come from.
  switch (duty) {
    case NesPulseDuty::Duty12: return {0, 1, 0, 0, 0, 0, 0, 0};
    case NesPulseDuty::Duty25: return {0, 1, 1, 0, 0, 0, 0, 0};
    case NesPulseDuty::Duty50: return {0, 1, 1, 1, 1, 0, 0, 0};
    case NesPulseDuty::Duty75: return {1, 0, 0, 1, 1, 1, 1, 1};
  }
  return {0, 1, 1, 1, 1, 0, 0, 0};
}

std::array<int, 32> nesTriangleSteps() noexcept {
  std::array<int, 32> steps{};
  for (int i = 0; i < 16; ++i) {
    steps[static_cast<std::size_t>(i)] = 15 - i;       // 15 down to 0
    steps[static_cast<std::size_t>(i + 16)] = i;       // 0 up to 15
  }
  return steps;
}

double nesPulseHz(int period) noexcept {
  if (period < 0) return 0.0;
  return kNesCpuHz / (16.0 * (static_cast<double>(period) + 1.0));
}

double nesTriangleHz(int period) noexcept {
  if (period < 0) return 0.0;
  return kNesCpuHz / (32.0 * (static_cast<double>(period) + 1.0));
}

// --- the pitch envelope's cents, for the AKAO depth operand ---------------------------------
//
// The period the target's pitch for `key` corresponds to: MIDI 12-TET at A4 = 440 Hz, inverted
// through `nesPulseHz`. The ABSOLUTE accuracy of this does not matter to the depth law, and that is
// worth stating: the cents an offset is worth is `1200 * log2(p / (p + d))`, whose scale is set by
// the RATIO, so a constant factor on `p` cancels. What matters is that p is the right ORDER for the
// note — the same period offset is 6.8 cents at $FEx and 3.4 cents an octave up.
//
// A4 (key 69) is period 253.2: 1789772.727 / (16 * 440) - 1.
double nesPitchPeriodForNote(int key) noexcept {
  const double hz = 440.0 * std::pow(2.0, static_cast<double>(key - 69) / 12.0);
  if (hz <= 0.0) return 0.0;
  return (kNesCpuHz / (16.0 * hz)) - 1.0;
}

double nesPitchUnitCents(double period) noexcept {
  if (period <= 0.0) return 0.0;
  // +1 period -> the frequency falls, so the note goes FLAT and the cents are positive.
  return 1200.0 * std::log2(period / (period + 1.0));
}

int nesPitchDepthForNote(int key, int amplitude) noexcept {
  const double period = nesPitchPeriodForNote(key);
  if (period <= 0.0 || amplitude <= 0) return 0;
  // The swing the hardware makes is `amplitude` period units, so the cents it is worth at THIS note
  // is the unit's cents times the amplitude. (For small offsets the sum of unit swings and the
  // single-swing value agree to well under a tenth of a cent, which is far below the operand's own
  // 1.0175-cent step.)
  const double cents = std::fabs(nesPitchUnitCents(period)) * static_cast<double>(amplitude);
  // AKAO's `0xB5` depth is cents/1.0175 (the measured 65.1/128 cents-per-unit slope). Clamped to
  // 1..127: a computed 0 would be an inaudible vibrato, and the source asked for one.
  const int depth = static_cast<int>(std::lround(cents / 1.0175));
  return std::clamp(depth, 1, 127);
}

double nesMixerTndLevel(int dmcLevel) noexcept {
  if (dmcLevel <= 0) return 0.0;                       // dmc 0 leaves the mixer at silence
  const double dmc = static_cast<double>(std::min(dmcLevel, 127));
  return 159.79 / ((kNesDmcMixerWeight / dmc) + 100.0);
}

double nesSampleHz(const NesBankSample& sample) noexcept {
  if (sample.pcm.empty()) return 0.0;
  return sample.sampleRate / static_cast<double>(sample.pcm.size());
}

double nesSampleTuningCents(const NesBankSample& sample, int playKey) noexcept {
  const double realized = nesSampleHz(sample);
  if (realized <= 0.0 || sample.hz <= 0.0) return 0.0;
  const double expected =
      sample.hz * std::pow(2.0, static_cast<double>(playKey - sample.unityKey) / 12.0);
  return 1200.0 * std::log2(expected / realized);
}

NesBankSample synthesizeNesPulse(NesPulseDuty duty, int period, double sampleRate, int unityKey,
                                 int amplitude) {
  NesBankSample sample;
  sample.name = dutyName(duty);
  sample.sampleRate = sampleRate;
  sample.unityKey = unityKey;
  sample.looped = true;
  sample.loopStartSample = 0;
  sample.period = period;
  sample.hz = nesPulseHz(period);

  const auto steps = nesDutySteps(duty);
  const int highSteps = static_cast<int>(std::count(steps.begin(), steps.end(), std::uint8_t{1}));
  const double highFraction = static_cast<double>(highSteps) / 8.0;
  // MEAN-ZERO, because the console's output high-passes remove the duty's DC: a 12.5% cycle is a
  // short tall pulse over a shallow negative floor, which is what this builds.
  const double high = static_cast<double>(amplitude) * (1.0 - highFraction);
  const double low = -static_cast<double>(amplitude) * highFraction;

  const double idealSamples = sample.hz > 0.0 ? sampleRate / sample.hz : 0.0;
  const std::size_t length =
      static_cast<std::size_t>(std::max(8.0, std::round(idealSamples)));
  sample.pcm.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    const std::size_t step = (i * 8) / length;         // 0..7, one duty step per eighth of the cycle
    sample.pcm.push_back(clampToPcm(steps[step] != 0 ? high : low));
  }
  finishWaveformSample(sample);
  return sample;
}

NesBankSample synthesizeNesTriangle(int period, double sampleRate, int unityKey, int amplitude) {
  NesBankSample sample;
  sample.name = "Triangle";
  sample.sampleRate = sampleRate;
  // THE SAMPLE'S DECLARED KEY MUST MATCH THE PITCH IT ACTUALLY CONTAINS. The ramp below is one cycle of
  // `nesTriangleHz(period)`, which is the TRIANGLE's own law - CPU / (32 * (period + 1)), an octave below
  // the squares' CPU / (16 * (period + 1)) for the same period byte. The caller passes the key that the
  // squares' table would call that period, so the sample's content sits a full octave UNDER the key it was
  // being given. Declaring `unityKey = 60` over an octave-lower ramp made the player sound the triangle at
  // (written pitch - 24): the landing's -12 octave correction AND the sample's own octave, which is
  // exactly the user's "the triangle in some songs is an octave lower". Correcting the sample's tuning
  // (rather than removing the key correction) keeps the model's keys honest - they say what the note
  // sounds as - and leaves the octave in the one place that can be measured: the waveform.
  sample.unityKey = unityKey - 12;
  sample.looped = true;
  sample.loopStartSample = 0;
  sample.period = period;
  sample.hz = nesTriangleHz(period);

  const auto steps = nesTriangleSteps();
  const double idealSamples = sample.hz > 0.0 ? sampleRate / sample.hz : 0.0;
  const std::size_t length =
      static_cast<std::size_t>(std::max(32.0, std::round(idealSamples)));
  sample.pcm.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    // THE CYCLE STARTS ON THE RISING ZERO CROSSING - the note-on click fix.
    //
    // The old code walked the 32-entry table with `(i * 32) / length`, and this dump is what it emitted:
    //
    //     tri dump i=0 step=0 val=15 pcm=24000
    //     tri dump length=338 first=24000 half=-24000 peak=24000
    //
    // so the sample's FIRST value was +FULL SCALE. With `looped = true` and `loopStartSample = 0` the
    // voice re-enters the sample at that value on EVERY key-on - from silence, or from wherever the
    // previous note left it - which is the click: measured on FF3 song 42's triangle track (solo, mask
    // 0xFFFFFFFB) as 761 discontinuities in 20 s, each a jump of 3856 against a local signal of 8, i.e.
    // 62 % of that track's own peak. A triangle has no full-scale edges, so all of it was this phase.
    //
    // `u` runs 0..1 across the period and `sweep` is the triangle 0 -> +1 -> -1 -> 0, so u = 0 is the
    // CROSSING, u = 0.25 the positive peak and u = 0.75 the negative one. The level law is
    // `(value - 7.5) / 7.5`, so value 7.5 IS the audible zero crossing and a sweep of 0 lands exactly
    // there. Pitch, period, tuning and loop length are untouched.
    const double u = static_cast<double>(i) / static_cast<double>(length);
    const double sweep = u < 0.25   ? (4.0 * u)
                         : u < 0.75 ? (2.0 - (4.0 * u))
                                    : ((4.0 * u) - 4.0);
    const int level0 = std::clamp(static_cast<int>(std::lround(7.5 + (sweep * 7.5))), 0, 15);
    const double level = (static_cast<double>(level0) - 7.5) / 7.5;
    sample.pcm.push_back(clampToPcm(level * static_cast<double>(amplitude)));
  }
  finishWaveformSample(sample);
  return sample;
}

NesBankSample synthesizeNesKick(double sampleRate, double widthMs, int amplitude, int unityKey) {
  NesBankSample sample;
  sample.name = "Kick";
  sample.sampleRate = sampleRate;
  // THE KEY THAT PLAYS THE DRUM AT ITS OWN RATE. A recording has no pitch of its own, so "unity" is
  // defined by the sequence: the kick track lands on `kDrumKey` (24), and this must be that key. It
  // defaulted to `NesBankSample`'s 69 and the builder never overrode it, so the 28 ms recording was
  // resampled by 2^((24-69)/12) = 0.0703 - 400 ms of low rumble instead of a drum. The fix is here
  // rather than in the builder so `synthesizeNesKick` and `synthesizeNesVoice` cannot disagree.
  sample.unityKey = unityKey;
  sample.fineTuneCents = 0;
  sample.looped = false;
  sample.loopStartSample = -1;
  sample.hz = 0.0;
  (void)widthMs;  // the recording below supersedes the modelled DAC pulse width (nes_kick_recording.h)

  // THE RECORDING IS THE DRUM. Earlier rounds built this sample from the driver's own `$4011` writes -
  // two DAC writes, level 127 for ~1.5 ms, then zero - and the model was faithful and still sounded
  // wrong, because the ear hears the console's whole output path rather than the register value. The
  // user captured FF3's kick from Mesen at 44100 Hz and that capture is what the bank now carries; see
  // nes_kick_recording.h for its provenance and measurements. Nothing is filtered here, and at the
  // bank's own 44100 Hz the samples are copied VERBATIM (the ratio is exactly 1, so the interpolation
  // below lands on the source sample with fraction 0).
  const std::span<const std::int16_t> source(kNesKickRecording, kNesKickRecordingCount);
  const double ratio = sampleRate / static_cast<double>(kNesKickRecordingRate);
  const std::size_t count = static_cast<std::size_t>(std::ceil(source.size() * ratio));
  std::vector<double> resampled(count, 0.0);
  double peak = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double at = static_cast<double>(i) / ratio;
    const std::size_t i0 = std::min(static_cast<std::size_t>(at), source.size() - 1);
    const std::size_t i1 = std::min(i0 + 1, source.size() - 1);
    const double frac = at - static_cast<double>(i0);
    const double value = (1.0 - frac) * static_cast<double>(source[i0]) +
                         frac * static_cast<double>(source[i1]);
    resampled[i] = value;
    peak = std::max(peak, std::abs(value));
  }

  // The bank's contract: a sample's peak IS its amplitude. The recording arrives at full scale (32767)
  // after doubling the amplitude per user request, so this normalizes to the requested amplitude.
  const double scale = peak > 0.0 ? static_cast<double>(amplitude) / peak : 0.0;
  sample.pcm.reserve(count);
  for (const double value : resampled) sample.pcm.push_back(clampToPcm(value * scale));
  return sample;
}

// A NOISE VOICE FOR ONE 2A03 PERIOD CODE, PLAYED BACK AS PCM.
//
// Why this exists: the SPU's own noise generator (spu_noise.h) takes its rate from SPUCNT bits 8..13, and
// those sixteen rates are an OCTAVE apart while the 2A03's sixteen periods are not - so even with the clock
// chosen by nearest rate (nes_to_akao.cpp's `spuNoiseClockFor`) the codes sit up to ~420 cents out, and the
// two brightest are unreachable entirely (179 kHz against the SPU's 44.1 kHz maximum). A voice that plays
// the hardware's OWN LFSR sequence as a sample has no such limit: at step 1.0 it reproduces the 2A03's step
// rate exactly, because the rate is baked into the samples rather than into a shared clock.
//
// The generator is the 15-bit LFSR the 2A03 uses: feedback is bit0 XOR bit1 (the 32767-step "white" mode)
// or bit0 XOR bit6 (the 93-step periodic mode). The LFSR is clocked at the code's rate, the level is held
// between steps, and the result is a ONE-SHOT, which is how these channels are used - FF2 and FF3 drive the
// noise channel as percussion and their envelopes do the shaping.
NesBankSample synthesizeNesNoiseCode(int periodCode, double sampleRate, int unityKey, int amplitude,
                                    bool periodic) {
  NesBankSample sample;
  sample.name = periodic ? "NoisePeriodic" : "NoiseWhite";
  sample.sampleRate = sampleRate;
  sample.unityKey = unityKey;
  sample.looped = false;
  sample.loopStartSample = -1;
  sample.period = periodCode;

  const int code = std::clamp(periodCode, 0, 15);
  // The 2A03's periods in CPU cycles per LFSR step (docs/35 1.3), and the rate that comes to.
  constexpr int kPeriods[16] = {4,   8,   16,  32,   64,   96,   128,  160,
                                202, 254, 380, 508,  762,  1016, 2034, 4068};
  const double hz = kNesCpuHz / (2.0 * (static_cast<double>(kPeriods[code]) + 1.0));
  sample.hz = hz;

  // 120 ms is long enough for a percussion hit to read as its own event and short enough to keep the bank
  // small; the driver's own volume envelope shapes it from there.
  const std::size_t count = static_cast<std::size_t>(std::ceil(sampleRate * 0.12));
  // SEEDED NON-TRIVIALLY: the all-ones state is not in the XOR LFSR's maximal sequence - feedback there is
  // zero, so the register shifts its ones out and locks at the all-zero fixed point. Measured: seeded with
  // 0x7FFF, code 15's burst changed level exactly ONCE in 120 ms.
  std::uint16_t lfsr = 1u;
  bool level = true;
  double phase = 0.0;
  const double stepSamples = sampleRate / hz;
  sample.pcm.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    phase += 1.0;
    while (phase >= stepSamples) {
      phase -= stepSamples;
      const std::uint16_t bit0 = static_cast<std::uint16_t>(lfsr & 1u);
      const std::uint16_t tap = periodic ? static_cast<std::uint16_t>((lfsr >> 6) & 1u)
                                         : static_cast<std::uint16_t>((lfsr >> 1) & 1u);
      const std::uint16_t feedback = static_cast<std::uint16_t>(bit0 ^ tap);
      lfsr = static_cast<std::uint16_t>((lfsr >> 1) | (feedback << 14));
      level = (lfsr & 1u) != 0;
    }
    sample.pcm.push_back(static_cast<std::int16_t>(level ? amplitude : -amplitude));
  }
  return sample;
}

NesBankSample synthesizeNesNoisePlaceholder(double sampleRate, double hz, int unityKey,
                                            int amplitude) {
  NesBankSample sample;
  sample.name = "NoisePlaceholder";
  sample.sampleRate = sampleRate;
  sample.unityKey = unityKey;
  sample.looped = true;
  sample.loopStartSample = 0;
  sample.hz = hz;
  const double idealSamples = hz > 0.0 ? sampleRate / hz : 0.0;
  const std::size_t length =
      static_cast<std::size_t>(std::max(8.0, std::round(idealSamples)));
  sample.pcm.reserve(length);
  for (std::size_t i = 0; i < length; ++i) {
    const double phase = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(length);
    sample.pcm.push_back(clampToPcm(std::sin(phase) * static_cast<double>(amplitude)));
  }
  finishWaveformSample(sample);
  return sample;
}

NesBankSample synthesizeNesVoice(NesVoiceKind kind, int period, double sampleRate, int unityKey,
                                 int amplitude) {
  switch (kind) {
    case NesVoiceKind::Pulse12:
    case NesVoiceKind::Pulse25:
    case NesVoiceKind::Pulse50:
    case NesVoiceKind::Pulse75:
      return synthesizeNesPulse(dutyForKind(kind), period, sampleRate, unityKey, amplitude);
    case NesVoiceKind::Triangle:
      return synthesizeNesTriangle(period, sampleRate, unityKey, amplitude);
    case NesVoiceKind::NoisePlaceholder:
      return synthesizeNesNoisePlaceholder(sampleRate, nesPulseHz(period) > 0.0
                                                          ? nesPulseHz(period)
                                                          : 1000.0,
                                           unityKey, amplitude);
    case NesVoiceKind::NoiseCode:
      // `period` carries the 2A03 period code (0..15); the mode is the white tap for now, and the
      // periodic rows are a follow-up (see RESUME round 71).
      return synthesizeNesNoiseCode(period, sampleRate, unityKey, amplitude, false);
    case NesVoiceKind::NoiseCodePeriodic:
      return synthesizeNesNoiseCode(period, sampleRate, unityKey, amplitude, true);
    case NesVoiceKind::Kick:
      return synthesizeNesKick(sampleRate, kNesKickWidthMs, amplitude == 12000 ? 32000 : amplitude, unityKey);
  }
  return synthesizeNesPulse(NesPulseDuty::Duty50, period, sampleRate, unityKey, amplitude);
}

// A HIGHER-ROOTED COPY OF A GENERATED CYCLE — see nes_bank.h for why the copy is decimated instead of
// synthesized from a rounded period: the content must be EXACTLY 2^octaves x the base's, or a note
// crossing the articulation boundary jumps in pitch by the period's own rounding error (up to ~9 cents
// at the +2 copy, where a cycle is only ~42 samples).
NesBankSample nesOctaveCopyOf(const NesBankSample& base, int octaves) {
  if (octaves <= 0 || base.pcm.empty()) return base;
  const double scale = std::pow(2.0, static_cast<double>(octaves));
  const std::size_t baseLength = base.pcm.size();
  // The generator's own floors (8 samples for a pulse, 32 for the triangle) are per synthesis; a copy is
  // only asked for by the shipped specs, where the decimated cycle is comfortably above both.
  const std::size_t length =
      std::max<std::size_t>(8u, static_cast<std::size_t>(std::lround(static_cast<double>(baseLength) / scale)));

  NesBankSample copy = base;
  copy.pcm.assign(length, 0);
  const double sourcePerOutput = static_cast<double>(baseLength) / static_cast<double>(length);
  for (std::size_t i = 0; i < length; ++i) {
    const double position = static_cast<double>(i) * sourcePerOutput;
    const std::size_t i0 = static_cast<std::size_t>(position) % baseLength;
    const std::size_t i1 = (i0 + 1) % baseLength;  // the cycle is periodic, so the tail wraps to the head
    const double frac = position - std::floor(position);
    const double value = (1.0 - frac) * static_cast<double>(base.pcm[i0]) +
                         frac * static_cast<double>(base.pcm[i1]);
    copy.pcm[i] = clampToPcm(value);
  }
  copy.hz = base.hz * scale;
  copy.unityKey = base.unityKey + 12 * octaves;
  copy.fineTuneCents = 0;
  if (copy.hz > 0.0) {
    copy.fineTuneCents = measuredFineTune(
        copy.hz, copy.sampleRate / static_cast<double>(copy.pcm.size()));
  }
  // The base is one looped cycle starting at sample 0; the copy keeps that geometry.
  copy.looped = base.looped;
  copy.loopStartSample = base.looped ? 0 : -1;
  return copy;
}

int appendNesHighVoiceCopies(std::vector<NesBankVoiceSpec>& specs, int maxOctaves) {
  int appended = 0;
  const std::size_t baseCount = specs.size();
  for (int octaves = 1; octaves <= maxOctaves; ++octaves) {
    for (std::size_t i = 0; i < baseCount; ++i) {
      const NesBankVoiceSpec& base = specs[i];
      if (base.octaveCopy != 0) continue;
      const NesVoiceIndex voice = nesVoiceIndexOf(base.kind);
      if (static_cast<int>(voice) > static_cast<int>(NesVoiceIndex::Triangle)) continue;
      NesBankVoiceSpec copy = base;
      copy.octaveCopy = octaves;
      copy.program = nesHighProgramNumber(voice, octaves);
      copy.name = (base.name.empty() ? kindName(base.kind) : base.name) + " +" +
                  std::to_string(octaves);
      specs.push_back(std::move(copy));
      ++appended;
    }
  }
  return appended;
}

NesHighPrograms nesHighProgramsForSpecs(std::span<const NesBankVoiceSpec> specs) {
  NesHighPrograms high;
  for (const NesBankVoiceSpec& spec : specs) {
    const int voice = static_cast<int>(nesVoiceIndexOf(spec.kind));
    if (voice > static_cast<int>(NesVoiceIndex::Triangle)) continue;  // noise/kick need no copies
    // The triangle's synthesis declares its own octave-down key (`synthesizeNesTriangle`); every other
    // voice's declared key is the spec's. A copy's content sits 12 per octave above that.
    const int declaredBase = spec.kind == NesVoiceKind::Triangle ? spec.unityKey - 12 : spec.unityKey;
    const int unity = declaredBase + 12 * spec.octaveCopy;
    if (spec.octaveCopy == 0) {
      high.baseCeiling[voice] =
          std::max(high.baseCeiling[voice], unity + kNesHighReachSemitones);
    } else if (spec.program >= 0) {
      high.copies[voice].push_back(NesHighCopy{spec.program, unity + kNesHighReachSemitones});
    }
  }
  for (auto& copies : high.copies) {
    std::sort(copies.begin(), copies.end(),
              [](const NesHighCopy& a, const NesHighCopy& b) { return a.lastKey < b.lastKey; });
  }
  return high;
}

std::vector<NesBankVoiceSpec> nesImportVoiceSpecs() {
  // FF3's C4: the cycles are generated at a useful pitch (docs/60 §2 measures the reach this gives).
  constexpr int kReferencePeriod = 428;
  std::vector<NesBankVoiceSpec> specs = {
      {NesVoiceKind::Pulse12, "pulse12", kReferencePeriod, 60},
      {NesVoiceKind::Pulse25, "pulse25", kReferencePeriod, 60},
      {NesVoiceKind::Pulse50, "pulse50", kReferencePeriod, 60},
      {NesVoiceKind::Pulse75, "pulse75", kReferencePeriod, 60},
      {NesVoiceKind::Triangle, "triangle", kReferencePeriod, 60},
      {NesVoiceKind::NoisePlaceholder, "noise", 253, 69},  // ~440 Hz sine
      // THE SIXTEEN 2A03 NOISE PERIOD CODES, each its own PCM voice. The shared SPU noise generator has
      // sixteen rates an OCTAVE apart while the 2A03's periods are not, so the calibrated clock (408 cents
      // mean error over the codes Battle 2 uses) is as close as it can come; a voice that plays the
      // hardware's own LFSR sequence has no such limit. THE UNITY KEY IS THE NOTE KEY the import emits for
      // that code (`kDrumKey + code` = 24 + code), so the sample plays at step 1.0 and the step rate baked
      // into its samples IS the 2A03's.
      {NesVoiceKind::NoiseCode, "noise0", 0, 24},
      {NesVoiceKind::NoiseCode, "noise1", 1, 25},
      {NesVoiceKind::NoiseCode, "noise2", 2, 26},
      {NesVoiceKind::NoiseCode, "noise3", 3, 27},
      {NesVoiceKind::NoiseCode, "noise4", 4, 28},
      {NesVoiceKind::NoiseCode, "noise5", 5, 29},
      {NesVoiceKind::NoiseCode, "noise6", 6, 30},
      {NesVoiceKind::NoiseCode, "noise7", 7, 31},
      {NesVoiceKind::NoiseCode, "noise8", 8, 32},
      {NesVoiceKind::NoiseCode, "noise9", 9, 33},
      {NesVoiceKind::NoiseCode, "noise10", 10, 34},
      {NesVoiceKind::NoiseCode, "noise11", 11, 35},
      {NesVoiceKind::NoiseCode, "noise12", 12, 36},
      {NesVoiceKind::NoiseCode, "noise13", 13, 37},
      {NesVoiceKind::NoiseCode, "noise14", 14, 38},
      {NesVoiceKind::NoiseCode, "noise15", 15, 39},
      // THE SAME SIXTEEN CODES ON THE PERIODIC TAP (bit0 XOR bit6, 93 steps), selected by bit 7 of the
      // note's code - the FF3 table's periodic rows. Same unity keys, same reasoning: step 1.0, rate in
      // the samples.
      {NesVoiceKind::NoiseCodePeriodic, "noiseP0", 0, 24},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP1", 1, 25},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP2", 2, 26},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP3", 3, 27},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP4", 4, 28},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP5", 5, 29},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP6", 6, 30},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP7", 7, 31},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP8", 8, 32},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP9", 9, 33},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP10", 10, 34},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP11", 11, 35},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP12", 12, 36},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP13", 13, 37},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP14", 14, 38},
      {NesVoiceKind::NoiseCodePeriodic, "noiseP15", 15, 39},
      // THE KICK'S UNITY KEY IS THE KEY ITS NOTES ARRIVE ON. The kick lands on the drum record's relative
      // note (kDrumKey = 24) and there is no drum-kit record for an imported NES sequence, so the note goes
      // down the melodic path: with unity key 0 the 7.4 ms drum was played FOUR TIMES TOO FAST - a 1.8 ms
      // tick, which is the user's "it plays, but it's very very soft". Unity key 24 plays the synthesized
      // drum at its own rate.
      {NesVoiceKind::Kick, "kick", 0, 24},
  };
  return specs;
}

NesBank buildNesBank(std::span<const NesBankVoiceSpec> specs, double sampleRate,
                     std::uint32_t spuBase) {
  NesBank bank;
  bank.spuBase = spuBase;
  std::uint32_t cursor = spuBase;
  bank.voices.reserve(specs.size());
  for (const NesBankVoiceSpec& spec : specs) {
    NesBankSample sample = synthesizeNesVoice(spec.kind, spec.period, sampleRate, spec.unityKey);
    if (spec.octaveCopy > 0) sample = nesOctaveCopyOf(sample, spec.octaveCopy);

    // THE LOOP MUST BE A WHOLE NUMBER OF SPU BLOCKS, OR ITS PITCH IS WRONG.
    //
    // A PSX repeat address is a BLOCK address (`art.spuLoop / 16`, player.cpp:1686), so a looped
    // sample repeats `ceil(cycle / 28) * 28` samples — and the encoder's tail padding lands INSIDE
    // that loop. The NES generators make exactly ONE cycle, and one cycle is almost never a whole
    // number of blocks: the shipped 428 period gives a 169-sample pulse cycle, 7 blocks = 196
    // samples, so the SPU played 44100/196 = 225.00 Hz where the period law says 260.75 Hz —
    // 256.6 cents flat, with 27 of every 196 looped samples being pad rather than waveform. That is
    // the user's "the loops are too short ... tones out of tune": nothing on the PSX side was
    // guessing, the loop's own length IS the pitch.
    //
    // Repeating the cycle N = 28 / gcd(cycle, 28) times makes the loop an EXACT number of blocks with
    // no padding at all, so the loop's length is N cycles and the pitch is the cycle's pitch. The
    // waveform is untouched — the same duty steps / ramp / sine, repeated — and the cost is a few KB
    // per voice (169 -> 28 cycles = 169 blocks = 2704 bytes), far inside the SPU's 512 KB.
    if (sample.looped && !sample.pcm.empty()) {
      const std::size_t cycle = sample.pcm.size();
      const std::size_t repeats = chip::spu::kSamplesPerBlock / std::gcd(cycle, chip::spu::kSamplesPerBlock);
      if (repeats > 1) {
        std::vector<std::int16_t> tiled;
        tiled.reserve(cycle * repeats);
        for (std::size_t copy = 0; copy < repeats; ++copy) {
          tiled.insert(tiled.end(), sample.pcm.begin(), sample.pcm.end());
        }
        sample.pcm = std::move(tiled);
      }
    }

    // The application's own PSX/SPU encoder, so this bank is uploadable by the FF7 player with no
    // new playback code (docs/40 Phase 2's deliverable). A looped waveform loops from its first
    // sample; the kick is a one-shot.
    const play::AdpcmStream stream = play::encodeSpuAdpcm(
        sample.pcm, sample.looped ? sample.loopStartSample : -1);

    NesBankVoice voice;
    voice.name = spec.name.empty() ? kindName(spec.kind) : spec.name;
    voice.kind = spec.kind;
    voice.spuStart = cursor;
    // A ONE-SHOT'S LOOP ADDRESS IS ITS END, NOT ITS START.
    //
    // The player patches `voice.loop.repeatAddress = art.spuLoop / 16` UNCONDITIONALLY (player.cpp:1686
    // and again at :1862/:1902), so whatever this holds IS where the SPU would repeat from. Handing a
    // one-shot its own start (`cursor`) therefore told the hardware to loop the entire sample — and the
    // FF3 kick, a 7.4 ms one-shot, was heard as "a tone that keeps playing" instead of a drum. The end
    // address keeps the bank's two signals consistent: `voice.looped` already said false, and now the
    // repeat target sits past the data, where the final block's END flag stops the voice.
    voice.spuLoop = sample.looped
                        ? cursor + static_cast<std::uint32_t>(stream.loopBlock * 16)
                        : cursor + static_cast<std::uint32_t>(stream.blocks.size());
    voice.looped = sample.looped && stream.looped;
    voice.unityKey = sample.unityKey;
    voice.fineTuneCents = sample.fineTuneCents;
    voice.period = sample.period;
    voice.hz = sample.hz;
    voice.pcmSamples = sample.pcm.size();
    voice.blocks = stream.blocks;
    voice.adsrFields = spec.adsrFields;
    voice.program = spec.program;
    voice.octaveCopy = spec.octaveCopy;
    cursor += static_cast<std::uint32_t>(voice.blocks.size());
    bank.voices.push_back(std::move(voice));
  }
  bank.blockCount = static_cast<std::size_t>(cursor - spuBase) / 16;
  return bank;
}

std::shared_ptr<const akseq::play::AkaoBank> buildNesBankForImport(const NesBank& bank) {
  auto akao = std::make_shared<akseq::play::AkaoBank>();
  akao->spuDest = bank.spuBase;
  akao->sampleSize = static_cast<std::uint32_t>(bank.blockCount * 16);
  akao->samples.reserve(akao->sampleSize);

  // The voices were placed contiguously by `buildNesBank`, so concatenating them in order puts every
  // articulation's bytes at exactly the offset its own `spuStart` names. The test asserts that
  // rather than trusting it.
  for (const NesBankVoice& voice : bank.voices) {
    akao->samples.insert(akao->samples.end(), voice.blocks.begin(), voice.blocks.end());
  }

  // ONE ARTICULATION PER VOICE, in the same order, so articulation i is voice i.
  //
  // THE RELEASE IS INSTANT BY DEFAULT, BECAUSE THE HARDWARE HAS NO RELEASE. A NES channel's sound stops
  // where the note ends: the driver writes the next note's registers, or clears the channel through
  // `$4015`. The FF4 template's release (field 4 = rate 4, ~4.7 ms, chosen there by measurement) is a
  // fade the source never had, and the user hears it — "ADSRs seem to have notes releasing when release
  // should be instant". Rate 0 is the fastest the field offers: the measurements recorded on
  // `ff4AdsrFields` run the other way (4 -> 4.7 ms, 8 -> 54 ms, 12 -> 503 ms, 16 -> 8 s), so the minimum
  // of the same field is the register's own "no release". Everything else stays the FF4 template —
  // instant attack, a decay that cannot run (sustain level 15 sits above the envelope's 0x7FFF ceiling),
  // and a sustain that holds for ever.
  //
  // A VOICE THAT HAS AN ENVELOPE OF ITS OWN OVERRIDES ALL OF IT: `spec.adsrFields` is where the FF3
  // noise and kick carry the driver's own ASR curve (`adsrForFf3Envelope`). Those are the channels whose
  // fadeout the user hears as missing - "the noise also needs to have ADSR applied to it based on the
  // fadeout of the FF3 NES envelopes set... that should not be set as sequence fade outs, it should be
  // set as ADSR" - and putting it in the articulation is what makes it survive the export, where a
  // bank record is the only envelope the driver will read.
  std::array<std::uint8_t, 8> fields = akseq::play::ff4AdsrFields();
  fields[4] = 0;  // release rate: the fastest the field has, i.e. the NES's cut
  akao->articulations.reserve(bank.voices.size());
  akao->articulationNames.reserve(bank.voices.size());
  for (const NesBankVoice& voice : bank.voices) {
    akseq::play::AkaoArticulation articulation;
    articulation.spuStart = voice.spuStart;
    articulation.spuLoop = voice.spuLoop;
    articulation.adsrFields = voice.adsrFields;
    articulation.adsr = akseq::play::adsrFromFields(voice.adsrFields.data());
    articulation.unityKey = voice.unityKey;
    articulation.fineTuneCents = voice.fineTuneCents;
    akao->articulations.push_back(articulation);
    akao->articulationNames.push_back(voice.name);
  }

  // THE PROGRAM MAP (nes_bank.h's contract): program = voiceKind * 16 + instrumentIndex, so every
  // program that names a voice the bank actually built resolves to that voice's articulation. This
  // is what `programMap` exists for — the FF7 modulo rule would be wrong here, because the
  // articulations are voices, not the programs an AKAO sequence selects by number.
  akao->programMap.assign(static_cast<std::size_t>(kNesVoiceCount) * kNesInstrumentsPerVoice, -1);
  for (std::size_t i = 0; i < bank.voices.size(); ++i) {
    // THE CODE VOICES ARE ARTICULATIONS BEYOND THE NUMBERED ONES. They are skipped here, or each would
    // overwrite the NOISE voice's program slots in turn and only the last code would be reachable.
    if (bank.voices[i].kind == NesVoiceKind::NoiseCode ||
        bank.voices[i].kind == NesVoiceKind::NoiseCodePeriodic) {
      continue;
    }
    // AN OCTAVE COPY HAS ITS OWN PROGRAM NUMBER AND MUST NOT CLAIM THE KIND'S SLOTS: it shares its base
    // voice's `kind`, so letting it through the loop below would point every one of that voice's sixteen
    // programs at the copy — the whole line would sound an octave up and out of register.
    if (bank.voices[i].program >= 0) continue;
    const NesVoiceIndex voiceIndex = contractVoiceOf(bank.voices[i].kind);
    for (int instrument = 0; instrument < kNesInstrumentsPerVoice; ++instrument) {
      akao->programMap[static_cast<std::size_t>(nesProgramNumber(voiceIndex, instrument))] =
          static_cast<std::int32_t>(i);
    }
  }
  // AND THE OCTAVE COPIES ARE REACHABLE BY THE NUMBER THE IMPORTER BAKED INTO THE SEQUENCE. This is the
  // other half of `nesHighProgramNumber`: a copy's spec names its program, so `0xA1` with that operand
  // selects it — in this player and, because `replaceBankInImage` writes its records indexed by PROGRAM,
  // in the exported PSF's driver too.
  for (std::size_t i = 0; i < bank.voices.size(); ++i) {
    if (bank.voices[i].program < 0) continue;
    const std::size_t program = static_cast<std::size_t>(bank.voices[i].program);
    if (program >= akao->programMap.size()) continue;
    akao->programMap[program] = static_cast<std::int32_t>(i);
  }
  // AND HERE THEY ARE REACHED: the NOISE voice's own sixteen instrument slots name the sixteen 2A03 period
  // codes, so a sequence asks for a code's exact noise by program number. This is what makes the imported
  // noise pitch the 2A03's own rather than the nearest SPU clock (round 68: 408 cents mean error over the
  // codes Battle 2 uses, and two codes unreachable entirely).
  for (std::size_t i = 0; i < bank.voices.size(); ++i) {
    if (bank.voices[i].kind != NesVoiceKind::NoiseCode &&
        bank.voices[i].kind != NesVoiceKind::NoiseCodePeriodic) {
      continue;
    }
    const int code = std::clamp(bank.voices[i].period, 0, kNesInstrumentsPerVoice - 1);
    const NesVoiceIndex slot = bank.voices[i].kind == NesVoiceKind::NoiseCodePeriodic
                                   ? NesVoiceIndex::NoisePeriodic
                                   : NesVoiceIndex::Noise;
    akao->programMap[static_cast<std::size_t>(nesProgramNumber(slot, code))] =
        static_cast<std::int32_t>(i);
  }
  return akao;
}

}  // namespace akseq::codec::nes
