// Regression checks for the Samples-to-Genesis round:
//   * a non-looping DAC source stays one-shot even when the Loop option was left ticked;
//   * eight converted melodic tracks do not lose notes to the six YM2612 melodic slots
//     (overflow tracks route to PSG, and an explicit per-track route wins);
//   * the PSG follows the source instrument's ADSR envelope lane;
//   * YM2612 hard pan only commits a voice to one side at >= 90% pan, instead of the
//     old velocity-derived stereo bits.

#include "akseq/codec/genesis/genesis_export.h"
#include "akseq/codec/genesis/sample_to_fm.h"
#include "akseq/config/fm_patch.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/genesis_renderer.h"
#include "akseq/play/hub_schedule.h"
#include "akseq/project/project_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
  std::cout << (ok ? "ok:   " : "FAIL: ") << what << "\n";
  if (!ok) ++failures;
}

akseq::config::FmPatch makeFmPatch() {
  akseq::config::FmPatch p;
  p.algorithm = 4;
  p.feedback = 4;
  for (std::size_t i = 0; i < 4; ++i) {
    p.operators[i].mul = i == 1 || i == 3 ? 2 : 1;
    p.operators[i].totalLevel = i == 1 ? 16 : i == 3 ? 24 : 0;
    p.operators[i].attackRate = 31;
    p.operators[i].decayRate = 8;
    p.operators[i].sustainRate = 8;
    p.operators[i].sustainLevel = 3;
    p.operators[i].releaseRate = 8;
  }
  return p;
}

akseq::play::AkaoBank makeBank(akseq::config::GenesisVoiceKind kind) {
  akseq::play::AkaoBank bank;
  akseq::play::AkaoArticulation art;
  art.unityKey = 60;
  art.storedRateHz = 44100;
  art.sourceDirSlot = 0xFFFF;
  bank.articulations.push_back(art);
  bank.articulationNames.push_back("Test");
  bank.programMap.push_back(0);
  akseq::config::GenesisPatch patch;
  patch.kind = kind;
  patch.sourceChannel = 0;
  if (kind == akseq::config::GenesisVoiceKind::Fm) {
    patch.hasFm = true;
    patch.fm = makeFmPatch();
  } else if (kind == akseq::config::GenesisVoiceKind::PsgTone) {
    patch.hasFm = false;
    patch.psgGain = 0.5;
    patch.psgEnvActive = false;
    patch.sourceChannel = -1;
  }
  bank.genesisPatches.push_back(patch);
  return bank;
}

akseq::play::HubSchedule makePlan(std::size_t tracks, std::string sourceDriver = "snesmod") {
  akseq::play::HubSchedule plan;
  plan.sourceDriver = std::move(sourceDriver);
  plan.ticksPerQuarter = 48;
  plan.lengthTicks = 192;
  plan.tempoMap.push_back({.tick = 0, .bpm = 120.0});
  for (std::size_t i = 0; i < tracks; ++i) {
    akseq::play::ScheduleTrack track;
    track.id = static_cast<int>(i) + 1;
    track.endTick = 192;
    akseq::play::ScheduleNote note;
    note.track = track.id;
    note.startTick = 0;
    note.durationTicks = 192;
    note.pitch = 60.0 + static_cast<double>(i % 8);
    note.program = 0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    plan.tracks.push_back(std::move(track));
  }
  return plan;
}

struct StereoRms {
  double left = 0.0;
  double right = 0.0;
};

