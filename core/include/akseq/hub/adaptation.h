#pragma once

#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::hub {

enum class ChordPolicy : std::uint8_t {
  SplitVoiceLeading = 0,
  SplitPerTrack,
  KeepHighest,
  KeepLowest,
  Arpeggiate,
};

enum class TrackPriority : std::uint8_t {
  Auto = 0,
  Pin,
  Merge,
  Drop,
};

enum class OverflowPolicy : std::uint8_t {
  ConsolidateFreeGaps = 0,
  StealQuietest,
  TruncateExtraTracks,
};

struct AdaptationTargetLimits {
  std::string targetDriverId;
  int maxTracks = 0;  // 0 = no architectural limit
  int maxVoices = 0;  // 0 = unknown / host software mixer
  bool monophonicTracks = true;
  bool oneToOneVoiceMap = true;
  bool supportsMultisample = false;
  std::uint64_t totalSampleRamBytes = 0;
  std::uint64_t usableSampleRamBytes = 0;  // subtracts sequence/driver/echo headroom where known
  std::string ramUnit;
  std::string sampleEncoding;
  std::size_t loopBlockSamples = 28;
  std::size_t bytesPerBlock = 16;
  std::uint32_t maxNativeSampleRateHz = 44100;
};

struct SampleOptimizationOptions {
  bool enabled = false;
  bool stripUnusedSamples = true;
  std::uint32_t globalMaxSampleRateHz = 0;  // 0 = keep source rate
  std::uint32_t maxPreLoopMs = 0;           // 0 = keep full pre-loop attack
  bool trimLoopsForRam = false;
  bool foldStereoPairs = false;
  bool autoFitTargetRam = false;
  std::map<std::size_t, std::uint32_t> perSampleMaxRateHz;
  std::set<std::size_t> excludedSamples;
  // False during live UI estimation/preview to avoid slow SPU ADPCM re-encoding on every click.
  // Set true on final Apply / export / test runs to emit an updated AkaoBank.
  bool buildOptimizedBank = false;
};

struct AdaptationOptions {
  ChordPolicy chordPolicy = ChordPolicy::SplitVoiceLeading;
  OverflowPolicy overflowPolicy = OverflowPolicy::ConsolidateFreeGaps;
  int arpStepTicks = 3;
  bool bakeMultisamples = true;
  bool insertProgramChangesOnMerge = true;
  std::vector<TrackPriority> trackPriorities;  // indexed by source track index; missing -> Auto
  SampleOptimizationOptions samples;
};

struct TrackSummary {
  int trackIndex = 0;
  int trackId = 0;
  std::string name;
  std::string voiceKind;
  std::size_t noteCount = 0;
  int peakPolyphony = 0;
  bool hasChords = false;
  int primaryProgram = -1;
  double avgVelocity = 1.0;
  std::int32_t firstTick = 0;
  std::int32_t lastTick = 0;
};

struct SampleSummary {
  std::size_t articulationIndex = 0;
  std::string name;
  bool usedByScore = false;
  bool kept = true;
  bool looped = false;
  std::uint32_t sourceRateHz = 44100;
  std::uint32_t targetRateHz = 44100;
  std::size_t sourceFrames = 0;
  std::size_t targetFrames = 0;
  std::uint64_t sourceBytes = 0;
  std::uint64_t estimatedTargetBytes = 0;
  bool stereoPairCandidate = false;
  int stereoPartnerIndex = -1;
};

struct AdaptationAnalysis {
  AdaptationTargetLimits limits;
  int sourceTrackCount = 0;
  int naiveSplitLaneCount = 0;
  int sourcePeakPolyphony = 0;
  std::int32_t peakTick = 0;
  int polyphonicTrackCount = 0;
  std::size_t totalSourceNotes = 0;
  bool needsMultisampleBake = false;
  bool needsChordAdaptation = false;
  bool needsTrackDownmix = false;
  bool needsSampleOptimization = false;
  bool needsAnyAdaptation = false;
  std::uint64_t sourceSampleBytes = 0;
  std::uint64_t estimatedTargetSampleBytes = 0;
  std::vector<TrackSummary> tracks;
  std::vector<SampleSummary> samples;
  std::vector<std::string> warnings;
};

struct AdaptationResult {
  HubScore score;
  std::optional<play::AkaoBank> optimizedBank;
  int outputTrackCount = 0;
  int outputPeakPolyphony = 0;
  std::size_t keptNotes = 0;
  std::size_t droppedNotes = 0;
  std::size_t mergedLanes = 0;
  std::size_t programChangesInserted = 0;
  std::size_t samplesKept = 0;
  std::size_t samplesStripped = 0;
  std::size_t samplesDownsampled = 0;
  std::size_t samplesLoopTrimmed = 0;
  std::uint64_t estimatedTargetSampleBytes = 0;
  bool fitsTrackLimit = true;
  bool fitsVoiceLimit = true;
  bool fitsRamLimit = true;
  std::vector<SampleSummary> sampleSummaries;
  std::vector<std::string> report;
};

/// Returns true when converting from `sourceDriverId` to `targetDriverId` downgrades to a lower-end
/// hardware tier (e.g. PS1/GC/IT -> SNES, GC -> PS1). Same-tier (e.g. SNES -> SNES) and upgrades
/// return false; empty/unknown source returns true so synthetic scores still trigger adaptation.
[[nodiscard]] bool isHardwareDowngrade(std::string_view sourceDriverId,
                                       std::string_view targetDriverId);

[[nodiscard]] AdaptationTargetLimits targetLimitsForDriver(std::string_view targetDriverId);

[[nodiscard]] AdaptationAnalysis analyzeAdaptation(const HubScore& score,
                                                   const play::AkaoBank* bank,
                                                   std::string_view targetDriverId);

[[nodiscard]] AdaptationOptions recommendedAdaptationOptions(const AdaptationAnalysis& analysis);

[[nodiscard]] AdaptationResult applyAdaptation(const HubScore& source,
                                               const play::AkaoBank* sourceBank,
                                               std::string_view targetDriverId,
                                               const AdaptationOptions& options);

}  // namespace akseq::hub
