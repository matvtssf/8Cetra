// See the header for what this is for. The implementation is deliberately small: the measurement is the
// capture's, the refusal rules are the point.

#include "akseq/play/streamed_sample_animation.h"

#include "akseq/codec/akao/akao_seq.h"  // the model the export bake writes zone programs into
#include "akseq/codec/snes/streamed_samples_generated.h"  // the measured long loop point + reference PCM
#include "akseq/base/sha256.h"  // the payload-identity join (isStreamedNoisePayload)
#include "akseq/play/loop_alignment.h"  // RateTuningShift, rateTuningShift (the stored-rate fold)
// The FF7 model's note/tie/ladder helpers (detail::noteOpcodeFor et al.) are shared with the target
// bake so two writers of synthetic FF7-shaped events cannot diverge. The internal seam is a src-local
// header (target_bake.cpp includes it the same way).
#include "target_bake_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numeric>

namespace akseq::play {
namespace {

constexpr double kBrrRateHz = 32000.0;   // the S-DSP's sample rate
constexpr std::size_t kBrrBlockBytes = 9;
constexpr std::size_t kBrrSamplesPerBlock = 16;
constexpr std::size_t kPsxBlockBytes = 16;
// `kPsxSamplesPerBlock` (28) comes from loop_alignment.h: the same number, and one definition means the
// streamed frames and the exact-loop solver can never disagree about the block size.
constexpr double kPsxNativeRate = 44100.0;

[[nodiscard]] std::size_t positiveModulo(std::uint64_t value, std::size_t modulus) noexcept {
  if (modulus == 0) return 0;
  return static_cast<std::size_t>(value % static_cast<std::uint64_t>(modulus));
}

[[nodiscard]] std::size_t brrPayloadLength(std::span<const std::uint8_t> payload) {
  std::size_t at = 0;
  for (std::size_t block = 0; block < 0x400 && at + kBrrBlockBytes <= payload.size(); ++block) {
    const bool end = (payload[at] & 1u) != 0;
    at += kBrrBlockBytes;
    if (end) return at;
  }
  return 0;  // never terminated: not a BRR payload
}

}  // namespace

StreamedSampleAnimationResult buildStreamedSampleAnimation(
    const StreamedSampleAnimationRequest& request) {
  StreamedSampleAnimationResult result;
  const AkaoArticulation& row = request.row;
  const auto refuse = [&result](std::string why) {
    result.ok = false;
    result.error = std::move(why);
    return result;
  };
  if (request.framesBrr.size() < 2) {
    return refuse("an animation needs at least two captured states, got " +
                  std::to_string(request.framesBrr.size()));
  }
  if (request.updateHz <= 0.0 || !std::isfinite(request.updateHz)) {
    return refuse("the measured update rate is not a positive number");
  }
  if (request.sourceBrr.empty() || request.sourceBrr.size() % kBrrBlockBytes != 0) {
    return refuse("the row's source payload is not a whole number of 9-byte BRR blocks");
  }
  if (brrPayloadLength(request.sourceBrr) != request.sourceBrr.size()) {
    return refuse("the row's source payload does not terminate on an END block");
  }
  if (request.sourceBrrLoop == 0 || request.sourceBrrLoop % kBrrBlockBytes != 0 ||
      request.sourceBrrLoop >= request.sourceBrr.size()) {
    return refuse("the row's BRR loop offset is not a whole block inside the payload");
  }
  if (request.staticFrame < 0 ||
      static_cast<std::size_t>(request.staticFrame) >= request.framesBrr.size()) {
    return refuse("no captured state was identified as the snapshot's own payload (the export trade "
                  "needs that static representative frame)");
  }
  const std::size_t staticIndex = static_cast<std::size_t>(request.staticFrame);
  if (request.framesBrr[staticIndex].size() != request.sourceBrr.size() ||
      !std::equal(request.framesBrr[staticIndex].begin(), request.framesBrr[staticIndex].end(),
                  request.sourceBrr.begin())) {
    return refuse("the captured static frame is not byte-identical to the snapshot's payload, so the "
                  "bank row's sample bytes would not be the frame the animation starts from");
  }
  if (row.spuLoop < row.spuStart || (row.spuLoop - row.spuStart) % kPsxBlockBytes != 0) {
    return refuse("the row's loop address is not a whole PSX block after its start");
  }
  const std::uint32_t attackBytes = row.spuLoop - row.spuStart;
  if (request.rowPsxBytes == 0 || request.rowPsxBytes % kPsxBlockBytes != 0 ||
      request.rowPsxBytes <= attackBytes) {
    return refuse("the row's PSX byte run is not a whole number of blocks after its loop");
  }
  const std::size_t loopBlock = attackBytes / kPsxBlockBytes;
  const std::size_t totalBlocks = request.rowPsxBytes / kPsxBlockBytes;
  const std::size_t loopBlocks = totalBlocks - loopBlock;
  const std::size_t loopSamples = loopBlocks * kPsxSamplesPerBlock;
  const std::size_t sourceLoopSample =
      (static_cast<std::size_t>(request.sourceBrrLoop) / kBrrBlockBytes) * kBrrSamplesPerBlock;

  const double rowRate = row.storedRateHz > 0 ? static_cast<double>(row.storedRateHz) : 44100.0;
  std::vector<std::vector<std::uint8_t>> frames;
  frames.reserve(request.framesBrr.size());
  for (std::size_t index = 0; index < request.framesBrr.size(); ++index) {
    const std::span<const std::uint8_t> state = request.framesBrr[index];
    if (state.size() != request.sourceBrr.size()) {
      return refuse("captured state " + std::to_string(index) + " is " + std::to_string(state.size()) +
                    " bytes, the row's payload is " + std::to_string(request.sourceBrr.size()) +
                    " -- the driver's rewrite changed the payload's shape, which this animator cannot "
                    "carry block for block");
    }
    if (brrPayloadLength(state) != state.size()) {
      return refuse("captured state " + std::to_string(index) + " is not a terminated BRR payload");
    }
    const BrrStream decoded = decodeBrr(state);
    if (decoded.pcm.size() < sourceLoopSample + kBrrSamplesPerBlock) {
      return refuse("captured state " + std::to_string(index) + " decodes to too few samples for its "
                    "own loop point");
    }
    const std::span<const std::int16_t> body(decoded.pcm.data() + sourceLoopSample,
                                             decoded.pcm.size() - sourceLoopSample);
    std::vector<std::int16_t> resampled =
        resamplePcm(body, kBrrRateHz, rowRate, 0, /*looped=*/true);
    if (resampled.size() < loopSamples || resampled.size() - loopSamples > kPsxSamplesPerBlock) {
      return refuse("captured state " + std::to_string(index) + "'s loop body resamples to " +
                    std::to_string(resampled.size()) + " samples where the row's loop block run holds " +
                    std::to_string(loopSamples) + "; the frame would not land on the row's loop");
    }
    resampled.resize(loopSamples);
    const AdpcmStream encoded = encodeSpuAdpcm(resampled, 0);
    if (!encoded.looped || encoded.loopBlock != 0 || encoded.blocks.size() != loopBlocks * kPsxBlockBytes) {
      return refuse("captured state " + std::to_string(index) + " encodes to " +
                    std::to_string(encoded.blocks.size() / kPsxBlockBytes) +
                    " PSX block(s) where the row's loop run is " + std::to_string(loopBlocks));
    }
    frames.push_back(encoded.blocks);
  }

  result.sample.startAddress = row.spuStart;
  result.sample.loopAddress = row.spuLoop;
  result.sample.attackBytes = attackBytes;
  result.sample.updateHz = request.updateHz;
  result.sample.staticFrame = staticIndex;
  result.sample.frames = std::move(frames);
  result.ok = true;
  return result;
}

StreamedSampleAnimationResult buildStreamedNoiseAnimation(const StreamedNoiseRequest& request) {
  StreamedSampleAnimationResult result;
  const AkaoArticulation& row = request.row;
  const auto refuse = [&result](std::string why) {
    result.ok = false;
    result.error = std::move(why);
    return result;
  };
  if (request.frameCount < 2) return refuse("a streaming instrument needs at least two frames");
  if (!(request.updateHz > 0.0) || !std::isfinite(request.updateHz)) {
    return refuse("the update rate is not a positive number");
  }
  if (!(request.referenceRateHz > 0.0)) return refuse("the reference recording's rate is invalid");
  if (row.spuLoop < row.spuStart || (row.spuLoop - row.spuStart) % kPsxBlockBytes != 0) {
    return refuse("the row's loop address is not a whole PSX block after its start");
  }
  const std::uint32_t attackBytes = row.spuLoop - row.spuStart;
  if (request.rowPsxBytes == 0 || request.rowPsxBytes % kPsxBlockBytes != 0 ||
      request.rowPsxBytes <= attackBytes) {
    return refuse("the row's PSX byte run is not a whole number of blocks after its loop");
  }
  const std::size_t loopBlock = attackBytes / kPsxBlockBytes;
  const std::size_t totalBlocks = request.rowPsxBytes / kPsxBlockBytes;
  const std::size_t loopBlocks = totalBlocks - loopBlock;
  const std::size_t loopSamples = loopBlocks * kPsxSamplesPerBlock;
  const std::size_t need = static_cast<std::size_t>(
      std::ceil(static_cast<double>(loopSamples) * request.referenceRateHz / kPsxNativeRate));
  if (request.referencePcm.size() < need * 2u) {
    return refuse("the reference recording holds " + std::to_string(request.referencePcm.size()) +
                  " sample(s); two full cuts need " + std::to_string(need * 2u));
  }
  // ONE GAIN FOR EVERY FRAME, from the captured row's own level. The reference recording is a listening
  // reference (peak 255/32767 as embedded), so writing it raw made the instrument ~47 dB quieter than the
  // sample it replaces -- measured as Singing Mountain's noise track at rms 5.7 against 300..1000 for the
  // tonal tracks, and as Voice of Lavos losing the PMON modulation its sample-4 modulators feed.
  double gain = 1.0;
  if (request.targetRms > 0.0) {
    double referencePower = 0.0;
    for (const std::int16_t sample : request.referencePcm) {
      referencePower += static_cast<double>(sample) * sample;
    }
    const double referenceRms =
        std::sqrt(referencePower / static_cast<double>(request.referencePcm.size()));
    if (!(referenceRms > 0.0)) return refuse("the reference recording is silent, so it cannot be levelled");
    gain = request.targetRms / referenceRms;
    if (!std::isfinite(gain) || gain <= 0.0) return refuse("the level match produced a non-positive gain");
  }
  // DETERMINISTIC CUTS, NOT IN CAPTURE ORDER: a mix such as this spreads the cuts over the recording so the
  // stream does not repeat as a short cycle, while a rebuilt bank produces the same frames every time.
  std::vector<std::vector<std::uint8_t>> frames;
  frames.reserve(request.frameCount);
  const std::size_t span = request.referencePcm.size() - need;
  for (std::size_t f = 0; f < request.frameCount; ++f) {
    std::uint64_t mix = 0x9E3779B97F4A7C15ull ^ (static_cast<std::uint64_t>(f) + 1ull) * 0xBF58476D1CE4E5B9ull;
    mix ^= mix >> 30;
    mix *= 0x94D049BB133111EBull;
    mix ^= mix >> 31;
    const std::size_t offset = positiveModulo(mix, span);
    std::vector<std::int16_t> cut(request.referencePcm.begin() + static_cast<std::ptrdiff_t>(offset),
                                  request.referencePcm.begin() + static_cast<std::ptrdiff_t>(offset + need));
    if (gain != 1.0) {
      for (std::int16_t& sample : cut) {
        const double scaled = static_cast<double>(sample) * gain;
        sample = static_cast<std::int16_t>(std::clamp(scaled, -32000.0, 32000.0));
      }
    }
    if (loopSamples != need) {
      cut = resamplePcm(cut, request.referenceRateHz, kPsxNativeRate, 0, /*looped=*/false);
      if (cut.size() < loopSamples || cut.size() - loopSamples > kPsxSamplesPerBlock) {
        return refuse("a reference cut resamples to " + std::to_string(cut.size()) +
                      " sample(s) where the row's loop holds " + std::to_string(loopSamples));
      }
      cut.resize(loopSamples);
    }
    const AdpcmStream encoded = encodeSpuAdpcm(cut, 0);
    if (!encoded.looped || encoded.loopBlock != 0 ||
        encoded.blocks.size() != loopBlocks * kPsxBlockBytes) {
      return refuse("a reference cut encodes to " + std::to_string(encoded.blocks.size() / kPsxBlockBytes) +
                    " PSX block(s) where the row's loop run is " + std::to_string(loopBlocks));
    }
    frames.push_back(encoded.blocks);
  }
  result.sample.startAddress = row.spuStart;
  result.sample.loopAddress = row.spuLoop;
  result.sample.attackBytes = attackBytes;
  result.sample.updateHz = request.updateHz;
  result.sample.staticFrame = 0;  // synthesized frames; the static representative is the BANK's own sample
  result.sample.frames = std::move(frames);
  result.ok = true;
  return result;
}

std::vector<std::string> streamedSampleExportReport(const AkaoBank& bank, bool snesTarget) {
  return buildStreamedSampleExportPlan(bank, snesTarget ? StreamedSampleExportTarget::SnesDriver
                                                        : StreamedSampleExportTarget::PlayStation1)
      .report;
}

namespace {

constexpr std::size_t kPsxSampleBlockBytes = 16;     // SPU-ADPCM: 16-byte block
constexpr std::size_t kPsxSampleBlockSamples = 28;   // 28 samples per block
constexpr std::uint32_t kPs1SampleRamBytes = 512u * 1024u;  // the PS1 SPU's sample RAM
constexpr std::uint32_t kPs2SampleRamBytes = 2u * 1024u * 1024u;  // the PS2 SPU2 profile (plan 122)

// THE LEVEL THE INSTRUMENT IS KEPT AT, from a CONSTANT rather than the neighbouring bytes: the two bank
// routes lay their samples out differently, so a level measured from `articulationSampleBytes` differs
// between them (measured: the cartridge/snapshot parity check for the song that plays program 7 failed by
// the gain alone). 13,402.6 is the captured resident row's own decoded RMS, recorded by the generator
// (`streamed_samples_generated.h`: "captured row's 13,402.6"), so the reference is levelled to the sample
// it replaces on every route and the appended bytes are identical everywhere.
constexpr double kCapturedRowRms = 13402.6;

// ONE ARTICULATION'S ENCODED SAMPLE BYTES: from its start to the next articulation's start (or the
// section's end). The bank lays samples out contiguously, so there is no length field -- the same rule the
// ARAM meter and the bank splice use.
[[nodiscard]] std::span<const std::uint8_t> articulationSampleBytes(const AkaoBank& bank,
                                                                    std::size_t articulation) {
  if (articulation >= bank.articulations.size() || bank.samples.empty()) return {};
  const std::uint32_t start = bank.articulations[articulation].spuStart;
  if (start < bank.spuDest) return {};
  const std::size_t offset = start - bank.spuDest;
  if (offset >= bank.samples.size()) return {};
  std::uint32_t end = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
  for (const AkaoArticulation& other : bank.articulations) {
    if (other.spuStart > start && other.spuStart < end) end = other.spuStart;
  }
  return std::span<const std::uint8_t>(bank.samples.data() + offset, end - start);
}

[[nodiscard]] std::size_t articulationAtStart(const AkaoBank& bank, std::uint32_t startAddress) {
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    if (bank.articulations[i].spuStart == startAddress) return i;
  }
  return bank.articulations.size();
}

[[nodiscard]] double encodedRms(std::span<const std::uint8_t> blocks) {
  const std::vector<std::int16_t> pcm = decodeSpuAdpcm(blocks);
  if (pcm.empty()) return 0.0;
  double power = 0.0;
  for (const std::int16_t sample : pcm) power += static_cast<double>(sample) * sample;
  return std::sqrt(power / static_cast<double>(pcm.size()));
}

// The median absolute adjacent step of a decoded sample: the denominator of the project's loop-seam rule
// (docs/94 section 6E; a wrap step >= 4x the median is a click).
[[nodiscard]] double medianAdjacentStep(std::span<const std::int16_t> pcm) {
  if (pcm.size() < 2) return 0.0;
  std::vector<double> steps;
  steps.reserve(pcm.size() - 1);
  for (std::size_t i = 1; i < pcm.size(); ++i) {
    steps.push_back(std::fabs(static_cast<double>(pcm[i]) - static_cast<double>(pcm[i - 1])));
  }
  const auto middle = steps.begin() + static_cast<std::ptrdiff_t>(steps.size() / 2);
  std::nth_element(steps.begin(), middle, steps.end());
  return *middle;
}

// THE CAPTURE SUMMARY LINES survive unchanged in wording where they are still true. On a PlayStation
// target the trade below replaces the old "static representative" sentence, so the first line must not
// claim the exported bank carries only the snapshot's own bytes.
void appendCaptureReport(const AkaoBank& bank, bool snesTarget, std::vector<std::string>* lines) {
  if (!bank.streamedCapture.has_value()) return;
  char buf[900];
  const AkaoBank::StreamedSampleCaptureSummary& capture = *bank.streamedCapture;
  std::snprintf(buf, sizeof buf,
                "streamed-sample capture: %s -- %u played sample slot(s) measured STATIC over %u "
                "emulated frame(s) (%u state samples); the driver rewrites none of them, so %s",
                capture.title.empty() ? "this snapshot" : capture.title.c_str(), capture.playedSlots,
                capture.framesCovered, capture.samples,
                snesTarget ? "the exported snapshot carries the snapshot's own sample bytes"
                           : "those played rows stay the captured static sample; the driver-level "
                             "backup-noise trade is stated below");
  lines->emplace_back(buf);
  if (capture.residentPwmStates > 0) {
    std::snprintf(buf, sizeof buf,
                  "streamed-sample capture: the only animated ARAM payload in that snapshot is the "
                  "resident PWM pulse (slot 16, %zu captured state(s), one write per emulated frame at "
                  "%.2f Hz); it stays the PwmPulse row and is not part of the noise trade",
                  capture.residentPwmStates, capture.residentPwmHz);
    lines->emplace_back(buf);
  }
}

}  // namespace