StereoRms renderRms(const akseq::play::AkaoBank& bank, const akseq::play::HubSchedule& plan,
                    std::size_t frames, const char* target = "genesis") {
  akseq::play::GenesisRendererConfig cfg;
  cfg.sampleRate = 44100;
  cfg.oversample = 2;
  cfg.targetDriver = target;
  akseq::play::GenesisRenderer renderer(cfg, bank);
  std::string error;
  if (!renderer.configureFromPlan(plan, &error)) {
    std::cout << "renderer configure failed: " << error << "\n";
    return {};
  }
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  renderer.render(left.data(), right.data(), frames);
  double l = 0.0;
  double r = 0.0;
  for (std::size_t i = 0; i < frames; ++i) {
    l += static_cast<double>(left[i]) * left[i];
    r += static_cast<double>(right[i]) * right[i];
  }
  return {std::sqrt(l / static_cast<double>(std::max<std::size_t>(1, frames))),
          std::sqrt(r / static_cast<double>(std::max<std::size_t>(1, frames)))};
}

std::vector<std::int16_t> makeTone(double seconds, double hz, unsigned rate) {
  const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
  std::vector<std::int16_t> pcm(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(rate);
    pcm[i] = static_cast<std::int16_t>(
        std::lround(std::sin(2.0 * 3.14159265358979323846 * hz * t) * 16000.0));
  }
  return pcm;
}

std::vector<std::int16_t> makeSlowAttackTone(double seconds, double attackSeconds, double hz,
                                             unsigned rate) {
  const std::size_t frames = static_cast<std::size_t>(seconds * static_cast<double>(rate));
  std::vector<std::int16_t> pcm(frames);
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(rate);
    const double env = t < attackSeconds ? t / std::max(1.0e-4, attackSeconds) : 1.0;
    pcm[i] = static_cast<std::int16_t>(
        std::lround(std::sin(2.0 * 3.14159265358979323846 * hz * t) * 16000.0 * env));
  }
  return pcm;
}

void testDacLoopPolicy() {
  using namespace akseq::codec::genesis;
  SampleToFmSource source;
  source.sampleRate = 44100;
  source.rootKey = 60;
  source.pcm = makeTone(0.2, 440.0, 44100);
  source.looped = false;
  SampleToFmOptions options;
  options.mode = SampleToFmMode::DacCopy;
  options.destination = SampleToFmDestination::Ym2612Dac;

  options.dacLoop = true;
  const SampleToFmDacResult nonLooping = convertSampleToYmDac(source, options);
  check(nonLooping.ok, "non-looping DAC source converts");
  check(!nonLooping.looped && nonLooping.loopStart == 0 &&
            nonLooping.loopEnd == static_cast<std::uint32_t>(nonLooping.pcm.size()),
        "a non-looping DAC source stays one-shot even when the Loop option is ticked");

  source.looped = true;
  source.loopStart = 1000;
  source.loopEnd = 5000;
  options.dacLoop = false;
  const SampleToFmDacResult loopedSourceOneShot = convertSampleToYmDac(source, options);
  check(loopedSourceOneShot.ok && !loopedSourceOneShot.looped,
        "a looping source is one-shot when the Loop option is off");
  options.dacLoop = true;
  const SampleToFmDacResult looped = convertSampleToYmDac(source, options);
  check(looped.ok && looped.looped && looped.loopStart > 0 &&
            looped.loopEnd > looped.loopStart,
        "a looping source keeps its loop when the Loop option is on");
}

