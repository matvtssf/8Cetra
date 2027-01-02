#include "akseq/hub/adaptation.h"

#include "akseq/config/driver.h"
#include "akseq/config/target_effects.h"
#include "akseq/hub/bank_budget.h"
#include "akseq/hub/multisample_bake.h"
#include "akseq/hub/structure.h"
#include "akseq/play/loop_alignment.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace akseq::hub {
namespace {

constexpr double kPi = 3.14159265358979323846;

struct RawAdpcmSlice {
  std::span<const std::uint8_t> blocks;
  std::size_t frameCount = 0;
  std::int64_t loopStartFrame = -1;
  bool looped = false;
  std::uint32_t storedRateHz = 44100;
};

[[nodiscard]] RawAdpcmSlice extractArticulationAdpcmSlice(const play::AkaoBank& bank,
                                                         std::size_t index) noexcept {
  RawAdpcmSlice out;
  if (index >= bank.articulations.size()) return out;
  const play::AkaoArticulation& art = bank.articulations[index];
  out.storedRateHz = art.storedRateHz > 0 ? art.storedRateHz : 44100u;

  const play::AkaoSampleCollection* coll = bank.collectionForArticulation(index);
  const std::vector<std::uint8_t>& section = coll != nullptr ? coll->samples : bank.samples;
  const std::uint32_t sectionDest = coll != nullptr ? coll->spuDest : bank.spuDest;
  if (section.empty() || art.spuStart < sectionDest) return out;

  const std::size_t begin = static_cast<std::size_t>(art.spuStart - sectionDest);
  if (begin >= section.size()) return out;

  std::size_t end = section.size();
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    if (i == index) continue;
    if (bank.collectionForArticulation(i) != coll) continue;
    const std::uint32_t other = bank.articulations[i].spuStart;
    if (other > art.spuStart && static_cast<std::size_t>(other - sectionDest) < end) {
      end = static_cast<std::size_t>(other - sectionDest);
    }
  }
  if (end <= begin) return out;

  const std::size_t available = end - begin;
  const std::size_t wholeBlocks = available / 16u;
  if (wholeBlocks == 0) return out;

  std::size_t streamBlocks = wholeBlocks;
  std::size_t loopStartBlock = static_cast<std::size_t>(-1);
  bool finalRepeat = false;
  bool ended = false;
  for (std::size_t block = 0; block < wholeBlocks; ++block) {
    const std::uint8_t flags = section[begin + block * 16u + 1u];
    if (loopStartBlock == static_cast<std::size_t>(-1) && (flags & 0x04u) != 0) {
      loopStartBlock = block;
    }
    if ((flags & 0x01u) != 0) {
      streamBlocks = block + 1u;
      finalRepeat = (flags & 0x02u) != 0;
      ended = true;
      break;
    }
  }
  if (streamBlocks == 0) return out;

  // Fallback loop detection if spuLoop sits inside the stream cleanly when END+REPEAT is present.
  if (loopStartBlock == static_cast<std::size_t>(-1) && ended && finalRepeat &&
      art.spuLoop >= art.spuStart) {
    const std::size_t loopByteOffset = static_cast<std::size_t>(art.spuLoop - art.spuStart);
    if ((loopByteOffset / 16u) < streamBlocks) {
      loopStartBlock = loopByteOffset / 16u;
    }
  }

  out.blocks = std::span<const std::uint8_t>(section.data() + begin, streamBlocks * 16u);
  out.frameCount = streamBlocks * play::kPsxSamplesPerBlock;
  out.looped = ended && finalRepeat && loopStartBlock != static_cast<std::size_t>(-1);
  out.loopStartFrame =
      out.looped ? static_cast<std::int64_t>(loopStartBlock * play::kPsxSamplesPerBlock) : -1;
  return out;
}

[[nodiscard]] std::string normalizeLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (const char ch : s) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

[[nodiscard]] std::string stripStereoSuffix(std::string_view name, char& sideOut) {
  sideOut = '\0';
  if (name.empty()) return {};
  auto checkEnd = [&](std::string_view suf, char side) -> std::optional<std::string> {
    if (name.size() > suf.size()) {
      const std::string tail = normalizeLowerAscii(name.substr(name.size() - suf.size()));
      if (tail == suf) {
        sideOut = side;
        return std::string(name.substr(0, name.size() - suf.size()));
      }
    }
    return std::nullopt;
  };
  for (const auto& [suf, side] : std::array<std::pair<std::string_view, char>, 8>{
           {{" (l)", 'l'}, {" (r)", 'r'}, {"_l", 'l'}, {"_r", 'r'},
            {" l", 'l'}, {" r", 'r'}, {"-l", 'l'}, {"-r", 'r'}}}) {
    if (auto trimmed = checkEnd(suf, side)) return *trimmed;
  }
  return {};
}

[[nodiscard]] int trackPeakPolyphony(const HubTrack& track) {
  struct Edge {
    std::int32_t tick = 0;
    int delta = 0;
  };
  std::vector<Edge> edges;
  edges.reserve(track.notes.size() * 2u);
  for (const HubNote& n : track.notes) {
    const std::int32_t start = std::max<std::int32_t>(0, n.startTick);
    const std::int32_t dur = std::max<std::int32_t>(1, n.durationTicks);
    edges.push_back(Edge{start, +1});
    edges.push_back(Edge{start + dur, -1});
  }
  std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.delta < b.delta;
  });
  int cur = 0;
  int peak = 0;
  for (const Edge& e : edges) {
    cur += e.delta;
    if (e.delta > 0 && cur > peak) peak = cur;
  }
  return peak;
}

[[nodiscard]] int parseTrailingInt(std::string_view text) {
  const std::size_t colon = text.rfind(':');
  if (colon == std::string_view::npos || colon + 1 >= text.size()) return -1;
  int value = 0;
  for (std::size_t i = colon + 1; i < text.size(); ++i) {
    const char ch = text[i];
    if (ch < '0' || ch > '9') return -1;
    value = value * 10 + (ch - '0');
  }
  return value;
}

[[nodiscard]] int activeProgramAtTick(const HubTrack& track, std::int32_t tick) {
  int active = -1;
  std::int32_t bestTick = -1;
  for (const HubProgramChange& pc : track.programs) {
    int resolved = pc.program;
    if (resolved < 0 && !pc.instrumentId.empty()) {
      resolved = parseTrailingInt(pc.instrumentId);
    }
    if (pc.tick <= tick && pc.tick >= bestTick && resolved >= 0) {
      bestTick = pc.tick;
      active = resolved;
    }
  }
  if (active < 0 && !track.programs.empty()) {
    const HubProgramChange& first = track.programs.front();
    active = first.program >= 0 ? first.program : parseTrailingInt(first.instrumentId);
  }
  return active;
}

[[nodiscard]] std::set<std::size_t> collectUsedArticulations(const HubScore& score,
                                                             const play::AkaoBank& bank) {
  std::set<std::size_t> used;
  if (bank.articulations.empty()) return used;
  std::set<int> referencedPrograms;
  for (const HubTrack& track : score.tracks) {
    int earliestNoteTick = std::numeric_limits<int>::max();
    for (const HubNote& note : track.notes) {
      earliestNoteTick = std::min(earliestNoteTick, note.startTick);
    }
    int earliestProgramTick = std::numeric_limits<int>::max();
    for (const HubProgramChange& pc : track.programs) {
      int p = pc.program;
      if (p < 0 && !pc.instrumentId.empty()) p = parseTrailingInt(pc.instrumentId);
      if (p >= 0) {
        referencedPrograms.insert(p);
        earliestProgramTick = std::min(earliestProgramTick, pc.tick);
      }
    }
    // A track with notes before its first program change (or with none at all) sounds default program 0.
    if (!track.notes.empty() &&
        (earliestProgramTick == std::numeric_limits<int>::max() ||
         earliestNoteTick < earliestProgramTick)) {
      referencedPrograms.insert(0);
    }
  }
  if (referencedPrograms.empty()) {
    for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
      used.insert(i);
    }
    return used;
  }
  for (int prog : referencedPrograms) {
    const std::size_t artIdx = bank.articulationForProgram(prog);
    if (artIdx < bank.articulations.size()) {
      used.insert(artIdx);
      const int splitIdx = bank.noiseSplitIndexForArticulation(artIdx);
      if (splitIdx >= 0 && static_cast<std::size_t>(splitIdx) < bank.noiseKeySplits.size()) {
        const auto& sp = bank.noiseKeySplits[static_cast<std::size_t>(splitIdx)];
        for (int zone = 0; zone <= 2; ++zone) {
          const std::size_t zArt = bank.noiseZoneArticulation(sp, zone);
          if (zArt < bank.articulations.size()) used.insert(zArt);
        }
      }
    }
    if (prog >= 0 && static_cast<std::size_t>(prog) < bank.instrumentLayout.size()) {
      for (const auto& reg : bank.instrumentLayout[static_cast<std::size_t>(prog)].regions) {
        if (reg.articulation >= 0 &&
            static_cast<std::size_t>(reg.articulation) < bank.articulations.size()) {
          used.insert(static_cast<std::size_t>(reg.articulation));
        }
      }
    }
  }
  return used;
}

[[nodiscard]] std::set<std::string> collectUsedSampleIds(const HubScore& score) {
  std::set<std::string> used;
  std::set<int> programs;
  std::set<std::string> instIds;
  for (const HubTrack& t : score.tracks) {
    for (const HubProgramChange& pc : t.programs) {
      if (pc.program >= 0) programs.insert(pc.program);
      if (!pc.instrumentId.empty()) instIds.insert(pc.instrumentId);
    }
  }
  if (programs.empty() && instIds.empty()) {
    for (const HubSample& s : score.samples) used.insert(s.id);
    return used;
  }
  for (std::size_t i = 0; i < score.instruments.size(); ++i) {
    const HubInstrument& inst = score.instruments[i];
    const bool match = instIds.count(inst.id) != 0 ||
                       programs.count(static_cast<int>(i)) != 0 ||
                       programs.count(parseTrailingInt(inst.id)) != 0;
    if (!match) continue;
    for (const HubRegion& r : inst.regions) {
      if (!r.sample.empty()) used.insert(r.sample);
    }
    for (const HubDrumRecord& d : inst.drumRecords) {
      if (!d.sample.empty()) used.insert(d.sample);
    }
  }
  if (used.empty()) {
    for (const HubSample& s : score.samples) used.insert(s.id);
  }
  return used;
}

[[nodiscard]] std::uint64_t estimateBytesForFrames(std::size_t frames,
                                                   const AdaptationTargetLimits& limits) noexcept {
  if (frames == 0 || limits.bytesPerBlock == 0) return 0;
  const std::size_t blk = std::max<std::size_t>(1u, limits.loopBlockSamples);
  const std::uint64_t blocks =
      (static_cast<std::uint64_t>(frames) + static_cast<std::uint64_t>(blk) - 1u) /
      static_cast<std::uint64_t>(blk);
  return blocks * static_cast<std::uint64_t>(limits.bytesPerBlock);
}

