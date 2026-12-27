// The instrument / sample model. See docs/12-instrument-sample-model.md.
//
// FIXTURE-FREE, deliberately: this is pure bookkeeping over a count and a name table, so it must be
// provable on any machine without a song file - the same rule `edit_undo`, `song_layout` and
// `loc_catalog` follow. The migration from `names.json` is the part that must not lose anything, so it
// is the part tested hardest.

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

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

using akseq::config::GmClaimants;
using akseq::config::Instrument;
using akseq::config::InstrumentKind;
using akseq::config::InstrumentNames;
using akseq::config::InstrumentModel;
using akseq::config::kDrumNoteAny;
using akseq::config::kDrumNoteUnassigned;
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

void testBankSourcesLandOnSamplesNotOnUntouchedInstruments() {
  // FF6/CT have no instruments.json; their attribution lives in the sample library, which the bank now
  // carries. The source must land on the SAMPLE (the Samples tab reads it there), and the INSTRUMENT must
  // start empty so the panel's bank fallback can map it through the bank's own program map -- otherwise a
  // per-song program map would show a program the wrong row's source.
  InstrumentNames names;
  names.set(0, "clap");
  std::vector<std::string> sources(3);
  sources[0] = "VGM: EastWest - Bob Clearmountain Drums 1 | Partition G -> 87 CLAPS";
  sources[2] = "VGM: not listed";
  const InstrumentModel model = modelFromBank(3, names, 128, &sources);

  CHECK(model.samples.size() == 3, "one sample per articulation",
        std::to_string(model.samples.size()), "3");
  CHECK(model.samples[0].source == sources[0], "source 0 lands on the sample", model.samples[0].source,
        sources[0]);
  CHECK(model.samples[1].source.empty(), "a missing source stays empty", model.samples[1].source, "");
  CHECK(model.samples[2].source == sources[2], "source 2 lands on the sample", model.samples[2].source,
        sources[2]);
  const Instrument* instrument = model.instrumentForProgram(0);
  CHECK(instrument != nullptr, "program 0 exists", instrument ? "yes" : "no", "yes");
  if (instrument != nullptr) {
    CHECK(instrument->source.empty(), "instrument source starts empty for the panel fallback",
          instrument->source, "");
  }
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

// --- GM ambiguity: the SIX claimants of patch 48, and what the lookup does with them -----------------
//
// THE MEASURED CASE. library/banks/ff7.instruments.json maps the FF7 string family onto six GM patch 48
// records, one per bank: 42 "strings" (bank 0), 60 "gSTR" (1), 62 "Jstr" (2), 67 "Jstr" (3), 83 "stringsN"
// (4), 84 "stringsF" (5). The MIDI import that prompted this API sent its string tracks on bank 0, so
// `instrumentForGm(0, 48)` answered program 42 for every one of them and the report named nothing. These
// tests pin the two facts a report must be able to state: WHO resolved, and WHICH other instruments claimed
// the patch.
//
// FIXTURE-FREE like the rest of this file (the rows are built into the model), so the test runs with no
// catalogue present and cannot be softened by a missing fixture.

struct GmRow {
  int program;
  const char* name;
  int bank;
  int patch;
};

constexpr GmRow kGm48Rows[] = {
    {42, "strings", 0, 48},  {60, "gSTR", 1, 48},      {62, "Jstr", 2, 48},
    {67, "Jstr", 3, 48},     {83, "stringsN", 4, 48},  {84, "stringsF", 5, 48},
};

InstrumentModel modelWithGmRows(const GmRow* rows, std::size_t count, std::size_t articulationCount) {
  InstrumentModel model = modelFromBank(articulationCount, InstrumentNames{}, 128);
  for (std::size_t i = 0; i < count; ++i) {
    Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(rows[i].program));
    if (instrument == nullptr) continue;
    instrument->name = rows[i].name;
    instrument->generalMidiPatch = rows[i].patch;
    instrument->generalMidiBank = rows[i].bank;
  }
  return model;
}

void testGmClaimantsExposeAllSixGm48Strings() {
  const InstrumentModel model = modelWithGmRows(kGm48Rows, std::size(kGm48Rows), 0);

  // (a) THE LEGACY LOOKUP, unchanged: bank 0 answers program 42 because it is the only exact bank-0
  // claimant, not because anything preferred "strings".
  const Instrument* resolved = model.instrumentForGm(0, 48);
  CHECK(resolved != nullptr, "gm48: the lookup resolves bank 0", resolved ? "found" : "nullptr", "found");
  CHECK(resolved != nullptr && resolved->program == 42, "gm48: bank 0 resolves to program 42",
        resolved ? std::to_string(resolved->program) : "nullptr", "42");

  // (b) ALL SIX claimants, split by tier.
  const GmClaimants claims = model.claimantsForGm(0, 48);
  CHECK(claims.exact.size() == 1, "gm48: one exact bank-0 claimant",
        std::to_string(claims.exact.size()), "1");
  CHECK(claims.exact.size() == 1 && claims.exact.front()->program == 42,
        "gm48: the exact claimant is program 42",
        claims.exact.empty() ? "none" : std::to_string(claims.exact.front()->program), "42");
  CHECK(claims.patchOnly.size() == 5, "gm48: the other five claim only the patch",
        std::to_string(claims.patchOnly.size()), "5");
  const int expectedPrograms[] = {60, 62, 67, 83, 84};
  bool modelOrder = claims.patchOnly.size() == 5;
  for (std::size_t i = 0; modelOrder && i < 5; ++i) {
    modelOrder = claims.patchOnly[i]->program == expectedPrograms[i];
  }
  std::string listed;
  for (const Instrument* claimant : claims.patchOnly) {
    if (!listed.empty()) listed += ',';
    listed += std::to_string(claimant->program);
  }
  CHECK(modelOrder, "gm48: patch-only claimants are listed in model order", listed, "60,62,67,83,84");
  CHECK(claims.claimantCount() == 6, "gm48: all six claimants are exposed",
        std::to_string(claims.claimantCount()), "6");

  // (c) THE TWO AMBIGUITY FLAGS ARE DIFFERENT FACTS. Bank 0 has ONE exact claimant, so the resolution is not
  // a tie at the tier the lookup searched; the PATCH is still six-way ambiguous because the other five string
  // sounds exist on other banks.
  CHECK(!claims.exactTierAmbiguous(), "gm48: the bank-0 exact tier is NOT ambiguous",
        claims.exactTierAmbiguous() ? "ambiguous" : "not ambiguous", "not ambiguous");
  CHECK(claims.patchAmbiguous(), "gm48: the patch IS 6-way ambiguous",
        claims.patchAmbiguous() ? "ambiguous" : "unique", "ambiguous");
  CHECK(claims.resolved == resolved, "gm48: resolved is the instrument the lookup returned",
        claims.resolved == resolved ? "the same record" : "a different record", "the same record");

  // (d) EVERY TITLE resolves through labelForProgram, and every bank resolves to its own record - so a
  // report can name the six without reading `Instrument::name` itself.
  for (const GmRow& row : kGm48Rows) {
    const GmClaimants one = model.claimantsForGm(row.bank, row.patch);
    const std::string where = "gm48: bank " + std::to_string(row.bank);
    CHECK(one.exact.size() == 1, (where + " has exactly one exact claimant").c_str(),
          std::to_string(one.exact.size()), "1");
    CHECK(one.resolved != nullptr && one.resolved->program == row.program,
          (where + " resolves to its own program").c_str(),
          one.resolved ? std::to_string(one.resolved->program) : "nullptr",
          std::to_string(row.program));
    CHECK(model.labelForProgram(row.program) == row.name, (where + " labels its program by name").c_str(),
          model.labelForProgram(row.program), row.name);
  }

  // THE REPORT LINE ITSELF, as exact text: determinism is the contract, because the importer may put this in
  // a report the user compares between runs.
  const std::string description = model.describeGmResolution(0, 48);
  const std::string wanted =
      "GM 48 bank 0 -> program 42 \"strings\"; 6 instruments claim GM 48: "
      "42 strings (bank 0), 60 gSTR (bank 1), 62 Jstr (bank 2), 67 Jstr (bank 3), "
      "83 stringsN (bank 4), 84 stringsF (bank 5)";
  CHECK(description == wanted, "gm48: the report names the resolution AND every claimant", description,
        wanted);
  CHECK(description == model.describeGmResolution(0, 48), "gm48: the report is deterministic", description,
        model.describeGmResolution(0, 48));
  CHECK(description.find("ambiguous") == std::string::npos,
        "gm48: a unique exact tier is not called ambiguous", description, "no \"ambiguous\"");

  // AN UNUSED BANK FALLS BACK TO THE BANK-0 CLAIMANT and the line still says which bank was asked for.
  const GmClaimants fallback = model.claimantsForGm(7, 48);
  CHECK(fallback.exact.empty(), "gm48: an unused bank has no exact claimant",
        std::to_string(fallback.exact.size()), "0");
  CHECK(fallback.resolved != nullptr && fallback.resolved->program == 42,
        "gm48: an unused bank falls back to the bank-0 claimant",
        fallback.resolved ? std::to_string(fallback.resolved->program) : "nullptr", "42");
  CHECK(model.describeGmResolution(7, 48).rfind("GM 48 bank 7 -> program 42 \"strings\"; ", 0) == 0,
        "gm48: the report names the bank that was asked for", model.describeGmResolution(7, 48),
        "GM 48 bank 7 -> program 42 \"strings\"; ...");

  // A NAMELESS INSTRUMENT MUST STILL READ: the label is labelForProgram's fallback, not two empty quotes.
  InstrumentModel unnamed = modelWithGmRows(kGm48Rows, std::size(kGm48Rows), 0);
  Instrument* nameless = const_cast<Instrument*>(unnamed.instrumentForProgram(62));
  if (nameless != nullptr) {
    nameless->name.clear();
    CHECK(unnamed.labelForProgram(62) == "Program 62", "gm48: an unnamed claimant gets a numbered label",
          unnamed.labelForProgram(62), "Program 62");
    CHECK(unnamed.describeGmResolution(2, 48).find("\"Program 62\"") != std::string::npos,
          "gm48: the report uses the numbered label for an unnamed instrument",
          unnamed.describeGmResolution(2, 48), "... \"Program 62\" ...");
  } else {
    CHECK(false, "gm48: program 62 exists", "nullptr", "a record");
  }
}