void testEightTrackRoutingAndPsgEnvelope() {
  using namespace akseq::config;
  const akseq::play::AkaoBank fmBank = makeBank(GenesisVoiceKind::Fm);
  akseq::play::HubSchedule eight = makePlan(8);
  {
    akseq::play::GenesisRendererConfig cfg;
    cfg.sampleRate = 44100;
    cfg.oversample = 2;
    cfg.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(cfg, fmBank);
    std::string error;
    check(renderer.configureFromPlan(eight, &error),
          "eight-track plan configures on the Genesis renderer: " + error);
    std::vector<float> left(4410, 0.0f);
    std::vector<float> right(4410, 0.0f);
    renderer.render(left.data(), right.data(), left.size());
    check(renderer.status().notesStarted == 8 && renderer.status().notesStolen == 0,
          "eight melodic tracks all start without stealing notes (6 FM + 2 PSG)");
  }
  {
    const auto exported = akseq::codec::genesis::exportGenesisVgm(eight, fmBank);
    check(exported.ok(), "eight-track VGM exports: " + exported.error.detail);
    if (exported.ok()) {
      check(exported.value.fmNotes == 6 && exported.value.psgNotes == 2 &&
                exported.value.skippedNotes == 0,
            "VGM export allocates 6 FM and 2 PSG notes for eight tracks (no note dropped)");
    }
  }
  {
    // An explicit route wins: track 0 of a two-track FM song pushed to PSG.
    akseq::play::AkaoBank routed = makeBank(GenesisVoiceKind::Fm);
    routed.genesisTrackRoutes.resize(2);
    routed.genesisTrackRoutes[0].active = true;
    routed.genesisTrackRoutes[0].kind = GenesisVoiceKind::PsgTone;
    routed.genesisTrackRoutes[0].psgPatch.kind = GenesisVoiceKind::PsgTone;
    routed.genesisTrackRoutes[0].psgPatch.psgGain = 0.5;
    const auto exported =
        akseq::codec::genesis::exportGenesisVgm(makePlan(2), routed);
    check(exported.ok() && exported.value.fmNotes == 1 && exported.value.psgNotes == 1,
          "an explicit per-track PSG route overrides the row's FM patch");
  }
  {
    // PSG volume follows the instrument's ADSR lane.
    const akseq::play::AkaoBank psgBank = makeBank(GenesisVoiceKind::PsgTone);
    akseq::play::HubSchedule plan = makePlan(1);
    akseq::hub::HubAdsrLane lane;
    lane.tick = 0;
    lane.attackSeconds = 0.0001;
    lane.decaySeconds = 0.08;
    lane.sustainLevel = 0.1;
    lane.releaseSeconds = 0.01;
    plan.tracks[0].envelopes.push_back(lane);
    akseq::play::GenesisRendererConfig cfg;
    cfg.sampleRate = 44100;
    cfg.oversample = 2;
    cfg.targetDriver = "genesis";
    akseq::play::GenesisRenderer renderer(cfg, psgBank);
    std::string error;
    check(renderer.configureFromPlan(plan, &error),
          "PSG envelope plan configures: " + error);
    const std::size_t frames = 44100 / 2;
    std::vector<float> left(frames, 0.0f);
    std::vector<float> right(frames, 0.0f);
    renderer.render(left.data(), right.data(), frames);
    const auto rmsIn = [&](std::size_t from, std::size_t to) {
      double sum = 0.0;
      for (std::size_t i = from; i < std::min(to, frames); ++i) {
        sum += static_cast<double>(left[i]) * left[i];
      }
      return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, to - from)));
    };
    const double early = rmsIn(0, 2205);
    const double late = rmsIn(frames - 4410, frames);
    check(early > 1.0e-4 && late < early * 0.45,
          "PSG volume follows the instrument decay envelope (early=" +
              std::to_string(early) + " late=" + std::to_string(late) + ")");
  }
}