[[nodiscard]] std::int64_t sourceFramesFromHubSample(const HubSample& sample) noexcept {
  if (sample.encodedBytes == 0) return 0;
  if (sample.encoding == "pcm_s16") return static_cast<std::int64_t>(sample.encodedBytes / 2u);
  if (sample.encoding == "psx_adpcm") {
    return static_cast<std::int64_t>((sample.encodedBytes / 16u) * 28u);
  }
  if (sample.encoding == "brr") return static_cast<std::int64_t>((sample.encodedBytes / 9u) * 16u);
  if (sample.encoding == "gc_adpcm4") return static_cast<std::int64_t>((sample.encodedBytes / 8u) * 14u);
  return static_cast<std::int64_t>(sample.encodedBytes / 2u);
}

void detectStereoPairs(const play::AkaoBank& bank, std::vector<SampleSummary>& summaries) {
  auto markPair = [&](std::size_t a, std::size_t b) {
    if (a == b || a >= summaries.size() || b >= summaries.size()) return;
    if (summaries[a].stereoPairCandidate || summaries[b].stereoPairCandidate) return;
    summaries[a].stereoPairCandidate = true;
    summaries[a].stereoPartnerIndex = static_cast<int>(b);
    summaries[b].stereoPairCandidate = true;
    summaries[b].stereoPartnerIndex = static_cast<int>(a);
  };

  for (const auto& inst : bank.instrumentLayout) {
    for (std::size_t i = 0; i < inst.regions.size(); ++i) {
      for (std::size_t j = i + 1; j < inst.regions.size(); ++j) {
        const auto& ra = inst.regions[i];
        const auto& rb = inst.regions[j];
        if (ra.articulation < 0 || rb.articulation < 0) continue;
        if (ra.keyLow == rb.keyLow && ra.keyHigh == rb.keyHigh &&
            ((ra.pan <= 20 && rb.pan >= 107) || (rb.pan <= 20 && ra.pan >= 107))) {
          markPair(static_cast<std::size_t>(ra.articulation),
                   static_cast<std::size_t>(rb.articulation));
        }
      }
    }
  }

  for (std::size_t i = 0; i + 1 < summaries.size(); ++i) {
    if (summaries[i].stereoPairCandidate || summaries[i + 1u].stereoPairCandidate) continue;
    char sA = '\0';
    char sB = '\0';
    const std::string baseA = stripStereoSuffix(summaries[i].name, sA);
    const std::string baseB = stripStereoSuffix(summaries[i + 1u].name, sB);
    if (!baseA.empty() && baseA == baseB && sA != '\0' && sB != '\0' && sA != sB) {
      markPair(i, i + 1u);
      continue;
    }
    const auto& artA = bank.articulations[i];
    const auto& artB = bank.articulations[i + 1u];
    if (summaries[i].sourceFrames > 0 && summaries[i].sourceFrames == summaries[i + 1u].sourceFrames &&
        artA.unityKey == artB.unityKey && artA.storedRateHz == artB.storedRateHz &&
        artA.percussionPan >= 0 && artB.percussionPan >= 0 &&
        ((artA.percussionPan <= 16 && artB.percussionPan >= 111) ||
         (artB.percussionPan <= 16 && artA.percussionPan >= 111))) {
      markPair(i, i + 1u);
    }
  }
}

void computeEstimatedSamplePlan(const AdaptationTargetLimits& limits,
                                const SampleOptimizationOptions& smpOpts,
                                std::vector<SampleSummary>& summaries,
                                const std::vector<std::size_t>& decodedLoopStart,
                                std::uint64_t& totalTargetBytesOut) {
  totalTargetBytesOut = 0;
  std::set<std::size_t> foldedSecondaries;
  if (smpOpts.enabled && smpOpts.foldStereoPairs) {
    for (std::size_t i = 0; i < summaries.size(); ++i) {
      const SampleSummary& s = summaries[i];
      if (!s.stereoPairCandidate || s.stereoPartnerIndex < 0) continue;
      const auto partner = static_cast<std::size_t>(s.stereoPartnerIndex);
      if (i < partner && summaries[i].usedByScore == summaries[partner].usedByScore) {
        foldedSecondaries.insert(partner);
      } else if (!summaries[partner].usedByScore && summaries[i].usedByScore) {
        foldedSecondaries.insert(partner);
      }
    }
  }

  for (std::size_t i = 0; i < summaries.size(); ++i) {
    SampleSummary& s = summaries[i];
    bool keep = (s.sourceFrames > 0 || s.sourceBytes > 0);
    if (smpOpts.enabled) {
      if (smpOpts.excludedSamples.count(i) != 0) keep = false;
      if (smpOpts.stripUnusedSamples && !s.usedByScore) keep = false;
      if (foldedSecondaries.count(i) != 0) keep = false;
    }
    s.kept = keep;
    if (!keep) {
      s.targetRateHz = s.sourceRateHz;
      s.targetFrames = 0;
      s.estimatedTargetBytes = 0;
      continue;
    }

    std::uint32_t effRate = s.sourceRateHz > 0 ? s.sourceRateHz : 44100u;
    if (smpOpts.enabled) {
      const auto it = smpOpts.perSampleMaxRateHz.find(i);
      if (it != smpOpts.perSampleMaxRateHz.end() && it->second > 0) {
        effRate = std::min(effRate, it->second);
      } else if (smpOpts.globalMaxSampleRateHz > 0) {
        effRate = std::min(effRate, smpOpts.globalMaxSampleRateHz);
      }
      if (limits.maxNativeSampleRateHz > 0) {
        effRate = std::min(effRate, limits.maxNativeSampleRateHz);
      }
    }
    s.targetRateHz = std::max<std::uint32_t>(4000u, effRate);

    std::size_t estSourceFrames = s.sourceFrames;
    if (smpOpts.enabled && s.looped && i < decodedLoopStart.size() &&
        decodedLoopStart[i] < estSourceFrames) {
      std::size_t pre = decodedLoopStart[i];
      std::size_t body = estSourceFrames - pre;
      if (smpOpts.maxPreLoopMs > 0) {
        const std::size_t maxPreFrames = static_cast<std::size_t>(
            (static_cast<double>(s.sourceRateHz > 0 ? s.sourceRateHz : 44100u) *
             static_cast<double>(smpOpts.maxPreLoopMs)) /
            1000.0);
        if (pre > maxPreFrames) pre = std::max<std::size_t>(64u, maxPreFrames);
      }
      if (smpOpts.trimLoopsForRam && body > 1024u) {
        body = std::max<std::size_t>(256u, std::min<std::size_t>(body / 2u, 1024u));
      }
      estSourceFrames = pre + body;
    }

    const double ratio =
        (s.sourceRateHz > 0)
            ? static_cast<double>(s.targetRateHz) / static_cast<double>(s.sourceRateHz)
            : 1.0;
    s.targetFrames = std::max<std::size_t>(
        limits.loopBlockSamples,
        static_cast<std::size_t>(std::llround(static_cast<double>(estSourceFrames) * ratio)));

    if (!smpOpts.enabled && !limits.sampleEncoding.empty() &&
        ((limits.sampleEncoding == "psx_adpcm" && limits.bytesPerBlock == 16 &&
          limits.loopBlockSamples == 28 && s.sourceBytes > 0 && s.targetRateHz == s.sourceRateHz))) {
      s.estimatedTargetBytes = s.sourceBytes;
    } else {
      s.estimatedTargetBytes = estimateBytesForFrames(s.targetFrames, limits);
    }
    totalTargetBytesOut += s.estimatedTargetBytes;
  }
}

void trimPreLoopPcm(std::vector<std::int16_t>& pcm, std::size_t& loopStart, std::uint32_t sampleRateHz,
                    std::uint32_t maxPreLoopMs) {
  if (maxPreLoopMs == 0 || loopStart == 0 || loopStart >= pcm.size()) return;
  const std::size_t maxPreFrames = std::max<std::size_t>(
      64u, static_cast<std::size_t>(
               (static_cast<double>(sampleRateHz > 0 ? sampleRateHz : 44100u) *
                static_cast<double>(maxPreLoopMs)) /
               1000.0));
  if (loopStart <= maxPreFrames) return;

  const std::size_t headLen = std::max<std::size_t>(32u, (maxPreFrames * 3u) / 4u);
  const std::size_t tailLen = maxPreFrames - headLen;
  const std::size_t fadeLen = std::min<std::size_t>({32u, headLen / 2u, tailLen / 2u});

  std::vector<std::int16_t> trimmed;
  trimmed.reserve(maxPreFrames + (pcm.size() - loopStart));
  trimmed.insert(trimmed.end(), pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(headLen));
  const std::size_t tailStart = loopStart - tailLen;
  if (fadeLen > 0) {
    for (std::size_t i = 0; i < fadeLen; ++i) {
      const double t = static_cast<double>(i) / static_cast<double>(fadeLen);
      const double w = 0.5 - 0.5 * std::cos(kPi * t);
      const double a = static_cast<double>(trimmed[headLen - fadeLen + i]);
      const double b = static_cast<double>(pcm[tailStart + i]);
      trimmed[headLen - fadeLen + i] =
          static_cast<std::int16_t>(std::clamp(std::lround(a * (1.0 - w) + b * w), -32768L, 32767L));
    }
    trimmed.insert(trimmed.end(),
                   pcm.begin() + static_cast<std::ptrdiff_t>(tailStart + fadeLen), pcm.end());
  } else {
    trimmed.insert(trimmed.end(), pcm.begin() + static_cast<std::ptrdiff_t>(tailStart), pcm.end());
  }
  loopStart = headLen + (tailLen > fadeLen ? tailLen - fadeLen : 0u);
  pcm = std::move(trimmed);
}

bool trimLoopBodyWithPeriod(std::vector<std::int16_t>& pcm, std::size_t loopStart,
                            std::size_t minBlockSamples) {
  if (loopStart >= pcm.size()) return false;
  const std::size_t bodyLen = pcm.size() - loopStart;
  if (bodyLen <= 1024u) return false;
  const std::size_t minLag = std::max<std::size_t>(28u, minBlockSamples);
  const std::size_t period = play::measureLoopPeriodSource(
      std::span<const std::int16_t>(pcm.data() + loopStart, bodyLen), minLag, 0.50);
  std::size_t targetBody = bodyLen;
  if (period > 0 && bodyLen > period * 2u) {
    targetBody = (period < 128u) ? (period * 2u) : period;
  } else if (bodyLen > 4096u) {
    targetBody = 1024u;
  }
  if (targetBody >= bodyLen) return false;
  pcm.resize(loopStart + targetBody);
  return true;
}

void applyRateAndAlignmentToPcm(std::vector<std::int16_t>& pcm, std::int64_t& loopStart, bool looped,
                                std::uint32_t origRate, std::uint32_t targetRate,
                                std::size_t blockSamples, double& actualEncodedRateOut) {
  actualEncodedRateOut = static_cast<double>(targetRate > 0 ? targetRate : origRate);
  if (pcm.empty()) return;
  const double srcRate = static_cast<double>(origRate > 0 ? origRate : 44100u);
  const double prefRate = static_cast<double>(targetRate > 0 ? targetRate : origRate);

  if (looped && loopStart >= 0 && static_cast<std::size_t>(loopStart) + 1u < pcm.size()) {
    play::HardwareLoopAlignOptions alignOpts;
    alignOpts.sourceRate = srcRate;
    alignOpts.preferredRate = prefRate;
    alignOpts.blockSamples = std::max<std::size_t>(1u, blockSamples);
    alignOpts.maxCopies = 8;
    const play::HardwareLoopAlignResult aligned =
        play::alignLoopedPcmForHardwareBlock(pcm, static_cast<std::size_t>(loopStart), alignOpts);
    if (!aligned.pcm.empty()) {
      pcm = aligned.pcm;
      loopStart = static_cast<std::int64_t>(aligned.loopStart);
      if (aligned.encodedRateHz > 0.0) actualEncodedRateOut = aligned.encodedRateHz;
      return;
    }
  }
  if (std::abs(srcRate - prefRate) > 0.5) {
    pcm = play::resamplePcm(pcm, srcRate, prefRate, looped ? loopStart : -1, looped);
    if (looped && loopStart >= 0) {
      loopStart = static_cast<std::int64_t>(
          std::llround(static_cast<double>(loopStart) * (prefRate / srcRate)));
      if (static_cast<std::size_t>(loopStart) >= pcm.size()) {
        loopStart = static_cast<std::int64_t>(pcm.size() > 1 ? pcm.size() - 1 : 0);
      }
    }
  }
}

