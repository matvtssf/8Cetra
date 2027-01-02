#pragma once

#include "akseq/base/error.h"
#include "akseq/config/fm_patch.h"
#include "akseq/config/instrument_model.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::codec::akao {
struct Sequence;
}

namespace akseq::codec::genesis {

enum class FmLoopMode : std::uint8_t {
  TrimmedSingleCycle = 0,
  AttackPlusShortLoop = 1,
  PhaseCycleLoop = 2,
  ShortLoopWithPhaseEnvelope = 3,
  OneShot = 4,
};

enum class FmDetuneMode : std::uint8_t {
  StripForCleanLoop = 0,
  RecordPhaseCycle = 1,
  MimicWithVolumeEnvelope = 2,
  KeepRaw = 3,
};

enum class FmBlockAlignTarget : std::uint8_t {
  Auto = 0,
  None = 1,
  SnesBrr16 = 2,
  PsxSpu28 = 3,
};

enum class FmConversionPreset : std::uint8_t {
  SnesAramSaver = 0,
  SnesBalanced = 1,
  Ps1SpuQuality = 2,
  HighQualityIt = 3,
};

// Analysis summary for one YM2612 operator patch at a reference MIDI key.
struct FmPatchAnalysis {
  std::uint8_t algorithm = 0;
  std::uint8_t carrierMask = 0x08;
  int carrierCount = 1;
  int dominantCarrierOp = 3;
  bool hasDetune = false;
  bool hasCarrierDetune = false;
  bool hasTimeVaryingModulation = false;
  double estimatedBeatHz = 0.0;
  double estimatedPhaseCycleMs = 0.0;
  bool oddOrLongDetune = false;
  double estimatedModSettleMs = 80.0;
  bool isPercussive = false;
  hub::HubAdsrLane matchedAdsr{};
  std::array<std::uint8_t, 8> matchedPsxAdsrFields{};
  std::uint8_t matchedSnesAdsr1 = 0xFF;
  std::uint8_t matchedSnesAdsr2 = 0xE0;
};

// Options for converting one YM2612 operator patch into a PCM sample for a
// target that has no FM synth (NES, PSX, sample-based SNES drivers, ...).
struct FmBakeOptions {
  unsigned sampleRate = 44100;
  int key = 60;                 // MIDI key to render (all keys used get their own bake)
  double holdSeconds = 1.5;     // note-on/sustain window
  double tailSeconds = 0.35;    // release tail after note-off
  int oversample = 2;           // 1, 2, 4, or 8
  bool suggestLoop = true;      // compute a sustain-loop window
  double loopStartSeconds = 0.25;
  double loopEndSeconds = 0.0;  // 0 = holdSeconds - 0.1

  // Extended FM-to-Sample options (active when `useSmartLoop` is true).
  // Existing callers leaving `useSmartLoop == false` keep the legacy window behavior.
  bool useSmartLoop = false;
  FmLoopMode loopMode = FmLoopMode::AttackPlusShortLoop;
  FmDetuneMode detuneMode = FmDetuneMode::StripForCleanLoop;
  FmBlockAlignTarget blockAlign = FmBlockAlignTarget::Auto;
  int decimationFactor = 1;        // 1..4 (effective rate = clamp(sampleRate / decimationFactor, 4000, 48000))
  double loopPositionMs = 120.0;   // user-adjustable attack lead-in before short loop (loop start)
  double loopEndMs = 0.0;          // 0 = auto from loopCycles / phase period; >0 = explicit loop end (ms)
  std::int32_t loopStartSamples = -1;  // -1 = fall back to loopPositionMs; >=0 = exact sample index at effRate
  std::int32_t loopEndSamples = 0;     // 0 = auto from loopCycles / loopEndMs; >0 = exact sample index at effRate
  bool trimStart = false;          // true trims audio before loopStart ("Trim Before")
  bool trimEnd = true;             // true trims PCM at loopEnd ("After"); false retains post-loop tail
  int loopCycles = 2;              // 1..16 fundamental cycles in short loop
  int loopCrossfadeSamples = 8;    // 0..64 samples boundary crossfade
  double maxPhaseCycleMs = 450.0;  // ceiling for RecordPhaseCycle / PhaseCycleLoop
  bool matchAdsr = true;           // compute target hardware ADSR / IT volume envelope
  bool flattenCarrierEnvelope = true;  // hold carrier DR/SR/SL flat during looped bake
  bool normalizePeak = true;       // normalize to 0.92 full-scale for ADPCM/BRR SNR
  std::vector<int> chordIntervals; // empty or {0} = single note; e.g. {0, 4, 7} = major triad
  std::vector<int> multiSampleKeys; // optional key-split anchor MIDI keys (empty = single sample)
  bool drumLoopWithDecayEnvelope = false; // tight-RAM drum: short loop + decaying volume envelope
  double maxLoopStartMs = 0.0;     // >0 caps auto short-loop start search (earlier SNES brass loops)
  std::string targetDriverId;      // drives Auto block align & ADSR quantization
};

struct FmBakeResult {
  std::vector<std::int16_t> pcm;   // mono, target sample rate
  unsigned sampleRate = 0;
  int rootKey = 60;
  int fineTuneCents = 0;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::uint32_t untrimmedLoopStart = 0;
  std::uint32_t untrimmedLoopEnd = 0;
  std::uint32_t untrimmedTotalSamples = 0;
  bool looped = false;
  double peak = 0.0;

