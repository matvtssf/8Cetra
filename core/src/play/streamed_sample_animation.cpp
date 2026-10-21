// See the header for what this is for. The implementation is deliberately small: the measurement is the
// capture's, the refusal rules are the point.

#include "akseq/play/streamed_sample_animation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace akseq::play {
namespace {

constexpr double kBrrRateHz = 32000.0;   // the S-DSP's sample rate
constexpr std::size_t kBrrBlockBytes = 9;
constexpr std::size_t kBrrSamplesPerBlock = 16;
constexpr std::size_t kPsxBlockBytes = 16;
constexpr std::size_t kPsxSamplesPerBlock = 28;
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

std::vector<std::string> streamedSampleExportReport(const AkaoBank& bank, bool snesTarget) {  std::vector<std::string> lines;
  char buf[900];
  if (bank.streamedCapture.has_value()) {
    const AkaoBank::StreamedSampleCaptureSummary& capture = *bank.streamedCapture;
    std::snprintf(buf, sizeof buf,
                  "streamed-sample capture: %s -- %u played sample slot(s) measured STATIC over %u "
                  "emulated frame(s) (%u state samples); the driver rewrites none of them, so the %s "
                  "carries the snapshot's own sample bytes",
                  capture.title.empty() ? "this snapshot" : capture.title.c_str(), capture.playedSlots,
                  capture.framesCovered, capture.samples, snesTarget ? "exported snapshot" : "exported bank");
    lines.emplace_back(buf);
    if (capture.residentPwmStates > 0) {
      std::snprintf(buf, sizeof buf,
                    "streamed-sample capture: the only animated ARAM payload in that snapshot is the "
                    "resident PWM pulse (slot 16, %zu captured state(s), one write per emulated frame at "
                    "%.2f Hz); it stays the PwmPulse row and is not part of the noise trade",
                    capture.residentPwmStates, capture.residentPwmHz);
      lines.emplace_back(buf);
    }
  }
  if (!bank.streamedSamples.empty()) {
    if (snesTarget) {
      std::snprintf(buf, sizeof buf,
                    "driver-streamed sample(s): %zu row(s) are NOT written as animation -- the target's "
                    "unmodified driver performs the real-time rewrite itself and the base snapshot's "
                    "sample bytes stay, which is the user's trade",
                    bank.streamedSamples.size());
    } else {
      std::snprintf(buf, sizeof buf,
                    "driver-streamed sample(s): %zu row(s) are written as their STATIC representative "
                    "frame (the bank's own sample bytes); the PlayStation has no in-sample animator, "
                    "which is the user's trade",
                    bank.streamedSamples.size());
    }
    lines.emplace_back(buf);
  }
  return lines;
}

}  // namespace akseq::play
