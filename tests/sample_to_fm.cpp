#include "akseq/codec/genesis/sample_to_fm.h"
#include "akseq/codec/genesis/genesis_export.h"
#include "akseq/codec/genesis/genesis_import.h"
#include "akseq/codec/genesis/vgm.h"
#include "akseq/codec/akao/akao_seq.h"
#include "akseq/codec/snes/ninspc_spc.h"
#include "akseq/driver/registry.h"
#include "akseq/hub/hub_score.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/psf/psf_file.h"
#include "akseq/sf2/sf2_export.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << "\n";
  ++failures;
}

constexpr double kPi = 3.14159265358979323846;

std::vector<std::int16_t> makeTone(double seconds, double hz, double sampleRate, int rootKey) {
  const std::size_t frames = static_cast<std::size_t>(std::llround(seconds * sampleRate));
  std::vector<std::int16_t> pcm(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / sampleRate;
    const double attack = std::min(1.0, t / 0.012);
    const double decay = 0.35 + 0.65 * std::exp(-t * 4.0);
    double v = 0.62 * std::sin(2.0 * kPi * hz * t) +
               0.20 * std::sin(2.0 * kPi * hz * 2.0 * t + 0.3) +
               0.12 * std::sin(2.0 * kPi * hz * 3.0 * t + 0.7);
    if (rootKey == 60) {
      // A 60-key target at 44.1 kHz is C4 = 261.6256 Hz; the caller passes hz.
      (void)rootKey;
    }
    pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(v * attack * decay * 28000.0), -32768L, 32767L));
  }
  return pcm;
}

akseq::play::AkaoBank makeOneRowBank() {
  akseq::play::AkaoBank bank;
  akseq::play::AkaoArticulation art;
  art.unityKey = 60;
  art.storedRateHz = 44100;
  bank.articulations.push_back(art);
  bank.sourcePcm.push_back({});
  bank.genesisPatches.push_back({});
  bank.articulationNames.push_back("Test Sample");
  bank.articulationSources.push_back("unit-test");
  bank.programMap.push_back(0);
  return bank;
}

void testCapabilities() {
  using T = akseq::codec::genesis::SampleToFmTarget;
  using D = akseq::codec::genesis::SampleToFmDestination;
  using akseq::codec::genesis::sampleToFmTargetCapabilities;
  using akseq::codec::genesis::sampleToFmDestinationAvailable;
  using akseq::codec::genesis::sampleToFmDestinationBaseRate;
  const auto md = sampleToFmTargetCapabilities(T::MegaDrive);
  check(md.fmChannels == 6 && md.psgToneChannels == 3 && md.psgNoiseChannels == 1,
        "Mega Drive profile has 6 FM and 4 PSG channels");
  check(!md.segaCdPcm && !md.pwm32x && md.rf5c164Channels == 0 && md.pwmChannels == 0,
        "Mega Drive profile does not expose Sega CD or 32X PCM");
  const auto cd = sampleToFmTargetCapabilities(T::MegaDriveSegaCd);
  check(cd.segaCdPcm && !cd.pwm32x && cd.rf5c164Channels == 8 && cd.rf5c164RamBytes == 65536,
        "Mega Drive + Sega CD profile exposes eight RF5C164 channels and 64 KiB RAM");
  const auto x32 = sampleToFmTargetCapabilities(T::MegaDrive32X);
  check(x32.pwm32x && !x32.segaCdPcm && x32.pwmChannels == 2,
        "Mega Drive + 32X profile exposes two PWM channels");
  const auto both = sampleToFmTargetCapabilities(T::MegaDriveSegaCd32X);
  check(both.segaCdPcm && both.pwm32x && both.rf5c164Channels == 8 && both.pwmChannels == 2,
        "combined profile exposes both sample subsystems");
  check(sampleToFmDestinationAvailable(T::MegaDrive, D::Ym2612Dac), "YM DAC is always available");
  check(!sampleToFmDestinationAvailable(T::MegaDrive, D::SegaCdRf5c164) &&
            !sampleToFmDestinationAvailable(T::MegaDrive, D::Pwm32x),
        "Sega CD and 32X destinations are unavailable on plain Mega Drive");
  check(sampleToFmDestinationAvailable(T::MegaDriveSegaCd, D::SegaCdRf5c164) &&
            !sampleToFmDestinationAvailable(T::MegaDriveSegaCd, D::Pwm32x),
        "Sega CD profile enables only the RF5C164 destination");
  check(sampleToFmDestinationAvailable(T::MegaDrive32X, D::Pwm32x) &&
            !sampleToFmDestinationAvailable(T::MegaDrive32X, D::SegaCdRf5c164),
        "32X profile enables only the PWM destination");
  check(sampleToFmDestinationBaseRate(D::Ym2612Dac) == 44100u &&
            sampleToFmDestinationBaseRate(D::SegaCdRf5c164) == 32552u &&
            sampleToFmDestinationBaseRate(D::Pwm32x) == 22020u,
        "each sample destination uses its own base rate");
  akseq::play::AkaoBank empty;
  check(akseq::codec::genesis::sampleToFmSourceCount(empty) == 0,
        "an empty bank exposes no sample-to-FM sources");
  akseq::play::AkaoBank imageBank;
  imageBank.spuDest = 0x1000;
  imageBank.samples.assign(32, 0);
  akseq::play::AkaoArticulation imageArt;
  imageArt.spuStart = 0x1000;
  imageBank.articulations.push_back(imageArt);
  check(akseq::codec::genesis::sampleToFmSourceCount(imageBank) == 1,
        "an image-backed PS1 sample row is visible to the sample-to-FM source count");
  imageBank.genesisPatches.resize(1);
  imageBank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
  imageBank.genesisPatches[0].hasFm = true;
  check(akseq::codec::genesis::sampleToFmSourceCount(imageBank) == 0,
        "an FM row is not counted as a sample-to-FM source");
}

void testAnalysisAndDac() {
  using namespace akseq::codec::genesis;
  const double hz = 261.6255653;  // C4 / MIDI 60
  SampleToFmSource source;
  source.sampleRate = 44100;
  source.rootKey = 60;
  source.pcm = makeTone(0.45, hz, 44100.0, 60);
  source.looped = true;
  source.loopStart = 2000;
  source.loopEnd = 12000;

  SampleToFmOptions options;
  const SampleToFmAnalysis analysis = analyzeSampleToFm(source, options);
  check(analysis.valid, "analysis accepts a pitched sample");
  check(analysis.rootKey == 60 && analysis.sourceRootKey == 60, "analysis keeps the declared root key");
  check(analysis.noiseRatio < 0.35, "analysis classifies a three-partial tone as mostly harmonic");
  check(analysis.envelope.size() == 24 && analysis.harmonics.size() == 16,
        "analysis returns the documented envelope and harmonic vectors");
  check(analysis.harmonics[0] > analysis.harmonics[1] && analysis.harmonics[1] > analysis.harmonics[2] &&
            analysis.harmonics[2] > analysis.harmonics[5],
        "analysis harmonic ordering follows the synthetic spectrum");
  check(analysis.attackMs > 1.0 && analysis.attackMs < 80.0, "analysis measures a short attack");
  check(!analysis.summary.empty() && !analysis.recommendation.empty(),
        "analysis produces human-readable summary and recommendation");

  SampleToFmSource autoSource = source;
  autoSource.rootKey = -1;
  const SampleToFmAnalysis autoAnalysis = analyzeSampleToFm(autoSource, options);
  check(autoAnalysis.valid && std::abs(autoAnalysis.rootKey - 60) <= 1,
        "analysis estimates pitch when the source root key is unknown");

  options.destination = SampleToFmDestination::Ym2612Dac;
  options.dacNormalize = true;
  options.dacQuantize = true;
  options.dacSeed = 1234;
  options.dacLoop = true;
  const SampleToFmDacResult clean = convertSampleToYmDac(source, options);
  check(clean.ok && clean.sampleRate == 44100u && !clean.pcm.empty(),
        "DAC copy succeeds for the YM2612 destination");
  check(clean.looped && clean.loopStart > 0 && clean.loopEnd > clean.loopStart,
        "DAC copy preserves and rescales a source loop");
  check(clean.peak <= 0.93 && clean.peak > 0.5, "DAC copy normalises without clipping");
  bool quantised = true;
  for (std::int16_t s : clean.pcm) {
    if ((s % 256) != 0) {
      quantised = false;
      break;
    }
  }
  check(quantised, "YM2612 DAC copy is quantised to the 8-bit DAC grid");

  SampleToFmOptions jittered = options;
  jittered.dacJitter = true;
  jittered.dacJitterAmount = 0.6;
  const SampleToFmDacResult jitterA = convertSampleToYmDac(source, jittered);
  const SampleToFmDacResult jitterB = convertSampleToYmDac(source, jittered);
  check(jitterA.ok && jitterA.pcm == jitterB.pcm, "jittered DAC copy is deterministic from its seed");
  check(jitterA.pcm != clean.pcm, "jitter changes the DAC copy");

  SampleToFmOptions sega = options;
  sega.destination = SampleToFmDestination::SegaCdRf5c164;
  const SampleToFmDacResult blocked = convertSampleToYmDac(source, sega);
  check(!blocked.ok && !blocked.error.empty(), "Sega CD destination refuses a plain Mega Drive profile");
  sega.target = SampleToFmTarget::MegaDriveSegaCd;
  const SampleToFmDacResult rf = convertSampleToYmDac(source, sega);
  check(rf.ok && rf.sampleRate == 32552u && !rf.pcm.empty() && rf.encodedBytes == rf.pcm.size() + 1,
        "Sega CD destination converts at the RF5C164 rate and reports bank bytes");

  SampleToFmOptions x32 = options;
  x32.destination = SampleToFmDestination::Pwm32x;
  x32.target = SampleToFmTarget::MegaDrive32X;
  const SampleToFmDacResult pwm = convertSampleToYmDac(source, x32);
  check(pwm.ok && pwm.sampleRate == 22020u && pwm.encodedBytes == pwm.pcm.size() * 4,
        "32X PWM destination converts at 22020 Hz and reports stereo-stream bytes");

  SampleToFmOptions dacModeOptions = options;
  dacModeOptions.mode = SampleToFmMode::DacCopy;
  SampleToFmResult modeResult = convertSampleToFm(source, dacModeOptions);
  check(modeResult.ok, "DAC-copy mode completes through the main entry point");
  check(modeResult.candidates.empty() && modeResult.dac.ok, "DAC-copy mode does not run the FM search");
}

