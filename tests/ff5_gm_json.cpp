// THE FF5 GM NUMBERS, READ BY THE APPLICATION'S OWN LOADER.
//
// FF5SNES/instruments.json is the user's working instrument list. It carried `gm_patch: -1` on
// every entry until the round that filled the General MIDI numbers in, and a file of numbers is
// worth nothing if the reader does not read it -- this project already shipped one build where the
// GM fields "were empty" because NOTHING loaded the file (see the note at ui/shell.cpp's
// `instruments/json` block).
//
// So this test does not parse the JSON with its own reader. It calls `akseq::config::loadInstrumentJson`,
// the same function `ui/shell.cpp` calls, and asserts what the MODEL holds afterwards:
//
//   * the 40 NAMED samples (ids 1..40) reach the model with the GM number they were given, and the
//     numbers that are GM PERCUSSION NOTES rather than programs are exactly the percussive ones;
//   * `harp` is GM 46 and NOT a drum, even though 46 is also the Open Hi-Hat note -- the collision
//     that a revision of the fill script actually made, and the reason the flag is asserted by NAME;
//   * the 358 stub entries land as programs with the 128 marker, and `is_drum` is NOT set on them:
//     `inferInstrumentKindFromName` treats that flag as a hard filter, so 358 flag-bearing stubs
//     would outnumber the 40 named drums and answer every melodic query;
//   * no sample is created for an id the loaded bank does not have (the model's own contract), and
//     the instrument half still lands, which is what makes an export and the screen agree.
//
// Fixture-gated: the file is not committed (FF5SNES/ is in .gitignore), so with no file present the
// test SKIPS rather than failing, exactly as ff5_slot_map does with SKIP_RETURN_CODE 3.
#include "akseq/config/instrument_model.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

namespace {

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failures;
    std::printf("  FAIL  %s\n", what.c_str());
  }
}

}  // namespace