void updatePitchForResampledArticulation(play::AkaoArticulation& art, std::uint32_t origRate,
                                         double encodedRate) {
  const double safeOrig = static_cast<double>(origRate > 0 ? origRate : 44100u);
  const double safeNew = encodedRate > 0.0 ? encodedRate : safeOrig;
  const double targetUnityFloat =
      static_cast<double>(art.unityKey) - static_cast<double>(art.fineTuneCents) / 100.0 -
      12.0 * std::log2(safeNew / safeOrig);
  int unityInt = static_cast<int>(std::lround(targetUnityFloat));
  int fineCents = static_cast<int>(
      std::lround((static_cast<double>(unityInt) - targetUnityFloat) * 100.0));
  while (fineCents > 50) {
    --unityInt;
    fineCents -= 100;
  }
  while (fineCents < -50) {
    ++unityInt;
    fineCents += 100;
  }
  art.unityKey = unityInt;
  art.fineTuneCents = fineCents;
  art.storedRateHz = static_cast<std::uint32_t>(std::lround(safeNew));
  art.sourceBrrBytes = 0;
  art.sourceBrrOffset = 0;
  art.sourceBrrLoop = 0;
  art.loopPitchCorrectionCents = 0;
}

struct AdaptedLane {
  int sourceTrackIndex = 0;
  std::string name;
  std::string voiceKind = "melodic";
  TrackPriority priority = TrackPriority::Auto;
  int primaryProgram = -1;
  double avgVelocity = 1.0;
  std::vector<HubNote> notes;
  std::vector<HubProgramChange> programs;
  std::vector<HubControlPoint> controls;
  std::vector<HubVibrato> vibratos;
  std::vector<HubPanLfo> panLfos;
  std::vector<HubPitchSlide> slides;
  std::vector<HubAdsrLane> envelopes;
  std::vector<HubFilterPoint> filters;
  std::int32_t endTick = 0;
};

struct ScheduledLaneNote {
  HubNote note;
  int sourceTrackIndex = 0;
  int program = -1;
  std::string instrumentId;
  std::string voiceKind = "melodic";
  TrackPriority priority = TrackPriority::Auto;
  double volumeAtNote = -1.0;
  double expressionAtNote = -1.0;
  double panAtNote = -2.0;  // < -1 = unset
  double reverbAtNote = -1.0;
};

[[nodiscard]] double sampleControlAtTick(const std::vector<HubControlPoint>& controls,
                                         HubLevelParam param, std::int32_t tick,
                                         double fallback) {
  double val = fallback;
  std::int32_t bestTick = -1;
  for (const HubControlPoint& cp : controls) {
    if (cp.param == param && cp.tick <= tick && cp.tick >= bestTick) {
      bestTick = cp.tick;
      val = cp.value;
    }
  }
  return val;
}

[[nodiscard]] HubProgramChange activeProgramChangeAtTick(const std::vector<HubProgramChange>& pcs,
                                                         std::int32_t tick) {
  HubProgramChange out;
  out.tick = 0;
  out.program = -1;
  std::int32_t bestTick = -1;
  for (const HubProgramChange& pc : pcs) {
    int p = pc.program;
    if (p < 0 && !pc.instrumentId.empty()) p = parseTrailingInt(pc.instrumentId);
    if (pc.tick <= tick && pc.tick >= bestTick && (p >= 0 || !pc.instrumentId.empty())) {
      bestTick = pc.tick;
      out = pc;
      if (out.program < 0 && p >= 0) out.program = p;
    }
  }
  if (out.program < 0 && out.instrumentId.empty() && !pcs.empty()) {
    out = pcs.front();
    if (out.program < 0 && !out.instrumentId.empty()) {
      out.program = parseTrailingInt(out.instrumentId);
    }
  }
  return out;
}

[[nodiscard]] double referencePitchForNotesAtTick(const std::vector<HubNote>& notes,
                                                  std::int32_t tick) {
  if (notes.empty()) return 60.0;
  double pitch = notes.front().pitch;
  std::int32_t bestTick = -1;
  for (const HubNote& n : notes) {
    if (n.startTick <= tick && n.startTick >= bestTick) {
      bestTick = n.startTick;
      pitch = n.pitch;
    }
  }
  return pitch;
}

void reanchorSlidesForLane(const HubTrack& sourceTrack, AdaptedLane& lane) {
  if (sourceTrack.slides.empty()) return;
  lane.slides.clear();
  lane.slides.reserve(sourceTrack.slides.size());
  for (HubPitchSlide s : sourceTrack.slides) {
    const double srcRef = referencePitchForNotesAtTick(sourceTrack.notes, s.tick);
    const double delta = s.endPitch - srcRef;
    const double laneRef = referencePitchForNotesAtTick(lane.notes, s.tick);
    s.endPitch = laneRef + delta;
    lane.slides.push_back(s);
  }
}

[[nodiscard]] std::vector<AdaptedLane> expandTrackToLanes(const HubTrack& track,
                                                          int sourceTrackIndex,
                                                          TrackPriority priority,
                                                          const AdaptationTargetLimits& limits,
                                                          const AdaptationOptions& options,
                                                          std::size_t& droppedNotesOut) {
  std::vector<AdaptedLane> lanes;
  if (priority == TrackPriority::Drop) {
    droppedNotesOut += track.notes.size();
    return lanes;
  }

  std::vector<HubNote> sortedNotes = track.notes;
  std::stable_sort(sortedNotes.begin(), sortedNotes.end(), [](const HubNote& a, const HubNote& b) {
    if (a.startTick != b.startTick) return a.startTick < b.startTick;
    if (a.pitch != b.pitch) return a.pitch > b.pitch;
    return a.durationTicks > b.durationTicks;
  });

  auto makeEmptyLane = [&](std::size_t subIndex) {
    AdaptedLane lane;
    lane.sourceTrackIndex = sourceTrackIndex;
    lane.name = track.name.empty()
                    ? ("Track " + std::to_string(sourceTrackIndex + 1))
                    : track.name;
    if (subIndex > 0) {
      lane.name += " (Voice " + std::to_string(subIndex + 1u) + ")";
    }
    lane.voiceKind = track.voiceKind;
    lane.priority = priority;
    lane.primaryProgram = activeProgramAtTick(track, 0);
    lane.programs = track.programs;
    lane.controls = track.controls;
    lane.vibratos = track.vibratos;
    lane.panLfos = track.panLfos;
    lane.slides = track.slides;
    lane.envelopes = track.envelopes;
    lane.filters = track.filters;
    lane.endTick = track.endTick;
    return lane;
  };

  if (!limits.monophonicTracks || sortedNotes.empty()) {
    AdaptedLane lane = makeEmptyLane(0);
    lane.notes = std::move(sortedNotes);
    double velSum = 0.0;
    for (const HubNote& n : lane.notes) velSum += n.velocity;
    lane.avgVelocity = lane.notes.empty() ? 1.0 : velSum / static_cast<double>(lane.notes.size());
    lanes.push_back(std::move(lane));
    return lanes;
  }

  if (options.chordPolicy == ChordPolicy::SplitVoiceLeading ||
      options.chordPolicy == ChordPolicy::SplitPerTrack) {
    struct LaneCursor {
      std::int32_t freeAtTick = 0;
      double lastPitch = 60.0;
    };
    std::vector<LaneCursor> cursors;
    for (const HubNote& n : sortedNotes) {
      const std::int32_t nStart = std::max<std::int32_t>(0, n.startTick);
      const std::int32_t nDur = std::max<std::int32_t>(1, n.durationTicks);
      std::size_t chosen = lanes.size();
      double bestCost = std::numeric_limits<double>::max();
      for (std::size_t li = 0; li < lanes.size(); ++li) {
        if (cursors[li].freeAtTick <= nStart) {
          const double cost = (options.chordPolicy == ChordPolicy::SplitVoiceLeading)
                                  ? std::abs(cursors[li].lastPitch - n.pitch)
                                  : static_cast<double>(li);
          if (cost < bestCost) {
            bestCost = cost;
            chosen = li;
          }
        }
      }
      if (chosen == lanes.size()) {
        lanes.push_back(makeEmptyLane(lanes.size()));
        cursors.push_back(LaneCursor{});
      }
      HubNote cleanNote = n;
      cleanNote.startTick = nStart;
      cleanNote.durationTicks = nDur;
      lanes[chosen].notes.push_back(cleanNote);
      cursors[chosen].freeAtTick = nStart + nDur;
      cursors[chosen].lastPitch = n.pitch;
    }
    for (AdaptedLane& lane : lanes) {
      reanchorSlidesForLane(track, lane);
      double velSum = 0.0;
      for (const HubNote& n : lane.notes) velSum += n.velocity;
      lane.avgVelocity = lane.notes.empty() ? 1.0 : velSum / static_cast<double>(lane.notes.size());
    }
    return lanes;
  }

  // Group simultaneous attacks (matching startTick) for KeepHighest / KeepLowest / Arpeggiate.
  AdaptedLane lane = makeEmptyLane(0);
  std::size_t idx = 0;
  while (idx < sortedNotes.size()) {
    const std::int32_t gStart = std::max<std::int32_t>(0, sortedNotes[idx].startTick);
    std::size_t j = idx + 1;
    while (j < sortedNotes.size() && std::max<std::int32_t>(0, sortedNotes[j].startTick) == gStart) {
      ++j;
    }
    const std::size_t groupCount = j - idx;
    const std::int32_t nextGroupStart =
        (j < sortedNotes.size()) ? std::max<std::int32_t>(0, sortedNotes[j].startTick)
                                 : std::numeric_limits<std::int32_t>::max();

    // Ensure any previous note stops cleanly before gStart so the lane stays strictly monophonic.
    if (!lane.notes.empty()) {
      HubNote& prev = lane.notes.back();
      if (prev.startTick + prev.durationTicks > gStart) {
        prev.durationTicks = std::max<std::int32_t>(1, gStart - prev.startTick);
        if (prev.startTick >= gStart) {
          // Only happens if previous arp pushed onto gStart; shouldn't happen due to guard below.
        }
      }
    }

    if (options.chordPolicy == ChordPolicy::KeepHighest ||
        options.chordPolicy == ChordPolicy::KeepLowest) {
      std::size_t pick = idx;
      for (std::size_t k = idx + 1; k < j; ++k) {
        if (options.chordPolicy == ChordPolicy::KeepHighest) {
          if (sortedNotes[k].pitch > sortedNotes[pick].pitch) pick = k;
        } else {
          if (sortedNotes[k].pitch < sortedNotes[pick].pitch) pick = k;
        }
      }
      HubNote n = sortedNotes[pick];
      n.startTick = gStart;
      n.durationTicks = std::max<std::int32_t>(1, n.durationTicks);
      if (gStart + n.durationTicks > nextGroupStart && nextGroupStart > gStart) {
        n.durationTicks = std::max<std::int32_t>(1, nextGroupStart - gStart);
      }
      lane.notes.push_back(n);
      droppedNotesOut += (groupCount - 1u);
    } else {
      // Arpeggiate: sort ascending and stagger inside [gStart, nextGroupStart).
      std::vector<HubNote> chord(sortedNotes.begin() + static_cast<std::ptrdiff_t>(idx),
                                 sortedNotes.begin() + static_cast<std::ptrdiff_t>(j));
      std::sort(chord.begin(), chord.end(),
                [](const HubNote& a, const HubNote& b) { return a.pitch < b.pitch; });
      std::int32_t maxSpan = 0;
      for (const HubNote& cn : chord) maxSpan = std::max(maxSpan, std::max<std::int32_t>(1, cn.durationTicks));
      if (nextGroupStart > gStart && nextGroupStart < std::numeric_limits<std::int32_t>::max()) {
        maxSpan = std::min(maxSpan, nextGroupStart - gStart);
      }
      maxSpan = std::max<std::int32_t>(1, maxSpan);
      const std::int32_t reqStep = std::max<std::int32_t>(1, options.arpStepTicks);
      const std::int32_t effStep =
          (static_cast<std::int64_t>(chord.size()) * reqStep <= maxSpan)
              ? reqStep
              : std::max<std::int32_t>(1, maxSpan / static_cast<std::int32_t>(chord.size()));

      std::int32_t curTick = gStart;
      for (std::size_t k = 0; k < chord.size(); ++k) {
        const std::int32_t limitEnd = gStart + maxSpan;
        if (curTick >= limitEnd) {
          droppedNotesOut += (chord.size() - k);
          break;
        }
        HubNote arpNote = chord[k];
        arpNote.startTick = curTick;
        const bool isLast = (k + 1u == chord.size());
        const std::int32_t rawEnd = isLast ? limitEnd : std::min(limitEnd, curTick + effStep);
        arpNote.durationTicks = std::max<std::int32_t>(1, rawEnd - curTick);
        curTick = arpNote.startTick + arpNote.durationTicks;
        lane.notes.push_back(arpNote);
      }
    }
    idx = j;
  }

  reanchorSlidesForLane(track, lane);
  double velSum = 0.0;
  for (const HubNote& n : lane.notes) velSum += n.velocity;
  lane.avgVelocity = lane.notes.empty() ? 1.0 : velSum / static_cast<double>(lane.notes.size());
  lanes.push_back(std::move(lane));
  return lanes;
}