const char* streamedSampleExportTargetName(StreamedSampleExportTarget target) noexcept {
  switch (target) {
    case StreamedSampleExportTarget::SnesDriver:
      return "SNES";
    case StreamedSampleExportTarget::PlayStation1:
      return "PlayStation 1";
    case StreamedSampleExportTarget::PlayStation2:
      return "PlayStation 2";
  }
  return "unknown";
}

StreamedSampleExportPlan buildStreamedSampleExportPlan(const AkaoBank& bank,
                                                       StreamedSampleExportTarget target) {
  StreamedSampleExportPlan plan;
  plan.target = target;
  plan.bank = bank;
  plan.cost.bankSampleBytes = plan.bank.samples.size();
  char buf[1400];

  // ---- THE SNES HALF: A DRIVER FEATURE, SO NOTHING IS ADDED AND NOTHING IS CHARGED ----------------
  if (target == StreamedSampleExportTarget::SnesDriver) {
    appendCaptureReport(bank, /*snesTarget=*/true, &plan.report);
    plan.driverFeature = !bank.streamedSamples.empty();
    if (plan.driverFeature) {
      std::snprintf(buf, sizeof buf,
                    "driver-streamed sample(s): %zu row(s) are NOT written as animation -- the backup "
                    "noise is a DRIVER FEATURE on this target: the target's own unmodified driver streams "
                    "the sample's contents through ARAM in real time and keeps the S-DSP noise clock for "
                    "SFX, so NO sample is added (0 byte(s)) and the ARAM budget is NOT charged; the base "
                    "snapshot's captured static sample stays byte for byte",
                    bank.streamedSamples.size());
      plan.report.emplace_back(buf);
    }
    plan.cost.aramBudgetBytes = 0;  // the SNES snapshot is the driver's own 64 KiB ARAM, which this adds to by 0
    plan.cost.fitsAram = true;
    return plan;
  }

  // ---- THE PLAYSTATION HALF: A REAL, LONG, LOOPING SAMPLE THAT EATS THE ARAM BUDGET -----------------
  const bool ps2 = target == StreamedSampleExportTarget::PlayStation2;
  plan.cost.aramBudgetBytes = ps2 ? kPs2SampleRamBytes : kPs1SampleRamBytes;
  appendCaptureReport(bank, /*snesTarget=*/false, &plan.report);
  if (bank.streamedSamples.empty()) {
    plan.cost.fitsAram = plan.cost.bankSampleBytes <= plan.cost.aramBudgetBytes;
    return plan;
  }

  // WHERE THE STREAMED ROWS ARE, and the level to keep. The reference is levelled to the captured row's
  // own decoded level, exactly as the Player's stream is, so making the instrument a real sample does not
  // change its loudness.
  std::size_t levelRow = bank.articulations.size();
  std::size_t matchedRows = 0;
  for (const AkaoBank::StreamedSample& stream : bank.streamedSamples) {
    if (levelRow == bank.articulations.size()) {
      const std::size_t row = articulationAtStart(bank, stream.startAddress);
      if (row < bank.articulations.size()) levelRow = row;
    }
  }
  for (const AkaoBank::StreamedSample& stream : bank.streamedSamples) {
    for (const AkaoArticulation& art : bank.articulations) {
      if (art.spuStart == stream.startAddress) ++matchedRows;
    }
  }
  if (matchedRows == 0) {
    std::snprintf(buf, sizeof buf,
                  "driver-streamed sample(s): %zu row(s) are attached, but no articulation in this bank "
                  "has their start address, so no sample was added and the ARAM budget is unchanged",
                  bank.streamedSamples.size());
    plan.report.emplace_back(buf);
    plan.cost.fitsAram = plan.cost.bankSampleBytes <= plan.cost.aramBudgetBytes;
    return plan;
  }

  // THE MEASURED LONG LOOP, from the baked table: the whole recording, trimmed to the SPU-ADPCM block
  // grid, looped at the measured point. The numbers are the generator's hard-checked constants, not a
  // guess repeated here.
  const std::size_t referenceCount = codec::snes::kStreamedNoiseReferenceCount;
  const std::size_t loopEnd = codec::snes::kStreamedNoiseLongLoopEndSample;
  const std::size_t loopStart = codec::snes::kStreamedNoiseLongLoopStartSample;
  const auto refuseAdd = [&plan, &buf](const char* why) {
    std::snprintf(buf, sizeof buf,
                  "driver-streamed sample(s): the PlayStation target could not be given the real looping "
                  "sample (%s), so the bank keeps the captured static sample and the ARAM budget is "
                  "unchanged", why);
    plan.report.emplace_back(buf);
    plan.cost.fitsAram = plan.cost.bankSampleBytes <= plan.cost.aramBudgetBytes;
    return plan;
  };
  if (referenceCount < loopEnd ||
      loopEnd != codec::snes::kStreamedNoiseLongLoopBlocks * kPsxSampleBlockSamples ||
      loopEnd % kPsxSampleBlockSamples != 0 || loopStart % kPsxSampleBlockSamples != 0 ||
      loopEnd > codec::snes::kStreamedNoiseLongLoopLengthSamples + loopStart) {
    return refuseAdd("the baked long-loop constants do not describe whole SPU-ADPCM blocks");
  }
  double gain = 1.0;
  if (levelRow < bank.articulations.size()) {
    const std::span<const std::uint8_t> rowBytes = articulationSampleBytes(bank, levelRow);
    const double targetRms = rowBytes.empty() ? 0.0 : encodedRms(rowBytes);
    double referencePower = 0.0;
    for (std::size_t i = 0; i < loopEnd; ++i) {
      const double sample = codec::snes::kStreamedNoiseReferencePcm[i];
      referencePower += sample * sample;
    }
    const double referenceRms = std::sqrt(referencePower / static_cast<double>(loopEnd));
    if (targetRms > 0.0 && referenceRms > 0.0) gain = targetRms / referenceRms;
  }
  std::vector<std::int16_t> pcm(loopEnd);
  for (std::size_t i = 0; i < loopEnd; ++i) {
    const double scaled = static_cast<double>(codec::snes::kStreamedNoiseReferencePcm[i]) * gain;
    pcm[i] = static_cast<std::int16_t>(std::clamp(scaled, -32000.0, 32000.0));
  }
  const AdpcmStream encoded = encodeSpuAdpcm(pcm, static_cast<std::int64_t>(loopStart));
  if (!encoded.looped || encoded.loopBlock != loopStart / kPsxSampleBlockSamples ||
      encoded.blocks.size() != codec::snes::kStreamedNoiseLongLoopBlocks * kPsxSampleBlockBytes) {
    return refuseAdd("the reference recording did not encode to the measured block run");
  }

  // APPEND THE SAMPLE AND REDIRECT EVERY STREAMED ROW TO IT. Nothing else in the bank moves: the old
  // captured static bytes stay where they were (an articulation outside the streamed set may share them),
  // and the new bytes are appended on a block boundary, so the ARAM charge is exactly its block run.
  const std::size_t baseOffset = plan.bank.samples.size();
  plan.bank.samples.insert(plan.bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
  plan.bank.sampleSize = static_cast<std::uint32_t>(plan.bank.samples.size());
  const std::uint32_t newStart = plan.bank.spuDest + static_cast<std::uint32_t>(baseOffset);
  const std::uint32_t newLoop = newStart + static_cast<std::uint32_t>(encoded.loopBlock) *
                                                 static_cast<std::uint32_t>(kPsxSampleBlockBytes);
  std::size_t redirected = 0;
  for (const AkaoBank::StreamedSample& stream : bank.streamedSamples) {
    for (AkaoArticulation& art : plan.bank.articulations) {
      if (art.spuStart != stream.startAddress) continue;
      art.spuStart = newStart;
      art.spuLoop = newLoop;
      art.storedRateHz = 44100;  // the reference recording is native 44.1 kHz
      // THE ROW IS NO LONGER THE CAPTURED BRR: the sample now in the bank is the reference recording, so
      // the source-image fields that named the 45-byte resident payload are cleared rather than left to
      // claim bytes this row no longer carries.
      art.sourceBrrBytes = 0;
      art.sourceBrrOffset = 0;
      art.sourceBrrLoop = 0;
      ++redirected;
    }
  }
  // The animation is REALISED as the sample now; a second plan of this plan is therefore a no-op.
  plan.bank.streamedSamples.clear();

  const std::vector<std::int16_t> decoded = decodeSpuAdpcm(encoded.blocks);
  const double medianStep = medianAdjacentStep(decoded);
  const double seamStep =
      decoded.empty() ? 0.0 : std::fabs(static_cast<double>(decoded.front()) -
                                        static_cast<double>(decoded.back()));
  const double seamResidual = medianStep > 0.0 ? seamStep / medianStep : 0.0;

  plan.cost.addedSamples = 1;
  plan.cost.addedSampleBytes = encoded.blocks.size();
  plan.cost.bankSampleBytes = plan.bank.samples.size();
  plan.cost.aramBudgetBytes = ps2 ? kPs2SampleRamBytes : kPs1SampleRamBytes;
  plan.cost.fitsAram = plan.cost.bankSampleBytes <= plan.cost.aramBudgetBytes;
  plan.cost.loopStartSample = static_cast<std::uint32_t>(loopStart);
  plan.cost.loopLengthSamples = static_cast<std::uint32_t>(loopEnd - loopStart);
  plan.cost.loopLengthSeconds = codec::snes::kStreamedNoiseLongLoopLengthSeconds;
  plan.cost.encodedSeamStepResidual = seamResidual;

  std::snprintf(buf, sizeof buf,
                "driver-streamed sample(s): no driver-side streaming exists on the %s target, so the "
                "exported bank carries the backup noise as a REAL sample -- %zu row(s) redirected to "
                "%zu byte(s) of 44.1 kHz SPU-ADPCM (%zu block(s)), loop start sample %u, loop length %u "
                "sample(s) = %.6f s, encoded seam step %.3f x the median adjacent step (a click is >= "
                "%.1f); the bank's sample bytes rise from %zu to %zu and this is charged to the ARAM "
                "budget (%zu of %zu bytes%s) -- the user's trade, and the sample the Player streams",
                streamedSampleExportTargetName(target), redirected, plan.cost.addedSampleBytes,
                encoded.blocks.size() / kPsxSampleBlockBytes, plan.cost.loopStartSample,
                plan.cost.loopLengthSamples, plan.cost.loopLengthSeconds, seamResidual,
                codec::snes::kStreamedNoiseLongLoopClickRule, bank.samples.size(),
                plan.cost.bankSampleBytes, plan.cost.bankSampleBytes, plan.cost.aramBudgetBytes,
                plan.cost.fitsAram ? "" : "; DOES NOT FIT");
  plan.report.emplace_back(buf);
  return plan;
}

// =============================================================================================
// THE REFERENCE AS ONE LONG LOOPING SAMPLE (see the header): the Playstation export's own sample,
// used for PLAYBACK, for a row whose resident loop is too short to hold a frame of audio.
// =============================================================================================
bool replaceStreamedRowWithReferenceLoop(AkaoBank& bank, std::size_t articulation, std::string* detail,
                                         int contentShiftSemitones) {
  if (articulation >= bank.articulations.size()) return false;
  const std::size_t loopStart = codec::snes::kStreamedNoiseLongLoopStartSample;
  const std::size_t loopEnd = codec::snes::kStreamedNoiseLongLoopEndSample;
  if (codec::snes::kStreamedNoiseReferenceCount < loopEnd ||
      loopEnd != codec::snes::kStreamedNoiseLongLoopBlocks * kPsxSamplesPerBlock ||
      loopEnd % kPsxSamplesPerBlock != 0 || loopStart % kPsxSamplesPerBlock != 0 ||
      loopEnd > codec::snes::kStreamedNoiseLongLoopLengthSamples + loopStart) {
    return false;
  }
  AkaoArticulation& art = bank.articulations[articulation];
  const std::uint32_t oldStart = art.spuStart;
  const std::uint32_t oldLoop = art.spuLoop;
  const std::uint32_t oldRate = art.storedRateHz;
  const std::size_t oldLoopSamples =
      oldLoop > oldStart ? static_cast<std::size_t>(oldLoop - oldStart) / kPsxBlockBytes * kPsxSamplesPerBlock : 0;
  // THE ROW'S TUNING IS FOLDED FOR ITS OLD STORED RATE, AND THE REFERENCE RECORDING IS 44.1 kHz.
  //
  // MEASURED DEFECT THIS FIXES (2026-11-11, while wiring FF5 Musica Machina's noise row to this function): the
  // row's `unityKey`/`fineTuneCents` carry the stored-rate fold the transcoder applied -- for a 56,000 Hz row
  // that is `12*log2(56000/44100)` = 4.13 semitones (unity -4, fine +13) -- and the Player's pitch law reads
  // ONLY unity/fine (`AkaoBank::pitchFor`; `storedRateHz` enters the register ceiling, not the pitch). So
  // changing `storedRateHz` to 44100 without moving the fold left the row playing **+413.58 cents sharp**,
  // and the appended bytes are byte-identical on every route, so the error was invisible to the sample-level
  // checks. The fold is undone here: unity +4 semitones, fine -13 cents for a 56,000 Hz row, zero for a row
  // already at 44.1 kHz.
  {
    const RateTuningShift oldShift = rateTuningShift(static_cast<double>(oldRate));
    art.unityKey += oldShift.semitones;
    art.fineTuneCents -= oldShift.cents;
  }
  // THE LEVEL THE INSTRUMENT IS KEPT AT is `kCapturedRowRms` (the anonymous-namespace constant above,
  // hoisted so the zone install below levels by the same law).
  double gain = 1.0;
  {
    double referencePower = 0.0;
    for (std::size_t i = 0; i < loopEnd; ++i) {
      const double value = codec::snes::kStreamedNoiseReferencePcm[i];
      referencePower += value * value;
    }
    const double referenceRms = std::sqrt(referencePower / static_cast<double>(loopEnd));
    if (referenceRms > 0.0) gain = kCapturedRowRms / referenceRms;
  }
  std::vector<std::int16_t> pcm(loopEnd);
  for (std::size_t i = 0; i < loopEnd; ++i) {
    const double scaled = static_cast<double>(codec::snes::kStreamedNoiseReferencePcm[i]) * gain;
    pcm[i] = static_cast<std::int16_t>(std::clamp(scaled, -32000.0, 32000.0));
  }
  // THE PRE-TRANSPOSE (docs/172 sections 4-5). The note register is NOT touched: the recorded content is
  // shifted up by 2^(semis/12) and the loop gets that much shorter, so a note at the row's unity key still
  // asks for register 0x1000 while the recording sits nearer its own register. Alias bound: the recording's
  // content is essentially all below 2.7 kHz and the highest note asks +2.38x, so +19 semitones puts the top
  // at 2700*3.0*2.38 = 19.3 kHz, inside the 22.05 kHz Nyquist. The result is trimmed to whole 28-sample
  // blocks so the loop start (0) and end both land on the PSX grid.
  std::size_t storedLoopSamples = loopEnd - loopStart;
  if (contentShiftSemitones != 0) {
    const double factor = std::pow(2.0, static_cast<double>(contentShiftSemitones) / 12.0);
    std::vector<std::int16_t> shifted =
        resamplePcm(pcm, kPsxNativeRate * factor, kPsxNativeRate, static_cast<std::int64_t>(loopStart), true);
    const std::size_t wholeBlocks = (shifted.size() / kPsxSamplesPerBlock) * kPsxSamplesPerBlock;
    if (wholeBlocks < kPsxSamplesPerBlock * 8) return false;
    shifted.resize(wholeBlocks);
    storedLoopSamples = wholeBlocks;
    pcm.swap(shifted);
  }
  const AdpcmStream encoded = encodeSpuAdpcm(pcm, static_cast<std::int64_t>(loopStart / kPsxSamplesPerBlock *
                                                                               kPsxSamplesPerBlock));
  if (!encoded.looped || encoded.loopBlock != loopStart / kPsxSamplesPerBlock ||
      encoded.blocks.size() != (storedLoopSamples / kPsxSamplesPerBlock) * kPsxBlockBytes) {
    return false;
  }
  const std::size_t baseOffset = bank.samples.size();
  bank.samples.insert(bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  const std::uint32_t newStart = bank.spuDest + static_cast<std::uint32_t>(baseOffset);
  const std::uint32_t newLoop = newStart + static_cast<std::uint32_t>(encoded.loopBlock) *
                                                 static_cast<std::uint32_t>(kPsxBlockBytes);
  art.spuStart = newStart;
  art.spuLoop = newLoop;
  art.storedRateHz = 44100;  // the reference recording is native 44.1 kHz (the fold above is undone first)
  // The row is no longer the captured resident BRR: clear the source-image fields that would otherwise claim
  // bytes this row does not carry.
  art.sourceBrrBytes = 0;
  art.sourceBrrOffset = 0;
  art.sourceBrrLoop = 0;
  // NO PER-FRAME ANIMATION for this row: the sample IS the streaming instrument now, so an animation would
  // put the 48-sample loop back and reintroduce the tone.
  for (auto it = bank.streamedSamples.begin(); it != bank.streamedSamples.end();) {
    if (it->startAddress == oldStart) {
      it = bank.streamedSamples.erase(it);
    } else {
      ++it;
    }
  }
  if (detail != nullptr) {
    char line[560];
    std::snprintf(line, sizeof line,
                  "the streamed-noise row is the user's reference recording as ONE looping sample: %zu "
                  "SPU-ADPCM block(s), %zu sample(s) at 44.1 kHz (%.6f s)%s, loop at sample %zu -- the resident "
                  "row's own %zu-sample loop is what made the Stream a tone at its loop frequency",
                  encoded.blocks.size() / kPsxBlockBytes, storedLoopSamples,
                  static_cast<double>(storedLoopSamples) / kPsxNativeRate,
                  contentShiftSemitones != 0
                      ? (", content pre-transposed " + std::to_string(contentShiftSemitones) +
                         " semitones so the song's low notes play it near its recorded register")
                            .c_str()
                      : "",
                  loopStart, oldLoopSamples);
    *detail = line;
  }
  return true;
}

// =============================================================================================
// THE MULTI-ZONE INSTALL (see the header): the plan's three pitch zones over the same appended
// recording, so the ARAM charge is one sample and every note from key 0 to key 127 asks a
// register within 2^(-14/12)..2^(+15/12) of its zone's unity instead of 0.06x..beyond-ceiling.
// =============================================================================================
namespace {

// THE FIRST FREE PROGRAM the FF7 driver's one-byte `0xA1` operand can name for a zone row: ABOVE every
// program the song's own map already names (never 0 or 1 -- a track that never emits a ProgramChange
// plays program 0, and a zone row must never be what that implicit default selects), below the host's
// 128-record table, and outside the CT/FF6 percussion reservation when the bank carries drum rows
// (AkaoBank::kPercussionProgramBase). -1 when the bank has no program map to extend: its exports reach
// articulations by index (the N-SPC/Suzuki bridges) and there is nothing to name with a program change.
// DETERMINISTIC ACROSS ROUTES: the .spc and ROM routes build the same song map, so both allocate the
// same numbers -- the parity the ct_snes checks pin.
std::int32_t firstFreeNoiseProgram(const AkaoBank& bank) {
  if (bank.programMap.empty()) return -1;
  int above = -1;
  for (std::size_t program = 0; program < bank.programMap.size() && program < 128; ++program) {
    if (bank.programMap[program] != -1) above = static_cast<int>(program);
  }
  for (int program = above + 1; program < 128; ++program) {
    if (program < static_cast<int>(bank.programMap.size()) &&
        bank.programMap[static_cast<std::size_t>(program)] != -1) {
      continue;
    }
    if (bank.percussionRows > 0 && program >= AkaoBank::kPercussionProgramBase &&
        program < AkaoBank::kPercussionProgramBase + 12) {
      continue;
    }
    return program;
  }
  return -1;
}

}  // namespace

bool installNoiseKeyZones(AkaoBank& bank, std::size_t articulation,
                          const NoiseZoneRecording* zones, std::size_t zoneCount,
                          int renderRowUnity, double targetRms, std::string* detail) {
  const auto refuse = [detail](const char* why) {
    if (detail != nullptr) *detail = why;
    return false;
  };
  if (articulation >= bank.articulations.size()) {
    return refuse("the streamed-noise articulation index is out of range");
  }
  if (zoneCount != 3 || zones[0].pcm == nullptr || zones[1].pcm == nullptr || zones[2].pcm == nullptr) {
    return refuse("the zone instrument needs exactly three recordings (low, mid, base)");
  }
  for (std::size_t k = 0; k < zoneCount; ++k) {
    const NoiseZoneRecording& zone = zones[k];
    if (zone.loopEnd == 0 || zone.loopEnd > zone.count || zone.loopStart >= zone.loopEnd ||
        zone.loopStart % kPsxSamplesPerBlock != 0 || zone.loopEnd % kPsxSamplesPerBlock != 0) {
      return refuse("a zone recording's loop constants are not whole 28-sample blocks inside it");
    }
  }
  if (bank.noiseSplitIndexForArticulation(articulation) >= 0) {
    if (detail != nullptr) *detail = "the streamed-noise row already carries its key zones";
    return true;  // IDEMPOTENT: the routes must be able to call this without re-appending rows.
  }
  AkaoArticulation& art = bank.articulations[articulation];
  const std::uint32_t oldStart = art.spuStart;
  const std::uint32_t oldRate = art.storedRateHz;

  // THE OLD RUN LEAVES NO ORPHAN. The row's captured sample is replaced by the appended zone
  // recording; if its old bytes just stayed where they were, every extent-based consumer after the
  // row (the next row's run, the ARAM meter, the fit's per-row slots) would read the orphan as part
  // of the PREVIOUS row -- measured: ff6_loops' solve match failed for the row before the zoned one
  // by exactly the seed's old block run. So the install erases the old run and shifts every address
  // above it down; the append below then lands the zone samples where the section now ends. Every
  // route runs this same code on the same rows, so the .spc/ROM parity holds by construction.
  {
    std::uint32_t oldEnd = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
    for (const AkaoArticulation& other : bank.articulations) {
      if (other.spuStart > oldStart && other.spuStart < oldEnd) oldEnd = other.spuStart;
    }
    if (oldEnd > oldStart) {
      const std::size_t orphanOffset = oldStart - bank.spuDest;
      const std::size_t orphanBytes = oldEnd - oldStart;
      if (orphanOffset + orphanBytes <= bank.samples.size() && orphanBytes % kPsxBlockBytes == 0) {
        bank.samples.erase(bank.samples.begin() + static_cast<std::ptrdiff_t>(orphanOffset),
                           bank.samples.begin() + static_cast<std::ptrdiff_t>(orphanOffset + orphanBytes));
        const auto shiftAddress = [orphanBytes](std::uint32_t& address) {
          address -= static_cast<std::uint32_t>(orphanBytes);
        };
        for (AkaoArticulation& other : bank.articulations) {
          if (other.spuStart > oldStart) {
            shiftAddress(other.spuStart);
            shiftAddress(other.spuLoop);
          }
        }
        for (AkaoBank::StreamedSample& stream : bank.streamedSamples) {
          if (stream.startAddress > oldStart) {
            shiftAddress(stream.startAddress);
            shiftAddress(stream.loopAddress);
          }
        }
        if (bank.pwmPulse.has_value() && bank.pwmPulse->startAddress > oldStart) {
          shiftAddress(bank.pwmPulse->startAddress);
          shiftAddress(bank.pwmPulse->loopAddress);
        }
        bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
      }
    }
  }

  // THE ROW'S STORED-RATE FOLD IS UNDONE FIRST (the measured +413.58-cent defect the single-row
  // replacement fixes): unity/fine then describe a 44.1 kHz recording, and the PITCH LAW below keys
  // off this undoed unity -- a row whose undoed unity is V plays zone k at unity
  // `V + renderKey[k] - renderRowUnity`, which lands every key K on exactly the sound the rendered
  // row made at key K (the editor audition), whatever the target row's own tuning is.
  {
    const RateTuningShift oldShift = rateTuningShift(static_cast<double>(oldRate));
    art.unityKey += oldShift.semitones;
    art.fineTuneCents -= oldShift.cents;
  }
  const int undoedUnity = art.unityKey;
  const int baseFine = art.fineTuneCents;

  // THE ZONE RUNS, one append per distinct recording. Zones that name the SAME recording (pointer,
  // count and window -- the reference-loop form's three zones all do) share ONE appended run, so that
  // form's ARAM charge stays one sample. The window is the measured loop, encoded with its loop at
  // block 0, so every row is a plain fully-looping sample (spuLoop == spuStart). The level law:
  // toward `targetRms` like the single-row replacement, CAPPED so no run clips -- the takes sit near
  // half scale, so the cap usually binds, and all three zones then share one peak-normalised level.
  std::array<std::uint32_t, 3> runStart{};
  std::size_t encodedBlocks = 0;
  for (std::size_t k = 0; k < zoneCount; ++k) {
    const NoiseZoneRecording& zone = zones[k];
    bool shared = false;
    for (std::size_t prior = 0; prior < k; ++prior) {
      if (zones[prior].pcm == zone.pcm && zones[prior].count == zone.count &&
          zones[prior].loopStart == zone.loopStart && zones[prior].loopEnd == zone.loopEnd) {
        runStart[k] = runStart[prior];
        shared = true;
        break;
      }
    }
    if (shared) continue;
    const std::size_t windowSamples = zone.loopEnd - zone.loopStart;
    double gain = 1.0;
    if (targetRms > 0.0) {
      double referencePower = 0.0;
      double peak = 0.0;
      for (std::size_t i = 0; i < windowSamples; ++i) {
        const double value = static_cast<double>(zone.pcm[zone.loopStart + i]);
        referencePower += value * value;
        peak = std::max(peak, std::fabs(value));
      }
      const double referenceRms = std::sqrt(referencePower / static_cast<double>(windowSamples));
      if (!(referenceRms > 0.0)) return refuse("a zone recording is silent, so it cannot be levelled");
      gain = targetRms / referenceRms;
      if (!std::isfinite(gain) || gain <= 0.0) {
        return refuse("a zone recording's level match produced a non-positive gain");
      }
      if (peak > 0.0 && peak * gain > 30000.0) gain = 30000.0 / peak;  // no clipped zone sample
    }
    std::vector<std::int16_t> pcm(windowSamples);
    for (std::size_t i = 0; i < windowSamples; ++i) {
      const double scaled = static_cast<double>(zone.pcm[zone.loopStart + i]) * gain;
      pcm[i] = static_cast<std::int16_t>(std::clamp(scaled, -32000.0, 32000.0));
    }
    const AdpcmStream encoded = encodeSpuAdpcm(pcm, /*loopStartSample=*/0);
    if (!encoded.looped || encoded.loopBlock != 0 ||
        encoded.blocks.size() != (windowSamples / kPsxSamplesPerBlock) * kPsxBlockBytes) {
      return refuse("a zone recording did not encode to the loop the constants name");
    }
    encodedBlocks = encoded.blocks.size();
    const std::size_t baseOffset = bank.samples.size();
    bank.samples.insert(bank.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
    bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
    runStart[k] = bank.spuDest + static_cast<std::uint32_t>(baseOffset);
  }
  const std::uint32_t newLoop = runStart[2];  // every window IS its own loop (loopBlock == 0)

  art.spuStart = runStart[2];  // the base row plays the BASE zone's recording
  art.spuLoop = newLoop;
  art.storedRateHz = 44100;    // the appended recordings are the PSX chip's own rate
  art.unityKey = std::max(undoedUnity + zones[2].renderKey - renderRowUnity, 0);
  art.sourceBrrBytes = 0;
  art.sourceBrrOffset = 0;
  art.sourceBrrLoop = 0;
  // The row's own per-frame animation is gone with the 48-sample loop it wrote into.
  for (auto it = bank.streamedSamples.begin(); it != bank.streamedSamples.end();) {
    if (it->startAddress == oldStart) {
      it = bank.streamedSamples.erase(it);
    } else {
      ++it;
    }
  }

  // THE TWO ZONE ROWS: each points at its OWN zone run, at the pitch law's unity, carrying the base
  // row's envelope fields and tuning residue and no source-image claim of their own. Appended
  // mid-then-low in both routes, which is what keeps the .spc/ROM row layouts identical.
  const chip::spu::EnvelopeRegister baseAdsr = art.adsr;
  const std::array<std::uint8_t, 8> baseAdsrFields = art.adsrFields;
  const std::string baseName =
      articulation < bank.articulationNames.size() ? bank.articulationNames[articulation] : std::string();
  const auto appendZoneRow = [&](std::size_t zoneIndex, const char* suffix) {
    AkaoArticulation zone;
    zone.spuStart = runStart[zoneIndex];
    zone.spuLoop = runStart[zoneIndex];
    zone.adsr = baseAdsr;
    zone.adsrFields = baseAdsrFields;
    zone.unityKey = std::max(undoedUnity + zones[zoneIndex].renderKey - renderRowUnity, 0);
    zone.fineTuneCents = baseFine;
    zone.sourceDirSlot = 0xFFFF;  // a zone row is not a DIR entry of any snapshot
    zone.storedRateHz = 44100;
    const std::size_t index = bank.articulations.size();
    bank.articulations.push_back(zone);
    if (!bank.articulationNames.empty()) {
      bank.articulationNames.push_back(baseName.empty() ? std::string() : baseName + suffix);
    }
    return index;
  };
  const std::size_t midIndex = appendZoneRow(1, " mid");
  const std::size_t lowIndex = appendZoneRow(0, " low");

  AkaoBank::NoiseKeySplit split;
  split.baseArticulation = static_cast<std::int32_t>(articulation);
  split.midArticulation = static_cast<std::int32_t>(midIndex);
  split.lowArticulation = static_cast<std::int32_t>(lowIndex);
  // THE PROGRAM SLOTS, so a PSX/PS2 export can name the zones with `0xA1` (the FF7 driver's record
  // table IS its multi-zone mechanism). The second allocation runs after the first is mapped, so the
  // two rows never share a program. The allocation lands ABOVE the song's own programs, which can be
  // past the map's current end -- grow it (never past the FF7 driver's 128 records) rather than index
  // out of bounds.
  const auto setProgram = [&bank](std::int32_t program, std::int32_t articulationIndex) {
    if (program < 0) return;
    if (static_cast<std::size_t>(program) >= bank.programMap.size() && bank.programMap.size() < 128) {
      bank.programMap.resize(static_cast<std::size_t>(program) + 1, -1);
    }
    if (static_cast<std::size_t>(program) < bank.programMap.size()) {
      bank.programMap[static_cast<std::size_t>(program)] = articulationIndex;
    }
  };
  split.midProgram = firstFreeNoiseProgram(bank);
  setProgram(split.midProgram, split.midArticulation);
  split.lowProgram = firstFreeNoiseProgram(bank);
  setProgram(split.lowProgram, split.lowArticulation);
  bank.noiseKeySplits.push_back(split);

  if (detail != nullptr) {
    char line[800];
    std::snprintf(line, sizeof line,
                  "the streamed-noise row is the fixture's own sound sampled at the zones' pitches "
                  "(the user's \"sample the noise sound at different pitches, no ADSR/echo/LFOs\"): "
                  "rows %zu (base, unity %d) / %zu (mid, unity %d) / %zu (low, unity %d) at %zu block(s) "
                  "per zone run, programs %d (mid) / %d (low) -- every zone plays a take recorded at its "
                  "own pitch near 1x, band-limited to the S-DSP's 16 kHz band",
                  articulation, art.unityKey, midIndex,
                  bank.articulations[midIndex].unityKey, lowIndex,
                  bank.articulations[lowIndex].unityKey, encodedBlocks / kPsxBlockBytes,
                  split.midProgram, split.lowProgram);
    *detail = line;
  }
  return true;
}

bool isStreamedNoisePayload(std::span<const std::uint8_t> payload) {
  if (payload.empty()) return false;
  const auto matches = [](const std::array<std::uint8_t, 32>& digest) {
    for (std::size_t k = 0; k < codec::snes::kStreamedNoiseInstrumentCount; ++k) {
      const codec::snes::StreamedNoiseInstrumentRow& instrument =
          codec::snes::kStreamedNoiseInstruments[k];
      if (instrument.payloadSha256 != nullptr &&
          std::memcmp(digest.data(), instrument.payloadSha256, digest.size()) == 0) {
        return true;
      }
    }
    return false;
  };
  {
    base::Sha256 hash;
    hash.update(payload);
    if (matches(hash.finish())) return true;
  }
  // THE DRIVER'S UPLOAD FORM: the silent 9-byte block the driver prepends to every record it
  // uploads (snes_auto_bank.cpp's resident-kit measurement; `107 The Battle.spc` ARAM $4848 is the
  // byte oracle). Hashed incrementally so a big payload is never copied.
  base::Sha256 hash;
  const std::array<std::uint8_t, 9> uploadPrefix = {0x02u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
  hash.update(uploadPrefix);
  hash.update(payload);
  return matches(hash.finish());
}

bool installNoiseKeyZonesReferenceLoop(AkaoBank& bank, std::size_t articulation, std::string* detail) {
  const std::size_t loopStart = codec::snes::kStreamedNoiseLongLoopStartSample;
  const std::size_t loopEnd = codec::snes::kStreamedNoiseLongLoopEndSample;
  if (codec::snes::kStreamedNoiseReferenceCount < loopEnd) return false;
  if (articulation >= bank.articulations.size()) return false;
  // THE DELTA FORM: renderRowUnity 0 makes the unity law `undoed + renderKey`, so the render keys
  // carry the 18/36 deltas directly and all three zones name the SAME recording -- one shared run,
  // the shape the CT SRCN-7 route has always had.
  const RateTuningShift shift = rateTuningShift(bank.articulations[articulation].storedRateHz);
  const int undoed = bank.articulations[articulation].unityKey + shift.semitones;
  const NoiseZoneRecording zones[3] = {
      {codec::snes::kStreamedNoiseReferencePcm, codec::snes::kStreamedNoiseReferenceCount, loopStart,
       loopEnd, undoed - 36},
      {codec::snes::kStreamedNoiseReferencePcm, codec::snes::kStreamedNoiseReferenceCount, loopStart,
       loopEnd, undoed - 18},
      {codec::snes::kStreamedNoiseReferencePcm, codec::snes::kStreamedNoiseReferenceCount, loopStart,
       loopEnd, undoed},
  };
  return installNoiseKeyZones(bank, articulation, zones, 3, /*renderRowUnity=*/0, kCapturedRowRms,
                              detail);
}

bool installFf5NoiseKeyZones(AkaoBank& bank, std::size_t articulation, std::string* detail) {
  if (codec::snes::kStreamedNoiseZoneCount != 3) return false;
  const NoiseZoneRecording zones[3] = {
      {codec::snes::kStreamedNoiseZonePcm0, codec::snes::kStreamedNoiseZonePcmCount0,
       codec::snes::kStreamedNoiseZoneLoopStart0, codec::snes::kStreamedNoiseZoneLoopEnd0,
       codec::snes::kStreamedNoiseZoneRenderKeys[0]},
      {codec::snes::kStreamedNoiseZonePcm1, codec::snes::kStreamedNoiseZonePcmCount1,
       codec::snes::kStreamedNoiseZoneLoopStart1, codec::snes::kStreamedNoiseZoneLoopEnd1,
       codec::snes::kStreamedNoiseZoneRenderKeys[1]},
      {codec::snes::kStreamedNoiseZonePcm2, codec::snes::kStreamedNoiseZonePcmCount2,
       codec::snes::kStreamedNoiseZoneLoopStart2, codec::snes::kStreamedNoiseZoneLoopEnd2,
       codec::snes::kStreamedNoiseZoneRenderKeys[2]},
  };
  return installNoiseKeyZones(bank, articulation, zones, 3,
                              codec::snes::kStreamedNoiseZoneRenderRowUnity,
                              bankRowDecodedRms(bank, articulation), detail);
}

double bankRowDecodedRms(const AkaoBank& bank, std::size_t articulation) {
  // The extent rule is the one `articulationSampleBytes` (above) and the ARAM meter use: an
  // articulation's bytes run to the next distinct start in its own section, so a shared sample (the
  // zone rows share their base row's bytes) is measured once.
  if (articulation >= bank.articulations.size() || bank.samples.empty()) return 0.0;
  const std::uint32_t start = bank.articulations[articulation].spuStart;
  if (start < bank.spuDest) return 0.0;
  const std::size_t offset = start - bank.spuDest;
  if (offset >= bank.samples.size()) return 0.0;
  std::uint32_t end = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
  for (const AkaoArticulation& other : bank.articulations) {
    if (other.spuStart > start && other.spuStart < end) end = other.spuStart;
  }
  const std::span<const std::uint8_t> bytes(bank.samples.data() + offset, end - start);
  if (bytes.empty() || bytes.size() % kPsxBlockBytes != 0) return 0.0;
  const std::vector<std::int16_t> pcm = decodeSpuAdpcm(bytes);
  if (pcm.empty()) return 0.0;
  double power = 0.0;
  for (const std::int16_t sample : pcm) power += static_cast<double>(sample) * sample;
  return std::sqrt(power / static_cast<double>(pcm.size()));
}

void finishNoiseKeyZonePrograms(AkaoBank& bank) {
  // firstFreeNoiseProgram is file-local above; this is the only place outside the install that needs
  // it, and the allocation law must stay the one the .spc route ran at its own install time.
  const auto allocate = [&bank]() -> std::int32_t {
    if (bank.programMap.empty()) return -1;
    int above = -1;
    for (std::size_t program = 0; program < bank.programMap.size() && program < 128; ++program) {
      if (bank.programMap[program] != -1) above = static_cast<int>(program);
    }
    for (int program = above + 1; program < 128; ++program) {
      if (program < static_cast<int>(bank.programMap.size()) &&
          bank.programMap[static_cast<std::size_t>(program)] != -1) {
        continue;
      }
      if (bank.percussionRows > 0 && program >= AkaoBank::kPercussionProgramBase &&
          program < AkaoBank::kPercussionProgramBase + 12) {
        continue;
      }
      return program;
    }
    return -1;
  };
  for (AkaoBank::NoiseKeySplit& split : bank.noiseKeySplits) {
    if (split.midProgram < 0 && split.midArticulation >= 0) {
      split.midProgram = allocate();
      if (split.midProgram >= 0) {
        if (static_cast<std::size_t>(split.midProgram) >= bank.programMap.size() &&
            bank.programMap.size() < 128) {
          bank.programMap.resize(static_cast<std::size_t>(split.midProgram) + 1, -1);
        }
        if (static_cast<std::size_t>(split.midProgram) < bank.programMap.size()) {
          bank.programMap[static_cast<std::size_t>(split.midProgram)] = split.midArticulation;
        }
      }
    }
    if (split.lowProgram < 0 && split.lowArticulation >= 0) {
      split.lowProgram = allocate();
      if (split.lowProgram >= 0) {
        if (static_cast<std::size_t>(split.lowProgram) >= bank.programMap.size() &&
            bank.programMap.size() < 128) {
          bank.programMap.resize(static_cast<std::size_t>(split.lowProgram) + 1, -1);
        }
        if (static_cast<std::size_t>(split.lowProgram) < bank.programMap.size()) {
          bank.programMap[static_cast<std::size_t>(split.lowProgram)] = split.lowArticulation;
        }
      }
    }
  }
}

// =============================================================================================
// THE EXPORT HALF (see the header): zone `0xA1` ProgramChanges and boundary-split slides.
// =============================================================================================
codec::akao::Sequence bakeNoiseKeyZonesIntoSequence(const codec::akao::Sequence& sequence,
                                                    const AkaoBank& bank,
                                                    std::vector<std::string>* report) {
  codec::akao::Sequence baked = sequence;
  if (bank.noiseKeySplits.empty()) return baked;

  int notesRepointed = 0;
  int slidesSplit = 0;
  int slidesUntouched = 0;
  int zoneProgramChanges = 0;
  int notesWithoutProgram = 0;

  // The length index a delta-time value carries (the same search the slur rule runs).
  const auto lengthIndexFor = [](int ticks) {
    const std::span<const std::uint16_t> table = codec::akao::deltaTimeTable();
    for (std::size_t i = 0; i < table.size(); ++i) {
      if (static_cast<int>(table[i]) == ticks) return static_cast<int>(i);
    }
    return -1;
  };

  for (codec::akao::Track& track : baked.tracks) {
    int namedProgram = 0;  // the program in force for the next note after the rewrites so far
    std::vector<codec::akao::Event> rewritten;
    rewritten.reserve(track.events.size() + 8);
    std::vector<codec::akao::Event> events = std::move(track.events);
    // THE BRANCH-TARGET MAP, the same shape the encoder's own octave insertions keep: an inserted
    // event shifts every later event's index, and Loop/Jump destinations are event indexes.
    std::vector<std::uint32_t> oldToNew(events.size() + 1, 0);

    std::size_t i = 0;
    while (i < events.size()) {
      oldToNew[i] = static_cast<std::uint32_t>(rewritten.size());
      codec::akao::Event event = std::move(events[i]);
      const std::size_t noteIndex = i;
      ++i;
      if (event.opcode == 0xA1 && event.category == codec::akao::Category::Control) {
        namedProgram = event.operandBytes > 0 ? static_cast<int>(event.raw[0]) : event.operand;
        rewritten.push_back(std::move(event));
        continue;
      }
      if (event.category != codec::akao::Category::Note) {
        rewritten.push_back(std::move(event));
        continue;
      }

      // THE 0xA4 SLIDE ARMS that follow this note (they shape ITS pitch) are consumed with it.
      std::size_t j = i;
      std::vector<codec::akao::Event> slides;
      int totalSlide = 0;
      int rampTicks = 0;
      while (j < events.size() && events[j].opcode == 0xA4) {
        totalSlide += events[j].signedOperand;
        rampTicks += events[j].operand > 0 ? events[j].operand : 0;
        slides.push_back(std::move(events[j]));
        ++j;
      }

      const std::size_t art = bank.articulationForProgram(namedProgram);
      const int splitIndex = bank.noiseSplitIndexForArticulation(art);
      if (splitIndex < 0) {
        rewritten.push_back(std::move(event));
        for (auto& slide : slides) rewritten.push_back(std::move(slide));
        i = j;
        continue;
      }
      const AkaoBank::NoiseKeySplit& split = bank.noiseKeySplits[static_cast<std::size_t>(splitIndex)];
      const int startZone = AkaoBank::noiseZoneForNote(split, event.key);
      const int endZone = AkaoBank::noiseZoneForNote(split, event.key + totalSlide);

      if (startZone == endZone) {
        // ONE ZONE: make sure the program in force names it, then keep the note and its slides.
        const std::size_t desiredArt = bank.noiseZoneArticulation(split, startZone);
        const int desiredProgram = detail::programForArticulation(bank, desiredArt);
        if (desiredProgram >= 0 && desiredProgram != namedProgram) {
          codec::akao::Event change;
          change.opcode = 0xA1;
          change.category = codec::akao::Category::Control;
          change.mnemonic = "ProgramChange";
          change.tick = event.tick;
          change.operandBytes = 1;
          change.raw[0] = static_cast<std::uint8_t>(desiredProgram);
          change.operand = desiredProgram;
          rewritten.push_back(change);
          namedProgram = desiredProgram;
          ++zoneProgramChanges;
          ++notesRepointed;
        } else if (desiredProgram < 0 && desiredArt != art) {
          ++notesWithoutProgram;
        }
        rewritten.push_back(std::move(event));
        for (auto& slide : slides) rewritten.push_back(std::move(slide));
        i = j;
        continue;
      }

      // A CROSSING SLIDE: the plan's split into slurred sub-notes at the zone boundaries. A program
      // change cannot retune a SOUNDING voice on the real driver (it loads the next key-on), so the
      // boundary crossings have to be re-attacks -- which for noise is no attack at all.
      const bool zonesNameable =
          detail::programForArticulation(bank, bank.noiseZoneArticulation(split, 0)) >= 0 &&
          detail::programForArticulation(bank, bank.noiseZoneArticulation(split, 1)) >= 0 &&
          detail::programForArticulation(bank, bank.noiseZoneArticulation(split, 2)) >= 0;
      if (!zonesNameable || event.deltaTime < 24 || rampTicks <= 0) {
        ++slidesUntouched;
        rewritten.push_back(std::move(event));
        for (auto& slide : slides) rewritten.push_back(std::move(slide));
        i = j;
        continue;
      }

      // THE SEGMENTS: from the note's key to the slide target, cut at the fixed boundaries.
      std::vector<std::pair<int, int>> segments;  // (start key, end key)
      {
        int cursor = event.key;
        const int target = event.key + totalSlide;
        if (target < cursor) {
          while (cursor > target) {
            const int bound = cursor > 64 ? 65 : (cursor > 44 ? 45 : target);
            const int end = std::max(bound, target);
            segments.emplace_back(cursor, end);
            cursor = end - 1;
          }
        } else {
          while (cursor < target) {
            const int bound = cursor < 45 ? 45 : (cursor < 65 ? 65 : target);
            const int end = std::min(bound, target);
            segments.emplace_back(cursor, end);
            cursor = end + 1;
          }
        }
      }

      // THE TICKS, evenly and LEGALLY: every segment's span is a decomposition into the FF7 delta-time
      // ladder, and the parts sum to the note's own deltaTime, so the timeline is unchanged. The
      // deltaTime >= 24 gate above keeps every share out of the ladder's 1/2/5 gaps.
      const std::uint32_t splitStart = static_cast<std::uint32_t>(rewritten.size());
      int remaining = event.deltaTime;
      int rampLeft = rampTicks;
      int tick = event.tick;
      for (std::size_t k = 0; k < segments.size(); ++k) {
        const auto& segment = segments[k];
        const bool last = k + 1 == segments.size();
        std::vector<int> parts;
        if (last) {
          if (!detail::decomposeFf7Lengths(remaining, &parts)) parts = {remaining};
        } else {
          const int share = std::max(remaining / static_cast<int>(segments.size() - k), 3);
          const int take = std::min(remaining, share);
          if (!detail::decomposeFf7Lengths(take, &parts)) parts = {take};
          for (const int part : parts) remaining -= part;
          if (parts.empty()) parts = {0};
        }
        const int spanTicks =
            std::accumulate(parts.begin(), parts.end(), 0);
        // THE ZONE PROGRAM for this segment's row.
        const std::size_t zoneArt = bank.noiseZoneArticulation(split, AkaoBank::noiseZoneForNote(
                                                                              split, segment.first));
        const int zoneProgram = detail::programForArticulation(bank, zoneArt);
        if (zoneProgram >= 0 && zoneProgram != namedProgram) {
          codec::akao::Event change;
          change.opcode = 0xA1;
          change.category = codec::akao::Category::Control;
          change.mnemonic = "ProgramChange";
          change.tick = tick;
          change.operandBytes = 1;
          change.raw[0] = static_cast<std::uint8_t>(zoneProgram);
          change.operand = zoneProgram;
          rewritten.push_back(change);
          namedProgram = zoneProgram;
          ++zoneProgramChanges;
        }
        // THE SEGMENT'S RAMP: its share of the slide's own ramp, gliding to the next segment's key
        // (the last segment's ramp is the glide to the slide's final target).
        if (rampLeft > 0) {
          const int ramp = std::clamp(spanTicks > 0 ? std::max(1, rampLeft * spanTicks / std::max(event.deltaTime, 1)) : 1,
                                      1, 255);
          codec::akao::Event slide;
          slide.opcode = 0xA4;
          slide.category = codec::akao::Category::Control;
          slide.mnemonic = "PitchSlide";
          slide.tick = tick;
          slide.operandBytes = 2;
          slide.raw[0] = static_cast<std::uint8_t>(ramp);
          slide.raw[1] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
              std::clamp(segment.second - segment.first, -128, 127)));
          slide.operand = ramp;
          slide.signedOperand = std::clamp(segment.second - segment.first, -128, 127);
          rewritten.push_back(std::move(slide));
          rampLeft -= ramp;
        }
        // THE SEGMENT'S NOTE AND TIES: the first part attacks on the zone row, the rest hold it.
        int partTick = tick;
        for (std::size_t p = 0; p < parts.size(); ++p) {
          const int part = parts[p];
          const int index = lengthIndexFor(part);
          if (p == 0) {
            codec::akao::Event note = event;
            note.opcode = index >= 0 ? detail::noteOpcodeFor(segment.first, index)
                                     : detail::noteOpcodeFor(segment.first, event.opcode % 11);
            note.key = segment.first;
            note.tick = partTick;
            note.deltaTime = part;
            note.duration = std::max(part - 2, 0);
            rewritten.push_back(std::move(note));
          } else {
            codec::akao::Event tie;
            tie.opcode = static_cast<std::uint8_t>(12 * 11 + (index >= 0 ? index : 0));
            tie.category = codec::akao::Category::Tie;
            tie.mnemonic = "Tie";
            tie.tick = partTick;
            tie.deltaTime = part;
            tie.duration = std::max(part - 2, 0);
            tie.key = -1;
            rewritten.push_back(std::move(tie));
          }
          partTick += part;
        }
        tick += spanTicks;
      }
      // Everything this split replaced maps to where the split's first event landed: the note and the
      // slides it consumed (a branch target naming one of them names the split's own first event).
      for (std::size_t back = noteIndex; back < j; ++back) oldToNew[back] = splitStart;
      ++slidesSplit;
      i = j;
    }
    oldToNew[events.size()] = static_cast<std::uint32_t>(rewritten.size());
    const auto remap = [&oldToNew, &rewritten](std::uint32_t index) {
      return index < oldToNew.size() ? oldToNew[index]
                                     : static_cast<std::uint32_t>(rewritten.size());
    };
    track.loopPoint = remap(track.loopPoint);
    track.loopEnd = remap(track.loopEnd);
    for (codec::akao::Event& e : rewritten) {
      if (e.category == codec::akao::Category::Loop || e.category == codec::akao::Category::Jump) {
        e.target = remap(e.target);
      }
    }
    track.events = std::move(rewritten);
  }

  if (report != nullptr && (notesRepointed > 0 || slidesSplit > 0 || slidesUntouched > 0 ||
                            notesWithoutProgram > 0)) {
    char line[560];
    std::snprintf(line, sizeof line,
                  "noise key zones: %d note(s) re-pointed with %d zone ProgramChange(s); %d crossing "
                  "slide(s) split at the zone boundaries; %d crossing slide(s) left on their base zone "
                  "(too short to split, or a zone row has no program); %d note(s) had no program that "
                  "names their zone row",
                  notesRepointed, zoneProgramChanges, slidesSplit, slidesUntouched,
                  notesWithoutProgram);
    report->emplace_back(line);
  }
  return baked;
}

}  // namespace akseq::play
