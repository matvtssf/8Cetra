#include "akseq/codec/genesis/fm_bake.h"

#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {

base::Result<FmBakeResult> bakeFmPatchToSample(const config::FmPatch& patch,
                                               const FmBakeOptions& options) {
  FmBakeResult result;
  if (options.sampleRate < 8000 || options.sampleRate > 192000) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "FM bake: sample rate must be between 8000 and 192000 Hz"}};
  }
  if (!(options.holdSeconds > 0.01) || !(options.tailSeconds >= 0.0)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue,
                      "FM bake: holdSeconds must be positive and tailSeconds non-negative"}};
  }
  const int key = std::clamp(options.key, 0, 127);
  const int oversample = std::clamp(options.oversample, 1, 4);
  const double secondsPerTick = 60.0 / (120.0 * 48.0);  // 48 PPQN at 120 BPM
  const std::int32_t holdTicks = std::max<std::int32_t>(
      1, static_cast<std::int32_t>(std::llround(options.holdSeconds / secondsPerTick)));
  const std::int32_t tailTicks = std::max<std::int32_t>(
      0, static_cast<std::int32_t>(std::llround(options.tailSeconds / secondsPerTick)));
  const std::int32_t totalTicks = holdTicks + tailTicks;

  play::HubSchedule plan;
  plan.sourceDriver = "genesis";
  plan.ticksPerQuarter = 48;
  plan.lengthTicks = totalTicks;
  plan.tempoMap.push_back({.tick = 0, .bpm = 120.0});
  play::ScheduleTrack track;
  track.id = 1;
  track.name = "FM bake";
  play::ScheduleNote note;
  note.track = 1;
  note.startTick = 0;
  note.durationTicks = holdTicks;
  note.pitch = static_cast<double>(key);
  note.velocity = 1.0;
  note.program = 0;
  track.notes.push_back(note);
  plan.tracks.push_back(track);

  play::AkaoBank bank;
  play::AkaoArticulation articulation;
  articulation.unityKey = key;
  articulation.storedRateHz = options.sampleRate;
  articulation.sourceDirSlot = 0xFFFF;
  bank.articulations.push_back(articulation);
  bank.articulationNames = {"FM baked"};
  bank.articulationSources = {"YM2612 FM patch bake"};
  bank.programMap = {0};
  config::GenesisPatch voice;
  voice.kind = config::GenesisVoiceKind::Fm;
  voice.hasFm = true;
  voice.fm = patch;
  voice.sourceChannel = 0;
  bank.genesisPatches.push_back(voice);

  play::GenesisRendererConfig config;
  config.sampleRate = options.sampleRate;
  config.oversample = oversample;
  config.targetDriver = "genesis";
  play::GenesisRenderer renderer(config, bank);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) {
    return {.value = {},
            .error = {base::Code::UnsupportedValue, "FM bake: renderer refused the plan: " + error}};
  }
  const std::uint64_t frames = static_cast<std::uint64_t>(
      std::max<long long>(1, std::llround((static_cast<double>(totalTicks) * secondsPerTick) *
                                         static_cast<double>(options.sampleRate))));
  std::vector<float> left(2048);
  std::vector<float> right(2048);
  result.pcm.reserve(static_cast<std::size_t>(frames));
  std::uint64_t at = 0;
  while (at < frames) {
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(left.size(), frames - at));
    renderer.render(left.data(), right.data(), n);
    for (std::size_t i = 0; i < n; ++i) {
      const double mono = 0.5 * (static_cast<double>(left[i]) + static_cast<double>(right[i]));
      result.peak = std::max(result.peak, std::abs(mono));
      result.pcm.push_back(static_cast<std::int16_t>(std::clamp<long long>(
          std::llround(mono * 32767.0), -32768, 32767)));
    }
    at += n;
  }
  result.sampleRate = options.sampleRate;
  result.rootKey = key;
  if (options.suggestLoop) {
    const double loopEndSeconds =
        options.loopEndSeconds > 0.0 ? options.loopEndSeconds : std::max(0.0, options.holdSeconds - 0.1);
    const double startSeconds = std::clamp(options.loopStartSeconds, 0.0, loopEndSeconds);
    const auto start = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(result.pcm.size(), static_cast<std::uint64_t>(
                                                           std::llround(startSeconds * options.sampleRate))));
    const auto end = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(result.pcm.size(), static_cast<std::uint64_t>(
                                                           std::llround(loopEndSeconds * options.sampleRate))));
    result.loopStart = start;
    result.loopEnd = end;
    result.looped = end > start + 16;
  }
  return {.value = std::move(result), .error = {}};
}

base::Result<GenesisBankBakeResult> bakeGenesisBankForSampledTarget(
    const play::AkaoBank& source, const GenesisBankBakeOptions& options) {
  GenesisBankBakeResult result;
  result.bank = source;
  if (result.bank.sourcePcm.size() < result.bank.articulations.size()) {
    result.bank.sourcePcm.resize(result.bank.articulations.size());
  }
  const std::size_t rows = std::min(result.bank.articulations.size(),
                                    result.bank.genesisPatches.size());
  for (std::size_t i = 0; i < rows; ++i) {
    const config::GenesisPatch& voice = result.bank.genesisPatches[i];
    if (voice.kind != config::GenesisVoiceKind::Fm || !voice.hasFm) continue;
    if (i < result.bank.sourcePcm.size() && !result.bank.sourcePcm[i].pcm.empty()) {
      ++result.alreadySampledRows;
      continue;
    }
    FmBakeOptions bakeOptions;
    bakeOptions.sampleRate = options.sampleRate;
    bakeOptions.oversample = options.oversample;
    bakeOptions.holdSeconds = options.holdSeconds;
    bakeOptions.tailSeconds = options.tailSeconds;
    bakeOptions.suggestLoop = true;
    const int unity = result.bank.articulations[i].unityKey;
    bakeOptions.key = unity >= 0 && unity <= 127 ? unity : 60;
    auto baked = bakeFmPatchToSample(voice.fm, bakeOptions);
    if (!baked.ok()) {
      ++result.skippedFmRows;
      result.report.push_back("FM bank bake: row " + std::to_string(i) + " skipped (" +
                              baked.error.detail + ")");
      continue;
    }
    play::AkaoBank::SourcePcm sourcePcm;
    sourcePcm.pcm = std::move(baked.value.pcm);
    sourcePcm.sampleRate = baked.value.sampleRate;
    sourcePcm.rootKey = baked.value.rootKey;
    sourcePcm.looped = baked.value.looped;
    sourcePcm.loopStart = baked.value.loopStart;
    sourcePcm.loopEnd = baked.value.loopEnd;
    result.bank.sourcePcm[i] = std::move(sourcePcm);
    result.bank.genesisPatches[i].kind = config::GenesisVoiceKind::Dac;
    result.bank.genesisPatches[i].hasFm = false;
    result.bank.genesisPatches[i].fm = {};
    result.bank.genesisPatches[i].sourceChannel = -1;
    ++result.bakedFmRows;
  }
  result.report.push_back("FM bank bake: " + std::to_string(result.bakedFmRows) +
                          " FM row(s) rendered to PCM for a sampled target" +
                          (result.skippedFmRows != 0
                               ? ", " + std::to_string(result.skippedFmRows) + " failed"
                               : std::string()));
  return {.value = std::move(result), .error = {}};
}

}  // namespace akseq::codec::genesis
