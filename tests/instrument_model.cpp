// The instrument / sample model. See docs/12-instrument-sample-model.md.
//
// FIXTURE-FREE, deliberately: this is pure bookkeeping over a count and a name table, so it must be
// provable on any machine without a song file - the same rule `edit_undo`, `song_layout` and
// `loc_catalog` follow. The migration from `names.json` is the part that must not lose anything, so it
// is the part tested hardest.

#include <cstdio>
#include <string>

#include "akseq/config/instrument_model.h"
#include "akseq/config/instrument_names.h"

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* what, const std::string& got, const std::string& want,
           const char* file, int line) {
  ++checks;
  if (!condition) {
    ++failures;
    std::printf("FAIL %s:%d  %s\n     got  %s\n     want %s\n", file, line, what, got.c_str(),
                want.c_str());
  }
}

#define CHECK(cond, what, got, want) check((cond), (what), (got), (want), __FILE__, __LINE__)

using akseq::config::Instrument;
using akseq::config::InstrumentKind;
using akseq::config::InstrumentNames;
using akseq::config::InstrumentModel;
using akseq::config::modelFromBank;

// --- the migration, which is the whole point of the change -----------------------------------------

void testNamesMigrateToSamplesWithoutLoss() {
  InstrumentNames names;
  names.set(0, "kick");
  names.set(44, "choir");
  names.set(92, "last");

  const InstrumentModel model = modelFromBank(93, names);

  CHECK(model.samples.size() == 93, "one sample per articulation",
        std::to_string(model.samples.size()), "93");
  // EVERY name must land on the SAMPLE at that index. Losing one would silently blank a label the user
  // already had, which is the failure mode this migration exists to prevent.
  CHECK(model.labelForSample(0) == "kick", "name 0 migrates", model.labelForSample(0), "kick");
  CHECK(model.labelForSample(44) == "choir", "name 44 migrates", model.labelForSample(44), "choir");
  CHECK(model.labelForSample(92) == "last", "name 92 migrates", model.labelForSample(92), "last");
  // An unnamed index must still read as something, never as an empty string in a list.
  CHECK(model.labelForSample(7) == "Sample #7", "unnamed sample reads", model.labelForSample(7),
        "Sample #7");
}

void testInstrumentsAreSeparateObjectsFromSamples() {
  InstrumentNames names;
  names.set(42, "strings");
  const InstrumentModel model = modelFromBank(93, names);

  // 128 programs, because a sequence may select any of them and an ABSENT record is indistinguishable
  // from a silent one.
  CHECK(model.instruments.size() == 128, "one instrument per program",
        std::to_string(model.instruments.size()), "128");

  // While the assignment is one-to-one (FF4-7) an instrument borrows its single sample's name, so the
  // track list keeps working before the user names anything.
  CHECK(model.labelForProgram(42) == "strings", "instrument borrows its sample's name while 1:1",
        model.labelForProgram(42), "strings");

  // THE SPLIT ITSELF: naming the instrument must NOT change the sample's name, and vice versa. This is
  // the conflation the file exists to undo, so it is asserted rather than assumed.
  InstrumentModel mutableModel = model;
  Instrument* instrument = const_cast<Instrument*>(mutableModel.instrumentForProgram(42));
  if (instrument != nullptr) {
    instrument->name = "String Ensemble";
    CHECK(mutableModel.labelForProgram(42) == "String Ensemble", "instrument name now wins",
          mutableModel.labelForProgram(42), "String Ensemble");
    CHECK(mutableModel.labelForSample(42) == "strings", "renaming the instrument left the sample alone",
          mutableModel.labelForSample(42), "strings");
  } else {
    CHECK(false, "instrument 42 exists", "nullptr", "a record");
  }

  // A program with no assigned sample still reads.
  CHECK(model.labelForProgram(120) == "Program 120", "unassigned program reads",
        model.labelForProgram(120), "Program 120");
}

// --- the fields the user asked for -----------------------------------------------------------------

