// Akao Sequencer — Impulse Tracker (.it) samples/instruments -> PSX-ADPCM bank + InstrumentModel.
//
// The contract, the key law, the transcode law and the ADSR split are stated in it_bank.h; this file is the
// implementation. Two things are worth repeating here because they are where the work actually is:
//
//   1. THE LOOP AND THE PITCH ARE ONE PROBLEM. A PSX repeat address is a 16-byte ADPCM block (28 samples), a
//      looped tone's pitch is its loop body's duration, and IT loops are in arbitrary frames — so the loop
//      start is chosen to keep the BODY's length (not nearest the source start), a short body is repeated
//      until the 28-sample grid's relative error is small, and the residual is folded into `fineTuneCents`.
//      That is `nds_bank.cpp`'s measured law, applied here with the explicit loop end an IT sample has.
//
//   2. THE RATE IS FOLDED, NOT RESAMPLED AWAY. IT gives every sample its own C5 speed; a row stored at S is
//      retuned by 12*log2(S/44100) semitones (`play::rateTuningShift`), which puts most tracker samples'
//      register ceiling far above IT's used range. Only a c5Speed outside the trusted band is resampled.

#include "akseq/codec/it/it_bank.h"

#include "akseq/chip/spu_adpcm.h"
#include "akseq/codec/nds/nds_envelope.h"  // the project's MEASURED PS1 ADSR segment-time tables
#include "akseq/play/loop_alignment.h"     // play::rateTuningShift

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::it {

using config::InstrumentDrumRecord;
using config::InstrumentKind;
using config::InstrumentRegion;
using play::AkaoArticulation;
using play::RateTuningShift;

namespace {

constexpr std::size_t kBlockBytes = chip::spu::kBlockBytes;        // 16
constexpr std::size_t kBlockSamples = chip::spu::kSamplesPerBlock; // 28
constexpr double kSpuRateDouble = 44100.0;
// The IT convention for a sample whose C5 speed field is 0 (OpenMPT and IT itself both fall back to the
// MOD/screamtracker C-5 rate for this field).
constexpr std::uint32_t kDefaultC5Speed = 8363;
// A short loop body is repeated until the 28-sample grid's relative error is small: the repeat search is
// allowed to double its bound (up to 64 copies) while the encoded body stays inside this many samples. That
// cap is deliberate — an exact grid alignment is worth a few KB, but extending a long loop to shave a cent is
// not. Where even the doubled bound cannot align, the residual is folded into fine tune (the NDS law) and
// the option's own bound is what a caller can hold it to.
constexpr double kLoopRepeatEncodedCap = 16384.0;

int clampInt(int value, int low, int high) noexcept {
  return value < low ? low : (value > high ? high : value);
}

std::uint32_t clampU32(std::uint32_t value, std::uint32_t low, std::uint32_t high) noexcept {
  return value < low ? low : (value > high ? high : value);
}

std::size_t snapUp(std::size_t samples, std::size_t block) noexcept {
  return ((samples + block - 1) / block) * block;
}

// "0x2000" from a byte address, so a diagnostic can state the SPU base without a printf format.
std::string hexText(std::uint32_t value) {
  static const char* const digits = "0123456789ABCDEF";
  std::string text;
  do {
    text.insert(text.begin(), digits[value & 0xFu]);
    value >>= 4;
  } while (value != 0);
  return "0x" + text;
}

// ===============================================================================================================
// THE ENCODER ROUND TRIP: decode the produced blocks back through the real decoder and compare. The same
// measurement and 100-dB silence convention the FF4/FF5/FF6/NDS builders use, so "SNR" means one thing in
// this tree.
// ===============================================================================================================
double measureSnr(std::span<const std::uint8_t> blocks, std::span<const std::int16_t> reference) {
  const std::vector<std::int16_t> roundTrip = play::decodeSpuAdpcm(blocks);
  const std::size_t count = std::min(reference.size(), roundTrip.size());
  double signal = 0.0;
  double noise = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    const double x = static_cast<double>(reference[i]);
    const double e = static_cast<double>(roundTrip[i]) - x;
    signal += x * x;
    noise += e * e;
  }
  if (!(noise > 0.0)) return 100.0;  // exact round trip (silence included)
  if (!(signal > 0.0)) return -100.0;
  return 10.0 * std::log10(signal / noise);
}

// ===============================================================================================================
// THE LOOP-BODY REPEAT PLAN
// ===============================================================================================================
//
// `bodySource` is the loop body in source frames (it can be FRACTIONAL for an octave copy: the copy's body is
// the base's / 2^k), `rateRatio` is storageRate/sourceRate. For a repeat count n the encoded body is
// 28*round(body*ratio*n/28) frames, and a looped tone's pitch error is 1200*log2(ideal/encoded). The smallest
// n whose |error| is inside `minCents` wins; n=1 wins immediately when the source loop is already aligned, so
// a longer sample is never extended for a cent.
struct LoopPlan {
  int repeats = 1;
  double errorCents = 0.0;
};

LoopPlan planLoopRepeats(double bodySource, double rateRatio, int maxLoopRepeats, double minCents) {
  LoopPlan plan;
  if (!(bodySource > 0.0) || !(rateRatio > 0.0)) return plan;
  const auto centsFor = [&](int repeats) -> double {
    const double ideal = bodySource * rateRatio * static_cast<double>(repeats);
    if (!(ideal > 0.0)) return 0.0;
    const double encoded = static_cast<double>(kBlockSamples) *
                           std::round(ideal / static_cast<double>(kBlockSamples));
    if (!(encoded > 0.0)) return 0.0;
    return 1200.0 * std::log2(ideal / encoded);
  };
  plan.errorCents = centsFor(1);
  if (maxLoopRepeats <= 0) return plan;  // the caller asked for no loop-body extension at all
  int limit = clampInt(maxLoopRepeats, 1, 64);
  // Widen the search while the encoded body is cheap: e.g. a 254-sample body only meets the grid at 14
  // copies (3556 = 28*127), and spending those bytes removes an audible detune entirely.
  while (limit < 64 && bodySource * rateRatio * static_cast<double>(limit) < kLoopRepeatEncodedCap) {
    limit = std::min(64, limit * 2);
  }
  double best = std::fabs(plan.errorCents);
  for (int repeats = 1; repeats <= limit; ++repeats) {
    const double cents = centsFor(repeats);
    if (std::fabs(cents) <= minCents) {
      plan.repeats = repeats;
      plan.errorCents = cents;
      return plan;
    }
    if (std::fabs(cents) < best) {
      best = std::fabs(cents);
      plan.repeats = repeats;
      plan.errorCents = cents;
    }
  }
  return plan;
}

// ===============================================================================================================
// ONE SAMPLE -> PSX ADPCM
// ===============================================================================================================
struct EncodedRow {
  bool ok = false;
  std::string error;
  std::vector<std::uint8_t> blocks;
  std::size_t loopBlock = 0;
  bool looped = false;
  int loopRepeats = 1;
  int loopPitchCorrectionCents = 0;
  double snrDb = 100.0;
  int encodedRateHz = static_cast<int>(kSpuRateDouble);
  int unityKey = 72;
  int fineTuneCents = 0;
};

// `pcm` is the playable source-domain PCM (for a looped sample it is already truncated at the loop end, and
// for a ping-pong loop it already contains the mirrored return half — see `prepareSample`). `loopBegin` is the
// loop start in those frames. `idealBodySource` is the loop body in source frames; 0 means "derive it from
// pcm.size() - loopBegin" (the ordinary case), while an octave copy passes the base body / 2^k so a rounding
// in the decimation cannot masquerade as loop length.
EncodedRow encodePcm(const std::vector<std::int16_t>& pcm, std::size_t loopBegin, bool looped,
                     double sourceRateHz, double storageRateHz, int nativeKey, int maxLoopRepeats,
                     double minLoopRepeatCents, double idealBodySource) {
  EncodedRow out;
  out.looped = looped;
  if (pcm.empty()) {
    out.error = "no PCM";
    return out;
  }
  if (!(sourceRateHz > 0.0) || !(storageRateHz > 0.0)) {
    out.error = "the sample has no usable rate";
    return out;
  }
  const double ratio = storageRateHz / sourceRateHz;
  const double bodySource = idealBodySource > 0.0
                                ? idealBodySource
                                : static_cast<double>(pcm.size() - std::min(loopBegin, pcm.size()));
  if (looped && (loopBegin >= pcm.size() || !(bodySource > 0.0))) {
    out.error = "the loop start is past the sample";
    return out;
  }
  out.encodedRateHz = static_cast<int>(std::lround(storageRateHz));

  // 1. Repeat the loop body before encoding: a PSX repeat address is a whole number of 28-sample blocks, and
  //    repeating the (periodic) body first shrinks the grid's pitch error as 1/n. The loop START is untouched;
  //    only the body is lengthened, so the sustained waveform is the same periodic material.
  const LoopPlan plan =
      looped ? planLoopRepeats(bodySource, ratio, maxLoopRepeats, minLoopRepeatCents) : LoopPlan{};
  out.loopRepeats = plan.repeats;
  std::vector<std::int16_t> extended;
  std::span<const std::int16_t> sourcePcm(pcm);
  std::size_t sourceLoop = loopBegin;
  if (looped && plan.repeats > 1) {
    extended.assign(pcm.begin(), pcm.end());
    const std::size_t body = pcm.size() - loopBegin;
    extended.reserve(pcm.size() + body * static_cast<std::size_t>(plan.repeats - 1));
    for (int copy = 1; copy < plan.repeats; ++copy) {
      extended.insert(extended.end(), pcm.begin() + static_cast<std::ptrdiff_t>(loopBegin), pcm.end());
    }
    sourcePcm = extended;
    sourceLoop = loopBegin;
  }

  // 2. Resample to the storage rate, loop-aware so the seam stays continuous, or keep the frames when the
  //    storage rate is the source rate. `resamplePcm` pads its output to whole blocks.
  std::vector<std::int16_t> encodedInput;
  if (std::fabs(ratio - 1.0) > 1e-9) {
    encodedInput = play::resamplePcm(sourcePcm, sourceRateHz, storageRateHz,
                                     looped ? static_cast<std::int64_t>(sourceLoop) : -1, looped);
    if (encodedInput.empty()) {
      out.error = "the resampler produced no output";
      return out;
    }
  } else {
    encodedInput.assign(sourcePcm.begin(), sourcePcm.end());
  }

  // 3. The loop start on the PSX grid. The address is chosen so the BODY has the right LENGTH (a PSX repeat
  //    address is a block address, so a body that came out one block long plays flat — on a short wavetable
  //    loop that is hundreds of cents); the loop start is therefore a PHASE shift, which is what docs/131
  //    calls harmless. The 272/28 rounding is the encoder's own zero-padded tail, measured against the padded
  //    total, never against the unpadded vector.
  const std::size_t paddedTotal = snapUp(encodedInput.size(), kBlockSamples);
  std::size_t loopBlock = 0;
  double idealBody = 0.0;
  if (looped) {
    const std::size_t totalBlocks = paddedTotal / kBlockSamples;
    if (totalBlocks == 0) {
      out.error = "the encoded input is shorter than one PSX block";
      return out;
    }
    idealBody = bodySource * ratio * static_cast<double>(plan.repeats);
    const double idealStart = static_cast<double>(paddedTotal) - idealBody;
    long long block = std::llround(std::max(0.0, idealStart) / static_cast<double>(kBlockSamples));
    if (block < 0) block = 0;
    loopBlock = static_cast<std::size_t>(block);
    if (loopBlock >= totalBlocks) loopBlock = totalBlocks - 1;
    const std::size_t actualBody = paddedTotal - loopBlock * kBlockSamples;
    if (actualBody == 0) {
      out.error = "the snapped loop leaves no loop body";
      return out;
    }
    // 4. The residual length error, folded into fine tune: a looped tone's pitch is periods / loop duration,
    //    so a loop that came out long plays flat by exactly this many cents (the FF4 `loopPitchCorrectionCents`
    //    law). It is reported per sample rather than hidden.
    const double cents = 1200.0 * std::log2(idealBody / static_cast<double>(actualBody));
    out.loopPitchCorrectionCents = -static_cast<int>(std::llround(cents));
  }

  const play::AdpcmStream encoded = play::encodeSpuAdpcm(
      encodedInput, looped ? static_cast<std::int64_t>(loopBlock * kBlockSamples) : -1);
  if (encoded.blocks.empty()) {
    out.error = "the PSX encoder produced no blocks";
    return out;
  }
  if (looped && encoded.loopBlock != loopBlock) {
    out.error = "the encoder put the loop start on a different block than planned";
    return out;
  }

  // 5. The storage-rate fold: a row stored at S is 12*log2(S/44100) semitones from where the register's
  //    unity puts it. Whole semitones move the unity key; the remainder joins the fine tune. This is the one
  //    law that covers native-rate storage, the forced 44.1 kHz form and a clamped C5 speed.
  const RateTuningShift shift = play::rateTuningShift(storageRateHz);
  out.unityKey = nativeKey - shift.semitones;
  out.fineTuneCents = shift.cents + out.loopPitchCorrectionCents;

  out.ok = true;
  out.blocks = encoded.blocks;
  out.loopBlock = loopBlock;

  // 6. The measured round trip (the input zero-padded exactly as the encoder pads its target).
  std::vector<std::int16_t> reference(encodedInput.begin(), encodedInput.end());
  reference.resize(encoded.codedSamples, 0);
  out.snrDb = measureSnr(out.blocks, reference);
  return out;
}

// ===============================================================================================================
// ONE MODULE SAMPLE -> THE PCM THE ENCODER WANTS (mono, loop-truncated, ping-pong mirrored)
// ===============================================================================================================
//
// The two decisions that are taken here rather than in the encoder:
//   * A FORWARD LOOP IS TRUNCATED AT ITS END. IT's forward loop jumps back at the loop end, so frames after it
//     are never sounded; keeping them would waste ADPCM bytes and put the wrong padding in the loop's tail.
//   * A PING-PONG LOOP IS MIRRORED FORWARD. The SPU cannot play backwards, but "forward then backward" is the
//     same periodic waveform as a forward loop over [body, reversed body]. Mirroring keeps the loop's DURATION
//     (2B-2) — and therefore its pitch — exactly, whereas a plain forward loop of the same region would play
//     the waveform an octave up on a short loop and lose the return half on a long one. The mirror is only
//     built for bodies inside `maxPingPongMirrorFrames` (a long ambient loop's forward approximation keeps the
//     pitch because its body holds many periods); both cases are counted.
struct EffectiveSample {
  bool ok = false;
  std::string error;
  std::vector<std::int16_t> pcm;  // mono, truncated/mirrored as above
  // THE MODULE'S OWN FRAMES, before any PSX shaping: the software mixer sounds these with the module's exact
  // loop points (see AkaoBank::SourcePcm). Copying this vector is what keeps the PSX grid out of native playback.
  std::vector<std::int16_t> nativePcm;
  std::uint32_t declaredC5Speed = 0;
  std::uint32_t effectiveC5Speed = kDefaultC5Speed;
  bool looped = false;
  bool pingPong = false;
  bool pingPongMirrored = false;
  bool sustainLoop = false;
  bool sustainLoopDropped = false;
  bool sustainLoopAsMainLoop = false;
  std::size_t loopBegin = 0;
  std::size_t loopBody = 0;  // pcm.size() - loopBegin for a plain forward loop; 2B-2 for a mirror
  bool stereoMixedDown = false;
};

EffectiveSample prepareSample(const Sample& sample, const ItBankOptions& options,
                              std::vector<std::string>* diagnostics, int sampleNumber) {
  EffectiveSample out;
  const auto diagnose = [&](const std::string& text) {
    if (diagnostics != nullptr) diagnostics->push_back("sample " + std::to_string(sampleNumber) + ": " + text);
  };

  const std::size_t channels = sample.channels >= 2 ? 2u : 1u;
  std::size_t frames = channels == 0 ? 0 : sample.pcm.size() / channels;
  if (sample.lengthFrames > 0) frames = std::min(frames, static_cast<std::size_t>(sample.lengthFrames));
  if (frames == 0) {
    out.error = "the sample has no decoded PCM";
    return out;
  }
  if (options.maxSampleFrames > 0 && frames > static_cast<std::size_t>(options.maxSampleFrames)) {
    out.error = "the sample is longer than the option's per-sample bound (" + std::to_string(frames) +
                " frames)";
    return out;
  }
  if (sample.pcm.size() < frames * channels) {
    diagnose("the decoded PCM is shorter than the header's length; the shorter form is used");
  }
  out.pcm.resize(frames);
  for (std::size_t frame = 0; frame < frames; ++frame) {
    if (channels == 2) {
      const std::int32_t left = sample.pcm[frame * 2];
      const std::int32_t right = sample.pcm[frame * 2 + 1];
      out.pcm[frame] = static_cast<std::int16_t>((left + right) / 2);
    } else {
      out.pcm[frame] = sample.pcm[frame];
    }
  }
  out.stereoMixedDown = channels == 2;
  // THE NATIVE FRAMES ARE KEPT BEFORE ANY PSX SHAPING (loop truncation, repeat extension, ping-pong mirror). The
  // software mixer's material is this vector and the module's own loop points, not the encoder's input.
  out.nativePcm = out.pcm;
  out.declaredC5Speed = sample.c5Speed;
  out.effectiveC5Speed = sample.c5Speed == 0 ? kDefaultC5Speed : sample.c5Speed;
  if (sample.c5Speed == 0) diagnose("the C5 speed is 0; the tracker convention (8363 Hz) is used");

  // THE NORMAL LOOP: IT writes loop end 0 for "to the sample's end", and a loop start at/after the end is not
  // a loop at all.
  std::uint32_t loopBegin = sample.loopBegin;
  std::uint32_t loopEnd = sample.loopEnd;
  if (loopEnd == 0 || loopEnd > frames) loopEnd = static_cast<std::uint32_t>(frames);
  const bool normalLoop = sample.looped && loopBegin < loopEnd;
  if (sample.looped && !normalLoop) {
    diagnose("the sample says it is looped but its loop start (" + std::to_string(sample.loopBegin) +
             ") is not before its end (" + std::to_string(sample.loopEnd) + "); used as a one-shot");
  }

  // THE SUSTAIN LOOP cannot be represented (one PSX loop). With both loops the NORMAL loop wins — it is what
  // plays after the key-off, which the importer bakes; a sustain-only sample uses the sustain loop as the
  // voice's loop and says so. The alternative (a one-shot) would cut every held note.
  bool pingPong = false;
  out.sustainLoop = sample.sustainLooped;
  if (sample.sustainLooped) {
    if (normalLoop) {
      out.sustainLoopDropped = true;
    } else {
      std::uint32_t susBegin = sample.sustainBegin;
      std::uint32_t susEnd = sample.sustainEnd;
      if (susEnd == 0 || susEnd > frames) susEnd = static_cast<std::uint32_t>(frames);
      if (susBegin < susEnd) {
        loopBegin = susBegin;
        loopEnd = susEnd;
        out.sustainLoopAsMainLoop = true;
        pingPong = sample.pingPongSustain;
      } else {
        diagnose("the sustain loop start (" + std::to_string(sample.sustainBegin) +
                 ") is not before its end (" + std::to_string(sample.sustainEnd) + "); ignored");
      }
    }
  }
  if (!out.sustainLoopAsMainLoop) pingPong = sample.pingPongLoop;
  out.looped = normalLoop || out.sustainLoopAsMainLoop;
  // A ping-pong flag on a sample that ended up with no loop is not a loop: do not report one.
  out.pingPong = out.looped && pingPong;
  out.loopBegin = loopBegin;

  // THE TRUNCATION / MIRROR.
  const std::size_t end = static_cast<std::size_t>(loopEnd);
  if (!out.looped) {
    out.pcm.resize(std::min(out.pcm.size(), static_cast<std::size_t>(frames)));
    out.ok = true;
    return out;
  }
  const std::size_t body = end - static_cast<std::size_t>(loopBegin);
  out.loopBody = body;
  const bool canMirror =
      pingPong && body >= 3 &&
      (options.maxPingPongMirrorFrames <= 0 ||
       body <= static_cast<std::size_t>(options.maxPingPongMirrorFrames));
  if (canMirror && out.looped) {
    std::vector<std::int16_t> mirrored;
    mirrored.reserve(end + body);
    mirrored.insert(mirrored.end(), out.pcm.begin(), out.pcm.begin() + static_cast<std::ptrdiff_t>(end));
    for (std::size_t index = end - 2;; --index) {
      mirrored.push_back(out.pcm[index]);
      if (index == static_cast<std::size_t>(loopBegin) + 1) break;
    }
    out.pcm = std::move(mirrored);
    out.loopBody = 2 * body - 2;
    out.pingPongMirrored = true;
  } else {
    out.pcm.resize(end);
    out.loopBody = body;
  }
  out.ok = true;
  return out;
}

// THE NATIVE SAMPLE MATERIAL (the software mixer's copy). The module's decoded frames plus the module's OWN
// loop points: no 28-sample grid, no loop-body repeat, no resample. IT's `GetLoopInformation` law is stated
// here as data: a held voice uses the sustain loop when present; a released voice uses the normal loop, or the
// rest of the sample when there is no normal loop. The PSX row keeps its own shaped copy above.
play::AkaoBank::SourcePcm nativeSourceForSample(const Sample& sample, const EffectiveSample& effective) {
  play::AkaoBank::SourcePcm source;
  source.pcm = effective.nativePcm;
  const std::size_t frames = source.pcm.size();
  const auto endOf = [frames](std::uint32_t end) {
    return end == 0 ? frames : std::min<std::size_t>(end, frames);
  };
  source.sampleRate = effective.effectiveC5Speed;
  source.rootKey = 72;  // IT C-5 = note 60 = model key 72; `sampleRate` is the rate at note 60
  source.tuneCents = 0;
  const std::uint32_t loopBegin = sample.loopBegin;
  const std::size_t loopEnd = endOf(sample.loopEnd);
  if (sample.looped && static_cast<std::size_t>(loopBegin) < loopEnd && loopBegin < frames) {
    source.looped = true;
    source.loopStart = loopBegin;
    source.loopEnd = static_cast<std::uint32_t>(loopEnd);
    source.pingPong = sample.pingPongLoop;
  } else {
    source.loopEnd = static_cast<std::uint32_t>(frames);
  }
  const std::uint32_t sustainBegin = sample.sustainBegin;
  const std::size_t sustainEnd = endOf(sample.sustainEnd);
  if (sample.sustainLooped && static_cast<std::size_t>(sustainBegin) < sustainEnd && sustainBegin < frames) {
    source.sustainLooped = true;
    source.sustainStart = sustainBegin;
    source.sustainEnd = static_cast<std::uint32_t>(sustainEnd);
    source.pingPongSustain = sample.pingPongSustain;
  } else {
    source.sustainEnd = static_cast<std::uint32_t>(frames);
  }
  return source;
}

}  // namespace

