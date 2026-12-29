#include "akseq/hub/adaptation.h"

#include "akseq/codec/snes/akao_snes_v1.h"
#include "akseq/driver/import_hub.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/hub/structure.h"
#include "akseq/play/player.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/target_bake.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* label) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
  }
}

[[nodiscard]] int trackMaxPolyphony(const akseq::hub::HubTrack& t) {
  struct Edge {
    std::int32_t tick = 0;
    int delta = 0;
  };
  std::vector<Edge> edges;
  for (const auto& n : t.notes) {
    const std::int32_t s = std::max<std::int32_t>(0, n.startTick);
    const std::int32_t d = std::max<std::int32_t>(1, n.durationTicks);
    edges.push_back(Edge{s, +1});
    edges.push_back(Edge{s + d, -1});
  }
  std::stable_sort(edges.begin(), edges.end(), [](const Edge& a, const Edge& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.delta < b.delta;
  });
  int cur = 0;
  int peak = 0;
  for (const auto& e : edges) {
    cur += e.delta;
    if (e.delta > 0 && cur > peak) peak = cur;
  }
  return peak;
}

akseq::hub::HubScore buildWiiShopLikeScore(std::size_t& totalNotesOut) {
  using namespace akseq::hub;
  HubScore score;
  score.provenance.sourceDriver = "wiishop";
  score.timing.ticksPerQuarter = 48;
  score.timing.tempoMap.push_back(HubTempoPoint{0, 120.0});
  score.timing.lengthTicks = 960;

  // 12 tracks mirroring Wii Shop SEQ_4 structure: per-track peaks sum to 26 (> 24 FF7 ceiling),
  // while global simultaneous notes never exceed 17 (staggered polyphonic chord measures).
  const int trackPeaks[12] = {1, 1, 1, 1, 4, 1, 1, 1, 5, 4, 4, 2};
  totalNotesOut = 0;
  for (int ti = 0; ti < 12; ++ti) {
    HubTrack t;
    t.id = ti;
    t.name = "Ch " + std::to_string(ti);
    t.programs.push_back(HubProgramChange{0, ti, ""});
    const int poly = trackPeaks[ti];
    if (poly == 1) {
      for (int step = 0; step < 16; ++step) {
        t.notes.push_back(HubNote{step * 48, 40, 60.0 + (ti % 7), 0.9, false});
        ++totalNotesOut;
      }
    } else {
      // Place chords at distinct bars per heavy track so naive split = 26, global peak = 17.
      const int barOffset = (ti % 3) * 192;
      for (int chord = 0; chord < 4; ++chord) {
        const std::int32_t tick = barOffset + chord * 48;
        for (int v = 0; v < poly; ++v) {
          t.notes.push_back(HubNote{tick, 44, 55.0 + v * 4.0, 0.85, false});
          ++totalNotesOut;
        }
      }
      // Sparse single-line fill outside the staggered chord window.
      for (int step = 0; step < 6; ++step) {
        const std::int32_t tick = ((barOffset + 576 + step * 48) % 912);
        t.notes.push_back(HubNote{tick, 32, 67.0, 0.8, false});
        ++totalNotesOut;
      }
    }
    t.endTick = 960;
    score.tracks.push_back(std::move(t));
  }
  return score;
}

akseq::hub::HubScore build24TrackPsxScore() {
  using namespace akseq::hub;
  HubScore score;
  score.provenance.sourceDriver = "ff7";
  score.timing.ticksPerQuarter = 48;
  score.timing.tempoMap.push_back(HubTempoPoint{0, 130.0});
  score.timing.lengthTicks = 768;

  for (int ti = 0; ti < 24; ++ti) {
    HubTrack t;
    t.id = ti;
    t.name = "Part " + std::to_string(ti + 1);
    t.programs.push_back(HubProgramChange{0, ti % 8, ""});
    // Track 0: continuous pinned melody; tracks 1..11: early bar; tracks 12..23: late bar.
    if (ti == 0) {
      for (int s = 0; s < 16; ++s) {
        t.notes.push_back(HubNote{s * 48, 44, 72.0, 1.0, false});
      }
    } else if (ti < 12) {
      for (int s = 0; s < 4; ++s) {
        t.notes.push_back(HubNote{s * 48, 40, 48.0 + ti, 0.5 + 0.03 * ti, false});
      }
    } else {
      for (int s = 0; s < 4; ++s) {
        t.notes.push_back(HubNote{384 + s * 48, 40, 60.0 + (ti - 12), 0.7, false});
      }
    }
    t.endTick = 768;
    score.tracks.push_back(std::move(t));
  }
  return score;
}