void testGmClaimantsMarkSameBankExactAmbiguity() {
  // TWO INSTRUMENTS ON THE SAME (bank, patch): the first-match rule is a coin flip here, and the API must
  // say so. The catalogue's job is not to do this; the report's job is not to hide it.
  constexpr GmRow kTwoOnOneBank[] = {{10, "strings", 0, 48}, {25, "gSTR", 0, 48}};
  const InstrumentModel model = modelWithGmRows(kTwoOnOneBank, std::size(kTwoOnOneBank), 0);

  const GmClaimants claims = model.claimantsForGm(0, 48);
  CHECK(claims.exact.size() == 2, "same-bank: both claimants are exact",
        std::to_string(claims.exact.size()), "2");
  CHECK(claims.patchOnly.empty(), "same-bank: nothing sits on another bank",
        std::to_string(claims.patchOnly.size()), "0");
  CHECK(claims.claimantCount() == 2, "same-bank: two claimants total",
        std::to_string(claims.claimantCount()), "2");
  CHECK(claims.exactTierAmbiguous(), "same-bank: the exact tier IS ambiguous",
        claims.exactTierAmbiguous() ? "ambiguous" : "unique", "ambiguous");
  CHECK(claims.patchAmbiguous(), "same-bank: the patch is ambiguous",
        claims.patchAmbiguous() ? "ambiguous" : "unique", "ambiguous");

  // THE LEGACY ANSWER IS UNCHANGED (program 10, model order), and `resolved` is that same record - a caller
  // quoting "resolved" quotes what the import wrote, while the report can say it was a tie.
  const Instrument* resolved = model.instrumentForGm(0, 48);
  CHECK(resolved != nullptr && resolved->program == 10,
        "same-bank: instrumentForGm still answers by model order",
        resolved ? std::to_string(resolved->program) : "nullptr", "10");
  CHECK(claims.resolved == resolved, "same-bank: resolved is the legacy answer",
        claims.resolved == resolved ? "the same record" : "a different record", "the same record");
  CHECK(!claims.exact.empty() && claims.exact.front() == resolved,
        "same-bank: the first named claimant is the one the lookup picked",
        claims.exact.empty() ? "none" : std::to_string(claims.exact.front()->program), "10");

  const std::string description = model.describeGmResolution(0, 48);
  const std::string wanted =
      "GM 48 bank 0 -> program 10 \"strings\"; 2 instruments claim GM 48: "
      "10 strings (bank 0), 25 gSTR (bank 0); ambiguous exact tier: 2 instruments claim GM 48 bank 0";
  CHECK(description == wanted, "same-bank: the report marks the exact tier ambiguous", description, wanted);
  CHECK(description.find("ambiguous") != std::string::npos,
        "same-bank: the report contains the ambiguity statement", description, "contains ambiguous");
}

void testGmClaimantsRejectNonGmPatchesAndReportSampleFallback() {
  // A FRESH MODEL CLAIMS NOTHING. -1 is "not assigned", not "patch minus one": the claimant walk must not
  // list every unassigned instrument under "GM -1", even though the legacy raw lookup does answer program 0
  // for it (pinned here so nobody "fixes" that by accident while making this API match it).
  InstrumentModel defaults = modelFromBank(128, InstrumentNames{}, 128);
  const GmClaimants unassigned = defaults.claimantsForGm(0, -1);
  CHECK(unassigned.claimantCount() == 0, "non-gm: an unassigned default is not a claimant",
        std::to_string(unassigned.claimantCount()), "0");
  CHECK(unassigned.resolved == nullptr, "non-gm: an unassigned default resolves to nothing",
        unassigned.resolved != nullptr ? "a record" : "nullptr", "nullptr");
  CHECK(defaults.instrumentForGm(0, -1) != nullptr,
        "non-gm: the legacy raw lookup is unchanged for -1", "found", "found");
  CHECK(defaults.describeGmResolution(0, -1) == "GM -1 bank 0 -> unresolved; no instrument claims GM -1",
        "non-gm: the report names an unassigned patch as unresolved",
        defaults.describeGmResolution(0, -1), "GM -1 bank 0 -> unresolved; no instrument claims GM -1");

  // 128 IS THE FF4 DRUM MARKER, NOT A GM PATCH. `instrumentForGm` matches the raw stored integer, so it still
  // answers; the claimant API (and the report) treats 128 as not a GM patch, per the name-matching comment in
  // the header. The divergence is the point of pinning both.
  Instrument* drumMarked = const_cast<Instrument*>(defaults.instrumentForProgram(5));
  if (drumMarked != nullptr) {
    drumMarked->generalMidiPatch = 128;
    drumMarked->generalMidiBank = 0;
    CHECK(defaults.instrumentForGm(0, 128) != nullptr,
          "non-gm: the legacy raw lookup still matches 128", "found", "found");
    const GmClaimants notGm = defaults.claimantsForGm(0, 128);
    CHECK(notGm.claimantCount() == 0 && notGm.resolved == nullptr,
          "non-gm: a drum marker is not a GM patch and has no claimants",
          std::to_string(notGm.claimantCount()), "0");
    CHECK(defaults.describeGmResolution(0, 128) ==
              "GM 128 bank 0 -> unresolved; no instrument claims GM 128",
          "non-gm: the report refuses a drum marker as a patch",
          defaults.describeGmResolution(0, 128),
          "GM 128 bank 0 -> unresolved; no instrument claims GM 128");
  } else {
    CHECK(false, "non-gm: program 5 exists", "nullptr", "a record");
  }

  // THE LOOKUP'S LAST RESORT IS A SAMPLE'S GM FIELDS. The report must not claim an instrument when none
  // does; it names the program the import wrote and says where the answer came from.
  InstrumentNames names;
  names.set(1, "piano");
  InstrumentModel sampleClaim = modelFromBank(128, names, 128);
  Sample* sample = sampleClaim.sampleById(1);
  CHECK(sample != nullptr, "sample-fallback: sample 1 exists", sample ? "found" : "nullptr", "found");
  if (sample == nullptr) return;
  sample->generalMidiPatch = 10;
  const Instrument* resolved = sampleClaim.instrumentForGm(0, 10);
  CHECK(resolved != nullptr && resolved->program == 1,
        "sample-fallback: the lookup resolves through the sample",
        resolved ? std::to_string(resolved->program) : "nullptr", "1");
  const GmClaimants claims = sampleClaim.claimantsForGm(0, 10);
  CHECK(claims.claimantCount() == 0, "sample-fallback: no INSTRUMENT claims the patch",
        std::to_string(claims.claimantCount()), "0");
  CHECK(claims.resolved == resolved, "sample-fallback: resolved still reports what the lookup wrote",
        claims.resolved == resolved ? "the same record" : "a different record", "the same record");
  CHECK(sampleClaim.describeGmResolution(0, 10) ==
            "GM 10 bank 0 -> program 1 \"piano\"; no instrument claims GM 10 (resolved through a sample)",
        "sample-fallback: the report says the resolution came from a sample",
        sampleClaim.describeGmResolution(0, 10),
        "GM 10 bank 0 -> program 1 \"piano\"; no instrument claims GM 10 (resolved through a sample)");
}

}  // namespace

// --- finding an FF4 instrument in the FF7 bank, BY NAME ---------------------------------------------
//
// THE USER'S ACCEPTANCE CRITERION: "GM # linking is good but we need to link more to the names of the
// samples, that would be better. The dropdown in the modal should find the closest FF7 sample and
// utilize it."
//
// WHAT IS ASSERTED HERE. The 22 FF4 AKAO samples, each with the FF7 instrument a musician would pick for
// it, listed explicitly. The FF4 names and patches are FF4SNES/names.json and FF4SNES/instruments.json as
// they stand (names reconciled against the extracted audio in this round; see the source fields there).
//
// THE FF7 SIDE, TWICE OVER. The table below is a MIRROR of FF7PSF/instruments.json - every named program,
// its patch, its bank and its drum flag - so this test runs on a machine without the repository's data.
// Where the real file can be found from the working directory it is used INSTEAD, so the pairs are
// asserted against the very bank the application loads, and the mirror cannot drift unnoticed.