void testGenesisHardPanThreshold() {
  using namespace akseq::config;
  const akseq::play::AkaoBank bank = makeBank(GenesisVoiceKind::Fm);
  const auto withPan = [&](double pan) {
    akseq::play::HubSchedule plan = makePlan(1);
    plan.tracks[0].controls.push_back(
        {.tick = 0, .param = akseq::hub::HubLevelParam::Pan, .value = pan});
    return renderRms(bank, plan, 4096);
  };
  const StereoRms slight = withPan(0.5);
  check(slight.left > 1.0e-4 && slight.right > 1.0e-4 &&
            std::abs(slight.left - slight.right) < 0.02 * std::max(slight.left, slight.right),
        "a 50% panned YM2612 voice stays centred rather than hard panning");
  const StereoRms hardRight = withPan(0.95);
  check(hardRight.right > 1.0e-4 && hardRight.left < 0.05 * hardRight.right,
        "a 95% right pan hard pans the YM2612 voice to the right");
  const StereoRms hardLeft = withPan(-0.95);
  check(hardLeft.left > 1.0e-4 && hardLeft.right < 0.05 * hardLeft.left,
        "a 95% left pan hard pans the YM2612 voice to the left");

  const auto vgmHasPanByte = [&](double pan, std::uint8_t wanted) {
    akseq::play::HubSchedule plan = makePlan(1);
    plan.tracks[0].controls.push_back(
        {.tick = 0, .param = akseq::hub::HubLevelParam::Pan, .value = pan});
    const auto exported = akseq::codec::genesis::exportGenesisVgm(plan, bank);
    if (!exported.ok()) return false;
    const auto& bytes = exported.value.bytes;
    for (std::size_t i = 0; i + 2 < bytes.size(); ++i) {
      if (bytes[i] == 0x52 && bytes[i + 1] == 0xB4 &&
          (bytes[i + 2] & 0xC0u) == wanted) {
        return true;
      }
    }
    return false;
  };
  check(vgmHasPanByte(0.5, 0xC0), "VGM writes YM2612 stereo both-on for a 50% pan");
  check(vgmHasPanByte(0.95, 0x40), "VGM writes YM2612 right-only for a 95% pan");
  check(vgmHasPanByte(-0.95, 0x80), "VGM writes YM2612 left-only for a -95% pan");
}

void testSlowAttackFitting() {
  using namespace akseq::codec::genesis;
  SampleToFmSource source;
  source.sampleRate = 44100;
  source.rootKey = 60;
  source.pcm = makeSlowAttackTone(0.35, 0.15, 440.0, 44100);
  SampleToFmOptions options;
  options.algorithmMask = 1 << 4;  // algorithm 4: two carriers, two modulators
  options.screenCandidates = 6;
  options.refineBudget = 12;
  options.refineRounds = 1;
  options.fitTimeMorph = false;
  const SampleToFmResult fit = convertSampleToFm(source, options);
  check(fit.ok && fit.bestCandidate >= 0 && fit.bestCandidate < static_cast<int>(fit.candidates.size()),
        "a slow-attack sample fits to an FM patch");
  if (fit.ok && fit.bestCandidate >= 0 && fit.bestCandidate < static_cast<int>(fit.candidates.size())) {
    const akseq::config::FmPatch& patch =
        fit.candidates[static_cast<std::size_t>(fit.bestCandidate)].patch;
    // Algorithm 4's carriers are operators 1 and 3.  A 150 ms sample attack needs
    // YM2612 attack rates around 12; the old 16..31 search could only reach ~37 ms.
    const auto slowRate = [](std::uint8_t rate) { return rate >= 8 && rate <= 15; };
    const bool carrierAttackMatches =
        slowRate(patch.operators[1].attackRate) || slowRate(patch.operators[3].attackRate);
    check(carrierAttackMatches,
          "slow sample attack fits a slow YM2612 carrier attack (AR1=" +
              std::to_string(patch.operators[1].attackRate) + " AR3=" +
              std::to_string(patch.operators[3].attackRate) + ")");
  }
}