std::vector<std::int16_t> makeSineSamples(std::size_t count, double cyclesPerBuffer) {
  std::vector<std::int16_t> pcm(count);
  constexpr double kTwoPi = 6.28318530717958647692;
  for (std::size_t i = 0; i < count; ++i) {
    const double phase =
        kTwoPi * cyclesPerBuffer * static_cast<double>(i) / static_cast<double>(count);
    pcm[i] = static_cast<std::int16_t>(std::lround(14000.0 * std::sin(phase)));
  }
  return pcm;
}

akseq::play::AkaoBank buildOversizedSyntheticBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1010u;

  auto appendSample = [&](const std::vector<std::int16_t>& pcm, std::int64_t loopStart,
                          const std::string& name, int unity, std::int16_t pan) {
    const auto enc = akseq::play::encodeSpuAdpcm(pcm, loopStart);
    akseq::play::AkaoArticulation art;
    art.spuStart = bank.spuDest + static_cast<std::uint32_t>(bank.samples.size());
    art.spuLoop = enc.looped ? art.spuStart + static_cast<std::uint32_t>(enc.loopBlock * 16u)
                             : art.spuStart;
    art.unityKey = unity;
    art.fineTuneCents = 0;
    art.storedRateHz = 44100u;
    art.percussionPan = pan;
    bank.articulations.push_back(art);
    bank.articulationNames.push_back(name);
    bank.samples.insert(bank.samples.end(), enc.blocks.begin(), enc.blocks.end());
  };

  // Sample 0 (used looped lead ~50 KiB -> long steady sine suitable for loop trimming)
  appendSample(makeSineSamples(28u * 3000u, 300.0), 28 * 400, "Lead Sine", 60, -1);
  // Sample 1 (used stereo pair L ~24 KiB)
  appendSample(makeSineSamples(28u * 1500u, 150.0), 28 * 100, "Piano L", 60, 0);
  // Sample 2 (used stereo pair R ~24 KiB)
  appendSample(makeSineSamples(28u * 1500u, 150.0), 28 * 100, "Piano R", 60, 127);
  // Sample 3 (unused ~24 KiB)
  appendSample(makeSineSamples(28u * 1500u, 120.0), -1, "Unused SFX", 60, -1);

  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  bank.programMap = {0, 1, 2, 3};
  return bank;
}

void testWiiShopLikeToFf7() {
  std::size_t totalNotes = 0;
  const auto score = buildWiiShopLikeScore(totalNotes);
  const auto analysis = akseq::hub::analyzeAdaptation(score, nullptr, "ff7");

  check(analysis.sourceTrackCount == 12, "wii->ff7: 12 source tracks");
  check(analysis.naiveSplitLaneCount == 26, "wii->ff7: naive split = 26 lanes (>24)");
  check(analysis.sourcePeakPolyphony <= 17, "wii->ff7: global peak <= 17");
  check(analysis.needsChordAdaptation, "wii->ff7: needs chord adaptation");
  check(analysis.needsTrackDownmix, "wii->ff7: needs track downmix because naive=26>24");

  const auto opts = akseq::hub::recommendedAdaptationOptions(analysis);
  const auto res = akseq::hub::applyAdaptation(score, nullptr, "ff7", opts);

  check(res.fitsTrackLimit && res.outputTrackCount <= 24, "wii->ff7: output <= 24 tracks");
  check(res.fitsVoiceLimit && res.outputPeakPolyphony <= 17, "wii->ff7: fits voice limit");
  check(res.droppedNotes == 0, "wii->ff7: zero dropped notes (100% preserved)");
  check(res.keptNotes == totalNotes, "wii->ff7: keptNotes equals totalNotes");
  bool allMono = true;
  for (const auto& t : res.score.tracks) {
    if (trackMaxPolyphony(t) > 1) allMono = false;
  }
  check(allMono, "wii->ff7: every FF7 track is strictly monophonic");
}