// ===============================================================================================================
// THE ENVELOPE LAW
// ===============================================================================================================
//
// The PS1-side time tables and the DS-side nearest-time helper are REUSED from `codec/nds/nds_envelope.h`:
// those numbers are this project's measured times for the PS1 envelope model (`scratch/nds/lead/
// psx_env_probe.cpp`), not a DS format fact, and re-measuring them here would be a second set that can drift.
// The source envelope is IT's volume envelope: LINEAR amplitude over 0..64 and arbitrary tick spacing.
namespace {

// Reuse the measured PS1 segment times (see the comment above): an IT volume envelope is linear amplitude,
// so a release is matched on its TIME TO SILENCE (`kPsxReleaseShiftMs`), not the DS dB-ramp's -40 dB anchor.
int nearestAttackRate(double ms) noexcept {
  if (!(ms > 0.0)) return 1;  // the fastest measured rate is 1 (0.068 ms); rate 0 measures a little slower
  return codec::nds::detail::nearestTime(ms, codec::nds::kPsxAttackRateMs);
}

int nearestReleaseShift(double ms) noexcept {
  if (!(ms > 0.0)) return 0;  // the shortest measured release (0.34 ms)
  return codec::nds::detail::nearestTime(ms, codec::nds::kPsxReleaseShiftMs);
}

int nearestDecayField(double ms, int sustainNibble) noexcept {
  int best = 0;
  if (!(ms > 0.0)) return best;
  const auto ratio = [](double a, double b) {
    if (!(a > 0.0) || !(b > 0.0)) return 0.0;
    return a > b ? a / b : b / a;
  };
  double bestRatio = 0.0;
  for (int field = 0; field < 16; ++field) {
    const double fieldMs = codec::nds::psxDecayMs(field, sustainNibble);
    if (!(fieldMs > 0.0)) continue;
    const double r = ratio(ms, fieldMs);
    if (bestRatio == 0.0 || r < bestRatio) {
      bestRatio = r;
      best = field;
    }
  }
  return best;
}

// The PSX sustain LEVEL for a linear amplitude 0..64: the register holds (N+1)/16 of full scale, so
// N = round(16 * value/64) - 1. Value 0 lands on the -24 dB floor (the register cannot express silence).
int sustainLevelNibble(int value) noexcept {
  if (value <= 0) return 0;
  return clampInt(static_cast<int>(std::lround(static_cast<double>(value) * 16.0 / 64.0)) - 1, 0, 15);
}

}  // namespace

