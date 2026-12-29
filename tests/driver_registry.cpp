// The music system driver registry: the numbers the Song tab shows, asserted rather than eyeballed.
//
// Fixture-free and window-free. It exists because the Song tab now puts THREE numbers on screen at once
// (the song's track count, the driver's channel count, the ARAM budget) and the user's whole point was
// that they are different numbers: "we need to keep track of both the Track count, and the hardware
// channel count. The reason of course is some songs may have more than 24 tracks but only output on the
// hardware's maximum." A test that pins them separately is what stops a later edit from collapsing them.

#include "akseq/config/driver.h"
// For the title-key check below: every driver's `title` is a catalog key, so the test resolves it rather
// than only asserting the key is non-empty. A key that is present but MISSING from the catalog would print
// as the key's own brackets in the New Song list, which is the failure the test is there to catch.
#include "akseq/loc/loc.h"
// For the SPC-writer check: every id `isSnesWriterDriverId` names must register a real writer, read
// from the output registry itself.
#include "akseq/driver/registry.h"
// For the per-writer HUB PLANNER coverage: every registered writer must be plannable through the one target planner
// (docs/189 item C/F) with a complete fidelity ledger.
#include "akseq/hub/planner.h"

#include <cstdio>
#include <string>
#include <string_view>

namespace {

int failures = 0;

void Check(bool condition, const char* what) {
  if (condition) {
    std::printf("  ok    %s\n", what);
  } else {
    std::printf("  FAIL  %s\n", what);
    ++failures;
  }
}

}  // namespace

int main() {
  using namespace akseq::config;

  std::printf("driver registry\n");

  // --- the list the user asked for ------------------------------------------------------------
  Check(drivers().size() >= 6, "the registry holds at least the six drivers the user named");
  Check(driverById("ff7") != nullptr, "FF7 is in the registry");
  Check(driverById("ff8") != nullptr, "FF8 is in the registry");
  Check(driverById("ff9") != nullptr, "FF9 is in the registry");
  Check(driverById("ff1") != nullptr, "FF1 is on the list");
  Check(driverById("ff2") != nullptr, "FF2 is on the list");
  Check(driverById("ff3") != nullptr, "FF3 is on the list");
  // FF4, FF5 AND FF6 WERE MISSING ENTIRELY between the NES line and the PlayStation one, and the list
  // jumped from FF3 to FF7 - which is not a timeline. They are the SNES line FF7's driver grew out of, and
  // docs/01 and docs/05 both record the SPC/SNES work as a planned phase, so their absence was the defect.
  Check(driverById("ff4") != nullptr, "FF4 is on the list");
  Check(driverById("ff5") != nullptr, "FF5 is on the list");
  Check(driverById("ff6") != nullptr, "FF6 is on the list");

  // TWO DRIVERS ARE NOW PLAYABLE, AND THAT IS A CORRECTION RATHER THAN A RELAXATION. FF4 has been
  // implemented end to end for several rounds — `akao_snes_v1.cpp` decodes the `.spc` and the ROM, the
  // mapping modal has its own transpose column and two audition columns, and `--selftest-snes-modal`
  // exists — while this test asserted it was `Future`. The check was enforcing a LIE about the build:
  // the SNES card in the Open modal really does open an FF4 ROM, and the driver list really did say
  // "not supported" about it. So the count is 2 (ff7 and ff4) and each is asserted BY NAME below, because
  // a bare count is satisfied by the wrong pair.
  int currentCount = 0;
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.status == DriverStatus::Current) ++currentCount;
  }
  // THREE, NOT TWO, because FF5's IMPORT NOW WORKS. Leaving FF5 `Future` while a user could open