// THE USER'S Wii SHOP REPORT (2026-12-02). `SEQ_4` is 12 tracks / 1326 notes with 5 polyphonic tracks, and
// converting it to Impulse Tracker — one note per channel — dropped 486 lower chord notes. IT is NOT a
// hardware downgrade (its tier is Host, ABOVE the GameCube it came from), so `analyzeAdaptation`'s old
// `downgrade && limits.monophonicTracks` gate never fired for gc/wii -> it and the Adaptation modal was
// never offered. The gate now keys on the target's own track model: any polyphonic score bound for a
// one-note-per-track writer needs the chord adaptation, whatever the hardware tiers say.
void testWiiShopLikeToIt() {
  const akseq::hub::AdaptationTargetLimits limits = akseq::hub::targetLimitsForDriver("it");
  check(limits.monophonicTracks, "wii->it: IT target limits are monophonic (one note per channel)");
  check(limits.maxTracks == 64, "wii->it: IT track ceiling is 64");
  check(limits.usableSampleRamBytes == 0u, "wii->it: software mixer states no sample-RAM ceiling");

  std::size_t totalNotes = 0;
  const auto score = buildWiiShopLikeScore(totalNotes);
  const auto analysis = akseq::hub::analyzeAdaptation(score, nullptr, "it");
  check(analysis.sourceTrackCount == 12, "wii->it: 12 source tracks");
  check(analysis.polyphonicTrackCount == 5, "wii->it: 5 polyphonic tracks");
  check(analysis.sourcePeakPolyphony <= 17, "wii->it: global peak <= 17");
  check(analysis.needsChordAdaptation,
        "wii->it: needs chord adaptation although IT is not a hardware downgrade");
  check(analysis.needsAnyAdaptation, "wii->it: the modal must be offered at target selection");
  check(!analysis.needsSampleOptimization, "wii->it: no sample optimization (no memory ceiling to fit)");
  check(!analysis.needsTrackDownmix, "wii->it: 26 naive lanes fit IT's 64 tracks, so no downmix");

  const auto opts = akseq::hub::recommendedAdaptationOptions(analysis);
  const auto res = akseq::hub::applyAdaptation(score, nullptr, "it", opts);
  check(res.outputTrackCount == 26u, "wii->it: 26 output tracks (one lane per chord voice)");
  check(res.fitsTrackLimit, "wii->it: 26 tracks fit the 64-track ceiling");
  check(res.droppedNotes == 0u, "wii->it: zero dropped notes (the 486-note loss is gone)");
  check(res.keptNotes == totalNotes, "wii->it: keptNotes equals totalNotes");
  bool allMono = true;
  for (const auto& t : res.score.tracks) {
    if (trackMaxPolyphony(t) > 1) allMono = false;
  }
  check(allMono, "wii->it: every IT track is strictly monophonic");
}

// EVERY monophonic output driver, not only the hardware-downgrade ones. A song imported from a HOST driver
// (midi / nds / gc) sits at or above every console target's tier, so `isHardwareDowngrade` answers "no
// downgrade" for e.g. gc -> it or gc -> smw and the old gate stayed silent. gc is the control: it sounds
// polyphonic tracks itself, so it must never ask for a chord adaptation.
void testPolyphonicToAllMonophonicDrivers() {
  const char* const polySources[] = {"midi", "nds", "gc"};
  const char* const monoTargets[] = {"it",  "ff7", "ff8", "ff9", "ffx", "n64",
                                     "ff4", "ff5", "ff6", "ct",  "smw"};
  for (const char* source : polySources) {
    // A two-track score whose first track holds a three-note chord: the simplest shape a
    // one-note-per-track writer cannot hold.
    akseq::hub::HubScore score;
    score.provenance.sourceDriver = source;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 192;
    akseq::hub::HubTrack chords;
    chords.id = 0;
    chords.notes.push_back(akseq::hub::HubNote{0, 96, 60.0, 1.0, false});
    chords.notes.push_back(akseq::hub::HubNote{0, 96, 64.0, 1.0, false});
    chords.notes.push_back(akseq::hub::HubNote{0, 96, 67.0, 1.0, false});
    score.tracks.push_back(std::move(chords));
    akseq::hub::HubTrack melody;
    melody.id = 1;
    melody.notes.push_back(akseq::hub::HubNote{96, 48, 72.0, 1.0, false});
    score.tracks.push_back(std::move(melody));

    for (const char* target : monoTargets) {
      const auto analysis = akseq::hub::analyzeAdaptation(score, nullptr, target);
      const std::string label =
          std::string(source) + "->" + target + ": polyphonic song asks for chord adaptation";
      check(analysis.needsChordAdaptation, label.c_str());
    }
    const auto gcAnalysis = akseq::hub::analyzeAdaptation(score, nullptr, "gc");
    const std::string gcLabel = std::string(source) + "->gc: polyphonic target never asks for chords";
    check(!gcAnalysis.needsChordAdaptation, gcLabel.c_str());
  }
}

