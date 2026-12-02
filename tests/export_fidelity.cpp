// THE EXPORT-FIDELITY GATE (docs/229's defect class, docs/230).
//
// WHAT THIS FILE IS FOR. Three separate user reports on the Impulse Tracker export turned out to be the same
// defect wearing three costumes: the WRITER decided something the SOURCE had already decided —
//
//   * it invented note cuts from a release-rate byte whose meaning is driver-specific;
//   * it ignored the bank's declared key-region grouping and wrote one sample across the keyboard;
//   * it wrote the bank's envelope where the sequence or the hub had stated another.
//
// Each of those is a question about a ROUND TRIP, not about a writer's internals, so this gate asks it that way:
// take a song whose every fact is known, export it, read the bytes back with the project's own importer, and
// compare the result against the source. A writer that substitutes its own decision fails here instead of in a
// user's DAW.
//
// The gate is deliberately fixture-free (a synthetic bank and a synthetic hub), so it runs everywhere and its
// failures are always a law changing rather than a file moving.
#include "akseq/codec/gc/gc_bake_to_psx.h"
#include "akseq/codec/it/it_import.h"
#include "akseq/codec/it/it_module.h"
#include "akseq/codec/it/it_write.h"
#include "akseq/export/hub_export.h"
#include "akseq/hub/hub_score.h"
#include "akseq/hub/psx_realize.h"
#include "akseq/play/gc_material.h"
#include "akseq/midi/midi_io.h"
#include "akseq/play/akao_bank.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& what) {
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", what.c_str());
}

void checkEq(long long got, long long want, const std::string& what) {
  if (got == want) return;
  ++failures;
  std::printf("FAIL: %s (got %lld, expected %lld)\n", what.c_str(), got, want);
}

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::codec::akao::Sequence;
using akseq::codec::akao::SourceDriver;
using akseq::codec::akao::Track;

Event makeNote(std::int32_t tick, int key, std::int32_t duration, std::uint32_t offset) {
  Event event;
  event.category = Category::Note;
  event.opcode = static_cast<std::uint8_t>(key % 12);
  event.tick = tick;
  event.key = key;
  event.duration = duration;
  event.deltaTime = duration;
  event.offset = offset;
  return event;
}

Event makeControl(std::int32_t tick, std::uint8_t opcode, Category category, const char* mnemonic,
                  std::uint8_t operand, std::uint32_t offset) {
  Event event;
  event.category = category;
  event.opcode = opcode;
  event.mnemonic = mnemonic;
  event.tick = tick;
  event.operand = operand;
  event.raw[0] = operand;
  event.offset = offset;
  return event;
}

Event makeEnd(std::int32_t tick, std::uint32_t offset) {
  Event event;
  event.category = Category::End;
  event.opcode = 0xA0;
  event.tick = tick;
  event.offset = offset;
  return event;
}

// ONE ARTICULATION whose sample is two synthesized PSX ADPCM blocks (block 1 flagged END|REPEAT), so a sample
// exists with a real loop and the module needs no fixture file.
akseq::play::AkaoBank makeBank() {
  akseq::play::AkaoBank bank;
  bank.spuDest = 0x1000;
  bank.sampleSize = 32;
  bank.samples.assign(32, 0);
  for (std::size_t i = 2; i < 16; ++i) bank.samples[i] = 0x11;
  bank.samples[16] = 0x00;
  bank.samples[17] = 0x03;  // END | REPEAT
  for (std::size_t i = 18; i < 32; ++i) bank.samples[i] = 0x11;
  akseq::play::AkaoArticulation articulation;
  articulation.spuStart = 0x1000;
  articulation.spuLoop = 0x1010;
  articulation.unityKey = 72;
  articulation.storedRateHz = 44100;
  // A HOLD-AT-FULL row: a sustain point exists, so a `===` is the faithful end (this is the shape whose notes the
  // writer used to cut).
  articulation.adsr.attackShift = 0;
  articulation.adsr.attackStep = 3;
  articulation.adsr.sustainLevel = 15;
  articulation.adsr.sustainShift = 31;
  articulation.adsr.sustainStep = 3;
  articulation.adsr.releaseShift = 4;
  bank.articulations.push_back(articulation);
  return bank;
}