[[nodiscard]] bool laneHasIntervalConflict(const std::vector<HubNote>& existing,
                                           std::int32_t start, std::int32_t end) {
  for (const HubNote& n : existing) {
    const std::int32_t eStart = n.startTick;
    const std::int32_t eEnd = n.startTick + std::max<std::int32_t>(1, n.durationTicks);
    if (eStart < end && start < eEnd) return true;
  }
  return false;
}

[[nodiscard]] bool wholeLaneFitsInSlot(const HubTrack& slot, const AdaptedLane& candidate) {
  for (const HubNote& n : candidate.notes) {
    if (laneHasIntervalConflict(slot.notes, n.startTick,
                                n.startTick + std::max<std::int32_t>(1, n.durationTicks))) {
      return false;
    }
  }
  return true;
}

struct SlotState {
  HubTrack track;
  int lastSourceTrack = -1;
  int lastProgram = -1;
  std::string lastInstrumentId;
  bool pinned = false;
  double lastVol = -1.0;
  double lastExpr = -1.0;
  double lastPan = -2.0;
};

void emitNoteIntoSlot(SlotState& slot, const ScheduledLaneNote& item, bool insertProgramChanges,
                      std::size_t& programChangesInserted) {
  const std::int32_t tick = item.note.startTick;
  if (insertProgramChanges && (item.program >= 0 || !item.instrumentId.empty()) &&
      (slot.lastProgram != item.program || slot.lastInstrumentId != item.instrumentId)) {
    HubProgramChange pc;
    pc.tick = tick;
    pc.program = item.program;
    pc.instrumentId = item.instrumentId;
    slot.track.programs.push_back(pc);
    if (!slot.track.notes.empty()) ++programChangesInserted;
    slot.lastProgram = item.program;
    slot.lastInstrumentId = item.instrumentId;
  }
  if (slot.lastSourceTrack != item.sourceTrackIndex) {
    if (item.volumeAtNote >= 0.0 && std::abs(item.volumeAtNote - slot.lastVol) > 1e-4) {
      slot.track.controls.push_back(HubControlPoint{tick, HubLevelParam::Volume, item.volumeAtNote, 0});
      slot.lastVol = item.volumeAtNote;
    }
    if (item.expressionAtNote >= 0.0 && std::abs(item.expressionAtNote - slot.lastExpr) > 1e-4) {
      slot.track.controls.push_back(
          HubControlPoint{tick, HubLevelParam::Expression, item.expressionAtNote, 0});
      slot.lastExpr = item.expressionAtNote;
    }
    if (item.panAtNote >= -1.0 && std::abs(item.panAtNote - slot.lastPan) > 1e-4) {
      slot.track.controls.push_back(HubControlPoint{tick, HubLevelParam::Pan, item.panAtNote, 0});
      slot.lastPan = item.panAtNote;
    }
    slot.lastSourceTrack = item.sourceTrackIndex;
  }
  slot.track.notes.push_back(item.note);
}

void mergeWholeLaneIntoSlot(SlotState& slot, const AdaptedLane& lane, bool insertProgramChanges,
                            std::size_t& programChangesInserted) {
  if (slot.track.notes.empty() && slot.track.controls.empty()) {
    slot.track.name = lane.name;
    slot.track.voiceKind = lane.voiceKind;
    slot.track.notes = lane.notes;
    slot.track.programs = lane.programs;
    slot.track.controls = lane.controls;
    slot.track.vibratos = lane.vibratos;
    slot.track.panLfos = lane.panLfos;
    slot.track.slides = lane.slides;
    slot.track.envelopes = lane.envelopes;
    slot.track.filters = lane.filters;
    slot.track.endTick = lane.endTick;
    slot.lastSourceTrack = lane.sourceTrackIndex;
    slot.lastProgram = lane.primaryProgram;
    if (!lane.programs.empty()) slot.lastInstrumentId = lane.programs.front().instrumentId;
    slot.pinned = (lane.priority == TrackPriority::Pin);
    return;
  }

  for (const HubNote& n : lane.notes) {
    ScheduledLaneNote item;
    item.note = n;
    item.sourceTrackIndex = lane.sourceTrackIndex;
    const HubProgramChange pc = activeProgramChangeAtTick(lane.programs, n.startTick);
    item.program = pc.program;
    item.instrumentId = pc.instrumentId;
    item.voiceKind = lane.voiceKind;
    item.priority = lane.priority;
    item.volumeAtNote = sampleControlAtTick(lane.controls, HubLevelParam::Volume, n.startTick, -1.0);
    item.expressionAtNote =
        sampleControlAtTick(lane.controls, HubLevelParam::Expression, n.startTick, -1.0);
    item.panAtNote = sampleControlAtTick(lane.controls, HubLevelParam::Pan, n.startTick, -2.0);
    emitNoteIntoSlot(slot, item, insertProgramChanges, programChangesInserted);
  }
  if (slot.track.filters.empty() && !lane.filters.empty()) {
    slot.track.filters = lane.filters;
  }
  slot.track.endTick = std::max(slot.track.endTick, lane.endTick);
}

void sortTrackChronologically(HubTrack& t) {
  std::stable_sort(t.notes.begin(), t.notes.end(), [](const HubNote& a, const HubNote& b) {
    if (a.startTick != b.startTick) return a.startTick < b.startTick;
    return a.pitch > b.pitch;
  });
  std::stable_sort(t.programs.begin(), t.programs.end(),
                   [](const HubProgramChange& a, const HubProgramChange& b) {
                     return a.tick < b.tick;
                   });
  std::stable_sort(t.controls.begin(), t.controls.end(),
                   [](const HubControlPoint& a, const HubControlPoint& b) {
                     return a.tick < b.tick;
                   });
  std::stable_sort(t.filters.begin(), t.filters.end(),
                   [](const HubFilterPoint& a, const HubFilterPoint& b) {
                     return a.tick < b.tick;
                   });
  // Deduplicate identical same-tick ProgramChange entries cleanly.
  std::vector<HubProgramChange> dedup;
  dedup.reserve(t.programs.size());
  for (const HubProgramChange& pc : t.programs) {
    if (!dedup.empty() && dedup.back().program == pc.program &&
        dedup.back().instrumentId == pc.instrumentId) {
      continue;
    }
    if (!dedup.empty() && dedup.back().tick == pc.tick) {
      dedup.back() = pc;
    } else {
      dedup.push_back(pc);
    }
  }
  t.programs = std::move(dedup);
}

void pruneVoiceOverflowGlobal(HubScore& score, const std::vector<bool>& trackPinned,
                              int maxVoices, std::size_t& droppedNotesOut) {
  if (maxVoices <= 0) return;
  if (hubPeakPolyphony(score).peakNotes <= maxVoices) return;

  struct ActiveNoteRef {
    std::size_t trackIdx = 0;
    std::size_t noteIdx = 0;
    std::int32_t start = 0;
    std::int32_t end = 0;
    double importance = 0.0;
    bool keep = true;
  };
  std::vector<ActiveNoteRef> allNotes;
  for (std::size_t ti = 0; ti < score.tracks.size(); ++ti) {
    const bool pinned = ti < trackPinned.size() && trackPinned[ti];
    for (std::size_t ni = 0; ni < score.tracks[ti].notes.size(); ++ni) {
      const HubNote& n = score.tracks[ti].notes[ni];
      const std::int32_t s = std::max<std::int32_t>(0, n.startTick);
      const std::int32_t e = s + std::max<std::int32_t>(1, n.durationTicks);
      const double imp = (pinned ? 1000.0 : 0.0) + n.velocity;
      allNotes.push_back(ActiveNoteRef{ti, ni, s, e, imp, true});
    }
  }
  struct Ev {
    std::int32_t tick = 0;
    int type = 0;  // 0 = end, 1 = start
    std::size_t refIdx = 0;
  };
  std::vector<Ev> events;
  events.reserve(allNotes.size() * 2u);
  for (std::size_t i = 0; i < allNotes.size(); ++i) {
    events.push_back(Ev{allNotes[i].start, 1, i});
    events.push_back(Ev{allNotes[i].end, 0, i});
  }
  std::stable_sort(events.begin(), events.end(), [&](const Ev& a, const Ev& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    if (a.type != b.type) return a.type < b.type;
    return allNotes[a.refIdx].importance > allNotes[b.refIdx].importance;
  });

  std::vector<std::size_t> active;
  for (const Ev& ev : events) {
    if (ev.type == 0) {
      active.erase(std::remove(active.begin(), active.end(), ev.refIdx), active.end());
      continue;
    }
    if (!allNotes[ev.refIdx].keep) continue;
    active.push_back(ev.refIdx);
    while (static_cast<int>(active.size()) > maxVoices) {
      std::size_t victimPos = 0;
      double worstImp = std::numeric_limits<double>::max();
      for (std::size_t k = 0; k < active.size(); ++k) {
        if (allNotes[active[k]].importance < worstImp) {
          worstImp = allNotes[active[k]].importance;
          victimPos = k;
        }
      }
      allNotes[active[victimPos]].keep = false;
      active.erase(active.begin() + static_cast<std::ptrdiff_t>(victimPos));
      ++droppedNotesOut;
    }
  }

  for (std::size_t ti = 0; ti < score.tracks.size(); ++ti) {
    std::vector<HubNote> filtered;
    filtered.reserve(score.tracks[ti].notes.size());
    for (std::size_t ni = 0; ni < score.tracks[ti].notes.size(); ++ni) {
      bool keep = true;
      for (const ActiveNoteRef& ref : allNotes) {
        if (ref.trackIdx == ti && ref.noteIdx == ni) {
          keep = ref.keep;
          break;
        }
      }
      if (keep) filtered.push_back(score.tracks[ti].notes[ni]);
    }
    score.tracks[ti].notes = std::move(filtered);
  }
}