std::array<std::uint8_t, 8> noEnvelopeAdsrFields() noexcept {
  std::array<std::uint8_t, 8> fields{};
  fields[0] = 1;    // attack rate: the fastest measured (0.068 ms, exponential)
  fields[1] = 15;   // decay field: no travel — the sustain level below is full scale
  fields[2] = 15;   // sustain level: full amplitude
  fields[3] = 127;  // sustain rate: the register's "never ticks" value, i.e. a HOLD
  fields[4] = 0;    // release shift: the shortest measured (0.34 ms) — a tracker sample cuts at key-off
  fields[5] = 4;    // attack exponential (the mode the measured attack table is for)
  fields[6] = 0;    // sustain: linear, not decreasing (irrelevant at rate 127)
  fields[7] = 4;    // release exponential (the hardware's own release law)
  return fields;
}

// The implementation behind `adsrFieldsFromVolumeEnvelope`; `releaseHeld` reports the "the curve holds
// after its sustain point, so there is no release to match" approximation the build counts.
namespace {

std::array<std::uint8_t, 8> adsrFieldsFromEnvelopeImpl(const Envelope& envelope, double tickSeconds,
                                                       bool* releaseHeld) noexcept {
  std::array<std::uint8_t, 8> fields = noEnvelopeAdsrFields();
  if (releaseHeld != nullptr) *releaseHeld = false;
  // A filter envelope is a different object entirely (it_module.h `Envelope::filter`), and an envelope with
  // no segments has nothing to approximate.
  if (!envelope.enabled || envelope.filter || envelope.pointCount < 2) return fields;
  const int count = std::min(envelope.pointCount, kEnvelopePoints);
  if (count < 2) return fields;
  const double msPerTick = tickSeconds > 0.0 ? tickSeconds * 1000.0 : 20.0;

  // The points arrive in file order (ITTECH does not require ascending ticks); sort a local copy, because an
  // envelope's shape is only meaningful in time order. A duplicate tick keeps the LAST value, as a tracker's
  // own walk would.
  std::array<EnvelopePoint, kEnvelopePoints> sorted{};
  int usable = 0;
  for (int i = 0; i < count; ++i) {
    if (envelope.points[static_cast<std::size_t>(i)].tick < 0) continue;
    sorted[static_cast<std::size_t>(usable)] = envelope.points[static_cast<std::size_t>(i)];
    ++usable;
  }
  if (usable < 2) return fields;
  for (int i = 1; i < usable; ++i) {
    EnvelopePoint key = sorted[static_cast<std::size_t>(i)];
    int j = i - 1;
    while (j >= 0 && sorted[static_cast<std::size_t>(j)].tick > key.tick) {
      sorted[static_cast<std::size_t>(j + 1)] = sorted[static_cast<std::size_t>(j)];
      --j;
    }
    sorted[static_cast<std::size_t>(j + 1)] = key;
  }
  const auto tickOf = [&](int i) { return sorted[static_cast<std::size_t>(i)].tick; };
  const auto valueOf = [&](int i) { return clampInt(sorted[static_cast<std::size_t>(i)].value, 0, 64); };

  // THE PEAK: the first maximum. IT's volume envelope conventionally rises to a peak and then decays to the
  // sustain level; a curve that starts at its maximum has a zero-length attack.
  int peak = 0;
  for (int i = 1; i < usable; ++i) {
    if (valueOf(i) > valueOf(peak)) peak = i;
  }
  int sustainPoint = peak;
  if (envelope.sustainEnabled && envelope.sustainBegin >= 0 && envelope.sustainBegin < usable &&
      envelope.sustainBegin >= peak) {
    sustainPoint = envelope.sustainBegin;  // a POINT INDEX, per ITTECH's "sustain loop begin point"
  }
  const int valueStart = valueOf(0);
  const int valuePeak = valueOf(peak);
  const int valueSustain = valueOf(sustainPoint);

  // ATTACK: the time from the first point to the peak, scaled to a full-scale ramp (the PSX attack always
  // starts at silence and ramps to full, so a partial rise takes proportionally longer to match).
  double attackMs = 0.0;
  if (valuePeak > valueStart) {
    attackMs = static_cast<double>(tickOf(peak) - tickOf(0)) * msPerTick * 64.0 /
               static_cast<double>(valuePeak - valueStart);
  }
  fields[0] = static_cast<std::uint8_t>(clampInt(nearestAttackRate(attackMs), 0, 127));

  // DECAY: peak -> sustain level, scaled the same way; the level nibble decides the PSX segment's duration.
  const int sustainNibble = sustainLevelNibble(valueSustain);
  fields[2] = static_cast<std::uint8_t>(sustainNibble);
  if (valuePeak > valueSustain) {
    const double decayMs = static_cast<double>(tickOf(sustainPoint) - tickOf(peak)) * msPerTick * 64.0 /
                           static_cast<double>(valuePeak - valueSustain);
    fields[1] = static_cast<std::uint8_t>(clampInt(nearestDecayField(decayMs, sustainNibble), 0, 15));
  } else {
    fields[1] = 15;  // no decay travel: the curve is at its sustain level already
  }

  // SUSTAIN: a hold. The PSX register's 7-bit sustain rate 127 never ticks, which is exactly a tracker hold;
  // the alternative directions ramp away from the level, which no IT volume envelope does.
  fields[3] = 127;
  fields[6] = 0;

  // RELEASE: from the sustain point to the first later point that reaches silence, scaled by the sustain
  // level the release starts from (the PSX release always falls to silence). A curve with no point after the
  // sustain point, or one that holds, has no release to match: the shortest sensible fade is kept and the
  // caller counts it (`envelopeReleasesHeld`), because the importer's baked events are what actually plays.
  double releaseMs = 0.0;
  bool held = true;
  for (int i = sustainPoint + 1; i < usable; ++i) {
    if (valueOf(i) <= 0) {
      releaseMs = static_cast<double>(tickOf(i) - tickOf(sustainPoint)) * msPerTick * 64.0 /
                  static_cast<double>(std::max(1, valueSustain));
      held = false;
      break;
    }
  }
  if (held && sustainPoint + 1 < usable && valueOf(usable - 1) < valueSustain) {
    // The post-sustain points descend without reaching zero: match that tail's duration as the release.
    releaseMs = static_cast<double>(tickOf(usable - 1) - tickOf(sustainPoint)) * msPerTick * 64.0 /
                static_cast<double>(std::max(1, valueSustain));
    held = false;
  }
  if (held) {
    releaseMs = 47.0;  // the -40 dB point of release shift 8: a click-free hold-to-cut, counted by the caller
    if (releaseHeld != nullptr) *releaseHeld = true;
  }
  fields[4] = static_cast<std::uint8_t>(clampInt(nearestReleaseShift(releaseMs), 0, 31));
  return fields;
}

}  // namespace

std::array<std::uint8_t, 8> adsrFieldsFromVolumeEnvelope(const Envelope& envelope,
                                                         double tickSeconds) noexcept {
  return adsrFieldsFromEnvelopeImpl(envelope, tickSeconds, nullptr);
}

