#include "akseq/codec/genesis/fm_bake.h"

#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace akseq::codec::genesis {

namespace {

// The PSX bank's own pitch law: a sample stored at `effRateHz` plays at its natural pitch when the key is
// `baseUnity`, but the SPU's register unity is 44100 Hz. Split the correction into the integer unity key and
// the residual cents (the same construction the GC->PSX baker uses).
void splitUnityAndCents(int baseUnity, double referenceRateHz, double effRateHz, int& unityOut,
                        int& centsOut) {
  const double safeRef = referenceRateHz > 0.0 ? referenceRateHz : 44100.0;
  const double safeEff = effRateHz > 0.0 ? effRateHz : safeRef;
  const double unityFull = static_cast<double>(baseUnity) + 12.0 * std::log2(safeRef / safeEff);
  int unityInt = static_cast<int>(std::lround(unityFull));
  int fineCents = static_cast<int>(std::lround((static_cast<double>(unityInt) - unityFull) * 100.0));
  while (fineCents > 50) {
    --unityInt;
    fineCents -= 100;
  }
  while (fineCents < -50) {
    ++unityInt;
    fineCents += 100;
  }
  unityOut = std::clamp(unityInt, 0, 127);
  centsOut = fineCents;
}

}  // namespace

bool hasUnbakedGenesisFm(const play::AkaoBank& bank) noexcept {
  for (const auto& voice : bank.genesisPatches) {
    if (voice.kind == config::GenesisVoiceKind::Fm && voice.hasFm) return true;
  }
  return false;
}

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

  // A SAMPLED TARGET DOES NOT READ `sourcePcm` ONLY. The PS1-family writers (the FF7 host splice, the
  // FF8/FF9 collection encoders) and the PS1 -> SNES BRR transcoder read the bank's SPU-ADPCM sample section
  // and articulation addresses; a bank carrying only `sourcePcm` makes `compactBankForExport` refuse
  // ("the converted bank cannot be compacted to N program record(s)") and every PSF/SPC target fall back or
  // go silent. Materialize the same source-domain PCM into that section now: resample each row to 44.1 kHz
  // (block-aligning loops with the shared hardware aligner so a looped row keeps its frequency), encode with
  // the shared SPU encoder, and fold the stored rate into the articulation's key/cents.
  if (result.bank.samples.empty()) {
    constexpr std::uint32_t kSpuDest = 0x1010;
    result.bank.spuDest = kSpuDest;
    result.bank.samples.clear();
    result.bank.collections.clear();
    int encodedRows = 0;
    int silentRows = 0;
    const std::size_t pcmRows = std::min(result.bank.articulations.size(),
                                         result.bank.sourcePcm.size());
    for (std::size_t i = 0; i < pcmRows; ++i) {
      play::AkaoArticulation& art = result.bank.articulations[i];
      play::AkaoBank::SourcePcm& row = result.bank.sourcePcm[i];
      std::vector<std::int16_t> pcm;
      std::size_t loopStart = 0;
      bool looped = false;
      double sourceRate = row.sampleRate > 0
                              ? static_cast<double>(row.sampleRate)
                              : (art.storedRateHz > 0 ? static_cast<double>(art.storedRateHz) : 44100.0);
      double encodedRate = 44100.0;
      int baseUnity = row.rootKey >= 0 ? row.rootKey : art.unityKey;
      if (!row.pcm.empty()) {
        const bool wantsLoop = row.looped && row.loopEnd > row.loopStart + 1;
        if (wantsLoop) {
          std::size_t end = row.pcm.size();
          if (row.loopEnd > 0) end = std::min<std::size_t>(end, row.loopEnd);
          loopStart = std::min<std::size_t>(row.loopStart, end > 0 ? end - 1 : 0);
          pcm.assign(row.pcm.begin(), row.pcm.begin() + static_cast<std::ptrdiff_t>(end));
          play::HardwareLoopAlignOptions alignOptions;
          alignOptions.sourceRate = sourceRate;
          alignOptions.preferredRate = 44100.0;
          alignOptions.blockSamples = play::kPsxSamplesPerBlock;
          alignOptions.maxCopies = 8;
          const play::HardwareLoopAlignResult aligned =
              play::alignLoopedPcmForHardwareBlock(pcm, loopStart, alignOptions);
          if (!aligned.pcm.empty()) {
            pcm = aligned.pcm;
            loopStart = aligned.loopStart;
            encodedRate = aligned.encodedRateHz > 0.0 ? aligned.encodedRateHz : 44100.0;
            looped = pcm.size() > loopStart + play::kPsxSamplesPerBlock;
          } else {
            looped = false;
          }
        } else {
          pcm = row.pcm;
          if (std::abs(sourceRate - 44100.0) > 0.5) {
            pcm = play::resamplePcm(pcm, sourceRate, 44100.0, -1, false);
          }
        }
      }
      if (!pcm.empty()) {
        const play::AdpcmStream stream = play::encodeSpuAdpcm(pcm, looped ? static_cast<std::int64_t>(loopStart) : -1);
        if (!stream.blocks.empty()) {
          art.spuStart = kSpuDest + static_cast<std::uint32_t>(result.bank.samples.size());
          art.spuLoop = stream.looped ? art.spuStart + static_cast<std::uint32_t>(stream.loopBlock * 16u)
                                      : art.spuStart;
          splitUnityAndCents(baseUnity, 44100.0, encodedRate, art.unityKey, art.fineTuneCents);
          art.fineTuneCents += row.tuneCents;
          art.storedRateHz = static_cast<std::uint32_t>(std::lround(encodedRate));
          result.bank.samples.insert(result.bank.samples.end(), stream.blocks.begin(), stream.blocks.end());
          ++encodedRows;
          continue;
        }
      }
      // A PSG tone/noise row has no PCM of its own. Give it a real silent sample record so the program
      // table stays addressable in a sample-bank target instead of pointing at address 0 or the previous
      // row's bytes.
      const std::vector<std::int16_t> silence(play::kPsxSamplesPerBlock, 0);
      const play::AdpcmStream silent = play::encodeSpuAdpcm(silence, -1);
      art.spuStart = kSpuDest + static_cast<std::uint32_t>(result.bank.samples.size());
      art.spuLoop = art.spuStart;
      art.storedRateHz = 44100;
      result.bank.samples.insert(result.bank.samples.end(), silent.blocks.begin(), silent.blocks.end());
      ++silentRows;
    }
    result.bank.sampleSize = static_cast<std::uint32_t>(result.bank.samples.size());
    result.report.push_back("FM bank bake: " + std::to_string(encodedRows) +
                            " PCM row(s) encoded as PlayStation SPU-ADPCM, " +
                            std::to_string(result.bank.samples.size()) + " byte(s)" +
                            (silentRows != 0
                                 ? "; " + std::to_string(silentRows) +
                                       " row(s) carry no PCM and use a silent placeholder"
                                 : std::string()));
  }
  return {.value = std::move(result), .error = {}};
}

}  // namespace akseq::codec::genesis
