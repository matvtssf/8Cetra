#pragma once

// Native C++ sample -> YM2612 conversion.
//
// Two related jobs live here:
//   * DAC copy: resample/quantise a source sample for a Genesis-family sample
//     destination (YM2612 channel-6 DAC, Sega CD RF5C164, or 32X PWM).
//   * FM rebuild: analyse a pitched sample and fit a four-operator YM2612
//     patch for each selected algorithm.  Search uses a compact C++ YM2612
//     model; the candidates returned to the UI are re-rendered through the
//     real GenesisRenderer so the preview is the same engine the editor uses.
//
// This module is UI-free and thread-safe (no globals).  All per-run state is
// local so the modal can fit on a worker thread without blocking its preview.

#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace akseq::codec::genesis {

enum class SampleToFmMode : std::uint8_t {
  DacCopy = 0,
  FmRebuild = 1,
  PsgTone = 2,
  PsgNoise = 3,
};

// Broad instrument/timbre classification used to guide FM envelope & transient
// fitting (e.g. mallet snap on timpani/marimba, gentle bowed onset on strings).
// Kept explicit as an option hint so a future LLM classifier can override it.
enum class SampleTimbreClass : std::uint8_t {
  Auto = 0,
  GenericMelodic = 1,
  PercussiveMelodic = 2,  // timpani, marimba, xylophone, vibraphone, bells
  BowedString = 3,        // strings, cello, violin, warm choir/pad
  BrassWind = 4,          // trumpet, horn, brass, bright woodwind
  PluckedKey = 5,         // piano, harp, guitar, harpsichord, bass pluck
  OrganPad = 6,           // organ, sustained synth
  SquareSynth = 7,
  PercussionDrum = 8,
  NoiseEffect = 9,
};

[[nodiscard]] const char* sampleTimbreClassName(SampleTimbreClass timbre) noexcept;

enum class SampleToFmTarget : std::uint8_t {
  MegaDrive = 0,
  MegaDriveSegaCd = 1,
  MegaDrive32X = 2,
  MegaDriveSegaCd32X = 3,
};

enum class SampleToFmDestination : std::uint8_t {
  Ym2612Dac = 0,
  SegaCdRf5c164 = 1,
  Pwm32x = 2,
};

struct SampleToFmTargetCapabilities {
  bool segaCdPcm = false;
  bool pwm32x = false;
  int fmChannels = 6;
  int ymDacChannels = 1;   // channel 6, shared with the sixth FM channel
  int psgToneChannels = 3;
  int psgNoiseChannels = 1;
  int rf5c164Channels = 0;
  int pwmChannels = 0;
  std::uint32_t rf5c164RamBytes = 0;
};

[[nodiscard]] SampleToFmTargetCapabilities sampleToFmTargetCapabilities(
    SampleToFmTarget target) noexcept;
[[nodiscard]] bool sampleToFmDestinationAvailable(SampleToFmTarget target,
                                                  SampleToFmDestination destination) noexcept;
[[nodiscard]] unsigned sampleToFmDestinationBaseRate(SampleToFmDestination destination) noexcept;
[[nodiscard]] const char* sampleToFmTargetName(SampleToFmTarget target) noexcept;
[[nodiscard]] const char* sampleToFmDestinationName(SampleToFmDestination destination) noexcept;

// Number of bank rows the Samples-to-FM workbench can turn into a source:
// non-FM rows with sourcePcm, plus image-backed PS1-family rows with decodable
// SPU data.  The shell uses this to decide whether a change to a Mega Drive
// target should offer the modal automatically.
[[nodiscard]] std::size_t sampleToFmSourceCount(
    const play::AkaoBank& bank,
    std::span<const std::uint8_t> sourceImage = {}) noexcept;

// Mono source PCM.  `rootKey` is the MIDI key at which the frames play at
// `sampleRate`; -1 means unknown (the UI normally fills it from the bank row).
struct SampleToFmSource {
  std::vector<std::int16_t> pcm;
  unsigned sampleRate = 0;
  int rootKey = -1;
  int fineTuneCents = 0;
  bool looped = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;  // 0 = pcm.size()
  std::array<std::uint8_t, 8> adsrFields{0, 15, 15, 0x7F, 8, 0, 0, 0};
  bool hasAdsr = false;
  bool isDrum = false;
};

struct SampleToFmOptions {
  SampleToFmMode mode = SampleToFmMode::FmRebuild;
  SampleToFmTarget target = SampleToFmTarget::MegaDrive;
  SampleToFmDestination destination = SampleToFmDestination::Ym2612Dac;

