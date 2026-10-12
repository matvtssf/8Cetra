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

#include <cstdio>
#include <string>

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

  // EXACTLY ONE driver is playable, and it is the default. Two "current" drivers would be a lie about
  // what the build can open; none would leave the New Song dialog with nothing to offer.
  int currentCount = 0;
  for (const MusicSystemDriver& driver : drivers()) {
    if (driver.status == DriverStatus::Current) ++currentCount;
  }
  Check(currentCount == 1, "exactly one driver is marked Current");
  Check(defaultDriver().status == DriverStatus::Current, "the default driver is the Current one");
  Check(defaultDriver().id == kDefaultDriverId, "defaultDriver() resolves kDefaultDriverId");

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
    bool onlyTheTwo = true;
    for (const MusicSystemDriver& driver : drivers()) {
      const std::string label(driverChipLabel(driver));
      if (label != psx && label != snes) onlyTheTwo = false;
      if (label == psx) ++labelCount;
    }
    // TEN DRIVERS, TWO LABELS: ff7/ff8/ff9 share the PlayStation account, ff4/ff5/ff6 the SNES one, and
    // ff1/ff2/ff3 (whose 64 KiB-and-less budget is "not established") fall on the SNES side rather than
    // inventing a third word.
    Check(onlyTheTwo, "every driver's chip label is one of exactly two strings");
    Check(labelCount == 3, "the three PlayStation drivers take the PSX label");
    // AND WHAT A SESSION ACTUALLY SHOWS. Every driver this build plays is `Current`, and only ff7 is:
    // so an FF4 import - whose `driverId_` is stamped "ff4" for provenance - still draws PlayStation
    // numbers and must therefore say PSX.
    Check(driverById("ff4")->status == DriverStatus::Future,
          "the SNES drivers are Future, so the running driver is ff7");
    Check(std::string(driverChipLabel(defaultDriver())) == "PSX",
          "the running driver's label is PSX, whatever game the song came from");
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
  Check(driverById("ff4")->status == DriverStatus::Future, "FF4 is Future");
  Check(driverById("ff5")->status == DriverStatus::Future, "FF5 is Future");
  Check(driverById("ff6")->status == DriverStatus::Future, "FF6 is Future");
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
      Check(driver.akaoVersion < AkaoVersion::V3_0,
            "a driver claiming legato is below VERSION_3_0, where the note's length is implicit");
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

  // --- ids and labels ------------------------------------------------------------------------
  for (const MusicSystemDriver& driver : drivers()) {
    const bool titleIsKey = driver.title.substr(0, 7) == "driver.";
    if (!titleIsKey) {
      std::printf("  FAIL  driver '%s' has a literal title rather than a catalogue key\n",
                  std::string(driver.id).c_str());
      ++failures;
    }
  }
  Check(true, "every driver title is a catalogue key (checked above, one failure each)");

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

  if (failures == 0) {
    std::printf("driver_registry: all checks passed\n");
    return 0;
  }
  std::printf("driver_registry: %d check(s) FAILED\n", failures);
  return 1;
}