// A song with every fact the gate needs: a long note on the hold-at-full row, a second note under a TRACK ADSR
// OVERRIDE (sustain level 4, release 20 — nothing the row says), and a third note under a short gate.
Sequence makeSong() {
  Sequence sequence;
  sequence.ppqn = 24;
  sequence.driver = SourceDriver::Akao;
  sequence.trackBits = 0x1;
  sequence.id = 1;
  sequence.noteCount = 2;
  Track track;
  track.endTick = 192;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeNote(0, 72, 96, 1));            // the row's envelope, 4 rows long
  track.events.push_back(makeControl(96, 0xAF, Category::Control, "AdsrSustainLevel", 4, 2));
  track.events.push_back(makeControl(96, 0xB2, Category::Control, "AdsrReleaseRate", 20, 3));
  track.events.push_back(makeNote(96, 74, 96, 4));            // under the sequence's own register
  track.events.push_back(makeEnd(192, 5));
  sequence.tracks.push_back(std::move(track));
  return sequence;
}

// ---- the IT half ---------------------------------------------------------------------------------
void testItRoundTripKeepsTheSourceFacts() {
  const Sequence song = makeSong();
  const akseq::play::AkaoBank bank = makeBank();
  akseq::codec::it::ExportReport report;
  auto bytes = akseq::codec::it::exportItFile(song, bank, nullptr, nullptr, {}, &report);
  check(bytes.ok(), "the gate's song exports to a module: " + bytes.error.detail);
  if (!bytes.ok()) return;
  checkEq(report.noteCells, 2, "every source note reaches the module");
  checkEq(report.sourceCutNotes, 0, "the writer invents no note cut (the source stated none)");
  checkEq(report.trackEnvelopeVariants, 1,
          "the sequence's own ADSR register is found once (one throw of the override, one copy)");
  checkEq(report.trackEnvelopeNotes, 1, "exactly one note sounds under that register");

  auto module = akseq::codec::it::readItFile(bytes.value);
  check(module.ok(), "the module parses back: " + module.error.detail);
  if (!module.ok()) return;
  checkEq(static_cast<long long>(module.value.diagnostics.size()), 0,
          "the module re-reads with no structural diagnostic");
  akseq::codec::it::ItImportOptions options;
  auto imported = akseq::codec::it::importIt(module.value, options);
  check(imported.ok(), "the module imports back: " + imported.error.detail);
  if (!imported.ok()) return;
  const Sequence& back = imported.value.sequence;

  // THE NOTES COME BACK AT THEIR OWN TICKS. The model's tick base is IT's 24 per beat, the same as the gate
  // song's, so an exact comparison is the right one.
  std::vector<std::int32_t> noteEnds;
  for (const Track& track : song.tracks) {
    for (std::size_t i = 0; i < track.events.size(); ++i) {
      if (track.events[i].category != Category::Note) continue;
      noteEnds.push_back(track.events[i].tick +
                         akseq::codec::akao::audibleTicksOfNote(track.events, i));
    }
  }
  std::vector<std::int32_t> ticks;
  std::vector<int> keys;
  std::vector<std::int32_t> durations;
  int endRowCutMarkers = 0;
  for (const Track& track : back.tracks) {
    for (const Event& event : track.events) {
      if (event.category == Category::Note && event.key >= 0) {
        ticks.push_back(event.tick);
        keys.push_back(event.key);
        durations.push_back(event.duration);
        continue;
      }
      // A RAW SCAN FOR THE CUT OPCODE IS NOT A CUT COUNT. `it_import` bakes every instrument's envelope as a
      // 0xAD..0xBF block at its program change, and a hold-at-full row's release field is small, so a 0xB2 <= 1
      // appears in a perfectly faithful round trip. What a cut would actually do is TRUNCATE THE NOTE, so the
      // durations below are the assertion; this counter only names an end-row marker if one ever appears.
      if (event.category == Category::Control && event.opcode == 0xB2 && event.raw[0] <= 1) {
        // ... but only a marker AT A NOTE'S END is one: the envelope block sits at the program change.
        bool atANoteEnd = false;
        for (const std::int32_t end : noteEnds) {
          if (std::abs(event.tick - end) <= 2) atANoteEnd = true;
        }
        if (atANoteEnd && event.tick > 0) {
          ++endRowCutMarkers;
          std::printf("  cut marker at tick %d (opcode 0xB2 operand %d)\n", event.tick,
                      static_cast<int>(event.raw[0]));
        }
      }
    }
  }
  checkEq(static_cast<long long>(ticks.size()), 2, "both source notes survive the round trip");
  checkEq(endRowCutMarkers, 0, "no end-row cut marker comes back (the source stated none)");
  if (ticks.size() == 2) {
    checkEq(ticks[0], 0, "note 1 starts at tick 0");
    checkEq(ticks[1], 96, "note 2 starts at tick 96");
    checkEq(keys[0], 72, "note 1 keeps its key");
    checkEq(keys[1], 74, "note 2 keeps its key");
    // A CUT WOULD SHORTEN THESE; a release keeps them. Two model ticks of the driver's own note gap are allowed.
    check(std::abs(durations[0] - 96) <= 2, "note 1 keeps its length (a cut would truncate it)");
    check(std::abs(durations[1] - 96) <= 2, "note 2 keeps its length (a cut would truncate it)");
  }
  // THE TRACK'S REGISTER SURVIVES AS AN INSTRUMENT COPY, which is the only spelling a tracker has for "this
  // instrument sounds two different envelopes in one song".
  check(report.trackEnvelopeVariants >= 1, "the export made a copy for the track's own envelope");
  check(imported.value.bank.articulationCount() >= 1, "the round trip carries its sample bank");
}