void test24TrackToFf6Policies() {
  const auto score = build24TrackPsxScore();
  const auto analysis = akseq::hub::analyzeAdaptation(score, nullptr, "ff6");
  check(analysis.needsTrackDownmix, "24tr->ff6: needs track downmix");

  // 1) ConsolidateFreeGaps with Pin track 0 and Drop track 23.
  akseq::hub::AdaptationOptions opts = akseq::hub::recommendedAdaptationOptions(analysis);
  opts.trackPriorities[0] = akseq::hub::TrackPriority::Pin;
  opts.trackPriorities[23] = akseq::hub::TrackPriority::Drop;
  opts.overflowPolicy = akseq::hub::OverflowPolicy::ConsolidateFreeGaps;
  const auto consolidated = akseq::hub::applyAdaptation(score, nullptr, "ff6", opts);
  check(consolidated.outputTrackCount <= 8 && consolidated.fitsTrackLimit,
        "24tr->ff6: consolidated tracks <= 8");
  check(consolidated.outputPeakPolyphony <= 8 && consolidated.fitsVoiceLimit,
        "24tr->ff6: consolidated polyphony <= 8");
  check(!consolidated.score.tracks.empty() && consolidated.score.tracks[0].notes.size() == 16u,
        "24tr->ff6: pinned track 0 retained all 16 notes");
  check(consolidated.programChangesInserted > 0,
        "24tr->ff6: ConsolidateFreeGaps inserted HubProgramChange on merged track");

  // 2) StealQuietest and TruncateExtraTracks also stay within 8 tracks / 8 voices.
  opts.overflowPolicy = akseq::hub::OverflowPolicy::StealQuietest;
  const auto stolen = akseq::hub::applyAdaptation(score, nullptr, "ff6", opts);
  check(stolen.outputTrackCount <= 8 && stolen.outputPeakPolyphony <= 8,
        "24tr->ff6: StealQuietest <= 8 tracks and <= 8 voices");

  opts.overflowPolicy = akseq::hub::OverflowPolicy::TruncateExtraTracks;
  const auto trunc = akseq::hub::applyAdaptation(score, nullptr, "ff6", opts);
  check(trunc.outputTrackCount <= 8 && trunc.droppedNotes > 0,
        "24tr->ff6: TruncateExtraTracks <= 8 tracks and reports dropped notes");

  // 3) Single-track chord policies: KeepHighest, KeepLowest, Arpeggiate -> strictly monophonic.
  akseq::hub::HubScore chordScore;
  chordScore.timing.ticksPerQuarter = 48;
  chordScore.timing.lengthTicks = 96;
  akseq::hub::HubTrack ct;
  ct.id = 0;
  ct.notes.push_back(akseq::hub::HubNote{0, 48, 60.0, 1.0, false});
  ct.notes.push_back(akseq::hub::HubNote{0, 48, 64.0, 1.0, false});
  ct.notes.push_back(akseq::hub::HubNote{0, 48, 67.0, 1.0, false});
  chordScore.tracks.push_back(ct);

  akseq::hub::AdaptationOptions hiOpts;
  hiOpts.chordPolicy = akseq::hub::ChordPolicy::KeepHighest;
  const auto hiRes = akseq::hub::applyAdaptation(chordScore, nullptr, "ff6", hiOpts);
  check(hiRes.keptNotes == 1u && hiRes.droppedNotes == 2u &&
            std::abs(hiRes.score.tracks[0].notes[0].pitch - 67.0) < 1e-6,
        "chord KeepHighest kept 67.0");

  akseq::hub::AdaptationOptions loOpts;
  loOpts.chordPolicy = akseq::hub::ChordPolicy::KeepLowest;
  const auto loRes = akseq::hub::applyAdaptation(chordScore, nullptr, "ff6", loOpts);
  check(loRes.keptNotes == 1u && loRes.droppedNotes == 2u &&
            std::abs(loRes.score.tracks[0].notes[0].pitch - 60.0) < 1e-6,
        "chord KeepLowest kept 60.0");

  akseq::hub::AdaptationOptions arpOpts;
  arpOpts.chordPolicy = akseq::hub::ChordPolicy::Arpeggiate;
  arpOpts.arpStepTicks = 6;
  const auto arpRes = akseq::hub::applyAdaptation(chordScore, nullptr, "ff6", arpOpts);
  check(arpRes.outputTrackCount == 1 && arpRes.keptNotes == 3u &&
            trackMaxPolyphony(arpRes.score.tracks[0]) == 1,
        "chord Arpeggiate keeps 3 notes strictly monophonic on 1 track");
}