void buildSampleInventory(const HubScore& score, const play::AkaoBank* bank,
                          const AdaptationTargetLimits& limits,
                          std::vector<SampleSummary>& summariesOut,
                          std::vector<std::size_t>& loopStartFramesOut,
                          std::uint64_t& sourceSampleBytesOut) {
  summariesOut.clear();
  loopStartFramesOut.clear();
  sourceSampleBytesOut = 0;

  if (bank != nullptr && !bank->articulations.empty()) {
    const std::set<std::size_t> usedArts = collectUsedArticulations(score, *bank);
    summariesOut.resize(bank->articulations.size());
    loopStartFramesOut.resize(bank->articulations.size(), 0);
    for (std::size_t i = 0; i < bank->articulations.size(); ++i) {
      SampleSummary& s = summariesOut[i];
      s.articulationIndex = i;
      std::string name = bank->nameForArticulation(i);
      if (name.empty()) name = "Sample " + std::to_string(i + 1u);
      s.name = std::move(name);
      s.usedByScore = usedArts.count(i) != 0;

      const RawAdpcmSlice slice = extractArticulationAdpcmSlice(*bank, i);
      s.looped = slice.looped;
      s.sourceRateHz = slice.storedRateHz;
      s.targetRateHz = slice.storedRateHz;
      s.sourceFrames = slice.frameCount;
      s.sourceBytes = static_cast<std::uint64_t>(slice.blocks.size());
      sourceSampleBytesOut += s.sourceBytes;
      loopStartFramesOut[i] =
          (slice.looped && slice.loopStartFrame >= 0)
              ? static_cast<std::size_t>(slice.loopStartFrame)
              : 0u;
    }
    detectStereoPairs(*bank, summariesOut);
    return;
  }

  // Fallback: read sample inventory directly from HubScore::samples when no AkaoBank is supplied.
  const std::set<std::string> usedIds = collectUsedSampleIds(score);
  summariesOut.resize(score.samples.size());
  loopStartFramesOut.resize(score.samples.size(), 0);
  for (std::size_t i = 0; i < score.samples.size(); ++i) {
    const HubSample& hs = score.samples[i];
    SampleSummary& s = summariesOut[i];
    s.articulationIndex = i;
    s.name = hs.name.empty() ? hs.id : hs.name;
    s.usedByScore = usedIds.count(hs.id) != 0;
    s.looped = hs.loop.repeat;
    s.sourceRateHz = hs.sampleRate > 0 ? hs.sampleRate : 44100u;
    s.targetRateHz = s.sourceRateHz;
    const std::int64_t frames = sourceFramesFromHubSample(hs);
    s.sourceFrames = frames > 0 ? static_cast<std::size_t>(frames) : 0u;
    s.sourceBytes = hs.encodedBytes;
    if (s.sourceBytes == 0 && s.sourceFrames > 0) {
      s.sourceBytes = estimateBytesForFrames(s.sourceFrames, limits);
    }
    sourceSampleBytesOut += s.sourceBytes;
    loopStartFramesOut[i] = hs.loop.repeat ? hs.loop.start : 0u;
  }
}

void resolveEffectiveSampleOptions(const AdaptationTargetLimits& limits,
                                   const SampleOptimizationOptions& requested,
                                   std::vector<SampleSummary>& summaries,
                                   const std::vector<std::size_t>& decodedLoopStart,
                                   SampleOptimizationOptions& effectiveOut,
                                   std::uint64_t& totalTargetBytesOut) {
  effectiveOut = requested;
  computeEstimatedSamplePlan(limits, effectiveOut, summaries, decodedLoopStart, totalTargetBytesOut);

  if (!effectiveOut.enabled || !effectiveOut.autoFitTargetRam || limits.usableSampleRamBytes == 0) {
    return;
  }

  const std::uint64_t safeCeiling = (limits.usableSampleRamBytes * 95u) / 100u;
  if (totalTargetBytesOut <= safeCeiling) return;

  effectiveOut.stripUnusedSamples = true;
  computeEstimatedSamplePlan(limits, effectiveOut, summaries, decodedLoopStart, totalTargetBytesOut);
  if (totalTargetBytesOut <= safeCeiling) return;

  effectiveOut.foldStereoPairs = true;
  computeEstimatedSamplePlan(limits, effectiveOut, summaries, decodedLoopStart, totalTargetBytesOut);
  if (totalTargetBytesOut <= safeCeiling) return;

  effectiveOut.trimLoopsForRam = true;
  computeEstimatedSamplePlan(limits, effectiveOut, summaries, decodedLoopStart, totalTargetBytesOut);
  if (totalTargetBytesOut <= safeCeiling) return;

  for (const std::uint32_t rate : std::array<std::uint32_t, 6>{32000u, 24000u, 18000u, 14000u, 11025u, 8000u}) {
    if (effectiveOut.globalMaxSampleRateHz == 0 || rate < effectiveOut.globalMaxSampleRateHz) {
      effectiveOut.globalMaxSampleRateHz = rate;
      computeEstimatedSamplePlan(limits, effectiveOut, summaries, decodedLoopStart,
                                 totalTargetBytesOut);
      if (totalTargetBytesOut <= safeCeiling) return;
    }
  }

  for (const std::uint32_t ms : std::array<std::uint32_t, 3>{200u, 100u, 50u}) {
    if (effectiveOut.maxPreLoopMs == 0 || ms < effectiveOut.maxPreLoopMs) {
      effectiveOut.maxPreLoopMs = ms;
      computeEstimatedSamplePlan(limits, effectiveOut, summaries, decodedLoopStart,
                                 totalTargetBytesOut);
      if (totalTargetBytesOut <= safeCeiling) return;
    }
  }
}

[[nodiscard]] std::optional<play::AkaoBank> rebuildOptimizedBank(
    const play::AkaoBank& sourceBank, const AdaptationTargetLimits& limits,
    const SampleOptimizationOptions& smpOpts, std::vector<SampleSummary>& summaries,
    std::size_t& downsampledOut, std::size_t& loopTrimmedOut, std::uint64_t& exactBytesOut,
    std::vector<std::string>& reportOut) {
  play::AkaoBank out = sourceBank;
  out.collections.clear();
  out.spuDest = sourceBank.spuDest > 0 ? sourceBank.spuDest : 0x1010u;
  out.samples.clear();
  out.sampleSize = 0;

  // Shared 16-byte silent END block at offset 0 for stripped articulations so out-of-bounds
  // program indices never occur and total size stays minimal.
  const std::uint32_t silentStubAddr = out.spuDest;
  bool anyStripped = false;
  for (const SampleSummary& s : summaries) {
    if (!s.kept) {
      anyStripped = true;
      break;
    }
  }
  if (anyStripped) {
    out.samples.resize(16u, 0);
    out.samples[1] = 0x01u;  // SPU ADPCM END flag
  }

  exactBytesOut = 0;
  std::map<std::size_t, std::size_t> foldedPartnerMap;
  if (smpOpts.foldStereoPairs) {
    for (std::size_t i = 0; i < summaries.size(); ++i) {
      if (!summaries[i].kept && summaries[i].stereoPairCandidate &&
          summaries[i].stereoPartnerIndex >= 0) {
        const auto partner = static_cast<std::size_t>(summaries[i].stereoPartnerIndex);
        if (partner < summaries.size() && summaries[partner].kept) {
          foldedPartnerMap[i] = partner;
        }
      }
    }
  }

  for (std::size_t i = 0; i < out.articulations.size(); ++i) {
    play::AkaoArticulation& art = out.articulations[i];
    if (i >= summaries.size() || !summaries[i].kept) {
      art.spuStart = silentStubAddr;
      art.spuLoop = silentStubAddr;
      art.sourceBrrBytes = 0;
      art.sourceBrrOffset = 0;
      art.sourceBrrLoop = 0;
      continue;
    }

    SampleSummary& s = summaries[i];
    const RawAdpcmSlice slice = extractArticulationAdpcmSlice(sourceBank, i);
    if (slice.blocks.empty()) {
      art.spuStart = silentStubAddr;
      art.spuLoop = silentStubAddr;
      s.estimatedTargetBytes = 0;
      continue;
    }

    std::vector<std::int16_t> pcm = play::decodeSpuAdpcm(slice.blocks);
    if (pcm.empty()) {
      art.spuStart = silentStubAddr;
      art.spuLoop = silentStubAddr;
      s.estimatedTargetBytes = 0;
      continue;
    }

    const bool looped = slice.looped && slice.loopStartFrame >= 0 &&
                        static_cast<std::size_t>(slice.loopStartFrame) < pcm.size();
    std::size_t loopStart = looped ? static_cast<std::size_t>(slice.loopStartFrame) : 0u;
    const std::uint32_t origRate = slice.storedRateHz > 0 ? slice.storedRateHz : 44100u;

    if (looped && smpOpts.maxPreLoopMs > 0) {
      trimPreLoopPcm(pcm, loopStart, origRate, smpOpts.maxPreLoopMs);
    }
    if (looped && smpOpts.trimLoopsForRam) {
      if (trimLoopBodyWithPeriod(pcm, loopStart, limits.loopBlockSamples)) {
        ++loopTrimmedOut;
      }
    }

    const bool needsRateChange = (s.targetRateHz > 0 && s.targetRateHz != origRate);
    const bool needsResample = needsRateChange || (looped && smpOpts.trimLoopsForRam) ||
                               (looped && smpOpts.maxPreLoopMs > 0);
    std::int64_t signedLoop = looped ? static_cast<std::int64_t>(loopStart) : -1;
    double actualRate = static_cast<double>(origRate);
    play::AdpcmStream encoded;

    if (needsResample) {
      // Encode with PSX 28-sample block alignment when bank lives in PSX SPU ADPCM so the Player
      // sees exact loop wraps, while respecting the user's targetRateHz / SNES 16-sample check.
      const std::size_t alignBlock =
          (limits.loopBlockSamples > 1 && smpOpts.trimLoopsForRam)
              ? std::max<std::size_t>(limits.loopBlockSamples, 16u)
              : play::kPsxSamplesPerBlock;
      applyRateAndAlignmentToPcm(pcm, signedLoop, looped, origRate, s.targetRateHz, alignBlock,
                                 actualRate);
      if (std::abs(actualRate - static_cast<double>(origRate)) > 1.0) {
        ++downsampledOut;
      }
      updatePitchForResampledArticulation(art, origRate, actualRate);
      encoded = play::encodeSpuAdpcm(pcm, looped ? signedLoop : -1);
      if (s.stereoPairCandidate && smpOpts.foldStereoPairs) {
        art.percussionPan = 64;
      }
      s.targetFrames = pcm.size();
      s.targetRateHz = static_cast<std::uint32_t>(std::lround(actualRate));
      s.estimatedTargetBytes = (limits.sampleEncoding == "brr")
                                   ? estimateBytesForFrames(pcm.size(), limits)
                                   : static_cast<std::uint64_t>(encoded.blocks.size());
      exactBytesOut += s.estimatedTargetBytes;
    } else {
      encoded.blocks.assign(slice.blocks.begin(), slice.blocks.end());
      encoded.looped = looped;
      encoded.loopBlock =
          looped ? static_cast<std::size_t>(slice.loopStartFrame) / play::kPsxSamplesPerBlock : 0u;
      if (s.stereoPairCandidate && smpOpts.foldStereoPairs) {
        art.percussionPan = 64;
      }
      s.targetFrames = slice.frameCount;
      s.estimatedTargetBytes = (limits.sampleEncoding == "brr")
                                   ? estimateBytesForFrames(slice.frameCount, limits)
                                   : static_cast<std::uint64_t>(encoded.blocks.size());
      exactBytesOut += s.estimatedTargetBytes;
    }

    art.spuStart = out.spuDest + static_cast<std::uint32_t>(out.samples.size());
    art.spuLoop = encoded.looped
                      ? art.spuStart + static_cast<std::uint32_t>(encoded.loopBlock * 16u)
                      : art.spuStart;
    out.samples.insert(out.samples.end(), encoded.blocks.begin(), encoded.blocks.end());
  }

  for (const auto& [rightIdx, leftIdx] : foldedPartnerMap) {
    if (rightIdx < out.articulations.size() && leftIdx < out.articulations.size()) {
      const play::AkaoArticulation& leftArt = out.articulations[leftIdx];
      play::AkaoArticulation& rightArt = out.articulations[rightIdx];
      rightArt.spuStart = leftArt.spuStart;
      rightArt.spuLoop = leftArt.spuLoop;
      rightArt.unityKey = leftArt.unityKey;
      rightArt.fineTuneCents = leftArt.fineTuneCents;
      rightArt.storedRateHz = leftArt.storedRateHz;
      rightArt.percussionPan = 64;
      rightArt.sourceBrrBytes = 0;
      rightArt.sourceBrrOffset = 0;
      rightArt.sourceBrrLoop = 0;
    }
  }

  if (out.samples.empty()) {
    out.samples.resize(16u, 0);
    out.samples[1] = 0x01u;
  }
  out.sampleSize = static_cast<std::uint32_t>(out.samples.size());
  reportOut.push_back("Sample bank rebuilt: " + std::to_string(out.samples.size()) +
                      " SPU ADPCM bytes (estimated target footprint: " +
                      std::to_string(exactBytesOut) + " bytes)");
  return out;
}

}  // namespace