// ---- the key-region half -------------------------------------------------------------------------
// A KEY-SPLIT INSTRUMENT MUST STAY SPLIT. This is the SMRPG/Twilight Princess defect in its smallest form: the
// bank declares one instrument whose two regions name two different samples, and a writer that ignores that
// grouping writes one sample across the whole keyboard, so every key past the split plays the wrong wave
// transposed. The assertion is on the re-imported module's key map, not on a report count.
void testKeySplitInstrumentSurvivesTheRoundTrip() {
  Sequence song;
  song.ppqn = 24;
  song.driver = SourceDriver::Akao;
  song.trackBits = 0x1;
  song.id = 2;
  song.noteCount = 2;
  Track track;
  track.endTick = 96;
  track.reachedEnd = true;
  track.events.push_back(makeControl(0, 0xA1, Category::Control, "ProgramChange", 0, 0));
  track.events.push_back(makeNote(0, 40, 48, 1));   // model key 40: the LOW region
  track.events.push_back(makeNote(48, 100, 48, 2));  // model key 100: the HIGH region
  track.events.push_back(makeEnd(96, 3));
  song.tracks.push_back(std::move(track));

  // TWO ARTICULATIONS, the second one block later in the same sample section.
  akseq::play::AkaoBank bank = makeBank();
  bank.samples.insert(bank.samples.end(), bank.samples.begin(), bank.samples.end());
  bank.sampleSize = static_cast<std::uint32_t>(bank.samples.size());
  akseq::play::AkaoArticulation high = bank.articulations.front();
  high.spuStart = 0x1020;
  high.spuLoop = 0x1030;
  bank.articulations.push_back(high);
  // THE BANK'S OWN GROUPING: one instrument, two key regions (the shape every grouped family publishes).
  akseq::config::BankInstrumentLayout layout;
  layout.name = "split instrument";
  akseq::config::BankRegionLayout low;
  low.articulation = 0;
  low.keyLow = 0;
  low.keyHigh = 63;
  akseq::config::BankRegionLayout upper;
  upper.articulation = 1;
  upper.keyLow = 64;
  upper.keyHigh = 127;
  layout.regions.push_back(low);
  layout.regions.push_back(upper);
  bank.instrumentLayout.push_back(layout);

  akseq::codec::it::ExportReport report;
  auto bytes = akseq::codec::it::exportItFile(song, bank, nullptr, nullptr, {}, &report);
  check(bytes.ok(), "the key-split song exports: " + bytes.error.detail);
  if (!bytes.ok()) return;
  auto module = akseq::codec::it::readItFile(bytes.value);
  check(module.ok(), "the key-split module parses back: " + module.error.detail);
  if (!module.ok()) return;
  checkEq(static_cast<long long>(module.value.samples.size()), 2, "both region samples are written");
  // ONE written instrument (the grouping entry), its keyboard map naming both samples.
  int instrumentsWithTwoSamples = 0;
  for (const akseq::codec::it::Instrument& instrument : module.value.instruments) {
    if (!instrument.present) continue;
    std::set<int> samples;
    for (int key = 0; key < 120; ++key) {
      const int sample = instrument.keyboardSample[static_cast<std::size_t>(key)];
      if (sample > 0) samples.insert(sample);
    }
    if (samples.size() == 2) ++instrumentsWithTwoSamples;
  }
  checkEq(instrumentsWithTwoSamples, 1,
          "one instrument carries BOTH region samples across the keyboard (not one sample everywhere)");
}