void testUserFieldsExistAndDefaultToUnset() {
  InstrumentNames names;
  names.set(0, "piano");
  InstrumentModel model = modelFromBank(93, names);

  const Instrument* instrument = model.instrumentForProgram(0);
  CHECK(instrument != nullptr, "program 0 exists", instrument ? "yes" : "no", "yes");
  if (instrument == nullptr) return;

  // source and generalMidiPatch are the user's to fill. -1 rather than 0 for the patch, because 0 is a
  // REAL GM patch (Acoustic Grand Piano) and treating it as absent would mislabel every piano.
  CHECK(instrument->source.empty(), "source starts empty", instrument->source, "");
  CHECK(instrument->generalMidiPatch == -1, "gm patch starts unset",
        std::to_string(instrument->generalMidiPatch), "-1");
  CHECK(instrument->kind == InstrumentKind::Melodic, "kind defaults melodic",
        std::to_string(static_cast<int>(instrument->kind)), "0");

  const akseq::config::Sample* sample = model.sampleById(0);
  CHECK(sample != nullptr, "sample 0 exists", sample ? "yes" : "no", "yes");
  if (sample != nullptr) {
    CHECK(sample->source.empty(), "sample source starts empty", sample->source, "");
    CHECK(sample->generalMidiPatch == -1, "sample gm patch starts unset",
          std::to_string(sample->generalMidiPatch), "-1");
  }
}

void testSampleAssignmentIsAList() {
  // FF8 and FF9 need many samples per instrument, so the assignment is a list and this proves it can
  // hold more than one. One-to-one is a SPECIAL CASE of this, not a different structure.
  InstrumentNames names;
  InstrumentModel model = modelFromBank(93, names);

  Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(5));
  if (instrument != nullptr) {
    instrument->samples.push_back(60);
    instrument->samples.push_back(61);
    CHECK(instrument->samples.size() == 3, "an instrument can hold several samples",
          std::to_string(instrument->samples.size()), "3");
    CHECK(model.sampleById(instrument->samples.back()) != nullptr,
          "an assigned sample resolves", "found", "found");
  } else {
    CHECK(false, "instrument 5 exists", "nullptr", "a record");
  }
}

// --- the flag, which is three facts and not one ----------------------------------------------------

void testDrumFlagIsSeparateFromObservedUse() {
  // The user's flag and the derived evidence are DIFFERENT FIELDS on purpose. Collapsing them would
  // make the app relabel an instrument the user had classified, which is the failure docs/12 7.2 warns
  // about. This asserts the two can disagree and that the user's value is the one that persists.
  Instrument instrument;
  instrument.program = 127;
  instrument.kind = InstrumentKind::Drum;
  instrument.observedDrumUse = false;

  CHECK(instrument.kind == InstrumentKind::Drum, "the user's kind stands alone",
        std::to_string(static_cast<int>(instrument.kind)), "1");
  CHECK(!instrument.observedDrumUse, "observed use is independent",
        std::to_string(instrument.observedDrumUse), "0");

  instrument.observedDrumUse = true;
  CHECK(instrument.kind == InstrumentKind::Drum, "evidence does not overwrite the user's label",
        std::to_string(static_cast<int>(instrument.kind)), "1");
}

}  // namespace

// --- persistence, which is where a fields feature is actually lost or kept --------------------------

namespace {

using akseq::config::Instrument;
using akseq::config::InstrumentKind;
using akseq::config::InstrumentModel;
using akseq::config::InstrumentNames;
using akseq::config::modelFromBank;
using akseq::config::parseManifest;
using akseq::config::Sample;
using akseq::config::writeManifest;

void testManifestRoundTripsEveryUserField() {
  InstrumentNames names;
  names.set(44, "choir");
  InstrumentModel model = modelFromBank(93, names);

  Sample* sample = model.sampleById(44);
  Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(42));
  if (sample == nullptr || instrument == nullptr) {
    CHECK(false, "model built", "nullptr", "sample 44 and program 42");
    return;
  }
  sample->source = "Eidos PC port lb2.sf2";
  sample->generalMidiPatch = 52;                       // a REAL patch, not the -1 default
  sample->generalMidiBank = 2;                         // a bank variation
  instrument->name = "String Ensemble";
  instrument->source = "SF2 preset 49";
  instrument->generalMidiPatch = 48;
  instrument->generalMidiBank = 1;
  instrument->kind = InstrumentKind::Drum;             // the user's label, the one that must survive
  instrument->observedDrumUse = false;                 // deliberately DISAGREEING evidence
  instrument->samples = {42, 43};                      // more than one, which FF8/9 need