namespace {

enum class HardwareTier : int {
  Unknown = 0,
  Nes = 1,       // NES 2A03 APU (5 voices, synthetic)
  Snes = 2,      // SNES S-DSP (8 voices, 64 KiB ARAM, BRR, monophonic tracks)
  Ps1 = 3,       // PS1 SPU (24 voices, 512 KiB RAM, PSX ADPCM, monophonic tracks)
  N64 = 4,       // N64 RSP (ROM-backed, note pool, VADPCM)
  Ps2 = 4,       // PS2 SPU2 (48 voices, 2 MiB RAM, PSX ADPCM)
  GameCube = 5,  // GameCube / Wii DSP (64+ voices, 16 MiB ARAM, polyphonic tracks, ADPCM4)
  Genesis = 3,   // Genesis / Mega Drive family (FM + PSG + optional CD / 32X chips)
  Host = 6,      // Software mixer / PC / MIDI / IT / NDS (unlimited voices/RAM)
};

[[nodiscard]] HardwareTier hardwareTierForDriver(std::string_view driverId) {
  const std::string lower = normalizeLowerAscii(driverId);
  if (lower.empty()) return HardwareTier::Unknown;
  if (const config::MusicSystemDriver* drv = config::driverById(lower); drv != nullptr) {
    switch (config::playbackProfileForVersion(drv->akaoVersion).engine) {
      case config::PlaybackEngine::NesApu: return HardwareTier::Nes;
      case config::PlaybackEngine::Sdsp: return HardwareTier::Snes;
      case config::PlaybackEngine::PsxSpu: return HardwareTier::Ps1;
      case config::PlaybackEngine::N64Audio: return HardwareTier::N64;
      case config::PlaybackEngine::Spu2: return HardwareTier::Ps2;
      case config::PlaybackEngine::GcDsp: return HardwareTier::GameCube;
      case config::PlaybackEngine::SoftwareMixer: return HardwareTier::Host;
      case config::PlaybackEngine::Genesis: return HardwareTier::Genesis;
    }
  }
  if (lower == "nes" || lower == "ff1" || lower == "ff2" || lower == "ff3") {
    return HardwareTier::Nes;
  }
  if (lower == "lufia" || lower == "lufia1" || lower == "lufia2" || lower == "snes" ||
      lower == "spc" || lower == "nspc" || lower == "ninspc" || lower == "suzuki") {
    return HardwareTier::Snes;
  }
  if (lower == "psx" || lower == "ps1") {
    return HardwareTier::Ps1;
  }
  if (lower == "n64" || lower == "z64" || lower == "usf" || lower == "oot" || lower == "mm") {
    return HardwareTier::N64;
  }
  if (lower == "ps2" || lower == "ffx") {
    return HardwareTier::Ps2;
  }
  if (lower == "gc" || lower == "wii" || lower == "wiishop" || lower == "jaudio") {
    return HardwareTier::GameCube;
  }
  if (lower == "midi" || lower == "mid" || lower == "it" || lower == "sf2" ||
      lower == "nds" || lower == "nitro" || lower == "2sf") {
    return HardwareTier::Host;
  }
  if (lower == "genesis" || lower == "segacd" || lower == "genesis32x" || lower == "segacd32x" ||
      lower == "md" || lower == "mega-drive" || lower == "32x") {
    return HardwareTier::Genesis;
  }
  return HardwareTier::Unknown;
}

}  // namespace

bool isHardwareDowngrade(std::string_view sourceDriverId, std::string_view targetDriverId) {
  if (sourceDriverId.empty() || targetDriverId.empty()) return true;
  const HardwareTier sourceTier = hardwareTierForDriver(sourceDriverId);
  const HardwareTier targetTier = hardwareTierForDriver(targetDriverId);
  if (sourceTier == HardwareTier::Unknown || targetTier == HardwareTier::Unknown) return true;
  return static_cast<int>(sourceTier) > static_cast<int>(targetTier);
}

AdaptationTargetLimits targetLimitsForDriver(std::string_view targetDriverId) {
  AdaptationTargetLimits limits;
  limits.targetDriverId = std::string(targetDriverId);

  const config::MusicSystemDriver* drv = config::driverById(targetDriverId);
  const config::PlaybackProfile prof = config::playbackProfileForDriver(targetDriverId);
  const config::TargetVoiceBudget vBudget = config::targetVoiceBudget(targetDriverId);
  const TargetBankBudget bBudget = targetBankBudget(targetDriverId);

  limits.maxVoices = std::max(vBudget.voices, prof.voices);
  limits.maxTracks = vBudget.maxTracks > 0
                         ? vBudget.maxTracks
                         : ((vBudget.oneToOne && limits.maxVoices > 0) ? limits.maxVoices : 0);
  limits.oneToOneVoiceMap = vBudget.oneToOne;
  limits.supportsMultisample = driverSupportsNativeMultisample(targetDriverId);

  if (drv != nullptr) {
    limits.monophonicTracks =
        (prof.engine == config::PlaybackEngine::PsxSpu ||
         prof.engine == config::PlaybackEngine::Spu2 ||
         prof.engine == config::PlaybackEngine::Sdsp ||
         prof.engine == config::PlaybackEngine::NesApu ||
         prof.engine == config::PlaybackEngine::N64Audio ||
         drv->akaoVersion == config::AkaoVersion::ImpulseTracker);
  } else {
    const std::string lower = normalizeLowerAscii(targetDriverId);
    const bool polyTarget =
        (lower == "midi" || lower == "mid" || lower == "sf2" || lower == "gc" ||
         lower == "wii" || lower == "wiishop" || lower == "jaudio" ||
         lower == "nds" || lower == "nitro" || lower == "2sf");
    limits.monophonicTracks = !polyTarget;
  }

  limits.totalSampleRamBytes =
      bBudget.known ? bBudget.budgetBytes : static_cast<std::uint64_t>(prof.sampleBytes);
  limits.ramUnit = !bBudget.unit.empty() ? bBudget.unit : std::string(prof.engineLabel);
  limits.sampleEncoding = bBudget.targetEncoding;

  switch (prof.sampleFormat) {
    case config::PlaybackSampleFormat::Brr:
      limits.loopBlockSamples = 16u;
      limits.bytesPerBlock = 9u;
      limits.maxNativeSampleRateHz = 32000u;
      if (limits.totalSampleRamBytes == 0) limits.totalSampleRamBytes = 64u * 1024u;
      limits.usableSampleRamBytes = 56u * 1024u;
      if (limits.sampleEncoding.empty()) limits.sampleEncoding = "brr";
      break;
    case config::PlaybackSampleFormat::PsxAdpcm:
      limits.loopBlockSamples = play::kPsxSamplesPerBlock;
      limits.bytesPerBlock = 16u;
      limits.maxNativeSampleRateHz = 44100u;
      limits.usableSampleRamBytes = (limits.totalSampleRamBytes >= 2u * 1024u * 1024u)
                                        ? (1984u * 1024u)
                                        : (limits.totalSampleRamBytes > 0 ? 480u * 1024u : 0u);
      if (limits.sampleEncoding.empty()) limits.sampleEncoding = "psx_adpcm";
      break;
    case config::PlaybackSampleFormat::Vadpcm:
      limits.loopBlockSamples = play::kN64VadpcmSamplesPerBlock;
      limits.bytesPerBlock = 9u;
      limits.maxNativeSampleRateHz = 32000u;
      limits.usableSampleRamBytes = 0u;
      if (limits.sampleEncoding.empty()) limits.sampleEncoding = "vadpcm";
      break;
    case config::PlaybackSampleFormat::GcAdpcm4:
      limits.loopBlockSamples = play::kGcAdpcm4SamplesPerBlock;
      limits.bytesPerBlock = 8u;
      limits.maxNativeSampleRateHz = 48000u;
      limits.usableSampleRamBytes = limits.totalSampleRamBytes;
      if (limits.sampleEncoding.empty()) limits.sampleEncoding = "gc_adpcm4";
      break;
    case config::PlaybackSampleFormat::Synthetic:
      limits.loopBlockSamples = 1u;
      limits.bytesPerBlock = 0u;
      limits.maxNativeSampleRateHz = 44100u;
      limits.usableSampleRamBytes = 0u;
      limits.sampleEncoding = "synthetic";
      break;
    case config::PlaybackSampleFormat::Pcm16:
    default:
      limits.loopBlockSamples = 1u;
      limits.bytesPerBlock = 2u;
      limits.maxNativeSampleRateHz = 48000u;
      limits.usableSampleRamBytes = 0u;
      if (limits.sampleEncoding.empty()) limits.sampleEncoding = "pcm_s16";
      break;
  }

  return limits;
}