// ---- the MIDI half -------------------------------------------------------------------------------
akseq::hub::HubScore makeHub() {
  akseq::hub::HubScore hub;
  hub.timing.ticksPerQuarter = 48;
  hub.timing.lengthTicks = 960;
  hub.timing.tempoMap.push_back({0, 120.0});

  akseq::hub::HubSample sample;
  sample.id = "gate:smp:0";
  sample.name = "gate sample";
  sample.encoding = "psx_adpcm";
  sample.sampleRate = 44100;
  sample.rootKey = 72;
  hub.samples.push_back(sample);

  akseq::hub::HubInstrument instrument;
  instrument.id = "gate:ins:0";
  instrument.name = "gate instrument";
  akseq::hub::HubRegion region;
  region.lowKey = 0;
  region.highKey = 127;
  region.sample = "gate:smp:0";
  instrument.regions.push_back(region);
  hub.instruments.push_back(instrument);

  akseq::hub::HubTrack track;
  track.id = 0;
  track.endTick = 960;
  akseq::hub::HubProgramChange change;
  change.tick = 0;
  change.program = 0;
  change.instrumentId = "gate:ins:0";
  track.programs.push_back(change);
  // THREE NOTES with known pitch/duration, so a dropped or re-pitched note is visible.
  const double pitches[3] = {60.0, 64.0, 67.0};
  const std::int32_t starts[3] = {0, 240, 480};
  for (int i = 0; i < 3; ++i) {
    akseq::hub::HubNote note;
    note.startTick = starts[i];
    note.durationTicks = 240;
    note.pitch = pitches[i];
    note.velocity = 0.75;
    note.slurred = false;
    track.notes.push_back(note);
  }
  // A DIVE WIDER THAN THE OPTION'S 12 SEMITONES: the plan must widen the wheel range rather than clip it.
  akseq::hub::HubPitchSlide dive;
  dive.tick = 240;
  dive.durationTicks = 120;
  dive.endPitch = 64.0 + 19.0;
  track.slides.push_back(dive);
  hub.tracks.push_back(track);
  return hub;
}