void testFmFitAndApply() {
  using namespace akseq::codec::genesis;
  SampleToFmSource source;
  source.sampleRate = 44100;
  source.rootKey = 69;
  source.pcm = makeTone(0.32, 440.0, 44100.0, 69);
  SampleToFmOptions options;
  options.mode = SampleToFmMode::FmRebuild;
  options.screenCandidates = 8;
  options.refineRounds = 1;
  options.refineBudget = 10;
  options.maxAnalysisSeconds = 0.30;
  options.dacSeed = 99;
  options.destination = SampleToFmDestination::Ym2612Dac;

  const auto start = std::chrono::steady_clock::now();
  const SampleToFmResult result = convertSampleToFm(source, options);
  const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  check(result.ok, "FM rebuild completes: " + result.error);
  if (!result.ok) return;
  check(result.candidates.size() == 8, "FM rebuild returns one candidate for every selected algorithm");
  check(result.analysis.noiseRatio < 0.35, "FM rebuild shares the harmonic analysis");
  check(result.bestCandidate == 0, "candidates are ordered by their real-renderer score");
  bool sorted = true;
  for (std::size_t i = 1; i < result.candidates.size(); ++i) {
    if (result.candidates[i].score > result.candidates[i - 1].score + 1.0e-9) sorted = false;
  }
  check(sorted, "FM candidates are sorted descending");
  for (std::size_t i = 0; i < result.candidates.size(); ++i) {
    const auto& c = result.candidates[i];
    check(c.score > 0.15 && c.score <= 1.0, "candidate " + std::to_string(i) + " has a usable score");
    check(c.harmonicScore >= 0.0 && c.harmonicScore <= 1.0 &&
              c.waveformScore >= 0.0 && c.waveformScore <= 1.0 &&
              c.envelopeScore >= 0.0 && c.envelopeScore <= 1.0 &&
              c.attackScore >= 0.0 && c.attackScore <= 1.0,
          "candidate metric components stay in range");
    check(!c.renderedPcm.empty() && c.previewRate == 44100u && c.previewKey == 69,
          "candidate carries a real GenesisRenderer preview");
    check(c.patch.algorithm <= 7, "candidate stores a valid fitted patch");
  }
  check(result.candidates.front().score >= 0.45,
        "FM rebuild finds a recognisable fit for the synthetic harmonic tone");
  check(result.evaluations > 0 && result.elapsedSeconds > 0.0, "FM rebuild reports search work and timing");
  check(elapsed < 8.0, "compact C++ FM search stays fast on a short sample");
  std::cout << "  FM fit: best=" << result.candidates.front().score
            << " alg=" << static_cast<int>(result.candidates.front().algorithm)
            << " evals=" << result.evaluations << " elapsed=" << elapsed << "s\n";

  const SampleToFmResult again = convertSampleToFm(source, options);
  check(again.ok && again.candidates.size() == result.candidates.size(), "second FM run completes");
  if (again.ok && !again.candidates.empty()) {
    check(std::abs(again.candidates.front().score - result.candidates.front().score) < 1.0e-9 &&
              again.candidates.front().patch == result.candidates.front().patch,
          "FM search is deterministic in scores and patch bytes");
  }

  SampleToFmOptions masked = options;
  masked.algorithmMask = 0x03;
  const SampleToFmResult limited = convertSampleToFm(source, masked);
  check(limited.ok && limited.candidates.size() == 2, "algorithm mask limits the returned candidates");
  for (const auto& c : limited.candidates) {
    check(c.algorithm == 0 || c.algorithm == 1, "algorithm mask is honoured");
  }

  SampleToFmOptions cancelledOptions = options;
  std::atomic<bool> cancel{true};
  const SampleToFmResult cancelled = convertSampleToFm(source, cancelledOptions, {}, &cancel);
  check(!cancelled.ok && cancelled.error == "cancelled", "FM rebuild honours cancellation");

  akseq::play::AkaoBank bank = makeOneRowBank();
  bank.sourcePcm[0].pcm = source.pcm;
  bank.sourcePcm[0].sampleRate = source.sampleRate;
  check(sampleToFmSourceCount(bank) == 1, "source count sees a sample-domain bank row before FM conversion");
  std::string error;
  check(applySampleToFmResultToBank(bank, 0, result, result.bestCandidate, &error),
        "FM result applies to a bank row: " + error);
  check(bank.genesisPatches.size() == 1 && bank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Fm &&
            bank.genesisPatches[0].hasFm &&
            bank.genesisPatches[0].fm == result.candidates.front().patch,
        "applying FM result writes the chosen patch and voice kind");
  check(sampleToFmSourceCount(bank) == 0, "source count drops a row once it is an FM instrument");

  akseq::play::AkaoBank dacBank = makeOneRowBank();
  SampleToFmOptions dacOptions = options;
  dacOptions.mode = SampleToFmMode::DacCopy;
  const SampleToFmResult dacResult = convertSampleToFm(source, dacOptions);
  check(applySampleToFmResultToBank(dacBank, 0, dacResult, -1, &error),
        "DAC result applies to a bank row: " + error);
  check(dacBank.genesisPatches[0].kind == akseq::config::GenesisVoiceKind::Dac &&
            !dacBank.genesisPatches[0].hasFm &&
            dacBank.sourcePcm[0].pcm == dacResult.dac.pcm &&
            dacBank.sourcePcm[0].sampleRate == 44100,
        "applying DAC result replaces the row PCM and marks a YM2612 DAC voice");
  check(sampleToFmSourceCount(dacBank) == 1, "source count keeps a converted DAC row available for reconversion");

  const SampleToFmDacResult preview = renderFmCandidatePreview(result.candidates.front().patch, 69, 0.2);
  check(preview.ok && !preview.pcm.empty() && preview.sampleRate == 44100u,
        "standalone FM candidate preview renders through GenesisRenderer");
  auto editedPatch = result.candidates.front().patch;
  editedPatch.feedback = static_cast<std::uint8_t>((editedPatch.feedback + 3u) & 7u);
  const SampleToFmResult edited =
      evaluateSampleToFmPatch(source, options, editedPatch, 69);
  check(edited.ok && edited.candidates.size() == 1 &&
            edited.candidates.front().patch.feedback == editedPatch.feedback &&
            !edited.candidates.front().renderedPcm.empty(),
        "hand-edited FM patch is re-rendered and rescored through the real renderer");
  check(!applySampleToFmResultToBank(bank, 0, result, -5, &error), "invalid candidate index is rejected");
  check(!applySampleToFmResultToBank(bank, 9, result, 0, &error), "out-of-range bank row is rejected");
}

void testConvertedSampleVgm() {
  using namespace akseq::codec::genesis;
  SampleToFmSource source;
  source.sampleRate = 44100;
  source.rootKey = 69;
  source.pcm = makeTone(0.12, 440.0, 44100.0, 69);

  SampleToFmOptions options;
  options.mode = SampleToFmMode::DacCopy;
  options.destination = SampleToFmDestination::Pwm32x;
  options.target = SampleToFmTarget::MegaDrive32X;
  const SampleToFmResult pwmResult = convertSampleToFm(source, options);
  check(pwmResult.ok && pwmResult.dac.ok, "PWM conversion succeeds for the VGM check");
  if (pwmResult.ok) {
    akseq::play::AkaoBank bank = makeOneRowBank();
    std::string error;
    check(applySampleToFmResultToBank(bank, 0, pwmResult, -1, &error),
          "PWM conversion applies to a single bank row: " + error);
    akseq::play::HubSchedule plan;
    plan.sourceDriver = "genesis";
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 24;
    plan.tempoMap.push_back({.tick = 0, .bpm = 120.0});
    akseq::play::ScheduleTrack track;
    track.id = 1;
    akseq::play::ScheduleNote note;
    note.track = 1;
    note.startTick = 0;
    note.durationTicks = 24;
    note.pitch = 69.0;
    note.program = 0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    plan.tracks.push_back(track);
    const auto exported = exportGenesisVgm(plan, bank);
    check(exported.ok(), "single-row converted PWM sample exports to VGM: " + exported.error.detail);
    if (exported.ok()) {
      check(exported.value.pwmNotes >= 1 && exported.value.skippedNotes == 0,
            "VGM export writes the converted PWM note rather than skipping it");
      std::string parseError;
      const auto parsed = parseVgm(exported.value.bytes, &parseError);
      check(parsed.has_value(), "converted PWM VGM parses: " + parseError);
      if (parsed.has_value()) {
        check(parsed->header.hasYm2612() && parsed->header.hasSn76489() && parsed->header.hasPwm(),
              "converted PWM VGM declares YM2612, SN76489 and 32X PWM");
      }
    }
  }

  SampleToFmOptions sega = options;
  sega.destination = SampleToFmDestination::SegaCdRf5c164;
  sega.target = SampleToFmTarget::MegaDriveSegaCd;
  const SampleToFmResult rfResult = convertSampleToFm(source, sega);
  check(rfResult.ok && rfResult.dac.ok, "Sega CD PCM conversion succeeds for the VGM check");
  if (rfResult.ok) {
    akseq::play::AkaoBank bank = makeOneRowBank();
    std::string error;
    check(applySampleToFmResultToBank(bank, 0, rfResult, -1, &error),
          "Sega CD conversion applies to a bank row: " + error);
    akseq::play::HubSchedule plan;
    plan.sourceDriver = "segacd";
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 24;
    plan.tempoMap.push_back({.tick = 0, .bpm = 120.0});
    akseq::play::ScheduleTrack track;
    track.id = 1;
    akseq::play::ScheduleNote note;
    note.track = 1;
    note.startTick = 0;
    note.durationTicks = 24;
    note.pitch = 69.0;
    note.program = 0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    plan.tracks.push_back(track);
    const auto exported = exportGenesisVgm(plan, bank);
    check(exported.ok(), "converted Sega CD PCM sample exports to VGM: " + exported.error.detail);
    if (exported.ok()) {
      std::string parseError;
      const auto parsed = parseVgm(exported.value.bytes, &parseError);
      check(parsed.has_value() && parsed->header.rf5c164Clock == 12500000,
            "converted Sega CD VGM declares the RF5C164 clock");
      check(exported.value.rf5c164Notes >= 1 && exported.value.skippedNotes == 0,
            "VGM export writes the converted Sega CD PCM note");
    }
  }
}

void testRealVgmSampleIfPresent() {
  namespace fs = std::filesystem;
  const fs::path path = fs::path(AKSEQ_SONIC_DIR) / "s1" / "02 Green Hill Zone.vgz";
  if (!fs::exists(path)) return;
  std::ifstream in(path, std::ios::binary);
  const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
  if (bytes.empty()) return;
  akseq::codec::genesis::GenesisImportOptions importOptions;
  importOptions.maxSeconds = 1.0;
  const auto imported = akseq::codec::genesis::importGenesisVgm(bytes, importOptions);
  check(imported.ok(), "Green Hill VGM imports for the real-sample conversion check");
  if (!imported.ok()) return;
  using namespace akseq::codec::genesis;
  const auto& bank = imported.value.bank;
  int bestRow = -1;
  double bestMetric = 1.0e9;
  SampleToFmAnalysis bestAnalysis;
  for (std::size_t i = 0; i < bank.sourcePcm.size() && i < bank.articulations.size(); ++i) {
    const auto& sp = bank.sourcePcm[i];
    if (sp.pcm.size() < 1000 || sp.pcm.size() > 22000) continue;
    SampleToFmSource src;
    src.pcm = sp.pcm;
    src.sampleRate = sp.sampleRate > 0 ? sp.sampleRate : bank.articulations[i].storedRateHz;
    src.rootKey = sp.rootKey >= 0 ? sp.rootKey : bank.articulations[i].unityKey;
    if (src.sampleRate == 0) continue;
    SampleToFmOptions probe;
    probe.maxAnalysisSeconds = 0.5;
    const SampleToFmAnalysis a = analyzeSampleToFm(src, probe);
    if (!a.valid) continue;
    const double seconds = static_cast<double>(sp.pcm.size()) / src.sampleRate;
    const double metric = a.noiseRatio + std::abs(seconds - 0.3) * 0.35;
    if (metric < bestMetric) {
      bestMetric = metric;
      bestRow = static_cast<int>(i);
      bestAnalysis = a;
    }
  }
  if (bestRow < 0) return;
  const auto& sp = bank.sourcePcm[static_cast<std::size_t>(bestRow)];
  SampleToFmSource src;
  src.pcm = sp.pcm;
  src.sampleRate = sp.sampleRate > 0 ? sp.sampleRate : bank.articulations[bestRow].storedRateHz;
  src.rootKey = sp.rootKey >= 0 ? sp.rootKey : bank.articulations[bestRow].unityKey;
  SampleToFmOptions options;
  options.maxAnalysisSeconds = 0.5;
  options.screenCandidates = 10;
  options.refineRounds = 1;
  options.refineBudget = 14;
  const SampleToFmResult result = convertSampleToFm(src, options);
  check(result.ok && result.candidates.size() == 8 && !result.candidates.front().renderedPcm.empty(),
        "a real Green Hill VGM sample fits all algorithms with renderer previews");
  if (result.ok && !result.candidates.empty()) {
    check(result.candidates.front().score > 0.25,
          "the real-sample FM fit finds a usable candidate");
    std::cout << "  real sample row=" << bestRow << " noise=" << bestAnalysis.noiseRatio
              << " best=" << result.candidates.front().score
              << " alg=" << static_cast<int>(result.candidates.front().algorithm)
              << " evals=" << result.evaluations
              << " elapsed=" << result.elapsedSeconds << "s\n";
  }
}

