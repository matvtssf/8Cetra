// session_build — the ONE plan and native S-DSP session build the sequencer and the Song List preview share.
//
// WHY THIS TEST EXISTS. The user's 2026-11-15 report was that a preview and the same song open do not sound alike
// ("they're supposed to be exactly the same except one is in its own sandbox"), because the app had THREE hand-written
// copies of the same law: `Playback::buildSdspEngine`, `MainWindow::startSdspPreviewEngine` and the diagnostic probe.
// `play::buildSessionPlan` / `play::buildSdspSession` are the one implementation now. The real-fixture proof that the
// two ROUTES agree lives in the shell gate (`gate_song_info` section [P], ten SNES families); this file is the
// fixture-free half: the builder's own contract, its refusals, and the fact that two callers asking the same question
// get byte-identical output.
//
// WHAT IS PINNED
//   * a hub carrier plans the carrier, not the stale document, and says so in the summary and the plan source;
//   * the snapshot material is read through the shared DIR join (ARAM + DIR page + DSP registers), so a note resolves
//     to a sample exactly when its bank row names a decodable DIR entry;
//   * `requireTempo` refuses a plan with no tempo (the preview's fallback law) while the loaded session builds;
//   * every refusal is a sentence - no half-built renderer, no silent zero-note engine;
//   * two builds of one request render identical PCM, so the preview and the session cannot diverge by construction.

#include "akseq/hub/hub_score.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/renderer.h"
#include "akseq/play/session_build.h"
#include "akseq/play/sdsp_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s\n", what.c_str(), detail.empty() ? "" : (": " + detail).c_str());
  }
  std::fflush(stdout);
}

using akseq::hub::HubInstrument;
using akseq::hub::HubNote;
using akseq::hub::HubRegion;
using akseq::hub::HubSample;
using akseq::hub::HubSampleLoop;
using akseq::hub::HubScore;
using akseq::hub::HubTrack;

// A 64 KiB ARAM image carrying ONE decodable DIR sample: a 1 kHz sine encoded to BRR at 0x1000, the DIR entry at
// page 0x20 pointing at it. The same construction `hub_planner.cpp` uses for the DIR reader's own checks.
struct Snap {
  std::vector<std::uint8_t> aram = std::vector<std::uint8_t>(0x10000, 0);
  int directoryPage = 0x20;
  std::vector<std::uint8_t> dspRegisters = std::vector<std::uint8_t>(0x80, 0);
};

Snap makeSnapshot() {
  Snap snap;
  std::vector<std::int16_t> pcm(1024);
  for (std::size_t i = 0; i < pcm.size(); ++i) {
    pcm[i] = static_cast<std::int16_t>(
        std::lround(12000.0 * std::sin(6.283185307179586 * 220.0 * static_cast<double>(i) / 32000.0)));
  }
  const akseq::play::BrrEncodeResult encoded = akseq::play::encodeBrr(pcm, 0, true);
  std::copy(encoded.blocks.begin(), encoded.blocks.end(), snap.aram.begin() + 0x1000);
  const std::size_t dirAddress = static_cast<std::size_t>(snap.directoryPage) * 256;
  snap.aram[dirAddress + 0] = 0x00;  // start 0x1000, little endian
  snap.aram[dirAddress + 1] = 0x10;
  const std::size_t loopAddress = 0x1000 + encoded.loopBlock * 9;
  snap.aram[dirAddress + 2] = static_cast<std::uint8_t>(loopAddress & 0xFF);
  snap.aram[dirAddress + 3] = static_cast<std::uint8_t>((loopAddress >> 8) & 0xFF);
  // Entry 1 names an address outside the image, so a row pointing at it is UNRESOLVABLE by construction.
  snap.aram[dirAddress + 4] = 0xFF;
  snap.aram[dirAddress + 5] = 0xFF;
  // PMON ($2D) off, NON ($3D) off, FLG ($6C) = 0: no pitch modulation, no noise, the zero noise clock.
  return snap;
}

HubScore makeCarrier(int notes, int program, const std::string& sampleId, bool withTempo) {
  HubScore hub;
  hub.timing.ticksPerQuarter = 48;
  hub.timing.lengthTicks = 96;
  if (withTempo) hub.timing.tempoMap = {{0, 120.0}};
  HubTrack track;
  track.id = 0;
  track.endTick = 96;
  track.programs = {{0, program, "test:art:0"}};
  for (int i = 0; i < notes; ++i) {
    track.notes.push_back(HubNote{static_cast<std::int32_t>(i) * 24, 24, 60.0 + i, 1.0});
  }
  hub.tracks.push_back(track);
  HubInstrument instrument;
  instrument.id = "test:art:0";
  instrument.regions = {HubRegion{0, 127, sampleId, 1.0, 1.0, std::nullopt, std::nullopt}};
  hub.instruments.push_back(instrument);
  hub.samples.push_back(HubSample{sampleId, "", "brr", 32000, 60, 0, 1024, HubSampleLoop{0, 0, false}, ""});
  return hub;
}