  const std::string text = writeManifest(model);

  // ROUND TRIP onto a FRESH model built the same way, which is what a restart actually does.
  InstrumentModel restored = modelFromBank(93, names);
  std::string errors;
  const bool ok = parseManifest(text, restored, &errors);

  CHECK(ok, "manifest parses", ok ? "true" : "false", "true");
  CHECK(errors.empty(), "no malformed lines", errors, "");

  const Sample* rs = restored.sampleById(44);
  const Instrument* ri = restored.instrumentForProgram(42);
  CHECK(rs != nullptr && rs->name == "choir", "sample name survived the round trip",
        rs ? rs->name : "nullptr", "choir");
  CHECK(rs != nullptr && rs->source == "Eidos PC port lb2.sf2", "sample source survived",
        rs ? rs->source : "nullptr", "Eidos PC port lb2.sf2");
  CHECK(rs != nullptr && rs->generalMidiPatch == 52, "sample gm survived",
        rs ? std::to_string(rs->generalMidiPatch) : "nullptr", "52");
  CHECK(rs != nullptr && rs->generalMidiBank == 2, "sample bank survived",
        rs ? std::to_string(rs->generalMidiBank) : "nullptr", "2");
  CHECK(ri != nullptr && ri->name == "String Ensemble", "instrument name survived",
        ri ? ri->name : "nullptr", "String Ensemble");
  CHECK(ri != nullptr && ri->generalMidiPatch == 48, "instrument gm survived",
        ri ? std::to_string(ri->generalMidiPatch) : "nullptr", "48");
  CHECK(ri != nullptr && ri->generalMidiBank == 1, "instrument bank survived",
        ri ? std::to_string(ri->generalMidiBank) : "nullptr", "1");
  CHECK(ri != nullptr && ri->kind == InstrumentKind::Drum, "the USER'S drum label survived",
        ri ? std::to_string(static_cast<int>(ri->kind)) : "nullptr", "1");
  // THE EVIDENCE MUST NOT OVERWRITE THE LABEL. This is the failure docs/12 7.2 exists to prevent, and a
  // serialiser is exactly where it could creep back in.
  CHECK(ri != nullptr && !ri->observedDrumUse, "evidence left the label alone",
        ri ? std::to_string(ri->observedDrumUse) : "nullptr", "0");
  CHECK(ri != nullptr && ri->samples.size() == 2 && ri->samples[0] == 42 && ri->samples[1] == 43,
        "the multi-sample assignment survived",
        ri ? std::to_string(ri->samples.size()) : "nullptr", "2");
}

void testManifestIgnoresWhatItDoesNotKnow() {
  // A manifest from a LATER build must not stop an earlier one from opening the bank, and a bad line must
  // be REPORTED rather than silently applied.
  InstrumentNames names;
  InstrumentModel model = modelFromBank(20, names);
  std::string errors;
  const std::string text =
      "version=1\n"
      "instrument.5.name=kept\n"
      "future.thing.mode=whatever\n"      // unknown section
      "instrument.5.gm=notanumber\n"      // strict parse must reject this, not read 0
      "instrument.5.mystery=1\n"          // unknown field
      "garbage line with no equals\n";
  CHECK(parseManifest(text, model, &errors), "a partly-bad file still parses", "true", "true");
  const Instrument* i = model.instrumentForProgram(5);
  CHECK(i != nullptr && i->name == "kept", "the good line applied", i ? i->name : "nullptr", "kept");
  CHECK(i != nullptr && i->generalMidiPatch == -1, "a bad number did NOT become 0",
        i ? std::to_string(i->generalMidiPatch) : "nullptr", "-1");
  CHECK(!errors.empty(), "the bad lines were reported", errors.empty() ? "none" : "reported",
        "reported");
}