AdaptationAnalysis analyzeAdaptation(const HubScore& score, const play::AkaoBank* bank,
                                     std::string_view targetDriverId) {
  AdaptationAnalysis a;
  a.limits = targetLimitsForDriver(targetDriverId);
  a.sourceTrackCount = static_cast<int>(score.tracks.size());

  const HubPolyphony poly = hubPeakPolyphony(score);
  a.sourcePeakPolyphony = poly.peakNotes;
  a.peakTick = poly.peakTick;

  const bool downgrade = isHardwareDowngrade(score.provenance.sourceDriver, targetDriverId);
  const bool sameDriver = !score.provenance.sourceDriver.empty() &&
                          normalizeLowerAscii(score.provenance.sourceDriver) ==
                              normalizeLowerAscii(targetDriverId);

  HubScore bakedPreview = score;
  if (downgrade && !a.limits.supportsMultisample) {
    const MultiSampleBakeResult bake = bakeMultiSampleInstrumentsForTarget(score, targetDriverId);
    if (bake.applied && (bake.splitInstruments > 0 || bake.programChangesInserted > 0)) {
      a.needsMultisampleBake = true;
      bakedPreview = bake.score;
      a.warnings.push_back("Target '" + a.limits.targetDriverId +
                           "' uses single-sample programs; " +
                           std::to_string(bake.splitInstruments) +
                           " multi-sample instrument(s) need sequence program-change baking.");
    }
  }

  a.tracks.reserve(bakedPreview.tracks.size());
  for (std::size_t ti = 0; ti < bakedPreview.tracks.size(); ++ti) {
    const HubTrack& t = bakedPreview.tracks[ti];
    TrackSummary ts;
    ts.trackIndex = static_cast<int>(ti);
    ts.trackId = t.id;
    ts.name = t.name.empty() ? ("Track " + std::to_string(ti + 1u)) : t.name;
    ts.voiceKind = t.voiceKind;
    ts.noteCount = t.notes.size();
    ts.peakPolyphony = trackPeakPolyphony(t);
    ts.hasChords = ts.peakPolyphony > 1;
    ts.primaryProgram = activeProgramAtTick(t, 0);

    double velSum = 0.0;
    std::int32_t minTick = std::numeric_limits<std::int32_t>::max();
    std::int32_t maxTick = 0;
    for (const HubNote& n : t.notes) {
      velSum += n.velocity;
      minTick = std::min(minTick, std::max<std::int32_t>(0, n.startTick));
      maxTick = std::max(maxTick, n.startTick + std::max<std::int32_t>(1, n.durationTicks));
    }
    ts.avgVelocity = t.notes.empty() ? 1.0 : velSum / static_cast<double>(t.notes.size());
    ts.firstTick = t.notes.empty() ? 0 : minTick;
    ts.lastTick = maxTick;

    a.totalSourceNotes += ts.noteCount;
    if (ts.hasChords) ++a.polyphonicTrackCount;
    a.naiveSplitLaneCount += std::max(1, ts.peakPolyphony);
    a.tracks.push_back(std::move(ts));
  }

  if (!sameDriver && a.limits.monophonicTracks && a.polyphonicTrackCount > 0) {
    a.needsChordAdaptation = true;
    a.warnings.push_back(std::to_string(a.polyphonicTrackCount) +
                         " track(s) contain overlapping chord notes (naive mono split expands " +
                         std::to_string(a.sourceTrackCount) + " tracks into " +
                         std::to_string(a.naiveSplitLaneCount) + " lanes; global simultaneous peak is " +
                         std::to_string(a.sourcePeakPolyphony) + ").");
  }

  const int trackCap = a.limits.maxTracks;
  const int voiceCap = a.limits.maxVoices;
  if ((downgrade || a.needsChordAdaptation) &&
      ((trackCap > 0 && (a.sourceTrackCount > trackCap ||
                         (a.limits.monophonicTracks && a.naiveSplitLaneCount > trackCap))) ||
       (voiceCap > 0 && a.sourcePeakPolyphony > voiceCap))) {
    a.needsTrackDownmix = true;
    a.warnings.push_back("Target supports up to " +
                         (trackCap > 0 ? std::to_string(trackCap) : std::string("unlimited")) +
                         " tracks / " +
                         (voiceCap > 0 ? std::to_string(voiceCap) : std::string("unlimited")) +
                         " voices; track consolidation or voice downmixing is needed.");
  }

  std::vector<std::size_t> loopStarts;
  buildSampleInventory(bakedPreview, bank, a.limits, a.samples, loopStarts, a.sourceSampleBytes);
  SampleOptimizationOptions dryRunOpts;
  dryRunOpts.enabled = false;
  computeEstimatedSamplePlan(a.limits, dryRunOpts, a.samples, loopStarts,
                             a.estimatedTargetSampleBytes);

  if (downgrade && a.limits.usableSampleRamBytes > 0 &&
      a.estimatedTargetSampleBytes > a.limits.usableSampleRamBytes) {
    a.needsSampleOptimization = true;
    a.warnings.push_back("Estimated sample footprint (" +
                         std::to_string(a.estimatedTargetSampleBytes / 1024u) +
                         " KiB) exceeds usable " + a.limits.ramUnit + " (" +
                         std::to_string(a.limits.usableSampleRamBytes / 1024u) + " KiB).");
  }

  a.needsAnyAdaptation = a.needsMultisampleBake || a.needsChordAdaptation ||
                         a.needsTrackDownmix || a.needsSampleOptimization;
  return a;
}

AdaptationOptions recommendedAdaptationOptions(const AdaptationAnalysis& analysis) {
  AdaptationOptions opts;
  opts.chordPolicy = ChordPolicy::SplitVoiceLeading;
  opts.overflowPolicy = OverflowPolicy::ConsolidateFreeGaps;
  opts.arpStepTicks = 3;
  opts.bakeMultisamples = analysis.needsMultisampleBake || !analysis.limits.supportsMultisample;
  opts.insertProgramChangesOnMerge = true;
  opts.trackPriorities.assign(analysis.tracks.size(), TrackPriority::Auto);
  if (analysis.needsSampleOptimization) {
    opts.samples.enabled = true;
    opts.samples.stripUnusedSamples = true;
    opts.samples.autoFitTargetRam = true;
  }
  return opts;
}