// ---- the hub half: the CENTRAL FORMAT's own path to IT ---------------------------------------------
// AGENTS.md section 16: the export reads the hub, and this gate exercises exactly that route - hub score + hub
// material -> `bakeHubMaterialToAkaoBank` -> realize -> `exportItFile` -> re-import - so a note, a pitch or a
// duration that the hub states and the module loses fails HERE, without a UI binary or a fixture.
void testHubMaterialToItKeepsNotesKeysAndLengths() {
  const akseq::hub::HubScore hub = makeHub();

  akseq::play::GcNativeMaterial material;
  akseq::play::GcNativeSample native;
  native.id = "gate:smp:0";
  native.sampleRate = 32000;
  native.rootKey = 72;
  constexpr double kPi = 3.14159265358979323846;
  native.pcm.resize(1600);
  for (std::size_t i = 0; i < native.pcm.size(); ++i) {
    native.pcm[i] = static_cast<std::int16_t>(
        16000.0 * std::sin(2.0 * kPi * 220.0 * static_cast<double>(i) / 32000.0));
  }
  material.samples.push_back(std::move(native));

  auto baked = akseq::codec::gc::bakeHubMaterialToAkaoBank(hub, material);
  check(baked.ok(), "the gate hub bakes into a bank: " + baked.error.detail);
  if (!baked.ok()) return;

  akseq::hub::PsxRealizeOptions realizeOptions;
  realizeOptions.sourceDriverId = "gc";
  realizeOptions.targetDriverId = "it";
  const akseq::hub::PsxRealizeResult realized = akseq::hub::realizePsxSequence(hub, realizeOptions);
  check(realized.ok, "the gate hub realizes for the IT target");
  if (!realized.ok) return;

  akseq::codec::it::ExportReport report;
  auto bytes = akseq::codec::it::exportItFile(realized.sequence, baked.value.bank, nullptr, nullptr, {}, &report,
                                              &hub);
  check(bytes.ok(), "the hub's own bank exports to a module: " + bytes.error.detail);
  if (!bytes.ok()) return;
  auto module = akseq::codec::it::readItFile(bytes.value);
  check(module.ok(), "the module parses back: " + module.error.detail);
  if (!module.ok()) return;
  akseq::codec::it::ItImportOptions importOptions;
  auto imported = akseq::codec::it::importIt(module.value, importOptions);
  check(imported.ok(), "the module imports back: " + imported.error.detail);
  if (!imported.ok()) return;

  // THE THREE NOTES THE HUB STATES COME BACK: same keys, same order, non-zero length.
  std::vector<int> keys;
  std::vector<std::int32_t> lengths;
  for (const Track& track : imported.value.sequence.tracks) {
    for (const Event& event : track.events) {
      if (event.category != Category::Note || event.key < 0) continue;
      keys.push_back(event.key);
      lengths.push_back(event.duration);
    }
  }
  checkEq(static_cast<long long>(keys.size()), 3LL, "every hub note reaches the module and comes back");
  if (keys.size() == 3) {
    checkEq(keys[0], 60, "the hub's first pitch survives");
    checkEq(keys[1], 64, "the hub's second pitch survives");
    checkEq(keys[2], 67, "the hub's third pitch survives");
    bool allPositive = true;
    for (const std::int32_t length : lengths) {
      if (length <= 0) allPositive = false;
    }
    check(allPositive, "every note comes back with a real length");
  }
  check(imported.value.bank.articulationCount() >= 1, "the hub-backed module carries its sample bank");

  // NOTE: the hub bake's native PCM rows (`AkaoBank::sourcePcm`) were REMOVED on 2026-12-01 after they corrupted the
  // IT driver's playback: the rows carry `sampleRate`/`rootKey` from the PSX bake, and the software mixer prefers them,
  // so every GC sample played at the wrong rate. A PCM target gets the PSX decode until a rate/root law for those rows
  // is derived and measured (docs/233 §233.18).
  //
  // THE HUB'S VELOCITY REACHES THE MODULE (AGENTS.md section 16.2). `makeHub` states 0.75 on every note; before this
  // the realized model carried no velocity, `request.velocities` is null on the hub route, and the module's notes
  // played at the instrument's default - a source fact the writer dropped. 0.75 * 64 = 48 in IT's volume column.
  int volumeCells = 0;
  for (const akseq::codec::it::Pattern& pattern : module.value.patterns) {
    for (const akseq::codec::it::Row& row : pattern.rowsData) {
      for (const akseq::codec::it::Cell& cell : row.cells) {
        if (cell.volume >= 0) ++volumeCells;
      }
    }
  }
  checkEq(volumeCells, 3, "every hub note carries its velocity in the volume column");
}