void testGenesisOutputDriverVgm() {
  using namespace akseq::driver;
  using namespace akseq::codec::genesis;
  const OutputDriver* driver = outputDriverById("genesis");
  check(driver != nullptr && !driver->isReadOnly(), "the Genesis output driver is a writable VGM writer");
  if (driver == nullptr) return;
  akseq::play::AkaoBank bank = makeOneRowBank();
  bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
  bank.genesisPatches[0].hasFm = true;
  auto& patch = bank.genesisPatches[0].fm;
  patch.algorithm = 4;
  patch.feedback = 4;
  for (auto& op : patch.operators) {
    op.mul = 1;
    op.totalLevel = 0;
    op.attackRate = 31;
    op.decayRate = 0;
    op.sustainRate = 0;
    op.releaseRate = 12;
    op.sustainLevel = 0;
  }
  akseq::hub::HubScore hub;
  hub.timing.ticksPerQuarter = 48;
  hub.timing.lengthTicks = 24;
  akseq::hub::HubTempoPoint tempo;
  tempo.tick = 0;
  tempo.bpm = 120.0;
  hub.timing.tempoMap.push_back(tempo);
  akseq::hub::HubTrack track;
  track.id = 1;
  akseq::hub::HubProgramChange program;
  program.tick = 0;
  program.program = 0;
  track.programs.push_back(program);
  akseq::hub::HubNote note;
  note.startTick = 0;
  note.durationTicks = 24;
  note.pitch = 69.0;
  note.velocity = 1.0;
  track.notes.push_back(note);
  hub.tracks.push_back(track);
  akseq::codec::akao::Sequence dummySequence;
  OutputRequest request;
  request.sequence = &dummySequence;
  request.bank = &bank;
  request.hub = &hub;
  request.sourceDriverId = "genesis";
  request.title = "VGM driver test";
  const auto encoded = driver->encode(request);
  check(encoded.ok(), "GenesisOutputDriver::encode writes VGM: " + encoded.error.detail);
  if (!encoded.ok()) return;
  check(encoded.value.form == OutputForm::VgmFile, "the Genesis writer returns OutputForm::VgmFile");
  check(encoded.value.bytes.size() > 0x100 && encoded.value.bytes[0] == 'V' &&
            encoded.value.bytes[1] == 'g' && encoded.value.bytes[2] == 'm',
        "the driver output is a complete VGM stream");
  std::string parseError;
  const auto parsed = parseVgm(encoded.value.bytes, &parseError);
  check(parsed.has_value(), "the driver-written VGM parses: " + parseError);
  if (parsed.has_value()) {
    check(parsed->header.hasYm2612() && parsed->header.hasSn76489(),
          "the driver-written VGM declares YM2612 and SN76489");
  }
  check(!encoded.value.report.diagnostics.empty(), "the driver reports its VGM note counts");
}

void testAttackSustainAndTimeMorph() {
  using namespace akseq::codec::genesis;

  // 1. Bright harmonic attack decaying into a mellow sustained loop.
  SampleToFmSource brightSrc;
  brightSrc.sampleRate = 44100;
  brightSrc.rootKey = 60;
  brightSrc.looped = true;
  brightSrc.loopStart = 8820;   // 200 ms
  brightSrc.loopEnd = 17640;    // 400 ms
  const double f0 = 440.0 * std::pow(2.0, (60.0 - 69.0) / 12.0);
  brightSrc.pcm.resize(17640);
  for (std::size_t i = 0; i < brightSrc.pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    const double brightEnv = std::exp(-t * 14.0);
    const double y = 0.60 * std::sin(2.0 * 3.14159265358979323846 * f0 * t) +
                     0.35 * brightEnv * std::sin(2.0 * 3.14159265358979323846 * 2.0 * f0 * t) +
                     0.30 * brightEnv * std::sin(2.0 * 3.14159265358979323846 * 3.0 * f0 * t) +
                     0.22 * brightEnv * std::sin(2.0 * 3.14159265358979323846 * 5.0 * f0 * t);
    brightSrc.pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(y * 24000.0), -32767L, 32767L));
  }

  SampleToFmOptions atkOpts;
  atkOpts.mode = SampleToFmMode::FmRebuild;
  atkOpts.algorithmMask = (1 << 0) | (1 << 4);
  atkOpts.screenCandidates = 12;
  atkOpts.refineRounds = 1;
  atkOpts.refineBudget = 16;
  atkOpts.fitAttackSustain = true;
  atkOpts.fitDetune = true;
  atkOpts.maxAnalysisSeconds = 0.55;
  const SampleToFmResult atkRes = convertSampleToFm(brightSrc, atkOpts);
  check(atkRes.ok && !atkRes.candidates.empty(), "attack+sustain FM fit succeeds");
  if (atkRes.ok && !atkRes.candidates.empty()) {
    const auto& best = atkRes.candidates.front();
    std::cout << "  attack+sustain fit: best=" << best.score << " harm=" << best.harmonicScore
              << " env=" << best.envelopeScore << " alg=" << static_cast<int>(best.algorithm)
              << " evals=" << atkRes.evaluations << " elapsed=" << atkRes.elapsedSeconds << "s\n";
    check(best.score > 0.72, "attack+sustain fit achieves strong overall match");
    check(best.harmonicScore > 0.80, "attack+sustain fit achieves strong harmonic match");
  }

  // 2. Time-based FM morphing on a sweeping waveform with loop capture.
  SampleToFmSource morphSrc;
  morphSrc.sampleRate = 44100;
  morphSrc.rootKey = 60;
  morphSrc.looped = true;
  morphSrc.loopStart = 4410;   // 100 ms
  morphSrc.loopEnd = 17640;    // 400 ms
  morphSrc.pcm.resize(17640);
  for (std::size_t i = 0; i < morphSrc.pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    const double sweep = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * t / 0.4);
    const double y = 0.55 * std::sin(2.0 * 3.14159265358979323846 * f0 * t) +
                     0.40 * sweep * std::sin(2.0 * 3.14159265358979323846 * 2.0 * f0 * t) +
                     0.35 * sweep * std::sin(2.0 * 3.14159265358979323846 * 4.0 * f0 * t);
    morphSrc.pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(y * 24000.0), -32767L, 32767L));
  }
  SampleToFmOptions morphOpts = atkOpts;
  morphOpts.algorithmMask = (1 << 4);
  morphOpts.fitTimeMorph = true;
  morphOpts.morphStepMs = 40;
  morphOpts.morphMaxFrames = 12;
  const SampleToFmResult morphRes = convertSampleToFm(morphSrc, morphOpts);
  check(morphRes.ok && !morphRes.candidates.empty(), "time-morph FM fit succeeds");
  if (morphRes.ok && !morphRes.candidates.empty()) {
    const auto& patch = morphRes.candidates.front().patch;
    std::cout << "  time-morph fit: frames=" << patch.morphFrames.size()
              << " loop=" << (patch.morphLoop ? 1 : 0)
              << " range=" << patch.morphLoopStartMs << ".." << patch.morphLoopEndMs << "ms\n";
    check(patch.morphFrames.size() >= 2, "time-morph captures multiple FM keyframes");
    check(patch.morphLoop && patch.morphLoopEndMs > patch.morphLoopStartMs,
          "time-morph captures loop start/end on looped source");

    // Verify exportGenesisVgm emits mid-note YM2612 TL updates (reg 0x40..0x4F) after sample 0.
    akseq::play::AkaoBank bank = makeOneRowBank();
    bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
    bank.genesisPatches[0].hasFm = true;
    bank.genesisPatches[0].fm = patch;
    akseq::play::HubSchedule plan;
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 96;
    akseq::hub::HubTempoPoint tempo;
    tempo.tick = 0;
    tempo.bpm = 120.0;
    plan.tempoMap.push_back(tempo);
    akseq::play::ScheduleTrack track;
    track.id = 1;
    akseq::play::ScheduleNote note;
    note.track = 1;
    note.startTick = 0;
    note.durationTicks = 96;
    note.program = 0;
    note.pitch = 60.0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    plan.tracks.push_back(track);
    const auto exported = exportGenesisVgm(plan, bank);
    check(exported.ok(), "morph FM patch exports to VGM: " + exported.error.detail);
    if (exported.ok()) {
      std::string parseError;
      const auto parsed = parseVgm(exported.value.bytes, &parseError);
      int midNoteTlWrites = 0;
      if (parsed.has_value()) {
        for (const auto& w : parsed->writes) {
          if (w.kind == VgmWriteKind::Ym2612 && w.sample > 0 && w.reg >= 0x40 && w.reg <= 0x4F) {
            ++midNoteTlWrites;
          }
        }
      }
      check(midNoteTlWrites > 0,
            "morph FM VGM emits mid-note YM2612 TL writes (count=" + std::to_string(midNoteTlWrites) + ")");
    }
  }
}