  int fitKey = -1;  // -1 = source root key
  double maxAnalysisSeconds = 0.85;
  int algorithmMask = 0xFF;  // bit N = algorithm N
  int screenCandidates = 24;  // random/heuristic seeds per algorithm
  int refineRounds = 2;
  int refineBudget = 28;  // mutations per surviving seed per round
  bool fitFeedback = true;
  bool fitDetune = true;
  bool fitEnvelope = true;
  bool fitAttackSustain = true;  // 2-stage sustain-loop cycle + attack modulator envelope fit
  bool fitTimeMorph = false;     // capture timed FM morph keyframes + morph loop
  int morphStepMs = 40;          // 15..200 ms between morph keyframes
  int morphMaxFrames = 24;       // maximum keyframes per instrument
  bool morphAllowMul = false;    // allow morph keyframes to change modulator MUL

  // Relative importance of the objective terms.  Zero is allowed; all four
  // zero falls back to the defaults.
  double harmonicWeight = 1.0;
  double waveformWeight = 0.55;
  double envelopeWeight = 0.65;
  double attackWeight = 0.50;

  // DAC-copy controls.  Jitter is deterministic from `dacSeed`, including
  // both an LSB dither and a small sub-sample timing wobble.
  bool dacQuantize = true;
  bool dacJitter = false;
  double dacJitterAmount = 0.35;  // 0..1
  std::uint32_t dacSeed = 0x2612u;
  bool dacNormalize = true;
  bool dacLoop = false;
  std::uint32_t dacLoopStart = 0;  // source frames; 0 = use source loop
  std::uint32_t dacLoopEnd = 0;    // source frames; 0 = use source loop/end

  // PSG noise type override: 0 = auto, 1 = white (Tone 3), 2 = periodic (Tone 3).
  int psgNoiseTypeOverride = 0;

  // Optional timbre class hint (Auto = infer from DSP analysis; future LLM classifiers
  // can set a concrete class directly to guide attack/envelope/modulator templates).
  SampleTimbreClass timbreHint = SampleTimbreClass::Auto;
};

struct SampleToFmAnalysis {
  bool valid = false;
  std::string error;
  int rootKey = 60;
  int sourceRootKey = 60;
  double fundamentalHz = 440.0;
  double sourceSeconds = 0.0;
  double analysedSeconds = 0.0;
  double peak = 0.0;
  double rms = 0.0;
  double noiseRatio = 0.0;
  double pitchConfidence = 0.0;
  int frames = 0;
  double attackMs = 0.0;
  std::vector<float> envelope;   // 24 normalised RMS points, 0..1
  std::vector<float> harmonics;  // 16 normalised harmonic magnitudes, 0..1
  double squareScore = 0.0;
  bool isSquareWave = false;
  bool isNoiseLike = false;
  bool isDrumLike = false;
  double noiseCentroidHz = 0.0;
  double attackTransientRatio = 1.0;
  SampleTimbreClass detectedTimbre = SampleTimbreClass::GenericMelodic;
  SampleToFmMode recommendedMode = SampleToFmMode::FmRebuild;
  SampleToFmDestination recommendedDestination = SampleToFmDestination::Ym2612Dac;
  std::string summary;
  std::string recommendation;
};

struct SampleToFmPsgResult {
  bool ok = false;
  std::string error;
  config::GenesisPatch patch{};  // kind = PsgTone or PsgNoise, NF=3 + psgNoiseHz + envelope
  std::vector<std::int16_t> renderedPcm;
  unsigned previewRate = 44100;
  int previewKey = 60;
  double score = 0.0;
  double tone3Hz = 0.0;
  std::uint16_t tone3Period = 0;
  std::string summary;
};

struct SampleToFmDacResult {
  bool ok = false;
  std::string error;
  SampleToFmDestination destination = SampleToFmDestination::Ym2612Dac;
  std::vector<std::int16_t> pcm;
  unsigned sampleRate = 44100;
  int rootKey = 60;
  bool looped = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  double peak = 0.0;
  double rms = 0.0;
  std::size_t encodedBytes = 0;
  std::string summary;
};

struct SampleToFmCandidate {
  std::uint8_t algorithm = 0;
  double score = 0.0;
  double harmonicScore = 0.0;
  double waveformScore = 0.0;
  double envelopeScore = 0.0;
  double attackScore = 0.0;
  double residual = 1.0;
  config::FmPatch patch{};
  std::vector<std::int16_t> renderedPcm;  // real GenesisRenderer preview
  unsigned previewRate = 44100;
  int previewKey = 60;
  std::string label;
};