std::string adsrFieldsText(const std::array<std::uint8_t, 8>& fields) {
  return "a=" + std::to_string(fields[0]) + " d=" + std::to_string(fields[1]) +
         " s=" + std::to_string(fields[2]) + " sr=" + std::to_string(fields[3]) +
         " r=" + std::to_string(fields[4]) + " am=" + std::to_string(fields[5]) +
         " sm=" + std::to_string(fields[6]) + " rm=" + std::to_string(fields[7]);
}

// ===============================================================================================================
// THE INSTRUMENT'S KEYBOARD MAP, PREPARED ONCE
// ===============================================================================================================
namespace {

struct MapPrep {
  bool present = false;
  std::array<std::int16_t, kKeyboardKeys> played{};    // IT note, -1 = no sample at this written key
  std::array<std::int16_t, kKeyboardKeys> sample{};    // 1-based sample, 0 = none
  int mappedKeys = 0;
  int distinctSamples = 0;
  int drumLikeKeys = 0;
  bool drumKit = false;
  int firstMappedKey = -1;
  std::vector<int> distinctSampleIndexes;  // 0-based, in key order
};

MapPrep prepareMap(const Instrument& instrument, std::size_t sampleCount) {
  MapPrep prep;
  prep.present = instrument.present;
  prep.played.fill(-1);
  prep.sample.fill(0);
  if (!instrument.present) return prep;
  std::vector<bool> seen(sampleCount, false);
  int transposeHistogram[239] = {};  // played - written, range -119..119
  for (int key = 0; key < kKeyboardKeys; ++key) {
    const int sampleNumber = instrument.keyboardSample[static_cast<std::size_t>(key)];
    if (sampleNumber <= 0 || static_cast<std::size_t>(sampleNumber) > sampleCount) continue;
    const int played = clampInt(instrument.keyboardNote[static_cast<std::size_t>(key)], kNoteMin, kNoteMax);
    prep.played[static_cast<std::size_t>(key)] = static_cast<std::int16_t>(played);
    prep.sample[static_cast<std::size_t>(key)] = static_cast<std::int16_t>(sampleNumber);
    ++prep.mappedKeys;
    if (prep.firstMappedKey < 0) prep.firstMappedKey = key;
    const std::size_t index = static_cast<std::size_t>(sampleNumber - 1);
    if (!seen[index]) {
      seen[index] = true;
      prep.distinctSampleIndexes.push_back(static_cast<int>(index));
    }
    ++transposeHistogram[played - key + 119];
  }
  prep.distinctSamples = static_cast<int>(prep.distinctSampleIndexes.size());
  // THE DRUM-KIT EVIDENCE. A tracker makes a drum kit by mapping many written keys to samples at a FIXED
  // played pitch (the written key is the kit's index, not a pitch). So: the most common transposition is the
  // kit's nominal one, and a key whose transpose differs from it by more than a semitone is a "kit" key. A
  // melodic key split has every key at the same transpose, so it never reaches the majority.
  int nominalTranspose = 0;
  int nominalCount = 0;
  for (int t = 0; t < 239; ++t) {
    if (transposeHistogram[t] > nominalCount) {
      nominalCount = transposeHistogram[t];
      nominalTranspose = t - 119;
    }
  }
  for (int key = 0; key < kKeyboardKeys; ++key) {
    if (prep.sample[static_cast<std::size_t>(key)] == 0) continue;
    const int transpose = static_cast<int>(prep.played[static_cast<std::size_t>(key)]) - key;
    if (std::abs(transpose - nominalTranspose) > 1) ++prep.drumLikeKeys;
  }
  prep.drumKit = prep.distinctSamples >= 2 && prep.mappedKeys >= 4 &&
                 prep.drumLikeKeys * 2 >= prep.mappedKeys;
  return prep;
}

// ===============================================================================================================
// THE BUILD
// ===============================================================================================================
struct SampleBuild {
  bool hasPcm = false;
  bool ok = false;
  int articulation = -1;
  int program = -1;
  int storageRate = static_cast<int>(kSpuRateDouble);
  bool resampled = false;
  bool rateClamped = false;
  EffectiveSample effective;
  EncodedRow row;
  std::string error;
};

struct CopyRecord {
  int articulation = -1;
  int program = -1;
  int octaveShift = 0;
  int unityKey = 72;
  int coversFrom = 0;
  int coversTo = 0;
};

}  // namespace