// all 67 of its songs was the same lie FF4's entry documents: the status said "not supported"
// about a driver in use. It also had a visible cost -- `runningDriver()` refused FF5 and fell
// through to FF7, so an FF5 song reported PlayStation hardware and a 512 KiB budget.
  // FOUR, NOT THREE, because FF6'S IMPORT NOW WORKS and the same argument that moved FF4 and FF5 applies
  // to it word for word. Leaving FF6 `Future` while a user can open all 77 of its songs would be the same
  // lie: the status would say "not supported" about a driver in use, and `runningDriver()` refuses a
  // non-Current driver, so an FF6 song's Song Info pane would report the PLAYSTATION's hardware -- "PS1
  // SPU", "ARAM PSX", a 512 KiB budget -- for a Super Famicom game with 64 KiB and eight voices.
  //
  // MEASURED, before this line changed: the ROM lists 77 songs, `--snes-song 0` and `--snes-song 55` both
  // import at exit 0, all 77 convert and encode, and all 77 build a sample bank whose 1109 named programs
  // resolve. `Current` means "this build plays it", which is now the case.
  // SIX, NOT FOUR: FF8 AND FF9 ARE CURRENT NOW (2026-10-18). Their input drivers have imported their whole
  // corpora for rounds, and this round added the OUTPUT drivers: a converted song can be exported as a
  // VERSION_3_1 MiniPSF (ff8.psflib) or a self-contained VERSION_3_2 PSF, verified by exporting and
  // re-importing the result (docs/85). The status now says what the build does in both directions.
  // TEN NOW (2026-10-20): the four PlayStation non-AKAO input systems were added and are `Current` because
  // this build imports and plays their retail corpora end to end (docs/100/101/102/103), and because
  // `runningDriver()` refuses a non-Current row, which would report the wrong hardware for a loaded song.
  // ELEVEN NOW (2026-10-20, the CT round): `ct` is Chrono Trigger's V4-CT OUTPUT target (docs/94 §9). It is
  // `Current` for the same reason ff4/ff5/ff6 are: the writer exists and a same-game CT `.spc` exports
  // through it into a file that re-decodes 1:1 (tests/ct_spc_export.cpp). A `Future` row would make the
  // Song List refuse to offer a target the build really writes.
  // FIFTEEN NOW (2026-10-21, the NDS round): ctds/ff3ds/ff4ds are three rows for ONE Nitro 2SF/SDAT input
  // decoder (the Sony/TOSE precedent). They are `Current` because this build imports and plays the three
  // DS sets end to end and exports them to the FF9 target (docs/121), and because `runningDriver()` refuses
  // a non-Current row, which would report the wrong hardware for a loaded DS song. XG (xgpsx) is the
  // twelfth, added with docs/118.
  // SEVENTEEN (2026-10-21, the PS2 round) BECAME TWENTY when the N-SPC round landed its three
  // rows (actraiser, actraiser2, smw — commit 3f8843b). The ffx row is the Square PS2/SPU2 input
  // family — PSF2 containers with a Square BGM + WD bank (docs/122/123). `Current` because this
  // build imports and plays all 92 FFX fixtures end to end through the registered ffx input
  // driver (tests/ffx_import). THE EXACT TOTAL IS A FLOOR, NOT A CEILING: it was 16, then 17
  // (ffx), then 20 (N-SPC), and grew again with the SPC700 profiles — every round that lands a
  // playable row has had to come here. What must hold is that the NAMED rows below are Current
  // (the real contract — a status lagging the code is what this block exists to catch), so the
  // count only guards against rows silently losing Current.
  Check(currentCount >= 20,
        "at least twenty drivers are marked Current (the named rows below are the contract; the "
        "total has grown every round that lands a playable row)");
  Check(driverById("ffx") != nullptr &&
            driverById("ffx")->akaoVersion == akseq::config::AkaoVersion::SquarePs2,
        "the ffx row exists and names the Square PS2 enumerator (not an AKAO version)");
  Check(driverById("ffx")->budget.channels == 48 &&
            driverById("ffx")->budget.aramBytes == 2u * 1024u * 1024u &&
            driverById("ffx")->budget.maxTracks == 0,
        "ffx states the PS2 hardware: 48 voices, 2 MB sample RAM, no fixed track ceiling (docs/123 §123.6)");
  Check(akseq::config::preferredOutputTargetForSource("ffx") == "ffx",
        "an FFX source targets the ffx PSF2 writer — input and output match by id "
        "(the user's 2026-10-22 ruling; same-id answers first, the table agrees)");
  Check(akseq::config::preferredOutputTargetForSource("xgpsx") == "xgpsx" &&
            akseq::driver::outputTargetForSource("xgpsx") != nullptr &&
            akseq::driver::outputTargetForSource("xgpsx")->id() == "xgpsx",
        "a Xenogears source targets its own xgpsx playback driver, not the FF9 conversion target");
  Check(driverById("ff7")->status == DriverStatus::Current, "FF7 is Current");
  Check(driverById("ff5psx")->status == DriverStatus::Current,
        "ff5psx is Current, because this build really does open FF5 PSX music");
  Check(driverById("ctpsx")->status == DriverStatus::Current,
        "ctpsx is Current, because this build really does open Chrono Trigger PSX music");
  // THE NDS ROWS: the same rule as every other source row, asserted by name and with their hardware facts.
  Check(driverById("ctds") != nullptr && driverById("ctds")->status == DriverStatus::Current,
        "ctds is Current, because this build really does open Chrono Trigger DS songs");
  Check(driverById("ff3ds") != nullptr && driverById("ff3ds")->status == DriverStatus::Current,
        "ff3ds is Current, because this build really does open Final Fantasy III DS songs");
  Check(driverById("ff4ds") != nullptr && driverById("ff4ds")->status == DriverStatus::Current,
        "ff4ds is Current, because this build really does open Final Fantasy IV DS songs");
  Check(driverById("nds") != nullptr && driverById("nds")->status == DriverStatus::Current,
        "the general nds row exists for a standard Nitro archive whose game is not identified");
  Check(driverById("ctds")->akaoVersion == AkaoVersion::NdsSdat,
        "the NDS rows carry their own version enumerator, not an AKAO one");
  Check(driverById("ctds")->budget.channels == 16 && driverById("ctds")->budget.maxTracks == 16,
        "a DS song is 16 fixed hardware channels and the SSEQ track table is that assignment");
  Check(akseq::config::preferredOutputTargetForSource("ctds") == "ff9" &&
            akseq::config::preferredOutputTargetForSource("ff3ds") == "ff9" &&
            akseq::config::preferredOutputTargetForSource("ff4ds") == "ff9",
        "every NDS source targets the FF9 writer by default");
  Check(driverById("ff4")->status == DriverStatus::Current,
        "FF4 is Current, because this build really does open FF4 music");
  // AND THE STATUS MUST NOT LAG THE CODE EITHER. This assertion used to insist FF5 stay `Future` on the
  // grounds that "a user still cannot open an FF5 song". That stopped being true: all 67 FF5 ROM songs
  // import, decode and convert, and the `.spc` route works beside them. Leaving it `Future` had a measured
  // cost rather than being merely stale -- `runningDriver()` refuses a non-Current driver and fell through
  // to FF7, so an FF5 song reported "PS1 SPU" and a 512 KiB ARAM budget for a Super Famicom game with
  // 64 KiB. `Current` means "this build plays it", which is now the case.
  Check(driverById("ff5")->status == DriverStatus::Current,
        "FF5 is Current: its songs open, decode and convert");
  Check(driverById("ff6")->status == DriverStatus::Current,
        "FF6 is Current: its 77 ROM songs open, decode, convert and build a bank");
  // FF6'S OWN BUDGET NUMBERS, asserted because they are the facts the pane reports and because a
  // PlayStation figure here is the exact defect FF4's and FF5's entries were flipped to fix.
  Check(driverById("ff6")->budget.channels == 8, "FF6 outputs on all eight SPC700 voices");
  Check(driverById("ff6")->budget.aramBytes == 64u * 1024u,
        "FF6's budget is the SPC700's 64 KiB, not a PlayStation figure");
  Check(driverById("ff6")->budget.maxTracks == 8,
        "FF6's track ceiling is eight, because the V4 song header is eight pointers");
  Check(defaultDriver().status == DriverStatus::Current, "the default driver is the Current one");
  Check(defaultDriver().id == kDefaultDriverId, "defaultDriver() resolves kDefaultDriverId");

  // A `Current` DRIVER MUST CARRY A REAL HARDWARE BUDGET, which is what stops the status from being a
  // label with nothing behind it. `aramBytes == 0` means "not yet established" and is only honest on a
  // placeholder, so every Current entry has to name the memory it actually plays from.
  {
    bool everyCurrentNamesItsMemory = true;
    for (const MusicSystemDriver& driver : drivers()) {
      if (driver.status == DriverStatus::Current && driver.akaoVersion != AkaoVersion::ImpulseTracker &&
          driver.budget.aramBytes == 0) {
        everyCurrentNamesItsMemory = false;
      }
    }
    Check(everyCurrentNamesItsMemory, "every Current hardware driver names a real ARAM budget");
    Check(driverById("it")->budget.aramBytes == 0,
          "IT software mixer declares no fixed hardware ARAM ceiling");
    Check(driverById("ff4")->budget.aramBytes == 64u * 1024u,
          "FF4's budget is the SPC700's 64 KiB, not a PlayStation figure");
    Check(driverById("ff5")->budget.aramBytes == 64u * 1024u,
          "FF5's budget is the SPC700's 64 KiB");
    Check(driverById("ff5")->budget.channels == 8,
          "FF5 outputs on all eight SPC voices (docs/44 section 2.1: dp $BF uses all eight bits)");
    Check(driverById("ff5")->budget.maxTracks == 8,
          "FF5's track ceiling is eight, because the song header is eight pointers and nothing more");
  }

  // ---- THE ARAM PANE'S CHIP LABEL: EXACTLY TWO, AND THE RUNNING ONE WINS ---------------------------
  //
  // The user, after seeing an FF4 import label its memory "ff4" and then "SNES": "I'm not sure how you
  // called it ff4 when it's technically playing back from the ff7 engine though, that's what concerns
  // me. There should only be 2 labels there." The pane is a budget, so its label names the hardware
  // whose budget is being drawn - and that is the RUNNING driver, not the console the song came from.
  {
    std::string psx = std::string(driverChipLabel(*driverById("ff7")));
    std::string snes = std::string(driverChipLabel(*driverById("ff4")));
    Check(psx == "PSX", "the PlayStation driver's label is PSX");
    Check(snes == "SNES/SFC", "the SNES trilogy's label is SNES/SFC");
    Check(psx != snes, "the two labels are distinct");
    int labelCount = 0;
    bool onlyKnown = true;
    for (const MusicSystemDriver& driver : drivers()) {
      const std::string label(driverChipLabel(driver));
      // THE THIRD AND FOURTH WORDS ARE "PS2" AND "N64": the ffx row is a second
      // PlayStation-class chip whose budget is real and DISTINCT (48 voices, 2 MiB), and N64
      // is 16 voices.
      if (label != psx && label != snes && label != "PS2" && label != "N64" && label != "GC" &&
          label != "PC" && label != "GENESIS" && label != "SEGA CD" && label != "32X") {
        onlyKnown = false;
      }
      if (label == psx) ++labelCount;
    }
    Check(onlyKnown, "every driver's chip label is one of the known platform strings");
    Check(std::string(driverChipLabel(*driverById("it"))) == "PC",
          "IT takes the PC chip label rather than PSX");
    // AND WHAT A SESSION ACTUALLY SHOWS. The SNES card in the Open modal imports an FF4 song and stamps
    // `driverId_ = "ff4"` for PROVENANCE, but the song PLAYS through the FF7 engine, so the pane must draw
    // PlayStation numbers and say PSX. That is the whole point of the user's complaint quoted above: the
    // label names the budget being drawn, which is the RUNNING driver's, not the console the song came
    // from. FF4's own `Current` status does not change this — being able to import FF4 music and being
    // able to play it on FF4's own engine are different facts, and only the first is true here.
    Check(std::string(driverChipLabel(defaultDriver())) == "PSX",
          "the running driver's label is PSX, whatever game the song came from");
    Check(std::string(driverChipLabel(*driverById("ff4"))) == "SNES/SFC",
          "FF4's own budget is a SNES budget even though this build does not play on it");
  }

  // ONE STATE FOR "NOT YET", NOT TWO. These assertions used to require `Todo` for FF1/FF2/FF3, on the
  // reading that "To-Do" was the user's own word and distinct from "future". The user then collapsed the
  // two: "Under New Song, why use future and todo? use Future for everything." Two words for one state made
  // the list read as two shelves when it is one, so every non-current driver is `Future` and NO ENTRY uses
  // `Todo` any more. The enum keeps the enumerator because a caller outside this test may still name it; the
  // data does not.
  //
  // The distinction that must NOT be lost, and is asserted instead: `Future` and `Current` are different
  // states with different catalog keys, because one is a promise and the other is what the build can open.
  Check(driverById("ff1")->status == DriverStatus::Future, "FF1 is Future, not Todo");
  Check(driverById("ff2")->status == DriverStatus::Future, "FF2 is Future, not Todo");
  Check(driverById("ff3")->status == DriverStatus::Future, "FF3 is Future, not Todo");
  Check(driverById("ff4")->status == DriverStatus::Current,
        "FF4 is Current, not Future: this build really does open FF4 music");
  Check(driverById("ff5")->status == DriverStatus::Current, "FF5 is Current");
  // FF6 WAS THE LAST SNES DRIVER ON THIS LINE, and it moved for the same measured reason the other two did:
  // its 77 ROM songs list, import and convert, and its sample bank builds for every one of them. A driver
  // this build can play is not a promise, and this line is where the registry says which it is.
  Check(driverById("ff6")->status == DriverStatus::Current,
        "FF6 is Current, not Future: this build opens, converts and banks its 77 ROM songs");
  int todoCount = 0;
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.status == DriverStatus::Todo) ++todoCount;
  }
  Check(todoCount == 0, "no driver uses Todo, so the list shows one state for 'not yet'");

  // EVERY DRIVER NAMES ITSELF FROM THE CATALOG, not with a literal in the registry. A driver added without
  // its title key would print the key's own brackets in the New Song list. `Check` takes a `const char*`, so
  // the per-driver detail goes through the failure line rather than a built string, and the new entries are
  // named individually.
  int titled = 0;
  for (const MusicSystemDriver& driver : drivers()) {
    if (!driver.title.empty() && !akseq::loc::tr(driver.title).empty()) ++titled;
  }
  Check(titled == static_cast<int>(drivers().size()),
        "every driver resolves a non-empty title through the catalogue");
  Check(!akseq::loc::tr(driverById("ff4")->title).empty(), "FF4 has a title in the catalogue");
  Check(!akseq::loc::tr(driverById("ff5")->title).empty(), "FF5 has a title in the catalogue");
  Check(!akseq::loc::tr(driverById("ff6")->title).empty(), "FF6 has a title in the catalogue");
  // The three new ids must be DISTINCT from the existing ones: adding "ff4" twice, or pasting FF7's id by
  // mistake, would pass a presence check and still put two identical rows in the New Song list.
  Check(driverById("ff4") != driverById("ff7") && driverById("ff5") != driverById("ff7") &&
            driverById("ff6") != driverById("ff7"),
        "FF4/FF5/FF6 are distinct entries, not a duplicated FF7");

  // --- the AKAO versions are the reference's own, per game ------------------------------------
  Check(driverById("ff7")->akaoVersion == AkaoVersion::V1_0, "FF7 is AKAO VERSION_1_0");
  Check(driverById("ff8")->akaoVersion == AkaoVersion::V3_1, "FF8 is AKAO VERSION_3_1");
  Check(driverById("ff9")->akaoVersion == AkaoVersion::V3_2, "FF9 is AKAO VERSION_3_2");
  Check(std::string(akaoVersionName(AkaoVersion::V1_0)) == "VERSION_1_0",
        "the version name is the reference's spelling, untranslated");

  // --- THE SNES AND 2A03 GENERATIONS, WHICH USED TO BE `Unknown` -------------------------------
  //
  // The user, 2026-10-14: "The akao version field needs to be updated for FF1/2/3/4/5/6/7." Every one of
  // those rows now names its generation. The SNES values are VGMTrans's `AkaoSnesVersion` (docs/44 §1:
  // V1 = FF4, V2 = Romancing SaGa, V3 = FF5, V4 = Romancing SaGa 2 / FF6 / Chrono Trigger); the 2A03 rows
  // are this project's own, because the three NES engines predate both version series.
  //
  // EACH CHECK NAMES ITS GAME, so a row edited back to a blank fails by name rather than by a cell that
  // silently reads "unknown" in a dialog — which is exactly the state the user reported.
  Check(driverById("ff1")->akaoVersion == AkaoVersion::Nes2A03, "FF1 is a 2A03 engine");
  Check(driverById("ff2")->akaoVersion == AkaoVersion::Nes2A03, "FF2 is a 2A03 engine");
  Check(driverById("ff3")->akaoVersion == AkaoVersion::Nes2A03, "FF3 is a 2A03 engine");
  Check(driverById("ff4")->akaoVersion == AkaoVersion::SnesV1, "FF4 is AKAO SNES V1");
  Check(driverById("ff5")->akaoVersion == AkaoVersion::SnesV3, "FF5 is AKAO SNES V3");
  Check(driverById("ff6")->akaoVersion == AkaoVersion::SnesV4, "FF6 is AKAO SNES V4");
  // The NAMES, because they are what the Song List, the Song Info badge and the MCP status print: a
  // wrong string is the defect the user actually saw, even when the enumerator behind it is right.
  Check(std::string(akaoVersionName(driverById("ff5")->akaoVersion)) == "SNES AKAO V3",
        "the FF5 row prints SNES AKAO V3, not the SNES AKAO V1 the dialog used to hardcode");
  Check(std::string(akaoVersionName(driverById("ff6")->akaoVersion)) == "SNES AKAO V4",
        "the FF6 row prints SNES AKAO V4");
  Check(std::string(akaoVersionName(AkaoVersion::Nes2A03)) == "NES 2A03",
        "the NES rows keep their hardware designation");
  // NO ROW IS BLANK. This is the check that would have caught the field the user reported.
  for (const MusicSystemDriver& driver : drivers()) {
    Check(driver.akaoVersion != AkaoVersion::Unknown,
          "every driver in the registry names its AKAO generation");
  }
  // AND THE FAMILIES DO NOT MIX: a bare `<` between a SNES value and a PlayStation one would be
  // meaningless, so the family predicate is what any comparison has to ask first.
  Check(akaoVersionFamily(AkaoVersion::V1_0) == AkaoVersionFamily::Ps1, "VERSION_1_0 is PlayStation");
  Check(akaoVersionFamily(AkaoVersion::SnesV3) == AkaoVersionFamily::Snes, "SNES V3 is SNES");
  Check(akaoVersionFamily(AkaoVersion::Nes2A03) == AkaoVersionFamily::Nes, "NES 2A03 is 2A03");
  Check(akaoVersionFamily(AkaoVersion::Unknown) == AkaoVersionFamily::None, "Unknown is no family");

  // --- THE DISPLAY NAME, WHICH IS WHERE THE PREFIX LIVES ----------------------------------------
  //
  // `akaoVersionName` is the bare identification and `akaoVersionDisplayName` is what a card or a badge
  // prints. They are separate because the PlayStation names are bare and the SNES ones are not, and
  // concatenating a prefix in the view is how the Song Info card came to read **"AKAO SNES AKAO V3"** over
  // an FF5 import — caught by looking at the pane, not by a test. These checks are that look, made
  // permanent and applied to every row.
  Check(std::string(akaoVersionDisplayName(AkaoVersion::V1_0)) == "AKAO VERSION_1_0",
        "the PlayStation display name carries the prefix");
  Check(std::string(akaoVersionDisplayName(AkaoVersion::SnesV3)) == "SNES AKAO V3",
        "the SNES display name is the codec's own name, unprefixed");
  Check(std::string(akaoVersionDisplayName(AkaoVersion::Nes2A03)) == "NES 2A03",
        "the 2A03 display name is the hardware designation");
  for (const MusicSystemDriver& driver : drivers()) {
    const std::string shown(akaoVersionDisplayName(driver.akaoVersion));
    const std::string onePrefix = std::string("driver ") + std::string(driver.id) +
                                  " prints a name with one AKAO prefix, not a doubled one: " + shown;
    Check(shown.find("AKAO SNES") == std::string::npos &&
              shown.find("AKAO NES") == std::string::npos,
          onePrefix.c_str());
    const std::string noDouble =
        std::string("driver ") + std::string(driver.id) + " does not double the prefix";
    Check(shown.find("AKAO AKAO") == std::string::npos, noDouble.c_str());
  }

  // --- THE CHANNEL RULE, which is the whole reason the allocation field exists -----------------
  Check(driverById("ff7")->allocation == ChannelAllocation::OneToOneWithReleaseAlternation,
        "FF7 maps one to one, with the release alternation the user described for Tifa's Theme");
  Check(driverById("ff8")->allocation == ChannelAllocation::LowestPriority,
        "FF8 takes the lowest-priority free channel, with no mapping");
  Check(driverById("ff9")->allocation == ChannelAllocation::LowestPriority,
        "FF9 takes the lowest-priority free channel, with no mapping");
  Check(driverById("ff7")->channelPriorityEffect,
        "FF7 carries the channel-priority effect as a TODO");

  // --- the budgets, and the two export ceilings the user named --------------------------------
  Check(driverById("ff7")->budget.channels == 24,
        "the FF7 driver sounds 24 channels, which is the PSF ceiling the user named");
  Check(driverById("ff7")->budget.aramBytes == 512u * 1024u,
        "the SPU's sample memory is 512 KiB");
  Check(driverById("ff7")->budget.maxTracks == 24,
        "the FF7 driver can address 24 tracks - the end-credits theme uses all of them");
  // FF1 is the Famicom/NES, and its budget is the 2A03's, not the SPU's. This is the check that stops
  // someone pasting 24 into every row.
  Check(driverById("ff1")->budget.channels == 5,
        "FF1's budget is the 2A03's five channels, not the SPU's 24");

  // --- LEGATO: ONE DRIVER MAY CLAIM IT, AND IT IS NOT A GUESS ---------------------------------
  //
  // The user, 2026-10-11: "all 2A03 imports should have legato (not slur) mode enabled if the output
  // driver supports it". The importer reads this flag, so the flag is pinned here: which row claims it,
  // which rows cannot, and that the row it is on is the one whose format has the implicit `delta - 2`
  // cut for legato to suppress (below VERSION_3_0 — vgmref_akao.py:363; the SNES V1 family has no such
  // command at all — akao_snes_v1.cpp:1192). `config/driver.h`'s own static_asserts check the same law
  // at compile time; this pins the DATA, so a row added later without a thought fails here by name.
  {
    int legatoRows = 0;
    std::string whoClaimsIt;
    for (const MusicSystemDriver& driver : drivers()) {
      if (!driver.legatoMode) continue;
      ++legatoRows;
      whoClaimsIt = std::string(driver.id);
      Check(driver.akaoVersion != AkaoVersion::Unknown,
            "a driver claiming legato names an AKAO generation that has the command");
      Check(akaoVersionFamily(driver.akaoVersion) == AkaoVersionFamily::Ps1 &&
                driver.akaoVersion < AkaoVersion::V3_0,
            "a driver claiming legato is a PlayStation generation below VERSION_3_0, where the note's "
            "length is implicit -- asked BY FAMILY, because the SNES and 2A03 enumerators sort above it "
            "and a bare `<` would have answered for the wrong reason");
    }
    Check(legatoRows == 1, "exactly one driver in the registry claims a legato mode");
    Check(whoClaimsIt == "ff7", "and it is FF7, the driver this build plays");
    Check(defaultDriver().legatoMode,
          "the running driver answers yes, so every 2A03 import gets 0xD0 LegatoOn");
    // THE ROWS THAT MUST NOT CLAIM IT. FF8/FF9 carry the note's own length in the byte stream (no cut
    // to suppress, and 0xD0's meaning there is unverified); FF4/FF5/FF6 are the SNES family whose own
    // decoder records that V1 has no slur or legato command; FF1/FF2/FF3 are 2A03 SOURCES.
    Check(!driverById("ff8")->legatoMode, "FF8 does not claim it: VERSION_3_1 has no implicit cut");
    Check(!driverById("ff9")->legatoMode, "FF9 does not claim it either");
    Check(!driverById("ff4")->legatoMode, "FF4 (SNES AKAO V1) has no legato command to claim");
    Check(!driverById("ff5")->legatoMode, "FF5 likewise");
    Check(!driverById("ff6")->legatoMode, "FF6 likewise");
    Check(!driverById("ff1")->legatoMode, "FF1 is a 2A03 source, not an AKAO target");
    Check(!driverById("ff2")->legatoMode, "FF2 likewise");
    Check(!driverById("ff3")->legatoMode, "FF3 likewise");
  }

  // --- MULTISAMPLE: FF8/FF9 ONLY, AND THE 2A03 IMPORT READS THE ANSWER -----------------------
  //
  // The user's framing (docs/60): "in FF7's engine we need to bake higher sample patch changes into the
  // sequence. BUT ... FF8 and FF9 ... have multisample support". The 2A03 import asks the output driver
  // this one question — can an instrument span several samples by key? — and bakes the high-note
  // ProgramChanges only when the answer is no. The compile-time asserts check the format law; this pins
  // the DATA, so a row edited later fails here by name.
  {
    int multisampleRows = 0;
    for (const MusicSystemDriver& driver : drivers()) {
      if (!driver.multisample) continue;
      ++multisampleRows;
      Check(akaoVersionFamily(driver.akaoVersion) == AkaoVersionFamily::Ps1 &&
                driver.akaoVersion >= AkaoVersion::V3_0,
            "a driver claiming multisample is PlayStation VERSION_3_0 or later, where instruments span "
            "samples (below that boundary one articulation is one sample with one root)");
    }
    Check(multisampleRows == 2, "exactly two drivers claim multisample instruments");
    Check(driverById("ff8")->multisample, "FF8's VERSION_3_1 instruments are multisample");
    Check(driverById("ff9")->multisample, "FF9's VERSION_3_2 instruments are multisample");
    // THE ONE-SAMPLE ROWS. FF4/FF5/FF6's AKAO SNES generations and FF7's VERSION_1_0 all address one
    // sample per articulation, which is why the 2A03 import's octave copies exist at all.
    Check(!driverById("ff7")->multisample,
          "FF7 is one sample per articulation, so the ff123 import must bake the high ProgramChanges");
    Check(!driverById("ff4")->multisample, "FF4 (SNES AKAO V1) is one sample per articulation");
    Check(!driverById("ff5")->multisample, "FF5 likewise");
    Check(!driverById("ff6")->multisample, "FF6 likewise");
    Check(!driverById("ff1")->multisample, "FF1 is a 2A03 source, not an AKAO target");
    Check(!driverById("ff2")->multisample, "FF2 likewise");
    Check(!driverById("ff3")->multisample, "FF3 likewise");
    // AND THE IMPORT READS IT. The running driver is FF7 today, so its answer must be "bake them", and
    // the helper the shell calls must agree with the flag rather than duplicate it.
    Check(theRunningDriverNeedsBakedHighSamples(),
          "the driver this build plays needs the high samples baked into the sequence");
    Check(theRunningDriverNeedsBakedHighSamples() == !defaultDriver().multisample,
          "and that answer is the default driver's own multisample flag, not a second rule");
  }

  // --- RELEASE ORDER AND THE PLATFORM WORD, PINNED (the user, 2026-11-08) ------------------------
  //
  // Every picker shows `config::drivers()` in this order, and every picker prefixes each row with
  // `driverSystemName`. The user's request was: "reorder the output driver dropdown lists to match their
  // release orders ... it would be nice to have their system name before.. ie: SFC/SNES - Final Fantasy
  // IV ... or PSX - Final Fantasy VII". This block is that contract made permanent: the order is grouped
  // by the platform a game shipped on (NES -> SFC/SNES -> PSX -> PS2 -> NDS -> the PC tracker line) and,
  // inside a group, by first release (the dates are comments beside the rows in `config/driver.h`). A
  // reorder has to change this array on purpose, which is exactly what should be true of a list the user
  // asked to fix.
  constexpr const char* kExpectedOrder[] = {
      "ff1",   "ff2",  "ff3",  "smw",  "actraiser", "ff4", "konaminspc", "alttp", "konamisnes", "snesmod", "ff5", "lufia1", "smas", "sd2",
      "actraiser2", "supermetroid", "ff6", "mmx2", "mmx1", "capcomv3", "lufia2", "ct", "sd3", "rd",
      "smrpg", "ff7", "xgpsx", "fftpsx",
      "ff5psx", "pe", "ff8", "ff6psx",
      "ctpsx", "ff9",  "ff1psx", "n64", "n64musyx", "ffx", "gc", "ff3ds",  "ff4ds", "ctds", "nds",   "it",
      "genesis", "segacd", "genesis32x",
  };
  constexpr int kExpectedCount = static_cast<int>(sizeof(kExpectedOrder) / sizeof(kExpectedOrder[0]));
  Check(static_cast<int>(drivers().size()) == kExpectedCount,
        "the registry holds exactly the rows the release order pins");
  bool orderOk = static_cast<int>(drivers().size()) == kExpectedCount;
  for (int i = 0; i < kExpectedCount && i < static_cast<int>(drivers().size()); ++i) {
    if (drivers()[static_cast<std::size_t>(i)].id != kExpectedOrder[i]) {
      std::printf("  FAIL  row %d is '%s', expected '%s' after the release-order reorder\n", i,
                  std::string(drivers()[static_cast<std::size_t>(i)].id).c_str(), kExpectedOrder[i]);
      ++failures;
      orderOk = false;
    }
  }
  Check(orderOk, "the registry is in release order: NES, SFC/SNES, PSX, N64, PS2, NDS, then the PC line");

  // THE SYSTEM WORD PER ROW. `driverSystemName` is what the pickers print before the game, so it is
  // asserted row by row rather than only sampled: a wrong word would label every FF4 song as PSX.
  struct ExpectedSystem {
    const char* id;
    const char* system;
  };
  constexpr ExpectedSystem kExpectedSystems[] = {
      {"ff1", "NES"},       {"ff2", "NES"},         {"ff3", "NES"},
      {"smw", "SFC/SNES"},  {"actraiser", "SFC/SNES"}, {"ff4", "SFC/SNES"},
      {"konaminspc", "SFC/SNES"}, {"alttp", "SFC/SNES"}, {"konamisnes", "SFC/SNES"}, {"snesmod", "SFC/SNES"},
      {"ff5", "SFC/SNES"},
      {"lufia1", "SFC/SNES"}, {"smas", "SFC/SNES"}, {"sd2", "SFC/SNES"},    {"actraiser2", "SFC/SNES"}, {"ff6", "SFC/SNES"},
      {"supermetroid", "SFC/SNES"}, {"mmx2", "SFC/SNES"}, {"mmx1", "SFC/SNES"}, {"capcomv3", "SFC/SNES"},
      {"lufia2", "SFC/SNES"}, {"ct", "SFC/SNES"},   {"sd3", "SFC/SNES"},    {"rd", "SFC/SNES"},   {"smrpg", "SFC/SNES"},
      {"ff7", "PSX"},       {"xgpsx", "PSX"},       {"fftpsx", "PSX"},    {"ff5psx", "PSX"},    {"pe", "PSX"},
      {"ff8", "PSX"},       {"ff6psx", "PSX"},    {"ctpsx", "PSX"},       {"ff9", "PSX"},       {"ff1psx", "PSX"},
      {"n64", "N64"},
      {"n64musyx", "N64"},
      {"ffx", "PS2"},
      {"gc", "GC/Wii"},
      {"ff3ds", "NDS"},     {"ff4ds", "NDS"},       {"ctds", "NDS"},      {"nds", "NDS"},
      {"it", "PC"},
      {"genesis", "SEGA"},  {"segacd", "SEGA"},     {"genesis32x", "SEGA"},
  };
  int systemsNamed = 0;
  for (const ExpectedSystem& expected : kExpectedSystems) {
    const MusicSystemDriver* row = driverById(expected.id);
    if (row == nullptr) {
      std::printf("  FAIL  no driver row for the platform table's '%s'\n", expected.id);
      ++failures;
      continue;
    }
    const std::string shown(driverSystemName(*row));
    if (shown != expected.system) {
      std::printf("  FAIL  driver '%s' prints platform '%s', expected '%s'\n", expected.id,
                  shown.c_str(), expected.system);
      ++failures;
      continue;
    }
    ++systemsNamed;
  }
  Check(systemsNamed == kExpectedCount,
        "every row names the platform its game shipped on (NES/SFC-SNES/PSX/PS2/NDS/PC)");
  Check(!driverSystemName(*driverById("ff1")).empty() && !driverSystemName(*driverById("it")).empty(),
        "the platform word is non-empty at both ends of the list");

  // --- ids and labels ------------------------------------------------------------------------
  for (const MusicSystemDriver& driver : drivers()) {
    const bool titleIsKey = driver.title.substr(0, 7) == "driver.";
    if (!titleIsKey) {
      std::printf("  FAIL  driver '%s' has a literal title rather than a catalogue key\n",
                  std::string(driver.id).c_str());
      ++failures;
    }
  }
  // AUDIT 04 T-12: `Check(true, ...)` passed even if `drivers()` were empty; pin that there were drivers.
  Check(!drivers().empty(), "every driver title is a catalogue key (checked above, one failure each)");

  // A driver this build does not have is a real state and must answer null rather than the default.
  Check(driverById("ff10") == nullptr, "an unknown driver id resolves to null, not to a fallback");
  Check(driverById("") == nullptr, "an empty driver id resolves to null");

  // Every status and allocation has a catalogue key of its own: a missing one would print the
  // placeholder glyphs on screen instead of a word.
  Check(driverStatusKey(DriverStatus::Current) != driverStatusKey(DriverStatus::Future),
        "Current and Future have different catalogue keys");
  Check(driverStatusKey(DriverStatus::Future) != driverStatusKey(DriverStatus::Todo),
        "Future and To-Do have different catalogue keys");
  Check(channelAllocationKey(ChannelAllocation::OneToOne) !=
            channelAllocationKey(ChannelAllocation::LowestPriority),
        "OneToOne and LowestPriority have different catalogue keys");

  // --- the SPC writer / S-DSP hardware predicates (the io-driver audit, 2026-11-12) ----------
  //
  // `isSnesWriterDriverId` is the one list the shell's export dispatch, the export modal's SPC label
  // and the SNES->SNES bank rules all key on. MEASURED DEFECT it pins: the list used to hold only the
  // five AKAO ids, so `exportPsfWithOutputDriver`'s family test routed the six newer .spc writers
  // (actraiser/actraiser2/smw/sd2/sd3/smrpg) into the PSF path, where `writePsf` refuses an
  // SpcSnapshot by name — those six exports were impossible from the dialog and `--export-psf` alike
  // ("psf export: FAIL - no driver-base document was chosen", measured on the shipped 0.8.8 exe).
  for (const std::string_view id : {"ff4", "ff5", "ff6", "ct", "rd", "actraiser", "actraiser2",
                                    "smw", "sd2", "sd3", "smrpg"}) {
    if (!isSnesWriterDriverId(id)) {
      std::printf("  FAIL  isSnesWriterDriverId(\"%s\") is false: every id here owns an SNES .spc "
                  "writer\n",
                  std::string(id).c_str());
      ++failures;
    }
  }
  Check(!isSnesWriterDriverId("ff7") && !isSnesWriterDriverId("ffx") && !isSnesWriterDriverId("it"),
        "the PlayStation/PS2/module writer ids are not SNES writer ids");
  Check(!isSnesWriterDriverId("smas"),
        "smas has no writer of its own (its preferred target is the smw writer, not an id here)");
  // And every id the predicate names actually registers a writer whose output is a snapshot.
  for (const akseq::driver::OutputDriver* writer : akseq::driver::outputDrivers()) {
    const std::string id(writer->id());
    if (isSnesWriterDriverId(id)) {
      const MusicSystemDriver* row = driverById(id);
      if (row == nullptr || !isSdspHardwareVersion(row->akaoVersion)) {
        std::printf("  FAIL  writer '%s' is an SNES writer id but its catalogue row is not S-DSP "
                    "hardware\n",
                    id.c_str());
        ++failures;
      }
    }
  }
  // --- THE LAWS ARE CATALOGUE DATA (2026-11-12, docs/185 §185.7 G-2) --------------------------
  //
  // `driverSupportsReverb` and `isSnesWriterDriverId` were id chains until this round. A chain is a list a
  // driver registered through the plugin API cannot join — the second-class treatment the driver kit's
  // standards S-08 forbids — and worse, it is a second copy of a fact the catalogue row already states.
  // Both now read the row, and this block pins that the row and the accessor agree for EVERY row: a row
  // edited without the other is exactly the drift docs/177 measured (six writers whose family predicate
  // had fallen behind the catalogue, so their export wrote no file at all).
  std::size_t lawRowsChecked = 0;
  for (const MusicSystemDriver& driver : drivers()) {
    ++lawRowsChecked;
    const std::string id(driver.id);
    if (isSnesWriterDriverId(id) != driver.writesSpcSnapshot) {
      std::printf("  FAIL  driver '%s': isSnesWriterDriverId() disagrees with writesSpcSnapshot (%s)\n",
                  id.c_str(), driver.writesSpcSnapshot ? "true" : "false");
      ++failures;
    }
    if (akseq::driver::driverSupportsReverb(id) != driver.reverbHardware) {
      std::printf("  FAIL  driver '%s': driverSupportsReverb() disagrees with reverbHardware (%s)\n",
                  id.c_str(), driver.reverbHardware ? "true" : "false");
      ++failures;
    }
    // The flag describes a REAL writer: a row that claims the snapshot form must register one.
    if (driver.writesSpcSnapshot && akseq::driver::outputDriverById(driver.id) == nullptr) {
      std::printf("  FAIL  driver '%s' claims writesSpcSnapshot but registers no output driver\n",
                  id.c_str());
      ++failures;
    }
  }
  Check(lawRowsChecked == drivers().size() && lawRowsChecked > 0,
        "every catalogue row agrees with both accessors (checked above, one failure each)");

  // Both Lufia drivers ship real `.spc` snapshot writers (`LufiaOutputDriver`), so both claim writesSpcSnapshot.
  Check(isSnesWriterDriverId("lufia1") && isSnesWriterDriverId("lufia2"),
        "lufia1/lufia2 claim writesSpcSnapshot");

  // The reverb law is the hardware fact (the user's "remove reverb playback for output drivers that
  // doesn't support it"): dry hardware answers false, the echo/reverb hardware answers true, and an id
  // with no catalogue row keeps the historical permissive answer so a plugin is not silently muted.
  Check(!akseq::driver::driverSupportsReverb("it") &&
            !akseq::driver::driverSupportsReverb("nds") &&
            !akseq::driver::driverSupportsReverb("ctds") &&
            !akseq::driver::driverSupportsReverb("ff3ds") &&
            !akseq::driver::driverSupportsReverb("ff4ds"),
        "the module driver and the four NDS rows play dry (no reverb unit)");
  Check(akseq::driver::driverSupportsReverb("ff4") &&
            akseq::driver::driverSupportsReverb("ffx") &&
            akseq::driver::driverSupportsReverb("n64"),
        "the S-DSP echo, the SPU2 reverb and the N64 engine reverb are reverb hardware");
  Check(akseq::driver::driverSupportsReverb("a-driver-with-no-catalogue-row"),
        "an id with no catalogue row keeps the historical permissive reverb answer");

  // `isSdspHardwareVersion` is the HARDWARE question the effect vocabulary and the pitch policy ask:
  // it must include the non-AKAO SPC700 engines (N-SPC docs/132, Suzuki docs/134) that the AKAO family
  // predicate deliberately answers None for.
  for (const AkaoVersion version :
       {AkaoVersion::SnesV1, AkaoVersion::SnesV2, AkaoVersion::SnesV3, AkaoVersion::SnesV4,
        AkaoVersion::NinSpcSpc700, AkaoVersion::SuzukiSnes}) {
    if (!isSdspHardwareVersion(version)) {
      std::printf("  FAIL  isSdspHardwareVersion(%d) is false: this version runs on the S-DSP\n",
                  static_cast<int>(version));
      ++failures;
    }
  }
  Check(isSdspHardwareVersion(AkaoVersion::Unknown) == false &&
            isSdspHardwareVersion(AkaoVersion::V1_0) == false &&
            isSdspHardwareVersion(AkaoVersion::SquarePs2) == false &&
            isSdspHardwareVersion(AkaoVersion::N64Mml) == false &&
            isSdspHardwareVersion(AkaoVersion::Nes2A03) == false,
        "PS1/PS2/N64/2A03/unknown versions are not S-DSP hardware");
  Check(akaoVersionFamily(AkaoVersion::NinSpcSpc700) == AkaoVersionFamily::None &&
            akaoVersionFamily(AkaoVersion::SuzukiSnes) == AkaoVersionFamily::None,
        "the family predicate still answers None for N-SPC/Suzuki: the hardware widening must not "
        "make them AKAO");

  // ---- the SOFTWARE-MIXED channel model (user, 2026-11-12) ---------------------------------------
  //
  // "technically the N64 has only 2 hardware output channels and everything's software processed so should
  // we update that?" The console rows count hardware VOICES; the N64's AudioSeq engine and Impulse Tracker
  // own their channels in software and feed one stereo pair, so the open-preview note must say
  // "software channels over 2 hardware output channels" rather than "16 hardware channels".
  Check(driverChannelsAreSoftware(*driverById("n64")) && driverChannelsAreSoftware(*driverById("it")),
        "the N64 and Impulse Tracker rows are software-mixed channel models");
  Check(!driverChannelsAreSoftware(*driverById("ff7")) && !driverChannelsAreSoftware(*driverById("ff4")) &&
            !driverChannelsAreSoftware(*driverById("ff1")),
        "the PlayStation, S-DSP and 2A03 rows count hardware voices, not software channels");
  Check(driverHardwareOutputChannels(*driverById("n64")) == 2 &&
            driverHardwareOutputChannels(*driverById("it")) == 2 &&
            driverHardwareOutputChannels(*driverById("ff7")) == 0,
        "the software mixers name their 2 hardware output channels; the console rows have no such figure");
  // THE VERSION STRING NAMES ITS OWN FAMILY, so no caller may prepend AKAO — the open-preview note read
  // "AKAO N64 MML (AUDIOSEQ)" and the user, 2026-11-12: "Akao should not be used."
  Check(akaoVersionDisplayName(driverById("n64")->akaoVersion) == "N64 MML (AUDIOSEQ)" &&
            akaoVersionDisplayName(driverById("it")->akaoVersion) == "IMPULSE TRACKER IT2" &&
            akaoVersionDisplayName(driverById("ff1")->akaoVersion) == "NES 2A03",
        "the display name of a non-AKAO generation does not start with AKAO");
  Check(akaoVersionDisplayName(driverById("ff7")->akaoVersion) == "AKAO VERSION_1_0",
        "the display name of an AKAO generation keeps its AKAO prefix");

  // ---- THE PLAYBACK UNIT (docs/189 D189-2 / D189-5 / D189-6) ---------------------------------------
  //
  // The user, 2026-11-12: "everything outputting through a playstation layer is bad. because it should be
  // using a central format and then relaying to the output drivers which are not all playstation, this
  // causes multiple conversions which confuses things." Three things are pinned here, in order of blast
  // radius: (1) each output driver's DECLARED engine is the hardware its format really runs on; (2) an
  // engine whose renderer is not built reports the PS1 SPU FALLBACK by name instead of pretending; (3) the
  // software engines declare NO fixed sample-memory ceiling — the "N64 SAMPLE MEMORY (ARAM) 402/512 KiB"
  // card (docs/188 M4) must be impossible to reconstruct from this data.
  Check(playbackProfileForDriver("ff7").engine == PlaybackEngine::PsxSpu &&
            playbackProfileForDriver("ff8").engine == PlaybackEngine::PsxSpu &&
            playbackProfileForDriver("ff9").engine == PlaybackEngine::PsxSpu,
        "the PS1 output rows declare the PS1 SPU engine");
  Check(playbackProfileForDriver("ffx").engine == PlaybackEngine::Spu2 &&
            playbackProfileForDriver("ffx").voices == 48,
        "the FFX row declares the two-core 48-voice SPU2 engine (docs/122/123)");
  Check(playbackProfileForDriver("ff4").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("ff5").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("ff6").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("ct").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("rd").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("smw").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("sd3").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("smrpg").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("sd2").engine == PlaybackEngine::Sdsp &&
            playbackProfileForDriver("lufia1").engine == PlaybackEngine::Sdsp,
        "every S-DSP writer family (AKAO SNES, N-SPC, Suzuki, Lufia) declares the 8-voice S-DSP engine");
  Check(playbackProfileForDriver("n64").engine == PlaybackEngine::N64Audio &&
            playbackProfileForDriver("n64").sampleFormat == PlaybackSampleFormat::Vadpcm &&
            playbackProfileForDriver("n64").sampleBytes == 0,
        "the N64 row declares the RSP audio engine, VADPCM samples, and NO fixed sample ceiling");
  Check(playbackProfileForDriver("it").engine == PlaybackEngine::SoftwareMixer &&
            playbackProfileForDriver("it").sampleBytes == 0,
        "the Impulse Tracker row declares the software mixer with no fixed sample ceiling");
  Check(playbackProfileForDriver("a-driver-with-no-catalogue-row").engine == PlaybackEngine::PsxSpu,
        "an unknown driver id keeps the historical PS1 playback default, never a fabricated machine");
  // DECLARED vs RUNNING: the renderer split lands in docs/189 P1-P5, so today every non-PSX engine must
  // report the PS1 SPU fallback by name; a surface that prints only the declaration would lie.
  // THE GC ENGINE IS BUILT (2026-11-14, the user: "if the gamecube output driver does not exist, create it").
  // The profile still declares no fixed sample ceiling (the AX figure is unmeasured, docs/195 §10; the catalogue
  // BUDGET carries the GameCube's 16 MiB ARAM instead), and the renderer is now part of this build - so the
  // declaration and the running engine are the same machine.
  Check(playbackProfileForDriver("gc").engine == PlaybackEngine::GcDsp &&
            playbackProfileForDriver("gc").sampleFormat == PlaybackSampleFormat::GcAdpcm4 &&
            playbackProfileForDriver("gc").rendererBuilt &&
            playbackProfileForDriver("gc").sampleBytes == 16u * 1024u * 1024u,
        "the GameCube row declares the GC DSP engine, ADPCM4 material, its 16 MiB ARAM ceiling, and a BUILT "
        "renderer");
  const RunningPlayback gcRun = runningPlaybackFor(playbackProfileForDriver("gc"));
  Check(!gcRun.fallback && gcRun.declared.engine == PlaybackEngine::GcDsp &&
            gcRun.running.engine == PlaybackEngine::GcDsp,
        "the GC DSP engine runs as declared (the PS1 SPU is no longer the fallback for a GC session)");
  const RunningPlayback n64Run = runningPlaybackFor(playbackProfileForDriver("n64"));
  Check(!n64Run.fallback && n64Run.declared.engine == PlaybackEngine::N64Audio &&
            n64Run.running.engine == PlaybackEngine::N64Audio && n64Run.running.sampleBytes == 0,
        "the N64 RSP audio engine runs as declared with no PS1 SPU fallback and no fixed ARAM ceiling");
  const RunningPlayback ff7Run = runningPlaybackFor(playbackProfileForDriver("ff7"));
  Check(!ff7Run.fallback && ff7Run.running.engine == PlaybackEngine::PsxSpu,
        "a built engine (PS1 SPU) runs as declared with no fallback");
  const RunningPlayback sfcRun = runningPlaybackFor(playbackProfileForDriver("ff4"));
  Check(sfcRun.fallback && sfcRun.declared.voices == 8 && sfcRun.declared.sampleBytes == 64u * 1024u &&
            sfcRun.running.voices == 24,
        "the S-DSP declaration keeps its own 8 voices / 64 KiB while the fallback runs 24 / 512 KiB");
  Check(playbackProfileForDriver("n64").engineLabel == "N64 RSP audio engine" &&
            playbackProfileForDriver("ff4").reverbLabel == "S-DSP echo" &&
            playbackProfileForDriver("it").reverb == PlaybackReverb::None,
        "the profile carries the engine and reverb names the surfaces print");

  // ---- THE REGISTRY'S OWN COVERAGE (docs/189 §189.9 item F) ---------------------------------------------
  // Every registered driver must have a catalogue row (title, chip, engine declaration): a driver that registers
  // without one is invisible to the UI and to the profile laws above. The counts are PRINTED so the migration's
  // "15 input families / 19 writers" scope is checked against the build rather than asserted from memory.
  akseq::driver::registerBuiltinDrivers();
  const std::span<const akseq::driver::InputDriver* const> inputDrivers = akseq::driver::inputDrivers();
  const std::span<const akseq::driver::OutputDriver* const> outputDrivers = akseq::driver::outputDrivers();
  std::printf("  registered: %zu input driver(s), %zu output driver(s)\n", inputDrivers.size(),
              outputDrivers.size());
  int cataloguedInputs = 0;
  for (const akseq::driver::InputDriver* driver : inputDrivers) {
    if (driver == nullptr || driver->id().empty()) {
      Check(false, "an input driver has an id");
      continue;
    }
    const MusicSystemDriver* row = driverById(driver->id());
    if (row != nullptr) ++cataloguedInputs;
    Check(row != nullptr,
          (std::string("input driver '") + std::string(driver->id()) + "' has a catalogue row").c_str());
  }
  int cataloguedOutputs = 0;
  for (const akseq::driver::OutputDriver* driver : outputDrivers) {
    if (driver == nullptr || driver->id().empty()) {
      Check(false, "an output driver has an id");
      continue;
    }
    const MusicSystemDriver* row = driverById(driver->id());
    if (row != nullptr) ++cataloguedOutputs;
    Check(row != nullptr,
          (std::string("output driver '") + std::string(driver->id()) + "' has a catalogue row").c_str());
    const PlaybackProfile profile = playbackProfileForDriver(driver->id());
    Check(!profile.engineLabel.empty(),
          (std::string("output driver '") + std::string(driver->id()) +
           "' declares a named playback engine").c_str());
  }
  Check(static_cast<std::size_t>(cataloguedInputs) == inputDrivers.size(),
        "every registered input driver is catalogued");
  Check(static_cast<std::size_t>(cataloguedOutputs) == outputDrivers.size(),
        "every registered output driver is catalogued");
  Check(inputDrivers.size() >= 15, "the build registers the commission's 15 input families (at least)");
  Check(outputDrivers.size() >= 19, "the build registers the commission's 19 writers (at least)");

  // ---- WRITER CONTRACT COVERAGE (docs/189 items C/F): every writer's OWN answers must agree with its catalogue row,
  // and the declared engines must account for every writer. A writer whose `allocation()` disagrees with its row would
  // let the UI promise one voice rule while the encoder implements another.
  int engineCounts[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  for (const akseq::driver::OutputDriver* driver : outputDrivers) {
    if (driver == nullptr || driver->id().empty()) continue;
    const std::string id(driver->id());
    const MusicSystemDriver* row = driverById(id);
    if (row != nullptr) {
      // THE ONE DOCUMENTED EXCEPTION: FF7's row states the driver's real 1:1-with-release-alternation law, while the
      // encoder implements plain OneToOne today (the alternation is a named TODO, docs/21/22). Every OTHER writer must
      // agree with its row, so a new disagreement is caught by id.
      const bool documentedFf7Gap = id == "ff7" && driver->allocation() == ChannelAllocation::OneToOne &&
                                    row->allocation == ChannelAllocation::OneToOneWithReleaseAlternation;
      Check(driver->allocation() == row->allocation || documentedFf7Gap,
            (std::string("writer '") + id +
             "' agrees with its catalogue row on channel allocation (or is FF7's named TODO)")
                .c_str());
    }
    Check(akseq::driver::outputDriverById(id) == driver,
          (std::string("writer '") + id + "' is found by id in the registry").c_str());
    const PlaybackProfile profile = playbackProfileForDriver(id);
    const auto engineIndex = static_cast<std::size_t>(profile.engine);
    if (engineIndex < 8) ++engineCounts[engineIndex];
  }
  int engineTotal = 0;
  for (const int count : engineCounts) engineTotal += count;
  Check(engineTotal == static_cast<int>(outputDrivers.size()),
        "every registered writer declares one of the documented playback engines");
  std::printf("  declared engines: psx %d, spu2 %d, s-dsp %d, nes %d, n64 %d, software %d, gc dsp %d, "
              "genesis %d\n",
              engineCounts[0], engineCounts[1], engineCounts[2], engineCounts[3], engineCounts[4],
              engineCounts[5], engineCounts[6], engineCounts[7]);
  for (const akseq::driver::InputDriver* driver : inputDrivers) {
    if (driver == nullptr || driver->id().empty()) continue;
    Check(akseq::driver::inputDriverById(driver->id()) == driver,
          (std::string("input driver '") + std::string(driver->id()) + "' is found by id in the registry").c_str());
  }
  // The three PS1 writers' declared base-image contract is fixed law (docs/78/82/85): FF7 patches a host image, FF8
  // and FF9 need the caller's driver base.
  Check(akseq::driver::outputDriverById("ff7") != nullptr &&
            !akseq::driver::outputDriverById("ff7")->wantsDriverBase(),
        "the FF7 writer declares that it does NOT need a driver base");
  Check(akseq::driver::outputDriverById("ff8") != nullptr &&
            akseq::driver::outputDriverById("ff8")->wantsDriverBase(),
        "the FF8 writer declares that it needs a driver base");
  Check(akseq::driver::outputDriverById("ff9") != nullptr &&
            akseq::driver::outputDriverById("ff9")->wantsDriverBase(),
        "the FF9 writer declares that it needs a driver base");
  Check(preferredOutputTargetForSource("pe") == "ff9",
        "Parasite Eve (pe) targets ff9 as its closest existing output driver");
  Check(akseq::driver::outputTargetForSource("pe") != nullptr &&
            akseq::driver::outputTargetForSource("pe")->id() == "ff9",
        "registry resolves outputTargetForSource(\"pe\") to ff9");

  // ---- EVERY WRITER IS PLANNABLE THROUGH THE ONE HUB PLANNER (docs/189 item C/F) -----------------------------
  // The migration's output half is "the hub plan reaches the writer's target". The planner is target-table driven, so
  // the first cross-module proof is that EVERY registered writer id can be planned from a hub score: the plan names
  // that target and its fidelity ledger passes `auditFidelityLedger`. A writer that cannot even be planned is a
  // coverage hole in F's table, and this prints which ones.
  {
    akseq::hub::HubScore score;
    score.timing.ticksPerQuarter = 48;
    score.timing.lengthTicks = 48;
    akseq::hub::HubTempoPoint tempo;
    tempo.tick = 0;
    tempo.bpm = 120.0;
    score.timing.tempoMap.push_back(tempo);
    akseq::hub::HubMeterPoint meter;
    meter.tick = 0;
    meter.numerator = 4;
    meter.denominator = 4;
    score.timing.meterMap.push_back(meter);
    akseq::hub::HubTrack track;
    track.id = 0;
    track.endTick = 48;
    akseq::hub::HubNote note;
    note.startTick = 0;
    note.durationTicks = 24;
    note.pitch = 60.0;
    note.velocity = 1.0;
    track.notes.push_back(note);
    score.tracks.push_back(track);
    std::size_t plannable = 0;
    std::size_t lossesNamed = 0;
    for (const akseq::driver::OutputDriver* driver : outputDrivers) {
      if (driver == nullptr || driver->id().empty()) continue;
      const std::string id(driver->id());
      const akseq::hub::PlannedScore planned = akseq::hub::planHubScore(score, id);
      const akseq::hub::LedgerAudit audit = akseq::hub::auditFidelityLedger(score, planned);
      bool namesTarget = false;
      for (const std::string& line : planned.report) {
        if (line.find("target '" + id + "'") != std::string::npos) namesTarget = true;
      }
      plannable += namesTarget ? 1 : 0;
      for (const akseq::hub::PlannerEntry& entry : planned.ledger) {
        if (entry.support != "native" && entry.support != "translated") ++lossesNamed;
      }
      Check(namesTarget && audit.complete,
            (std::string("writer '") + id + "' is plannable through the hub planner with a complete ledger").c_str());
    }
    std::string writerIds;
    for (const akseq::driver::OutputDriver* driver : outputDrivers) {
      if (driver == nullptr || driver->id().empty()) continue;
      if (!writerIds.empty()) writerIds += ", ";
      writerIds += std::string(driver->id()) + " [" +
                   std::string(akseq::config::playbackProfileForDriver(driver->id()).engineLabel) + "]";
    }
    std::printf("  writers: %s\n", writerIds.c_str());
    std::printf("  hub planner coverage: %zu of %zu writer(s) plannable, %zu loss(es) named\n", plannable,
                outputDrivers.size(), lossesNamed);
    Check(plannable == outputDrivers.size(), "every registered writer is plannable through the hub planner");
  }

  if (failures == 0) {
    std::printf("driver_registry: all checks passed\n");
    return 0;
  }
  std::printf("driver_registry: %d check(s) FAILED\n", failures);
  return 1;
}