std::shared_ptr<const akseq::play::AkaoBank> makeBank(std::int16_t dirSlot) {
  auto bank = std::make_shared<akseq::play::AkaoBank>();
  akseq::play::AkaoArticulation articulation;
  articulation.sourceDirSlot = dirSlot;
  articulation.unityKey = 60;
  bank->articulations.push_back(articulation);
  return bank;
}

akseq::play::SdspSessionRequest makeRequest(const Snap& snap, const HubScore* carrier,
                                            const std::shared_ptr<const akseq::play::AkaoBank>& bank,
                                            double sampleRate = 44100.0, bool requireTempo = false) {
  akseq::play::SdspSessionRequest request;
  request.plan.hubCarrier = carrier;
  request.plan.bank = bank.get();  // the caller owns the bank for the request's lifetime
  request.plan.sourceDriverId = "test";
  request.plan.requireTempo = requireTempo;
  request.material.aram = snap.aram;
  request.material.directoryPage = snap.directoryPage;
  request.material.dspRegisters = snap.dspRegisters;
  request.sampleRate = sampleRate;
  return request;
}

// Render `frames` of a build's renderer and return the peak. Advancing the renderer is fine: every caller here is
// done with it afterwards.
double renderPeak(akseq::play::SdspSessionBuild& build, std::size_t frames, std::vector<float>* leftOut = nullptr) {
  std::vector<float> left(frames, 0.0f);
  std::vector<float> right(frames, 0.0f);
  build.renderer->render(left.data(), right.data(), frames);
  if (leftOut != nullptr) *leftOut = left;
  double peak = 0.0;
  for (const float value : left) peak = std::max(peak, std::abs(static_cast<double>(value)));
  for (const float value : right) peak = std::max(peak, std::abs(static_cast<double>(value)));
  return peak;
}

}  // namespace