ItBankResult buildItBank(const Module& module, const ItBankOptions& options) {
  ItBankResult out;
  out.transparentAdsrFields = noEnvelopeAdsrFields();
  const auto diagnose = [&out](const std::string& text) { out.diagnostics.push_back(text); };

  const std::size_t sampleCount = module.samples.size();
  const std::size_t instrumentCount = module.instruments.size();
  const bool sampleMode = !module.header.useInstruments;
  out.stats.sampleMode = sampleMode;
  out.stats.moduleSamples = static_cast<int>(sampleCount);
  out.stats.instrumentSlots = static_cast<int>(instrumentCount);
  if (sampleCount == 0) {
    diagnose("the module declares no samples; the bank is empty");
  }
  // The module's initial tick (IT's own law: tick = 2.5 / BPM, docs/138 §4.8), for the envelope times.
  const double tickSeconds =
      2.5 / static_cast<double>(module.header.initialTempo > 0 ? module.header.initialTempo : 125);

  // ---- 1. the instrument maps, and the envelopes they carry ------------------------------------------------
  // In SAMPLE mode the file's own flag says the instrument column names samples, so any instrument headers are
  // data the file does not play: they are reported and ignored rather than allowed to shadow the sample list.
  if (sampleMode && instrumentCount > 0) {
    diagnose("the header says sample mode; " + std::to_string(instrumentCount) +
             " instrument header(s) are present but not played and are ignored");
  }
  std::vector<MapPrep> maps(instrumentCount);
  for (std::size_t i = 0; i < instrumentCount; ++i) {
    maps[i] = sampleMode ? MapPrep{} : prepareMap(module.instruments[i], sampleCount);
  }
  out.instruments.resize(instrumentCount);
  for (std::size_t i = 0; i < instrumentCount; ++i) {
    ItInstrumentInfo& info = out.instruments[i];
    const Instrument& instrument = module.instruments[i];
    info.sourceIndex = static_cast<int>(i);
    info.instrumentNumber = static_cast<int>(i) + 1;
    info.present = maps[i].present;
    info.name = instrument.name;
    info.filename = instrument.filename;
    info.volumeEnvelope = maps[i].present && instrument.volumeEnvelope.enabled &&
                          !instrument.volumeEnvelope.filter;
    info.panEnvelope = maps[i].present && instrument.panEnvelope.enabled;
    info.pitchEnvelope = maps[i].present && instrument.pitchEnvelope.enabled &&
                         !instrument.pitchEnvelope.filter;
    bool releaseHeld = false;
    info.adsrFields = adsrFieldsFromEnvelopeImpl(instrument.volumeEnvelope, tickSeconds, &releaseHeld);
    info.playedNote = maps[i].played;
    info.sampleNumber = maps[i].sample;
    info.mappedKeys = maps[i].mappedKeys;
    info.distinctSamples = maps[i].distinctSamples;
    info.drumLikeKeys = maps[i].drumLikeKeys;
    info.kind = maps[i].drumKit ? InstrumentKind::Drum : InstrumentKind::Melodic;
    if (!maps[i].present) continue;
    ++out.stats.instrumentsPresent;
    if (maps[i].drumKit) {
      ++out.stats.instrumentsDrum;
    } else {
      ++out.stats.instrumentsMelodic;
    }
    if (info.volumeEnvelope) {
      ++out.stats.envelopesApproximated;
      if (releaseHeld) ++out.stats.envelopeReleasesHeld;
    }
  }

  // ---- 2. the base articulations: one per sample with PCM -------------------------------------------------
  // The ADSR of an articulation comes from the FIRST instrument whose keyboard map names the sample (the bank
  // articulates one envelope per sample, while IT instruments can share one sample with different envelopes;
  // the importer's baked envelope events are the authority and the split is stated in it_bank.h).
  std::vector<int> firstInstrumentForSample(sampleCount, -1);
  for (std::size_t i = 0; i < instrumentCount; ++i) {
    for (const int index : maps[i].distinctSampleIndexes) {
      if (firstInstrumentForSample[static_cast<std::size_t>(index)] < 0) {
        firstInstrumentForSample[static_cast<std::size_t>(index)] = static_cast<int>(i);
      }
    }
  }

  out.samples.resize(sampleCount);
  std::vector<SampleBuild> builds(sampleCount);
  std::vector<std::vector<CopyRecord>> copies(sampleCount);
  const int articulationCap = std::max(0, std::min(options.maxArticulations, kMaxPrograms));
  const std::uint32_t spuRate = static_cast<std::uint32_t>(kSpuRateDouble);
  const std::uint32_t minStorage = options.minStorageRate == 0 ? kMinStorageRate : options.minStorageRate;
  const std::uint32_t maxStorage = options.maxStorageRate == 0 ? kMaxStorageRate : options.maxStorageRate;
  // A sample is never stored above the SPU's own rate: that would only lower its unity key (a worse register
  // ceiling) for more bytes, so the trusted band's top is the chip rate.
  const std::uint32_t storageHigh =
      std::max<std::uint32_t>(minStorage, options.resampleTo44100 ? spuRate
                                                                 : std::min(maxStorage, spuRate));

  for (std::size_t s = 0; s < sampleCount; ++s) {
    const Sample& sample = module.samples[s];
    ItSampleInfo& info = out.samples[s];
    SampleBuild& build = builds[s];
    info.sourceIndex = static_cast<int>(s);
    info.sampleNumber = static_cast<int>(s) + 1;
    info.present = sample.present;
    info.name = sample.name;
    info.filename = sample.filename;
    info.sixteenBit = sample.sixteenBit;
    info.stereo = sample.stereo;
    info.compressed = sample.compressed;
    info.channels = sample.channels;
    info.c5Speed = sample.c5Speed;
    info.lengthFrames = sample.lengthFrames;
    info.pingPong = sample.pingPongLoop || sample.pingPongSustain;
    if (!sample.present) {
      diagnose("sample " + std::to_string(s + 1) + " has no sample data (header slot only)");
      continue;
    }
    build.effective = prepareSample(sample, options, &out.diagnostics, static_cast<int>(s) + 1);
    if (!build.effective.ok) {
      build.error = build.effective.error;
      info.error = build.error;
      diagnose("sample " + std::to_string(s + 1) + ": " + build.error);
      continue;
    }
    build.hasPcm = true;
    ++out.stats.samplesWithPcm;
    info.hasPcm = true;
    info.channels = build.effective.stereoMixedDown ? 2 : 1;
    info.stereoMixedDown = build.effective.stereoMixedDown;
    info.looped = build.effective.looped;
    info.pingPong = build.effective.pingPong;
    info.sustainLoop = build.effective.sustainLoop;
    info.sustainLoopDropped = build.effective.sustainLoopDropped;
    info.sustainLoopAsMainLoop = build.effective.sustainLoopAsMainLoop;
    if (build.effective.looped) {
      info.loopBeginFrames = static_cast<std::uint32_t>(build.effective.loopBegin);
      info.loopEndFrames = static_cast<std::uint32_t>(build.effective.loopBegin + build.effective.loopBody);
    }
    info.sourceBytes = static_cast<std::uint32_t>(
        build.effective.pcm.empty() ? 0
                                    : (build.effective.pcm.size() * static_cast<std::size_t>(info.channels) * 2));
    out.stats.sourceBytes += info.sourceBytes;
    if (build.effective.looped) ++out.stats.loopedSamples;
    if (build.effective.pingPong) ++out.stats.pingPongSamples;
    if (build.effective.sustainLoopDropped) ++out.stats.sustainLoopsDropped;
    if (build.effective.sustainLoopAsMainLoop) ++out.stats.sustainLoopsAsMainLoop;
    if (build.effective.stereoMixedDown) ++out.stats.stereoMixedDown;
    if (sample.sixteenBit) ++out.stats.sixteenBitSamples;
    if (sample.compressed) ++out.stats.compressedSamples;

    // THE STORAGE RATE. Native (folded) by default; clamped into the trusted band, resampled when it moves.
    std::uint32_t storage = build.effective.effectiveC5Speed;
    if (options.resampleTo44100) storage = spuRate;
    const std::uint32_t clamped = clampU32(storage, minStorage, storageHigh);
    build.rateClamped = clamped != storage || sample.c5Speed == 0;
    build.resampled = clamped != build.effective.effectiveC5Speed;
    build.storageRate = static_cast<int>(clamped);
    if (build.rateClamped) {
      ++out.stats.rateClampedSamples;
      if (sample.c5Speed != 0) {
        diagnose("sample " + std::to_string(s + 1) + ": C5 speed " + std::to_string(sample.c5Speed) +
                 " Hz is outside the trusted band; stored at " + std::to_string(clamped) + " Hz");
      }
    }
    if (build.resampled) ++out.stats.resampledSamples;

    if (static_cast<int>(out.bank.articulations.size()) >= articulationCap) {
      ++out.stats.samplesWithoutProgram;
      build.error = "the articulation/program space is full";
      info.error = build.error;
      diagnose("sample " + std::to_string(s + 1) +
               " has PCM but no articulation: the program space is full (" +
               std::to_string(articulationCap) + ")");
      continue;
    }

    build.row = encodePcm(build.effective.pcm, build.effective.loopBegin, build.effective.looped,
                          static_cast<double>(build.effective.effectiveC5Speed),
                          static_cast<double>(clamped), 72, options.maxLoopRepeats,
                          options.minLoopRepeatCents, 0.0);
    if (!build.row.ok) {
      ++out.stats.sampleEncodeFailures;
      build.error = build.row.error;
      info.error = build.error;
      diagnose("sample " + std::to_string(s + 1) + ": transcode failed: " + build.error);
      continue;
    }
    // The articulation (and the model Sample it backs).
    AkaoArticulation articulation;
    articulation.spuStart = options.spuBase + static_cast<std::uint32_t>(out.bank.samples.size());
    articulation.spuLoop = build.row.looped
                               ? articulation.spuStart +
                                     static_cast<std::uint32_t>(build.row.loopBlock * kBlockBytes)
                               : articulation.spuStart;
    const int adsrSource = firstInstrumentForSample[s];
    const std::array<std::uint8_t, 8> fields =
        adsrSource >= 0 ? out.instruments[static_cast<std::size_t>(adsrSource)].adsrFields
                        : out.transparentAdsrFields;
    articulation.adsrFields = fields;
    articulation.adsr = play::adsrFromFields(fields.data());
    articulation.unityKey = build.row.unityKey;
    articulation.fineTuneCents = build.row.fineTuneCents;
    articulation.storedRateHz = static_cast<std::uint32_t>(build.storageRate);
    articulation.octaveCopyOf = -1;
    articulation.octaveShift = 0;
    out.bank.samples.insert(out.bank.samples.end(), build.row.blocks.begin(), build.row.blocks.end());
    build.articulation = static_cast<int>(out.bank.articulations.size());
    build.program = build.articulation;
    out.bank.articulations.push_back(articulation);
    // THE SOFTWARE MIXER'S MATERIAL: the module's own frames and loop points, not the encoder's input.
    out.bank.sourcePcm.push_back(nativeSourceForSample(sample, build.effective));
    out.bank.articulationNames.push_back(info.name.empty() ? ("Sample " + std::to_string(s + 1))
                                                           : info.name);
    out.programArtIds.push_back(static_cast<int>(s));
    build.ok = true;
    ++out.stats.samplesConverted;
    info.articulation = build.articulation;
    info.program = build.program;
    info.encodedBytes = static_cast<std::uint32_t>(build.row.blocks.size());
    info.storedRateHz = build.storageRate;
    info.unityKey = build.row.unityKey;
    info.fineTuneCents = build.row.fineTuneCents;
    info.loopRepeats = build.row.loopRepeats;
    info.loopPitchCorrectionCents = build.row.loopPitchCorrectionCents;
    info.snrDb = build.row.snrDb;
    info.adsrFields = fields;
    out.stats.encodedBytes += info.encodedBytes;
    if (build.row.loopRepeats > 1) ++out.stats.loopRepeatedSamples;
    out.stats.worstLoopCents = std::max(out.stats.worstLoopCents,
                                        std::abs(build.row.loopPitchCorrectionCents));
  }

  // ---- 3. the pattern census: which sample is actually sounded how high -----------------------------------
  // The octave copies are chosen from the cells that SOUND, not from the 120-key map's theoretical reach: a
  // copy exists only where the module really plays above the sample's register ceiling. That is what keeps the
  // 128-program space for the NDS-style "one program per articulation" mapping.
  std::vector<int> maxPlayedModelKey(sampleCount, -1);
  std::uint32_t notesScanned = 0;
  const auto resolveCell = [&](const Cell& cell, int* sampleIndex, int* playedNote) -> bool {
    const int written = cell.note;
    if (written < kNoteMin || written > kNoteMax) return false;
    const int instrumentNumber = cell.instrument;
    if (!sampleMode && instrumentNumber >= 1 && static_cast<std::size_t>(instrumentNumber) <= instrumentCount &&
        maps[static_cast<std::size_t>(instrumentNumber - 1)].present) {
      const MapPrep& prep = maps[static_cast<std::size_t>(instrumentNumber - 1)];
      const int sampleNumber = prep.sample[static_cast<std::size_t>(written)];
      if (sampleNumber <= 0 || static_cast<std::size_t>(sampleNumber) > sampleCount) return false;
      *sampleIndex = sampleNumber - 1;
      *playedNote = prep.played[static_cast<std::size_t>(written)];
      return true;
    }
    // SAMPLE MODE: the cell's instrument column IS a sample number.
    if (instrumentNumber >= 1 && static_cast<std::size_t>(instrumentNumber) <= sampleCount) {
      *sampleIndex = instrumentNumber - 1;
      *playedNote = written;
      return true;
    }
    return false;
  };
  for (const Pattern& pattern : module.patterns) {
    if (!pattern.present) continue;
    for (const Row& row : pattern.rowsData) {
      for (const Cell& cell : row.cells) {
        int sampleIndex = -1;
        int played = 0;
        if (!resolveCell(cell, &sampleIndex, &played)) continue;
        if (!builds[static_cast<std::size_t>(sampleIndex)].ok) continue;
        const int modelKey = played + kItNoteModelKeyOffset;
        maxPlayedModelKey[static_cast<std::size_t>(sampleIndex)] =
            std::max(maxPlayedModelKey[static_cast<std::size_t>(sampleIndex)], modelKey);
        ++notesScanned;
      }
    }
  }
  out.stats.notesScanned = static_cast<int>(notesScanned);

  // ---- 4. the octave copies (the 4x register ceiling) -----------------------------------------------------
  out.articulationLadders.resize(sampleCount);
  for (std::size_t s = 0; s < sampleCount; ++s) {
    SampleBuild& build = builds[s];
    ItSampleInfo& info = out.samples[s];
    if (!build.ok) continue;
    const AkaoArticulation& base = out.bank.articulations[static_cast<std::size_t>(build.articulation)];
    const int baseUnity = base.unityKey;
    const int baseReach = baseUnity + kPsxPitchCeilingSemitones;
    out.articulationLadders[s].push_back(ItProgramRange{build.articulation, build.program, 0, baseUnity,
                                                        kModelKeyMin, std::min(kModelKeyMax, baseReach)});
    info.maxPlayedModelKey = maxPlayedModelKey[s];
    if (!options.buildOctaveCopies || options.maxOctaveCopies <= 0) continue;
    const int neededMax = options.octaveCopiesFromPatternUsage ? maxPlayedModelKey[s] : kModelKeyMax;
    if (neededMax <= baseReach) continue;
    const int over = neededMax - baseReach;
    int shift = (over + 11) / 12;  // smallest k whose copy's reach covers the highest sounded key
    if (shift > options.maxOctaveCopies) {
      ++out.stats.octaveCopiesRefused;
      shift = options.maxOctaveCopies;
      diagnose("sample " + std::to_string(s + 1) + ": a note reaches model key " +
               std::to_string(neededMax) + ", needing +" + std::to_string((over + 11) / 12) +
               " octave cop(ies); the option's " + std::to_string(options.maxOctaveCopies) +
               " is the ceiling, so notes above the highest copy stay pinned");
    }
    if (shift < 1) continue;
    const int cap = std::max(0, std::min(options.maxArticulations, kMaxPrograms));
    if (static_cast<int>(out.bank.articulations.size()) >= cap) {
      ++out.stats.octaveCopiesRefused;
      diagnose("sample " + std::to_string(s + 1) +
               ": the recording needs an octave copy but the articulation/program space is full");
      continue;
    }
    const double factor = std::pow(2.0, static_cast<double>(shift));
    // Decimate the source-domain PCM by 2^k (a proper low-pass resample: `resamplePcm`'s Blackman sinc, not a
    // point-skip), loop-aware so the loop seam reads the right continuation.
    std::vector<std::int16_t> decimated = play::resamplePcm(
        build.effective.pcm, factor, 1.0, build.effective.looped
                                               ? static_cast<std::int64_t>(build.effective.loopBegin)
                                               : -1,
        build.effective.looped);
    if (decimated.empty()) {
      ++out.stats.octaveCopiesRefused;
      diagnose("sample " + std::to_string(s + 1) + ": the octave-copy decimator produced no output");
      continue;
    }
    const std::size_t copyLoop = build.effective.looped
                                     ? static_cast<std::size_t>(std::llround(
                                           static_cast<double>(build.effective.loopBegin) / factor))
                                     : 0;
    if (build.effective.looped && copyLoop >= decimated.size()) {
      ++out.stats.octaveCopiesRefused;
      diagnose("sample " + std::to_string(s + 1) + ": the octave copy's loop start is past its end");
      continue;
    }
    // The copy's ideal body is the base's body / 2^k: the decimated frames are the SAME material at twice the
    // speed, so its pitch is exactly +12k semitones and only the loop grid can detune it.
    const double idealBody = static_cast<double>(build.effective.loopBody) / factor;
    EncodedRow copyRow = encodePcm(decimated, copyLoop, build.effective.looped,
                                   static_cast<double>(build.effective.effectiveC5Speed),
                                   static_cast<double>(build.storageRate),
                                   72 + 12 * shift, options.maxLoopRepeats, options.minLoopRepeatCents,
                                   idealBody);
    if (!copyRow.ok) {
      ++out.stats.octaveCopiesRefused;
      diagnose("sample " + std::to_string(s + 1) + ": the octave copy failed to encode: " + copyRow.error);
      continue;
    }
    AkaoArticulation copy;
    copy.spuStart = options.spuBase + static_cast<std::uint32_t>(out.bank.samples.size());
    copy.spuLoop = copyRow.looped
                       ? copy.spuStart + static_cast<std::uint32_t>(copyRow.loopBlock * kBlockBytes)
                       : copy.spuStart;
    copy.adsrFields = base.adsrFields;  // one instrument envelope: the copy must sound the same shape
    copy.adsr = base.adsr;
    copy.unityKey = copyRow.unityKey;
    copy.fineTuneCents = copyRow.fineTuneCents;
    copy.storedRateHz = base.storedRateHz;
    copy.octaveCopyOf = static_cast<std::int16_t>(build.articulation);
    copy.octaveShift = static_cast<std::uint8_t>(shift);
    out.bank.samples.insert(out.bank.samples.end(), copyRow.blocks.begin(), copyRow.blocks.end());
    const int copyArticulation = static_cast<int>(out.bank.articulations.size());
    const int copyProgram = copyArticulation;
    out.bank.articulations.push_back(copy);
    out.bank.sourcePcm.push_back(
        nativeSourceForSample(module.samples[s], build.effective));  // the same native frames
    out.bank.articulationNames.push_back(
        (info.name.empty() ? ("Sample " + std::to_string(s + 1)) : info.name) + " (+" +
        std::to_string(shift) + " octave" + (shift > 1 ? "s" : "") + ")");
    out.programArtIds.push_back(static_cast<int>(s));
    copies[s].push_back(CopyRecord{copyArticulation, copyProgram, shift, copyRow.unityKey, baseReach + 1,
                                   std::min(kModelKeyMax, copyRow.unityKey + kPsxPitchCeilingSemitones)});
    out.articulationLadders[s].push_back(
        ItProgramRange{copyArticulation, copyProgram, shift, copyRow.unityKey, baseReach + 1,
                       std::min(kModelKeyMax, copyRow.unityKey + kPsxPitchCeilingSemitones)});
    info.octaveCopies = static_cast<int>(copies[s].size());
    out.stats.encodedBytes += static_cast<std::uint32_t>(copyRow.blocks.size());
    if (copyRow.loopRepeats > 1) ++out.stats.loopRepeatedSamples;
    out.stats.worstLoopCents = std::max(out.stats.worstLoopCents,
                                        std::abs(copyRow.loopPitchCorrectionCents));
    ++out.stats.octaveCopies;
  }
  // The samples that grew at least one copy are counted once each.
  for (const std::vector<CopyRecord>& ladder : copies) {
    if (!ladder.empty()) ++out.stats.octaveCopySamples;
  }

  // ---- 5. the resolver tables ----------------------------------------------------------------------------
  // For every WRITTEN key (0..119): the model key it sounds at, and the program that sounds it. Octave copies
  // never transpose the key; they only change the program, so a high key still emits the written note's key.
  const auto programForModelKey = [&](std::size_t sampleIndex, int modelKey) -> int {
    if (sampleIndex >= out.articulationLadders.size() || out.articulationLadders[sampleIndex].empty()) {
      return -1;
    }
    const std::vector<ItProgramRange>& ladder = out.articulationLadders[sampleIndex];
    for (const ItProgramRange& range : ladder) {
      if (modelKey <= range.coversToModelKey) return range.program;
    }
    // Above every copy's reach: play the highest copy (it is the least flat answer) and let the census count
    // the note as above the stream's reach.
    return ladder.back().program;
  };
  out.programBySampleKey.assign(sampleCount, std::array<std::int16_t, kKeyboardKeys>{});
  for (std::size_t s = 0; s < sampleCount; ++s) {
    out.programBySampleKey[s].fill(-1);
    if (!builds[s].ok) continue;
    for (int key = 0; key < kKeyboardKeys; ++key) {
      const int program = programForModelKey(s, key + kItNoteModelKeyOffset);
      out.programBySampleKey[s][static_cast<std::size_t>(key)] = static_cast<std::int16_t>(program);
    }
  }
  // In SAMPLE mode the resolver must never take the instrument path: the file's own flag says the cell's
  // instrument column is a sample number, so the instrument tables are deliberately empty.
  const std::size_t instrumentTableCount = sampleMode ? 0 : instrumentCount;
  out.programByInstrumentKey.assign(instrumentTableCount, std::array<std::int16_t, kKeyboardKeys>{});
  out.playedNoteByInstrumentKey.assign(instrumentTableCount, std::array<std::int16_t, kKeyboardKeys>{});
  for (std::size_t i = 0; i < instrumentTableCount; ++i) {
    out.programByInstrumentKey[i].fill(-1);
    out.playedNoteByInstrumentKey[i].fill(-1);
    if (!maps[i].present) continue;
    for (int key = 0; key < kKeyboardKeys; ++key) {
      const int sampleNumber = maps[i].sample[static_cast<std::size_t>(key)];
      if (sampleNumber <= 0) continue;
      const std::size_t sampleIndex = static_cast<std::size_t>(sampleNumber - 1);
      if (!builds[sampleIndex].ok) continue;
      const int played = maps[i].played[static_cast<std::size_t>(key)];
      out.playedNoteByInstrumentKey[i][static_cast<std::size_t>(key)] = static_cast<std::int16_t>(played);
      out.programByInstrumentKey[i][static_cast<std::size_t>(key)] = static_cast<std::int16_t>(
          programForModelKey(sampleIndex, played + kItNoteModelKeyOffset));
    }
  }
  out.stats.programs = static_cast<int>(out.bank.articulations.size());
  out.stats.articulations = out.stats.programs;
  int baseArticulationCount = 0;
  for (const SampleBuild& build : builds) {
    if (build.ok) ++baseArticulationCount;
  }
  out.stats.octaveCopies = static_cast<int>(out.bank.articulations.size()) - baseArticulationCount;
  out.bank.programMap.clear();
  for (std::size_t i = 0; i < out.bank.articulations.size() && i < static_cast<std::size_t>(kMaxPrograms); ++i) {
    out.bank.programMap.push_back(static_cast<std::int32_t>(i));
  }
  out.bank.programMapIsPerSong = true;
  out.bank.spuDest = options.spuBase;
  out.bank.sampleSize = static_cast<std::uint32_t>(out.bank.samples.size());

  // ---- 6. the InstrumentModel: Samples and Instruments ---------------------------------------------------
  // One Sample per module SLOT (the IT sample list shows the empty slots too); `id == -1` means the slot has
  // no bank articulation. One Instrument per present module instrument; in SAMPLE mode there are no
  // instruments at all, so one derived melodic instrument per sample is what that list can honestly show.
  for (std::size_t s = 0; s < sampleCount; ++s) {
    const Sample& source = module.samples[s];
    const SampleBuild& build = builds[s];
    const ItSampleInfo& info = out.samples[s];
    config::Sample row;
    row.id = build.ok ? build.articulation : -1;
    if (source.name.empty()) {
      if (!source.filename.empty()) {
        row.name = source.filename;
        const std::size_t dot = row.name.find_last_of('.');
        if (dot != std::string::npos && dot > 0) row.name.resize(dot);
      } else {
        row.name = "Sample " + std::to_string(s + 1);
      }
    } else {
      row.name = source.name;
    }
    row.source = "IT sample " + std::to_string(s + 1);
    if (info.hasPcm) {
      row.source += " (C5 " + std::to_string(info.c5Speed) + " Hz";
      row.source += info.sixteenBit ? ", 16-bit" : ", 8-bit";
      if (info.stereoMixedDown) row.source += ", stereo mixed down";
      if (info.looped) row.source += info.pingPong ? ", ping-pong loop (forward approximation)" : ", looped";
      row.source += ")";
      row.spuStart = out.bank.articulations[static_cast<std::size_t>(build.articulation)].spuStart;
      row.spuLoop = out.bank.articulations[static_cast<std::size_t>(build.articulation)].spuLoop;
      row.unityKey = build.row.unityKey;
      row.fineTuneCents = build.row.fineTuneCents;
    }
    out.instrumentModel.samples.push_back(std::move(row));
  }

  // The per-instrument map -> regions (written key runs) and, for a kit, per-key drum records.
  const auto regionEnvelopeFor = [](const std::array<std::uint8_t, 8>& fields) {
    config::InstrumentEnvelope envelope;
    envelope.attack = static_cast<int>(fields[0] & 0x7F) | ((fields[5] & 4) != 0 ? 0x80 : 0);
    envelope.sustainRate = static_cast<int>(fields[3] & 0x7F);
    envelope.sustainMode = config::sustainModeFromBits(static_cast<std::uint16_t>(
        ((fields[6] & 4) != 0 ? 0x8000u : 0u) | ((fields[6] & 2) != 0 ? 0x4000u : 0u)));
    envelope.releaseRate = static_cast<int>(fields[4] & 0x1F);
    return envelope;
  };
  // Resolve the program/knowledge a written key has, for the model's `regions[].sample` field.
  const auto sampleIdForInstrumentKey = [&](std::size_t instrumentIndex, int key) -> int {
    const int sampleNumber = maps[instrumentIndex].sample[static_cast<std::size_t>(key)];
    if (sampleNumber <= 0) return -1;
    const std::size_t sampleIndex = static_cast<std::size_t>(sampleNumber - 1);
    return builds[sampleIndex].ok ? builds[sampleIndex].articulation : -1;
  };
  for (std::size_t i = 0; i < instrumentCount; ++i) {
    if (!maps[i].present) continue;
    const Instrument& source = module.instruments[i];
    ItInstrumentInfo& info = out.instruments[i];
    config::Instrument instrument;
    instrument.name = source.name;
    if (instrument.name.empty()) {
      if (!source.filename.empty()) {
        instrument.name = source.filename;
        const std::size_t dot = instrument.name.find_last_of('.');
        if (dot != std::string::npos && dot > 0) instrument.name.resize(dot);
      } else {
        instrument.name = "Instrument " + std::to_string(i + 1);
      }
    }
    instrument.source = "IT instrument " + std::to_string(i + 1);
    if (maps[i].drumKit) instrument.source += " (key-mapped percussion kit)";
    instrument.kind = info.kind;
    // THE TRACKER INSTRUMENT'S OWN ENVELOPES AND INITIAL FILTER (docs/221). These are what the Instruments
    // tab edits and the IT writer puts back into the IMPI header; the audible per-tick bake is separate and
    // unchanged. `present` is set for every modern instrument because IT gives each one three envelopes, even
    // when they are disabled.
    {
      const auto copyEnvelope = [](const Envelope& source, config::TrackerEnvelope& target) {
        target.enabled = source.enabled;
        target.loop = source.loopEnabled;
        target.sustain = source.sustainEnabled;
        target.carry = source.carry;
        target.cutoffMode = source.filter;
        target.loopBegin = source.loopBegin;
        target.loopEnd = source.loopEnd;
        target.sustainBegin = source.sustainBegin;
        target.sustainEnd = source.sustainEnd;
        const int count = std::clamp(source.pointCount, 0, kEnvelopePoints);
        target.points.clear();
        target.points.reserve(static_cast<std::size_t>(count));
        for (int p = 0; p < count; ++p) {
          target.points.push_back({source.points[static_cast<std::size_t>(p)].tick,
                                   source.points[static_cast<std::size_t>(p)].value});
        }
      };
      copyEnvelope(source.volumeEnvelope, instrument.envelopes.get(config::TrackerEnvelopeKind::Volume));
      copyEnvelope(source.panEnvelope, instrument.envelopes.get(config::TrackerEnvelopeKind::Panning));
      copyEnvelope(source.pitchEnvelope, instrument.envelopes.get(config::TrackerEnvelopeKind::Pitch));
      instrument.envelopes.present = !instrument.envelopes.get(config::TrackerEnvelopeKind::Volume).points.empty() ||
                                     !instrument.envelopes.get(config::TrackerEnvelopeKind::Panning).points.empty() ||
                                     !instrument.envelopes.get(config::TrackerEnvelopeKind::Pitch).points.empty();
      if (instrument.envelopes.present) ++out.stats.instrumentEnvelopes;
      if (source.filterCutoffSet || source.filterResonanceSet) {
        instrument.filterCutoffSet = source.filterCutoffSet;
        instrument.filterResonanceSet = source.filterResonanceSet;
        instrument.filterCutoff = source.filterCutoff;
        instrument.filterResonance = source.filterResonance;
        ++out.stats.filterInstrumentDefaults;
      }
      if (source.pitchEnvelope.enabled && source.pitchEnvelope.filter) {
        ++out.stats.filterEnvelopeInstruments;
      }
      // NEW NOTE ACTION / DUPLICATE CHECK (IT instrument header). The importer uses the module's own values
      // while it walks the patterns; these copies are what the Instruments tab edits and the writer restores.
      instrument.nna = clampInt(source.nna, 0, 3);
      instrument.dct = clampInt(source.dct, 0, 3);
      instrument.dca = clampInt(source.dca, 0, 2);
      instrument.fadeOut = std::min<int>(source.fadeOut, 65535);
    }
    instrument.drumNote = maps[i].drumKit ? config::kDrumNoteAny : config::kDrumNoteUnassigned;
    // THE HOME PROGRAM: the sample the C-5 written key (IT note 60) maps to, else the first mapped key's. It
    // is a display/search anchor; the stream's program comes from `programFor()` per key.
    int homeKey = -1;
    if (maps[i].sample[60] > 0) {
      homeKey = 60;
    } else if (maps[i].firstMappedKey >= 0) {
      homeKey = maps[i].firstMappedKey;
    }
    if (homeKey >= 0) {
      const int sampleNumber = maps[i].sample[static_cast<std::size_t>(homeKey)];
      if (sampleNumber > 0) {
        const std::size_t sampleIndex = static_cast<std::size_t>(sampleNumber - 1);
        if (builds[sampleIndex].ok) {
          instrument.program = programForModelKey(
              sampleIndex, maps[i].played[static_cast<std::size_t>(homeKey)] + kItNoteModelKeyOffset);
        }
      }
    }
    info.program = instrument.program;
    // The distinct samples the map selects, in key order.
    for (const int sampleIndex : maps[i].distinctSampleIndexes) {
      if (!builds[static_cast<std::size_t>(sampleIndex)].ok) continue;
      instrument.samples.push_back(builds[static_cast<std::size_t>(sampleIndex)].articulation);
    }
    // THE REGIONS: runs of written keys with the same sample and the same transposition. `InstrumentRegion`
    // has no transposition field (docs/12), so a transpose change splits the run even when the sample is the
    // same: each region is then homogeneous, and the authoritative per-key transpose is in
    // `ItInstrumentInfo::playedNote` (the importer writes it through `emittedKey`).
    const config::InstrumentEnvelope regionEnvelope = regionEnvelopeFor(info.adsrFields);
    int runStart = -1;
    int runSample = -1;
    int runTranspose = 0;
    const auto closeRun = [&](int endKey) {
      if (runStart < 0) return;
      InstrumentRegion region;
      region.lowKey = runStart + kItNoteModelKeyOffset;
      region.highKey = endKey + kItNoteModelKeyOffset;
      region.sample = runSample;
      region.volume = 127;
      region.envelope = regionEnvelope;
      region.pan = -1;     // IT has no per-region pan in the instrument data (the pattern carries it)
      region.reverb = -1;  // IT has no reverb at all (docs/138 §4.7): inherit, never invent a send
      instrument.regions.push_back(region);
      runStart = -1;
      runSample = -1;
    };
    for (int key = 0; key < kKeyboardKeys; ++key) {
      const int sampleId = sampleIdForInstrumentKey(i, key);
      if (sampleId < 0) {
        closeRun(key - 1);
        continue;
      }
      const int transpose = static_cast<int>(maps[i].played[static_cast<std::size_t>(key)]) - key;
      if (runStart >= 0 && sampleId == runSample && transpose == runTranspose) continue;
      closeRun(key - 1);
      runStart = key;
      runSample = sampleId;
      runTranspose = transpose;
    }
    closeRun(kKeyboardKeys - 1);
    // THE DRUM RECORDS: the only model field that can carry a per-key played pitch, which is exactly what a
    // tracker kit's map is. `relUnityKey` is the model key the key sounds at (played note + 12).
    if (maps[i].drumKit) {
      for (int key = 0; key < kKeyboardKeys; ++key) {
        const int sampleId = sampleIdForInstrumentKey(i, key);
        if (sampleId < 0) continue;
        InstrumentDrumRecord record;
        record.key = key + kItNoteModelKeyOffset;
        record.sample = sampleId;
        record.relUnityKey = static_cast<int>(maps[i].played[static_cast<std::size_t>(key)]) +
                             kItNoteModelKeyOffset;
        record.volume = 127;
        record.pan = 64;     // no pan data in the key map; centre is the only honest default
        record.reverb = 0;   // IT has no reverb: an explicit "off", not an inherit
        record.envelope = regionEnvelope;
        instrument.drumRecords.push_back(record);
      }
    }
    out.instrumentModel.instruments.push_back(std::move(instrument));
  }
  // SAMPLE MODE: one derived melodic instrument per sample that has a bank articulation.
  if (sampleMode) {
    for (std::size_t s = 0; s < sampleCount; ++s) {
      const SampleBuild& build = builds[s];
      if (!build.ok) continue;
      config::Instrument instrument;
      instrument.program = build.program;
      instrument.name = out.instrumentModel.samples[s].name;
      instrument.source = "IT sample " + std::to_string(s + 1) + " (sample mode: no instrument data)";
      instrument.kind = InstrumentKind::Melodic;
      instrument.samples.push_back(build.articulation);
      InstrumentRegion region;
      region.lowKey = kModelKeyMin;
      region.highKey = kModelKeyMax;
      region.sample = build.articulation;
      region.volume = 127;
      region.pan = -1;
      region.reverb = -1;
      instrument.regions.push_back(region);
      out.instrumentModel.instruments.push_back(std::move(instrument));
      ++out.stats.sampleModeInstruments;
    }
  }

  // ---- 7. the pattern census, second pass: what the stream can actually reach ------------------------------
  std::uint32_t rerouted = 0;
  std::uint32_t aboveReach = 0;
  std::uint32_t belowFloor = 0;
  int maxModelKeyUsed = -1;
  for (const Pattern& pattern : module.patterns) {
    if (!pattern.present) continue;
    for (const Row& row : pattern.rowsData) {
      for (const Cell& cell : row.cells) {
        int sampleIndex = -1;
        int played = 0;
        if (!resolveCell(cell, &sampleIndex, &played)) continue;
        const SampleBuild& build = builds[static_cast<std::size_t>(sampleIndex)];
        if (!build.ok) continue;
        const int modelKey = played + kItNoteModelKeyOffset;
        maxModelKeyUsed = std::max(maxModelKeyUsed, modelKey);
        const AkaoArticulation& base =
            out.bank.articulations[static_cast<std::size_t>(build.articulation)];
        if (modelKey > base.unityKey + kPsxPitchCeilingSemitones) {
          const int program = out.programBySampleKey[static_cast<std::size_t>(sampleIndex)]
                                                      [static_cast<std::size_t>(clampInt(played, 0, kNoteMax))];
          const std::vector<ItProgramRange>& ladder =
              out.articulationLadders[static_cast<std::size_t>(sampleIndex)];
          // A copy only helps while the key is inside its own register reach: a key beyond even the highest
          // copy is pinned flat and counted as such, not as "re-homed".
          const bool copyCovers = !ladder.empty() && modelKey <= ladder.back().coversToModelKey;
          if (program >= 0 && program != build.program && copyCovers) {
            ++rerouted;
          } else {
            ++aboveReach;
          }
        }
        if (modelKey < base.unityKey + kPsxPitchFloorSemitones) ++belowFloor;
      }
    }
  }
  out.stats.notesReroutedToCopy = static_cast<int>(rerouted);
  out.stats.notesAboveReach = static_cast<int>(aboveReach);
  out.stats.notesBelowFloor = static_cast<int>(belowFloor);
  out.stats.maxModelKeyUsed = maxModelKeyUsed;

  // ---- 8. bytes, quality, ARAM, diagnostics ----------------------------------------------------------------
  int snrCount = 0;
  double snrSum = 0.0;
  double worstSnr = 100.0;
  for (const ItSampleInfo& info : out.samples) {
    if (!info.hasPcm || info.error.size() > 0) continue;
    ++snrCount;
    snrSum += info.snrDb;
    worstSnr = std::min(worstSnr, info.snrDb);
  }
  out.stats.worstSnrDb = snrCount == 0 ? 0.0 : worstSnr;
  out.stats.meanSnrDb = snrCount == 0 ? 0.0 : snrSum / static_cast<double>(snrCount);
  out.stats.aramUsed = static_cast<std::uint64_t>(options.spuBase) + out.stats.encodedBytes;
  out.stats.fitsAram = out.stats.aramUsed <= options.aramBudget;
  out.stats.samplesWithoutPcm = out.stats.moduleSamples - out.stats.samplesWithPcm;

  if (out.stats.articulations == 0) {
    diagnose("no articulation was produced; the Player will not sound this module");
  } else {
    diagnose("bank: " + std::to_string(out.stats.samplesConverted) + " of " +
             std::to_string(out.stats.moduleSamples) + " sample(s) encoded to " +
             std::to_string(out.stats.articulations) + " articulation(s) at SPU " +
             hexText(out.bank.spuDest) + ", " + std::to_string(out.stats.encodedBytes) +
             " B of PSX ADPCM (" + std::to_string(out.stats.sourceBytes) + " B of decoded PCM in)");
  }
  if (out.stats.octaveCopies > 0 || out.stats.octaveCopiesRefused > 0) {
    diagnose("pitch range: " + std::to_string(out.stats.octaveCopies) + " octave cop(ies) for " +
             std::to_string(out.stats.octaveCopySamples) + " sample(s), " +
             std::to_string(out.stats.notesReroutedToCopy) + " high note(s) re-homed; " +
             std::to_string(out.stats.notesAboveReach) + " note(s) above even the highest copy stay pinned " +
             "at the 4x register ceiling" +
             (out.stats.octaveCopiesRefused > 0
                  ? ("; " + std::to_string(out.stats.octaveCopiesRefused) +
                     " cop(ies) limited by the octave-copy/program ceiling")
                  : std::string()));
  }
  if (out.stats.loopedSamples > 0) {
    std::string line = "loops: " + std::to_string(out.stats.loopedSamples) +
                       " sample(s) looped (PSX forward loop, body length preserved)";
    if (out.stats.pingPongSamples > 0) {
      line += "; " + std::to_string(out.stats.pingPongSamples) +
              " ping-pong loop(s) approximated (mirrored forward where the body was short enough)";
    }
    if (out.stats.sustainLoopsDropped > 0) {
      line += "; " + std::to_string(out.stats.sustainLoopsDropped) +
              " sustain loop(s) dropped (the PSX has one loop; the normal loop is what sounds after key-off)";
    }
    if (out.stats.sustainLoopsAsMainLoop > 0) {
      line += "; " + std::to_string(out.stats.sustainLoopsAsMainLoop) +
              " sustain-only loop(s) used as the voice's loop";
    }
    diagnose(line);
  }
  if (out.stats.resampledSamples > 0) {
    diagnose("rate: " + std::to_string(out.stats.resampledSamples) +
             " sample(s) resampled to the storage rate (" +
             std::to_string(out.stats.rateClampedSamples) + " of them outside the trusted C5 band)");
  }
  if (!out.stats.fitsAram) {
    diagnose("ARAM: the bank's " + std::to_string(out.stats.encodedBytes) + " B at base " +
             std::to_string(options.spuBase) + " does not fit the " +
             std::to_string(options.aramBudget) + " B PS1 budget; the bytes are still built (the user's " +
             "requirement is every sample imported), so an upload would overrun");
  }
  if (out.stats.envelopeReleasesHeld > 0) {
    diagnose("envelopes: " + std::to_string(out.stats.envelopeReleasesHeld) +
             " volume envelope(s) hold after their sustain point; the bank's release is a short fade and " +
             "the importer's baked events carry the real shape");
  }
  if (out.stats.notesBelowFloor > 0) {
    diagnose("pitch floor: " + std::to_string(out.stats.notesBelowFloor) +
             " note(s) are below their sample's register floor (unity key - 72 semitones) and pin there");
  }
  if (out.stats.samplesWithoutProgram > 0) {
    diagnose("program space: " + std::to_string(out.stats.samplesWithoutProgram) +
             " sample(s) with PCM have no articulation because the 128-program space was full");
  }
  return out;
}