void testMidiRoundTripKeepsNotesAndWidensTheWheel() {
  const akseq::hub::HubScore hub = makeHub();
  akseq::exporter::MidiSf2ExportOptions options;
  akseq::exporter::HubExportPlan plan;
  std::string error;
  check(akseq::exporter::buildHubExportPlan(hub, options, &plan, &error),
        "the gate hub plans: " + error);
  check(plan.pitchBendRangeSemitones >= 19.0,
        "the plan's bend range covers the song's own 19-semitone dive (got " +
            std::to_string(plan.pitchBendRangeSemitones) + ")");

  const std::string midiPath = "export_fidelity_gate.mid";
  std::vector<std::string> report;
  check(akseq::exporter::exportMidiFromHub(midiPath, hub, plan, options, &report, &error),
        "the gate's MIDI writes: " + error);
  bool clamped = false;
  for (const std::string& line : report) {
    if (line.find("clamped by the wheel's range") == std::string::npos) continue;
    const std::size_t at = line.find("clamped by the wheel's range");
    const std::size_t comma = line.rfind(", ", at);
    if (comma != std::string::npos) clamped = std::atoi(line.c_str() + comma + 2) != 0;
  }
  check(!clamped, "no slide is clamped once the plan widened the range");

  // THE ROUND TRIP: read the file back with the project's own importer and compare against the hub.
  akseq::config::InstrumentModel model;
  akseq::config::Sample sample;
  sample.id = 0;
  sample.name = "gate sample";
  model.samples.push_back(sample);
  akseq::config::Instrument instrument;
  instrument.program = 0;
  instrument.name = "gate instrument";
  instrument.samples.push_back(0);
  akseq::config::InstrumentRegion region;
  region.lowKey = 0;
  region.highKey = 131;
  region.sample = 0;
  instrument.regions.push_back(region);
  model.instruments.push_back(instrument);

  Sequence back;
  check(akseq::midi::importMidi(midiPath, back, model, &error), "the gate's MIDI re-imports: " + error);
  int notes = 0;
  std::set<int> keys;
  for (const Track& track : back.tracks) {
    for (const Event& event : track.events) {
      if (event.category != Category::Note || event.key < 0) continue;
      ++notes;
      keys.insert(event.key);
    }
  }
  checkEq(notes, 3, "all three hub notes reach the MIDI file and come back");
  for (const double pitch : {60.0, 64.0, 67.0}) {
    bool found = false;
    for (const int key : keys) {
      if (std::abs(static_cast<double>(key) - pitch) < 0.51) found = true;
    }
    check(found, "the pitch " + std::to_string(static_cast<int>(pitch)) + " survives the round trip");
  }
  std::remove(midiPath.c_str());
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::printf("export fidelity gate\n");
  testItRoundTripKeepsTheSourceFacts();
  testKeySplitInstrumentSurvivesTheRoundTrip();
  testHubMaterialToItKeepsNotesKeysAndLengths();
  testMidiRoundTripKeepsNotesAndWidensTheWheel();
  std::printf("export fidelity: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}

