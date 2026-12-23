// gate_song_info — the Song Info pane describes the OUTPUT driver after a driver change.
//
// THE REPORT THIS PINS. 2026-11-07, the user: "in the song info, if someone converts to another driver,
// the other fields aren't converting to that output driver. I imported an SMRPG song and converted it to
// FF7's driver, but it is still saying driver architecture is Suzuki spc700.. DSP Reverb section is still
// showing echo info instead of the FF7 akao reverb templates."
//
// THE LAWS IT HOLDS, all read back from the RENDERED labels through `MainWindow::songInfoForCheck()`:
//   * the chip/architecture badges follow the registry's chip law (`driverChipLabel`) on the driver IN
//     FORCE — the id-list branch they replaced answered ff4/ff5/ff6 only, so a Suzuki or N-SPC song
//     badged "PS1 SPU / PlayStation 1" over S-DSP music;
//   * after the output driver changes, the pane's currentDriver/chip/arch/card follow the new machine
//     (the shell refreshes the pane both in `onDriverChange` and in `setOutputDriverForCheck`'s plugin
//     branch, which used to skip the pane entirely);
//   * the reverb card's BODY follows the family switch, not just its title: `setEffectName` re-derives
//     the card, so an S-DSP song switched to FF7 shows the PS1 preset row and loses the echo registers.
//     Before that fix the title changed (applyEffectNameLabels) while the button still read the echo's
//     ON/OFF — the user's "still showing echo info".
//
// [A] is fixture-free: a New Song FF7 session switched to the FF4 output driver. [B] is the user's own
// scenario and is fixture-gated on SMRPGSNES/ (clean SKIP, exit 3, without it).
//
// SKIP (exit 3) when the fixture is absent, like every fixture-dependent gate.

#include "shell.h"
#include "piano_roll_view.h"
#include "instrument_panel.h"

#include <QApplication>
#include <QCoreApplication>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what, const std::string& detail = std::string()) {
  ++g_checks;
  if (condition) {
    std::printf("  [ ok ] %s\n", what.c_str());
  } else {
    ++g_failures;
    std::printf("  [FAIL] %s%s\n", what.c_str(), detail.empty() ? "" : (": " + detail).c_str());
  }
  std::fflush(stdout);
}