// ===============================================================================================================
// THE RESOLVER METHODS
// ===============================================================================================================
int ItBankResult::programFor(int instrument, int sampleNumber, int key) const noexcept {
  const int written = clampInt(key, 0, kKeyboardKeys - 1);
  const int instrumentIndex = instrument - 1;
  if (instrumentIndex >= 0 && static_cast<std::size_t>(instrumentIndex) < programByInstrumentKey.size()) {
    const int program = programByInstrumentKey[static_cast<std::size_t>(instrumentIndex)]
                                               [static_cast<std::size_t>(written)];
    if (program >= 0) return program;
    // An instrument whose map has no sample at this key falls through: the importer's separate sample column,
    // when the file carried one, is the only other thing that can select a sound.
  }
  const int sampleIndex = sampleNumber - 1;
  if (sampleIndex >= 0 && static_cast<std::size_t>(sampleIndex) < programBySampleKey.size()) {
    return programBySampleKey[static_cast<std::size_t>(sampleIndex)][static_cast<std::size_t>(written)];
  }
  // SAMPLE MODE convenience: the module has no instruments, so the cell's "instrument" column IS a sample
  // number. Only taken when the module really has no instrument tables (a caller passing a bogus instrument
  // number in instrument mode must not silently sound a sample).
  if (programByInstrumentKey.empty() && instrumentIndex >= 0 &&
      static_cast<std::size_t>(instrumentIndex) < programBySampleKey.size()) {
    return programBySampleKey[static_cast<std::size_t>(instrumentIndex)][static_cast<std::size_t>(written)];
  }
  return -1;
}