struct SampleToFmResult {
  bool ok = false;
  std::string error;
  SampleToFmSource source{};
  SampleToFmOptions options{};
  SampleToFmAnalysis analysis{};
  SampleToFmDacResult dac{};
  SampleToFmPsgResult psg{};
  std::vector<SampleToFmCandidate> candidates;
  int bestCandidate = -1;
  double elapsedSeconds = 0.0;
  std::uint64_t evaluations = 0;
  std::vector<std::string> diagnostics;
};

// One preview request from the workbench.  PCM requests carry the exact source (or DAC-copy)
// frames; an FM request carries the exact four-operator patch shown in the editor.  The helper
// below builds a one-row Genesis family bank for that request so audition goes through the same
// GenesisRenderer voice path as the committed session bank.
struct SampleToFmAuditionRequest {
  enum class Kind : std::uint8_t { Pcm = 0, FmPatch = 1, PsgPatch = 2 };
  Kind kind = Kind::Pcm;
  std::vector<std::int16_t> pcm;
  unsigned sampleRate = 44100;
  int key = 60;
  int rootKey = -1;  // -1 = unity at played key
  int fineTuneCents = 0;
  bool looped = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
  std::array<std::uint8_t, 8> adsrFields{0, 15, 15, 0x7F, 8, 0, 0, 0};
  bool hasAdsr = false;
  config::FmPatch fmPatch{};
  config::GenesisPatch psgPatch{};
};

[[nodiscard]] play::AkaoBank makeSampleToFmAuditionBank(const SampleToFmAuditionRequest& request);

using SampleToFmProgress =
    std::function<void(int done, int total, const std::string& stage)>;

// Analyse source pitch/envelope/spectrum only.  Cheap enough to run on every
// source selection; never renders or searches.
[[nodiscard]] SampleToFmAnalysis analyzeSampleToFm(
    const SampleToFmSource& source, const SampleToFmOptions& options = {});

// Direct sample conversion for the selected destination chip.  Ignores
// options.mode and algorithm fields.
[[nodiscard]] SampleToFmDacResult convertSampleToYmDac(
    const SampleToFmSource& source, const SampleToFmOptions& options = {});

// Direct SN76489 PSG conversion (pure square tone or 2-channel Tone-3-clocked noise).
[[nodiscard]] SampleToFmPsgResult convertSampleToPsg(
    const SampleToFmSource& source, const SampleToFmOptions& options = {});

// Run the complete requested job (DAC copy and, for FmRebuild, the
// eight-algorithm search).  `progress` and `cancel` are optional and may be
// called from the worker thread.
[[nodiscard]] SampleToFmResult convertSampleToFm(
    const SampleToFmSource& source, const SampleToFmOptions& options = {},
    const SampleToFmProgress& progress = {}, std::atomic<bool>* cancel = nullptr);

// Re-render one already-fitted patch at a different key for the modal's
// audition strip.  Uses the real GenesisRenderer, not the search model.
[[nodiscard]] SampleToFmDacResult renderFmCandidatePreview(
    const config::FmPatch& patch, int key, double seconds = 0.65,
    unsigned sampleRate = 44100);

// Evaluate and render one hand-edited patch against the same source target.
// Returns a one-candidate SampleToFmResult (with analysis and DAC copy) so the
// modal can update its score and preview live after an operator edit.
[[nodiscard]] SampleToFmResult evaluateSampleToFmPatch(
    const SampleToFmSource& source, const SampleToFmOptions& options,
    const config::FmPatch& patch, int key);

// Apply a conversion result to one existing bank row in memory (the caller
// owns the bank; the modal's commit path decides when this is called).
// FM rebuild replaces the row's voice with the chosen patch; DAC copy replaces
// its sourcePcm with the converted destination bytes.  Other rows are left
// untouched.  Returns false with a reason if the row/result is invalid.
[[nodiscard]] bool applySampleToFmResultToBank(
    play::AkaoBank& bank, std::size_t row, const SampleToFmResult& result,
    int candidateIndex, std::string* error = nullptr);

// One already-converted row for the bulk workbench operation.  FM entries carry the chosen
// four-operator patch; DAC entries carry the converted PCM/rate/root/loop/destination.
struct SampleToFmBatchEntry {
  std::size_t bankRow = 0;
  SampleToFmMode mode = SampleToFmMode::FmRebuild;
  config::FmPatch fmPatch{};
  SampleToFmDacResult dac{};
  config::GenesisPatch psgPatch{};
};

// Apply a batch atomically: all rows are validated and applied to a copy before the caller's
// bank is replaced, so a bad row cannot leave half the library converted.
[[nodiscard]] bool applySampleToFmBatchToBank(
    play::AkaoBank& bank, std::span<const SampleToFmBatchEntry> entries,
    std::string* error = nullptr);

}  // namespace akseq::codec::genesis