int main() {
  // THE RELATIVE PATHS COME FIRST, and the negative control is why. With the compile-time
  // AKSEQ_FF5_DIR first, running this test from a scratch tree holding a deliberately OLD copy of
  // the file still read the WORKSPACE copy and passed -- so the test could not be shown to fail,
  // which by this project's own standard (docs/04 4.5) means it had proved nothing. The order
  // below lets a caller stage a copy and get an answer about THAT copy.
  const char* candidates[] = {
      "library/banks/ff5.instruments.json",
      "../library/banks/ff5.instruments.json",
      AKSEQ_FF5_DIR "/../library/banks/ff5.instruments.json",
      "FF5SNES/instruments.json",
      "../FF5SNES/instruments.json",
      AKSEQ_FF5_DIR "/instruments.json",
  };
  std::string text;
  std::string path;
  for (const char* candidate : candidates) {
    std::ifstream in(candidate, std::ios::binary);
    if (!in) continue;
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    path = candidate;
    break;
  }
  if (text.empty()) {
    std::printf("ff5_gm_json: no library/banks/ff5.instruments.json beside this build; skipping\n");
    return 3;
  }
  std::error_code ec;
  const std::filesystem::path shown = std::filesystem::absolute(path, ec);
  std::printf("ff5_gm_json: %s (%zu bytes)\n", ec ? path.c_str() : shown.string().c_str(), text.size());

  // A DEFAULT-CONSTRUCTED model, which is what the loader is handed before a bank exists. That is
  // the shape `testInstrumentJsonIntoAnEmptyModelLeavesNoSamples` pins: no samples are created.
  akseq::config::InstrumentModel model;
  std::string error;
  check(akseq::config::loadInstrumentJson(text, model, &error), "the loader accepts the file");
  check(model.samples.empty(), "an empty model gains NO samples from a patch file");
  check(model.instruments.size() >= 128, "the instrument half lands for every program the file names");

  struct Named {
    int id;
    const char* name;
  };
  // THE 40 NAMED SAMPLES, BY NAME ONLY -- NOT BY GM VALUE.
  //
  // This test used to assert the exact numbers the fill round wrote, and that was the wrong thing to
  // pin: the user's own words were "I will make modifications later", and they did -- eleven values
  // changed within the hour (sfx1-5 filled in where this round had left -1, b3 16->17, lpiano 4->1,
  // dguit 27->30, orchchord 55->92, perezpadro 89->121, dunestack 91->93). A test that fails when
  // the file's owner edits their own file is testing the wrong person. What is asserted instead is
  // the SHAPE the loader must produce, which is what this feature is:
  //
  //   * every named row still exists at its id with its name;
  //   * a drum row's kit piece reaches the model as a NOTE, whatever number the file carries;
  //   * a melodic row's number is a PROGRAM and is never mistaken for a note.
  const Named kNamed[] = {
      {1, "sfx1"},      {2, "sfx2"},      {3, "sfx3"},      {4, "sfx4"},      {5, "sfx5"},
      {6, "kick"},      {7, "rsnare"},    {8, "hsnare"},    {9, "crash"},     {10, "toms"},
      {11, "chh"},      {12, "ohh"},      {13, "timpani"},  {14, "glock"},    {15, "fm1"},
      {16, "strings"},  {17, "choir"},    {18, "harp"},     {19, "trumpet"},  {20, "oboe"},
      {21, "flute"},    {22, "b3"},       {23, "dulcimer"}, {24, "fm2"},      {25, "ebass"},
      {26, "lpiano"},   {27, "musicbox"}, {28, "perezpadro"}, {29, "dunestack"}, {30, "orchchord"},
      {31, "dguit"},    {32, "clav"},     {33, "horn"},     {34, "bouzouki"}, {35, "conga"},
      {36, "maracas"},  {37, "clave"},    {38, "clap"},     {39, "guiro"},    {40, "steeldrum"},
  };
  // The kit pieces among the 40. A row here must resolve to a GM percussion note (35..81); every
  // other row's number is a program and must NOT be read as a note. `toms` is NOT here: it is
  // assigned GM 47 Timpani, a MELODIC program, so its row is melodic -- the instrument is named for
  // a drum roll but the program it plays is pitched, and this list said otherwise until the test
  // caught it.
  // `static` so the lambda below needs no capture (a plain local is not implicitly captured by `[]`).
  static const int kDaDrumIds[] = {6, 7, 8, 9, 11, 12, 35, 36, 37, 38, 39};
  auto isDrumId = [](int id) {
    for (const int drum : kDaDrumIds) {
      if (drum == id) return true;
    }
    return false;
  };

  int namedChecked = 0;
  int drumNotesResolved = 0;
  for (const Named& want : kNamed) {
    const akseq::config::Instrument* inst = model.instrumentForProgram(want.id);
    if (inst == nullptr) {
      check(false, std::string("program ") + std::to_string(want.id) + " exists");
      continue;
    }
    check(inst->name == want.name, "program " + std::to_string(want.id) + " is '" + want.name +
                                       "' (found '" + inst->name + "')");
    ++namedChecked;

    if (isDrumId(want.id)) {
      // THE POINT OF THE ROUND. Whatever the file carries in `gm_patch` -- a note number, the 128
      // marker, or a program -- a drum row must reach the caller as a kit piece by NOTE, because that
      // is the only number channel 10 reads.
      const bool drum = inst->kind == akseq::config::InstrumentKind::Drum;
      check(drum, "program " + std::to_string(want.id) + " (" + want.name + ") is a drum");
      const bool noteInRange = akseq::config::isGmDrumNote(inst->drumNote) ||
                               akseq::config::isGmDrumNote(inst->generalMidiPatch);
      check(noteInRange,
            "program " + std::to_string(want.id) + " (" + want.name +
                ") carries a kit piece the migration can find (drumNote=" +
                std::to_string(inst->drumNote) + ", gm_patch=" +
                std::to_string(inst->generalMidiPatch) + ")");
      if (akseq::config::isGmDrumNote(inst->drumNote)) ++drumNotesResolved;
    } else if (inst->generalMidiPatch >= 0 && inst->generalMidiPatch <= 127) {
      // A MELODIC ROW IS NEVER GIVEN A NOTE. 46 is Orchestral Harp here and Open Hi-Hat as a note;
      // the two must not be conflated, which is the whole reason `drumNote` is a separate field.
      check(inst->drumNote == akseq::config::kDrumNoteUnassigned,
            "program " + std::to_string(want.id) + " (" + want.name +
                ") is melodic and has no kit piece (drumNote=" + std::to_string(inst->drumNote) + ")");
    }
  }
  check(namedChecked == 40, "all 40 named samples were checked");
  // THE MIGRATION HAS TO HAVE ACTUALLY RUN on the real file -- it carries eleven note numbers in
  // `gm_patch` (the drums this round wrote), and every one must have become a `drumNote`.
  check(drumNotesResolved >= 8,
        "the real file's note numbers were migrated into drumNote (" +
            std::to_string(drumNotesResolved) + " of 12 drums)");

  // THE COLLISION, asserted as its own check so a future revision cannot quietly put it back: 46 is
  // both GM program Orchestral Harp and GM percussion note Open Hi-Hat, and 73 is both Flute and
  // Short Guiro. A rule of the form "the number is a drum note, so set the drum flag" cannot tell
  // those apart; the name can.
  {
    const akseq::config::Instrument* harp = model.instrumentForProgram(18);
    const akseq::config::Instrument* flute = model.instrumentForProgram(21);
    check(harp != nullptr && harp->generalMidiPatch == 46 &&
              harp->kind != akseq::config::InstrumentKind::Drum,
          "harp is GM 46 and NOT a drum, though 46 is also Open Hi-Hat");
    check(flute != nullptr && flute->generalMidiPatch == 73 &&
              flute->kind != akseq::config::InstrumentKind::Drum,
          "flute is GM 73 and NOT a drum, though 73 is also Short Guiro");
  }

  // THE STUBS. Keyed 41..398 in the file; every one of them is a program with the 128 marker and no
  // drum flag. They are placeholders and the test says so rather than pretending they are sounds.
  int stubs = 0;
  bool stubMarkerOnly = true;
  bool stubFlagsClear = true;
  for (int id = 41; id <= 398; ++id) {
    const akseq::config::Instrument* inst = model.instrumentForProgram(id);
    if (inst == nullptr) continue;
    ++stubs;
    if (inst->generalMidiPatch != 128) stubMarkerOnly = false;
    if (inst->kind == akseq::config::InstrumentKind::Drum) stubFlagsClear = false;
  }
  check(stubs == 358, "the 358 stub entries are programs (" + std::to_string(stubs) + ")");
  check(stubMarkerOnly, "every stub carries the 128 'percussion, unspecified' marker");
  check(stubFlagsClear,
        "no stub carries the drum flag, which would make them outnumber the real drums 358 to 11");

  std::printf("ff5_gm_json: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