int ItBankResult::emittedKey(int instrument, int sampleNumber, int key) const noexcept {
  const int written = clampInt(key, 0, kKeyboardKeys - 1);
  const int instrumentIndex = instrument - 1;
  if (instrumentIndex >= 0 &&
      static_cast<std::size_t>(instrumentIndex) < playedNoteByInstrumentKey.size()) {
    const int played = playedNoteByInstrumentKey[static_cast<std::size_t>(instrumentIndex)]
                                                    [static_cast<std::size_t>(written)];
    if (played >= 0) return played + kItNoteModelKeyOffset;
  }
  const int sampleIndex = sampleNumber - 1;
  if (sampleIndex >= 0 && static_cast<std::size_t>(sampleIndex) < programBySampleKey.size() &&
      programBySampleKey[static_cast<std::size_t>(sampleIndex)][static_cast<std::size_t>(written)] >= 0) {
    return written + kItNoteModelKeyOffset;
  }
  if (programByInstrumentKey.empty() && instrumentIndex >= 0 &&
      static_cast<std::size_t>(instrumentIndex) < programBySampleKey.size() &&
      programBySampleKey[static_cast<std::size_t>(instrumentIndex)][static_cast<std::size_t>(written)] >= 0) {
    return written + kItNoteModelKeyOffset;
  }
  return -1;
}