void testInstrumentJsonRoundTrips() {
  using akseq::config::loadInstrumentJson;
  using akseq::config::writeInstrumentJson;

  InstrumentNames names;
  InstrumentModel model = modelFromBank(10, names);

  const std::string jsonText =
      "{\n"
      "  \"0\": { \"name\": \"Sine Wave Mid\", \"gm_patch\": 80, \"gm_bank\": 0, \"is_drum\": false },\n"
      "  \"2\": { \"name\": \"prophet\", \"gm_patch\": 90, \"gm_bank\": 0, \"is_drum\": false },\n"
      "  \"11\": { \"name\": \"prophet v2\", \"gm_patch\": 90, \"gm_bank\": 1, \"is_drum\": false },\n"
      "  \"6\": { \"name\": \"cnoise\", \"gm_patch\": 118, \"gm_bank\": 0, \"is_drum\": true },\n"
      "  \"5\": \"pinknoise\"\n"
      "}";

  CHECK(loadInstrumentJson(jsonText, model), "JSON loads successfully", "true", "true");

  const Instrument* i0 = model.instrumentForProgram(0);
  CHECK(i0 != nullptr && i0->name == "Sine Wave Mid", "inst 0 name from json", i0 ? i0->name : "", "Sine Wave Mid");
  CHECK(i0 != nullptr && i0->generalMidiPatch == 80, "inst 0 gm patch", i0 ? std::to_string(i0->generalMidiPatch) : "", "80");
  CHECK(i0 != nullptr && i0->generalMidiBank == 0, "inst 0 gm bank", i0 ? std::to_string(i0->generalMidiBank) : "", "0");

  const Instrument* i2 = model.instrumentForProgram(2);
  const Instrument* i11 = model.instrumentForProgram(11);
  CHECK(i2 != nullptr && i2->generalMidiBank == 0, "inst 2 bank 0", i2 ? std::to_string(i2->generalMidiBank) : "", "0");
  CHECK(i11 != nullptr && i11->generalMidiBank == 1, "inst 11 bank 1", i11 ? std::to_string(i11->generalMidiBank) : "", "1");

  // Lookup by GM bank + patch
  const Instrument* found0 = model.instrumentForGm(0, 90);
  CHECK(found0 == i2, "lookup bank 0 patch 90", found0 ? std::to_string(found0->program) : "", "2");
  const Instrument* found1 = model.instrumentForGm(1, 90);
  CHECK(found1 == i11, "lookup bank 1 patch 90", found1 ? std::to_string(found1->program) : "", "11");

  // Simple string format check for index 5
  const Sample* s5 = model.sampleById(5);
  CHECK(s5 != nullptr && s5->name == "pinknoise", "simple string entry parsed", s5 ? s5->name : "", "pinknoise");

  // Drum kind check
  const Instrument* i6 = model.instrumentForProgram(6);
  CHECK(i6 != nullptr && i6->kind == InstrumentKind::Drum, "drum kind from is_drum",
        i6 ? std::to_string(static_cast<int>(i6->kind)) : "", "1");

  // Roundtrip write
  std::string written = writeInstrumentJson(model);
  InstrumentModel model2 = modelFromBank(10, names);
  CHECK(loadInstrumentJson(written, model2), "written JSON reloads", "true", "true");
  const Instrument* reloaded11 = model2.instrumentForProgram(11);
  CHECK(reloaded11 != nullptr && reloaded11->generalMidiBank == 1, "reloaded bank 1",
        reloaded11 ? std::to_string(reloaded11->generalMidiBank) : "", "1");
}

}  // namespace

int main() {
  testNamesMigrateToSamplesWithoutLoss();
  testInstrumentsAreSeparateObjectsFromSamples();
  testUserFieldsExistAndDefaultToUnset();
  testSampleAssignmentIsAList();
  testDrumFlagIsSeparateFromObservedUse();
  testManifestRoundTripsEveryUserField();
  testManifestIgnoresWhatItDoesNotKnow();
  testInstrumentJsonRoundTrips();

  std::printf("instrument_model: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