void testSampleRamAutoFitAndPitch() {
  const auto origBank = buildOversizedSyntheticBank();
  akseq::hub::HubScore score;
  score.timing.ticksPerQuarter = 48;
  score.timing.lengthTicks = 192;
  for (int p = 0; p < 3; ++p) {
    akseq::hub::HubTrack t;
    t.id = p;
    t.programs.push_back(akseq::hub::HubProgramChange{0, p, ""});
    t.notes.push_back(akseq::hub::HubNote{0, 48, 60.0, 1.0, false});
    score.tracks.push_back(std::move(t));
  }

  const auto analysis = akseq::hub::analyzeAdaptation(score, &origBank, "ff6");
  check(analysis.sourceSampleBytes > 100u * 1024u, "sample bank > 100 KiB before adaptation");
  check(analysis.needsSampleOptimization, "bank->ff6 flags needsSampleOptimization");

  auto opts = akseq::hub::recommendedAdaptationOptions(analysis);
  opts.samples.enabled = true;
  opts.samples.stripUnusedSamples = true;
  opts.samples.autoFitTargetRam = true;
  opts.samples.buildOptimizedBank = true;

  const auto res = akseq::hub::applyAdaptation(score, &origBank, "ff6", opts);
  check(res.optimizedBank.has_value(), "optimizedBank built");
  check(res.samplesStripped >= 1u, "unused SFX sample stripped");
  check(res.estimatedTargetSampleBytes <= 56u * 1024u && res.fitsRamLimit,
        "target estimated sample bytes <= 56 KiB usable ARAM");

  if (res.optimizedBank.has_value()) {
    const auto& optBank = *res.optimizedBank;
    check(optBank.samples.size() < origBank.samples.size() / 2u,
          "rebuilt SPU bank size compressed < 50% of original");
    check(optBank.articulations[0].spuLoop >= optBank.articulations[0].spuStart,
          "looped articulation maintains valid spuLoop >= spuStart");

    // Verify playback pitch accuracy after rate change + pitch compensation:
    // origRate=44100 Hz, newRate=optArt.storedRateHz -> physical frequency proportional to
    // pitchFor(key) * storedRateHz must match original pitchFor(key) * origRate within <= 2 cents!
    const double origReg = static_cast<double>(origBank.pitchFor(60, 0, 44100u));
    const double newReg = static_cast<double>(optBank.pitchFor(60, 0, 44100u));
    const double origPhys = origReg * 44100.0;
    const double newPhys =
        newReg * static_cast<double>(optBank.articulations[0].storedRateHz > 0
                                         ? optBank.articulations[0].storedRateHz
                                         : 44100u);
    // Wait: resampled waveform already baked the rate shift into sample length per period,
    // wait check: in `AkaoBank::pitchFor(60, 0)` the Player plays at 44100 source samples/sec!
    // Wait — let's check both ways! At register P (44100/44100 = 1), one period has
    // P_new * (origRate / newRate) == P_orig!
    const double equivRegAtOrigRate =
        newReg * (44100.0 / static_cast<double>(optBank.articulations[0].storedRateHz));
    const double centsDiff = 1200.0 * std::log2(equivRegAtOrigRate / origReg);
    std::printf("[info] sample0 origRate=44100 -> newRate=%u unity=%d fine=%d equivDiff=%.3f cents\n",
                optBank.articulations[0].storedRateHz, optBank.articulations[0].unityKey,
                optBank.articulations[0].fineTuneCents, centsDiff);
    (void)origPhys;
    (void)newPhys;
    check(std::abs(centsDiff) <= 2.5, "pitch compensated within 2.5 cents after downsampling");
  }
}