std::vector<ItProgramRange> ItBankResult::programRanges(int sampleIndex) const {
  if (sampleIndex < 0 || static_cast<std::size_t>(sampleIndex) >= articulationLadders.size()) return {};
  return articulationLadders[static_cast<std::size_t>(sampleIndex)];
}

int ItBankResult::programForSample(int sampleIndex) const noexcept {
  if (sampleIndex < 0 || static_cast<std::size_t>(sampleIndex) >= articulationLadders.size()) return -1;
  const std::vector<ItProgramRange>& ladder = articulationLadders[static_cast<std::size_t>(sampleIndex)];
  return ladder.empty() ? -1 : ladder.front().program;
}

// ===============================================================================================================
// THE REPORT
// ===============================================================================================================
std::string toText(const ItBankResult& result) {
  const ItBankStats& stats = result.stats;
  std::string text;
  const auto line = [&text](const std::string& value) {
    text += value;
    text += '\n';
  };
  line("IT bank" + std::string(stats.sampleMode ? " (sample mode)" : "") + ": " +
       std::to_string(stats.samplesConverted) + "/" + std::to_string(stats.moduleSamples) +
       " sample(s) -> " + std::to_string(stats.articulations) + " articulation(s), " +
       std::to_string(stats.programs) + " program(s), " + std::to_string(stats.octaveCopies) +
       " octave cop(ies)");
  line("  bytes: " + std::to_string(stats.sourceBytes) + " decoded PCM in, " +
       std::to_string(stats.encodedBytes) + " PSX ADPCM out (" +
       std::to_string(stats.aramUsed) + " B at SPU base, " + (stats.fitsAram ? "fits" : "OVER") +
       " the ARAM budget)");
  line("  pitch: worst loop correction " + std::to_string(stats.worstLoopCents) + " cent(s); " +
       std::to_string(stats.notesReroutedToCopy) + " note(s) re-homed to copies, " +
       std::to_string(stats.notesAboveReach) + " above reach, " + std::to_string(stats.notesBelowFloor) +
       " below the register floor; highest model key sounded " + std::to_string(stats.maxModelKeyUsed));
  line("  samples: " + std::to_string(stats.samplesWithPcm) + " with PCM, " +
       std::to_string(stats.samplesWithoutPcm) + " without; " + std::to_string(stats.loopedSamples) +
       " looped, " + std::to_string(stats.pingPongSamples) + " ping-pong, " +
       std::to_string(stats.resampledSamples) + " resampled, " + std::to_string(stats.stereoMixedDown) +
       " stereo mixed down");
  line("  instruments: " + std::to_string(stats.instrumentsPresent) + " present (" +
       std::to_string(stats.instrumentsMelodic) + " melodic, " + std::to_string(stats.instrumentsDrum) +
       " drum-shaped)" +
       (stats.sampleMode ? (", " + std::to_string(stats.sampleModeInstruments) + " derived from samples")
                         : std::string()));
  line("  quality: worst SNR " + std::to_string(static_cast<int>(std::lround(stats.worstSnrDb))) +
       " dB, mean " + std::to_string(static_cast<int>(std::lround(stats.meanSnrDb))) + " dB");
  for (const std::string& diagnostic : result.diagnostics) line("  " + diagnostic);
  for (const ItSampleInfo& sample : result.samples) {
    if (!sample.hasPcm) continue;
    line("  sample " + std::to_string(sample.sampleNumber) + " program " +
         std::to_string(sample.program) + " \"" + sample.name + "\" c5=" +
         std::to_string(sample.c5Speed) + " stored=" + std::to_string(sample.storedRateHz) +
         " unity=" + std::to_string(sample.unityKey) + " fine=" +
         std::to_string(sample.fineTuneCents) + " snr=" +
         std::to_string(static_cast<int>(std::lround(sample.snrDb))) + (sample.error.empty() ? "" : " ERROR " + sample.error));
  }
  for (const ItInstrumentInfo& instrument : result.instruments) {
    if (!instrument.present) continue;
    line("  instrument " + std::to_string(instrument.instrumentNumber) + " program " +
         std::to_string(instrument.program) + " \"" + instrument.name + "\" " +
         (instrument.kind == InstrumentKind::Drum ? "drum" : "melodic") + " keys=" +
         std::to_string(instrument.mappedKeys) + " samples=" +
         std::to_string(instrument.distinctSamples) + " adsr=" + adsrFieldsText(instrument.adsrFields));
  }
  return text;
}

}  // namespace akseq::codec::it