AdaptationResult applyAdaptation(const HubScore& source, const play::AkaoBank* sourceBank,
                                 std::string_view targetDriverId,
                                 const AdaptationOptions& options) {
  AdaptationResult result;
  const AdaptationTargetLimits limits = targetLimitsForDriver(targetDriverId);

  HubScore working = source;
  if (options.bakeMultisamples && !limits.supportsMultisample) {
    const MultiSampleBakeResult bake = bakeMultiSampleInstrumentsForTarget(working, targetDriverId);
    if (bake.applied) {
      working = bake.score;
      result.programChangesInserted += bake.programChangesInserted;
      for (const std::string& line : bake.diagnostics) {
        result.report.push_back(line);
      }
    }
  }

  std::size_t droppedNotes = 0;
  std::vector<AdaptedLane> lanes;
  lanes.reserve(working.tracks.size() * 2u);
  for (std::size_t ti = 0; ti < working.tracks.size(); ++ti) {
    const TrackPriority prio =
        ti < options.trackPriorities.size() ? options.trackPriorities[ti] : TrackPriority::Auto;
    std::vector<AdaptedLane> expanded =
        expandTrackToLanes(working.tracks[ti], static_cast<int>(ti), prio, limits, options,
                           droppedNotes);
    for (AdaptedLane& l : expanded) lanes.push_back(std::move(l));
  }

  if (options.chordPolicy != ChordPolicy::KeepHighest &&
      options.chordPolicy != ChordPolicy::KeepLowest &&
      options.chordPolicy != ChordPolicy::Arpeggiate &&
      lanes.size() > working.tracks.size()) {
    result.report.push_back("Split polyphonic chords into " + std::to_string(lanes.size()) +
                            " monophonic lanes across " +
                            std::to_string(working.tracks.size()) + " source track(s)");
  }

  int effectiveCeiling = 0;
  if (limits.maxTracks > 0 && limits.maxVoices > 0) {
    effectiveCeiling = limits.oneToOneVoiceMap ? std::min(limits.maxTracks, limits.maxVoices)
                                               : limits.maxTracks;
  } else if (limits.maxTracks > 0) {
    effectiveCeiling = limits.maxTracks;
  } else if (limits.maxVoices > 0 && limits.monophonicTracks) {
    effectiveCeiling = limits.maxVoices;
  }

  std::vector<SlotState> slots;
  if (effectiveCeiling <= 0 || static_cast<int>(lanes.size()) <= effectiveCeiling) {
    slots.resize(lanes.size());
    for (std::size_t i = 0; i < lanes.size(); ++i) {
      mergeWholeLaneIntoSlot(slots[i], lanes[i], options.insertProgramChangesOnMerge,
                             result.programChangesInserted);
    }
  } else {
    // Partition into Pinned vs Auto/Merge lanes.
    std::vector<std::size_t> pinnedIdx;
    std::vector<std::size_t> flexIdx;
    for (std::size_t i = 0; i < lanes.size(); ++i) {
      if (lanes[i].priority == TrackPriority::Pin) {
        pinnedIdx.push_back(i);
      } else {
        flexIdx.push_back(i);
      }
    }

    auto laneImportance = [&](std::size_t idx) {
      const AdaptedLane& l = lanes[idx];
      const double prioBoost = (l.priority == TrackPriority::Pin) ? 1e9
                               : (l.priority == TrackPriority::Merge ? -50.0 : 0.0);
      const double percBoost = (l.voiceKind == "percussion") ? 20.0 : 0.0;
      const double countScore = std::log2(2.0 + static_cast<double>(l.notes.size())) * 8.0;
      return prioBoost + percBoost + countScore + l.avgVelocity * 10.0;
    };

    if (options.overflowPolicy == OverflowPolicy::TruncateExtraTracks) {
      std::vector<std::size_t> order = pinnedIdx;
      order.insert(order.end(), flexIdx.begin(), flexIdx.end());
      const std::size_t keepCount =
          std::min<std::size_t>(order.size(), static_cast<std::size_t>(effectiveCeiling));
      slots.resize(keepCount);
      for (std::size_t i = 0; i < keepCount; ++i) {
        mergeWholeLaneIntoSlot(slots[i], lanes[order[i]], options.insertProgramChangesOnMerge,
                               result.programChangesInserted);
      }
      for (std::size_t i = keepCount; i < order.size(); ++i) {
        droppedNotes += lanes[order[i]].notes.size();
      }
      result.report.push_back("Truncated " + std::to_string(order.size() - keepCount) +
                              " overflow lane(s) beyond " + std::to_string(effectiveCeiling));
    } else if (options.overflowPolicy == OverflowPolicy::StealQuietest) {
      std::stable_sort(flexIdx.begin(), flexIdx.end(), [&](std::size_t a, std::size_t b) {
        return laneImportance(a) > laneImportance(b);
      });
      std::vector<std::size_t> keep = pinnedIdx;
      keep.insert(keep.end(), flexIdx.begin(), flexIdx.end());
      const std::size_t slotCount =
          std::min<std::size_t>(keep.size(), static_cast<std::size_t>(effectiveCeiling));
      slots.resize(slotCount);
      for (std::size_t i = 0; i < slotCount; ++i) {
        mergeWholeLaneIntoSlot(slots[i], lanes[keep[i]], options.insertProgramChangesOnMerge,
                               result.programChangesInserted);
      }
      // Try packing remaining notes into non-overlapping free gaps before dropping quietest.
      std::vector<ScheduledLaneNote> leftover;
      for (std::size_t i = slotCount; i < keep.size(); ++i) {
        const AdaptedLane& l = lanes[keep[i]];
        for (const HubNote& n : l.notes) {
          ScheduledLaneNote item;
          item.note = n;
          item.sourceTrackIndex = l.sourceTrackIndex;
          const HubProgramChange pc = activeProgramChangeAtTick(l.programs, n.startTick);
          item.program = pc.program;
          item.instrumentId = pc.instrumentId;
          item.voiceKind = l.voiceKind;
          item.priority = l.priority;
          item.volumeAtNote = sampleControlAtTick(l.controls, HubLevelParam::Volume, n.startTick, -1.0);
          item.expressionAtNote =
              sampleControlAtTick(l.controls, HubLevelParam::Expression, n.startTick, -1.0);
          item.panAtNote = sampleControlAtTick(l.controls, HubLevelParam::Pan, n.startTick, -2.0);
          leftover.push_back(std::move(item));
        }
      }
      std::stable_sort(leftover.begin(), leftover.end(),
                       [](const ScheduledLaneNote& a, const ScheduledLaneNote& b) {
                         if (a.note.startTick != b.note.startTick) {
                           return a.note.startTick < b.note.startTick;
                         }
                         return a.note.velocity > b.note.velocity;
                       });
      for (const ScheduledLaneNote& item : leftover) {
        const std::int32_t s = item.note.startTick;
        const std::int32_t e = s + std::max<std::int32_t>(1, item.note.durationTicks);
        std::size_t bestSlot = slots.size();
        for (std::size_t si = 0; si < slots.size(); ++si) {
          if (slots[si].pinned) continue;
          if (!laneHasIntervalConflict(slots[si].track.notes, s, e)) {
            bestSlot = si;
            if (slots[si].lastProgram == item.program) break;
          }
        }
        if (bestSlot < slots.size()) {
          emitNoteIntoSlot(slots[bestSlot], item, options.insertProgramChangesOnMerge,
                           result.programChangesInserted);
          ++result.mergedLanes;
        } else {
          ++droppedNotes;
        }
      }
      result.report.push_back("Downmixed " + std::to_string(lanes.size()) + " lanes to " +
                              std::to_string(slots.size()) + " tracks via StealQuietest");
    } else {
      // ConsolidateFreeGaps: pack pinned first, then greedy whole-lane non-overlapping fit, then
      // note-level free-gap packing with HubProgramChange injection on instrument switches.
      std::stable_sort(flexIdx.begin(), flexIdx.end(), [&](std::size_t a, std::size_t b) {
        return lanes[a].notes.size() > lanes[b].notes.size();
      });
      const std::size_t cap = static_cast<std::size_t>(effectiveCeiling);
      const std::size_t pinnedUse = std::min(pinnedIdx.size(), cap);
      for (std::size_t i = 0; i < pinnedUse; ++i) {
        SlotState ss;
        mergeWholeLaneIntoSlot(ss, lanes[pinnedIdx[i]], options.insertProgramChangesOnMerge,
                               result.programChangesInserted);
        slots.push_back(std::move(ss));
      }
      for (std::size_t i = pinnedUse; i < pinnedIdx.size(); ++i) {
        droppedNotes += lanes[pinnedIdx[i]].notes.size();
      }

      std::vector<std::size_t> remainingFlex;
      for (const std::size_t li : flexIdx) {
        if (slots.size() < cap) {
          SlotState ss;
          mergeWholeLaneIntoSlot(ss, lanes[li], options.insertProgramChangesOnMerge,
                                 result.programChangesInserted);
          slots.push_back(std::move(ss));
          continue;
        }
        // Try whole-lane fit into an existing non-pinned slot.
        std::size_t matchSlot = slots.size();
        for (std::size_t si = 0; si < slots.size(); ++si) {
          if (slots[si].pinned) continue;
          if (wholeLaneFitsInSlot(slots[si].track, lanes[li])) {
            matchSlot = si;
            if (slots[si].lastProgram == lanes[li].primaryProgram) break;
          }
        }
        if (matchSlot < slots.size()) {
          mergeWholeLaneIntoSlot(slots[matchSlot], lanes[li], options.insertProgramChangesOnMerge,
                                 result.programChangesInserted);
          ++result.mergedLanes;
        } else {
          remainingFlex.push_back(li);
        }
      }

      // Phase 2: note-level free-gap packing for remaining overflow lanes.
      std::vector<ScheduledLaneNote> remNotes;
      for (const std::size_t li : remainingFlex) {
        const AdaptedLane& l = lanes[li];
        for (const HubNote& n : l.notes) {
          ScheduledLaneNote item;
          item.note = n;
          item.sourceTrackIndex = l.sourceTrackIndex;
          const HubProgramChange pc = activeProgramChangeAtTick(l.programs, n.startTick);
          item.program = pc.program;
          item.instrumentId = pc.instrumentId;
          item.voiceKind = l.voiceKind;
          item.priority = l.priority;
          item.volumeAtNote = sampleControlAtTick(l.controls, HubLevelParam::Volume, n.startTick, -1.0);
          item.expressionAtNote =
              sampleControlAtTick(l.controls, HubLevelParam::Expression, n.startTick, -1.0);
          item.panAtNote = sampleControlAtTick(l.controls, HubLevelParam::Pan, n.startTick, -2.0);
          remNotes.push_back(std::move(item));
        }
      }
      std::stable_sort(remNotes.begin(), remNotes.end(),
                       [](const ScheduledLaneNote& a, const ScheduledLaneNote& b) {
                         if (a.note.startTick != b.note.startTick) {
                           return a.note.startTick < b.note.startTick;
                         }
                         return a.note.velocity > b.note.velocity;
                       });
      std::size_t packedNotes = 0;
      for (const ScheduledLaneNote& item : remNotes) {
        const std::int32_t s = item.note.startTick;
        const std::int32_t e = s + std::max<std::int32_t>(1, item.note.durationTicks);
        std::size_t bestSlot = slots.size();
        int bestScore = -1000000;
        for (std::size_t si = 0; si < slots.size(); ++si) {
          if (slots[si].pinned) continue;
          if (laneHasIntervalConflict(slots[si].track.notes, s, e)) continue;
          int score = 0;
          if (slots[si].lastProgram == item.program) score += 100;
          if (slots[si].lastSourceTrack == item.sourceTrackIndex) score += 50;
          if (slots[si].track.voiceKind == item.voiceKind) score += 20;
          if (score > bestScore) {
            bestScore = score;
            bestSlot = si;
          }
        }
        if (bestSlot < slots.size()) {
          emitNoteIntoSlot(slots[bestSlot], item, options.insertProgramChangesOnMerge,
                           result.programChangesInserted);
          ++packedNotes;
        } else {
          ++droppedNotes;
        }
      }
      if (packedNotes > 0) ++result.mergedLanes;
      result.report.push_back("Consolidated " + std::to_string(lanes.size()) + " lanes into " +
                              std::to_string(slots.size()) + " tracks (inserted " +
                              std::to_string(result.programChangesInserted) +
                              " program change(s) on merged tracks)");
    }
  }

  result.score = working;
  result.score.tracks.clear();
  result.score.tracks.reserve(slots.size());
  std::vector<bool> outPinned;
  outPinned.reserve(slots.size());
  for (std::size_t i = 0; i < slots.size(); ++i) {
    sortTrackChronologically(slots[i].track);
    slots[i].track.id = static_cast<int>(i);
    if (slots[i].track.name.empty()) {
      slots[i].track.name = "Track " + std::to_string(i + 1u);
    }
    result.score.tracks.push_back(std::move(slots[i].track));
    outPinned.push_back(slots[i].pinned);
  }

  pruneVoiceOverflowGlobal(result.score, outPinned, limits.maxVoices, droppedNotes);

  std::size_t keptNotes = 0;
  for (const HubTrack& t : result.score.tracks) keptNotes += t.notes.size();
  result.keptNotes = keptNotes;
  result.droppedNotes = droppedNotes;
  result.outputTrackCount = static_cast<int>(result.score.tracks.size());
  result.outputPeakPolyphony = hubPeakPolyphony(result.score).peakNotes;
  result.fitsTrackLimit = (limits.maxTracks <= 0 || result.outputTrackCount <= limits.maxTracks);
  result.fitsVoiceLimit = (limits.maxVoices <= 0 || result.outputPeakPolyphony <= limits.maxVoices);

  // Sample & RAM analysis + optional bank rebuild.
  std::vector<SampleSummary> summaries;
  std::vector<std::size_t> loopStarts;
  std::uint64_t sourceSampleBytes = 0;
  buildSampleInventory(result.score, sourceBank, limits, summaries, loopStarts, sourceSampleBytes);

  SampleOptimizationOptions effSampleOpts;
  resolveEffectiveSampleOptions(limits, options.samples, summaries, loopStarts, effSampleOpts,
                                result.estimatedTargetSampleBytes);

  if (options.samples.enabled && options.samples.buildOptimizedBank && sourceBank != nullptr &&
      !sourceBank->articulations.empty()) {
    result.optimizedBank = rebuildOptimizedBank(
        *sourceBank, limits, effSampleOpts, summaries, result.samplesDownsampled,
        result.samplesLoopTrimmed, result.estimatedTargetSampleBytes, result.report);
  } else {
    for (const SampleSummary& s : summaries) {
      if (s.kept && s.targetRateHz < s.sourceRateHz) ++result.samplesDownsampled;
    }
  }

  for (const SampleSummary& s : summaries) {
    if (s.kept) {
      ++result.samplesKept;
    } else {
      ++result.samplesStripped;
    }
  }

  result.fitsRamLimit = (limits.usableSampleRamBytes == 0 ||
                         result.estimatedTargetSampleBytes <= limits.usableSampleRamBytes);
  result.sampleSummaries = std::move(summaries);

  if (droppedNotes > 0) {
    result.report.push_back("Dropped " + std::to_string(droppedNotes) +
                            " note(s) to satisfy target track/voice limits");
  } else {
    result.report.push_back("All " + std::to_string(result.keptNotes) +
                            " note(s) preserved cleanly in " +
                            std::to_string(result.outputTrackCount) + " output track(s)");
  }

  return result;
}

}  // namespace akseq::hub