void testTrackRouteProjectRoundtrip() {
  akseq::project::Project project;
  project.sequence.driver = akseq::codec::akao::SourceDriver::Akao;
  project.bank = makeBank(akseq::config::GenesisVoiceKind::Fm);
  project.bank.genesisTrackRoutes.resize(2);
  auto& route = project.bank.genesisTrackRoutes[0];
  route.active = true;
  route.kind = akseq::config::GenesisVoiceKind::PsgTone;
  route.psgPatch.kind = route.kind;
  route.psgPatch.psgGain = 0.63;
  route.psgPatch.psgEnvActive = true;
  route.psgPatch.psgAttackSec = 0.012f;
  route.psgPatch.psgDecaySec = 0.18f;
  route.psgPatch.psgSustainLevel = 0.42f;
  route.psgPatch.psgSustainDecaySec = 0.3f;
  route.psgPatch.psgReleaseSec = 0.07f;
  project.embedSamples = true;
  std::string error;
  const auto bytes = akseq::project::encodeProject(project, &error);
  check(bytes.has_value(), "project with track routing encodes: " + error);
  if (!bytes.has_value()) return;
  const auto decoded = akseq::project::decodeProject(*bytes, &error);
  check(decoded.has_value(), "project with track routing decodes: " + error);
  if (!decoded.has_value()) return;
  check(decoded->bank.genesisTrackRoutes.size() == 2 &&
            decoded->bank.genesisTrackRoutes[0].active &&
            decoded->bank.genesisTrackRoutes[0].kind ==
                akseq::config::GenesisVoiceKind::PsgTone &&
            std::abs(decoded->bank.genesisTrackRoutes[0].psgPatch.psgGain - 0.63) < 1.0e-9 &&
            std::abs(decoded->bank.genesisTrackRoutes[0].psgPatch.psgSustainLevel - 0.42f) <
                1.0e-5f &&
            !decoded->bank.genesisTrackRoutes[1].active,
        "project roundtrip keeps per-track Genesis chip routes and PSG patch fields");
}

void testPsgSampleAmplitudeWithSustainingInstrumentAdsr() {
  using namespace akseq::config;
  akseq::play::AkaoBank bank = makeBank(GenesisVoiceKind::PsgTone);
  akseq::config::GenesisPatch& patch = bank.genesisPatches[0];
  patch.psgEnvActive = true;
  patch.psgAttackSec = 0.001f;
  patch.psgDecaySec = 0.03f;
  patch.psgSustainLevel = 0.10f;
  patch.psgSustainDecaySec = 0.05f;
  patch.psgReleaseSec = 0.02f;
  akseq::play::HubSchedule plan = makePlan(1);
  akseq::hub::HubAdsrLane lane;
  lane.tick = 0;
  lane.attackSeconds = 0.002;
  lane.decaySeconds = 0.05;
  lane.sustainLevel = 0.8;
  lane.releaseSeconds = 0.05;
  plan.tracks[0].envelopes.push_back(lane);
  akseq::play::GenesisRendererConfig cfg;
  cfg.sampleRate = 44100;
  cfg.oversample = 2;
  cfg.targetDriver = "genesis";
  akseq::play::GenesisRenderer renderer(cfg, bank);
  std::string error;
  check(renderer.configureFromPlan(plan, &error),
        "PSG sample-amplitude plan configures: " + error);
  const std::size_t frames = 44100 * 2 / 5;
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  renderer.render(left.data(), right.data(), frames);
  const auto rmsIn = [&](std::size_t from, std::size_t to) {
    double sum = 0.0;
    for (std::size_t i = from; i < std::min(to, frames); ++i) {
      sum += static_cast<double>(left[i]) * left[i];
    }
    return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, to - from)));
  };
  const double early = rmsIn(0, 2205);
  const double late = rmsIn(frames - 4410, frames);
  check(early > 1.0e-4 && late < early * 0.4,
        "PSG overflow keeps the sample amplitude decay under a sustaining instrument ADSR "
        "(early=" + std::to_string(early) + " late=" + std::to_string(late) + ")");
}

}  // namespace

int main() {
  testDacLoopPolicy();
  testEightTrackRoutingAndPsgEnvelope();
  testGenesisHardPanThreshold();
  testSlowAttackFitting();
  testTrackRouteProjectRoundtrip();
  testPsgSampleAmplitudeWithSustainingInstrumentAdsr();
  std::cout << (failures == 0 ? "genesis_routing: all checks passed\n"
                              : "genesis_routing: " + std::to_string(failures) + " check(s) failed\n");
  return failures == 0 ? 0 : 1;
}
