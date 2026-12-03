#include "akseq/hub/multisample_bake.h"

#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/play/gc_material.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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

akseq::hub::HubScore buildMultiSampleTestScore() {
  using namespace akseq::hub;
  HubScore score;
  score.timing.ticksPerQuarter = 48;
  score.timing.tempoMap.push_back(HubTempoPoint{0, 120.0});
  score.timing.lengthTicks = 384;

  for (int i = 0; i < 6; ++i) {
    HubSample s;
    s.id = "gc:smp:" + std::to_string(i);
    s.name = "Sample" + std::to_string(i);
    s.encoding = "pcm_s16";
    s.sampleRate = 32000;
    s.rootKey = 60;
    score.samples.push_back(s);
  }

  // Program 0: 3-region melodic multi-sample instrument (low / mid / high)
  HubInstrument melo;
  melo.id = "gc:inst:0";
  melo.name = "MultiPiano";
  melo.kind = HubInstrument::Kind::Melodic;
  melo.regions.push_back(HubRegion{0, 47, "gc:smp:0", 1.0, 1.0, std::nullopt, std::nullopt});
  melo.regions.push_back(HubRegion{48, 71, "gc:smp:1", 1.0, 1.0, std::nullopt, std::nullopt});
  melo.regions.push_back(HubRegion{72, 127, "gc:smp:2", 1.0, 1.0, std::nullopt, std::nullopt});
  score.instruments.push_back(melo);

  // Program 1: 3-key drum kit
  HubInstrument drums;
  drums.id = "gc:inst:1";
  drums.name = "Kit";
  drums.kind = HubInstrument::Kind::Drum;
  drums.drumRecords.push_back(HubDrumRecord{36, "gc:smp:3", 60, 100, std::nullopt, std::nullopt});
  drums.drumRecords.push_back(HubDrumRecord{38, "gc:smp:4", 60, 100, std::nullopt, std::nullopt});
  drums.drumRecords.push_back(HubDrumRecord{42, "gc:smp:5", 60, 100, std::nullopt, std::nullopt});
  score.instruments.push_back(drums);

  HubTrack meloTrack;
  meloTrack.id = 0;
  meloTrack.voiceKind = "melodic";
  meloTrack.programs.push_back(HubProgramChange{0, 0, "gc:inst:0"});
  // Two consecutive low notes (should dedup into ONE program switch), one mid, one high, one mid
  meloTrack.notes.push_back(HubNote{0, 48, 36.0, 1.0, false});
  meloTrack.notes.push_back(HubNote{48, 48, 40.0, 1.0, false});
  meloTrack.notes.push_back(HubNote{96, 48, 60.0, 1.0, false});
  meloTrack.notes.push_back(HubNote{144, 48, 84.0, 1.0, false});
  meloTrack.notes.push_back(HubNote{192, 48, 62.0, 1.0, false});
  meloTrack.endTick = 240;
  score.tracks.push_back(meloTrack);

  HubTrack drumTrack;
  drumTrack.id = 1;
  drumTrack.voiceKind = "percussion";
  drumTrack.programs.push_back(HubProgramChange{0, 1, "gc:inst:1"});
  drumTrack.notes.push_back(HubNote{0, 24, 36.0, 1.0, false});
  drumTrack.notes.push_back(HubNote{48, 24, 38.0, 1.0, false});
  drumTrack.notes.push_back(HubNote{96, 24, 42.0, 1.0, false});
  drumTrack.notes.push_back(HubNote{144, 24, 42.0, 1.0, false});
  drumTrack.notes.push_back(HubNote{192, 24, 36.0, 1.0, false});
  drumTrack.endTick = 240;
  score.tracks.push_back(drumTrack);

  return score;
}