bool contains(const QString& haystack, const char* needle) {
  return haystack.contains(QString::fromLatin1(needle), Qt::CaseSensitive);
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  std::printf("gate_song_info: the Song Info pane follows the output driver, in process\n");

  // THE GATE MUST NOT MEASURE THE MACHINE'S PREFERENCES (the same private settings file every shell gate
  // points itself at; see gate_midi_import for the temp-dir measurement behind it).
  const QString tempDir = QCoreApplication::applicationDirPath();
  const std::filesystem::path settingsFile =
      std::filesystem::path((tempDir + QStringLiteral("/8cetra-gate-songinfo-%1.txt")
                                            .arg(QCoreApplication::applicationPid())).toStdWString());
  qputenv("AKSEQ_SETTINGS_FILE", QByteArray::fromStdString(settingsFile.string()));
  // THE NATIVE S-DSP RENDERER'S EXPERIMENT FLAG (docs/189 P3c-3 part 2b): set BEFORE the fixture loads, because the
  // engine path is chosen at load. The check below is what turns "the engine exists" into "the callback plays it".
  qputenv("AKSEQ_SDSP_RENDER", "1");

  // THE SMRPG FIXTURE, the user's own import class. [A] runs without it; [B] skips cleanly without it.
  const std::string fixture = (argc > 1) ? argv[1] : "SMRPGSNES/103 In the Flower Garden.spc";
  std::error_code ec;
  const bool haveFixture = std::filesystem::exists(fixture, ec);

  {
    akseq::ui::MainWindow window;
    window.setSuppressModals(true);

    // ---- [A] FIXTURE-FREE: the chip law, then the output-driver switch -----------------------
    std::printf("\n--- [A] New Song FF7, then the FF4 output driver ---\n");
    window.newSong(QStringLiteral("ff7"), 16);
    check(window.hasSong(), "A: New Song gives the session a model");

    const QString ff7 = window.songInfoForCheck();
    check(contains(ff7, "driver=ff7") && contains(ff7, "currentDriver=ff7"),
          "A: an unconverted FF7 song names ff7 for both provenance and driver in force", ff7.toStdString());
    check(contains(ff7, "chip=\"PS1 SPU\"") && contains(ff7, "arch=\"PlayStation 1\""),
          "A: an FF7 session badges PS1 hardware", ff7.toStdString());
    // THE PLAN-EQUIVALENCE AUDIT (docs/189 P3c-8). An EMPTY new song is a degenerate case: both sides are empty,
    // which is equality but proves nothing. The real native-anchor assertion is [B0] on the FF7 fixture below; this
    // check only pins that the degenerate case is reported honestly instead of being dressed up as a match.
    const QString emptyEquivalence = window.psxPlanEquivalenceReportForCheck();
    std::printf("  %s\n", qPrintable(emptyEquivalence));
    check(contains(emptyEquivalence, "plan-equivalence: PASS") && contains(emptyEquivalence, "notes 0/0"),
          "A: an empty native session's plan and sequence agree at zero notes (the real check is [B0])",
          emptyEquivalence.toStdString());

    const std::string applied = window.setOutputDriverForCheck(QStringLiteral("ff4"));
    check(applied == "ff4", "A: the FF4 output driver is accepted", applied);

    const QString ff4 = window.songInfoForCheck();
    check(contains(ff4, "currentDriver=ff4") && contains(ff4, "driver=ff7"),
          "A: the pane's driver-in-force moved to ff4 while provenance stayed ff7", ff4.toStdString());
    check(contains(ff4, "chip=\"SNES S-DSP\"") && contains(ff4, "arch=\"Super Nintendo\""),
          "A: the badges follow the OUTPUT driver's chip, not the song's source", ff4.toStdString());
    check(contains(ff4, "title='DSP ECHO'"),
          "A: the reverb card names the S-DSP's effect under a SNES target", ff4.toStdString());
    // THE ARAM FIGURES ARE THE PLAYBACK UNIT'S (docs/189 D189-5/D189-6): the ff4 target's declared engine (the
    // S-DSP) has no renderer yet, so the session runs the PS1 SPU fallback and the budget number is that
    // engine's real 512 KiB — not the S-DSP's 64 KiB destination figure. The declared engine and the fallback
    // are named beside it, so the number stays attributable. The falsifier is the pre-split card: 64 KiB
    // labelled with the target's chip while the Player was actually a 512 KiB PS1 SPU.
    check(contains(ff4, "/512 ") && contains(ff4, "playbackDeclaredEngine=\"SNES S-DSP\"") &&
              contains(ff4, "playbackFallback=1"),
          "A: an ff4 target budgets the RUNNING PS1 SPU fallback (512 KiB) and names the declared S-DSP engine",
          ff4.toStdString());

    // ---- THE N64 TARGET (user report 2026-11-12: "the Song Info tab is saying that the N64 drivers are
    // PlayStation 1 drivers (they're not)"). The badge branch knew SNES and the PS2 only, so the registry's
    // "N64" chip word fell through to the PlayStation else-branch - the same defect class the branches above
    // were added for. The N64's sound is synthesised by the RSP, so the chip badge names the RSP and the
    // architecture row names the console. The falsifier: on the old branch this session badged "PS1 SPU" /
    // "PlayStation 1".
    const std::string toN64 = window.setOutputDriverForCheck(QStringLiteral("n64"));
    check(toN64 == "n64", "A: the N64 output driver is accepted", toN64);
    const QString n64Info = window.songInfoForCheck();
    check(contains(n64Info, "chip=\"N64 RSP\"") && contains(n64Info, "arch=\"Nintendo 64\""),
          "A: an N64 target badges N64 hardware, not PlayStation 1 (the 2026-11-12 report)",
          n64Info.toStdString());
    check(!contains(n64Info, "chip=\"PS1 SPU\"") && !contains(n64Info, "arch=\"PlayStation 1\""),
          "A: no PlayStation badge survives on an N64 target", n64Info.toStdString());

    // ---- THE PLAYBACK UNIT (docs/189 D189-5/D189-6, 2026-11-13) ----------------------------------
    // The user's 2026-11-12 direction (docs/188): playback must relay to the OUTPUT driver's engine, and no
    // pane may present one machine's budget as another's. The N64 target declares the N64 audio engine; this
    // build has no N64 renderer yet, so the session runs the PS1 SPU fallback and the pane must say BOTH. The
    // falsifier is exactly the defect docs/188 M4 measured: "N64 SAMPLE MEMORY (ARAM)" over the PS1's 512 KiB
    // with nothing saying the number was the PlayStation's.
    // UPDATED 2026-11-28 (the N64 RSP renderer landed in 3761315d): the target's DECLARED engine is now the
    // engine that RUNS, so there is no PS1 fallback to name and the memory card is the N64 engine's own. The law
    // these checks exist for is unchanged - the pane must say WHICH engine is sounding the song and the memory
    // figure must belong to that engine - so they pin the no-fallback state the build ships. The falsifier is
    // the old state they used to pin (engine "PS1 SPU", fallback 1, over an "N64 RSP SAMPLE MEMORY" card: the
    // docs/188 M4 defect) and it fails them as loudly as before.
    check(contains(n64Info, "playbackEngine=\"N64 RSP audio engine\"") &&
              contains(n64Info, "playbackDeclaredEngine=\"N64 RSP audio engine\"") &&
              contains(n64Info, "playbackFallback=0"),
          "A: an N64 target runs its DECLARED engine with no fallback (docs/189 D189-6, 3761315d)",
          n64Info.toStdString());
    check(contains(n64Info, "memoryTitle=\"N64 RSP audio engine SAMPLE MEMORY (ARAM)\"") &&
              contains(n64Info, "memoryOwner=\"(N64 RSP audio engine)\"") &&
              !contains(n64Info, "fallback for"),
          "A: the memory card's number belongs to the RUNNING engine (docs/188 M4)", n64Info.toStdString());
    check(!contains(n64Info, "memoryTitle=\"N64 RSP SAMPLE MEMORY"),
          "A: no N64-labelled sample-memory total is rendered for a machine that is not sounding the song",
          n64Info.toStdString());
    // A SESSION WITH NO FALLBACK: the FF7 summary captured before the switches above declares and runs the
    // PS1 SPU, so the same fields must be present and the fallback flag false. This is what stops the new
    // sentence from becoming a permanent "fallback" warning on every PlayStation session.
    check(contains(ff7, "playbackEngine=\"PS1 SPU\"") && contains(ff7, "playbackFallback=0"),
          "A: an FF7 session runs its declared PS1 SPU with no fallback", ff7.toStdString());
    // THE CENTRAL-FORMAT PLAYBACK PLAN runs against the session document through the one family dispatch + the
    // target-neutral plan + its validator (docs/189 P2e). Fixture-free: even this empty FF7 new song must produce
    // a VALIDATED plan (0 notes), which proves the dispatch and the plan run headlessly through the real shell,
    // not only in the hub unit tests. The plan is what the output driver's engine will consume (P1).
    const QString emptyPlan = window.hubPlanReportForCheck();
    check(contains(emptyPlan, "hub-plan:") && contains(emptyPlan, "validator PASS"),
          "A: the session document produces a validated target-neutral playback plan",
          emptyPlan.toStdString());

    // RESTORE THE SESSION for [B]: the N64 target above must not leak into the SMRPG scenario. [A] leaves the
    // FF4 output driver in force at its end (that is the state [B] has always started from), so this restores
    // exactly that instead of a generic ff7.
    const std::string backToFf4 = window.setOutputDriverForCheck(QStringLiteral("ff4"));
    check(backToFf4 == "ff4", "A: the FF4 output driver is restored before [B]", backToFf4);

    // HUB-FIRST EDITED EXPORT (docs/189 C/D): when the session hub diverges from the document, the FF7 host route must
    // hand the WRITER the hub's realization - the central format is what gets baked, named in the export detail.
    {
      const std::filesystem::path exportFixture = "FF7PSF/104 Anxious Heart.minipsf";
      if (std::filesystem::exists(exportFixture, ec)) {
        const std::string exportTarget = window.setOutputDriverForCheck(QStringLiteral("ff7"));
        check(exportTarget == "ff7", "B0x: the FF7 export target is selected", exportTarget);
        QString exportOpenError;
        const bool exportOpened = window.openSong(QString::fromStdString(exportFixture.string()),
                                                  &exportOpenError);
        check(exportOpened, "B0x: the FF7 export fixture opens", exportOpenError.toStdString());
        if (exportOpened) {
          const QString exportReport = window.hubRealizationExportReportForCheck();
          std::printf("  B0x hub realization export: %s\n", qPrintable(exportReport));
          check(contains(exportReport, "hub-detail=1") && contains(exportReport, "ok=1"),
                "B0x: the edited export is written from the hub's realization, not the stale document",
                exportReport.toStdString());
          // HUB-FIRST EFFECT ADD on the same AKAO-model document (docs/189 C/D): the hub gains a volume point and the
          // new AKAO-model bake writes the command into the document before the UI handler uses that path.
          const QString addReport = window.akaoEffectAddThroughHubReportForCheck();
          std::printf("  B0x akau effect add: %s\n", qPrintable(addReport));
          check(contains(addReport, "akao-effect-add:") && contains(addReport, "inserted=1") &&
                    contains(addReport, "volume-raw=102"),
                "B0x: a hub-only volume point INSERTS an AKAO command (the ADD gesture's hub-first half)",
                addReport.toStdString());
          // HUB-FIRST IN-LANE VALUE EDIT on the same AKAO-model document (docs/189 item B): the SHIPPED rack SetOperand
          // action goes through the hub carrier, the differential bake updates the AKAO command, and it reverts cleanly.
          const QString valueReport = window.akaoLevelValueThroughHubReportForCheck();
          std::printf("  B0y akao value through hub: %s\n", qPrintable(valueReport));
          check(contains(valueReport, "hub-first=1") && contains(valueReport, "reverted=1") &&
                    contains(valueReport, "restored="),
                "B0y: a rack value edit goes hub-first and writes the AKAO command", valueReport.toStdString());
          // THE UNDO HALF (docs/158 D158-4): the SHIPPED undo action must restore BOTH the native operand and the hub
          // carrier; a carrier left holding the edited value after undo is exactly the stale-hub failure this pins.
          const QString undoReport = window.akaoLevelValueUndoThroughHubReportForCheck();
          std::printf("  B0y akao value undo hub: %s\n", qPrintable(undoReport));
          check(contains(undoReport, "undo=1"), "B0y: undo restores the native command AND the hub carrier",
                undoReport.toStdString());
        }
      } else {
        std::printf("  B0x SKIP: no FF7 export fixture\n");
      }
    }
    // PHASE C READINESS (docs/189 189.10.1): the SD2 encoder will reuse the profile-aware table API. Prove on a REAL
    // SD2 fixture that the SD2 probe locates the driver tables and the instrument tables through `AkaoV3Profile::Sd2`
    // - the first of the three unknowns (tables, song placement, loader) is then resolved.
    {
      const std::filesystem::path sd2Fixture = "SD2SNES/01 Fear of the Heavens.spc";
      if (std::filesystem::exists(sd2Fixture, ec)) {
        const std::string sd2Target = window.setOutputDriverForCheck(QStringLiteral("sd2"));
        check(sd2Target == "sd2", "B0y: the SD2 output target is selected", sd2Target);
        QString sd2Error;
        const bool sd2Opened = window.openSong(QString::fromStdString(sd2Fixture.string()), &sd2Error);
        check(sd2Opened, "B0y: the SD2 fixture opens", sd2Error.toStdString());
        if (sd2Opened) {
          const QString readiness = window.sd2ProfileReadinessReportForCheck();
          std::printf("  B0y sd2 readiness: %s\n", qPrintable(readiness));
          check(contains(readiness, "lengths=15") && contains(readiness, "widths=46") &&
                    contains(readiness, "tuning=8") && contains(readiness, "slot-adsr=10") &&
                    contains(readiness, "start-found=1") && contains(readiness, "entry=0cf1") &&
                    contains(readiness, "loader=0d76"),
                "B0y: the SD2 profile locates the driver/instrument tables AND the measured start-song pair",
                readiness.toStdString());
          // THE PHASE C WRITER PROOF: an EDITED SD2 song now exports through the re-encoder and its bytes decode back
          // with the SAME note count and the transposition applied (the unedited verbatim path is checked separately by
          // the readiness data; here the model is edited on purpose).
          const QString sd2Export = window.sd2EditedExportReportForCheck();
          std::printf("  B0y sd2 edited export: %s\n", qPrintable(sd2Export));
          check(contains(sd2Export, "exported=1") && !contains(sd2Export, "notes=0/"),
                "B0y: an edited SD2 song exports through the re-encoder and decodes back",
                sd2Export.toStdString());
        }
      } else {
        std::printf("  B0y SKIP: no SD2 fixture\n");
      }
    }
    // THE LUFIA INPUT ADAPTER (docs/189 189.10.2): a real Neverland SPC700 document must now project INTO the hub
    // (its own canonical events + dialect-aware lane walk), with the report naming what is not carried. The second
    // fixture (Lufia 2) exercises the other driver version.
    {
      const std::filesystem::path lufiaFixture = "Lufia1SNES/01 Departure.spc";
      if (std::filesystem::exists(lufiaFixture, ec)) {
        QString lufiaError;
        const bool lufiaOpened = window.openSong(QString::fromStdString(lufiaFixture.string()), &lufiaError);
        check(lufiaOpened, "B0z: the Lufia fixture opens", lufiaError.toStdString());
        if (lufiaOpened) {
          const QString lufiaReport = window.lufiaHubProjectionReportForCheck();
          std::printf("  B0z lufia hub: %s\n", qPrintable(lufiaReport));
          check(contains(lufiaReport, "projected=1") && !contains(lufiaReport, "notes=0") &&
                    contains(lufiaReport, "lufia-line=1"),
                "B0z: a Lufia document projects into the hub with its own adapter", lufiaReport.toStdString());
          check(contains(lufiaReport, "DIR sample(s)") &&
                    (contains(lufiaReport, "note(s) started") && !contains(lufiaReport, " 0 note(s) started")),
                "B0z: the Lufia session's S-DSP engine actually renders (DIR samples + notes started)",
                lufiaReport.toStdString());
          // THE LUFIA WRITER (docs/189 189.10.2): the lufia1/lufia2 output drivers are REAL writers now, not pending
          // stubs - an edited song exports and re-opens with the same note count and the edit applied.
          const QString lufiaExport = window.lufiaEditedExportReportForCheck();
          std::printf("  B0z lufia export: %s\n", qPrintable(lufiaExport));
          check(contains(lufiaExport, "exported=1") && contains(lufiaExport, "key-advanced=1") &&
                    !contains(lufiaExport, "notes=0/") &&
                    contains(lufiaExport, ("driver=" + std::string("lufia1")).c_str()),
                "B0z: an edited Lufia song exports through its own writer, re-decodes with the same note count and "
                "the edit applied",
                lufiaExport.toStdString());
        }
      } else {
        std::printf("  B0z SKIP: no Lufia fixture\n");
      }
      // LUFIA II — the other Neverland version (its $F0/$F4 semantics differ; the adapter must not assume Lufia 1).
      const std::filesystem::path lufia2Fixture = "Lufia2SNES/101 Time of Judgement.spc";
      if (std::filesystem::exists(lufia2Fixture, ec)) {
        QString lufia2Error;
        const bool lufia2Opened = window.openSong(QString::fromStdString(lufia2Fixture.string()), &lufia2Error);
        check(lufia2Opened, "B0z: the Lufia II fixture opens", lufia2Error.toStdString());
        if (lufia2Opened) {
          const QString lufia2Report = window.lufiaHubProjectionReportForCheck();
          std::printf("  B0z lufia II hub: %s\n", qPrintable(lufia2Report));
          check(contains(lufia2Report, "projected=1") && !contains(lufia2Report, "notes=0"),
                "B0z: a Lufia II document projects into the hub too", lufia2Report.toStdString());
          // THE LUFIA 2 WRITER PATH: the other Neverland version has RELATIVE playlist pointers, so it is proven
          // separately (the L2 law the core round-trip caught: section pointers are relative too).
          const QString lufia2Export = window.lufiaEditedExportReportForCheck();
          std::printf("  B0z lufia II export: %s\n", qPrintable(lufia2Export));
          check(contains(lufia2Export, "exported=1") && contains(lufia2Export, "key-advanced=1") &&
                    !contains(lufia2Export, "notes=0/") &&
                    contains(lufia2Export, ("driver=" + std::string("lufia2")).c_str()),
                "B0z: an edited Lufia II song exports through its own writer and the edit is applied",
                lufia2Export.toStdString());
        }
      } else {
        std::printf("  B0z SKIP: no Lufia II fixture\n");
      }
      // THE SUZUKI RE-ENCODER PROOF (docs/189 189.10.3): an EDITED SD3/SMRPG song exports through the new writer and
      // the written file re-opens with the SAME note count and the transposition applied.
      const std::pair<const char*, const char*> suzukiFixtures[] = {
          {"SD3SNES/101 Not Awaken.spc", "sd3"},
          {"SMRPGSNES/103 In the Flower Garden.spc", "smrpg"},
      };
      for (const auto& [fixturePath, expectedDriver] : suzukiFixtures) {
        const std::filesystem::path path = fixturePath;
        if (!std::filesystem::exists(path, ec)) {
          std::printf("  B0z SKIP: no Suzuki fixture at %s\n", fixturePath);
          continue;
        }
        QString suzukiError;
        const bool opened = window.openSong(QString::fromStdString(path.string()), &suzukiError);
        check(opened, std::string("B0z: the Suzuki fixture opens (") + expectedDriver + ")", suzukiError.toStdString());
        if (!opened) continue;
        const QString report = window.suzukiEditedExportReportForCheck();
        std::printf("  B0z suzuki %s: %s\n", expectedDriver, qPrintable(report));
        check(contains(report, "exported=1") && contains(report, "key-advanced=1") &&
                  !contains(report, "notes=0/") &&
                  contains(report, ("driver=" + std::string(expectedDriver)).c_str()),
              std::string("B0z: an edited ") + expectedDriver +
                  " song exports through the re-encoder, re-decodes with the same note count, and the edit is applied",
              report.toStdString());
        // THE TIMELINE CHECK for the Suzuki/N-SPC families too (the user's report covered every SNES source): when the
        // native engine is active, its tick->frame map must agree with the preview Player's on the same document.
        const QString suzukiTiming = window.sdspTimingReportForCheck();
        std::printf("  B0z suzuki %s timing: %s\n", expectedDriver, qPrintable(suzukiTiming));
        if (contains(suzukiTiming, "sdsp-timing: match=")) {
          check(contains(suzukiTiming, "match=1"),
                std::string("B0z: the ") + expectedDriver +
                    " native engine timeline matches the preview (Player) timeline",
                suzukiTiming.toStdString());
        }
      }
    }
    // ---- [B] THE USER'S SCENARIO: an SMRPG import converted to FF7 --------------------------
    std::printf("\n--- [B] SMRPG import, then the FF7 output driver ---\n");
    if (!haveFixture) {
      std::printf("gate_song_info: SKIP - no SMRPG fixture at %s (the [A] laws still ran)\n",
                  fixture.c_str());
      // [A] ran and mattered; a SKIP here is still a SKIP per the fixtures rule, but it must not be a
      // pass when [A] failed.
      if (g_failures != 0) {
        std::printf("gate_song_info: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
        return 1;
      }
      return 3;
    }
    // ---- [B0] THE NATIVE ANCHOR ON REAL PS1 SONGS (docs/189 P3c-8) ---------------------------
    // A same-driver PS1 session IS the native anchor: the plan is projected from the same document the Player is built
    // from, so every note must agree. Fixture-gated per driver; all three PS1 targets are checked because each has its
    // own importer and its own plan projection.
    {
      struct NativeAnchorFixture {
        const char* label;
        const char* targetId;
        const char* path;
      };
      const NativeAnchorFixture anchors[] = {
          {"B0 ff7", "ff7", "FF7PSF/104 Anxious Heart.minipsf"},
          {"B0 ff8", "ff8", "FF8PSF/102 Balamb Garden.psf"},
          {"B0 ff9", "ff9", "FF9PSF/101 The Place I'll Return to Someday.psf"},
      };
      for (const NativeAnchorFixture& anchor : anchors) {
        if (!std::filesystem::exists(anchor.path, ec)) {
          std::printf("  %s SKIP: no fixture at %s\n", anchor.label, anchor.path);
          continue;
        }
        // [A] left the session targeting ff4; the check seam's choice must be set before the load so the opened song
        // plays through its own driver.
        const std::string anchorTarget = window.setOutputDriverForCheck(QString::fromStdString(anchor.targetId));
        check(anchorTarget == anchor.targetId,
              std::string(anchor.label) + ": the native-anchor target is selected before the load", anchorTarget);
        QString anchorError;
        const bool anchorOpened = window.openSong(QString::fromStdString(anchor.path), &anchorError);
        check(anchorOpened, std::string(anchor.label) + ": the fixture opens", anchorError.toStdString());
        if (!anchorOpened) continue;
        // THE SESSION HUB CARRIER (docs/189 item A) on the PS1 routes too: the refresh funnel must project the document
        // for every input family, not only the SNES/N64 ones.
        const QString anchorHub = window.sessionHubReportForCheck();
        std::printf("  %s hub carrier: %s\n", anchor.label, qPrintable(anchorHub));
        check(contains(anchorHub, "hub: projected"),
              std::string(anchor.label) + ": the open route fills the session hub carrier", anchorHub.toStdString());
        const QString nativeEquivalence = window.psxPlanEquivalenceReportForCheck();
        std::printf("  %s\n", qPrintable(nativeEquivalence));
        check(contains(nativeEquivalence, "plan-equivalence: PASS") &&
                  contains(nativeEquivalence, "validator PASS") &&
                  !contains(nativeEquivalence, "notes 0/") &&
                  contains(nativeEquivalence, "tick-mismatch 0") &&
                  contains(nativeEquivalence, "pitch-mismatch 0") &&
                  contains(nativeEquivalence, "duration-mismatch 0"),
              std::string(anchor.label) + ": on the native anchor the plan matches the Player's sequence note-for-note",
              nativeEquivalence.toStdString());
      }
    }
    QString openError;
    const bool opened = window.openSong(QString::fromStdString(fixture), &openError);
    check(opened, "B: the SMRPG fixture opens", openError.toStdString());
    if (!opened) {
      std::printf("gate_song_info: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
      return 1;
    }
    // THE CENTRAL FORMAT ROW IN SONG INFO (docs/189 item A/B): the pane must show the session carrier's projection
    // counts, so the migration is visible to the user - not only in a check report.
    {
      const QString hubFacts = window.songInfoForCheck();
      std::printf("  B hub row: %s\n",
                  qPrintable(hubFacts.mid(hubFacts.indexOf(QStringLiteral("hubProjected=")), 96)));
      check(contains(hubFacts, "hubProjected=1") && !contains(hubFacts, "hubTracks=0") &&
                contains(hubFacts, "hubGaps=") && !contains(hubFacts, "hubGaps=0"),
            "B: the Song Info pane shows the session hub projection's counts AND its named gaps",
            hubFacts.toStdString());
    }
    // THE HUB -> AKAO-PSX PROJECTION on the open document (docs/189 item D): realize the hub into an AKAO Sequence,
    // project it back, and require every note to survive the round trip (the parts with no measured inverse are named).
    {
      const QString realizeReport = window.sessionHubRealizeReportForCheck();
      std::printf("  B hub realize: %s\n", qPrintable(realizeReport));
      check(contains(realizeReport, "hub realize:") && contains(realizeReport, "notes 188/188") &&
                contains(realizeReport, "projected 1"),
            "B: the hub realizes into an AKAO-PSX sequence and projects back note-for-note",
            realizeReport.toStdString());
    }
    // The unedited projection must bake to NO CHANGE (the native anchor must never normalise itself), and the edited
    // projection must change the native effect commands. This is the pipeline the effect-rack tabs will drive.
    {
      const QString bakeReport = window.sessionHubEffectBakeReportForCheck();
      std::printf("  B bake seam: %s\n", qPrintable(bakeReport));
      check(contains(bakeReport, "unedited: ok=1 removed 0") &&
                contains(bakeReport, "edited: ok=1") && contains(bakeReport, "native-differs 1"),
        "B: the hub-edit -> same-driver effect bake seam works on the open document (no-op unedited, changed edited)",
        bakeReport.toStdString());
    }
    // THE HUB-FIRST EDITED EXPORT, END TO END (docs/189 item C). Two halves, both MEASURED on real bytes:
    //  (a) the UNEDITED same-driver export is the native anchor: write the open document through its own writer, re-open
    //      the file, and find the same volume commands and notes (byte-exact native path preserved);
    //  (b) after the shipped hub-first delete, the SAME-DRIVER export of the edited document is HONEST either way: a
    //      family with a measured re-encoder writes it (the SD2 and Suzuki writers are live now), and a family without
    //      one REFUSES BY NAME ("EDITED after import ... PENDING") - the commission's hard rule is to NAME that, never
    //      fake a bake. The session itself did lose the commands (lowered=1) through the differential bake, which is the
    //      hub-first half.
    {
      const QString exportReport = window.editedExportRoundTripReportForCheck();
      std::printf("  B hub-first export: %s\n", qPrintable(exportReport));
      const bool editedHonest =
          (contains(exportReport, "edited-export=REFUSED") && contains(exportReport, "refusal-named=1")) ||
          contains(exportReport, "edited-export=OK");
      check(contains(exportReport, "unedited-roundtrip=1") && contains(exportReport, "lowered=1") && editedHonest,
            "B: the unedited export round-trips the native bytes; the edited export is RE-ENCODED or refused BY NAME "
            "(never silently faked)",
            exportReport.toStdString());
    }

    // THE SHIPPED DELETE HANDLER, HUB-FIRST (docs/158 D158-4, docs/159 increment 3): deleting an in-use effect tab on
    // a source-byte document must remove the tab, change the native commands through the differential bake, and the hub
    // carrier must re-project afterwards - the edit is a hub edit, the native dialect follows.
    {
      const QString hubDelete = window.hubEffectDeleteReportForCheck();
      std::printf("  B hub delete: %s\n", qPrintable(hubDelete));
      check(contains(hubDelete, "inUse 1->0") && contains(hubDelete, "projected") &&
                !contains(hubDelete, "FAIL"),
            "B: deleting an effect tab goes through the hub edit and re-projects the carrier", hubDelete.toStdString());
    }

    // THE PLAN ON A REAL DOCUMENT: the SMRPG .spc is the source-byte (Suzuki) family, so this exercises the
    // song's own notes through the source-byte adapter -> hub -> scheduleFromHub (docs/189 P2e). The falsifier is
    // a plan that stops reaching the notes or fails validation. Only the SUMMARY line is inspected for the note
    // count: the plan's appended resolution lines legitimately contain "0 note(s) ..." for program assignments.
    const QString smrpgPlan = window.hubPlanReportForCheck();
    const QString smrpgPlanSummary = smrpgPlan.left(smrpgPlan.indexOf(QLatin1Char('\n')));
    check(contains(smrpgPlan, "hub-plan:") && contains(smrpgPlanSummary, "validator PASS") &&
              contains(smrpgPlanSummary, "note(s)") && !contains(smrpgPlanSummary, "0 note(s)"),
          "B: the SMRPG document's plan carries its notes through the source-byte adapter",
          smrpgPlan.toStdString());
    // THE AUDIT REFUSES A NATIVE-ENGINE SESSION BY NAME (docs/189 P3c-8): with the S-DSP engine rendering, the
    // Player's sequence is not what sounds, so a plan/Player comparison would be meaningless - and it says so.
    const QString engineRefused = window.psxPlanEquivalenceReportForCheck();
    std::printf("  %s\n", qPrintable(engineRefused));
    check(contains(engineRefused, "native S-DSP engine is the renderer"),
          "B: plan-equivalence refuses an engine-rendered session by name", engineRefused.toStdString());
    // AND THE NATIVE S-DSP ENGINE SOUNDS IT FROM THE SNAPSHOT'S OWN ARAM (docs/189 P3c-3): the whole route the
    // live path will use — document -> one hub dispatch -> plan -> S-DSP engine fed by ARAM/DIR -> PCM — with
    // no PlayStation SPU code in it. The falsifiers: no material captured, not projected, no notes started, or
    // silence.
    const QString sdspReport = window.sdspEngineReportForCheck(1200);
    check(contains(sdspReport, "sdsp engine:") && !contains(sdspReport, "no SPC material") &&
              !contains(sdspReport, "not an S-DSP target session") &&
              !contains(sdspReport, "NOT projected") && !contains(sdspReport, " 0 note(s) started") &&
              !contains(sdspReport, "peak 0 ["),
          "B: the SMRPG snapshot's own ARAM sounds through the native S-DSP engine (plan -> engine -> PCM)",
          sdspReport.toStdString());
    std::printf("  sdsp probe: %s\n", qPrintable(sdspReport));
    // AND THE ENGINE THE *LOAD* BUILT RENDERS IT, INSIDE FULL SCALE (docs/189 P3c-3): the same engine object the
    // live callback will read, through the same ARAM/DIR/plan route, with the headroom/saturation output stage.
    const QString sdspPcm = window.renderSdspPcmForCheck();
    std::printf("  %s\n", qPrintable(sdspPcm));
    check(contains(sdspPcm, "sdsp pcm:") && !contains(sdspPcm, "no engine built") &&
              !contains(sdspPcm, "refused") && !contains(sdspPcm, "peak 0,"),
          "B: the loaded engine's PCM is non-silent and inside full scale (the headroom stage)",
          sdspPcm.toStdString());
    // AND THE LIVE CALLBACK RENDERS THROUGH IT (docs/189 P3c-3 part 2b): play, one device period through
    // Playback::renderForDevice (the WASAPI callback's own entry), then pause and stop. The check requires audible
    // PCM, a playhead that moved, and a stop that lands back at zero — the transport the Player owned.
    const QString sdspCallback = window.sdspCallbackReportForCheck();
    std::printf("  %s\n", qPrintable(sdspCallback));
    check(contains(sdspCallback, "sdsp callback:") && !contains(sdspCallback, "not active") &&
              !contains(sdspCallback, "no engine") && !contains(sdspCallback, "peak 0,") &&
              !contains(sdspCallback, "pause tail peak 0,") &&
              contains(sdspCallback, "tick after stop 0"),
          "B: the live callback renders the S-DSP engine, rings out on pause, and stop lands at zero",
          sdspCallback.toStdString());

    const QString smrpg = window.songInfoForCheck();
    check(contains(smrpg, "driver=smrpg"),
          "B: the import stamps Suzuki provenance", smrpg.toStdString());
    check(contains(smrpg, "chip=\"SNES S-DSP\"") && contains(smrpg, "arch=\"Super Nintendo\""),
          "B: an SMRPG song badges S-DSP hardware (the id-list branch badged PS1)", smrpg.toStdString());
    check(contains(smrpg, "title='DSP ECHO'"),
          "B: the card is the echo card while the session is on the S-DSP", smrpg.toStdString());
    // THE RUNNING UNIT IS THE S-DSP NOW (docs/189 P3c-3 part 3): the native engine built and it IS the callback, so
    // the card must name the S-DSP as RUNNING - no PS1 fallback sentence - and its own 64 KiB budget rather than
    // the PlayStation's 512 KiB. The falsifier is the old state this gate used to pin: playbackEngine="PS1 SPU"
    // with playbackFallback=1 over a "PS1 SPU SAMPLE MEMORY (ARAM)" card.
    check(contains(smrpg, "playbackEngine=\"SNES S-DSP\"") && contains(smrpg, "playbackFallback=0") &&
              !contains(smrpg, "fallback for") &&
              contains(smrpg, "memoryTitle=\"SNES S-DSP SAMPLE MEMORY (ARAM)\""),
          "B: the S-DSP engine makes the S-DSP the RUNNING unit, with no PS1 fallback in the card",
          smrpg.toStdString());

    const std::string toFf7 = window.setOutputDriverForCheck(QStringLiteral("ff7"));
    check(toFf7 == "ff7", "B: the FF7 output driver is accepted", toFf7);

    const QString converted = window.songInfoForCheck();
    check(contains(converted, "driver=smrpg") && contains(converted, "currentDriver=ff7"),
          "B: provenance stays smrpg, the driver in force is ff7", converted.toStdString());
    check(contains(converted, "chip=\"PS1 SPU\"") && contains(converted, "arch=\"PlayStation 1\""),
          "B: the pane now describes the FF7 driver's machine (the user's report)", converted.toStdString());
    check(contains(converted, "title='DSP REVERB'"),
          "B: the card is the PS1 reverb card under the FF7 target", converted.toStdString());
    // THE BODY FOLLOWED THE TITLE. The echo card's button reads the echo state ("ON"/"OFF"); the PS1
    // card's reads the preset ("None (Bypassed)  •  Configure..." for a header with no preset). Before
    // the setEffectName re-derive this stayed ON/OFF under a card retitled DSP REVERB — the exact
    // "still showing echo info" of the report. Case-sensitive: "None (Bypassed)" carries no "ON".
    check(!contains(converted, "preset='ON'") && !contains(converted, "preset='OFF'"),
          "B: the card's body is the PS1 preset row, not the echo registers", converted.toStdString());
    // AND THE PLAN-EQUIVALENCE AUDIT REFUSES A CONVERTED SESSION BY NAME (docs/189 P3c-8): the Player is reading the
    // Suzuki bridge's model, not the document, so comparing them as one music would be a lie.
    const QString convertedEquivalence = window.psxPlanEquivalenceReportForCheck();
    std::printf("  %s\n", qPrintable(convertedEquivalence));
    check(contains(convertedEquivalence, "plan-equivalence: different path") &&
              contains(convertedEquivalence, "smrpg") && contains(convertedEquivalence, "ff7"),
          "B: a converted session's plan-equivalence is refused by name", convertedEquivalence.toStdString());

    // HUB-FIRST PLAYBACK (docs/189 E+D): when a loaded project's stored HUB0 DIVERGES from the document and the target
    // is a PS1 SPU driver, the PS1 Player must be handed the HUB'S OWN realization - the central format is what sounds.
    {
      const QString authorityReport = window.hubAuthorityPlaybackReportForCheck();
      std::printf("  B hub-authority playback: %s\n", qPrintable(authorityReport));
      check(contains(authorityReport, "REALIZED the stored HUB0") &&
                contains(authorityReport, "sdsp-plan-source=1") &&
                contains(authorityReport, "divergence-in-session-report=1"),
            "B: a divergent hub drives BOTH engines - the S-DSP engine plans the hub carrier and the PS1 Player is "
            "handed the hub realization",
            authorityReport.toStdString());
    }
    // SPC0 SURVIVES SAVE/LOAD (docs/189 E): a saved S-DSP project must re-open its snapshot material, so the native
    // engine builds and (with the divergent hub) plans the hub carrier instead of refusing "no SPC material".
    {
      const QString snapshotReport = window.projectSnapshotPlaybackReportForCheck();
      std::printf("  B project snapshot playback: %s\n", qPrintable(snapshotReport));
      check(contains(snapshotReport, "dir=1") && contains(snapshotReport, "plan-from-hub=1") &&
                contains(snapshotReport, "divergence=1") && !contains(snapshotReport, "%1"),
            "B: a saved project re-opens its SPC snapshot and the S-DSP engine plans the hub carrier",
            snapshotReport.toStdString());
    }
    // ---- [C] MULTI-FAMILY ENGINE COVERAGE (docs/189 P3/P4) --------------------------------------
    // The native S-DSP engine must sound every S-DSP family whose hub sample identities ARE DIR slots (the Suzuki/N-SPC
    // families), and every other S-DSP family must be REFUSED BY NAME - never "0 notes started, N missing" silently.
    // Each fixture is optional; the check reaches a conclusion either way, and the target is forced to the family's own
    // driver first (a session otherwise inherits the previous one's target).
    const auto auditFamily = [&window, &ec](const char* label, const std::string& targetId,
                                            const std::filesystem::path& path, bool expectLoop = false) {
      if (!std::filesystem::exists(path, ec)) {
        std::printf("  %s SKIP: no fixture at %s\n", label, path.string().c_str());
        return;
      }
      const std::string familyTarget = window.setOutputDriverForCheck(QString::fromStdString(targetId));
      check(familyTarget == targetId, std::string(label) + ": the family's own output driver is selected",
            familyTarget);
      QString familyOpenError;
      const bool familyOpened = window.openSong(QString::fromStdString(path.string()), &familyOpenError);
      check(familyOpened, std::string(label) + ": the fixture opens", familyOpenError.toStdString());
      if (!familyOpened) return;
      // THE SESSION HUB CARRIER (docs/189 item A): every open route must fill the shell's hub projection of the
      // document, not only the native model. This is the check that keeps the other routes honest alongside the N64
      // route's own assertion.
      const QString familyHub = window.sessionHubReportForCheck();
      std::printf("  %s hub carrier: %s\n", label, qPrintable(familyHub));
      check(contains(familyHub, "hub: projected"),
            std::string(label) + ": the open route fills the session hub carrier", familyHub.toStdString());
      // THE PLANNER'S FIDELITY LEDGER (docs/156 increment 6, docs/189 item C): the hub planner is the first live
      // consumer of the session carrier, and its ledger must account for EVERY lane difference it makes against the
      // SELECTED output driver - a missing or false-claim audit line is a silent loss, which is the defect it exists for.
      const QString familyPlanner = window.sessionHubPlannerReportForCheck();
      std::printf("  %s planner: %s\n", label, qPrintable(familyPlanner.left(700)));
      check(contains(familyPlanner, "hub planner:") && contains(familyPlanner, "audit complete") &&
                !contains(familyPlanner, "AUDIT missing") && !contains(familyPlanner, "AUDIT false claim"),
            std::string(label) + ": the hub planner's fidelity ledger accounts for every lane difference",
            familyPlanner.toStdString());
      const QString familyRefusal = window.sdspEngineRefusalForCheck();
      const QString familyProbe = window.sdspEngineReportForCheck(1200);
      std::printf("  %s probe: %s\n", label, qPrintable(familyProbe));
      std::printf("  %s refusal: %s\n", label, qPrintable(familyRefusal));
      const QString familyInfo = window.songInfoForCheck();
      // THE BANK-ROW -> DIR-SLOT JOIN IS THE ACCEPTANCE (docs/189 P4): after it, a snapshot-built bank's rows name
      // their own DIR entries and the projection resolves programs through the bank, so these families MUST be active.
      check(familyRefusal == QStringLiteral("<none>"),
            std::string(label) + ": the bank-row -> DIR-slot join makes the engine ACTIVE for this family",
            familyRefusal.toStdString());
      if (familyRefusal == QStringLiteral("<none>")) {
        check(contains(familyProbe, "sdsp engine:") && !contains(familyProbe, "not an S-DSP target session") &&
                  !contains(familyProbe, "no SPC material") && !contains(familyProbe, " 0 note(s) started"),
              std::string(label) + ": the native S-DSP engine sounds this family's snapshot",
              familyProbe.toStdString());
        const QString familyPcm = window.renderSdspPcmForCheck();
        std::printf("  %s pcm: %s\n", label, qPrintable(familyPcm));
        check(contains(familyPcm, "sdsp pcm:") && !contains(familyPcm, "no engine built") &&
                  !contains(familyPcm, "peak 0,"),
              std::string(label) + ": the loaded engine renders PCM for this family", familyPcm.toStdString());
        check(contains(familyInfo, "playbackEngine=\"SNES S-DSP\"") && contains(familyInfo, "playbackFallback=0"),
              std::string(label) + ": the S-DSP engine is the RUNNING unit for this family",
              familyInfo.toStdString());
        // THE TIMELINE CHECK (user report 2026-11-15: preview right, sequencer tempo wrong): the native S-DSP engine's
        // tick->frame map must agree with the PREVIEW engine's (the Player) on the same loaded document.
        const QString timingReport = window.sdspTimingReportForCheck();
        std::printf("  %s timing: %s\n", label, qPrintable(timingReport));
        check(contains(timingReport, "match=1"),
              std::string(label) + ": the native S-DSP engine's timeline matches the preview (Player) timeline",
              timingReport.toStdString());
        // THE FF4 GAIN ENVELOPE (docs/189 189.21): AKAO V1 stores its per-note envelope as driver expression decays; the
        // Player applies them and the hub must PROJECT them, or the native engine loses FF4's decay and note-off shape
        // (the user's 2026-11-15 report). This fails if the projection is removed.
        if (std::string(label) == "C ff4") {
          const QString ff4Hub = window.sessionHubReportForCheck();
          std::printf("  C ff4 hub envelope: %s\n", qPrintable(ff4Hub.left(700)));
          check(contains(ff4Hub, "expression-decay envelope(s) projected"),
                "C ff4: the hub projects FF4's GAIN expression-decay envelopes (the Player's note envelope)",
                ff4Hub.toStdString());
        }
        if (expectLoop) {
          // THE LOOP BRACKETS BELONG TO THE LIVE BLOCK FUNCTION (docs/189 P4): render through Playback's own
          // renderSdspBlock until the playhead passes the marked loop end and require it to wrap to the loop start.
          // The FF4 snapshot is the fixture that HAS a marked loop (Tick 0..6144).
          const QString loopReport = window.sdspLoopReportForCheck();
          std::printf("  %s loop: %s\n", label, qPrintable(loopReport));
          check(contains(loopReport, "wrapped 1"),
                std::string(label) + ": the engine wraps at the snapshot's marked loop end",
                loopReport.toStdString());
        }
      }
    };
    auditFamily("C ff4", "ff4", "FF4SNES/01 The Prelude.spc", /*expectLoop=*/true);
    auditFamily("C ff5", "ff5", "FF5SNES/101 Ahead on our Way.spc");
    auditFamily("C ff6", "ff6", "FF6SNES/101a Opening Theme (part 1).spc");
    // The cross-song engine-position carry-over (fixed 2026-11-14) had made CT's load-built engine start mid-song;
    // this family is now asserted like every other one.
    auditFamily("C ct", "ct", "CTSNES/101 Presentiment.spc");
    auditFamily("C rd", "rd", "RDSNES/01 Summer Day.spc");
    // THE NAMED REFUSAL ON A FAMILY WITH NO HUB ADAPTER (docs/189 item F): Lufia must be REFUSED BY NAME in the carrier,
    // never projected as an empty score.
    std::filesystem::path lufiaFixture = "Lufia2SNES/101 Time of Judgement.spc";
    // A DIAGNOSTIC OVERRIDE: open any Lufia snapshot (the user's "Journey's End" reproduction, 2026-11-15).
    if (const char* lufiaOverride = std::getenv("AKSEQ_GATE_LUFIA_FIXTURE");
        lufiaOverride != nullptr && *lufiaOverride != '\0') {
      lufiaFixture = lufiaOverride;
    }
    if (std::filesystem::exists(lufiaFixture, ec)) {
      const std::string lufiaTarget = window.setOutputDriverForCheck(QStringLiteral("lufia2"));
      check(lufiaTarget == "lufia2", "C lufia: the family's own output driver is selected", lufiaTarget);
      QString lufiaError;
      const bool lufiaOpened = window.openSong(QString::fromStdString(lufiaFixture.string()), &lufiaError);
      check(lufiaOpened, "C lufia: the fixture opens", lufiaError.toStdString());
      if (lufiaOpened) {
        const QString lufiaHub = window.sessionHubReportForCheck();
        std::printf("  C lufia hub carrier: %s\n", qPrintable(lufiaHub));
        // THE ENGINE'S OWN FACTS for this exact session (the diagnostic that finds a corrupted plan/material join): the
        // probe reports DIR/plan counts, started/missing/stolen notes and the program-resolution tally.
        const QString lufiaEngine = window.sdspEngineReportForCheck(1500);
        std::printf("  C lufia engine probe: %s\n", qPrintable(lufiaEngine));
        std::printf("  C lufia engine refusal: %s\n", qPrintable(window.sdspEngineRefusalForCheck()));
        // THE LUFIA ADAPTER IS LIVE (docs/189 189.10.2): the carrier PROJECTS the family and NAMES its gaps. The old
        // assertion looked for "refused by name" and passed on a substring accident (that phrase appeared inside the
        // adapter's own limitations line) while the carrier was in fact projecting - fixed to assert the truth.
        check(contains(lufiaHub, "hub: projected") && contains(lufiaHub, "lufia projection") &&
                  contains(lufiaHub, "ADSR"),
              "C lufia: the hub carrier projects the Lufia family and names its gaps (ADSR/$F6/LFO)",
              lufiaHub.toStdString());
        // THE HEADER FACTS (docs/189 189.22): the initial tempo and the song's percussion table must reach the plan, or a
        // song like "Journey's End" runs at the engine default with unprogrammed percussion notes (the user's corruption).
        check(contains(lufiaHub, "the song header's initial tempo") && contains(lufiaHub, "percussion table:"),
              "C lufia: the header tempo and percussion table are projected into the plan",
              lufiaHub.toStdString());
        check(contains(lufiaEngine, "0 have no program assignment") && !contains(lufiaEngine, "bpm 0.000000"),
              "C lufia: every plan note resolves to an instrument and the plan has a real tempo",
              lufiaEngine.toStdString());
        const QString lufiaTiming = window.sdspTimingReportForCheck();
        std::printf("  C lufia timing: %s\n", qPrintable(lufiaTiming));
        check(contains(lufiaTiming, "match=1"),
              "C lufia: the native plan's timeline matches the Player preview (same tempo map)",
              lufiaTiming.toStdString());
        // THE MATERIAL JOIN (docs/189 189.21): Lufia's bank rows are built in program/percussion order, not SRCN order, so
        // each row MUST name its DIR slot or the native engine sounds a wrong/absent sample (the user's 2026-11-15
        // "Lufia is not importing or playing correctly" report). This check fails if the join is removed.
        const QString lufiaMaterial = window.sdspMaterialReportForCheck();
        std::printf("  C lufia material: %s\n", qPrintable(lufiaMaterial));
        check(contains(lufiaMaterial, "rows=") && contains(lufiaMaterial, "dir-slotted=") &&
                  !contains(lufiaMaterial, "dir-slotted=0") && !contains(lufiaMaterial, "resolved=0"),
              "C lufia: every bank row names its DIR slot, so the native engine sounds the right sample",
              lufiaMaterial.toStdString());
        const QString lufiaStop = window.sdspStopLatencyReportForCheck();
        std::printf("  C lufia stop: %s\n", qPrintable(lufiaStop));
        check(contains(lufiaStop, "closed=1") && contains(lufiaStop, "bounded=1"),
              "C lufia: a stop rewinds within the engine's bounded tail (no multi-second lag)",
              lufiaStop.toStdString());
        const QString lufiaPause = window.sdspPauseLatencyReportForCheck();
        std::printf("  C lufia pause: %s\n", qPrintable(lufiaPause));
        check(contains(lufiaPause, "closed=1") && contains(lufiaPause, "bounded=1") &&
                  contains(lufiaPause, "faded=1"),
              "C lufia: a pause settles within the engine's short faded tail (no 1.2 s lag, no hard cut)",
              lufiaPause.toStdString());
      }
    } else {
      std::printf("  C lufia SKIP: no Lufia fixture at %s\n", lufiaFixture.string().c_str());
    }
  // ---- [R] A ROM SONG REACHES FILE > OPEN RECENT > SONGS (docs/210) -------------------------------
  //
  // The user: "the recent menus aren't being persistent". MEASURED 2026-11-17: the recent-song record sat at
  // the END of `openSnesSong`, and six family branches (FF5, the N-SPC cartridges, Suzuki/Snescart, **Lufia**,
  // Radical Dreamers) return straight out of `openSpcBytes` before reaching it - so Files kept the ROM (the
  // picker records that) while Songs stayed empty, which reads as the recents clearing themselves. The gate
  // cannot read the settings file (a check run suppresses the write by design), so it reads the recording CALL
  // SITE: the old route reported song-calls=0 here. The fixture is the Lufia 1 cartridge because it is the
  // user's own failing case; it exercises the same early-return branch as the other five families.
  {
    const std::filesystem::path lufiaRom = "Lufia1SNES/Lufia & the Fortress of Doom (USA).sfc";
    if (std::filesystem::exists(lufiaRom, ec)) {
      QString romError;
      const bool romOpened = window.openSnesRomForCheck(lufiaRom, &romError);
      check(romOpened, "R: the Lufia cartridge opens for the recent-song route", romError.toStdString());
      if (romOpened) {
        // A row in the middle of the cartridge's list, through the same branch every Lufia row takes. The
        // check is about the ROUTE (does the record call happen), not about which title this index is.
        const int romSong = 11;
        QString songError;
        const bool songOpened = window.openSnesSongForCheck(romSong, /*autoMap=*/true, &songError);
        check(songOpened, "R: a Lufia ROM song opens", songError.toStdString());
        const QString record = window.recentRecordingReportForCheck();
        std::printf("  R recent record: %s\n", qPrintable(record));
        check(!contains(record, "song-calls=0") && contains(record, "kind=snes") &&
                  contains(record, "index=11") &&
                  record.contains(QStringLiteral("Lufia & the Fortress of Doom (USA).sfc")),
              "R: opening a ROM song reaches the recent-song recorder (the early return that skipped it)",
              record.toStdString());
      }
    } else {
      std::printf("  R recent-song SKIP: no Lufia cartridge fixture\n");
    }
  }
  // ---- [S] A SOUND EFFECT IS ONE-SHOT (docs/213) ----------------------------------------------------
  //
  // The user: "when I play lufia sound effects it loops. I would like all sound effects to be one shot."
  // MEASURED 2026-11-18 on Lufia 1 effect 0: the sequence ends at tick 14, there are no loop marks, and the
  // transport still read `playing=1 tick=14/14` at 1.2 s and 3.2 s - the effect's sample is a LOOPED BRR, so
  // nothing ever released the voice. The fix keys every voice off at the plan's end; this check plays the open
  // effect past its end and requires the transport to have finished. On the old code `finished=0`.
  {
    const std::filesystem::path lufiaRom = "Lufia1SNES/Lufia & the Fortress of Doom (USA).sfc";
    if (std::filesystem::exists(lufiaRom, ec)) {
      QString sfxError;
      const bool sfxOpened = window.openSnesSoundEffectForCheck(0, &sfxError);
      check(sfxOpened, "S: a Lufia sound effect opens", sfxError.toStdString());
      if (sfxOpened) {
        const QString report = window.soundEffectOneShotReportForCheck();
        std::printf("  S sfx one-shot: %s\n", qPrintable(report));
        check(contains(report, "finished=1"),
              "S: the effect is one-shot (the transport finished at the effect's end, not looping on a looped "
              "sample)",
              report.toStdString());
      }
    } else {
      std::printf("  S one-shot SKIP: no Lufia cartridge/effect fixture\n");
    }
  }
  // ---- [P5] THE NES ENGINE BEHIND play::Renderer (docs/189 P5): a real NES import must run its OWN 2A03 renderer,
  // and the declared-vs-running surface must say so with no PS1 fallback. Fixture-gated on FF123NES/.
  {
    const std::filesystem::path nesRom = "FF123NES/Final Fantasy (USA).nes";
    if (std::filesystem::exists(nesRom, ec)) {
      QString nesError;
      const bool nesOpened = window.openNesRomForCheck(nesRom, 0, &nesError, /*askAboutMapping=*/false);
      check(nesOpened, "P5: a real NES ROM opens through the shipped import path", nesError.toStdString());
      if (nesOpened) {
        // THE ACTIVATED STATE (docs/189 189.14, activation option b): an NES-source session declares its OWN 2A03
        // machine even though its export target stays ff7 (there is no 2A03 writer), the renderer builds from the hub
        // plan, and the declared-vs-running surface says declared == running with no PS1 fallback.
        const QString nesReport = window.nesApuEngineReportForCheck();
        std::printf("  P5 nes engine: %s\n", qPrintable(nesReport));
        check(contains(nesReport, "declared=\"NES 2A03 APU\"") &&
                  contains(nesReport, "running=\"NES 2A03 APU\"") && contains(nesReport, "fallback=0") &&
                  contains(nesReport, "built=1") && contains(nesReport, "active=1"),
              "P5: a real NES import plays on its OWN 2A03 renderer (declared == running, no PS1 fallback)",
              nesReport.toStdString());
      }
    } else {
      std::printf("  P5 NES SKIP: no fixture at %s\n", nesRom.string().c_str());
    }
  }
  // ---- [P5] THE SOFTWARE-MIXER ENGINE BEHIND play::Renderer (docs/189 P5): a real Impulse Tracker module must run its
  // OWN software mixer (not the PS1 SPU fallback), with the declared-vs-running surface agreeing. Fixture-gated on a
  // root-level `.it` module.
  {
    const std::filesystem::path itFixture = "Awakening_edited.it";
    if (std::filesystem::exists(itFixture, ec)) {
      QString itError;
      const bool itOpened = window.openSong(QString::fromStdString(itFixture.string()), &itError);
      check(itOpened, "P5: a real Impulse Tracker module opens through the shipped import path", itError.toStdString());
      if (itOpened) {
        const QString mixerReport = window.softwareMixerEngineReportForCheck();
        std::printf("  P5 software mixer: %s\n", qPrintable(mixerReport));
        check(contains(mixerReport, "declared=\"software mixer\"") &&
                  contains(mixerReport, "running=\"software mixer\"") && contains(mixerReport, "fallback=0") &&
                  contains(mixerReport, "built=1") && contains(mixerReport, "active=1") &&
                  contains(mixerReport, "engine software mixer") && contains(mixerReport, "no reverb bus") &&
                  !contains(mixerReport, "0 bank sample(s) decoded"),
              "P5: a real IT module plays on its OWN software mixer (declared == running, no PS1 fallback)",
              mixerReport.toStdString());
      }
    } else {
      std::printf("  P5 software-mixer SKIP: no fixture at %s\n", itFixture.string().c_str());
    }
  }
  // ---- [P5] THE N64 ENGINE BEHIND play::Renderer (docs/189 189.18): a real SM64 import. TWO states, both asserted,
  // because the shipped default and the engine are different product decisions:
  //   * DEFAULT (commit b1d85cf1, docs/200 §200.16): the flag is false and a real import must show the NAMED PS1 SPU
  //     fallback. The owner heard the engine's output regress on the 2026-11-15 package ("output is horribly
  //     regressed, lots of echo ... this is scary") and it went back off; a surface that claimed the engine ran
  //     would be the lie this gate exists to catch.
  //   * FORCED (`AKSEQ_N64_ENGINE=1`, the A/B switch): the engine must actually run on a real import - native
  //     material, the AL aux bus, no PS1 fallback - or the switch is dead and nobody would notice.
  // The second state runs in a FRESH window: the load funnel caches per session, so re-opening in the same window
  // would report the first load's engine. This gate used to assert ONLY the forced state, so it silently required
  // the caller to export AKSEQ_N64_ENGINE=1 - it failed in a clean environment from b1d85cf1 until this fix.
  {
    std::string n64Root;
    char* n64Value = nullptr;
    std::size_t n64ValueSize = 0;
    if (_dupenv_s(&n64Value, &n64ValueSize, "AKSEQ_N64_DIR") == 0 && n64Value != nullptr) {
      n64Root = n64Value;
      std::free(n64Value);
    }
    std::filesystem::path n64Rom;
    if (!n64Root.empty()) {
      const std::filesystem::path dir = std::filesystem::path(n64Root) / "Mario64N64";
      std::error_code n64Ec;
      if (std::filesystem::is_directory(dir, n64Ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(dir, n64Ec)) {
          if (!entry.is_regular_file(n64Ec)) continue;
          const std::string ext = entry.path().extension().string();
          if (ext == ".z64" || ext == ".n64" || ext == ".v64") {
            n64Rom = entry.path();
            break;
          }
        }
      }
    }
    if (!n64Rom.empty()) {
      QString n64Error;
      const bool n64Opened = window.openN64FileForCheck(n64Rom, -1, &n64Error);
      check(n64Opened, "P5: a real N64 ROM opens through the shipped import path", n64Error.toStdString());
      if (n64Opened) {
        const QString n64Default = window.n64EngineReportForCheck();
        std::printf("  P5 n64 engine (shipped default): %s\n", qPrintable(n64Default));
        // UPDATED 2026-11-28: `3761315d` made the N64 RSP engine the SHIPPED default (it began as an opt-in
        // experiment behind AKSEQ_N64_ENGINE), so a real import now runs it and the report says so. The check's
        // law - the report names what is declared AND what runs, and a built engine is the one running - is
        // what it still pins; the forced-engine block below proves the opt-in path cannot disagree.
        check(contains(n64Default, "declared=\"N64 RSP audio engine\"") &&
                  contains(n64Default, "running=\"N64 RSP audio engine\"") &&
                  contains(n64Default, "fallback=0") && contains(n64Default, "built=1") &&
                  contains(n64Default, "active=1"),
              "P5: the shipped default for a real N64 import RUNS the N64 RSP engine (docs/200 §200.16)",
              n64Default.toStdString());
      }
      // THE FORCED ENGINE, in its own window so the open is a real load.
      qputenv("AKSEQ_N64_ENGINE", "1");
      {
        akseq::ui::MainWindow engineWindow;
        engineWindow.setSuppressModals(true);
        QString engineError;
        const bool engineOpened = engineWindow.openN64FileForCheck(n64Rom, -1, &engineError);
        check(engineOpened, "P5: the N64 ROM opens with the engine forced (AKSEQ_N64_ENGINE=1)",
              engineError.toStdString());
        if (engineOpened) {
          const QString n64Report = engineWindow.n64EngineReportForCheck();
          std::printf("  P5 n64 engine (forced): %s\n", qPrintable(n64Report));
          check(contains(n64Report, "declared=\"N64 RSP audio engine\"") &&
                    contains(n64Report, "running=\"N64 RSP audio engine\"") &&
                    contains(n64Report, "fallback=0") && contains(n64Report, "built=1") &&
                    contains(n64Report, "active=1") && contains(n64Report, "engine N64 RSP audio engine") &&
                    contains(n64Report, "AL aux bus") && !contains(n64Report, " 0 native sample(s)"),
                "P5: a real N64 import plays on its OWN engine when forced (native material, AL aux bus)",
                n64Report.toStdString());
        }
      }
      qunsetenv("AKSEQ_N64_ENGINE");
    } else {
      std::printf("  P5 N64 SKIP: no SM64 ROM under AKSEQ_N64_DIR/Mario64N64\n");
    }
  }
  // ---- [P5] THE SPU2 ENGINE BEHIND play::Renderer (docs/189 P5, docs/122): a real FFX PSF2 session must run its OWN
  // SPU2 renderer (bank material + the measured SPU2 reverb with the song's own preset). Fixture-gated on FFXPS2/.
  {
    std::filesystem::path ffxFixture;
    std::error_code ffxEc;
    if (std::filesystem::is_directory("FFXPS2", ffxEc)) {
      for (const auto& entry : std::filesystem::directory_iterator("FFXPS2", ffxEc)) {
        if (!entry.is_regular_file(ffxEc)) continue;
        if (entry.path().extension() == ".minipsf2") {
          ffxFixture = entry.path();
          break;
        }
      }
    }
    if (!ffxFixture.empty()) {
      QString ffxError;
      const bool ffxOpened = window.openSong(QString::fromStdString(ffxFixture.string()), &ffxError);
      check(ffxOpened, "P5: a real FFX PSF2 fixture opens through the shipped import path", ffxError.toStdString());
      if (ffxOpened) {
        const QString spu2Report = window.spu2EngineReportForCheck();
        std::printf("  P5 spu2 engine: %s\n", qPrintable(spu2Report));
        check(contains(spu2Report, "declared=\"PS2 SPU2\"") && contains(spu2Report, "running=\"PS2 SPU2\"") &&
                  contains(spu2Report, "fallback=0") && contains(spu2Report, "built=1") &&
                  contains(spu2Report, "active=1") && contains(spu2Report, "engine PS2 SPU2 (software core)") &&
                  contains(spu2Report, "measured SPU2 unit") && contains(spu2Report, "preset ") &&
                  !contains(spu2Report, " 0 bank sample(s) decoded"),
              "P5: a real FFX import plays on its OWN SPU2 engine (bank material + measured SPU2 reverb)",
              spu2Report.toStdString());
      }
    } else {
      std::printf("  P5 SPU2 SKIP: no fixture under FFXPS2/\n");
    }
  }
  }


  // ---- [P] PREVIEW == SEQUENCER (2026-11-15) -----------------------------------------------------
  // The user: "I don't know why but preview also doesn't play the same as sequenced, they're supposed to be exactly the
  // same except one is in its own sandbox" and "we shouldn't be making a preview driver and an in-app-sequence driver,
  // they should be exactly the same." The preview and the load now share `play::buildSdspSession` for the ENGINE half;
  // this section measures the MODEL half on real fixtures - the file the preview decodes for itself vs the document the
  // open route installs - by comparing the session engine's own build summary with the sandbox renderer's own label,
  // per family. A preview that fell back to the Player fails the ENGINE IDENTITY assertion instead of passing merely
  // because it made a sound.
  {
    akseq::ui::MainWindow parityWindow;
    parityWindow.setSuppressModals(true);
    const std::pair<const char*, const char*> parityCases[] = {
        {"ff4", "FF4SNES/01 The Prelude.spc"},
        {"ff5", "FF5SNES/101 Ahead on our Way.spc"},
        {"ff6", "FF6SNES/101a Opening Theme (part 1).spc"},
        {"ct", "CTSNES/101 Presentiment.spc"},
        {"rd", "RDSNES/01 Summer Day.spc"},
        {"sd2", "SD2SNES/01 Fear of the Heavens.spc"},
        {"sd3", "SD3SNES/101 Not Awaken.spc"},
        {"smrpg", "SMRPGSNES/116 Invincible Star.spc"},
        {"lufia1", "Lufia1SNES/01 Departure.spc"},
        {"lufia2", "Lufia2SNES/101 Time of Judgement.spc"},
    };
    std::vector<std::string> parityFixtures;
    for (const auto& [family, path] : parityCases) {
      if (std::filesystem::exists(path, ec)) {
        parityFixtures.push_back(path);
      } else {
        std::printf("  P %s SKIP: no fixture at %s\n", family, path);
      }
    }
    if (parityFixtures.empty()) {
      std::printf("  P SKIP: no SNES fixtures for the preview-parity section\n");
    } else {
      const std::vector<std::string> parityLines = parityWindow.snesPreviewParityForCheck(parityFixtures);
      for (const std::string& line : parityLines) {
        std::printf("  P %s\n", line.c_str());
        check(line.find(": PASS ") != std::string::npos, "P: preview == sequencer (" + line + ")");
      }
    }
  }

  // ---- [C] CONKER (2026-11-28): the card names the game's OWN aux unit and the per-voice FILTER ----------
  // The user's report: "Can you ensure the effect tabs for cutoff and resonance don't get missed?" Conker's
  // music drives a per-voice low-pass (CC33's value IS the resonance amount, CC34 the cutoff, CC35 the
  // smoothing) that the EAL preset sentence never described. This section opens the real cartridge and reads
  // the RENDERED card back: the reverb rows must name the game's own two AL_FX_CUSTOM buses, and the mode row
  // must carry the cutoff, the resonance and the smoothing. Before the fill that row said the SM64/Zelda64
  // preset sentence, which names a unit this music does not use.
  {
    const std::filesystem::path conkerRom = [&]() {
      const QByteArray root = qgetenv("AKSEQ_N64_DIR");
      if (root.isEmpty()) return std::filesystem::path();
      return std::filesystem::path(root.constData()) / "conkerN64" / "Conker's Bad Fur Day (USA).z64";
    }();
    if (!conkerRom.empty() && std::filesystem::exists(conkerRom, ec)) {
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      QString openError;
      // MEMBER 61 IS A MUSICAL SONG WITH FILTER AUTOMATION (Rock Solid); member 1 carries none, so the audio
      // handoff check below needs this one to be looking at a song whose filter actually moves.
      const bool opened = window.openN64FileForCheck(conkerRom, 61, &openError);
      check(opened, "C: the Conker cartridge opens and imports its first musical song",
            openError.toStdString());
      if (opened) {
        const QString info = window.songInfoForCheck();
        std::printf("  C: %s\n", info.toStdString().c_str());
        check(contains(info, "Conker AL aux buses"), "C: the card names the game's own two aux buses",
              info.toStdString());
        check(contains(info, "section(s)") && contains(info, "smp"),
              "C: the delay row carries the located bus lengths", info.toStdString());
        check(contains(info, "cutoff") && contains(info, "resonance"),
              "C: the mode row carries the filter's CUTOFF and RESONANCE", info.toStdString());
        check(contains(info, "smoothing"), "C: the mode row carries the filter's smoothing (CC35)",
              info.toStdString());
        // THE AUDIO HANDOFF, through the SHIPPED path (load -> Playback -> N64 renderer -> engine): the renderer's
        // own report names the filter moves it received and the engine created events for, so this check fails if
        // the shell ever stops handing the song's automation over. It is the wiring proof the audio test cannot
        // give, because that test builds the renderer config itself.
        // THE AUDIO HANDOFF through the SHIPPED path. `moves=` is what Playback holds and hands to the renderer
        // config, so a shell that stopped building the list fails here by name and number.
        const QString engineReport = window.n64EngineReportForCheck();
        const int movesAt = engineReport.indexOf(QStringLiteral("moves="));
        const QString movesText =
            movesAt >= 0 ? engineReport.mid(movesAt + 6, engineReport.indexOf(QLatin1Char(' '), movesAt) - movesAt - 6)
                         : QStringLiteral("?");
        const long long moves = movesText.toLongLong();
        std::printf("  C audio: the session handed %s filter move(s) to the N64 renderer\n", qPrintable(movesText));
        check(moves > 1000, "C audio: the loaded song's filter automation reaches the N64 renderer (" +
                                movesText.toStdString() + " moves)", engineReport.toStdString());
        // AND THE GAME'S OWN AUX BUS, through the same shipped path: the renderer's report names it only when the
        // shell handed the located parameter block over and the unit configured, so this fails if either stops.
        // THE SUCCESS LINE WAS RENAMED 2026-11-28 (9be061b1, the aux bus's second rewrite): the live text is
        // "N64 aux bus (the game's own AL_FX_CUSTOM network): ...". The refusal line still says "conker aux bus:
        // REFUSED". This assertion was left on the old prefix, so it failed for a report that names the very bus
        // it asks for; both prefixes are the report's own, not a weakened match.
        const QString auxBusLine = QStringLiteral("N64 aux bus (the game's own AL_FX_CUSTOM network):");
        const bool busReported = engineReport.contains(auxBusLine);
        std::printf("  C audio: %s\n",
                    busReported ? qPrintable(engineReport.mid(engineReport.indexOf(auxBusLine), 96))
                                : "(no aux-bus line)");
        check(busReported && !engineReport.contains(QStringLiteral("conker aux bus: REFUSED")),
              "C audio: the loaded session runs the game's OWN aux bus, not the preset unit",
              engineReport.toStdString());
        // AND THE SOUND-EFFECTS TAB'S OWN LIST, through the shipped session: the N64 enumeration dispatches on the
        // set's ABI, so a Conker cartridge must show the game's 1,762-record catalogue, not the MML families'.
        const int sfxRows = window.n64SfxRowCountForCheck();
        std::printf("  C sfx: the session enumerated %d sound-effect row(s)\n", sfxRows);
        check(sfxRows > 1000, "C sfx: the Conker cartridge's own sound-effect list is in the tab (" +
                                  std::to_string(sfxRows) + " rows)");
      }
    } else {
      std::printf("SKIP gate_song_info [C]: no Conker cartridge under AKSEQ_N64_DIR/conkerN64\n");
    }
  }

  // ---- [D] THE ECHO SECTION SHOWS THE OUTPUT DRIVER'S OWN HARDWARE DSP (2026-12-06) ---------------
  // The user's report: "in the song echo section, it's showing Final Fantasy VII echo presets, a byproduct
  // of past developments. This area should show the hardware capable DSP that its output driver supports."
  //
  // THE DEFECT. `SongPanel::applyEchoRows` shows the S-DSP register rows only when the LOADED DOCUMENT
  // carries an echo state (`facts_.loaded && effectIsSnes_ && facts_.snesEcho.present`), so an S-DSP output
  // driver whose song carries none fell through to the PlayStation branch: a card titled DSP ECHO whose
  // preset button read a PS1 reverb preset and opened FF7's preset list. A converted song on a Chrono
  // Trigger target is exactly that case (a Xenogears import carries no S-DSP echo state).
  //
  // FIXTURE-FREE: a New Song FF7 session has no echo state, which is the whole point. The card is read back
  // from its RENDERED line (`songInfoForCheck` = summary + "\n" + effectCardReport).
  {
    akseq::ui::MainWindow window;
    window.setSuppressModals(true);
    window.newSong(QStringLiteral("ff7"), 16);
    const std::string toCt = window.setOutputDriverForCheck(QStringLiteral("ct"));
    check(toCt == "ct", "D: the Chrono Trigger output driver is accepted", toCt);
    const QString ctInfo = window.songInfoForCheck();
    const QString ctCard = ctInfo.section(QLatin1Char('\n'), 1);
    std::printf("  D ct: %s\n", qPrintable(ctCard));
    check(contains(ctCard, "title='DSP ECHO'"), "D: a ct target's card is the S-DSP's echo card",
          ctCard.toStdString());
    check(contains(ctCard, "x 16 ms"), "D: the delay row is the S-DSP's own EDL register row",
          ctCard.toStdString());
    check(!contains(ctCard, "Configure..."),
          "D: the PlayStation preset button is not offered on an S-DSP target", ctCard.toStdString());
    for (const char* preset : {"Room", "Hall", "Studio", "Space Echo", "Half Echo"}) {
      check(!contains(ctCard, preset),
            std::string("D: no FF7/PlayStation reverb preset name (") + preset +
                ") reaches an S-DSP target",
            ctCard.toStdString());
    }
    // AND A PLAYSTATION TARGET STILL OFFERS ITS OWN PRESETS: the fix must not blank the PS1 card.
    const std::string toFf7 = window.setOutputDriverForCheck(QStringLiteral("ff7"));
    check(toFf7 == "ff7", "D: the FF7 output driver is accepted", toFf7);
    const QString ps1Info = window.songInfoForCheck();
    const QString ps1Card = ps1Info.section(QLatin1Char('\n'), 1);
    std::printf("  D ff7: %s\n", qPrintable(ps1Card));
    check(contains(ps1Card, "title='DSP REVERB'") && contains(ps1Card, "Configure..."),
          "D: a PlayStation target still offers its PS1 reverb presets", ps1Card.toStdString());
  }

  // ---- [E] A DRIVER CHANGE WHILE A SONG IS PLAYING MUST KEEP PLAYING THAT SONG (2026-12-06) ---------
  // The user's report: "if I change the musical output driver while a song is playing, it takes the sequence
  // from a previously loaded song".
  //
  // WHAT THIS MEASURES, and why three readbacks. After loading A, then B, playing B and changing the output
  // driver while it plays, three things could have taken A's sequence:
  //   * the PLAYER's prepared copy (`playingSequenceReportForCheck` prints the prepared and the model counts);
  //   * the NATIVE ENGINE's plan, when the target owns one (`sdspEngineReportForCheck` + planFromCarrier);
  //   * the SONG LIST PREVIEW, which `onDriverChange` restarts when `previewPlaying_` is still set
  //     (`channelMeterReport` names the preview mask beside the main mask).
  // A's and B's own counts are printed next to the after-change numbers, so the answer is a number and not
  // an inference. Fixture-gated on two CTSNES snapshots (clean SKIP without them).
  {
    const std::filesystem::path songA = "CTSNES/101 Presentiment.spc";
    const std::filesystem::path songB = "CTSNES/102 Chrono Trigger.spc";
    if (std::filesystem::exists(songA, ec) && std::filesystem::exists(songB, ec)) {
      // The report's `model ...` field, so two reports can be compared without re-deriving the counts.
      const auto modelCounts = [](const QString& report) {
        const int at = report.indexOf(QStringLiteral("model "));
        if (at < 0) return QString();
        const int end = report.indexOf(QStringLiteral(" | engineActive="), at);
        return end > at ? report.mid(at + 6, end - at - 6) : report.mid(at + 6);
      };
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      QString error;
      const bool openedA = window.openSong(QString::fromStdString(songA.string()), &error);
      check(openedA, "E: song A opens", error.toStdString());
      const QString aPlaying = window.playingSequenceReportForCheck();
      std::printf("  E A: %s\n", qPrintable(aPlaying));
      const bool openedB = openedA && window.openSong(QString::fromStdString(songB.string()), &error);
      check(openedB, "E: song B opens", error.toStdString());
      const QString bPlaying = window.playingSequenceReportForCheck();
      std::printf("  E B: %s\n", qPrintable(bPlaying));
      // THE SECTION MUST MEASURE SOMETHING: A and B are different documents.
      check(openedB && modelCounts(aPlaying) != modelCounts(bPlaying),
            "E: A and B are different documents (otherwise this section proves nothing)",
            (modelCounts(aPlaying) + QStringLiteral(" vs ") + modelCounts(bPlaying)).toStdString());
      window.startPlaybackForCheck();
      {
        std::string joined;
        for (const std::string& line : window.transportReport()) joined += (joined.empty() ? "" : " | ") + line;
        std::printf("  E transport before: %s\n", joined.c_str());
      }
      const std::string changed = window.changeDriverAfterLoadForCheck(QStringLiteral("ff6"));
      check(changed == "ff6", "E: the output driver changes while B is loaded", changed);
      const QString afterPlaying = window.playingSequenceReportForCheck();
      std::printf("  E after: %s\n", qPrintable(afterPlaying));
      std::printf("  E engine after: %s\n", qPrintable(window.sdspEngineReportForCheck(200).left(400)));
      std::printf("  E meters after: %s\n", window.channelMeterReport().c_str());
      {
        std::string joined;
        for (const std::string& line : window.transportReport()) joined += (joined.empty() ? "" : " | ") + line;
        std::printf("  E transport after: %s\n", joined.c_str());
      }
      // THE MODEL AFTER THE CHANGE IS STILL B's DOCUMENT, not A's.
      check(modelCounts(afterPlaying) == modelCounts(bPlaying),
            "E: the session model after the driver change is still song B's",
            (modelCounts(afterPlaying) + QStringLiteral(" vs B ") + modelCounts(bPlaying)).toStdString());
      check(modelCounts(afterPlaying) != modelCounts(aPlaying),
            "E: the session model after the driver change is NOT song A's",
            (modelCounts(afterPlaying) + QStringLiteral(" vs A ") + modelCounts(aPlaying)).toStdString());
    } else {
      std::printf("SKIP gate_song_info [E]: no CTSNES snapshots\n");
    }
  }

  // ---- [F] A DRIVER CHANGE MUST NOT ADOPT A PREVIOUS DOCUMENT'S SEQUENCE (2026-12-06) ----------------
  // The user's report: "if I change the musical output driver while a song is playing, it takes the sequence
  // from a previously loaded song".
  //
  // THE MECHANISM THIS PINS. `MainWindow::onDriverChange` calls `captureOrRestoreUnarrangedBase()` whenever
  // `hasSong() && targetAdaptationApplied_ && hasUnarrangedBase_ && !undo_.canUndo()`, and that function's
  // second call REPLACES `seq_` and `sessionHubScore_` with the stored base WITHOUT checking that the base
  // belongs to the document now on screen. Most load paths call `clearUnarrangedBase()` first; the N64
  // import, the MIDI import and New Song did not, so a base captured for song A survived into song B and a
  // driver change on B swapped A's model (and A's hub carrier) back in.
  //
  // THE SCENARIO. Song A is a GameCube song whose chords force a headless adaptation on a driver change
  // (that is what sets `targetAdaptationApplied_` and captures the base). Song B is a New Song, which is
  // fixture-free. The second driver change must leave B a New Song.
  {
    const std::filesystem::path shopPath = std::filesystem::path("gc") / "wiishop";
    if (std::filesystem::exists(shopPath, ec)) {
      const auto modelCounts = [](const QString& report) {
        const int at = report.indexOf(QStringLiteral("model "));
        if (at < 0) return QString();
        const int end = report.indexOf(QStringLiteral(" | engineActive="), at);
        return end > at ? report.mid(at + 6, end - at - 6) : report.mid(at + 6);
      };
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      QString error;
      const bool openedA = window.openGcFileForCheck(shopPath, 4, &error);
      check(openedA, "F: song A (a GameCube song) opens", error.toStdString());
      const QString aCounts = modelCounts(window.playingSequenceReportForCheck());
      std::printf("  F A: %s\n", qPrintable(aCounts));
      // THE ADAPTATION, through the shipped driver change (headless: `maybeOfferTargetAdaptation` applies it
      // when the target needs chord adaptation, which captures the unarranged base and sets the flag).
      const std::string adapted = window.changeDriverAfterLoadForCheck(QStringLiteral("ff7"));
      check(adapted == "ff7", "F: the first driver change is accepted", adapted);
      std::printf("  F A after adaptation: %s\n", qPrintable(window.playingSequenceReportForCheck()));
      // SONG B: a New Song. It must not inherit A's unarranged base.
      window.newSong(QStringLiteral("ff7"), 16);
      const QString bCounts = modelCounts(window.playingSequenceReportForCheck());
      std::printf("  F B (New Song): %s\n", qPrintable(bCounts));
      check(bCounts != aCounts, "F: the New Song is a different document from A",
            (bCounts + QStringLiteral(" vs A ") + aCounts).toStdString());
      const std::string changed = window.changeDriverAfterLoadForCheck(QStringLiteral("ct"));
      check(changed == "ct", "F: the second driver change is accepted", changed);
      const QString afterCounts = modelCounts(window.playingSequenceReportForCheck());
      std::printf("  F after the driver change on B: %s\n", qPrintable(afterCounts));
      std::printf("  F song info after: %s\n", qPrintable(window.songInfoForCheck().section(QLatin1Char('\n'), 0)));
      check(afterCounts == bCounts,
            "F: a driver change on song B leaves B's own sequence in place",
            (afterCounts + QStringLiteral(" vs B ") + bCounts).toStdString());
      check(afterCounts != aCounts,
            "F: a driver change on song B does NOT adopt song A's sequence",
            (afterCounts + QStringLiteral(" vs A ") + aCounts).toStdString());
      // AND THE PREVIOUS DOCUMENT'S TITLE DOES NOT SURVIVE THE NEW SONG (the same defect class: state from a
      // previously loaded song). Measured before the fix: the Song Info line read `title="SEQ_4"` on a New Song.
      const QString afterInfo = window.songInfoForCheck().section(QLatin1Char('\n'), 0);
      check(!contains(afterInfo, "title=\"SEQ_4\""),
            "F: a New Song does not keep the previously loaded song's title", afterInfo.toStdString());
    } else {
      std::printf("SKIP gate_song_info [F]: no gc/wiishop set\n");
    }
  }

  // ---- [G] LOADING A DS SONG AFTER A GAMECUBE SONG REPLACES THE SEQUENCE (2026-12-14) --------------------
  // The user's report: "I had twilight princess song loaded, then loaded a DS song and it imported the samples
  // but the sequence was still twilight princess."
  //
  // A GameCube document is hub-first: its load installs a hub carrier and GC native material. The DS `.mini2sf`
  // open goes through `openSong`'s NDS branch, which replaces `seq_` and the bank. This section measures all
  // three places a previous song could survive: the editing model, the Player's prepared copy, and the native
  // engine's plan source.
  {
    const std::filesystem::path gcPath =
        std::filesystem::path("scratch") / "tp-howl" / "Seqs" / "field_link_night.bms";
    const std::filesystem::path dsPath = std::filesystem::path("DS") / "FF4" / "107 Town Theme.mini2sf";
    if (std::filesystem::exists(gcPath, ec) && std::filesystem::exists(dsPath, ec)) {
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      QString error;
      const bool openedGc = window.openGcFileForCheck(gcPath, 0, &error);
      check(openedGc, "G: the GameCube fixture opens", error.toStdString());
      const QString gcPlaying = window.playingSequenceReportForCheck();
      const QString gcInfo = window.songInfoForCheck().section(QLatin1Char('\n'), 0);
      auto* roll = window.findChild<akseq::ui::PianoRollView*>();
      // `layoutNoteCount()` only rebuilds when the layout is EMPTY, so a previously built layout is
      // returned without re-reading the new sequence; force a paint first so this measures what the pane
      // would actually draw after a setSequence.
      const auto rollNotes = [roll]() {
        if (roll == nullptr) return std::size_t{0};
        (void)roll->grab();
        return roll->layoutNoteCount();
      };
      const auto sampleFrames = [](const QString& viewSummary) {
        const int at = viewSummary.indexOf(QStringLiteral("samples="));
        if (at < 0) return -1;
        const int end = viewSummary.indexOf(QLatin1Char(' '), at);
        return viewSummary.mid(at + 8, end > at ? end - at - 8 : -1).toInt();
      };
      const std::size_t gcRollNotes = rollNotes();
      std::printf("  G GC playing: %s\n", qPrintable(gcPlaying));
      std::printf("  G GC info: %s\n", qPrintable(gcInfo));
      std::printf("  G GC roll notes: %zu (roll=%d)\n", gcRollNotes, roll != nullptr ? 1 : 0);
      auto* panel = window.findChild<akseq::ui::InstrumentPanel*>();
      const auto panelReport = [panel]() {
        if (panel == nullptr) return QStringLiteral("(no instrument panel)");
        const auto& model = panel->model();
        const QString firstName = model.samples.empty()
                                      ? QStringLiteral("(none)")
                                      : QString::fromStdString(model.samples.front().name);
        return QStringLiteral("instruments=%1 samples=%2 first='%3' view=%4")
            .arg(panel->instrumentCount())
            .arg(panel->sampleCount())
            .arg(firstName, panel->sampleViewSummary());
      };
      std::printf("  G GC panel: %s\n", qPrintable(panelReport()));
      const QString gcSampleView = panel == nullptr ? QString() : panel->sampleViewSummary();
      const bool openedDs = openedGc && window.openSong(QString::fromStdString(dsPath.string()), &error);
      check(openedDs, "G: the DS fixture opens after the GameCube song", error.toStdString());
      const QString dsPlaying = window.playingSequenceReportForCheck();
      const QString dsInfo = window.songInfoForCheck().section(QLatin1Char('\n'), 0);
      const std::size_t dsRollNotes = rollNotes();
      std::printf("  G DS playing: %s\n", qPrintable(dsPlaying));
      std::printf("  G DS info: %s\n", qPrintable(dsInfo));
      std::printf("  G DS roll notes: %zu\n", dsRollNotes);
      std::printf("  G DS panel: %s\n", qPrintable(panelReport()));
      const QString dsSampleView = panel == nullptr ? QString() : panel->sampleViewSummary();
      if (panel != nullptr) {
        panel->selectSampleForCheck(0);
        std::printf("  G DS panel sample 0: %s\n", qPrintable(panelReport()));
      }
      check(sampleFrames(dsSampleView) > 0 && sampleFrames(dsSampleView) != sampleFrames(gcSampleView),
            "G: the Samples tab draws the DS sample, not the GameCube source PCM",
            (QStringLiteral("DS ") + dsSampleView + QStringLiteral(" vs GC ") + gcSampleView).toStdString());
      std::printf("  G DS hub report: %s\n", qPrintable(window.sessionHubReportForCheck().left(500)));
      std::printf("  G DS engine: %s\n", qPrintable(window.sdspEngineReportForCheck(200).left(500)));
      const auto counts = [](const QString& report, const QString& which) {
        const int at = report.indexOf(which);
        if (at < 0) return QString();
        const int end = report.indexOf(QStringLiteral(" | "), at);
        return end > at ? report.mid(at + which.size(), end - at - which.size()) : report.mid(at + which.size());
      };
      check(dsInfo.contains(QStringLiteral("driver=ff4ds")) &&
                !dsInfo.contains(QStringLiteral("driver=gc")),
            "G: the Song Info provenance moved to the DS source", dsInfo.toStdString());
      check(counts(dsPlaying, QStringLiteral("model ")) != counts(gcPlaying, QStringLiteral("model ")),
            "G: the editing model is the DS song, not the GameCube song",
            (counts(dsPlaying, QStringLiteral("model ")) + QStringLiteral(" vs GC ") +
             counts(gcPlaying, QStringLiteral("model ")))
                .toStdString());
      check(dsRollNotes != gcRollNotes && dsRollNotes > 0,
            "G: the piano roll shows the DS song's notes, not the GameCube song's",
            (std::to_string(dsRollNotes) + " vs GC " + std::to_string(gcRollNotes)));
      // AND WHILE THE GAMECUBE SONG IS PLAYING (the seamless reload path).
      if (openedDs) {
        QString error2;
        const bool reopenedGc = window.openGcFileForCheck(gcPath, 0, &error2);
        window.startPlaybackForCheck();
        const std::size_t gcRollNotes2 = rollNotes();
        const bool openedDsPlaying =
            reopenedGc && window.openSong(QString::fromStdString(dsPath.string()), &error2);
        check(openedDsPlaying, "G: the DS fixture opens while the GameCube song is playing", error2.toStdString());
        const std::size_t dsRollNotes2 = rollNotes();
        const QString dsInfo2 = window.songInfoForCheck().section(QLatin1Char('\n'), 0);
        std::printf("  G DS while playing roll notes: %zu (GC %zu)\n", dsRollNotes2, gcRollNotes2);
        std::printf("  G DS while playing info: %s\n", qPrintable(dsInfo2));
        check(dsRollNotes2 != gcRollNotes2 && dsRollNotes2 > 0,
              "G: loading DS while GameCube plays leaves the DS sequence in the views",
              (std::to_string(dsRollNotes2) + " vs GC " + std::to_string(gcRollNotes2)));
      }
    } else {
      std::printf("SKIP gate_song_info [G]: missing TP field_link_night or DS/FF4 fixture\n");
    }
  }

  // ---- [H] A NEW SONG MUST NOT ADAPT THE PREVIOUS DOCUMENT'S HUB INTO THE NEW BANK (2026-12-19) ---------
  // REPORT: "I loaded Gerudo Valley (Zelda 64), then a Xenogears PSF; the Xenogears samples changed but
  // the sequence was still Gerudo Valley." The bank label `adapted bank (xgpsx)` can only be written by the
  // adaptation path (applyAdaptedHubToSession), so that path had realised a previous document's hub into seq_.
  // In openSong the mapping/adaptation offer ran BEFORE refreshFromModel -> refreshSessionHubProjection, so it
  // analysed the PREVIOUS song's hub against the NEW driver and bank. A polyphonic predecessor makes the
  // defect deterministic and measurable: Wii Shop (12 tracks / 1,326 notes, chords) then Dazil.psf used to
  // leave 24 tracks / 1,326 notes -- the realised Wii Shop score -- under the `adapted bank (xgpsx)` name.
  {
    const std::filesystem::path dazil =
        std::filesystem::path("XGPSX") / "111 Dazil ~ City of Burning Sands.psf";
    const std::filesystem::path shopPath = std::filesystem::path("gc") / "wiishop";
    const std::filesystem::path gerudo =
        std::filesystem::path("Zelda64N64") / "68 Gerudo Valley.miniusf";
    const bool haveDazil = std::filesystem::exists(dazil, ec);
    if (haveDazil && std::filesystem::exists(shopPath, ec)) {
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      window.show();  // the offer only runs for a visible window, as it does in the app
      QApplication::processEvents();
      QString error;
      const bool shopOpened = window.openGcFileForCheck(shopPath, 4, &error);
      check(shopOpened, "H: the polyphonic Wii Shop song opens", error.toStdString());
      QApplication::processEvents();
      error.clear();
      const bool dazilOpened =
          shopOpened && window.openSong(QString::fromStdString(dazil.string()), &error);
      check(dazilOpened, "H: Dazil opens after the Wii Shop song", error.toStdString());
      const QString playing = window.playingSequenceReportForCheck();
      const QString info = window.songInfoForCheck().section(QLatin1Char('\n'), 0);
      const QString hub = window.sessionHubReportForCheck();
      std::printf("  H WiiShop->Dazil playing: %s\n", qPrintable(playing));
      std::printf("  H WiiShop->Dazil hub: %s\n", qPrintable(hub.left(220)));
      check(contains(playing, "model tracks=17 notes=2290"),
            "H: the model is the Xenogears PSF, not the previous song's adapted hub", playing.toStdString());
      check(contains(info, "driver=xgpsx") && contains(info, "currentDriver=xgpsx"),
            "H: the Xenogears source and target both stay in force", info.toStdString());
      check(contains(hub, "projected 17 track(s)") && contains(hub, "from 'xgpsx'"),
            "H: the session hub carrier is the Xenogears hub before the offer reads it", hub.left(220).toStdString());
    } else {
      std::printf("SKIP gate_song_info [H] (Wii Shop): missing gc/wiishop or Dazil fixture\n");
    }
    // The user's own order, with the GS/SNES predecessor that was actually loaded: Gerudo Valley (N64) ->
    // Dazil.psf must leave the Xenogears document (17 tracks / 2,290 notes), its hub from 'xgpsx'.
    if (haveDazil && std::filesystem::exists(gerudo, ec)) {
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      window.show();
      QApplication::processEvents();
      window.openN64Rom(gerudo);
      QApplication::processEvents();
      QString error;
      const bool dazilOpened = window.openSong(QString::fromStdString(dazil.string()), &error);
      check(dazilOpened, "H: Dazil opens after Gerudo Valley", error.toStdString());
      const QString playing = window.playingSequenceReportForCheck();
      const QString hub = window.sessionHubReportForCheck();
      std::printf("  H Gerudo->Dazil playing: %s\n", qPrintable(playing));
      check(contains(playing, "model tracks=17 notes=2290"),
            "H: the model is the Xenogears PSF, not Gerudo Valley", playing.toStdString());
      check(contains(hub, "projected 17 track(s)") && contains(hub, "from 'xgpsx'"),
            "H: the hub carrier after Gerudo is the Xenogears hub", hub.left(220).toStdString());
    } else {
      std::printf("SKIP gate_song_info [H] (Gerudo): missing Gerudo or Dazil fixture\n");
    }
  }

  // ---- [N1] FF1/2/3 -> FF7 ARRANGE: the FF7 voices come from the NES table, not the name scorer ---------
  // REPORT: "Final Fantasy 1 / 2 / 3 driver to FF7 conversion ... the wrong samples play (arrangements are
  // when you take the input of one game and adapt them to the other, the FF7 samples aren't playing when I
  // arrange)". Keeping the FF1 2A03 bank, moving the output driver to ff7 and accepting the generic mapping
  // modal used to suggest pulse_arp for pulse12, cnoise for pulse25, and nothing at all for transpose: the
  // name scorer had never been told the NES voice table. Arrange must take the per-voice FF7 defaults from
  // nes_mapping.h (moog / prophet / ...) with their transpose, and the track rows must name the mapped FF7
  // instrument, not the FF7 catalogue's word for the old NES program number (tamb for program 16).
  {
    const std::filesystem::path nesRom = "FF123NES/Final Fantasy (USA).nes";
    if (std::filesystem::exists(nesRom, ec)) {
      akseq::ui::MainWindow window;
      window.setSuppressModals(true);
      QString nesError;
      const bool nesOpened = window.openNesRomForCheck(nesRom, 0, &nesError, /*askAboutMapping=*/false);
      check(nesOpened, "N1: the FF1 Prelude opens through the NES import (the 2A03 bank kept)",
            nesError.toStdString());
      if (nesOpened) {
        struct NoteStep {
          int program;
          int key;
        };
        const auto collectNoteSteps = [](const akseq::codec::akao::Sequence& sequence) {
          std::vector<NoteStep> steps;
          for (const auto& track : sequence.tracks) {
            int program = -1;
            for (const auto& event : track.events) {
              if (event.opcode == 0xA1 && event.operandBytes >= 1) {
                program = static_cast<int>(event.raw[0]);
                continue;
              }
              if (event.category == akseq::codec::akao::Category::Note && event.key >= 0) {
                steps.push_back(NoteStep{program, static_cast<int>(event.key)});
              }
            }
          }
          return steps;
        };
        const std::vector<NoteStep> before = collectNoteSteps(window.exportSequence());
        check(window.nesDriverId() == "ff1", "N1: the loaded source driver is ff1", window.nesDriverId());
        check(!before.empty(), "N1: the FF1 source model has notes to transpose");
        const QString apuBeforeArrange = window.nesApuEngineReportForCheck();
        std::printf("  N1 engine before Arrange: %s\n", qPrintable(apuBeforeArrange));
        check(contains(apuBeforeArrange, "declared=\"NES 2A03 APU\"") &&
                  contains(apuBeforeArrange, "active=1"),
              "N1: the Replace import (NES bank kept) really does play on the 2A03 renderer");

        std::vector<std::string> arrangeReport;
        const bool arranged = window.applyArrangeForCheck(&arrangeReport);
        check(arranged, "N1: Arrange to Driver applies for ff1 -> ff7");
        std::printf("  N1 arrange report:\n");
        for (const std::string& line : arrangeReport) std::printf("    %s\n", line.c_str());

        bool prophetRow = false;
        bool moogRow = false;
        bool tambRow = false;
        for (const std::string& line : window.trackNameReport()) {
          std::printf("  N1 track row: %s\n", line.c_str());
          if (line.find("name=prophet") != std::string::npos) prophetRow = true;
          if (line.find("name=moog") != std::string::npos) moogRow = true;
          if (line.find("name=tamb") != std::string::npos) tambRow = true;
        }
        check(prophetRow && moogRow,
              "N1: the arranged rows name the FF7 instruments the FF7 defaults chose (prophet / moog)");
        check(!tambRow,
              "N1: no track row falls back to the FF7 catalogue's name for the old NES program number");
        const QString apuAfterArrange = window.nesApuEngineReportForCheck();
        std::printf("  N1 engine after Arrange: %s\n", qPrintable(apuAfterArrange));
        // THE SOUND THE USER HEARS. Until 2026-12-22 the arranged session still declared the NES source
        // family's own 2A03 renderer (`sessionPlaybackProfileFor`: an NES source has no writer of its own, so
        // its ff7 export target keeps the 2A03 engine), which synthesizes the ORIGINAL NES voices from the
        // plan while the mapped FF7 programme numbers in the bank are never what sounds: "it sounds like the
        // original samples are still being used". After Arrange the played bank is the TARGET's, so the
        // target's engine (the PS1 SPU Player for ff7) must be the one in force.
        check(contains(apuAfterArrange, "does not declare the NES APU engine"),
              "N1: after Arrange the NES 2A03 renderer is not declared - the FF7 target bank plays on the "
              "FF7 target's Player, not the synthesized NES voices");

        const std::vector<NoteStep> after = collectNoteSteps(window.exportSequence());
        bool sameCount = after.size() == before.size();
        bool shiftOk = sameCount;
        int shifted = 0;
        if (sameCount) {
          for (std::size_t i = 0; i < before.size(); ++i) {
            const bool pulse25 = before[i].program == 16 || before[i].program == 98;
            const int want = pulse25 ? (before[i].key >= 12 ? before[i].key - 12 : 0) : before[i].key;
            if (after[i].key != want) {
              shiftOk = false;
              break;
            }
            if (pulse25) ++shifted;
          }
        }
        check(shiftOk && shifted > 0,
              "N1: the default transpose moves the Pulse25 track (-12) and leaves Pulse12 at its pitch");
        std::printf("  N1 transposed Pulse25 notes: %d of %zu\n", shifted, before.size());
      }
      // THE OTHER ARRANGE ENTRY, and the one the 2026-12-22 report names: the NES mapper modal's own
      // "Arrange to Driver" answer at import time (AKSEQ_NES_MAP is that same answer without a click -
      // openNesSong's branches are the modal's Accepted result and this env). The mapped import writes the
      // FF7 program numbers into the sequence and loads the FF7 host bank, but it inherited the same
      // source-family 2A03 playback profile: the rendered sound was still the synthesized NES voices.
      qputenv("AKSEQ_NES_MAP", "1");
      {
        akseq::ui::MainWindow arrangedWindow;
        arrangedWindow.setSuppressModals(true);
        QString arrangedError;
        const bool arrangedOpened =
            arrangedWindow.openNesRomForCheck(nesRom, 0, &arrangedError, /*askAboutMapping=*/false);
        check(arrangedOpened, "N1: the mapped import (NES mapper answered Arrange to Driver) opens",
              arrangedError.toStdString());
        if (arrangedOpened) {
          bool prophetRow = false;
          bool moogRow = false;
          for (const std::string& line : arrangedWindow.trackNameReport()) {
            std::printf("  N1 mapped import row: %s\n", line.c_str());
            if (line.find("name=prophet") != std::string::npos) prophetRow = true;
            if (line.find("name=moog") != std::string::npos) moogRow = true;
          }
          check(prophetRow && moogRow,
                "N1: the import-time Arrange maps pulse25 to prophet and pulse12 to moog");
          const QString apuAfterImportArrange = arrangedWindow.nesApuEngineReportForCheck();
          std::printf("  N1 engine after import-time Arrange: %s\n", qPrintable(apuAfterImportArrange));
          check(contains(apuAfterImportArrange, "does not declare the NES APU engine"),
                "N1: the import-time Arrange plays the FF7 target bank on the target's engine, not the "
                "synthesized NES APU renderer");
        }
      }
      qunsetenv("AKSEQ_NES_MAP");
    } else {
      std::printf("  N1 NES ARRANGE SKIP: no FF1 fixture at %s\n", nesRom.string().c_str());
    }
  }

  std::printf("\n");
  if (g_failures == 0) {
    std::printf("gate_song_info: PASS (%d checks)\n", g_checks);
    return 0;
  }
  std::printf("gate_song_info: FAIL (%d of %d checks failed)\n", g_failures, g_checks);
  return 1;
}