  // Extended metadata populated by the smart conversion pipeline (and byte sizes always set).
  std::uint32_t brrBytes = 0;
  std::uint32_t spuBytes = 0;
  bool usesHardwareNoise = false;
  std::uint8_t hardwareNoiseClockNck = 24;
  bool hasMatchedAdsr = false;
  std::array<std::uint8_t, 8> matchedPsxAdsrFields{};
  std::uint8_t matchedSnesAdsr1 = 0xFF;
  std::uint8_t matchedSnesAdsr2 = 0xE0;
  double detectedBeatHz = 0.0;
  double detectedBeatPeriodMs = 0.0;
  bool phaseEnvelopeSynthesized = false;
  bool drumDecayEnvelopeSynthesized = false;
  double phaseTremoloDepth = 0.0;  // 0..1 amplitude modulation depth for native SNES 0xB8 tremolo
  config::TrackerEnvelope volumeEnvelope{};
  std::vector<std::string> notes;
};

// Auto-loop finder mode for FM-to-Sample conversion.
enum class FmAutoLoopKind : std::uint8_t {
  ShortLoop = 0,
  LongLoop = 1,
};

struct FmAutoLoopResult {
  bool found = false;
  double loopStartMs = 0.0;
  double loopEndMs = 0.0;
  std::uint32_t loopStartSamples = 0;
  std::uint32_t loopEndSamples = 0;
  int detectedCycles = 1;
  double seamScore = 0.0;
  double correlation = 0.0;
  std::string summary;
};

// Analyze a YM2612 patch's topology, detune beating, modulator settle time, and target ADSR.
[[nodiscard]] FmPatchAnalysis analyzeFmPatchForSample(
    const config::FmPatch& patch, int referenceKey = 60,
    std::string_view targetDriverId = {});

// Scan a rendered FM waveform for an optimal short (1-4 cycle) or long (phase/beating) loop.
[[nodiscard]] FmAutoLoopResult findAutoFmLoop(
    const config::FmPatch& patch,
    const FmBakeOptions& currentOptions,
    FmAutoLoopKind kind);

// Produce default conversion options for a single FM patch and preset.
[[nodiscard]] FmBakeOptions recommendFmBakeOptions(
    const config::FmPatch& patch, int referenceKey,
    std::string_view targetDriverId, FmConversionPreset preset);

// Helper bitmask of carrier operators (bits 0..3 = OP1..OP4 / S1..S4) for YM2612 algorithm 0..7.
[[nodiscard]] std::uint8_t fmCarrierMaskForAlgorithm(std::uint8_t algorithm) noexcept;

// Render one FmPatch with the same GenesisRenderer the editor plays, at the
// requested key and target rate.  This is deliberately a hub -> renderer
// conversion, not a second FM implementation.
[[nodiscard]] base::Result<FmBakeResult> bakeFmPatchToSample(
    const config::FmPatch& patch, const FmBakeOptions& options = {});

// Estimate BRR/SPU/PCM bytes for a bank targeting `targetDriverId`.
[[nodiscard]] std::uint32_t estimateBytesForTarget(const FmBakeResult& baked,
                                                   std::string_view targetDriverId) noexcept;
[[nodiscard]] bool isSnesDriverId(std::string_view targetDriverId) noexcept;
[[nodiscard]] bool isPsxDriverId(std::string_view targetDriverId) noexcept;
[[nodiscard]] bool isAkaoLegatoDriverId(std::string_view targetDriverId) noexcept;

enum class GenesisInstrumentSourceKind : std::uint8_t {
  Fm = 0,
  PsgTone = 1,
  PsgNoise = 2,
};

enum class PsgToneWaveform : std::uint8_t {
  Square50 = 0,
  Pulse25 = 1,
  Pulse12 = 2,
  Triangle = 3,
};

enum class PsgNoiseConvertMode : std::uint8_t {
  SampledLoopedNoise = 0,
  ToneSample = 1,
  HardwareNoiseGenerator = 2,
};

struct PsgBakeOptions {
  PsgToneWaveform toneWaveform = PsgToneWaveform::Square50;
  PsgNoiseConvertMode noiseMode = PsgNoiseConvertMode::SampledLoopedNoise;
  unsigned sampleRate = 16000;
  int loopLengthSamples = 128;
  int cyclesPerLoop = 1;
  bool autoHighOctaveSplit = false;
  std::uint8_t psgNoiseControl = 0;
  bool useHardwareNoiseGenerator = false;
  int hardwareNoiseClock = 24;  // S-DSP NCK (0..31); auto-mapped for PS1 SPU
  int gainPercent = 55;
  bool matchAdsr = true;
  bool periodicNoise = false;
  std::string targetDriverId;
};

[[nodiscard]] PsgBakeOptions recommendPsgBakeOptions(
    GenesisInstrumentSourceKind kind,
    std::uint8_t psgNoiseControl,
    std::string_view targetDriverId,
    FmConversionPreset preset);

[[nodiscard]] FmBakeResult bakePsgVoiceToSample(
    GenesisInstrumentSourceKind kind,
    const PsgBakeOptions& options);

enum class SequenceChordStrategy : std::uint8_t {
  None = 0,
  SampledCommonIntervals = 1,
  ItArpeggioEffect = 2,
  ChorusOverlapSample = 3,
};

struct SequenceChordGroup {
  bool enabled = false;
  SequenceChordStrategy strategy = SequenceChordStrategy::None;
  std::size_t primaryTrack = 0;
  std::vector<std::size_t> mergedTracks;
  std::size_t sourceRowIndex = 0;
  GenesisInstrumentSourceKind sourceKind = GenesisInstrumentSourceKind::PsgTone;
  std::vector<std::vector<int>> intervalSets;
  int overlappingNoteCount = 0;
  int echoOverlapCount = 0;
  std::string summary;
};

// Per-bank conversion plan used by the FM-to-Samples modal and headless tests.
struct FmInstrumentBakePlan {
  std::size_t rowIndex = 0;
  std::vector<std::size_t> duplicateRowIndices;  // additional bank rows sharing identical patch/PSG data
  std::string name;
  int suggestedRootKey = 60;
  int minPlayedKey = 60;
  int maxPlayedKey = 60;
  GenesisInstrumentSourceKind sourceKind = GenesisInstrumentSourceKind::Fm;
  FmPatchAnalysis analysis{};
  FmBakeOptions options{};
  PsgBakeOptions psgOptions{};
};

struct GenesisBankBakePlan {
  std::string targetDriverId = "snes";
  std::uint32_t ramBudgetBytes = 49152;  // 0 = unlimited
  // Automatically enable AKAO Legato mode (0xD0 on FF7, FE 1A on FF8) for AKAO PS1 targets.
  bool enableAkaoLegatoMode = false;
  std::vector<FmInstrumentBakePlan> items;
  std::vector<SequenceChordGroup> chordGroups;
};

// Recommend key-split multisample anchor keys for a melodic instrument.
// On SNES, multisamples are only enabled automatically for ultra-short single/double-cycle loops.
[[nodiscard]] std::vector<int> recommendMultiSampleKeys(
    int minPlayedKey, int maxPlayedKey,
    bool isSnes, bool isUltraShortLoop, bool isPercussive,
    FmConversionPreset preset);

// Inspect the sequence for recurring common chord intervals, arpeggiation candidates
// (e.g. Sonic 3 Blue Spheres), or echoing/overlapping square/FM channels.
[[nodiscard]] std::vector<SequenceChordGroup> analyzeGenesisSequenceChords(
    const codec::akao::Sequence& seq,
    const play::AkaoBank& bank,
    std::string_view targetDriverId,
    FmConversionPreset preset);

// Inject 0xAC NoiseClock / 0xC4 NoiseOn / 0xC5 NoiseOff into `seq` for any PSG Noise rows
// configured to use the target output driver's hardware noise generator.
// Returns the number of events inserted.
int applyPsgNoiseGeneratorToSequence(codec::akao::Sequence& seq,
                                     const play::AkaoBank& bank,
                                     const GenesisBankBakePlan& plan);

// Optional progress callback invoked monotonically as FM/PSG instruments, splits, chord helpers,
// and SPU ADPCM payloads are analyzed or baked.
using FmBakeProgressCallback =
    std::function<void(int done, int total, std::string_view itemName)>;

[[nodiscard]] GenesisBankBakePlan buildDefaultFmBakePlan(
    const play::AkaoBank& bank, const codec::akao::Sequence* seq,
    std::string_view targetDriverId,
    FmConversionPreset preset = FmConversionPreset::SnesAramSaver,
    FmBakeProgressCallback progress = nullptr);

// Iteratively compacts the largest FM items in `plan` until estimated total bytes fit
// inside `plan.ramBudgetBytes` (or minimum settings are reached). Returns final estimated bytes.
std::uint32_t autoFitFmBakePlanToBudget(const play::AkaoBank& bank,
                                        GenesisBankBakePlan& plan);

// A non-FM target (IT module, PS1, a sound-library driver) consumes sample rows,
// not YM2612 operator state.  Bake every Genesis FM row one-for-one into
// `AkaoBank::sourcePcm`, at the row's unity key, and mark the copied row as a
// Dac/BakedFm sample.  The original FM bank is left untouched.  Other rows (already
// sampled RF5C/PWM/DAC/CDA) are preserved as-is.
struct GenesisBankBakeOptions {
  unsigned sampleRate = 44100;
  int oversample = 2;
  double holdSeconds = 1.5;
  double tailSeconds = 0.35;
};

struct GenesisBankBakeResult {
  play::AkaoBank bank;
  int bakedFmRows = 0;
  int skippedFmRows = 0;
  int alreadySampledRows = 0;
  std::uint32_t totalBrrBytes = 0;
  std::uint32_t totalSpuBytes = 0;
  std::map<std::size_t, config::TrackerEnvelope> volumeEnvelopes;
  std::map<std::size_t, std::vector<config::BankRegionLayout>> multiSampleSplits;
  std::map<std::size_t, double> snesPhaseTremoloHz;
  std::map<std::size_t, double> snesPhaseTremoloDepth;
  struct BakedChordSample {
    std::size_t groupIndex = 0;
    std::vector<int> intervals;
    std::size_t bakedRow = 0;
  };
  std::vector<BakedChordSample> bakedChordSamples;
  std::map<std::size_t, std::size_t> bakedChorusRows;
  std::vector<std::string> report;
};

// Apply hardware noise, multisample key-split switches, native SNES phase tremolo,
// and enabled sequence chord/arpeggio/chorus overlap automations to `seq`.
int applyFmBakePlanToSequence(codec::akao::Sequence& seq,
                              const play::AkaoBank& sourceBank,
                              const GenesisBankBakePlan& plan,
                              const GenesisBankBakeResult& baked);

// True when the bank carries at least one FM row that still needs sampling for a non-FM target.
// A bank already baked by bakeGenesisBankForSampledTarget has no such rows (they become kind Dac/BakedFm).
[[nodiscard]] bool hasUnbakedGenesisFm(const play::AkaoBank& bank) noexcept;

[[nodiscard]] base::Result<GenesisBankBakeResult> bakeGenesisBankForSampledTarget(
    const play::AkaoBank& source, const GenesisBankBakeOptions& options = {});

// Bake using an explicit per-instrument plan. If `outModel` is provided, any synthesized
// phase-mimic or matched volume envelopes are copied onto matching `Instrument::envelopes`.
[[nodiscard]] base::Result<GenesisBankBakeResult> bakeGenesisBankWithPlan(
    const play::AkaoBank& source, const GenesisBankBakePlan& plan,
    config::InstrumentModel* outModel = nullptr,
    FmBakeProgressCallback progress = nullptr);

}  // namespace akseq::codec::genesis