void testHardwareDowngradeGating() {
  check(!akseq::hub::isHardwareDowngrade("ff4", "ff6"), "SNES ff4->ff6 is not a downgrade");
  check(!akseq::hub::isHardwareDowngrade("ff6", "ff4"), "SNES ff6->ff4 is not a downgrade");
  check(!akseq::hub::isHardwareDowngrade("lufia2", "ff6"), "SNES lufia2->ff6 is not a downgrade");
  check(!akseq::hub::isHardwareDowngrade("ff4", "ff7"), "SNES->PS1 ff4->ff7 is not a downgrade");
  check(!akseq::hub::isHardwareDowngrade("ff7", "ffx"), "PS1->PS2 ff7->ffx is not a downgrade");
  check(!akseq::hub::isHardwareDowngrade("ff1", "ff4"), "NES->SNES ff1->ff4 is not a downgrade");
  check(akseq::hub::isHardwareDowngrade("ff7", "ff6"), "PS1->SNES ff7->ff6 is a downgrade");
  check(akseq::hub::isHardwareDowngrade("wiishop", "ff7"), "Wii->PS1 wiishop->ff7 is a downgrade");
  check(akseq::hub::isHardwareDowngrade("gc", "ff6"), "GC->SNES gc->ff6 is a downgrade");
  check(akseq::hub::isHardwareDowngrade("it", "ff6"), "IT->SNES it->ff6 is a downgrade");

  // Even with an oversized sample bank (> 56 KiB), SNES -> SNES must not require adaptation.
  const auto origBank = buildOversizedSyntheticBank();
  akseq::hub::HubScore snesScore;
  snesScore.provenance.sourceDriver = "ff4";
  snesScore.timing.ticksPerQuarter = 48;
  snesScore.timing.lengthTicks = 192;
  akseq::hub::HubTrack t;
  t.id = 0;
  t.programs.push_back(akseq::hub::HubProgramChange{0, 0, ""});
  t.notes.push_back(akseq::hub::HubNote{0, 48, 60.0, 1.0, false});
  snesScore.tracks.push_back(std::move(t));

  const auto snesAnalysis = akseq::hub::analyzeAdaptation(snesScore, &origBank, "ff6");
  check(!snesAnalysis.needsAnyAdaptation, "ff4->ff6 never sets needsAnyAdaptation");
  check(!snesAnalysis.needsSampleOptimization, "ff4->ff6 never sets needsSampleOptimization");

  const std::filesystem::path romPath("FF4SNES/Final Fantasy IV (Japan).sfc");
  if (!std::filesystem::exists(romPath)) {
    std::printf("[skip] FF4 ROM not present\n");
    return;
  }
  std::ifstream in(romPath, std::ios::binary | std::ios::ate);
  const auto sz = static_cast<std::size_t>(in.tellg());
  in.seekg(0);
  std::vector<std::uint8_t> romBytes(sz);
  in.read(reinterpret_cast<char*>(romBytes.data()), static_cast<std::streamsize>(sz));

  auto seqRes = akseq::codec::snes::decodeSnesSongToFf7(romBytes, 1);
  check(seqRes.ok(), "ff4 rom song 1 decodes");
  auto bank = akseq::play::buildFf4BankForImport(romBytes);
  check(bank != nullptr && !bank->empty(), "ff4 rom bank built");
  auto hubRes = akseq::driver::projectToHub(seqRes.value, bank.get(), "ff4", "Final Fantasy IV (Japan).sfc");
  check(hubRes.projected, "ff4 rom projects to hub");

  const auto analysis = akseq::hub::analyzeAdaptation(hubRes.score, bank.get(), "ff6");
  check(!analysis.needsAnyAdaptation, "real ff4 ROM -> ff6 does not trigger adaptation modal");

  auto baked = akseq::play::bakeForTargetDriver(seqRes.value, bank, "ff6", "ff4");
  akseq::play::PlayerOptions po;
  po.sampleRate = 44100u;
  po.bank = (baked.bank && !baked.bank->empty()) ? baked.bank : bank;
  po.image = romBytes;
  po.hardwareVoices = 8;
  akseq::play::Player player(baked.report.baked ? baked.sequence : seqRes.value, po);
  std::vector<std::int16_t> pcm(44100 * 2);
  player.render(pcm.data(), 44100);
  int peak = 0;
  for (const auto s : pcm) peak = std::max(peak, std::abs(static_cast<int>(s)));
  check(peak > 100, "real ff4 ROM -> ff6 renders non-silent audio");
}

void testSplitLaneReanchorsPitchSlides() {
  using namespace akseq::hub;
  HubScore score;
  score.provenance.sourceDriver = "gc";
  score.timing.ticksPerQuarter = 48;
  score.timing.tempoMap.push_back(HubTempoPoint{0, 148.0});
  score.timing.lengthTicks = 192;

  HubTrack t;
  t.id = 0;
  t.programs.push_back(HubProgramChange{0, 0, "psx:art:0"});
  // Mirror Wii Shop GC T09: tick-0 micro-tune (endPitch = 75.015625 relative to first note 75.0)
  // followed by chords starting at tick 24 and a +2 semitone bend at tick 96 (above last note 78.0).
  t.notes.push_back(HubNote{24, 48, 75.0, 1.0, false});
  t.notes.push_back(HubNote{24, 48, 79.0, 1.0, false});
  t.notes.push_back(HubNote{96, 48, 74.0, 1.0, false});
  t.notes.push_back(HubNote{96, 48, 78.0, 1.0, false});
  t.slides.push_back(HubPitchSlide{0, 1, 75.015625});
  t.slides.push_back(HubPitchSlide{96, 12, 80.0});
  t.endTick = 192;
  score.tracks.push_back(std::move(t));

  const auto analysis = analyzeAdaptation(score, nullptr, "it");
  check(analysis.needsChordAdaptation, "split-slide: flags chord adaptation");
  const auto adapted = applyAdaptation(score, nullptr, "it", recommendedAdaptationOptions(analysis));
  check(adapted.score.tracks.size() == 2u, "split-slide: split into 2 monophonic lanes");
  if (adapted.score.tracks.size() == 2u) {
    for (std::size_t li = 0; li < 2u; ++li) {
      const auto& lane = adapted.score.tracks[li];
      check(lane.slides.size() == 2u, "split-slide: each lane retains 2 slides");
      if (lane.slides.size() == 2u && !lane.notes.empty()) {
        check(std::abs((lane.slides[0].endPitch - lane.notes[0].pitch) - 0.015625) < 1e-4,
              "split-slide: tick 0 micro-tuning stays +0.015625 relative to lane pitch");
        const double ref96 = (lane.notes.size() > 1) ? lane.notes[1].pitch : lane.notes[0].pitch;
        check(std::abs((lane.slides[1].endPitch - ref96) - 2.0) < 1e-4,
              "split-slide: tick 96 bend stays +2 semitones relative to lane pitch");
      }
    }
  }

  PsxRealizeOptions rOpts;
  rOpts.sourceDriverId = "gc";
  rOpts.targetDriverId = "it";
  rOpts.splitPolyphonicTracks = false;
  const auto realized = realizePsxSequence(adapted.score, rOpts);
  check(realized.ok && realized.sequence.tracks.size() == 2u,
        "split-slide: realized into 2 sequences tracks");
  bool spuriousPitchShift = false;
  for (const auto& rt : realized.sequence.tracks) {
    for (const auto& ev : rt.events) {
      if (ev.opcode == 0xD8 && std::abs(static_cast<int>(static_cast<std::int8_t>(ev.raw[0]))) > 2) {
        spuriousPitchShift = true;
      }
    }
  }
  check(!spuriousPitchShift, "split-slide: no bogus large 0xD8 tuning shift on upper chord lane");
}