namespace {

using akseq::config::bestInstrumentForName;
using akseq::config::inferInstrumentKindFromName;
using akseq::config::Instrument;
using akseq::config::InstrumentKind;
using akseq::config::InstrumentMatch;
using akseq::config::InstrumentModel;
using akseq::config::InstrumentNames;
using akseq::config::matchInstrumentForName;
using akseq::config::modelFromBank;
using akseq::config::normalizeInstrumentName;
using akseq::config::scoreInstrumentForName;

struct Ff7Entry {
  int program;
  const char* name;
  int gm;
  int bank;
  bool drum;
};

const Ff7Entry kFf7[] = {
    {0, "Sine Wave Mid", 80, 0, false},   {1, "Bsine", 38, 0, false},
    {2, "prophet", 90, 0, false},         {3, "moog", 39, 0, false},
    {4, "resonantnoise", 103, 0, false},  {5, "pinknoise", 122, 0, false},
    {6, "cnoise", 118, 0, true},          {7, "gun1", 127, 0, false},
    {8, "restone", 98, 0, false},         {9, "source3", 99, 0, false},
    {10, "machinegun", 127, 1, false},    {11, "prophet", 90, 1, false},
    {12, "fm", 81, 0, false},             {13, "fm2", 81, 1, false},
    {14, "moveDuty10", 80, 1, false},     {15, "moveTri", 82, 0, false},
    {16, "tamb", 118, 1, true},           {17, "Mdaiko", 116, 0, true},
    {18, "epiano", 4, 0, false},          {19, "square", 80, 2, false},
    {20, "saw", 81, 2, false},            {21, "triS", 82, 1, false},
    {22, "sine2", 80, 3, false},          {23, "moveDuty10 check", 80, 4, false},
    {24, "moveTri", 82, 2, false},        {25, "pulse_arp", 84, 0, false},
    {26, "Ocym2", 119, 0, true},          {27, "steel2", 25, 0, false},
    {28, "sbass", 36, 0, false},          {29, "per1", 116, 1, true},
    {30, "per2", 118, 2, true},           {31, "oboe2", 68, 0, false},
    {32, "bassoon", 70, 0, false},        {33, "trombone", 57, 0, false},
    {34, "horn", 60, 0, false},           {35, "tuba", 58, 0, false},
    {36, "Rsnare", 118, 3, true},         {37, "Chh", 118, 4, true},
    {38, "Ohh", 119, 1, true},            {39, "orchhit", 55, 0, false},
    {40, "lpiano", 1, 0, false},          {41, "per3", 115, 0, true},
    {42, "strings", 48, 0, false},        {43, "Hstr", 49, 0, false},
    {44, "choir", 52, 0, false},          {45, "timpani", 47, 0, false},
    {46, "flute", 73, 0, false},          {47, "harp", 46, 0, false},
    {48, "clarinet", 71, 0, false},       {49, "trumpet", 56, 0, false},
    {50, "Tbell", 14, 0, false},          {51, "pizz", 45, 0, false},
    {52, "piano", 0, 0, false},           {53, "tom", 117, 0, true},
    {54, "drumroll", 118, 5, true},       {55, "Kbass", 43, 0, false},
    {56, "Abass", 32, 0, false},          {57, "banjo", 105, 0, false},
    {58, "fiddle", 110, 0, false},        {59, "mandolin", 25, 1, false},
    {60, "gSTR", 48, 1, false},           {61, "Mistpad", 88, 0, false},
    {62, "Jstr", 48, 2, false},           {63, "laments", 92, 0, false},
    {64, "kick", 116, 2, true},           {65, "crash", 119, 2, true},
    {66, "snare", 118, 6, true},          {67, "Jstr", 48, 3, false},
    {68, "nylon2", 24, 0, false},         {69, "drum1", 116, 3, true},
    {70, "drum2", 117, 1, true},          {71, "guitar fret", 120, 0, false},
    {72, "ride", 119, 3, true},           {73, "Eguitar", 27, 0, false},
    {74, "organ", 16, 0, false},          {75, "Vsnare", 118, 7, true},
    {76, "cutting", 28, 0, false},        {77, "ventur", 29, 0, false},
    {78, "Ebass", 33, 0, false},          {79, "rim", 115, 1, true},
    {80, "congaL", 116, 4, true},         {81, "congaH", 117, 2, true},
    {82, "maracas", 118, 8, true},        {83, "stringsN", 48, 4, false},
    {84, "stringsF", 48, 5, false},       {85, "yapoo", 54, 0, false},
    {86, "Dguitar", 30, 0, false},        {87, "B3", 18, 0, false},
    {88, "snap", 115, 2, true},           {89, "pop", 115, 3, true},
    {90, "block", 115, 4, true},          {91, "dulcimer", 15, 0, false},
    {92, "grunt", 54, 1, false},          {93, "achoir", 52, 1, false},
    {94, "bchoir", 52, 2, false},         {95, "c1choir", 52, 3, false},
    {96, "c2choir", 52, 4, false},        {97, "dchoir", 52, 5, false},
    {98, "echoir", 52, 6, false},
};

InstrumentModel ff7Model(std::string* source) {
  InstrumentNames none;
  InstrumentModel model = modelFromBank(0, none, 128);
  const char* paths[] = {"library/banks/ff7.instruments.json", "../library/banks/ff7.instruments.json",
                         "../../library/banks/ff7.instruments.json", "FF7PSF/instruments.json",
                         "../FF7PSF/instruments.json", "../../FF7PSF/instruments.json"};
  for (const char* path : paths) {
    std::ifstream in(path, std::ios::binary);
    if (!in) continue;
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string error;
    if (!text.empty() && akseq::config::loadInstrumentJson(text, model, &error)) {
      *source = path;
      return model;
    }
  }
  *source = "the embedded mirror of library/banks/ff7.instruments.json";
  for (const Ff7Entry& entry : kFf7) {
    Instrument* instrument = const_cast<Instrument*>(model.instrumentForProgram(entry.program));
    if (instrument == nullptr) continue;
    instrument->name = entry.name;
    instrument->generalMidiPatch = entry.gm;
    instrument->generalMidiBank = entry.bank;
    instrument->kind = entry.drum ? InstrumentKind::Drum : InstrumentKind::Melodic;
  }
  return model;
}

// THE CURATION. One row per FF4 sample id. `approximate` is true where FF7 has no instrument of that kind
// at all and the answer is the nearest member of the family - which the modal is expected to show as a
// family-level suggestion rather than as a match.
struct CuratedPair {
  int id;
  const char* ff4;      // FF4SNES/names.json
  int gm;               // FF4SNES/instruments.json (128 = the drum marker, not a patch)
  int program;          // the FF7 program a musician would pick
  const char* ff7;      // its name in FF7PSF/instruments.json
  bool approximate;
};

const CuratedPair kPairs[] = {
    {1, "strings", 48, 42, "strings", false},
    {2, "guit", 24, 73, "Eguitar", false},
    {3, "piano", 0, 52, "piano", false},
    {4, "harp", 46, 47, "harp", false},
    {5, "organ", 19, 74, "organ", false},
    {6, "trumpet", 56, 49, "trumpet", false},
    {7, "flute", 73, 46, "flute", false},
    {8, "marimba", 12, 91, "dulcimer", true},
    {9, "dbass", 33, 78, "Ebass", false},
    {10, "timpani", 47, 45, "timpani", false},
    {11, "bpianostr", 1, 52, "piano", false},
    {12, "rsnare", 128, 36, "Rsnare", false},
    {13, "kick", 128, 64, "kick", false},
    {14, "hsnare", 128, 66, "snare", false},
    {15, "hkick", 128, 64, "kick", false},
    {16, "crash", 128, 65, "crash", false},
    {17, "phh", 128, 37, "Chh", true},
    {18, "agogo", 113, 90, "block", true},
    {19, "maracas", 128, 82, "maracas", false},
    {20, "cuica", 128, 29, "per1", true},
    {21, "timbale", 128, 53, "tom", true},
    {22, "whistle", 78, 46, "flute", true},
};

std::string rowLabel(const CuratedPair& pair, const char* what) {
  return std::string("#") + std::to_string(pair.id) + " " + pair.ff4 + " " + what;
}

void testEveryFf4SampleFindsItsFf7Instrument() {
  std::string source;
  const InstrumentModel model = ff7Model(&source);
  CHECK(model.instruments.size() == 128, "the FF7 model has 128 programs",
        std::to_string(model.instruments.size()), "128");

  for (const CuratedPair& pair : kPairs) {
    // THE KIND the modal has to infer, since its input side is a flat names.json plus a patch column.
    const InstrumentKind kind = inferInstrumentKindFromName(pair.ff4, pair.gm);
    const InstrumentMatch match = matchInstrumentForName(model, pair.ff4, pair.gm, 0, kind);
    const int program = match.instrument != nullptr ? match.instrument->program : -1;
    const std::string want = std::to_string(pair.program) + " (" + pair.ff7 + ")";

    CHECK(program == pair.program, rowLabel(pair, "resolves to").c_str(), std::to_string(program),
          want);
    CHECK(match.score > 0, rowLabel(pair, "scored above zero").c_str(), std::to_string(match.score),
          "> 0");
    CHECK(match.approximate == pair.approximate, rowLabel(pair, "confidence").c_str(),
          match.approximate ? "approximate" : "confident", pair.approximate ? "approximate" : "confident");
    CHECK(!match.reason.empty(), rowLabel(pair, "explains itself").c_str(), match.reason, "a reason");

    // DETERMINISM: the same question twice, and the per-candidate scorer agreeing with the search.
    const InstrumentMatch again = matchInstrumentForName(model, pair.ff4, pair.gm, 0, kind);
    CHECK(again.instrument == match.instrument && again.score == match.score,
          rowLabel(pair, "is deterministic").c_str(),
          again.instrument != nullptr ? std::to_string(again.instrument->program) : "nullptr",
          match.instrument != nullptr ? std::to_string(match.instrument->program) : "nullptr");
    if (match.instrument != nullptr) {
      const int one = scoreInstrumentForName(*match.instrument, pair.ff4, pair.gm, 0, kind);
      CHECK(one == match.score, rowLabel(pair, "scorer agrees with the search").c_str(),
            std::to_string(one), std::to_string(match.score));
    }
  }
  std::printf("instrument_model: FF7 model from %s\n", source.c_str());
}

void testTheSameNameWrittenDifferentlyMatchesTheSame() {
  std::string source;
  const InstrumentModel model = ff7Model(&source);

  CHECK(normalizeInstrumentName("B-PIANO-STR") == normalizeInstrumentName("b piano str"),
        "separators and case do not matter", normalizeInstrumentName("B-PIANO-STR"),
        normalizeInstrumentName("b piano str"));
  CHECK(normalizeInstrumentName("Rsnare") == normalizeInstrumentName("rsnare"),
        "an exact name is case-insensitive", normalizeInstrumentName("Rsnare"), "rsnare");
  CHECK(normalizeInstrumentName("per1") == "per 1", "a digit run after a word is its own word",
        normalizeInstrumentName("per1"), "per 1");
  // LETTER AND DIGIT ALWAYS SPLIT (task-5). This used to keep "B3" whole so that the organ family key
  // "b3" still reached it; the family key is gone and the split is the rule, so "b 3" is the answer.
  CHECK(normalizeInstrumentName("B3") == "b 3", "a letter and a digit are separate words",
        normalizeInstrumentName("B3"), "b 3");
  CHECK(normalizeInstrumentName("stringsN") == "strings n", "camel case splits after a lower-case run",
        normalizeInstrumentName("stringsN"), "strings n");
  CHECK(normalizeInstrumentName("gSTR") == "g str", "and a lower-to-upper transition splits too",
        normalizeInstrumentName("gSTR"), "g str");
  CHECK(normalizeInstrumentName("c1choir") == "c 1 choir", "letter, digit, letter",
        normalizeInstrumentName("c1choir"), "c 1 choir");
  // A SINGLE LEADING CAPITAL IS NOT A SPLIT POINT, and that is what keeps "rsnare" an EXACT match for
  // FF7's "Rsnare": splitting it into {r, snare} would demote the pair to a weaker tier and let FF7's
  // plain "snare" win instead. The abbreviation tier peels the leading letter during comparison.
  CHECK(normalizeInstrumentName("Rsnare") == "rsnare", "a leading single capital does not split",
        normalizeInstrumentName("Rsnare"), "rsnare");
  CHECK(normalizeInstrumentName("Hstr") == "hstr", "nor does it in an abbreviation",
        normalizeInstrumentName("Hstr"), "hstr");
  CHECK(normalizeInstrumentName("Dkick") == "dkick", "the drum D is not stripped by normalisation alone",
        normalizeInstrumentName("Dkick"), "dkick");

  const InstrumentMatch spaced =
      matchInstrumentForName(model, "b piano str", 1, 0, InstrumentKind::Melodic);
  const InstrumentMatch glued =
      matchInstrumentForName(model, "bpianostr", 1, 0, InstrumentKind::Melodic);
  CHECK(spaced.instrument == glued.instrument && spaced.instrument != nullptr,
        "the same FF4 name written either way finds one instrument",
        spaced.instrument != nullptr ? std::to_string(spaced.instrument->program) : "nullptr",
        glued.instrument != nullptr ? std::to_string(glued.instrument->program) : "nullptr");
  CHECK(spaced.score == glued.score, "and scores the same", std::to_string(spaced.score),
        std::to_string(glued.score));
}

void testKindIsAHardFilter() {
  std::string source;
  const InstrumentModel model = ff7Model(&source);

  // A DRUM DOES NOT ANSWER A MELODIC NAME, whatever it is called.
  const InstrumentMatch melodic = matchInstrumentForName(model, "kick", 128, 0, InstrumentKind::Melodic);
  CHECK(melodic.instrument == nullptr, "a drum name asked as melodic resolves to nothing",
        melodic.instrument != nullptr ? std::to_string(melodic.instrument->program) : "nullptr",
        "nullptr");
  CHECK(melodic.drumFilterRejected, "and the rejection is reported rather than hidden",
        melodic.drumFilterRejected ? "reported" : "hidden", "reported");

  // AND THE REVERSE.
  const InstrumentMatch drum = matchInstrumentForName(model, "strings", 48, 0, InstrumentKind::Drum);
  CHECK(drum.instrument == nullptr, "a melodic name asked as a drum resolves to nothing",
        drum.instrument != nullptr ? std::to_string(drum.instrument->program) : "nullptr", "nullptr");

  // Every answer really is of the kind that was asked for, including the family-level ones.
  for (const CuratedPair& pair : kPairs) {
    const InstrumentKind kind = inferInstrumentKindFromName(pair.ff4, pair.gm);
    const InstrumentMatch match = matchInstrumentForName(model, pair.ff4, pair.gm, 0, kind);
    if (match.instrument == nullptr) continue;
    CHECK(match.instrument->kind == kind, rowLabel(pair, "kept the kind").c_str(),
          match.instrument->kind == InstrumentKind::Drum ? "drum" : "melodic",
          kind == InstrumentKind::Drum ? "drum" : "melodic");
  }
}

void testNothingMatchingIsNotIndexZero() {
  std::string source;
  const InstrumentModel model = ff7Model(&source);

  int score = -1;
  const Instrument* none =
      bestInstrumentForName(model, "zzz not an instrument", -1, 0, InstrumentKind::Melodic, &score);
  CHECK(none == nullptr, "an unknown name and no patch resolve to NOTHING",
        none != nullptr ? std::to_string(none->program) : "nullptr", "nullptr");
  CHECK(score == 0, "and the score is zero", std::to_string(score), "0");
  // THE DEFECT THIS REPLACES: the modal used to leave every unmatched row on the FIRST instrument, which
  // looks like a deliberate choice. Program 0 exists and must not be what comes back.
  CHECK(model.instrumentForProgram(0) != nullptr, "program 0 exists (so nullptr is a real answer)",
        model.instrumentForProgram(0) != nullptr ? "yes" : "no", "yes");

  InstrumentModel empty;
  CHECK(bestInstrumentForName(empty, "kick", 128, 0, InstrumentKind::Drum) == nullptr,
        "an empty model resolves to nothing", "nullptr", "nullptr");

  // THE BOOT SFX. FF4SNES/instruments.json leaves their patch UNASSIGNED now: it used to claim GM Lead
  // 1..7 (80..86), which nothing supports - the samples are 1-2 ms clicks, not synth leads - and with
  // those in place the modal confidently linked a menu blip to FF7's "Sine Wave Mid". A name and a patch
  // that say nothing therefore suggest nothing, which is the honest answer; read as the percussion
  // one-shots they audibly are, they find FF7's generic percussion, weakly and marked as such.
  for (int id = 100; id <= 106; ++id) {
    const std::string name = "sfx" + std::to_string(id - 100);
    const InstrumentMatch asMelodic =
        matchInstrumentForName(model, name, -1, 0, InstrumentKind::Melodic);
    CHECK(asMelodic.instrument == nullptr, "a boot SFX suggests nothing when it is not a drum",
          asMelodic.instrument != nullptr ? std::to_string(asMelodic.instrument->program) : "nullptr",
          "nullptr");
    const InstrumentMatch asDrum = matchInstrumentForName(model, name, -1, 0, InstrumentKind::Drum);
    CHECK(asDrum.instrument != nullptr && asDrum.instrument->program == 29,
          "read as a percussion one-shot it finds FF7's generic percussion",
          asDrum.instrument != nullptr ? std::to_string(asDrum.instrument->program) : "nullptr", "29");
    CHECK(asDrum.approximate, "and it says so", asDrum.approximate ? "approximate" : "confident",
          "approximate");
  }
}

void testGmStillLinksWhenTheNameSaysNothing() {
  std::string source;
  const InstrumentModel model = ff7Model(&source);

  // THE USER'S OWN WORDS: "GM # linking is good". A name nothing recognises must still reach the patch.
  const Instrument* byGm =
      bestInstrumentForName(model, "an unrecognised sample", 52, 0, InstrumentKind::Melodic);
  CHECK(byGm != nullptr && byGm->program == 44, "a known patch still finds its instrument",
        byGm != nullptr ? std::to_string(byGm->program) : "nullptr", "44 choir");

  // A DRUM MARKER IS NOT A PATCH. 128 is what the FF4 file writes for a drum kit, and reading it as a
  // patch would compare it against real FF7 patches and lose every time - which is exactly why the
  // percussion rows used to land on the first instrument.
  const Instrument* kick = bestInstrumentForName(model, "kick", 128, 0, InstrumentKind::Drum);
  CHECK(kick != nullptr && kick->program == 64, "the 128 drum marker does not stop a name match",
        kick != nullptr ? std::to_string(kick->program) : "nullptr", "64 kick");

  // GM 120..127 IS SOUND EFFECTS, NOT AN INSTRUMENT: FF7's "guitar fret" (patch 120) is a fret squeak
  // and must not answer a query for a guitar, however well its name matches. Since task-5 the NAME decides
  // first, so the guitar that answers is the one whose name contains "guitar" (Eguitar, GM 27) rather than
  // the one whose PATCH matches (nylon2, GM 24) - see the note on the curated table.
  const Instrument* guit = bestInstrumentForName(model, "guit", 24, 0, InstrumentKind::Melodic);
  CHECK(guit != nullptr && guit->program == 73,
        "a guitar is found by its NAME, not by the fret-noise patch and not by the patch alone",
        guit != nullptr ? std::to_string(guit->program) : "nullptr", "73 Eguitar");
}

void testKindInferenceFromANameAndAPatch() {
  // The modal's input side has no kind column it can trust, so this is what it uses. Asserted because a
  // wrong kind silently empties the search: the hard filter would remove every candidate.
  CHECK(inferInstrumentKindFromName("kick", 128) == InstrumentKind::Drum,
        "the 128 drum marker is a drum", "drum", "drum");
  CHECK(inferInstrumentKindFromName("agogo", 113) == InstrumentKind::Drum,
        "GM's percussive programs are drums", "drum", "drum");
  CHECK(inferInstrumentKindFromName("rsnare", -1) == InstrumentKind::Drum,
        "a percussion family with no patch is a drum", "drum", "drum");
  CHECK(inferInstrumentKindFromName("cuica", -1) == InstrumentKind::Drum, "and so is a cuica", "drum",
        "drum");
  CHECK(inferInstrumentKindFromName("timpani", 47) == InstrumentKind::Melodic,
        "a timpani is the MELODIC GM patch 47, and FF7 agrees", "melodic", "melodic");
  CHECK(inferInstrumentKindFromName("strings", 48) == InstrumentKind::Melodic, "strings are melodic",
        "melodic", "melodic");
  CHECK(inferInstrumentKindFromName("whistle", 78) == InstrumentKind::Melodic,
        "a whistle is a melodic pipe, not a drum", "melodic", "melodic");
  CHECK(inferInstrumentKindFromName("zzz", -1, InstrumentKind::Drum) == InstrumentKind::Drum,
        "a name and a patch that say nothing keep the caller's own evidence", "drum", "drum");
}

void testGuitarIsNotAnsweredByFretNoise() {
  // A DEFECT FOUND IN THE RUNNING MODAL, kept as a test. The dialog was being fed NO patch for any row
  // (see the trap asserted in testInstrumentJsonIntoAnEmptyModelLeavesNoSamples), so this is the exact
  // query the application made, and FF7's "guitar fret" - which SHARES THE WORD "guitar" - won outright.
  std::string source;
  const InstrumentModel model = ff7Model(&source);

  const Instrument* withoutPatch = bestInstrumentForName(model, "guit", -1, 0, InstrumentKind::Melodic);
  CHECK(withoutPatch != nullptr && withoutPatch->program != 71,
        "a fret squeak does not answer a guitar even with no patch to check it against",
        withoutPatch != nullptr ? std::to_string(withoutPatch->program) : "nullptr", "not 71");
  CHECK(withoutPatch != nullptr && withoutPatch->program == 73,
        "with no patch, the name still decides (Eguitar contains the word guitar)",
        withoutPatch != nullptr ? std::to_string(withoutPatch->program) : "nullptr", "73 Eguitar");
  // The exclusion is a last resort, not a blacklist: a query for the effect itself must still find it.
  const Instrument* fret = bestInstrumentForName(model, "guitar fret", 120, 0, InstrumentKind::Melodic);
  CHECK(fret != nullptr && fret->program == 71, "a query for the fret noise itself still finds it",
        fret != nullptr ? std::to_string(fret->program) : "nullptr", "71 guitar fret");
  // AND SO MUST A QUERY THAT ONLY AN EFFECT CAN ANSWER: "gun" reaches "gun1" (patch 127), which the first
  // pass excludes and the second pass is allowed to return.
  const Instrument* gun = bestInstrumentForName(model, "gun", -1, 0, InstrumentKind::Melodic);
  CHECK(gun != nullptr && gun->program == 7, "a sound effect is still usable as the last resort",
        gun != nullptr ? std::to_string(gun->program) : "nullptr", "7 gun1");
}

void testInstrumentJsonIntoAnEmptyModelLeavesNoSamples() {
  // THE TRAP THAT CAUSED TWO DEFECTS IN THE RUNNING MODAL. ui/shell.cpp's FF4 metadata block loads
  // FF4SNES/instruments.json into a DEFAULT-CONSTRUCTED model and then reads `model.samples` for the
  // patches. loadInstrumentJson NEVER CREATES A SAMPLE - "a sample the bank does not have is REPORTED,
  // never created" - so `samples` stays empty, every patch is dropped, and the dialog receives no GM
  // evidence for any row. The patches ARE there, on the instruments. Both halves are asserted here so
  // that the next caller cannot repeat it in silence.
  InstrumentModel model;  // empty, exactly as that call site builds it
  const std::string json =
      "{ \"2\": { \"name\": \"guit\", \"gm_patch\": 24, \"gm_bank\": 0, \"is_drum\": false },"
      "  \"13\": { \"name\": \"kick\", \"gm_patch\": 128, \"gm_bank\": 0, \"is_drum\": true } }";
  CHECK(akseq::config::loadInstrumentJson(json, model), "the patch file loads", "true", "true");
  CHECK(model.samples.empty(), "an empty model gets NO samples from a patch file",
        std::to_string(model.samples.size()), "0");

  const Instrument* guitar = model.instrumentForProgram(2);
  CHECK(guitar != nullptr && guitar->generalMidiPatch == 24,
        "the patch is on the INSTRUMENT, which is where a caller must read it",
        guitar != nullptr ? std::to_string(guitar->generalMidiPatch) : "nullptr", "24");
  const Instrument* kick = model.instrumentForProgram(13);
  CHECK(kick != nullptr && kick->kind == InstrumentKind::Drum, "and so is the drum flag",
        kick != nullptr ? std::to_string(static_cast<int>(kick->kind)) : "nullptr", "1");
}

void testADrumNoteIsANoteAndNotAProgram() {
  // A DRUM'S NUMBER IS A PERCUSSION NOTE, AND A MELODIC INSTRUMENT'S IS A PROGRAM. The two live in
  // the same 0..127 space and MEAN DIFFERENT THINGS there -- 46 is Orchestral Harp as a program and
  // Open Hi-Hat as a note -- so a note recovered from the patch field is a guess, and this is the
  // test that the two are kept apart.
  //
  // The user's report, which is what this exists for: "instead of choosing 128: Standard Drum Kit /
  // Percussion you chose the note numbers that the drums are assigned to ... we really do need to
  // support bank numbers and drum note numbers if they are to play in an assigned drum kit".
  using namespace akseq::config;

  // 1. THE RANGES OVERLAP, which is why the value alone cannot answer the question.
  CHECK(isGmDrumNote(46), "46 is inside GM's percussive note range", "true", "true");
  CHECK(isGmDrumNote(35) && isGmDrumNote(81), "the kit's own range is 35..81", "true", "true");
  CHECK(!isGmDrumNote(34) && !isGmDrumNote(82), "34 and 82 are outside it", "false", "false");
  CHECK(!isGmDrumNote(-1) && !isGmDrumNote(128), "-1 and the 128 marker are not notes", "false",
        "false");

  // 2. A FILE THAT PUT THE NOTE IN `gm_patch` IS MIGRATED, because that is what FF5SNES/instruments.json
  //    did before this field existed: `kick` carried `"gm_patch": 35`.
  {
    InstrumentModel model;
    const std::string json =
        "{ \"6\": { \"name\": \"kick\", \"gm_patch\": 35, \"gm_bank\": 0, \"is_drum\": true },"
        "  \"7\": { \"name\": \"crash\", \"gm_patch\": 128, \"gm_bank\": 0, \"is_drum\": true },"
        "  \"16\": { \"name\": \"strings\", \"gm_patch\": 48, \"gm_bank\": 0, \"is_drum\": false } }";
    CHECK(akseq::config::loadInstrumentJson(json, model, nullptr), "the drum file loads", "true",
          "true");
    const Instrument* kick = model.instrumentForProgram(6);
    CHECK(kick != nullptr && kick->drumNote == 35,
          "a note in `gm_patch` on a drum row becomes the drum NOTE",
          kick != nullptr ? std::to_string(kick->drumNote) : "nullptr", "35");
    CHECK(kick != nullptr && kick->generalMidiPatch == 128,
          "and the patch keeps the 128 marker, which is not a program and not a note",
          kick != nullptr ? std::to_string(kick->generalMidiPatch) : "nullptr", "128");
    CHECK(model.drumNoteForProgram(6) == 35, "the resolver returns the assigned note", "35", "35");

    // The marker is NOT migrated: 128 is not a note.
    const Instrument* crash = model.instrumentForProgram(7);
    CHECK(crash != nullptr && crash->drumNote == kDrumNoteUnassigned,
          "the 128 marker is left as a marker", "unassigned", "-1");
    // AND A MELODIC ROW IS UNTOUCHED: 48 is a program (String Ensemble 1), not a note, and the row
    // is not a drum, so the migration must not fire on it.
    const Instrument* strings = model.instrumentForProgram(16);
    CHECK(strings != nullptr && strings->generalMidiPatch == 48 && strings->drumNote == kDrumNoteUnassigned,
          "a melodic row's patch is not mistaken for a note", "48 / unassigned", "48 / -1");
  }

  // 3. AN EXPLICIT NOTE WINS; the name decides only when there is none. `rsnare` is the case that
  //    proves the keyword table needs "longest first": "snare" is inside "rsnare".
  {
    InstrumentModel model = modelFromBank(1, InstrumentNames{});
    Instrument* kick = const_cast<Instrument*>(model.instrumentForProgram(0));
    kick->name = "kick";
    kick->kind = InstrumentKind::Drum;
    CHECK(model.drumNoteForProgram(0) == 35, "a drum called kick resolves to note 35 without metadata",
          "35", "35");
    kick->drumNote = 40;
    CHECK(model.drumNoteForProgram(0) == 40, "an assigned note beats the name", "40", "40");
    kick->drumNote = kDrumNoteAny;
    CHECK(model.drumNoteForProgram(0) == 35, "the 0 'any percussion' marker falls back to the name",
          "35", "35");

    Instrument* rs = const_cast<Instrument*>(model.instrumentForProgram(1));
    rs->name = "rsnare";
    rs->kind = InstrumentKind::Drum;
    // THE VALUE IS READ ONCE. `CHECK(cond, what, got, want)` is a macro, so a `got` expression that
    // calls the function again can disagree with the condition it is describing -- and when it does,
    // the failure prints "got 40 / want 40" and reads like a broken test rather than a real one.
    const int rsNote = model.drumNoteForProgram(1);
    CHECK(rsNote == 40, "rsnare is the ELECTRIC snare (40), not the acoustic 38",
          std::to_string(rsNote), "40");
    Instrument* chh = const_cast<Instrument*>(model.instrumentForProgram(2));
    chh->name = "Chh";
    CHECK(model.drumNoteForProgram(2) == 42, "Chh is the closed hi-hat (42)", "42", "42");
    Instrument* crash = const_cast<Instrument*>(model.instrumentForProgram(3));
    crash->name = "crash";
    CHECK(model.drumNoteForProgram(3) == 49, "crash is Crash Cymbal 1 (49)", "49", "49");
  }

  // 4. THE ROUND TRIP: an instrument written with a note reads back with it, and the note does NOT
  //    come back as a program.
  {
    InstrumentModel model;
    const std::string json =
        "{ \"2\": { \"name\": \"kick\", \"gm_patch\": 128, \"gm_bank\": 0, \"is_drum\": true,"
        " \"drum_note\": 35 } }";
    CHECK(akseq::config::loadInstrumentJson(json, model, nullptr), "the drum_note file loads", "true",
          "true");
    const Instrument* kick = model.instrumentForProgram(2);
    CHECK(kick != nullptr && kick->drumNote == 35 && kick->generalMidiPatch == 128,
          "drum_note travels in its own field", "35 / 128", "35 / 128");
    const std::string written = akseq::config::writeInstrumentJson(model);
    // The `got` expression must DIFFER when the condition is false, or a failure prints "want X /
    // got X" and reads like a broken test rather than a broken writer. This one did exactly that
    // until it was spotted.
    const bool noteWritten = written.find("\"drum_note\": 35") != std::string::npos;
    const bool noteInPatch = written.find("\"gm_patch\": 35") != std::string::npos;
    CHECK(noteWritten, "and it is written back out", noteWritten ? "present" : "MISSING",
          "present");
    CHECK(!noteInPatch, "the note never lands in the patch field, where it would select Fretless Bass",
          noteInPatch ? "gm_patch 35 FOUND" : "absent", "absent");
  }

  // 5. THE MANIFEST CARRIES IT TOO, AND BACK. `writeManifest`/`parseManifest` are the pair the app
  //    saves and loads through (`onExportManifest` writes one; ui/shell.cpp now reads one on load), so
  //    an edit to this field has to survive that round trip or the UI's new control is a dead end.
  {
    InstrumentModel model = modelFromBank(1, InstrumentNames{});
    Instrument* kick = const_cast<Instrument*>(model.instrumentForProgram(0));
    kick->name = "kick";
    kick->kind = InstrumentKind::Drum;
    kick->drumNote = 35;

    const std::string manifest = akseq::config::writeManifest(model);
    // The setting's own spelling is `instrument.<program>.<field>=<value>` -- dots, as the writer
    // actually emits it. The assertion was written with spaces first and failed against a correct
    // writer, which is worth recording: the manifest format is not guessed at here, it is read off.
    const bool noteLine = manifest.find("instrument.0.note=35") != std::string::npos;
    CHECK(noteLine, "the manifest writes the drum note as a 'note' setting, not as a 'gm' patch",
          noteLine ? "instrument.0.note=35" : "MISSING", "instrument.0.note=35");

    InstrumentModel restored = modelFromBank(1, InstrumentNames{});
    std::string errors;
    CHECK(akseq::config::parseManifest(manifest, restored, &errors), "the manifest reads back", "true",
          "true");
    const Instrument* back = restored.instrumentForProgram(0);
    CHECK(back != nullptr && back->drumNote == 35,
          "and the note survives the round trip the app saves and loads through",
          back != nullptr ? std::to_string(back->drumNote) : "nullptr", "35");
    CHECK(back != nullptr && back->generalMidiPatch == -1,
          "without leaking into the patch field, where 35 would be Fretless Bass",
          back != nullptr ? std::to_string(back->generalMidiPatch) : "nullptr", "-1");
  }
}

void testTheFf4DataSatisfiesTheContractTheModalNeeds() {
  // THE INPUT SIDE, measured on the repository's own file rather than on the table above: one name and one
  // patch per id, read from the INSTRUMENTS, plus a drum flag that agrees with what the name implies. That
  // is the shape the dialog needs, and it is the shape the call site was not producing.
  const char* paths[] = {"instruments/ff4.instruments.json", "../instruments/ff4.instruments.json",
                         "../../instruments/ff4.instruments.json", "FF4SNES/instruments.json",
                         "../FF4SNES/instruments.json", "../../FF4SNES/instruments.json"};
  std::string text;
  for (const char* path : paths) {
    std::ifstream in(path, std::ios::binary);
    if (!in) continue;
    text = std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (!text.empty()) break;
  }
  if (text.empty()) {
    std::printf("instrument_model: SKIP the FF4 input contract: instruments/ff4.instruments.json is not readable\n");
    return;
  }
  InstrumentModel ff4;
  CHECK(akseq::config::loadInstrumentJson(text, ff4), "instruments/ff4.instruments.json loads", "true", "true");

  for (const CuratedPair& pair : kPairs) {
    const Instrument* inst = ff4.instrumentForProgram(pair.id);
    const std::string got =
        inst == nullptr ? "nullptr"
                        : inst->name + " patch " + std::to_string(inst->generalMidiPatch) +
                              (inst->kind == InstrumentKind::Drum ? " drum" : " melodic");
    const std::string want = std::string(pair.ff4) + " patch " + std::to_string(pair.gm);
    CHECK(inst != nullptr && inst->name == pair.ff4 && inst->generalMidiPatch == pair.gm,
          "the FF4 input carries the curated name and patch for this id", got, want);
    if (inst != nullptr) {
      const InstrumentKind implied = inferInstrumentKindFromName(pair.ff4, pair.gm);
      CHECK(inst->kind == implied, "and its drum flag agrees with the kind the name implies", got,
            implied == InstrumentKind::Drum ? "drum" : "melodic");
    }
  }
}

void testTheRealFf7DrumRowsCarryKitPieces() {
  // FF7PSF/instruments.json marks 26 rows `is_drum` and gave every one of them a `gm_patch` in
  // 115..119 -- General MIDI's PERCUSSIVE PROGRAMS. A program is not a kit piece: channel 10 ignores
  // the program and keys the kit by NOTE, so `kick` at program 116 had no note that made it a kick,
  // and FF7's drums could not play in a kit any more than FF5's could. The user: "the GM Notes for
  // FF7's samples are not filled in for the drums, can you please do that and I'll audit everything
  // later".
  //
  // Fixture-gated: FF7PSF is gitignored, so `ff7Model` prints SKIP and this returns.
  std::string source;
  const InstrumentModel model = ff7Model(&source);
  if (model.empty()) return;

  int drums = 0;
  int withNote = 0;
  int melodicWithNote = 0;
  for (const Instrument& inst : model.instruments) {
    if (inst.kind == InstrumentKind::Drum) {
      ++drums;
      if (akseq::config::isGmDrumNote(inst.drumNote)) ++withNote;
    } else if (inst.drumNote != akseq::config::kDrumNoteUnassigned) {
      ++melodicWithNote;
    }
  }
  CHECK(drums == 26, "the FF7 list marks 26 rows as drums", std::to_string(drums), "26");
  CHECK(withNote == drums,
        "EVERY FF7 drum row carries a GM percussion note now -- 0 before this round",
        std::to_string(withNote) + " of " + std::to_string(drums), "all");
  CHECK(melodicWithNote == 0,
        "and no melodic row was given one, which would make a program look like a note",
        std::to_string(melodicWithNote), "0");

  // The pins: four kit pieces whose GM note is not a matter of taste. `kick` is the one the MIDI
  // export test uses end to end, so it is asserted here as well as there.
  struct Pin {
    const char* name;
    int note;
  };
  const Pin kPins[] = {{"kick", 35}, {"snare", 38}, {"Chh", 42}, {"Ohh", 46}, {"crash", 49}};
  for (const Pin& pin : kPins) {
    const Instrument* found = nullptr;
    for (const Instrument& inst : model.instruments) {
      if (inst.kind == InstrumentKind::Drum && inst.name == pin.name) {
        found = &inst;
        break;
      }
    }
    // `check` takes a `const char* what`, so the sentence is built in a local that outlives the call.
    const std::string what = std::string("FF7 `") + pin.name + "` is the kit piece at note " +
                             std::to_string(pin.note);
    CHECK(found != nullptr && found->drumNote == pin.note, what.c_str(),
          found != nullptr ? std::to_string(found->drumNote) : "not found", std::to_string(pin.note));
  }
}

void testTheRealFf7VocabularyIsReachedByName() {
  // THE PINS FROM task-5, against the REAL FF7PSF/instruments.json - not a mock. Each row is the FF4 name,
  // the kind the FF4 data implies, and the FF7 instrument the name must reach.
  std::string source;
  const InstrumentModel model = ff7Model(&source);
  std::printf("instrument_model: abbreviation pins against %s\n", source.c_str());

  struct Pin {
    const char* name;
    int gm;
    InstrumentKind kind;
    int minTier;          // 2 = the NAME matched (exact/word/abbreviation); 1 = the family did
    const int programs[5];  // accepted answers: a family pin names every member the brief listed
    const char* what;
  };
  const Pin pins[] = {
      // "strings" must reach the string family. Which member is right depends on the rest of the bank; the
      // point is that an abbreviation ("str", "gSTR", "Hstr") is REACHED by the full word, not skipped.
      {"strings", 48, InstrumentKind::Melodic, 2, {42, 43, 60, 83, 84}, "the string family"},
      {"rsnare", 128, InstrumentKind::Drum, 2, {36, -1, -1, -1, -1}, "FF7's drum snare"},
      {"kick", 128, InstrumentKind::Drum, 2, {64, -1, -1, -1, -1}, "the kick"},
      {"snare", 128, InstrumentKind::Drum, 2, {66, -1, -1, -1, -1}, "the plain snare"},
      {"crash", 128, InstrumentKind::Drum, 2, {65, -1, -1, -1, -1}, "the crash"},
      {"maracas", 128, InstrumentKind::Drum, 2, {82, -1, -1, -1, -1}, "the maracas"},
      // THESE TWO ARE FAMILY PINS, and saying so is the honest form: FF4's "timbale" is not a spelling of
      // FF7's "tom", and "phh" is not a spelling of "Chh" - the curated family table is what connects them,
      // so a family-tier match is the correct and expected answer.
      {"timbale", 128, InstrumentKind::Drum, 1, {53, -1, -1, -1, -1}, "the tom family's drum"},
      {"phh", 128, InstrumentKind::Drum, 1, {37, -1, -1, -1, -1}, "the closed hi-hat"},
  };
  for (const Pin& pin : pins) {
    const InstrumentMatch match = matchInstrumentForName(model, pin.name, pin.gm, 0, pin.kind);
    const int program = match.instrument != nullptr ? match.instrument->program : -1;
    bool accepted = false;
    for (const int candidate : pin.programs) {
      if (candidate >= 0 && candidate == program) accepted = true;
    }
    CHECK(accepted, (std::string(pin.name) + " reaches " + pin.what).c_str(), std::to_string(program),
          std::to_string(pin.programs[0]));
    CHECK(match.nameTier >= pin.minTier,
          (std::string(pin.name) + " matched at the expected strength").c_str(),
          std::to_string(match.nameTier), std::to_string(pin.minTier) + " or better");
  }
}

void testTheDrumDPrefixIsHandledAndOnlyForDrums() {
  // FF7's drum samples carry a D ("Dkick", "DRsnare", "DChh") as a KIND label, not as part of the name.
  // The repository's fixture carries them without it today, so this test BUILDS the D-prefixed vocabulary
  // from the REAL data rather than trusting one of the two forms: the same FF4 rows must reach the same
  // programs either way, and the drum rows must reach the EXACT tier, which is only possible if the strip
  // happened (without it "kick" against "Dkick" is at best an abbreviation).
  std::string source;
  const InstrumentModel plain = ff7Model(&source);
  InstrumentModel prefixed = plain;
  for (Instrument& inst : prefixed.instruments) {
    if (inst.kind != InstrumentKind::Drum || inst.name.empty()) continue;
    if (inst.name[0] == 'D') continue;  // already named that way
    inst.name = "D" + inst.name;
  }

  struct DrumPin {
    const char* name;
    int program;
  };
  const DrumPin drumPins[] = {
      {"rsnare", 36}, {"kick", 64}, {"snare", 66}, {"crash", 65}, {"maracas", 82},
  };
  for (const DrumPin& pin : drumPins) {
    const InstrumentMatch withD = matchInstrumentForName(prefixed, pin.name, 128, 0, InstrumentKind::Drum);
    const int program = withD.instrument != nullptr ? withD.instrument->program : -1;
    CHECK(program == pin.program,
          (std::string("with the D prefix, ") + pin.name + " still reaches its drum").c_str(),
          std::to_string(program), std::to_string(pin.program));
    CHECK(withD.nameExact, (std::string(pin.name) + " reaches it EXACTLY once the D is stripped").c_str(),
          withD.nameExact ? "exact" : "weaker", "exact");
  }
  // "Dtom"/"DChh"/"Dblock" are reached through the family, since FF4's names for them are different words.
  const InstrumentMatch tom = matchInstrumentForName(prefixed, "timbale", 128, 0, InstrumentKind::Drum);
  CHECK(tom.instrument != nullptr && tom.instrument->program == 53,
        "a drum reached by family still works with the D prefix",
        tom.instrument != nullptr ? std::to_string(tom.instrument->program) : "nullptr", "53");

  // AND THE STRIP IS FOR DRUMS ONLY. A melodic instrument whose real name starts with D keeps it: the
  // query "kick" must NOT be an exact match for a melodic "Dkick", while the same name as a DRUM is.
  InstrumentModel melodicOnly;
  Instrument melodicD;
  melodicD.program = 0;
  melodicD.name = "Dkick";
  melodicD.kind = InstrumentKind::Melodic;
  melodicOnly.instruments.push_back(melodicD);
  const InstrumentMatch melodicMatch =
      matchInstrumentForName(melodicOnly, "kick", -1, 0, InstrumentKind::Melodic);
  CHECK(melodicMatch.instrument != nullptr && !melodicMatch.nameExact,
        "a melodic name starting with D is not stripped", melodicMatch.nameExact ? "exact" : "weaker",
        "weaker");

  InstrumentModel drumOnly;
  Instrument drumD;
  drumD.program = 0;
  drumD.name = "Dkick";
  drumD.kind = InstrumentKind::Drum;
  drumOnly.instruments.push_back(drumD);
  const InstrumentMatch drumMatch = matchInstrumentForName(drumOnly, "kick", -1, 0, InstrumentKind::Drum);
  CHECK(drumMatch.instrument != nullptr && drumMatch.nameExact,
        "the same name as a DRUM is stripped and matches exactly",
        drumMatch.nameExact ? "exact" : "weaker", "exact");
}

void testShortAbbreviationsDoNotFireInsideWords() {
  // THE GUARD THE BRIEF ASKED FOR BY NAME, written as the pair it prevents: "str" must never match
  // "instrument". The abbreviation rule is anchored at the START of a token (a prefix, or a peeled core
  // compared for equality or prefix), so a key that appears in the MIDDLE of a word is unreachable - and
  // this test is what stops a future edit from loosening it into a substring test.
  std::string source;
  const InstrumentModel model = ff7Model(&source);
  const Instrument* strings = model.instrumentForProgram(42);
  CHECK(strings != nullptr, "FF7's strings exists", strings != nullptr ? "yes" : "no", "yes");
  if (strings != nullptr) {
    CHECK(scoreInstrumentForName(*strings, "instrument", -1, 0, InstrumentKind::Melodic) == 0,
          "a three-letter abbreviation does not fire inside 'instrument'",
          std::to_string(scoreInstrumentForName(*strings, "instrument", -1, 0, InstrumentKind::Melodic)),
          "0");
    CHECK(scoreInstrumentForName(*strings, "the instrument", -1, 0, InstrumentKind::Melodic) == 0,
          "nor as a whole word inside a longer name",
          std::to_string(
              scoreInstrumentForName(*strings, "the instrument", -1, 0, InstrumentKind::Melodic)),
          "0");
    // AND THE POSITIVE HALF, so the guard cannot be satisfied by breaking the feature: "str" DOES reach
    // the strings family, and it does so by name.
    CHECK(scoreInstrumentForName(*strings, "str", -1, 0, InstrumentKind::Melodic) > 0,
          "'str' still reaches strings", "> 0", "> 0");
  }
  const Instrument* none =
      bestInstrumentForName(model, "zzz not an instrument", -1, 0, InstrumentKind::Melodic);
  CHECK(none == nullptr, "and a whole nonsense name still resolves to nothing",
        none != nullptr ? std::to_string(none->program) : "nullptr", "nullptr");
}

// --- THE GROUPED MODEL: one source instrument owning many regions -----------------------------------
//
// The user's report that produced this path: FFX's piano read as "20 different regions in the list"
// instead of "one piano instrument with all samples assigned to it", with a stereo pair's halves
// "listed in rows hard panned left and right". The FFX importer now carries `AkaoBank::instrumentLayout`
// (config/instrument_layout.h); this is the model half, tested fixture-free because it is pure
// bookkeeping over the layout.

void testNoLayoutKeepsTheOneToOneModel() {
  // THE REGRESSION GUARD, and the reason the grouped path is an OVERLOAD rather than a replacement: the
  // FF7 name catalog's 93-articulation model is asserted all over this file, and every PSF bank and
  // cartridge build still builds it. An EMPTY layout must produce that model from the same code.
  InstrumentNames names;
  names.set(0, "kick");
  names.set(92, "last");
  const InstrumentModel plain = modelFromBank(93, names);  // 3-arg, default program count
  const InstrumentModel emptyLayout = modelFromBank(93, names, 128, {});
  CHECK(emptyLayout.samples.size() == 93, "empty layout: one sample per articulation",
        std::to_string(emptyLayout.samples.size()), "93");
  CHECK(emptyLayout.instruments.size() == 128, "empty layout: one instrument per program",
        std::to_string(emptyLayout.instruments.size()), "128");
  bool sameShape = plain.instruments.size() == emptyLayout.instruments.size() &&
                   plain.samples.size() == emptyLayout.samples.size();
  bool sameAssignments = sameShape;
  bool anyRegions = false;
  for (std::size_t i = 0; sameAssignments && i < emptyLayout.instruments.size(); ++i) {
    const Instrument& want = plain.instruments[i];
    const Instrument& got = emptyLayout.instruments[i];
    sameAssignments = want.program == got.program && want.samples == got.samples &&
                      want.name == got.name && want.regions.empty() && got.regions.empty();
    if (!got.regions.empty()) anyRegions = true;
  }
  CHECK(sameShape, "empty layout: the same sample/instrument counts as the 3-arg call",
        std::to_string(emptyLayout.instruments.size()) + "/" +
            std::to_string(emptyLayout.samples.size()),
        std::to_string(plain.instruments.size()) + "/" + std::to_string(plain.samples.size()));
  CHECK(sameAssignments, "empty layout: the same program/sample assignment, and NO regions",
        sameAssignments ? "same" : "differs", "same");
  CHECK(!anyRegions, "empty layout: no instrument grew a key map", anyRegions ? "yes" : "no", "no");
  // And the FF7 93-articulation shape the name tests rely on, read directly.
  CHECK(plain.instruments[42].samples.size() == 1 && plain.instruments[42].samples[0] == 42,
        "FF7 shape: program 42 still owns sample 42",
        std::to_string(plain.instruments[42].samples.size()), "1");
}

void testGroupedLayoutBuildsOneInstrumentWithItsRegions() {
  InstrumentNames names;
  names.set(0, "piano L");
  names.set(1, "piano R");
  std::vector<akseq::config::BankInstrumentLayout> layout(1);
  layout[0].name = "WD 130 instrument 0";
  // A stereo pair over the low keys and a single centred region above it, in the layout's own order:
  // left hard LEFT (0), right hard RIGHT (127), then centre (64).
  layout[0].regions.push_back({0, 0, 59, 0, 128});
  layout[0].regions.push_back({1, 0, 59, 127, 255});
  layout[0].regions.push_back({2, 60, 127, 64, 200});
  // A pair half with NO key range of its own (low 128, high 127): the driver still keys it as the
  // second voice of the left half, so the row is kept exactly as the source states it - not clamped
  // into 127..127, which would make `regionForKey(127)` select a region no key on the source selects.
  layout[0].regions.push_back({2, 128, 127, 127, 255});
  // A sample named by a region the bank does not have is dropped rather than turned into a dead id.
  layout[0].regions.push_back({99, 0, 127, 64, 0});

  const InstrumentModel model = modelFromBank(3, names, 128, layout);
  CHECK(model.samples.size() == 3, "grouped: the sample list is still one per articulation",
        std::to_string(model.samples.size()), "3");
  CHECK(model.instruments.size() == 1, "grouped: ONE instrument, not one per articulation",
        std::to_string(model.instruments.size()), "1");
  if (model.instruments.size() != 1) return;
  const Instrument& instrument = model.instruments[0];
  CHECK(instrument.program == 0, "grouped: the instrument's program is its index",
        std::to_string(instrument.program), "0");
  CHECK(instrument.name == "WD 130 instrument 0", "grouped: the source's name is the instrument's",
        instrument.name, "WD 130 instrument 0");
  CHECK(instrument.regions.size() == 4,
        "grouped: the layout's regions (the pair half included), minus the unplayable one",
        std::to_string(instrument.regions.size()), "4");
  CHECK(instrument.samples.size() == 3 && instrument.samples[0] == 0 && instrument.samples[1] == 1 &&
            instrument.samples[2] == 2,
        "grouped: all its samples attached once each, in region order",
        std::to_string(instrument.samples.size()), "3");
  if (instrument.regions.size() == 4) {
    // THE STEREO PAIR, which is the user-visible half of the request: the two rows are the SAME key
    // range and the pans are hard LEFT and hard RIGHT.
    const akseq::config::InstrumentRegion& left = instrument.regions[0];
    const akseq::config::InstrumentRegion& right = instrument.regions[1];
    CHECK(left.lowKey == 0 && left.highKey == 59 && right.lowKey == 0 && right.highKey == 59,
          "grouped: the pair's two rows cover the same keys", "0..59 / 0..59", "0..59 / 0..59");
    CHECK(left.pan == 0, "grouped: the left half is hard LEFT (0)", std::to_string(left.pan), "0");
    CHECK(right.pan == 127, "grouped: the right half is hard RIGHT (127)", std::to_string(right.pan),
          "127");
    CHECK(instrument.regions[2].pan == 64, "grouped: a centred region stays centred",
          std::to_string(instrument.regions[2].pan), "64");
    CHECK(left.sample == 0 && right.sample == 1 && instrument.regions[2].sample == 2,
          "grouped: each region names its articulation as the sample id", "0/1/2", "0/1/2");
    // THE EMPTY RANGE IS PRESERVED, and the first-match rule still skips it.
    const akseq::config::InstrumentRegion& half = instrument.regions[3];
    CHECK(half.lowKey == 128 && half.highKey == 127 && half.pan == 127,
          "grouped: a pair half's empty range is kept as the source states it",
          std::to_string(half.lowKey) + ".." + std::to_string(half.highKey), "128..127");
    const akseq::config::InstrumentRegion* atTop = instrument.regionForKey(127);
    CHECK(atTop != nullptr && atTop->pan == 64,
          "grouped: the empty-range half is never the key's region (the centred row wins instead)",
          atTop != nullptr ? std::to_string(atTop->pan) : "nullptr", "64");
    // The driver's first-match rule resolves a note through the map, and the pane's keyboard shading
    // uses the same call, so this is what a key on the pair actually gets.
    const akseq::config::InstrumentRegion* atKey = instrument.regionForKey(30);
    CHECK(atKey != nullptr && atKey->pan == 0,
          "grouped: a key on the pair resolves to the left row (first match wins)",
          atKey != nullptr ? std::to_string(atKey->pan) : "nullptr", "0");
  }
  // ONE ROW IN THE LIST. `labelForProgram` is what the list and the track rows read.
  CHECK(model.labelForProgram(0) == "WD 130 instrument 0", "grouped: the list label is the name",
        model.labelForProgram(0), "WD 130 instrument 0");
  CHECK(model.instrumentForProgram(1) == nullptr,
        "grouped: programs the source does not declare are not padded with silent rows",
        model.instrumentForProgram(1) != nullptr ? "a record" : "nullptr", "nullptr");
}

void testGroupedLayoutDeduplicatesASampleNamedTwice() {
  // A region map may name one articulation from two key zones (the same sample split around a gap). The
  // instrument ASSIGNS that sample once: listing the id twice would make the tooltip and the manifest
  // claim two samples where the bank has one.
  std::vector<akseq::config::BankInstrumentLayout> layout(1);
  layout[0].name = "one sample, two zones";
  layout[0].regions.push_back({7, 0, 20, 0, 128});
  layout[0].regions.push_back({7, 40, 60, 127, 255});
  const InstrumentModel model = modelFromBank(8, InstrumentNames{}, 128, layout);
  CHECK(model.instruments.size() == 1, "dedupe: one instrument",
        std::to_string(model.instruments.size()), "1");
  if (model.instruments.size() != 1) return;
  CHECK(model.instruments[0].regions.size() == 2, "dedupe: both key zones are kept",
        std::to_string(model.instruments[0].regions.size()), "2");
  CHECK(model.instruments[0].samples.size() == 1 && model.instruments[0].samples[0] == 7,
        "dedupe: the sample is assigned once", std::to_string(model.instruments[0].samples.size()),
        "1");
}

void testLayoutPerSampleInstrumentsAndDrumMark() {
  // THE SHAPE THE SNAPSHOT-BUILT BANKS NOW DECLARE (docs/150): one single-sample instrument per bank
  // row, with the percussion rows marked as kit pieces. Pinned here, fixture-free, because it is the
  // model half of that fix: `BankInstrumentLayout::drum` is what makes an N-SPC/Suzuki percussion row
  // (whose name is "Drum 0" - a word `inferInstrumentKindFromName` CANNOT read, the classifier's
  // families are snare/kick/cymbal/...) a Drum instead of another melodic instrument.
  std::vector<akseq::config::BankInstrumentLayout> layout(3);
  for (std::size_t i = 0; i < layout.size(); ++i) {
    layout[i].name = i == 2 ? "Drum 0" : ("Instrument " + std::to_string(i));
    layout[i].regions.push_back({static_cast<int>(i), 0, 127, 64, -1});
    layout[i].drum = i == 2;
  }
  const InstrumentModel model = modelFromBank(3, InstrumentNames{}, 128, layout);
  CHECK(model.instruments.size() == 3, "per-sample layout: one instrument per row",
        std::to_string(model.instruments.size()), "3");
  if (model.instruments.size() != 3) return;
  for (std::size_t i = 0; i < 3; ++i) {
    CHECK(model.instruments[i].samples.size() == 1 &&
              model.instruments[i].samples[0] == static_cast<int>(i),
          ("per-sample layout: instrument " + std::to_string(i) + " owns exactly its own sample").c_str(),
          std::to_string(model.instruments[i].samples.size()), "1");
  }
  CHECK(model.instruments[0].kind == InstrumentKind::Melodic,
        "per-sample layout: a melodic row stays melodic",
        model.instruments[0].kind == InstrumentKind::Melodic ? "melodic" : "drum", "melodic");
  CHECK(model.instruments[2].kind == InstrumentKind::Drum,
        "per-sample layout: the drum-flagged row IS a kit piece (its name alone cannot say so)",
        model.instruments[2].kind == InstrumentKind::Drum ? "drum" : "melodic", "drum");
  CHECK(model.instruments[2].drumNote == kDrumNoteAny,
        "per-sample layout: the kit piece is percussion with no assigned note",
        std::to_string(model.instruments[2].drumNote), std::to_string(kDrumNoteAny));
  CHECK(model.instruments[0].drumNote == kDrumNoteUnassigned,
        "per-sample layout: a melodic row gets no drum note",
        std::to_string(model.instruments[0].drumNote), std::to_string(kDrumNoteUnassigned));
  CHECK(model.instruments[2].drumRecords.empty(),
        "per-sample layout: a full-keyboard 0..127 drum row does not invent 128 drum records",
        std::to_string(model.instruments[2].drumRecords.size()), "0");
}

void testGroupedDrumLayoutPopulatesDrumRecords() {
  std::vector<akseq::config::BankInstrumentLayout> layout(1);
  layout[0].name = "Instrument 79";
  layout[0].drum = true;
  layout[0].regions.push_back({0, 36, 36, 12, 12});
  layout[0].regions.push_back({1, 60, 60, 127, 127});
  layout[0].regions.push_back({-1, 62, 62, 64, 64});
  layout[0].regions.push_back({99, 64, 64, 64, 64});
  const InstrumentModel model = modelFromBank(2, InstrumentNames{}, 128, layout);
  CHECK(model.instruments.size() == 1, "grouped drum: one instrument",
        std::to_string(model.instruments.size()), "1");
  if (model.instruments.size() != 1) return;
  const Instrument& instrument = model.instruments[0];
  CHECK(instrument.kind == InstrumentKind::Drum, "grouped drum: marked Drum",
        instrument.kind == InstrumentKind::Drum ? "drum" : "melodic", "drum");
  CHECK(instrument.regions.size() == 3, "grouped drum: keeps 3 valid/hole regions",
        std::to_string(instrument.regions.size()), "3");
  CHECK(instrument.drumRecords.size() == 3, "grouped drum: populates 3 drumRecords",
        std::to_string(instrument.drumRecords.size()), "3");
  CHECK(instrument.samples.size() == 2 && instrument.samples[0] == 0 && instrument.samples[1] == 1,
        "grouped drum: deduplicates playable samples",
        std::to_string(instrument.samples.size()), "2");
  if (instrument.drumRecords.size() == 3) {
    CHECK(instrument.drumRecords[0].key == 36 && instrument.drumRecords[0].relUnityKey == 36 &&
              instrument.drumRecords[0].sample == 0 && instrument.drumRecords[0].pan == 12 &&
              instrument.drumRecords[0].volume == 127 && instrument.drumRecords[0].reverb == 1,
          "grouped drum: record 0 copies key/relUnity/sample/pan/volume/reverb", "36/36/0/12/127/1",
          "36/36/0/12/127/1");
    CHECK(instrument.drumRecords[1].key == 60 && instrument.drumRecords[1].relUnityKey == 60 &&
              instrument.drumRecords[1].sample == 1 && instrument.drumRecords[1].pan == 127 &&
              instrument.drumRecords[1].volume == 127 && instrument.drumRecords[1].reverb == 1,
          "grouped drum: record 1 copies key/relUnity/sample/pan/volume/reverb", "60/60/1/127/127/1",
          "60/60/1/127/127/1");
    CHECK(instrument.drumRecords[2].key == 62 && instrument.drumRecords[2].relUnityKey == 62 &&
              instrument.drumRecords[2].sample == -1 && instrument.drumRecords[2].pan == 64 &&
              instrument.drumRecords[2].volume == 127 && instrument.drumRecords[2].reverb == 1,
          "grouped drum: hole record keeps sample -1", "62/62/-1/64/127/1",
          "62/62/-1/64/127/1");
  }
}

// ---------------------------------------------------------------------------------------------------
// THE PATCH CATALOGUE A MIDI IMPORT RESOLVES AGAINST (docs/160, instrument_model.h)
// ---------------------------------------------------------------------------------------------------
//
// THE DEFECT THIS API REPLACES. On a bare launch no song has loaded, so the shell's model was EMPTY when a
// MIDI file was imported: the file's GM program numbers became the target's program numbers unchanged and
// the modal showed `program 57` with no instrument. The import must resolve through the OUTPUT DRIVER's own
// catalogue instead; the numbers below are MEASURED from `library/banks/ff7.instruments.json` (committed data,
// not a fixture), where FF7 program 46 is "flute" on GM patch 73 and program 33 is "trombone" on GM patch 57.
void testFf7DriverCatalogueIsTheImportResolvedModel() {
  using akseq::config::GmCatalogueSummary;
  using akseq::config::instrumentModelFromDriverCatalogue;
  using akseq::config::summarizeGmCatalogue;

  const InstrumentModel ff7 = instrumentModelFromDriverCatalogue("ff7");
  CHECK(!ff7.empty(), "ff7 catalogue: the driver's catalogue builds a model",
        ff7.empty() ? "empty" : "non-empty", "non-empty");
  CHECK(ff7.instruments.size() == 128, "ff7 catalogue: one program per FF7 program number",
        std::to_string(ff7.instruments.size()), "128");

  // THE JOIN THE WHOLE FIX IS ABOUT: GM 73 bank 0 is FF7 program 46, the flute.
  const Instrument* gm73 = ff7.instrumentForGm(0, 73);
  CHECK(gm73 != nullptr, "ff7 catalogue: GM 73 bank 0 resolves", gm73 ? "found" : "nullptr", "found");
  CHECK(gm73 != nullptr && gm73->program == 46, "ff7 catalogue: GM 73 resolves to program 46",
        gm73 ? std::to_string(gm73->program) : "nullptr", "46");
  CHECK(gm73 != nullptr && gm73->name == "flute", "ff7 catalogue: program 46 is named flute",
        gm73 ? gm73->name : "nullptr", "flute");

  // THE COUNT THE MODAL AND THE REPORT QUOTE. MEASURED, not guessed: 128 programs, 99 declaring a GM patch in
  // 0..127, 55 distinct patch numbers.
  const GmCatalogueSummary summary = summarizeGmCatalogue(ff7);
  CHECK(summary.programs == 128, "ff7 catalogue: the summary counts 128 programs",
        std::to_string(summary.programs), "128");
  CHECK(summary.declaring == 99, "ff7 catalogue: 99 programs declare a GM patch",
        std::to_string(summary.declaring), "99");
  CHECK(summary.distinctPatches == 55, "ff7 catalogue: 55 distinct GM patch numbers",
        std::to_string(summary.distinctPatches), "55");
  CHECK(summary.usable(), "ff7 catalogue: a catalogue with claimants is usable",
        summary.usable() ? "usable" : "unusable", "usable");

  // PROGRAM-INDEXED CATALOGUES ONLY. FF4's file is keyed by the ROM's sample id and FF5's by library index, so
  // writing those keys as ProgramChange programs would address different sounds: both answer EMPTY, as does a
  // driver with no catalogue, rather than another driver's list.
  CHECK(instrumentModelFromDriverCatalogue("ff4").empty(),
        "ff7 catalogue: ff4 is not program-indexed and answers empty",
        instrumentModelFromDriverCatalogue("ff4").empty() ? "empty" : "non-empty", "empty");
  CHECK(instrumentModelFromDriverCatalogue("ff5").empty(),
        "ff7 catalogue: ff5 is not program-indexed and answers empty",
        instrumentModelFromDriverCatalogue("ff5").empty() ? "empty" : "non-empty", "empty");
  CHECK(instrumentModelFromDriverCatalogue("nope").empty(),
        "ff7 catalogue: an unknown driver answers empty",
        instrumentModelFromDriverCatalogue("nope").empty() ? "empty" : "non-empty", "empty");
}

// THE STANDARD GM CATALOGUE, for a target with no instrument list of its own: program N is GM patch N, plus
// one Drum-kind instrument per GM percussion note 35..81 at programs 128..174.
void testStandardGeneralMidiCatalogueIsTheGmIdentity() {
  using akseq::config::standardGeneralMidiModel;

  const InstrumentModel gm = standardGeneralMidiModel();
  CHECK(gm.instruments.size() == 175, "GM catalogue: 128 programs plus 47 kit pieces",
        std::to_string(gm.instruments.size()), "175");

  // PROGRAM 73 IS GM PATCH 73, named from GM's own list -- the identity that makes an import through this
  // catalogue write the file's GM numbers unchanged.
  const Instrument* flute = gm.instrumentForProgram(73);
  CHECK(flute != nullptr, "GM catalogue: program 73 exists", flute ? "found" : "nullptr", "found");
  CHECK(flute != nullptr && flute->name == "Flute", "GM catalogue: program 73 is named Flute",
        flute ? flute->name : "nullptr", "Flute");
  CHECK(flute != nullptr && flute->generalMidiPatch == 73,
        "GM catalogue: program 73 declares GM patch 73",
        flute ? std::to_string(flute->generalMidiPatch) : "nullptr", "73");

  // THE KIT PIECE FOR NOTE 38 (the snare): program 128 + (38 - 35) = 131, Drum kind, and the note reads back.
  const int snareProgram = 128 + (38 - 35);
  const Instrument* snare = gm.instrumentForProgram(snareProgram);
  CHECK(snare != nullptr, "GM catalogue: the note-38 kit piece has a program",
        snare ? "found" : "nullptr", "found");
  CHECK(snare != nullptr && snare->kind == InstrumentKind::Drum,
        "GM catalogue: the note-38 kit piece is Drum kind",
        snare ? std::to_string(static_cast<int>(snare->kind)) : "nullptr", "1");
  CHECK(snare != nullptr && snare->drumNote == 38, "GM catalogue: the note-38 kit piece carries note 38",
        snare ? std::to_string(snare->drumNote) : "nullptr", "38");
  CHECK(gm.drumNoteForProgram(snareProgram) == 38,
        "GM catalogue: drumNoteForProgram reads the kit piece's note back",
        std::to_string(gm.drumNoteForProgram(snareProgram)), "38");

  // A KIT PIECE NEVER CLAIMS A GM PROGRAM: GM 38 bank 0 resolves to the melodic program 38, not the snares.
  const Instrument* gm38 = gm.instrumentForGm(0, 38);
  CHECK(gm38 != nullptr && gm38->program == 38,
        "GM catalogue: GM 38 resolves to the melodic program 38, not a kit piece",
        gm38 ? std::to_string(gm38->program) : "nullptr", "38");
  CHECK(gm38 != nullptr && gm38->kind == InstrumentKind::Melodic,
        "GM catalogue: the GM 38 answer is a melodic instrument",
        gm38 ? std::to_string(static_cast<int>(gm38->kind)) : "nullptr", "0");
}

}  // namespace