void testWarmTimbreNotGrating() {
  using namespace akseq::codec::genesis;

  SampleToFmSource warm;
  warm.sampleRate = 44100;
  warm.rootKey = 60;
  warm.looped = true;
  warm.loopStart = 4410;
  warm.loopEnd = 17640;
  const double f0 = 440.0 * std::pow(2.0, (60.0 - 69.0) / 12.0);
  warm.pcm.resize(17640);
  for (std::size_t i = 0; i < warm.pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    const double y = 0.65 * std::sin(2.0 * kPi * f0 * t) +
                     0.22 * std::sin(2.0 * kPi * 2.0 * f0 * t + 0.15) +
                     0.10 * std::sin(2.0 * kPi * 3.0 * f0 * t + 0.30) +
                     0.04 * std::sin(2.0 * kPi * 4.0 * f0 * t + 0.45);
    warm.pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(y * 26000.0), -32767L, 32767L));
  }

  SampleToFmOptions opts;
  opts.mode = SampleToFmMode::FmRebuild;
  opts.algorithmMask = 0xFF;
  opts.screenCandidates = 16;
  opts.refineRounds = 2;
  opts.refineBudget = 24;
  opts.fitAttackSustain = true;
  opts.fitDetune = true;
  opts.maxAnalysisSeconds = 0.55;
  const SampleToFmResult res = convertSampleToFm(warm, opts);
  check(res.ok && !res.candidates.empty(), "warm timbre FM fit succeeds");
  if (!res.ok || res.candidates.empty()) return;

  const auto& best = res.candidates.front();
  std::cout << "  warm timbre fit: best=" << best.score << " harm=" << best.harmonicScore
            << " alg=" << static_cast<int>(best.algorithm)
            << " fb=" << static_cast<int>(best.patch.feedback)
            << " evals=" << res.evaluations << " elapsed=" << res.elapsedSeconds << "s\n";
  check(best.score > 0.80, "warm timbre fit overall score > 0.80");
  check(best.harmonicScore > 0.85, "warm timbre fit harmonic score > 0.85");

  // Render through GenesisRenderer at unity gain and check upper-harmonic energy & clipping.
  akseq::play::AkaoBank bank = makeOneRowBank();
  bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
  bank.genesisPatches[0].hasFm = true;
  bank.genesisPatches[0].fm = best.patch;

  akseq::play::HubSchedule plan;
  plan.ticksPerQuarter = 48;
  plan.lengthTicks = 96;
  akseq::hub::HubTempoPoint tempo;
  tempo.tick = 0;
  tempo.bpm = 120.0;
  plan.tempoMap.push_back(tempo);
  akseq::play::ScheduleTrack track;
  track.id = 1;
  akseq::play::ScheduleNote note;
  note.track = 1;
  note.startTick = 0;
  note.durationTicks = 96;
  note.program = 0;
  note.pitch = 60.0;
  note.velocity = 1.0;
  track.notes.push_back(note);
  plan.tracks.push_back(track);

  akseq::play::GenesisRendererConfig cfg;
  cfg.sampleRate = 44100;
  cfg.oversample = 2;
  cfg.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(cfg, bank);
  std::string err;
  check(renderer.configureFromPlan(plan, &err), "warm timbre configures GenesisRenderer: " + err);
  std::vector<float> left(22050, 0.0f);
  std::vector<float> right(22050, 0.0f);
  renderer.render(left.data(), right.data(), left.size());

  float maxAbs = 0.0f;
  for (float s : left) maxAbs = std::max(maxAbs, std::abs(s));
  check(maxAbs < 0.99f, "warm timbre renders without clipping (peak=" + std::to_string(maxAbs) + ")");

  // Measure harmonics 1..4 vs 9..24 in steady body (frames 8820..17640).
  const std::size_t start = 8820;
  const std::size_t len = 4096;
  auto harmonicAmp = [&](int h) {
    double re = 0.0, im = 0.0;
    for (std::size_t i = 0; i < len; ++i) {
      const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(len - 1));
      const double ang = -2.0 * kPi * static_cast<double>(h) * f0 * static_cast<double>(i) / 44100.0;
      const double s = static_cast<double>(left[start + i]) * w;
      re += s * std::cos(ang);
      im += s * std::sin(ang);
    }
    return std::hypot(re, im);
  };
  double lowE = 0.0, highE = 0.0;
  for (int h = 1; h <= 4; ++h) {
    const double a = harmonicAmp(h);
    lowE += a * a;
  }
  for (int h = 9; h <= 24; ++h) {
    const double a = harmonicAmp(h);
    highE += a * a;
  }
  const double ratioDb = 10.0 * std::log10(std::max(highE, 1.0e-18) / std::max(lowE, 1.0e-18));
  std::cout << "  warm timbre harmonics 9..24 vs 1..4: " << ratioDb << " dB (peak=" << maxAbs << ")\n";
  check(ratioDb <= -16.0, "warm timbre upper harmonics <= -16 dB (got " + std::to_string(ratioDb) + " dB)");

  // Also check multi-carrier algorithm 7 carrier headroom has zero clipping.
  SampleToFmOptions alg7Opts = opts;
  alg7Opts.algorithmMask = (1 << 7);
  const SampleToFmResult alg7Res = convertSampleToFm(warm, alg7Opts);
  if (alg7Res.ok && !alg7Res.candidates.empty()) {
    akseq::play::AkaoBank b7 = makeOneRowBank();
    b7.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
    b7.genesisPatches[0].hasFm = true;
    b7.genesisPatches[0].fm = alg7Res.candidates.front().patch;
    akseq::play::GenesisRenderer r7(cfg, b7);
    if (r7.configureFromPlan(plan, &err)) {
      std::fill(left.begin(), left.end(), 0.0f);
      std::fill(right.begin(), right.end(), 0.0f);
      r7.render(left.data(), right.data(), left.size());
      float p7 = 0.0f;
      for (float s : left) p7 = std::max(p7, std::abs(s));
      check(p7 < 0.99f, "alg 7 multi-carrier renders without clipping (peak=" + std::to_string(p7) + ")");
    }
  }
}

void testDetunedAndOctaveShiftedSampleInTune() {
  using namespace akseq::codec::genesis;

  // Header says rootKey=60 (C4 = 261.63 Hz), but actual waveform is +1235 cents (~533.9 Hz).
  constexpr double kTargetCents = 1235.0;
  const double expectedHz = 440.0 * std::pow(2.0, ((60.0 + kTargetCents / 100.0) - 69.0) / 12.0);
  SampleToFmSource shifted;
  shifted.sampleRate = 44100;
  shifted.rootKey = 60;
  shifted.looped = true;
  shifted.loopStart = 4410;
  shifted.loopEnd = 17640;
  shifted.pcm.resize(17640);
  for (std::size_t i = 0; i < shifted.pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    const double y = 0.72 * std::sin(2.0 * kPi * expectedHz * t) +
                     0.20 * std::sin(2.0 * kPi * 2.0 * expectedHz * t);
    shifted.pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(y * 24000.0), -32767L, 32767L));
  }

  SampleToFmOptions opts;
  opts.mode = SampleToFmMode::FmRebuild;
  opts.algorithmMask = 0xFF;
  opts.screenCandidates = 12;
  opts.refineRounds = 1;
  opts.refineBudget = 16;
  opts.fitAttackSustain = true;
  opts.fitDetune = true;
  opts.maxAnalysisSeconds = 0.50;
  const SampleToFmResult res = convertSampleToFm(shifted, opts);
  check(res.ok && !res.candidates.empty(), "octave+cent shifted FM fit succeeds");
  if (!res.ok || res.candidates.empty()) return;

  const auto& best = res.candidates.front();
  std::cout << "  detuned+octave fit: best=" << best.score
            << " alg=" << static_cast<int>(best.algorithm)
            << " offsetCents=" << best.patch.pitchOffsetCents
            << " analysisHz=" << res.analysis.fundamentalHz << "\n";
  check(best.score > 0.85, "detuned+octave fit achieves score > 0.85 (got " + std::to_string(best.score) + ")");
  check(std::abs(best.patch.pitchOffsetCents - kTargetCents) <= 15.0,
        "detuned+octave patch pitchOffsetCents within 15c of +1235c (got " +
            std::to_string(best.patch.pitchOffsetCents) + "c)");

  // Render BOTH source sample and fitted FM patch at key 60 through GenesisRenderer and compare Hz.
  auto measurePeakHz = [](const std::vector<float>& buf, double sr) -> double {
    const std::size_t start = buf.size() >= 8192 ? 4096 : 0;
    const std::size_t len = std::min<std::size_t>(4096, buf.size() - start);
    const std::size_t minLag = static_cast<std::size_t>(sr / 2000.0);
    const std::size_t maxLag = std::min<std::size_t>(len / 2, static_cast<std::size_t>(sr / 80.0));
    std::vector<double> cmndf(maxLag + 1, 1.0);
    double rsum = 0.0;
    for (std::size_t tau = 1; tau <= maxLag; ++tau) {
      const std::size_t n = std::min<std::size_t>(len - tau, 1024);
      double diff = 0.0;
      for (std::size_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(buf[start + i]) - static_cast<double>(buf[start + i + tau]);
        diff += d * d;
      }
      rsum += diff;
      cmndf[tau] = rsum > 1.0e-15 ? (diff * static_cast<double>(tau)) / rsum : 1.0;
    }
    std::size_t bestTau = minLag;
    for (std::size_t tau = minLag; tau <= maxLag; ++tau) {
      if (cmndf[tau] < 0.15) {
        while (tau + 1 <= maxLag && cmndf[tau + 1] < cmndf[tau]) ++tau;
        bestTau = tau;
        break;
      }
    }
    double refined = static_cast<double>(bestTau);
    if (bestTau > minLag && bestTau < maxLag) {
      const double y0 = cmndf[bestTau - 1], y1 = cmndf[bestTau], y2 = cmndf[bestTau + 1];
      const double denom = y0 - 2.0 * y1 + y2;
      if (std::abs(denom) > 1.0e-12) refined += std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
    }
    return sr / refined;
  };

  akseq::play::HubSchedule plan;
  plan.ticksPerQuarter = 48;
  plan.lengthTicks = 96;
  akseq::hub::HubTempoPoint tempo;
  tempo.tick = 0;
  tempo.bpm = 120.0;
  plan.tempoMap.push_back(tempo);
  akseq::play::ScheduleTrack track;
  track.id = 1;
  akseq::play::ScheduleNote note;
  note.track = 1;
  note.startTick = 0;
  note.durationTicks = 96;
  note.program = 0;
  note.pitch = 60.0;
  note.velocity = 1.0;
  track.notes.push_back(note);
  plan.tracks.push_back(track);

  SampleToFmAuditionRequest srcReq;
  srcReq.kind = SampleToFmAuditionRequest::Kind::Pcm;
  srcReq.pcm = shifted.pcm;
  srcReq.sampleRate = shifted.sampleRate;
  srcReq.key = 60;
  srcReq.rootKey = 60;
  srcReq.looped = shifted.looped;
  srcReq.loopStart = shifted.loopStart;
  srcReq.loopEnd = shifted.loopEnd;
  akseq::play::AkaoBank srcBank = makeSampleToFmAuditionBank(srcReq);

  SampleToFmAuditionRequest fmReq;
  fmReq.kind = SampleToFmAuditionRequest::Kind::FmPatch;
  fmReq.key = 60;
  fmReq.fmPatch = best.patch;
  akseq::play::AkaoBank fmBank = makeSampleToFmAuditionBank(fmReq);

  akseq::play::GenesisRendererConfig cfg;
  cfg.sampleRate = 44100;
  cfg.oversample = 2;
  cfg.targetDriver = "genesis";
  std::string err;
  std::vector<float> srcL(22050, 0.0f), srcR(22050, 0.0f);
  std::vector<float> fmL(22050, 0.0f), fmR(22050, 0.0f);
  {
    akseq::play::GenesisRenderer r(cfg, srcBank);
    check(r.configureFromPlan(plan, &err), "source audition configures GenesisRenderer: " + err);
    r.render(srcL.data(), srcR.data(), srcL.size());
  }
  {
    akseq::play::GenesisRenderer r(cfg, fmBank);
    check(r.configureFromPlan(plan, &err), "FM audition configures GenesisRenderer: " + err);
    r.render(fmL.data(), fmR.data(), fmL.size());
  }
  const double srcHz = measurePeakHz(srcL, 44100.0);
  const double fmHz = measurePeakHz(fmL, 44100.0);
  const double centsDiff = 1200.0 * std::log2(std::max(1.0, fmHz) / std::max(1.0, srcHz));
  std::cout << "  rendered pitch: src=" << srcHz << " Hz, fm=" << fmHz << " Hz, diff=" << centsDiff << " cents\n";
  check(std::abs(centsDiff) <= 20.0,
        "rendered FM pitch matches source within 20c (diff=" + std::to_string(centsDiff) + "c)");

  // Verify exportGenesisVgm writes the shifted YM2612 FNUM/BLOCK matching +1235 cents.
  const auto exported = exportGenesisVgm(plan, fmBank);
  check(exported.ok(), "shifted FM patch exports to VGM: " + exported.error.detail);
  if (exported.ok()) {
    std::string parseError;
    const auto parsed = parseVgm(exported.value.bytes, &parseError);
    int a0 = -1, a4 = -1;
    if (parsed.has_value()) {
      for (const auto& w : parsed->writes) {
        if (w.kind == VgmWriteKind::Ym2612 && w.port == 0 && w.reg == 0xA0) a0 = w.value;
        if (w.kind == VgmWriteKind::Ym2612 && w.port == 0 && w.reg == 0xA4) a4 = w.value;
      }
    }
    check(a0 >= 0 && a4 >= 0, "VGM contains YM2612 FNUM/BLOCK writes for shifted FM note");
    if (a0 >= 0 && a4 >= 0) {
      const int fnum = a0 | ((a4 & 0x07) << 8);
      const int block = (a4 >> 3) & 0x07;
      constexpr double kYmNativeRate = 7670453.0 / 144.0;
      const double vgmHz = static_cast<double>(fnum) * std::ldexp(1.0, block - 1) * kYmNativeRate / 1048576.0;
      const double vgmCents = 1200.0 * std::log2(std::max(1.0, vgmHz) / std::max(1.0, srcHz));
      std::cout << "  VGM pitch: block=" << block << " fnum=" << fnum
                << " hz=" << vgmHz << " diff=" << vgmCents << " cents\n";
      check(std::abs(vgmCents) <= 20.0,
            "VGM YM2612 FNUM/BLOCK matches shifted pitch within 20c (diff=" + std::to_string(vgmCents) + "c)");
    }
  }
}