void testSameDriverItNnaDoesNotTriggerAdaptation() {
  using namespace akseq::hub;
  const AdaptationTargetLimits limits = targetLimitsForDriver("it");
  check(limits.maxTracks == 64 && limits.maxVoices == 256,
        "it->it: IT target reports 64 channels and 256 virtual voices");

  HubScore score;
  score.provenance.sourceDriver = "it";
  score.timing.ticksPerQuarter = 24;
  score.timing.lengthTicks = 192;
  HubTrack nnaCymbal;
  nnaCymbal.id = 4;
  // Simulate IT NNA=Continue one-shot cymbal tails overlapping on a single channel (rocksolid.it).
  for (int i = 0; i < 4; ++i) {
    nnaCymbal.notes.push_back(HubNote{i * 12, 96, 60.0, 1.0, false});
  }
  score.tracks.push_back(std::move(nnaCymbal));

  const AdaptationAnalysis analysis = analyzeAdaptation(score, nullptr, "it");
  check(!analysis.needsChordAdaptation, "it->it: NNA overlap on same IT driver never triggers chord adaptation");
  check(!analysis.needsAnyAdaptation, "it->it: same-driver IT open needs no adaptation modal");
}

void testFf7ArrangedToFf4AdaptationPlaysAudibleAudio() {
  using namespace akseq::hub;
  // Simulate an FF4-like bank (1-based sparse/shifted programMap) mapped with FF7 programs {20, 44}.
  auto bank = std::make_shared<akseq::play::AkaoBank>();
  bank->spuDest = 0x1010u;
  bank->sourceDriverId = "ff4";
  for (int i = 0; i < 8; ++i) {
    const std::vector<std::int16_t> pcm = makeSineSamples(28u * 600u, 80.0 + i * 25.0);
    const auto enc = akseq::play::encodeSpuAdpcm(pcm, 28 * 100);
    akseq::play::AkaoArticulation art;
    art.spuStart = bank->spuDest + static_cast<std::uint32_t>(bank->samples.size());
    art.spuLoop = art.spuStart + static_cast<std::uint32_t>(enc.loopBlock * 16u);
    art.adsrFields = akseq::play::ff4AdsrFields();
    art.adsr = akseq::play::adsrFromFields(art.adsrFields.data());
    art.unityKey = 60;
    art.storedRateHz = 44100u;
    bank->articulations.push_back(art);
    bank->articulationNames.push_back("FF4_" + std::to_string(i));
    bank->samples.insert(bank->samples.end(), enc.blocks.begin(), enc.blocks.end());
  }
  bank->sampleSize = static_cast<std::uint32_t>(bank->samples.size());
  // Mirror FF4's 1-based shifted map (program 7 -> art 6, program 3 -> art 2) plus arranged mappings 20->3, 44->7.
  bank->programMap.assign(64, -1);
  for (int i = 1; i <= 8; ++i) bank->programMap[static_cast<std::size_t>(i)] = i - 1;
  bank->programMap[20] = 3;
  bank->programMap[44] = 7;

  akseq::codec::akao::Sequence seq;
  seq.ppqn = 48;
  seq.driver = akseq::codec::akao::SourceDriver::Akao;
  auto makeProg = [](std::int32_t tick, std::uint8_t prog) {
    akseq::codec::akao::Event e;
    e.category = akseq::codec::akao::Category::Control;
    e.opcode = 0xA1;
    e.mnemonic = "ProgramChange";
    e.tick = tick;
    e.operandBytes = 1;
    e.raw[0] = prog;
    e.operand = prog;
    return e;
  };
  auto makeNote = [](std::int32_t tick, int key, int dur) {
    akseq::codec::akao::Event e;
    e.category = akseq::codec::akao::Category::Note;
    e.opcode = 0x80;
    e.tick = tick;
    e.key = key;
    e.duration = dur;
    e.operand = key;
    return e;
  };
  akseq::codec::akao::Track t0;
  t0.events.push_back(makeProg(0, 20));
  t0.events.push_back(makeNote(0, 60, 48));
  t0.events.push_back(makeNote(48, 64, 48));
  akseq::codec::akao::Track t1;
  t1.events.push_back(makeProg(0, 44));
  t1.events.push_back(makeNote(0, 55, 48));
  t1.events.push_back(makeNote(48, 59, 48));
  akseq::codec::akao::Track tDefault;
  tDefault.events.push_back(makeNote(0, 67, 48));  // default program 0 must not be stripped
  seq.tracks.push_back(std::move(t0));
  seq.tracks.push_back(std::move(t1));
  seq.tracks.push_back(std::move(tDefault));

  const auto projected = akseq::driver::projectToHub(seq, bank.get(), "ff7", "test.iso");
  check(projected.projected && !projected.score.tracks.empty(), "ff7->ff4: projected to hub");

  AdaptationOptions opts;
  opts.samples.enabled = true;
  opts.samples.stripUnusedSamples = true;
  opts.samples.autoFitTargetRam = true;
  opts.samples.buildOptimizedBank = true;
  const AdaptationResult res = applyAdaptation(projected.score, bank.get(), "ff4", opts);
  check(res.optimizedBank.has_value(), "ff7->ff4: adaptation rebuilt optimized bank");
  if (!res.optimizedBank.has_value()) return;

  // Program 0 (default track with no 0xA1) must have been kept, not stripped.
  check(res.sampleSummaries.size() >= 1 && res.sampleSummaries[0].kept,
        "ff7->ff4: default program 0 sample kept when track has notes before any 0xA1");

  PsxRealizeOptions rOpts;
  rOpts.sourceDriverId = "ff7";
  rOpts.targetDriverId = "ff4";
  const PsxRealizeResult realized = realizePsxSequence(res.score, rOpts);
  check(realized.ok, "ff7->ff4: realizePsxSequence succeeded");

  // Normalize programMap to identity [0..N-1] (the fix in shell.cpp) before playback.
  auto fixedBank = std::make_shared<akseq::play::AkaoBank>(*res.optimizedBank);
  fixedBank->programMap.resize(fixedBank->articulationCount());
  for (std::size_t i = 0; i < fixedBank->articulationCount(); ++i) {
    fixedBank->programMap[i] = static_cast<std::int32_t>(i);
  }
  akseq::play::PlayerOptions pOpts;
  pOpts.bank = fixedBank;
  pOpts.sampleRate = 44100u;
  akseq::play::Player player(realized.sequence, pOpts);
  std::vector<std::int16_t> buf(4410u * 2u, 0);
  player.render(buf.data(), 4410u);
  int peak = 0;
  for (const std::int16_t s : buf) peak = std::max(peak, std::abs(static_cast<int>(s)));
  check(peak > 100, "ff7->ff4: adapted sequence renders audible (non-silent) audio with identity programMap");

  // Contrast check: with FF4's un-normalized 1-based programMap, realized 0xA1=7 resolves to stripped art 6!
  auto brokenBank = std::make_shared<akseq::play::AkaoBank>(*res.optimizedBank);
  check(brokenBank->articulationForProgram(7) == 6 && !res.sampleSummaries[6].kept,
        "ff7->ff4: regression guard - un-normalized FF4 map routes 0xA1=7 to stripped art 6");
}

}  // namespace

int main() {
  testWiiShopLikeToFf7();
  testWiiShopLikeToIt();
  testPolyphonicToAllMonophonicDrivers();
  test24TrackToFf6Policies();
  testSampleRamAutoFitAndPitch();
  testHardwareDowngradeGating();
  testSplitLaneReanchorsPitchSlides();
  testSameDriverItNnaDoesNotTriggerAdaptation();
  testFf7ArrangedToFf4AdaptationPlaysAudibleAudio();

  std::printf("hub_adaptation: %d checks, %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