std::vector<std::int16_t> makeSine(double freqHz) {
  std::vector<std::int16_t> pcm(1600);
  constexpr double kPi = 3.14159265358979323846;
  for (std::size_t i = 0; i < pcm.size(); ++i) {
    pcm[i] = static_cast<std::int16_t>(
        16000.0 * std::sin(2.0 * kPi * freqHz * static_cast<double>(i) / 32000.0));
  }
  return pcm;
}

}  // namespace

int main() {
  using namespace akseq::hub;

  // 1. Driver classification checks.
  check(driverSupportsNativeMultisample("ff8"), "ff8 natively supports multi-sample");
  check(driverSupportsNativeMultisample("ff9"), "ff9 natively supports multi-sample");
  check(driverSupportsNativeMultisample("ffx"), "ffx natively supports multi-sample");
  check(driverSupportsNativeMultisample("n64"), "n64 natively supports multi-sample");
  check(driverSupportsNativeMultisample("gc"), "gc natively supports multi-sample");
  check(driverSupportsNativeMultisample("wii"), "wii natively supports multi-sample");
  check(driverSupportsNativeMultisample("ff4ds"), "ff4ds natively supports multi-sample");
  check(!driverSupportsNativeMultisample("ff7"), "ff7 does NOT natively support multi-sample");
  check(!driverSupportsNativeMultisample("ff4"), "ff4 does NOT natively support multi-sample");
  check(!driverSupportsNativeMultisample("ff5"), "ff5 does NOT natively support multi-sample");
  check(!driverSupportsNativeMultisample("ff6"), "ff6 does NOT natively support multi-sample");
  check(!driverSupportsNativeMultisample("lufia2"), "lufia2 does NOT natively support multi-sample");

  const HubScore base = buildMultiSampleTestScore();

  // 2. Pass-through on multi-sample targets preserves instruments and regions verbatim.
  for (const char* nativeTarget : {"ff8", "ff9", "ffx", "n64", "gc"}) {
    const MultiSampleBakeResult keep = bakeMultiSampleInstrumentsForTarget(base, nativeTarget);
    check(!keep.applied, "multi-sample target leaves HubScore unsplit");
    check(keep.score.instruments.size() == 2 && keep.score.instruments[0].regions.size() == 3,
          "multi-sample target retains all 3 regions on instrument 0");
    check(keep.score.tracks[0].programs.size() == 1 && keep.score.tracks[1].programs.size() == 1,
          "multi-sample target injects zero extra program changes");
  }

  // 3. Single-sample targets split both melodic multi-region and drum kit, deduping switches.
  for (const char* singleTarget : {"ff7", "ff6"}) {
    const MultiSampleBakeResult baked = bakeMultiSampleInstrumentsForTarget(base, singleTarget);
    check(baked.applied, "single-sample target applies multi-sample sequence bake");
    check(baked.splitInstruments == 2, "both melodic multi-region and drum kit split");
    check(baked.allocatedPrograms == 4, "2 extra melodic + 2 extra drum slots = 4 new slots");
    check(baked.overflowedSlots == 0, "no overflow below 128 program slots");
    check(baked.score.instruments.size() == 6, "2 original + 4 split single-region instruments");
    // Melodic track: 2 low -> 1 mid -> 1 high -> 1 mid = 4 unique program switches.
    check(baked.score.tracks[0].programs.size() == 4,
          "melodic track emits 4 deduplicated program changes across low/low/mid/high/mid notes");
    // Drum track: kick -> snare -> hat -> hat -> kick = 4 unique program switches.
    check(baked.score.tracks[1].programs.size() == 4,
          "drum track emits 4 deduplicated program changes across 36/38/42/42/36 hits");
    // Ensure input base score remained completely untouched.
    check(base.instruments[0].regions.size() == 3 && base.tracks[0].programs.size() == 1,
          "caller's input HubScore remains unmutated");
  }

  // 4. realizePsxSequence integration with targetDriverId = "ff7" inserts 0xA1 events.
  {
    PsxRealizeOptions opts;
    opts.sourceDriverId = "gc";
    opts.targetDriverId = "ff7";
    opts.bakeMultiSampleForTarget = true;
    const PsxRealizeResult realized = realizePsxSequence(base, opts);
    check(realized.ok, "realizePsxSequence succeeds with ff7 multi-sample baking");
    check(realized.multiSampleInstrumentsSplit == 2, "realizePsxSequence records split count");
    check(realized.programChanges >= 8, "realized AKAO sequence contains baked 0xA1 switches");
    std::size_t a1Track0 = 0;
    for (const auto& ev : realized.sequence.tracks[0].events) {
      if (ev.opcode == 0xA1) ++a1Track0;
    }
    check(a1Track0 == 4, "realized AKAO track 0 has 4 deduplicated 0xA1 ProgramChange events");
  }

  // 5. bakeHubMaterialToAkaoBank populates full BankInstrumentLayout for multi-region instruments.
  {
    akseq::play::GcNativeMaterial mat;
    for (int i = 0; i < 6; ++i) {
      akseq::play::GcNativeSample s;
      s.id = "gc:smp:" + std::to_string(i);
      s.sampleRate = 32000;
      s.rootKey = 60;
      s.pcm = makeSine(220.0 + 55.0 * static_cast<double>(i));
      mat.samples.push_back(std::move(s));
    }
    auto bakedBank = akseq::codec::gc::bakeHubMaterialToAkaoBank(base, mat);
    check(bakedBank.ok(), "bakeHubMaterialToAkaoBank succeeds on multi-region/drum hub score");
    check(!bakedBank.value.bank.instrumentLayout.empty(),
          "baked AkaoBank populates instrumentLayout when multi-region instruments exist");
    check(bakedBank.value.bank.instrumentLayout.size() >= 2 &&
              bakedBank.value.bank.instrumentLayout[0].regions.size() == 3,
          "baked instrumentLayout[0] retains all 3 key-split regions for multi-sample targets");
    check(bakedBank.value.bank.instrumentLayout[1].drum &&
              bakedBank.value.bank.instrumentLayout[1].regions.size() == 3,
          "baked instrumentLayout[1] marks drum=true and preserves all 3 drum key regions");
  }


  // 6. HUB -> IT, THE FIDELITY GATE (docs/233 §233.10-233.11, AGENTS.md §16). The IT export is handed a bank baked
  //    from the HUB, so the module must carry the hub's REGIONS and the kit's own KEYS. Two defects this pins, both
  //    measured on Twilight Princess `shop04`:
  //      * the archive bake re-resolved regions and the module played another program's wave;
  //      * every percussion note was written at ONE unison pitch while the kit's key map carries a wave per key,
  //        so all 559 drum notes played the wave at key 66.
  {
    akseq::play::GcNativeMaterial mat;
    for (int i = 0; i < 6; ++i) {
      akseq::play::GcNativeSample s;
      s.id = "gc:smp:" + std::to_string(i);
      s.sampleRate = 32000;
      s.rootKey = 60;
      s.pcm = makeSine(220.0 + 55.0 * static_cast<double>(i));
      mat.samples.push_back(std::move(s));
    }
    auto baked = akseq::codec::gc::bakeHubMaterialToAkaoBank(base, mat);
    check(baked.ok(), "the hub material bakes into a bank for a PCM target");
    if (baked.ok()) {
      PsxRealizeOptions opts;
      opts.sourceDriverId = "gc";
      opts.targetDriverId = "it";
      const PsxRealizeResult realized = realizePsxSequence(base, opts);
      check(realized.ok, "the hub realizes for the IT target");
      akseq::codec::it::ExportReport report;
      auto module = akseq::codec::it::moduleFromSong(realized.sequence, baked.value.bank, nullptr, nullptr, {},
                                                     &report);
      check(module.ok(), "the hub-backed bank exports to a module");
      if (module.ok()) {
        // THE MELODIC INSTRUMENT'S KEY MAP NAMES THREE DIFFERENT SAMPLES: the hub states regions 0-47/48-71/72-127.
        const akseq::codec::it::Module& built = module.value;
        bool threeZones = false;
        int kitDistinctNotes = 0;
        for (const akseq::codec::it::Instrument& instrument : built.instruments) {
          const auto& keys = instrument.keyboardSample;
          // THE KEYBOARD TABLE IS INDEXED BY IT NOTE (model key - 12): model 30/60/100 -> IT 18/48/88.
            if (keys[18] >= 0 && keys[48] >= 0 && keys[88] >= 0 && keys[18] != keys[48] && keys[48] != keys[88] &&
                keys[18] != keys[88]) {
              threeZones = true;
            }
        }
        check(threeZones, "the module carries the hub's three melodic key regions as three different samples");

        // THE KIT'S NOTES KEEP THEIR KEYS: 36, 38, 42 -> three DIFFERENT notes (the old behaviour wrote one pitch).
        // AND EVERY NOTE USES ITS GROUPED INSTRUMENT (not 1:1 fallback copies), resolving to the right sample and
        // pinned drum unity note (IT 48 for model key 60).
        std::vector<int> kitNotes;
        std::vector<int> meloResolvedSamples;
        std::vector<int> kitResolvedSamples;
        bool allDrumPinnedTo48 = true;
        bool anyFallbackInst = false;
        for (const akseq::codec::it::Instrument& inst : built.instruments) {
          if (inst.name.rfind("Articulation ", 0) == 0) anyFallbackInst = true;
        }
        for (const akseq::codec::it::Pattern& pattern : built.patterns) {
          for (const akseq::codec::it::Row& row : pattern.rowsData) {
            for (const akseq::codec::it::Cell& cell : row.cells) {
              if (cell.note >= 0 && cell.note < 120 && cell.instrument > 0 &&
                  static_cast<std::size_t>(cell.instrument) <= built.instruments.size()) {
                const auto& inst = built.instruments[static_cast<std::size_t>(cell.instrument - 1)];
                const int smp = inst.keyboardSample[static_cast<std::size_t>(cell.note)];
                if (inst.name == "MultiPiano") {
                  meloResolvedSamples.push_back(smp);
                } else if (inst.name == "Kit") {
                  kitNotes.push_back(cell.note);
                  kitResolvedSamples.push_back(smp);
                  if (inst.keyboardNote[static_cast<std::size_t>(cell.note)] != 48) {
                    allDrumPinnedTo48 = false;
                  }
                }
              }
            }
          }
        }
        std::sort(kitNotes.begin(), kitNotes.end());
        kitNotes.erase(std::unique(kitNotes.begin(), kitNotes.end()), kitNotes.end());
        kitDistinctNotes = static_cast<int>(kitNotes.size());
        std::sort(meloResolvedSamples.begin(), meloResolvedSamples.end());
        meloResolvedSamples.erase(std::unique(meloResolvedSamples.begin(), meloResolvedSamples.end()),
                                  meloResolvedSamples.end());
        std::sort(kitResolvedSamples.begin(), kitResolvedSamples.end());
        kitResolvedSamples.erase(std::unique(kitResolvedSamples.begin(), kitResolvedSamples.end()),
                                 kitResolvedSamples.end());
        check(!anyFallbackInst, "hub export creates zero 1:1 Articulation fallback instruments");
        check(meloResolvedSamples.size() == 3,
              "all melodic pattern notes resolve through MultiPiano to 3 distinct samples");
        check(kitDistinctNotes >= 3 && kitResolvedSamples.size() == 3,
              "the kit's pieces are written at their own keys and resolve to 3 distinct samples");
        check(allDrumPinnedTo48, "all kit notes keep keyboardNote pinned to IT 48 (untransposed)");
      }
    }
  }

  std::printf("multisample_bake checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