int main() {
  testNamesMigrateToSamplesWithoutLoss();
  testBankSourcesLandOnSamplesNotOnUntouchedInstruments();
  testInstrumentsAreSeparateObjectsFromSamples();
  testUserFieldsExistAndDefaultToUnset();
  testSampleAssignmentIsAList();
  testDrumFlagIsSeparateFromObservedUse();
  testManifestRoundTripsEveryUserField();
  testManifestIgnoresWhatItDoesNotKnow();
  testInstrumentJsonRoundTrips();
  testGmClaimantsExposeAllSixGm48Strings();
  testGmClaimantsMarkSameBankExactAmbiguity();
  testGmClaimantsRejectNonGmPatchesAndReportSampleFallback();
  testEveryFf4SampleFindsItsFf7Instrument();
  testTheSameNameWrittenDifferentlyMatchesTheSame();
  testKindIsAHardFilter();
  testNothingMatchingIsNotIndexZero();
  testGmStillLinksWhenTheNameSaysNothing();
  testKindInferenceFromANameAndAPatch();
  testGuitarIsNotAnsweredByFretNoise();
  testInstrumentJsonIntoAnEmptyModelLeavesNoSamples();
  testADrumNoteIsANoteAndNotAProgram();
  testTheFf4DataSatisfiesTheContractTheModalNeeds();
  testTheRealFf7VocabularyIsReachedByName();
  testTheRealFf7DrumRowsCarryKitPieces();
  testTheDrumDPrefixIsHandledAndOnlyForDrums();
  testShortAbbreviationsDoNotFireInsideWords();
  testNoLayoutKeepsTheOneToOneModel();
  testGroupedLayoutBuildsOneInstrumentWithItsRegions();
  testGroupedLayoutDeduplicatesASampleNamedTwice();
  testLayoutPerSampleInstrumentsAndDrumMark();
  testGroupedDrumLayoutPopulatesDrumRecords();
  testFf7DriverCatalogueIsTheImportResolvedModel();
  testStandardGeneralMidiCatalogueIsTheGmIdentity();

  std::printf("instrument_model: %d checks, %d failures\n", checks, failures);
  return failures == 0 ? 0 : 1;
}