int main() {
  std::printf("session_build: the one plan + S-DSP session build (preview == sequencer by construction)\n");

  // ---- [1] A HUB CARRIER PLANS THE CARRIER, AND THE MATERIAL RESOLVES -------------------------------
  std::printf("\n--- [1] carrier plan + snapshot material ---\n");
  {
    const Snap snap = makeSnapshot();
    const HubScore carrier = makeCarrier(2, 0, "psx:smp:0", /*withTempo=*/true);
    const auto bank0 = makeBank(0);
    akseq::play::SdspSessionBuild build = akseq::play::buildSdspSession(makeRequest(snap, &carrier, bank0));
    check(build.renderer != nullptr, "the build hands back an engine", build.refusal);
    if (build.renderer != nullptr) {
      check(build.planSource == "session hub carrier (HUB0 authoritative)",
            "the plan source names the authoritative carrier", build.planSource);
      check(build.summary.find("plan source: session hub carrier") != std::string::npos,
            "the summary carries the plan source a surface prints", build.summary);
      check(build.planNotes == 2 && build.planNotesWithSample == 2,
            "both carrier notes reach the plan and resolve to a sample (" + std::to_string(build.planNotes) + "/" +
                std::to_string(build.planNotesWithSample) + ")");
      check(build.dirSamples == 1, "the DIR join read the snapshot's one decodable entry",
            std::to_string(build.dirSamples));
      check(build.bankRows == 1, "the bank row count is reported", std::to_string(build.bankRows));
      const double peak = renderPeak(build, 4410);
      check(peak > 0.001, "the engine renders audio from the snapshot material (peak " + std::to_string(peak) + ")");
    }
  }

  // ---- [2] THE PREVIEW'S ONE CALLER RULE: A PLAN WITH NO TEMPO IS REFUSED ---------------------------
  std::printf("\n--- [2] requireTempo ---\n");
  {
    const Snap snap = makeSnapshot();
    const HubScore noTempo = makeCarrier(1, 0, "psx:smp:0", /*withTempo=*/false);
    const auto bank0 = makeBank(0);
    const akseq::play::SdspSessionBuild refused = akseq::play::buildSdspSession(makeRequest(snap, &noTempo, bank0, 44100.0, /*requireTempo=*/true));
    check(refused.renderer == nullptr && refused.refusal.find("no tempo") != std::string::npos,
          "a preview-shaped request refuses a plan with no tempo by name", refused.refusal);
    const akseq::play::SdspSessionBuild allowed = akseq::play::buildSdspSession(makeRequest(snap, &noTempo, bank0));
    check(allowed.renderer != nullptr, "the loaded session's request builds the same plan (its transport owns the rate)",
          allowed.refusal);
  }

  // ---- [3] REFUSALS ARE SENTENCES, NEVER A HALF-BUILT ENGINE ----------------------------------------
  std::printf("\n--- [3] refusals ---\n");
  {
    const HubScore carrier = makeCarrier(1, 0, "psx:smp:0", /*withTempo=*/true);
    const auto bank0 = makeBank(0);
    Snap empty;
    empty.aram.clear();
    const akseq::play::SdspSessionBuild noMaterial = akseq::play::buildSdspSession(makeRequest(empty, &carrier, bank0));
    check(noMaterial.renderer == nullptr && noMaterial.refusal.find("no DIR sample") != std::string::npos,
          "an empty snapshot refuses with 'no DIR sample'", noMaterial.refusal);

    const Snap snap = makeSnapshot();
    // A PLAN WHOSE SAMPLE IDENTITY IS NOT IN THE MATERIAL: the carrier names ordinal 200 while the bank (and therefore
    // the snapshot material) carries one row. The engine must resolve NO note and the build must refuse by name - the
    // failure mode docs/189 P4 exists for ("starting zero notes and counting them missing is a silent failure").
    const HubScore farSample = makeCarrier(1, 0, "psx:smp:200", /*withTempo=*/true);
    const akseq::play::SdspSessionBuild unresolvedBuild =
        akseq::play::buildSdspSession(makeRequest(snap, &farSample, bank0));
    check(unresolvedBuild.renderer == nullptr &&
              (unresolvedBuild.refusal.find("do not resolve") != std::string::npos ||
               unresolvedBuild.refusal.find("no DIR sample") != std::string::npos),
          "a plan whose samples do not resolve is refused by name",
          "refusal=\"" + unresolvedBuild.refusal + "\" dirSamples=" + std::to_string(unresolvedBuild.dirSamples) +
              " notes=" + std::to_string(unresolvedBuild.planNotes) + "/" +
              std::to_string(unresolvedBuild.planNotesWithSample));

    akseq::play::SdspSessionRequest noPlan;
    noPlan.material = makeRequest(snap, &carrier, bank0).material;
    const akseq::play::SdspSessionBuild missing = akseq::play::buildSdspSession(noPlan);
    check(missing.renderer == nullptr && !missing.refusal.empty(),
          "a request with no document and no carrier is refused by name", missing.refusal);
  }

  // ---- [4] TWO BUILDERS, ONE ANSWER: the preview and the session cannot diverge by construction -------
  std::printf("\n--- [4] determinism (the 'exactly the same' contract) ---\n");
  {
    const Snap snap = makeSnapshot();
    const HubScore carrier = makeCarrier(3, 0, "psx:smp:0", /*withTempo=*/true);
    const auto bank0 = makeBank(0);
    // The SESSION shape and the PREVIEW shape: identical requests except the preview's `requireTempo`, which this plan
    // satisfies - so their outputs must be indistinguishable, not merely similar.
    akseq::play::SdspSessionBuild session = akseq::play::buildSdspSession(makeRequest(snap, &carrier, bank0));
    akseq::play::SdspSessionBuild preview = akseq::play::buildSdspSession(makeRequest(snap, &carrier, bank0, 44100.0, true));
    check(session.renderer != nullptr && preview.renderer != nullptr, "both shapes build");
    if (session.renderer != nullptr && preview.renderer != nullptr) {
      check(session.planNotes == preview.planNotes && session.planNotesWithSample == preview.planNotesWithSample &&
                session.dirSamples == preview.dirSamples && session.echoPresent == preview.echoPresent &&
                session.echoEnabled == preview.echoEnabled && session.summary == preview.summary,
            "the session and preview shapes report identical facts");
      std::vector<float> sessionPcm;
      std::vector<float> previewPcm;
      (void)renderPeak(session, 6000, &sessionPcm);
      (void)renderPeak(preview, 6000, &previewPcm);
      check(sessionPcm == previewPcm, "the two shapes render byte-identical PCM over 6000 frames");
    }
  }

  std::printf("\n");
  if (g_failures == 0) {
    std::printf("session_build: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("session_build: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
  return 1;
}