void testInSongMultiRegionAndTransposedTuning() {
  using namespace akseq::codec::genesis;

  auto measureYinHz = [](const std::vector<float>& buf, double sr) -> double {
    const std::size_t start = buf.size() >= 8192 ? 4096 : 0;
    const std::size_t len = std::min<std::size_t>(4096, buf.size() - start);
    if (len < 128) return 0.0;
    const std::size_t minLag = std::max<std::size_t>(4, static_cast<std::size_t>(sr / 4500.0));
    const std::size_t maxLag = std::min<std::size_t>(len / 2, static_cast<std::size_t>(sr / 45.0));
    if (maxLag <= minLag + 2) return 0.0;
    std::vector<double> cmndf(maxLag + 1, 1.0);
    double rsum = 0.0;
    for (std::size_t tau = 1; tau <= maxLag; ++tau) {
      const std::size_t n = std::min<std::size_t>(len - tau, 1024);
      double diff = 0.0;
      for (std::size_t i = 0; i < n; ++i) {
        const double d = static_cast<double>(buf[start + i]) - static_cast<double>(buf[start + i + tau]);
        diff += d * d;
      }
      rsum += diff;
      cmndf[tau] = rsum > 1.0e-15 ? (diff * static_cast<double>(tau)) / rsum : 1.0;
    }
    std::size_t bestTau = 0;
    for (std::size_t tau = minLag; tau <= maxLag; ++tau) {
      if (cmndf[tau] < 0.15) {
        while (tau + 1 <= maxLag && cmndf[tau + 1] < cmndf[tau]) ++tau;
        bestTau = tau;
        break;
      }
    }
    if (bestTau == 0) {
      double bestVal = 1.0e9;
      for (std::size_t tau = minLag; tau <= maxLag; ++tau) {
        if (cmndf[tau] < bestVal) {
          bestVal = cmndf[tau];
          bestTau = tau;
        }
      }
    }
    if (bestTau == 0) return 0.0;
    double refined = static_cast<double>(bestTau);
    if (bestTau > minLag && bestTau < maxLag) {
      const double y0 = cmndf[bestTau - 1], y1 = cmndf[bestTau], y2 = cmndf[bestTau + 1];
      const double denom = y0 - 2.0 * y1 + y2;
      if (std::abs(denom) > 1.0e-12) refined += std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
    }
    return sr / refined;
  };

  auto midiHz = [](double midi) { return 440.0 * std::pow(2.0, (midi - 69.0) / 12.0); };

  // 1) Multi-region key-split + pitchRatio + key-mapped drum routing test.
  {
    akseq::play::AkaoBank bank;
    bank.articulations.resize(3);
    bank.genesisPatches.resize(3);
    bank.sourcePcm.resize(3);
    bank.programMap = {0};

    auto makeSineFm = [](int offsetCents) {
      akseq::config::FmPatch p;
      p.algorithm = 7;
      p.feedback = 0;
      p.pitchOffsetCents = offsetCents;
      for (int op = 0; op < 4; ++op) {
        p.operators[static_cast<std::size_t>(op)].mul = 1;
        p.operators[static_cast<std::size_t>(op)].totalLevel = (op == 3) ? 8 : 127;
        p.operators[static_cast<std::size_t>(op)].attackRate = 31;
        p.operators[static_cast<std::size_t>(op)].releaseRate = 12;
      }
      return p;
    };

    // Row 0: low split (+1235c offset); Row 1: high split (-525c offset); Row 2: drum (unity 60, +200c offset).
    const std::array<int, 3> offsets{1235, -525, 200};
    const std::array<int, 3> roots{60, 60, 60};
    for (int i = 0; i < 3; ++i) {
      bank.articulations[static_cast<std::size_t>(i)].unityKey = roots[static_cast<std::size_t>(i)];
      bank.articulations[static_cast<std::size_t>(i)].storedRateHz = 44100;
      bank.genesisPatches[static_cast<std::size_t>(i)].kind = akseq::config::GenesisVoiceKind::Fm;
      bank.genesisPatches[static_cast<std::size_t>(i)].hasFm = true;
      bank.genesisPatches[static_cast<std::size_t>(i)].fm = makeSineFm(offsets[static_cast<std::size_t>(i)]);
    }

    akseq::play::HubSchedule plan;
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 96;
    plan.tempoMap.push_back({0, 120.0});

    akseq::hub::HubInstrument splitInst;
    splitInst.id = "test:split";
    splitInst.kind = akseq::hub::HubInstrument::Kind::Melodic;
    {
      akseq::hub::HubRegion low;
      low.lowKey = 0;
      low.highKey = 59;
      low.sample = "test:smp:0";
      low.pitchRatio = 1.0;
      splitInst.regions.push_back(low);
      akseq::hub::HubRegion high;
      high.lowKey = 60;
      high.highKey = 127;
      high.sample = "test:smp:1";
      high.pitchRatio = 1.5;  // +701.955 cents
      splitInst.regions.push_back(high);
    }
    plan.instruments.push_back(splitInst);

    akseq::hub::HubInstrument drumInst;
    drumInst.id = "test:drum";
    drumInst.kind = akseq::hub::HubInstrument::Kind::Drum;
    {
      akseq::hub::HubRegion r;
      r.lowKey = 24;
      r.highKey = 48;
      r.sample = "test:smp:2";
      r.pitchRatio = 1.0;
      drumInst.regions.push_back(r);
    }
    plan.instruments.push_back(drumInst);

    for (int i = 0; i < 3; ++i) {
      akseq::hub::HubSample s;
      s.id = "test:smp:" + std::to_string(i);
      s.rootKey = roots[static_cast<std::size_t>(i)];
      s.sampleRate = 44100;
      plan.samples.push_back(s);
    }

    struct Case {
      const char* label;
      std::string instId;
      bool drum;
      double noteKey;
      double expectedPitch;
    };
    const std::vector<Case> cases{
        {"low split key 48", "test:split", false, 48.0, 48.0 + 12.35},
        {"low split key 55", "test:split", false, 55.0, 55.0 + 12.35},
        {"high split+ratio key 67", "test:split", false, 67.0, 67.0 - 5.25 + 12.0 * std::log2(1.5)},
        {"high split+ratio key 74", "test:split", false, 74.0, 74.0 - 5.25 + 12.0 * std::log2(1.5)},
        {"key-mapped drum key 36", "test:drum", true, 36.0, 60.0 + 2.00},
    };
    for (const auto& c : cases) {
      akseq::play::HubSchedule p = plan;
      akseq::play::ScheduleTrack t;
      t.id = 1;
      t.percussion = c.drum;
      akseq::play::ScheduleNote n;
      n.track = 1;
      n.startTick = 0;
      n.durationTicks = 96;
      n.program = 0;
      n.instrumentId = c.instId;
      n.pitch = c.noteKey;
      n.velocity = 1.0;
      n.percussion = c.drum;
      t.notes.push_back(n);
      p.tracks.push_back(t);

      akseq::play::GenesisRendererConfig cfg;
      cfg.sampleRate = 44100;
      cfg.oversample = 2;
      cfg.targetDriver = "genesis";
      std::string err;
      akseq::play::GenesisRenderer r(cfg, bank);
      check(r.configureFromPlan(p, &err), std::string("multi-region configures renderer: ") + err);
      std::vector<float> L(22050, 0.0f), R(22050, 0.0f);
      r.render(L.data(), R.data(), L.size());
      const double expectedHz = midiHz(c.expectedPitch);
      const double gotHz = measureYinHz(L, 44100.0);
      const double diff = 1200.0 * std::log2(std::max(1.0, gotHz) / std::max(1.0, expectedHz));
      std::cout << "  in-song " << c.label << ": expected=" << expectedHz
                << " Hz got=" << gotHz << " Hz diff=" << diff << " c\n";
      check(std::abs(diff) <= 20.0,
            std::string("in-song ") + c.label + " pitch within 20c (diff=" + std::to_string(diff) + "c)");

      const auto exported = exportGenesisVgm(p, bank);
      check(exported.ok(), std::string("in-song VGM export ") + c.label + ": " + exported.error.detail);
      if (exported.ok()) {
        std::string parseErr;
        const auto parsed = parseVgm(exported.value.bytes, &parseErr);
        int a0 = -1, a4 = -1;
        if (parsed.has_value()) {
          for (const auto& w : parsed->writes) {
            if (w.kind == VgmWriteKind::Ym2612 && w.port == 0 && w.reg == 0xA0) a0 = w.value;
            if (w.kind == VgmWriteKind::Ym2612 && w.port == 0 && w.reg == 0xA4) a4 = w.value;
          }
        }
        check(a0 >= 0 && a4 >= 0, std::string("VGM writes FNUM/BLOCK for ") + c.label);
        if (a0 >= 0 && a4 >= 0) {
          const int fnum = a0 | ((a4 & 0x07) << 8);
          const int block = (a4 >> 3) & 0x07;
          constexpr double kYmNativeRate = 7670453.0 / 144.0;
          const double vgmHz = static_cast<double>(fnum) * std::ldexp(1.0, block - 1) * kYmNativeRate / 1048576.0;
          const double vgmDiff = 1200.0 * std::log2(std::max(1.0, vgmHz) / std::max(1.0, expectedHz));
          check(std::abs(vgmDiff) <= 20.0,
                std::string("VGM ") + c.label + " pitch within 20c (diff=" + std::to_string(vgmDiff) + "c)");
        }
      }
    }
  }

  // 2) Seed variation check: two distinct seeds run deterministically and succeed.
  {
    SampleToFmSource src;
    src.sampleRate = 44100;
    src.rootKey = 60;
    src.pcm = makeTone(0.35, midiHz(60.0), 44100.0, 60);
    SampleToFmOptions o1;
    o1.dacSeed = 0x2612u;
    o1.screenCandidates = 8;
    o1.refineRounds = 1;
    o1.refineBudget = 12;
    SampleToFmOptions o2 = o1;
    o2.dacSeed = std::max<std::uint32_t>(1u, 0x2612u ^ (2u * 0x9E3779B9u));
    const SampleToFmResult r1 = convertSampleToFm(src, o1);
    const SampleToFmResult r2 = convertSampleToFm(src, o2);
    check(r1.ok && !r1.candidates.empty() && r2.ok && !r2.candidates.empty(),
          "both fit seeds succeed");
    const SampleToFmResult r1b = convertSampleToFm(src, o1);
    check(r1b.ok && !r1b.candidates.empty() && r1.candidates.front().patch == r1b.candidates.front().patch,
          "same seed produces deterministic FM patch");
    std::cout << "  seed check: s1=" << r1.candidates.front().score
              << " alg=" << static_cast<int>(r1.candidates.front().algorithm)
              << " | s2=" << r2.candidates.front().score
              << " alg=" << static_cast<int>(r2.candidates.front().algorithm) << "\n";
  }

  // 3) Real-fixture in-song transposed pitch check (guarded if fixtures absent).
  const std::filesystem::path repoRoot = std::filesystem::path(AKSEQ_SONIC_DIR).parent_path();
  auto verifyRealSourceAtTransposedKey = [&](const char* label, const SampleToFmSource& src,
                                             int playKey) {
    SampleToFmOptions opts;
    opts.fitKey = src.rootKey;
    opts.screenCandidates = 12;
    opts.refineRounds = 1;
    opts.refineBudget = 16;
    const SampleToFmResult fit = convertSampleToFm(src, opts);
    check(fit.ok && !fit.candidates.empty(), std::string(label) + ": FM fit succeeds");
    if (!fit.ok || fit.candidates.empty()) return;
    const auto& best = fit.candidates.front();

    akseq::play::HubSchedule plan;
    plan.ticksPerQuarter = 48;
    plan.lengthTicks = 96;
    plan.tempoMap.push_back({0, 120.0});
    akseq::play::ScheduleTrack tr;
    tr.id = 1;
    akseq::play::ScheduleNote note;
    note.track = 1;
    note.startTick = 0;
    note.durationTicks = 96;
    note.program = 0;
    note.pitch = static_cast<double>(playKey);
    note.velocity = 1.0;
    tr.notes.push_back(note);
    plan.tracks.push_back(tr);

    SampleToFmAuditionRequest srcReq;
    srcReq.kind = SampleToFmAuditionRequest::Kind::Pcm;
    srcReq.pcm = src.pcm;
    srcReq.sampleRate = src.sampleRate;
    srcReq.key = playKey;
    srcReq.rootKey = src.rootKey;
    srcReq.fineTuneCents = src.fineTuneCents;
    srcReq.looped = src.looped;
    srcReq.loopStart = src.loopStart;
    srcReq.loopEnd = src.loopEnd;
    akseq::play::AkaoBank srcBank = makeSampleToFmAuditionBank(srcReq);

    SampleToFmAuditionRequest fmReq;
    fmReq.kind = SampleToFmAuditionRequest::Kind::FmPatch;
    fmReq.key = playKey;
    fmReq.fmPatch = best.patch;
    akseq::play::AkaoBank fmBank = makeSampleToFmAuditionBank(fmReq);

    akseq::play::GenesisRendererConfig cfg;
    cfg.sampleRate = 44100;
    cfg.oversample = 2;
    cfg.targetDriver = "genesis";
    std::string err;
    std::vector<float> srcL(22050, 0.0f), srcR(22050, 0.0f);
    std::vector<float> fmL(22050, 0.0f), fmR(22050, 0.0f);
    {
      akseq::play::GenesisRenderer r(cfg, srcBank);
      if (!r.configureFromPlan(plan, &err)) {
        check(false, std::string(label) + ": src configure failed: " + err);
        return;
      }
      r.render(srcL.data(), srcR.data(), srcL.size());
    }
    {
      akseq::play::GenesisRenderer r(cfg, fmBank);
      if (!r.configureFromPlan(plan, &err)) {
        check(false, std::string(label) + ": fm configure failed: " + err);
        return;
      }
      r.render(fmL.data(), fmR.data(), fmL.size());
    }
    const double srcHz = measureYinHz(srcL, 44100.0);
    const double fmHz = measureYinHz(fmL, 44100.0);
    const double centsDiff = 1200.0 * std::log2(std::max(1.0, fmHz) / std::max(1.0, srcHz));
    std::cout << "  real in-song " << label << " (root=" << src.rootKey << " play=" << playKey
              << " offsetCents=" << best.patch.pitchOffsetCents
              << " best=" << best.score << "): src=" << srcHz << " Hz fm=" << fmHz
              << " Hz diff=" << centsDiff << " c\n";
    check(std::abs(centsDiff) <= 25.0,
          std::string(label) + " in-song pitch within 25c (diff=" + std::to_string(centsDiff) + "c)");
  };

  // SMW 02 Title.spc (if present)
  const std::filesystem::path smwPath = repoRoot / "SMW" / "02 Title.spc";
  if (std::filesystem::exists(smwPath)) {
    std::ifstream in(smwPath, std::ios::binary);
    const std::vector<std::uint8_t> spc((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
    const auto songRes = akseq::codec::snes::decodeNinSpcSpc(spc);
    if (songRes.ok()) {
      std::string detail;
      const auto bank = akseq::play::buildNinSpcBankForImport(spc, songRes.value, &detail);
      if (bank != nullptr && !bank->articulations.empty()) {
        for (std::size_t i = 0; i < std::min<std::size_t>(3, bank->articulations.size()); ++i) {
          const auto& art = bank->articulations[i];
          if (art.sourceBrrOffset == 0 || art.sourceBrrBytes < 18 ||
              static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes > spc.size()) {
            continue;
          }
          const auto brr = akseq::play::decodeBrr(
              std::span<const std::uint8_t>(spc.data() + art.sourceBrrOffset, art.sourceBrrBytes));
          if (brr.pcm.size() < 64) continue;
          const akseq::play::RateTuningShift rateShift = akseq::play::rateTuningShift(
              art.storedRateHz > 0 ? static_cast<double>(art.storedRateHz) : 44100.0);
          SampleToFmSource src;
          src.pcm = brr.pcm;
          src.sampleRate = 32000;
          src.rootKey = art.unityKey + rateShift.semitones;
          src.fineTuneCents = art.fineTuneCents - rateShift.cents - art.loopPitchCorrectionCents;
          while (src.fineTuneCents > 50) { src.fineTuneCents -= 100; --src.rootKey; }
          while (src.fineTuneCents < -50) { src.fineTuneCents += 100; ++src.rootKey; }
          src.rootKey = std::clamp(src.rootKey, 0, 127);
          src.looped = brr.looped && brr.pcm.size() > 16;
          src.loopStart = 0;
          src.loopEnd = static_cast<std::uint32_t>(brr.pcm.size());
          if (src.looped) {
            std::uint32_t loopByte = 0;
            if (art.sourceBrrLoop > 0 && art.sourceBrrLoop < art.sourceBrrBytes) {
              loopByte = art.sourceBrrLoop;
            } else if (art.sourceBrrLoop >= art.sourceBrrOffset &&
                       art.sourceBrrLoop < art.sourceBrrOffset + art.sourceBrrBytes) {
              loopByte = art.sourceBrrLoop - art.sourceBrrOffset;
            }
            const std::size_t loopSample = static_cast<std::size_t>(loopByte / 9u) * 16u;
            src.loopStart = static_cast<std::uint32_t>(
                std::min(loopSample, brr.pcm.size() > 16 ? brr.pcm.size() - 16 : std::size_t{0}));
          }
          const int playKey = std::clamp(src.rootKey + 7, 48, 72);
          verifyRealSourceAtTransposedKey(("SMW row " + std::to_string(i)).c_str(), src, playKey);
          break;
        }
      }
    }
  } else {
    std::cout << "  SKIP: SMW/02 Title.spc not present\n";
  }

  // FF7PSF 101 The Prelude.minipsf (if present)
  const std::filesystem::path ff7Path = repoRoot / "FF7PSF" / "101 The Prelude.minipsf";
  if (std::filesystem::exists(ff7Path)) {
    const auto chain = akseq::psf::loadChain(ff7Path);
    if (chain.ok()) {
      const auto prog = akseq::psf::flatten(chain.value);
      if (prog.ok()) {
        const auto bank = akseq::play::AkaoBank::find(prog.value.image);
        if (bank.has_value() && !bank->articulations.empty()) {
          for (std::size_t row : {std::size_t{21}, std::size_t{46}, std::size_t{0}}) {
            if (row >= bank->articulations.size()) continue;
            akseq::sf2::Sf2PcmSample decoded;
            if (!akseq::sf2::decodeBankArticulationPcm(*bank, row, &decoded) || decoded.pcm.size() < 64) {
              continue;
            }
            SampleToFmSource src;
            src.pcm = decoded.pcm;
            src.sampleRate = decoded.sampleRate > 0 ? static_cast<unsigned>(decoded.sampleRate) : 44100u;
            src.rootKey = std::clamp(decoded.unityKey, 0, 127);
            src.fineTuneCents = decoded.fineTuneCents;
            src.looped = decoded.loopRepeat;
            src.loopStart = decoded.loopStart;
            src.loopEnd = decoded.loopEnd;
            const int playKey = std::clamp(src.rootKey + 5, 48, 72);
            verifyRealSourceAtTransposedKey(("FF7 row " + std::to_string(row)).c_str(), src, playKey);
          }
        }
      }
    }
  } else {
    std::cout << "  SKIP: FF7PSF/101 The Prelude.minipsf not present\n";
  }
}

void testCarrierAdsrAndLoudnessMatch() {
  using namespace akseq::codec::genesis;
  auto makeScaledTone = [](double amp, double decayRate) {
    SampleToFmSource src;
    src.sampleRate = 44100;
    src.rootKey = 60;
    const std::size_t frames = 22050;
    src.pcm.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
      const double t = static_cast<double>(i) / 44100.0;
      const double env = std::min(1.0, t / 0.008) * (0.25 + 0.75 * std::exp(-t * decayRate));
      const double w = 0.65 * std::sin(2.0 * kPi * 261.6256 * t) +
                       0.22 * std::sin(2.0 * kPi * 523.2511 * t) +
                       0.10 * std::sin(2.0 * kPi * 784.8767 * t);
      src.pcm[i] = static_cast<std::int16_t>(std::lround(w * env * amp * 32767.0));
    }
    return src;
  };
  auto measureRenderedRms = [](const akseq::play::AkaoBank& bank, int key) {
    akseq::play::HubSchedule sched;
    sched.ticksPerQuarter = 48;
    sched.tempoMap.push_back({0, 120.0});
    akseq::play::ScheduleTrack tr;
    akseq::play::ScheduleNote n;
    n.startTick = 0;
    n.durationTicks = 48;
    n.pitch = static_cast<double>(key);
    n.velocity = 1.0;
    n.program = 0;
    tr.notes.push_back(n);
    sched.tracks.push_back(tr);
    sched.lengthTicks = 60;
    akseq::play::GenesisRendererConfig cfg;
    cfg.sampleRate = 44100;
    cfg.oversample = 2;
    cfg.targetDriver = "genesis";
    akseq::play::GenesisRenderer r(cfg, bank);
    std::string cfgErr;
    if (!r.configureFromPlan(sched, &cfgErr)) return 0.0;
    std::vector<float> l(22050, 0.0f), rt(22050, 0.0f);
    r.render(l.data(), rt.data(), l.size());
    double sumSq = 0.0;
    for (float s : l) sumSq += static_cast<double>(s) * static_cast<double>(s);
    return std::sqrt(sumSq / static_cast<double>(l.size()));
  };

  const SampleToFmSource quiet = makeScaledTone(0.22, 6.0);
  const SampleToFmSource loud = makeScaledTone(0.90, 6.0);
  SampleToFmOptions opts;
  opts.mode = SampleToFmMode::FmRebuild;
  opts.algorithmMask = 0x10;  // alg 4
  opts.screenCandidates = 6;
  opts.refineBudget = 12;
  opts.refineRounds = 1;
  opts.fitEnvelope = true;
  const SampleToFmResult qRes = convertSampleToFm(quiet, opts);
  const SampleToFmResult lRes = convertSampleToFm(loud, opts);
  check(qRes.ok && lRes.ok && qRes.bestCandidate >= 0 && lRes.bestCandidate >= 0,
        "carrier ADSR/loudness fit succeeds for quiet and loud samples");
  const auto& qPatch = qRes.candidates[static_cast<std::size_t>(qRes.bestCandidate)].patch;
  const auto& lPatch = lRes.candidates[static_cast<std::size_t>(lRes.bestCandidate)].patch;
  // Compare rendered FM loudness against rendered PCM loudness of the quiet sample.
  akseq::play::AkaoBank srcQuietBank = makeOneRowBank();
  srcQuietBank.sourcePcm[0].pcm = quiet.pcm;
  srcQuietBank.sourcePcm[0].sampleRate = 44100;
  srcQuietBank.sourcePcm[0].rootKey = 60;
  srcQuietBank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Dac;
  akseq::play::AkaoBank fmQuietBank = makeOneRowBank();
  std::string err;
  check(applySampleToFmResultToBank(fmQuietBank, 0, qRes, qRes.bestCandidate, &err),
        "apply quiet FM result");
  const double srcQuietRms = measureRenderedRms(srcQuietBank, 60);
  const double fmQuietRms = measureRenderedRms(fmQuietBank, 60);
  const double diffDb =
      (srcQuietRms > 1e-6 && fmQuietRms > 1e-6) ? std::abs(20.0 * std::log10(fmQuietRms / srcQuietRms)) : 99.0;
  // In algorithm 4, carriers are operators 1 (S2) and 3 (S4). Compare the active (loudest) carrier.
  const int qActiveOp = qPatch.operators[1].totalLevel <= qPatch.operators[3].totalLevel ? 1 : 3;
  const int lActiveOp = lPatch.operators[1].totalLevel <= lPatch.operators[3].totalLevel ? 1 : 3;
  const auto& qActive = qPatch.operators[static_cast<std::size_t>(qActiveOp)];
  const auto& lActive = lPatch.operators[static_cast<std::size_t>(lActiveOp)];
  std::cout << "  carrier loudness: srcQuietRms=" << srcQuietRms << " fmQuietRms=" << fmQuietRms
            << " diffDb=" << diffDb
            << " qCarTL=" << static_cast<int>(qActive.totalLevel)
            << " lCarTL=" << static_cast<int>(lActive.totalLevel) << "\n";
  check(diffDb <= 4.0, "quiet FM output loudness matches source sample within 4 dB");
  check(qActive.totalLevel > lActive.totalLevel,
        "quiet source yields higher carrier TL attenuation than loud source");
  check(qActive.decayRate > 0 || qActive.sustainLevel > 0,
        "decaying source produces non-flat carrier ADSR envelope");
}

void testDrumSquareNoiseClassificationAndPsg() {
  using namespace akseq::codec::genesis;
  // 1. Pure 50% square wave -> PsgTone
  SampleToFmSource sq;
  sq.sampleRate = 44100;
  sq.rootKey = 69;
  sq.pcm.resize(22050);
  for (std::size_t i = 0; i < sq.pcm.size(); ++i) {
    const double ph = std::fmod(static_cast<double>(i) * 440.0 / 44100.0, 1.0);
    sq.pcm[i] = ph < 0.5 ? 20000 : -20000;
  }
  SampleToFmOptions sqOpts;
  sqOpts.target = SampleToFmTarget::MegaDrive;
  const SampleToFmAnalysis sqA = analyzeSampleToFm(sq, sqOpts);
  std::cout << "  square: score=" << sqA.squareScore << " isSq=" << sqA.isSquareWave
            << " rec=" << static_cast<int>(sqA.recommendedMode) << "\n";
  check(sqA.valid && sqA.isSquareWave && sqA.recommendedMode == SampleToFmMode::PsgTone,
        "pure 50% square wave is auto-classified as PSG Tone");

  // Pure sine & triangle must NOT be misclassified as square
  SampleToFmSource sine;
  sine.sampleRate = 44100;
  sine.rootKey = 69;
  sine.pcm.resize(22050);
  SampleToFmSource tri = sine;
  for (std::size_t i = 0; i < sine.pcm.size(); ++i) {
    const double ph = std::fmod(static_cast<double>(i) * 440.0 / 44100.0, 1.0);
    sine.pcm[i] = static_cast<std::int16_t>(std::lround(std::sin(2.0 * kPi * ph) * 20000.0));
    tri.pcm[i] = static_cast<std::int16_t>(std::lround((ph < 0.5 ? (4.0 * ph - 1.0) : (3.0 - 4.0 * ph)) * 20000.0));
  }
  check(!analyzeSampleToFm(sine, sqOpts).isSquareWave, "pure sine is not misclassified as square wave");
  check(!analyzeSampleToFm(tri, sqOpts).isSquareWave, "triangle wave is not misclassified as square wave");

  sqOpts.mode = SampleToFmMode::PsgTone;
  const SampleToFmResult sqConv = convertSampleToFm(sq, sqOpts);
  check(sqConv.ok && sqConv.psg.ok && sqConv.psg.patch.kind == akseq::config::GenesisVoiceKind::PsgTone,
        "convertSampleToFm dispatches PsgTone cleanly");

  // 2. Drum auto-classification & target-aware PCM destination
  SampleToFmSource drum;
  drum.sampleRate = 44100;
  drum.rootKey = 60;
  drum.isDrum = true;
  drum.pcm.resize(4410);
  std::uint32_t rng = 0x12345678u;
  for (std::size_t i = 0; i < drum.pcm.size(); ++i) {
    rng = rng * 1664525u + 1013904223u;
    const double n = static_cast<double>(static_cast<std::int32_t>(rng >> 16) - 32768) / 32768.0;
    const double env = std::exp(-static_cast<double>(i) / 900.0);
    drum.pcm[i] = static_cast<std::int16_t>(std::lround(n * env * 26000.0));
  }
  for (auto target : {SampleToFmTarget::MegaDrive, SampleToFmTarget::MegaDriveSegaCd,
                      SampleToFmTarget::MegaDrive32X, SampleToFmTarget::MegaDriveSegaCd32X}) {
    SampleToFmOptions dOpts;
    dOpts.target = target;
    const SampleToFmAnalysis dA = analyzeSampleToFm(drum, dOpts);
    check(dA.isDrumLike && dA.recommendedMode == SampleToFmMode::DacCopy,
          "drum sample auto-routes to DAC/PCM");
    const auto expectedDest =
        sampleToFmDestinationAvailable(target, SampleToFmDestination::SegaCdRf5c164)
            ? SampleToFmDestination::SegaCdRf5c164
            : (sampleToFmDestinationAvailable(target, SampleToFmDestination::Pwm32x)
                   ? SampleToFmDestination::Pwm32x
                   : SampleToFmDestination::Ym2612Dac);
    check(dA.recommendedDestination == expectedDest, "drum destination matches best available target chip");
  }

  // 3. White noise burst -> 2-channel PSG Noise (Noise + silent Tone 3) & Tone 3 reservation
  SampleToFmSource noise;
  noise.sampleRate = 44100;
  noise.rootKey = -1;
  noise.pcm.resize(26460);  // 0.6 s so it's noise-dominant (not short drum)
  for (std::size_t i = 0; i < noise.pcm.size(); ++i) {
    rng = rng * 1664525u + 1013904223u;
    const double n = static_cast<double>(static_cast<std::int32_t>(rng >> 16) - 32768) / 32768.0;
    const double env = std::exp(-static_cast<double>(i) / 10000.0);
    noise.pcm[i] = static_cast<std::int16_t>(std::lround(n * env * 22000.0));
  }
  SampleToFmOptions nOpts;
  nOpts.mode = SampleToFmMode::PsgNoise;
  const SampleToFmResult nConv = convertSampleToFm(noise, nOpts);
  check(nConv.ok && nConv.psg.ok && nConv.psg.patch.kind == akseq::config::GenesisVoiceKind::PsgNoise,
        "PSG Noise conversion succeeds");
  check((nConv.psg.patch.psgNoiseControl & 3u) == 3u && nConv.psg.patch.psgNoiseHz > 0.0 &&
            nConv.psg.tone3Period > 0,
        "PSG Noise uses NF=3 clocked by Tone 3 divider");
  check(!nConv.psg.renderedPcm.empty(), "PSG Noise renders non-empty GenesisRenderer preview");
  std::cout << "  noise: " << nConv.psg.summary << " score=" << nConv.psg.score << "\n";

  // Build 2-row bank: row 0 = PSG Tone, row 1 = 2-ch PSG Noise; play simultaneously and export VGM!
  akseq::play::AkaoBank bank;
  for (int r = 0; r < 2; ++r) {
    akseq::play::AkaoArticulation art;
    art.unityKey = r == 0 ? 69 : 60;
    art.storedRateHz = 44100;
    bank.articulations.push_back(art);
    bank.sourcePcm.push_back({});
    bank.genesisPatches.push_back({});
    bank.articulationNames.push_back(r == 0 ? "Square" : "Noise");
    bank.articulationSources.push_back("unit-test");
    bank.programMap.push_back(r);
  }
  std::string err;
  check(applySampleToFmResultToBank(bank, 0, sqConv, -1, &err), "apply PSG Tone row");
  check(applySampleToFmResultToBank(bank, 1, nConv, -1, &err), "apply PSG Noise row");

  akseq::play::HubSchedule sched;
  sched.ticksPerQuarter = 48;
  sched.tempoMap.push_back({0, 120.0});
  for (int t = 0; t < 2; ++t) {
    akseq::play::ScheduleTrack tr;
    akseq::play::ScheduleNote n;
    n.startTick = 0;
    n.durationTicks = 48;
    n.pitch = t == 0 ? 69.0 : 60.0;
    n.velocity = 1.0;
    n.program = t;
    tr.notes.push_back(n);
    sched.tracks.push_back(tr);
  }
  sched.lengthTicks = 72;
  const auto vgmRes = exportGenesisVgm(sched, bank);
  check(vgmRes.ok(), "VGM export succeeds for PSG Tone + 2-ch PSG Noise");
  const auto parsed = parseVgm(vgmRes.value.bytes);
  check(parsed.has_value(), "VGM parses cleanly for PSG Tone + 2-ch PSG Noise");
  bool sawNoiseCtrl = false;
  bool sawTone3Freq = false;
  bool sawTone3Mute = false;
  bool sawTone3Unmute = false;
  int noiseVolWrites = 0;
  for (const auto& w : parsed->writes) {
    if (w.kind != VgmWriteKind::Sn76489) continue;
    if ((w.value & 0xF0u) == 0xE0u && (w.value & 3u) == 3u) sawNoiseCtrl = true;
    if ((w.value & 0xF0u) == 0xC0u) sawTone3Freq = true;
    if (w.value == 0xDFu) sawTone3Mute = true;
    if ((w.value & 0xF0u) == 0xD0u && w.value != 0xDFu) sawTone3Unmute = true;
    if ((w.value & 0xF0u) == 0xF0u) ++noiseVolWrites;
  }
  check(sawNoiseCtrl, "VGM writes NF=3 noise control byte (0xE3/0xE7)");
  check(sawTone3Freq, "VGM writes Tone 3 divider frequency latch (0xC0..0xCF)");
  check(sawTone3Mute && !sawTone3Unmute, "VGM mutes Tone 3 (0xDF) and keeps melodic PSG Tone off channel 2");
  check(noiseVolWrites >= 2, "VGM emits PSG noise volume envelope updates");
}

void testMultiPitchYmDac() {
  using namespace akseq::codec::genesis;
  akseq::play::AkaoBank bank = makeOneRowBank();
  bank.articulationNames[0] = "Yoshi Bongo";
  bank.articulations[0].unityKey = 60;
  bank.articulations[0].storedRateHz = 16000;
  bank.sourcePcm[0].sampleRate = 16000;
  bank.sourcePcm[0].rootKey = 60;
  bank.sourcePcm[0].pcm.resize(2400);  // 0.15 s at 16 kHz
  for (std::size_t i = 0; i < bank.sourcePcm[0].pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 16000.0;
    bank.sourcePcm[0].pcm[i] = static_cast<std::int16_t>(
        std::lround(std::sin(2.0 * kPi * 220.0 * t) * std::exp(-t * 18.0) * 26000.0));
  }
  bank.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Dac;

  // 4 distinct pitches spaced cleanly, plus an overlapping pair at the end.
  akseq::play::HubSchedule sched;
  sched.ticksPerQuarter = 48;
  sched.tempoMap.push_back({0, 120.0});
  akseq::play::ScheduleTrack tr;
  const std::array<std::pair<int, double>, 4> hits{{{0, 48.0}, {48, 55.0}, {96, 60.0}, {144, 67.0}}};
  for (const auto& [tick, pitch] : hits) {
    akseq::play::ScheduleNote n;
    n.startTick = tick;
    n.durationTicks = 12;
    n.pitch = pitch;
    n.velocity = 1.0;
    n.program = 0;
    tr.notes.push_back(n);
  }
  sched.tracks.push_back(tr);
  sched.lengthTicks = 200;

  const auto exported = exportGenesisVgm(sched, bank);
  check(exported.ok(), "multi-pitch YM2612 DAC VGM export succeeds");
  std::cout << "  multi-pitch DAC: dacNotes=" << exported.value.dacNotes
            << " dacPitchedSamples=" << exported.value.dacPitchedSamples << "\n";
  check(exported.value.dacPitchedSamples == 4,
        "VGM export records 4 distinct pitched YM2612 DAC clips for 4 pitches");

  // Reconstruct 0x2B intervals and confirm low-pitch hit (MIDI 48) lasts MUCH longer
  // than high-pitch hit (MIDI 67) — a broken fixed-rate exporter fails this check!
  const auto parsed = parseVgm(exported.value.bytes);
  check(parsed.has_value(), "multi-pitch DAC VGM parses cleanly");
  std::vector<std::uint64_t> dacDurations;
  bool on = false;
  std::uint64_t start = 0;
  for (const auto& w : parsed->writes) {
    if (w.kind == VgmWriteKind::Ym2612 && w.port == 0 && w.reg == 0x2B) {
      if ((w.value & 0x80u) != 0 && !on) {
        on = true;
        start = w.sample;
      } else if ((w.value & 0x80u) == 0 && on) {
        on = false;
        dacDurations.push_back(w.sample - start);
      }
    }
  }
  check(dacDurations.size() == 4, "all 4 non-overlapping pitched DAC hits produce separate 0x2B intervals");
  if (dacDurations.size() == 4) {
    const double ratio = static_cast<double>(dacDurations[0]) /
                         std::max(1.0, static_cast<double>(dacDurations[3]));
    std::cout << "  DAC duration MIDI 48=" << dacDurations[0] << " vs MIDI 67=" << dacDurations[3]
              << " ratio=" << ratio << "\n";
    check(ratio > 2.2, "high-pitched DAC hit (MIDI 67) plays >2.2x faster/shorter than low-pitched (MIDI 48)");
  }

  // Real SMW 102 Overworld.spc check (if present on disk)
  const std::filesystem::path smwPath = std::filesystem::path("SMW") / "102 Overworld.spc";
  if (std::filesystem::exists(smwPath)) {
    std::ifstream in(smwPath, std::ios::binary);
    const std::vector<std::uint8_t> spc((std::istreambuf_iterator<char>(in)), {});
    const auto songRes = akseq::codec::snes::decodeNinSpcSpc(spc);
    if (songRes.ok()) {
      std::string detail;
      const auto spcBank = akseq::play::buildNinSpcBankForImport(spc, songRes.value, &detail);
      if (spcBank != nullptr) {
        std::cout << "  SMW 102 Overworld loaded: " << spcBank->articulations.size()
                  << " articulations, " << songRes.value.sequence.tracks.size() << " tracks\n";
      }
    }
  }
}

void testGenesisLiveBankSwapAndNoPlaceholder() {
  using namespace akseq::codec::genesis;
  akseq::play::AkaoBank unconverted = makeOneRowBank();
  unconverted.genesisPatches.clear();  // no Genesis conversion yet

  akseq::play::HubSchedule sched;
  sched.ticksPerQuarter = 48;
  sched.tempoMap.push_back({0, 120.0});
  akseq::play::ScheduleTrack tr;
  for (int i = 0; i < 4; ++i) {
    akseq::play::ScheduleNote n;
    n.startTick = i * 48;
    n.durationTicks = 40;
    n.pitch = 60.0 + i * 2.0;
    n.velocity = 1.0;
    n.program = 0;
    tr.notes.push_back(n);
  }
  sched.tracks.push_back(tr);
  sched.lengthTicks = 200;

  // 1. allowPlaceholderFallback = false must stay silent instead of playing defaultFmPatch().
  akseq::play::GenesisRendererConfig cfg;
  cfg.sampleRate = 44100;
  cfg.oversample = 2;
  cfg.targetDriver = "genesis";
  cfg.allowPlaceholderFallback = false;
  akseq::play::GenesisRenderer renderer(cfg, unconverted);
  std::string err;
  check(renderer.configureFromPlan(sched, &err), "configure no-placeholder GenesisRenderer");
  check(renderer.plannedNotesWithVoice() == 0,
        "unconverted bank voices 0 notes when allowPlaceholderFallback=false");
  std::vector<float> l(22050, 0.0f), r(22050, 0.0f);
  renderer.render(l.data(), r.data(), l.size());
  double peak0 = 0.0;
  for (float s : l) peak0 = std::max(peak0, std::abs(static_cast<double>(s)));
  check(peak0 == 0.0, "unconverted GenesisRenderer outputs pure silence instead of placeholder FM");

  // 2. Live bank swap mid-playback voices upcoming notes WITHOUT resetting the playhead frame.
  akseq::play::AkaoBank converted = makeOneRowBank();
  converted.genesisPatches[0].kind = akseq::config::GenesisVoiceKind::Fm;
  converted.genesisPatches[0].hasFm = true;
  converted.genesisPatches[0].fm.algorithm = 7;
  for (auto& op : converted.genesisPatches[0].fm.operators) {
    op.mul = 1;
    op.totalLevel = 16;
    op.attackRate = 31;
    op.releaseRate = 10;
  }
  const std::int32_t tickBefore = renderer.tickAtFrame(22050);
  renderer.updateBankLive(converted);
  check(renderer.plannedNotesWithVoice() == 4, "updateBankLive re-voices schedule with new FM patch");
  std::fill(l.begin(), l.end(), 0.0f);
  std::fill(r.begin(), r.end(), 0.0f);
  renderer.render(l.data(), r.data(), l.size());  // renders frames 22050..44100 (note 2 starts at tick 48 = 22050!)
  double peakAfter = 0.0;
  for (float s : l) peakAfter = std::max(peakAfter, std::abs(static_cast<double>(s)));
  check(peakAfter > 0.05, "updateBankLive makes newly converted FM voice audible immediately without restart");
  check(renderer.tickAtFrame(44100) > tickBefore, "playhead advanced continuously across live bank swap");
}

void testTimbreClassificationPercussiveSnapAndSmoothStrings() {
  using namespace akseq::codec::genesis;
  // 1. Marimba / timpani percussive melodic hit: crisp 15 ms bright mallet snap + warm decaying body.
  SampleToFmSource mallet;
  mallet.sampleRate = 44100;
  mallet.rootKey = 60;
  mallet.pcm.resize(22050);
  for (std::size_t i = 0; i < mallet.pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    const double body = std::sin(2.0 * kPi * 261.6256 * t) * std::exp(-t * 7.5);
    const double snap = (0.55 * std::sin(2.0 * kPi * 261.6256 * 3.93 * t) +
                         0.40 * std::sin(2.0 * kPi * 261.6256 * 6.8 * t)) *
                        std::exp(-t * 95.0);
    const double v = (0.72 * body + 0.65 * snap) * std::min(1.0, t / 0.0015);
    mallet.pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(v * 24000.0), -32768L, 32767L));
  }
  SampleToFmOptions mOpts;
  mOpts.mode = SampleToFmMode::FmRebuild;
  mOpts.algorithmMask = 0x11;  // alg 0 and 4
  mOpts.screenCandidates = 6;
  mOpts.refineBudget = 12;
  mOpts.refineRounds = 1;
  const SampleToFmAnalysis mA = analyzeSampleToFm(mallet, mOpts);
  std::cout << "  mallet timbre=" << sampleTimbreClassName(mA.detectedTimbre)
            << " transientRatio=" << mA.attackTransientRatio << " atkMs=" << mA.attackMs << "\n";
  check(mA.valid && mA.detectedTimbre == SampleTimbreClass::PercussiveMelodic,
        "marimba/timpani mallet hit classifies as PercussiveMelodic");
  const SampleToFmResult mRes = convertSampleToFm(mallet, mOpts);
  check(mRes.ok && mRes.bestCandidate >= 0, "percussive melodic FM fit succeeds");
  if (mRes.ok && mRes.bestCandidate >= 0) {
    const auto& best = mRes.candidates[static_cast<std::size_t>(mRes.bestCandidate)];
    std::cout << "  mallet fit: alg=" << static_cast<int>(best.algorithm)
              << " score=" << best.score << " attack=" << best.attackScore << "\n";
    check(best.attackScore >= 0.70, "percussive melodic fit captures crisp attack snap");
  }

  // 2. Bowed string: slow 90 ms soft ramp + warm sustained harmonics (must NOT turn brassy!).
  SampleToFmSource strings;
  strings.sampleRate = 44100;
  strings.rootKey = 60;
  strings.looped = true;
  strings.loopStart = 8000;
  strings.loopEnd = 22050;
  strings.pcm.resize(26460);
  for (std::size_t i = 0; i < strings.pcm.size(); ++i) {
    const double t = static_cast<double>(i) / 44100.0;
    const double env = std::min(1.0, t / 0.095);
    const double v = 0.65 * std::sin(2.0 * kPi * 261.6256 * t) +
                     0.26 * std::sin(2.0 * kPi * 523.2511 * t) +
                     0.14 * std::sin(2.0 * kPi * 784.8767 * t) +
                     0.07 * std::sin(2.0 * kPi * 1046.502 * t);
    strings.pcm[i] = static_cast<std::int16_t>(std::clamp(std::lround(v * env * 20000.0), -32768L, 32767L));
  }
  const SampleToFmAnalysis sA = analyzeSampleToFm(strings, mOpts);
  std::cout << "  string timbre=" << sampleTimbreClassName(sA.detectedTimbre)
            << " atkMs=" << sA.attackMs << "\n";
  check(sA.valid && sA.detectedTimbre == SampleTimbreClass::BowedString,
        "slow-attack string pad classifies as BowedString");
  const SampleToFmResult sRes = convertSampleToFm(strings, mOpts);
  check(sRes.ok && sRes.bestCandidate >= 0, "bowed string FM fit succeeds");
  if (sRes.ok && sRes.bestCandidate >= 0) {
    const auto& best = sRes.candidates[static_cast<std::size_t>(sRes.bestCandidate)];
    std::cout << "  string fit: alg=" << static_cast<int>(best.algorithm)
              << " fb=" << static_cast<int>(best.patch.feedback)
              << " score=" << best.score << "\n";
    check(best.patch.feedback <= 3, "bowed string patch keeps low non-brassy feedback (<= 3)");
  }
}

}  // namespace

int main() {
  testCapabilities();
  testAnalysisAndDac();
  testFmFitAndApply();
  testConvertedSampleVgm();
  testRealVgmSampleIfPresent();
  testGenesisOutputDriverVgm();
  testAttackSustainAndTimeMorph();
  testWarmTimbreNotGrating();
  testDetunedAndOctaveShiftedSampleInTune();
  testInSongMultiRegionAndTransposedTuning();
  testCarrierAdsrAndLoudnessMatch();
  testDrumSquareNoiseClassificationAndPsg();
  testMultiPitchYmDac();
  testGenesisLiveBankSwapAndNoPlaceholder();
  testTimbreClassificationPercussiveSnapAndSmoothStrings();
  if (failures != 0) {
    std::cerr << failures << " check(s) failed\n";
    return 1;
  }
  std::cout << "sample_to_fm: all checks passed\n";
  return 0;
}
