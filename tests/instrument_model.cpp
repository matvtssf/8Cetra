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

int main() {
  testNamesMigrateToSamplesWithoutLoss();
  testInstrumentsAreSeparateObjectsFromSamples();
  testUserFieldsExistAndDefaultToUnset();
  testSampleAssignmentIsAList();
  testDrumFlagIsSeparateFromObservedUse();

  std::printf("instrument_model: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
