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
    std::printf("ff5_gm_json: no FF5SNES/instruments.json beside this build; skipping\n");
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
    int gm;
    bool drum;
  };
  // The 40 named samples, as tools/fill_ff5_gm.py assigns them. Spelled out here on purpose: a test
  // that recomputed them from the same table the generator uses would agree with a wrong generator.
  const Named kNamed[] = {
      {1, "sfx1", -1, false},        {2, "sfx2", -1, false},
      {3, "sfx3", -1, false},        {4, "sfx4", -1, false},
      {5, "sfx5", -1, false},        {6, "kick", 35, true},
      {7, "rsnare", 40, true},       {8, "hsnare", 38, true},
      {9, "crash", 49, true},        {10, "toms", 47, false},
      {11, "chh", 42, true},         {12, "ohh", 46, true},
      {13, "timpani", 47, false},    {14, "glock", 9, false},
      {15, "fm1", 81, false},        {16, "strings", 48, false},
      {17, "choir", 52, false},      {18, "harp", 46, false},
      {19, "trumpet", 56, false},    {20, "oboe", 68, false},
      {21, "flute", 73, false},      {22, "b3", 16, false},
      {23, "dulcimer", 15, false},   {24, "fm2", 90, false},
      {25, "ebass", 33, false},      {26, "lpiano", 4, false},
      {27, "musicbox", 10, false},   {28, "perezpadro", 89, false},
      {29, "dunestack", 91, false},  {30, "orchchord", 55, false},
      {31, "dguit", 27, false},      {32, "clav", 7, false},
      {33, "horn", 60, false},       {34, "bouzouki", 107, false},
      {35, "conga", 62, true},       {36, "maracas", 70, true},
      {37, "clave", 75, true},       {38, "clap", 39, true},
      {39, "guiro", 73, true},       {40, "steeldrum", 114, false},
  };
  int namedChecked = 0;
  for (const Named& want : kNamed) {
    const akseq::config::Instrument* inst = model.instrumentForProgram(want.id);
    if (inst == nullptr) {
      check(false, std::string("program ") + std::to_string(want.id) + " exists");
      continue;
    }
    const bool drum = inst->kind == akseq::config::InstrumentKind::Drum;
    check(inst->name == want.name, "program " + std::to_string(want.id) + " is '" + want.name +
                                       "' (found '" + inst->name + "')");
    check(inst->generalMidiPatch == want.gm,
          "program " + std::to_string(want.id) + " (" + want.name + ") GM " +
              std::to_string(want.gm) + " (found " + std::to_string(inst->generalMidiPatch) + ")");
    check(drum == want.drum,
          "program " + std::to_string(want.id) + " (" + want.name + ") drum flag " +
              (want.drum ? "set" : "clear"));
    ++namedChecked;
  }
  check(namedChecked == 40, "all 40 named samples were checked");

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
