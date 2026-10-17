// The Qt 6 desktop shell — thin entry point (docs/17-qt-migration-plan.md).
//
// This file is deliberately small. Everything it used to do — opening the window, laying out the
// regions, loading a song — now belongs to MainWindow in shell.cpp, which is the point of the
// migration: the Win32 version had all of this in a 9,883-line main.cpp.

#include "shell.h"
#include "akseq/config/settings.h"
#include "akseq/loc/loc.h"
#include "mcp/akseq_debug_seams.h"
#include "mcp/akseq_mcp.h"
#include "theme.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QStatusBar>
#include <QTimer>

#include <cstdio>
#include "akseq/version.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  // THE APPLICATION IS 8CETRA. "We called this Cetra, why is it called Akao sequencer?" — AKAO is the FORMAT the
  // songs are in; the program is 8Cetra. The window title in `ui/shell.cpp` says the same name, which is why
  // both carry this comment: two strings, one product name.
  //
  // THE 8 IS AN OCTAVE MARK, not a version number or a count — hence `8Cetra` and not `Cetra 8`. It is a
  // musical pun and the user's own choice of spelling, so it is written exactly as they gave it.
  QApplication::setApplicationName(QStringLiteral("8Cetra"));
  QApplication::setOrganizationName(QStringLiteral("8Cetra"));
  QApplication::setApplicationVersion(QString::fromUtf8(akseq::version::kDisplayString));

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral("8Cetra — Akao Sequencer"));
  parser.addHelpOption();
  parser.addVersionOption();
  QCommandLineOption folderOption(QStringLiteral("folder"),
                                  QStringLiteral("Folder of .minipsf songs to list."),
                                  QStringLiteral("path"));
  parser.addOption(folderOption);
  // THE FF4 SIDE, on the command line. Without these the SNES import could only be reached by two file
  // dialogs and a modal that exec()s, so no script could exercise the application path at all - and the
  // two real defects of the previous round lived in exactly that unexercised seam. `--snes-song` implies
  // accepting the scorer's suggestions rather than opening the modal, because a script cannot click one.
  QCommandLineOption romOption(QStringLiteral("rom"),
                               QStringLiteral("Open a Final Fantasy IV / FF2us ROM and list its songs."),
                               QStringLiteral("path"));
  parser.addOption(romOption);
  QCommandLineOption snesSongOption(QStringLiteral("snes-song"),
                                    QStringLiteral("Import ROM song N (0-based), auto-mapping the "
                                                   "instruments with the name scorer."),
                                    QStringLiteral("N"));
  parser.addOption(snesSongOption);

  // ---- FF5 SNAPSHOTS GET THE SAME HEADLESS ENTRY POINT AS THE ROMS ---------------------------------
  //
  // The FF4/FF5 import is reachable only through a file dialog and the Open modal, neither of which a
  // script can drive — and the two real defects of the round before last lived in exactly that
  // unexercised seam (see the comment above `romOption`). A `.spc` is ONE song with no index to choose,
  // so this is a single flag and it calls the SAME `openSpc` a user's clicks call.
  QCommandLineOption spcOption(QStringLiteral("spc"),
                               QStringLiteral("Open an FF5 .spc snapshot (or refuse it, saying why)."),
                               QStringLiteral("path"));
  parser.addOption(spcOption);
  QCommandLineOption replaceBankOption(
      QStringLiteral("replace-bank"),
      QStringLiteral("With --snes-song, import through the FF4 sample bank instead of the FF7 one "
                     "(the modal's Replace Soundbank button)."));
  parser.addOption(replaceBankOption);
  // THE NES SIDE OF THE SAME SEAM (docs/40): the FF1/2/3 import is otherwise reachable only through
  // the file dialog, which is exactly the untested seam the SNES flags above exist to close.
  QCommandLineOption nesRomOption(
      QStringLiteral("nes-rom"),
      QStringLiteral("Open a Final Fantasy 1/2/3 (NES) ROM, identify it and import a song."),
      QStringLiteral("path"));
  parser.addOption(nesRomOption);
  QCommandLineOption nesSongOption(QStringLiteral("nes-song"),
                                   QStringLiteral("With --nes-rom, import song N (0-based)."),
                                   QStringLiteral("N"));
  parser.addOption(nesSongOption);
  // EXPORT THE PSF WITHOUT A DIALOG. The export was reachable only through the Export dialog's PSF
  // tab, so no script could check what the file it writes actually CONTAINS - which is exactly where
  // the two reported defects lived ("the PSF export still exports the FF7 samples even though we've
  // replaced the bank", "the reverb doesn't sound like it's on"). This drives the same body the button
  // drives: the same host resolution, the same sequence patch and the same bank rewrite.
  QCommandLineOption exportPsfOption(
      QStringLiteral("export-psf"),
      QStringLiteral("Export the loaded song as a PSF to this path, print what went into it, then exit."),
      QStringLiteral("path"));
  parser.addOption(exportPsfOption);
  // THE BUTTON'S OWN PATH, WITH THE SAVE PICKER ANSWERED. `--export-psf` drives the headless entry point;
  // the dialog path used to be a DIFFERENT body and kept a defect the headless one did not have ("the
  // sequence at 0x0 is not inside the song's own overlay"), which is why this exists: the check has to
  // take the path the user takes.
  QCommandLineOption exportPsfDialogOption(
      QStringLiteral("export-psf-dialog"),
      QStringLiteral("Export through the Export dialog's PSF entry (the save picker is answered with "
                     "this path), print what went into it, then exit."),
      QStringLiteral("path"));
  parser.addOption(exportPsfDialogOption);
  // WHAT THE IMPORT ACTUALLY PRODUCED, as data rather than as a picture. The comparison the NES work
  // is judged by is a REGISTER-CALL comparison: the driver's calls on the hardware (captured from
  // Mesen's APU writes) against the events this importer made of them. A CSV of every landed event is
  // the app's side of that, and unlike the MML pane it is machine-readable.
  QCommandLineOption nesNotesOption(
      QStringLiteral("nes-notes"),
      QStringLiteral("Write every landed event of a loaded NES song to this path as CSV, then exit."),
      QStringLiteral("path"));
  parser.addOption(nesNotesOption);
  // THE DEBUG SEAM'S DOOR (docs/47). A loopback MCP server an LLM or a script drives, so a playback defect
  // can be answered from tool calls instead of guessed at. INERT unless this is given or AKSEQ_MCP_PORT is
  // set: no socket, no thread, no cost — which is why it can be off by default in a shipped product.
  //
  // `0` means the same as absent, deliberately, so a script can pass a port variable that may be empty
  // without accidentally enabling the server on a well-known port.
  QCommandLineOption mcpPortOption(
      QStringLiteral("mcp-port"),
      QStringLiteral("Serve the akseq-mcp debug seam on 127.0.0.1:<port> (0 or absent = off, or set "
                     "AKSEQ_MCP_PORT). See docs/47-mcp-and-debugging.md."),
      QStringLiteral("port"));
  parser.addOption(mcpPortOption);
  // THE BANK MUST SURVIVE AN EDIT. A reverb-preset change in the Song Info tab rebuilds the Player, and
  // the reported defect was that the imported FF4 bank disappeared when it did. This drives the real
  // handler and prints the bank before and after, so the claim is measured rather than assumed.
  QCommandLineOption reverbBankOption(
      QStringLiteral("selftest-reverb-bank"),
      QStringLiteral("With --snes-song --replace-bank, change the reverb preset and check the replaced "
                     "bank is still in use, then exit."));
  parser.addOption(reverbBankOption);
  // THE MAPPING MODAL MUST BE ASKED FOR EVERY FF4 IMPORT. This drives two imports through the USER path
  // (the headless import entry clears the latch itself, so it cannot see the defect) and reports how many
  // times the mapping step asked.
  QCommandLineOption snesModalOption(
      QStringLiteral("selftest-snes-modal"),
      QStringLiteral("With --rom, import two songs and check the mapping modal is asked for each, then "
                     "exit."));
  parser.addOption(snesModalOption);
  // EVERY DIVIDER MOVES AND EVERY DIVIDER IS REMEMBERED. The user asked whether the track list's divider can
  // be moved and kept persistent, and for all of them to persist. Each handle is driven with
  // `QSplitter::moveSplitter` and both positions are taken through the record-then-apply path a drag and a
  // restart use, because the drag handler only records while a mouse button is held.
  QCommandLineOption dividersOption(
      QStringLiteral("selftest-dividers"),
      QStringLiteral("Check every divider handle moves and both positions persist, then exit."));
  parser.addOption(dividersOption);
  // THE NES IMPORT'S OWN CROSS-ENGINE CHECK. The user's report is about the ORDER — a song was already
  // loaded when the NES ROM was imported — so this loads another driver's song first and then re-imports
  // the NES song through the same entry point the FC/NES picker uses, and compares the track rows against
  // the bank in use. A single fresh import cannot reproduce it.
  QCommandLineOption nesImportOption(
      QStringLiteral("selftest-nes-import"),
      QStringLiteral("With --nes-rom, load another driver's song, re-import the NES song, check the track "
                     "rows name the NES bank, then exit."));
  parser.addOption(nesImportOption);
  QCommandLineOption playOption(QStringLiteral("play"),
                                QStringLiteral("Start playback immediately (for a headless check)."));
  parser.addOption(playOption);
  QCommandLineOption reportOption(QStringLiteral("report"),
                                  QStringLiteral("Print frame time and transport state every 2 s."));
  parser.addOption(reportOption);
  QCommandLineOption editTestOption(QStringLiteral("selftest-edit"),
                                    QStringLiteral("Exercise delete/undo/redo/transpose, then exit."));
  parser.addOption(editTestOption);
  QCommandLineOption uiTestOption(
      QStringLiteral("selftest-ui"),
      QStringLiteral("Check what stays visible across rail tabs, then exit."));
  parser.addOption(uiTestOption);
  // The UI language. L-2 requires the locale to be selectable and persistent; this is the selectable
  // half, and without it a Japanese build cannot be exercised at all.
  QCommandLineOption localeOption(QStringLiteral("locale"),
                                  QStringLiteral("UI language: en or ja."),
                                  QStringLiteral("code"));
  parser.addOption(localeOption);
  // Print the text of the fixed UI strings. THE POINT IS THE ABSENCE OF RAW KEYS: a call that resolves
  // through the wrong function (or a missing catalog entry) shows the key itself, so this report is how
  // "the UI is localized" becomes checkable rather than assumed.
  // ⚠ THE LANGUAGE ARGUMENT IS NOT READ HERE, AND THIS FLAG USED TO LOOK LIKE IT TOOK ONE.
  //
  // The verification bar says "`--ui-strings` resolves in both `en` and `ja`", and an earlier round checked
  // it as `--ui-strings en` / `--ui-strings ja`. `QCommandLineOption("ui-strings", "...")` with no value
  // name takes NO argument, so `en` and `ja` were POSITIONAL arguments that nothing ever read -- and the
  // two runs produced BYTE-IDENTICAL output. The check passed while exercising the English table twice.
  //
  // The real switch is `--locale en|ja`, which must come with it: `--locale ja --ui-strings`. MEASURED, the
  // two runs differ on 104 lines, so the Japanese table is real and reachable. The help text now says so,
  // and a stray argument is REPORTED rather than silently dropped, because a check that cannot fail is
  // worse than no check at all -- it is a green light wired to nothing.
  QCommandLineOption stringsOption(
      QStringLiteral("ui-strings"),
      QStringLiteral("Print resolved UI strings, then exit. Takes NO argument: to choose the language, pass "
                     "--locale en|ja as well."));
  parser.addOption(stringsOption);
  // Drives the transport and asserts each action. Added because the transport was reported broken — "stop
  // replays the song, pause doesn't work" — and both were true while every existing check passed.
  QCommandLineOption transportOption(
      QStringLiteral("selftest-transport"),
      QStringLiteral("Drive play/pause/stop and assert what each must do, then exit."));
  parser.addOption(transportOption);
  QCommandLineOption mmlClickOption(
      QStringLiteral("mml-click"),
      QStringLiteral("Check the MML pane's click-to-tick mapping, then exit."));
  parser.addOption(mmlClickOption);
  QCommandLineOption spanOption(
      QStringLiteral("mml-spans"),
      QStringLiteral("Print the MML span histogram, then exit."));
  parser.addOption(spanOption);
  // The app screenshots ITSELF and exits.
  //
  // WHY IN-APP RATHER THAN A SCRIPT. Every earlier attempt to capture the window used a helper: spawn the
  // GUI, enumerate windows, PrintWindow, kill. That needs an external script file — which on this machine
  // trips the PowerShell execution-policy prompt — and it can leave the GUI running if anything throws.
  // Here `QWidget::grab()` renders the widget tree directly, so there is no window enumeration, no P/Invoke,
  // no helper file, and the process is guaranteed to exit because it is the same timer that saves.
  QCommandLineOption shotOption(QStringLiteral("screenshot"),
                                QStringLiteral("Save a PNG of the window, then exit."),
                                QStringLiteral("path"));
  parser.addOption(shotOption);
  QCommandLineOption shotDelayOption(
      QStringLiteral("shot-delay"),
      QStringLiteral("Milliseconds to wait before the screenshot (default 1500)."),
      QStringLiteral("ms"));
  parser.addOption(shotDelayOption);
  // Photograph a DIALOG. The modal dialogs are only reachable through menus, so before this the Open,
  // Tempo and Meter modals could not be looked at at all - and "verify visual work by looking at it" is a
  // project rule (AGENTS.md 4). Names the dialog, saves `<dir>\<name>.png`, then exits.
  QCommandLineOption shotDialogOption(QStringLiteral("shot-dialog"),
                                      QStringLiteral("Show the named dialog, save its PNG, then exit.")
                                          + QStringLiteral(" One of: open, songlist, tempo, meter, reverb, map."),
                                      QStringLiteral("name"));
  parser.addOption(shotDialogOption);
  parser.addOption(QCommandLineOption(
      QStringLiteral("shot-dialog-dir"), QStringLiteral("Directory for --shot-dialog."),
      QStringLiteral("dir")));
  // The window size, for checks that depend on available room — see the comment at the `resize` below.
  parser.addOption(QCommandLineOption(QStringLiteral("width"),
                                      QStringLiteral("Resize the window to this width before measuring."),
                                      QStringLiteral("px")));
  parser.addOption(QCommandLineOption(QStringLiteral("height"),
                                      QStringLiteral("Resize the window to this height before measuring."),
                                      QStringLiteral("px")));
  QCommandLineOption trackOption(QStringLiteral("track"),
                                 QStringLiteral("Select a 1-based track, for a headless check."),
                                 QStringLiteral("n"));
  parser.addOption(trackOption);
  QCommandLineOption railOption(QStringLiteral("rail"),
                                QStringLiteral("Select a 1-based rail tab (1 Songs, 2 Instruments, "
                                               "3 Sequencer, 4 MML, 5 Samples)."),
                                QStringLiteral("n"));
  parser.addOption(railOption);
  QCommandLineOption rackTabOption(
      QStringLiteral("rack-tab"),
      QStringLiteral("Select a 0-based effect rack tab (0 Main, 1..N inserted effects)."),
      QStringLiteral("n"));
  parser.addOption(rackTabOption);
  QCommandLineOption zoomOption(QStringLiteral("zoom"),
                                QStringLiteral("Zoom the shared axis by this factor, for a headless check."),
                                QStringLiteral("factor"));
  parser.addOption(zoomOption);
  QCommandLineOption scrollOption(QStringLiteral("scroll"),
                                  QStringLiteral("Scroll the timeline to this x, for a headless check."),
                                  QStringLiteral("x"));
  parser.addOption(scrollOption);
  QCommandLineOption newSongOption(
      QStringLiteral("new-song"),
      QStringLiteral("Create a new song: <driver>:<tracks>, e.g. ff7:16. For a headless check."),
      QStringLiteral("spec"));
  parser.addOption(newSongOption);
  // WHICH DRIVER THE SESSION IS IN, WITHOUT THE MODAL. The Song Info pane's "Current Driver System" change
  // is otherwise reachable only by clicking through a dialog, so "do the mapping modal's OUTPUT suggestions
  // follow the currently opened output driver" could not be measured at all -- the user's own report. This
  // runs the SAME write the accepted dialog runs (`MainWindow::setOutputDriverForCheck` -> `onDriverChange`),
  // and it is applied BEFORE any song is opened so the catalogue the import resolves is the one in force.
  QCommandLineOption outputDriverOption(
      QStringLiteral("output-driver"),
      QStringLiteral("Put this driver in force for the run (e.g. ff5), as the Song Info pane's change does."),
      QStringLiteral("id"));
  parser.addOption(outputDriverOption);
  // Exit by itself after N milliseconds.
  //
  // THIS EXISTS BECAUSE ITS ABSENCE MADE EVERY SMOKE TEST HANG. `--rail`, `--track` and `--report` only
  // configure a GUI; the app then runs until someone closes the window, so any command that launched it
  // could never return and looked like a stuck background job. A check that needs the app to run must be
  // able to say when it is done.
  QCommandLineOption exitAfterOption(
      QStringLiteral("exit-after"),
      QStringLiteral("Quit after this many milliseconds (for a smoke test)."),
      QStringLiteral("ms"));
  parser.addOption(exitAfterOption);
  QCommandLineOption restoreOption(
      QStringLiteral("restore-session"),
      QStringLiteral("Restore previous session after hot-reload restart."));
  parser.addOption(restoreOption);
  // Open the Nth song in the folder partway through the run, as if it had been clicked in the sidebar.
  QCommandLineOption songSwitchOption(QStringLiteral("song"),
                                      QStringLiteral("Open the Nth song in the folder at 900ms (for checks)."),
                                      QStringLiteral("n"));
  parser.addOption(songSwitchOption);
  QCommandLineOption debugVelocityOption(
      QStringLiteral("debug-keyboard-velocity"),
      QStringLiteral("Show visual velocity meter on the instrument/sample keyboard (for debugging)."));
  parser.addOption(debugVelocityOption);
  parser.addPositionalArgument(QStringLiteral("song"), QStringLiteral("A .minipsf file to open."));
  parser.process(app);

  // ⚠ THE LOCALE IS SET BEFORE THE WINDOW IS CONSTRUCTED — which is what the comment below always CLAIMED and
  // what the code did not do: `MainWindow window;` came first, so every label had already been resolved in the
  // default language by the time `--locale` was read. That is why `--locale ja --report` printed English field
  // labels, and it is the same ordering mistake a persisted language setting would have hidden: the flag looked
  // like it worked while the window ignored it.
  if (parser.isSet(localeOption)) {
    const QString code = parser.value(localeOption).trimmed().toLower();
    akseq::loc::setLocale(code.startsWith(QStringLiteral("ja")) ? akseq::loc::Locale::Japanese
                                                               : akseq::loc::Locale::English);
  }

  akseq::ui::MainWindow window;

  if (parser.isSet(debugVelocityOption)) {
    window.setShowKeyboardVelocityMeter(true);
  }

  // A persisted choice is honoured when no flag overrides it. It is read AFTER the flag and BEFORE the window
  // for the same ordering reason; without a settings file this is a no-op, which is the normal first run.
  if (!parser.isSet(localeOption)) {
    for (const std::filesystem::path& candidate : akseq::ui::settingsCandidatesForStartup()) {
      std::error_code ec;
      if (!std::filesystem::exists(candidate, ec)) continue;
      auto loaded = akseq::config::loadSettings(candidate);
      if (!loaded.ok()) continue;
      if (loaded.value.locale == "ja") akseq::loc::setLocale(akseq::loc::Locale::Japanese);
      break;
    }
  }

  if (parser.isSet(folderOption)) {
    window.setSongFolder(parser.value(folderOption).toStdString());
  }

  // THE SESSION'S DRIVER, BEFORE ANY SONG. Printed because the measurement this exists for is "which catalogue
  // did the mapping modal resolve", and a run that silently ignored the flag would otherwise look identical
  // to one that honoured it. An unknown or non-`Current` id is refused here rather than half-applied.
  if (parser.isSet(outputDriverOption)) {
    const QString wanted = parser.value(outputDriverOption).trimmed();
    const std::string inForce = window.setOutputDriverForCheck(wanted);
    if (inForce.empty() || inForce != wanted.toStdString()) {
      std::fprintf(stderr, "--output-driver: '%s' is not a driver this build can run\n",
                   wanted.toUtf8().constData());
      return 1;
    }
    std::printf("output-driver: %s in force\n", inForce.c_str());
  }

  // THE SONG-LIST MODAL IS SUPPRESSED FOR EVERY CHECK RUN — and the decision is made BEFORE any load,
  // not after: `--rom` opens a ROM (and would open the picker over it) further down, so the flag has to
  // already be set there or a headless run blocks on a modal no one will ever click. Any of the
  // exit-driven flags is a run some script or verification is waiting on. An interactive launch — the
  // user typing the exe or a song path — gets the modal, which is the point of the change: a loaded
  // minipsf opens the picker, with the loaded song already the selected row.
  const bool checkRun = parser.isSet(QStringLiteral("exit-after")) ||
                        parser.isSet(QStringLiteral("screenshot")) ||
                        parser.isSet(QStringLiteral("shot-dialog")) ||
                        parser.isSet(QStringLiteral("report")) ||
                        parser.isSet(QStringLiteral("selftest-ui")) ||
                        parser.isSet(QStringLiteral("selftest-transport")) ||
                        parser.isSet(QStringLiteral("selftest-edit")) ||
                        parser.isSet(QStringLiteral("mml-click")) ||
                        parser.isSet(QStringLiteral("mml-spans")) ||
                        parser.isSet(QStringLiteral("selftest-reverb-bank")) ||
                        parser.isSet(QStringLiteral("selftest-snes-modal")) ||
                        parser.isSet(QStringLiteral("selftest-dividers")) ||
                        parser.isSet(QStringLiteral("selftest-nes-import")) ||
                        parser.isSet(QStringLiteral("export-psf")) ||
                        parser.isSet(QStringLiteral("export-psf-dialog")) ||
                        parser.isSet(QStringLiteral("ui-strings")) ||
                        parser.isSet(mcpPortOption) ||
                        parser.isSet(nesRomOption);
  window.setSuppressModals(checkRun);

  if (parser.isSet(nesRomOption)) {
    // The NES path is drivable end to end: identify the image, import the song, hand it to the
    // player through the synthesized bank. A failure is a non-zero exit with the decoder's own
    // sentence, which is what makes this a check rather than a demonstration.
    const int index = parser.isSet(nesSongOption) ? parser.value(nesSongOption).toInt() : 0;
    QString nesError;
    if (!window.openNesRomForCheck(parser.value(nesRomOption).toStdString(), index, &nesError)) {
      std::fprintf(stderr, "--nes-rom: %s\n", nesError.toUtf8().constData());
      return 1;
    }
    // The song's own name comes from the ROM-order table (docs/41): the image stores no titles, so
    // printing it here is what proves the naming path runs in the application, not just in a test.
    const std::string nesTitle = window.nesSongTitle(index);
    std::printf("nes-rom: %s -> driver %s, song %d of %d%s%s%s\n",
                parser.value(nesRomOption).toUtf8().constData(), window.nesDriverId().c_str(), index,
                window.nesSongCount(), nesTitle.empty() ? "" : " \"",
                nesTitle.empty() ? "" : nesTitle.c_str(), nesTitle.empty() ? "" : "\"");
    // PER-TRACK NOTE COUNTS, because they are UNIT-FREE. FF2's tick law is tempo-driven
    // (`NesTickLaw::TempoBpm`), so its tick totals cannot be compared with a frame-based reference
    // walk — but a note count can, and a missing/extra pass shows up as a count difference. This is
    // the measurement the FF2 Battle 2 desync needs: the independent walk of the same ROM bank gives
    // song 18 = 422/366/328 and song 19 = 506/776/646 notes for its three channels.
    {
      const auto& sequence = window.nesSequence();
      std::printf("  tracks (notes/ties/rests/endTick):");
      for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
        std::size_t notes = 0;
        std::size_t ties = 0;
        std::size_t rests = 0;
        for (const auto& event : sequence.tracks[t].events) {
          if (event.category == akseq::codec::akao::Category::Note) ++notes;
          if (event.category == akseq::codec::akao::Category::Tie) ++ties;
          if (event.category == akseq::codec::akao::Category::Rest) ++rests;
        }
        // RESTS MATTER HERE: the decoder's `Ff2Track::notes` records every walked note event, and a
        // comparison against notes-alone would look like a 60% loss that is really a category
        // difference — the mistake this session has already made twice.
        std::printf(" %zu:%zu/%zu/%zu/%d", t, notes, ties, rests, sequence.tracks[t].endTick);
      }
      std::printf("\n");
    }
  }

  if (parser.isSet(romOption)) {
    QString romError;
    if (!window.openSnesRomForCheck(parser.value(romOption).toStdString(), &romError)) {
      std::fprintf(stderr, "--rom: %s\n", romError.toUtf8().constData());
      return 1;
    }
    std::printf("rom: %s (%zu song(s))\n", parser.value(romOption).toUtf8().constData(),
                window.snesSongCount());
    if (parser.isSet(snesSongOption)) {
      const int index = parser.value(snesSongOption).toInt();
      QString songError;
      if (!window.openSnesSongForCheck(index, /*autoMap=*/true, &songError,
                                       parser.isSet(replaceBankOption))) {
        std::fprintf(stderr, "--snes-song %d: %s\n", index, songError.toUtf8().constData());
        return 1;
      }
      std::printf("snes-song: %d imported\n", index);
      // Printed so a script can read the mapping the scorer chose rather than infer it from an image.
      for (const std::string& line : window.snesImportReport()) std::printf("%s\n", line.c_str());
      std::fflush(stdout);
    }
  }

  if (parser.isSet(spcOption)) {
    QString spcError;
    if (!window.openSpc(parser.value(spcOption).toStdString(), &spcError, /*label=*/QString(),
                        /*replaceBank=*/parser.isSet(replaceBankOption))) {
      // THE SHELL'S OWN SENTENCE, so a refusal a script reads is the refusal a user sees.
      std::fprintf(stderr, "--spc: %s\n", spcError.toUtf8().constData());
      return 1;
    }
    // Printed so a script can read what was LOADED rather than infer it from the absence of an error:
    // the title, the tick length and a per-track note/tie/rest split. The split matters because the
    // decoder records every walked note event, so comparing against notes alone looks like a large
    // loss that is really a category difference — a mistake this session has already made twice.
    std::printf("spc: %s\n", parser.value(spcOption).toUtf8().constData());
    // Printed so a script can read what was LOADED rather than infer it from the absence of an error.
    for (const std::string& line : window.spcImportReport()) std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  }

  const QStringList args = parser.positionalArguments();
  if (!args.isEmpty()) {
    QString error;
    if (!window.openSong(args.first(), &error)) {
      // THE CATALOG'S OWN SENTENCES, not literals beside them. `status.load.failed` and `status.nosong` both
      // already existed and were reached by nothing on this path — the shell wrote the same two sentences as
      // English literals here (docs/21). The locale is already resolved by this point (see `--locale` above),
      // which is what makes these two readable in Japanese.
      window.statusBar()->showMessage(QString::fromStdString(
          akseq::loc::tr("status.load.failed", {{"detail", error.toStdString()}})));
    }
  } else if (!parser.isSet(nesRomOption) && window.restoreRestartSession()) {
    // Restored previous session state after soft restart
  } else {
    window.statusBar()->showMessage(QString::fromStdString(akseq::loc::tr("status.nosong")));
  }

  // A command-line song load opens the picker once the window has painted — deferred so the dialog shows
  // OVER the shell rather than before it exists, and skipped for the check runs above.
  if (!args.isEmpty() && !checkRun) {
    QTimer::singleShot(200, &window,
                       [&window]() { window.showSongListDialog(akseq::ui::SongListDialog::Mode::Folder); });
  }

  // AN EXPLICIT WINDOW WIDTH, for checks that depend on how much room there is.
  //
  // The meter pane chooses one row of 24 or two rows of 12 from the width available — the user asked for
  // exactly that ("smaller windows can have the 12x2, longer widths can have 24x1"). A headless check that can
  // only ever run at the default size cannot test the wide case at all, which is how a layout that never
  // produced a single row went unnoticed. This makes the width a parameter.
  //
  // BEFORE `show()`, deliberately: `show()` on a window whose geometry has not been placed yet re-applies the
  // size hint, so a resize that happens after it is silently undone and every width measures identically.
  if (parser.isSet(QStringLiteral("width")) || parser.isSet(QStringLiteral("height"))) {
    const int w = parser.value(QStringLiteral("width")).toInt();
    const int h = parser.value(QStringLiteral("height")).toInt();
    window.resize(w > 0 ? w : window.width(), h > 0 ? h : window.height());
  }

  window.show();

  if (parser.isSet(QStringLiteral("width")) || parser.isSet(QStringLiteral("height"))) {
    const int w = parser.value(QStringLiteral("width")).toInt();
    const int h = parser.value(QStringLiteral("height")).toInt();
    window.resize(w > 0 ? w : window.width(), h > 0 ? h : window.height());
  }

  // A smoke test that launches the GUI must be able to end it. Without this the app runs until the window
  // is closed, which is correct for a user and fatal for a script.
  // WHERE EVERY EXIT LANDS. `app.exit()` never runs `closeEvent`, so a run using any of the check flags quit
  // straight past the settings write — which is how a `--screenshot` run came to leave no settings file while an
  // identical run without it did. `--exit-after` was fixed for this once and the other seven call sites were
  // missed.
  //
  // Declared BEFORE the timers that use it: an inner lambda cannot see a local declared after it.
  //
  // `close()` runs the normal teardown; `exit()` after it is the backstop for an event loop still spinning.
  auto quitCleanly = [&app, &window](int code) {
    window.close();
    app.exit(code);
  };

  // A SONG CHANGE, mid-session: what the user means by "persisting between different song loads". Loaded 900ms
  // in, after the first song has settled, so the scale handling sees a real session rather than a cold start.
  if (const int songIndex = parser.value(QStringLiteral("song")).toInt(); parser.isSet(QStringLiteral("song"))) {
    QTimer::singleShot(900, &window, [&window, &app, songIndex, &quitCleanly]() {
      const bool ok = window.openSongByIndexForCheck(songIndex);
      std::printf("songSwitch %d: %s | scale=%.6f fit=%d\n", songIndex, ok ? "opened" : "FAILED to open",
                  window.scaleForCheck(), window.scaleIsFitForCheck() ? 1 : 0);
      std::fflush(stdout);
      if (!ok) quitCleanly(1);
    });
  }

  if (parser.isSet(exitAfterOption)) {
    bool ok = false;
    const int ms = parser.value(exitAfterOption).toInt(&ok);
    QTimer::singleShot(ok && ms > 0 ? ms : 2500, &app, [&app, &window, &quitCleanly]() {
      // CLOSE THE WINDOW FIRST, then quit. `app.quit()` alone skips `closeEvent`, so anything a widget does
      // on the way out — the view settings, now — was skipped by the very flag meant to exercise teardown.
      // `close()` runs the normal path; the `quit()` after it is a backstop in case a handler refuses.
      quitCleanly(0);
    });
  }

  // One-shot geometry report. Layout bugs in a widget tree are hard to read off a screenshot, and a
  // number is faster and more honest than an eyeball — the same reason docs/04 prefers assertions.
  QTimer::singleShot(1200, [&window]() {
    std::printf("devicePixelRatio %.2f\n", window.devicePixelRatioF());
    // Hold each line in a named variable: passing line.c_str() of a temporary to printf leaves a
    // dangling pointer, which printed garbage the first time this ran.
    for (const std::string& line : window.geometryReport()) {
      std::printf("  %s\n", line.c_str());
    }
    std::fflush(stdout);
  });

  // Frame-time reporting: the number in docs/17 §17.5 comes from the running application rather
  // than from a claim. The cache flag matters as much as the time — a fast number with the cache
  // off would mean the work simply moved, not that it was avoided.
  QTimer report;
  QObject::connect(&report, &QTimer::timeout, [&window]() {
    if (!window.hasSong()) return;
    std::printf("paint %6.2f ms  cache=%s  notes=%d\n", window.lastPaintMs(),
                window.cacheWasReused() ? "reused" : "REBUILT", window.lastNotesPainted());
    for (const std::string& line : window.transportReport()) std::printf("  %s\n", line.c_str());
    std::fflush(stdout);
  });
  report.start(2000);

  // --play makes the transport start itself, so "does it actually play, and does the playhead follow
  // the Player rather than a clock of its own" is answered by numbers in a log. A playhead cannot be
  // verified by looking at a screenshot, and an audio device cannot be verified at all that way.
  if (parser.isSet(playOption)) {
    QTimer::singleShot(800, [&window]() { window.startPlaybackForCheck(); });
  }
  if (parser.isSet(zoomOption)) {
    bool ok = false;
    const double factor = parser.value(zoomOption).toDouble(&ok);
    if (ok && factor > 0.0) {
      QTimer::singleShot(900, [&window, factor]() { window.hZoomForCheck(factor); });
    }
  }
  if (parser.isSet(scrollOption)) {
    bool ok = false;
    const int x = parser.value(scrollOption).toInt(&ok);
    if (ok) QTimer::singleShot(900, [&window, x]() { window.hScrollForCheck(x); });
  }
  if (parser.isSet(trackOption)) {
    bool ok = false;
    const int n = parser.value(trackOption).toInt(&ok);
    if (ok) QTimer::singleShot(700, [&window, n]() { window.selectTrackForCheck(n - 1); });
  }
  if (parser.isSet(railOption)) {
    bool ok = false;
    const int n = parser.value(railOption).toInt(&ok);
    if (ok) QTimer::singleShot(600, [&window, n]() { window.selectRailForCheck(n - 1); });
  }
  if (parser.isSet(rackTabOption)) {
    bool ok = false;
    const int n = parser.value(rackTabOption).toInt(&ok);
    if (ok) QTimer::singleShot(800, [&window, n]() { window.selectRackTabForCheck(n); });
  }
  if (parser.isSet(newSongOption)) {
    const QString spec = parser.value(newSongOption);
    const int colon = spec.indexOf(QLatin1Char(':'));
    const QString driver = colon > 0 ? spec.left(colon) : QStringLiteral("ff7");
    const int tracks = colon > 0 ? spec.mid(colon + 1).toInt() : 16;
    QTimer::singleShot(700, [&window, driver, tracks]() { window.newSong(driver, tracks); });
  }

  if (parser.isSet(spanOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      // THE EXIT CODE USED TO BE A HARD 0, and that turned this flag into a liar: on 101 The Prelude the
      // report ends "FAIL: spans overlap within a track" and the process still exited 0, so no script could
      // see it. The defect it hid is real - 1143 mutually overlapping spans in one track - and it went
      // unnoticed for exactly as long as the exit code was unconditional. The three sibling flags below
      // (`--mml-click`, `--selftest-transport`, `--ui-strings`) already scan their own lines for FAIL; this
      // one now does the same thing, so the flag means what it appears to mean.
      bool ok = true;
      for (const std::string& line : window.mmlSpanReport()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(mmlClickOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.mmlClickReport()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(transportOption)) {
    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.transportSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(stringsOption)) {
    // A STRAY ARGUMENT AFTER `--ui-strings` IS REPORTED, NOT SWALLOWED. Passing `en` or `ja` here is the
    // mistake the verification bar itself made for several rounds, and the failure was invisible: the run
    // printed a full, passing report for the WRONG language. Anything positional is therefore named, and
    // the flag still exits 0 because the report it did produce is valid -- it is a warning about the
    // invocation, not a claim that a string failed to resolve.
    if (!parser.positionalArguments().isEmpty()) {
      std::fprintf(stderr,
                   "warning: --ui-strings takes NO argument; '%s' was ignored. To choose the language use "
                   "--locale en|ja, e.g. `--locale ja --ui-strings`.\n",
                   parser.positionalArguments().first().toStdString().c_str());
    }
    QTimer::singleShot(800, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.uiStringsReport()) {
        if (line.find("UNRESOLVED") != std::string::npos || line.find("FAIL") != std::string::npos) {
          ok = false;
        }
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // The self-screenshot. Long enough after show() that the first paint, the bank parse and the layout have
  // all settled — a capture at 200 ms shows a half-built window and a review would report that as a defect.
  if (parser.isSet(shotOption)) {
    const QString path = parser.value(shotOption);
    bool ok = false;
    const int delayMs = parser.value(shotDelayOption).toInt(&ok);
    QTimer::singleShot(ok && delayMs > 0 ? delayMs : 1500, &window, [&window, &app, path, &quitCleanly]() {
      const QPixmap shot = window.grab();
      const bool saved = !shot.isNull() && shot.save(path, "PNG");
      std::printf("screenshot %s: %s (%dx%d)\n", saved ? "saved" : "FAILED", path.toUtf8().constData(),
                  shot.width(), shot.height());
      std::fflush(stdout);
      quitCleanly(saved ? 0 : 1);
    });
  }

  // The dialog screenshot. `grab()` on the window includes its child windows, so a dialog shown as a
  // child of the shell is captured with it - which is why this shows rather than exec()s. Two timers: one
  // to show the dialog once the shell has painted, one to capture and exit.
  if (parser.isSet(shotDialogOption)) {
    const QString which = parser.value(shotDialogOption);
    const QString dir = parser.value(QStringLiteral("shot-dialog-dir"));
    const QString path = dir.isEmpty() ? which + QStringLiteral(".png")
                                       : dir + QLatin1Char('/') + which + QStringLiteral(".png");
    // The dialog is kept alive here because the capture timer below needs it: a stack local in the show
    // lambda is gone by then, and grabbing the PARENT window does not include a child top-level dialog
    // (all three shots came back byte-identical until this grabbed the dialog itself).
    static QWidget* dialogHolder = nullptr;
    QTimer::singleShot(900, &window, [&window, which]() {
      if (QWidget* dlg = window.dialogForCheck(which)) {
        dialogHolder = dlg;
        dlg->show();
        // CENTRE IT OVER THE SHELL, which is where a real modal appears. Shown without this it lands at
        // the window manager's default offset and is clipped by the grab, which made the first review
        // read padding off a screenshot that did not match what the user sees.
        dlg->move(window.geometry().center() - dlg->rect().center());
        dlg->raise();
      } else {
        std::printf("dialog %s: UNKNOWN NAME\n", which.toUtf8().constData());
        std::fflush(stdout);
      }
    });
    QTimer::singleShot(1800, &window, [&app, path, &quitCleanly]() {
      // SIZE THE DIALOG TO WHAT IT SAYS IT NEEDS BEFORE GRABBING IT.
      //
      // On a display with room Qt does this by itself and this line changes nothing. On a small virtual
      // screen it is the difference between a usable photograph and a misleading one: the offscreen
      // platform here reports 800x800, while the FF6 mapping table wants 887px, so the dialog was capped
      // at the screen and its right-hand column was laid out past the edge -- `wanted 887, got 752`. The
      // shot then showed a modal apparently missing its output column, which is a fact about the capture
      // environment and not about the dialog. Sizing to `minimumSizeHint` makes the photograph show what
      // a user with a normal display sees, which is the whole point of the flag.
      if (dialogHolder != nullptr) {
        const QSize want = dialogHolder->minimumSizeHint();
        if (want.width() > dialogHolder->width() || want.height() > dialogHolder->height()) {
          dialogHolder->resize(want);
        }
      }
      const QPixmap shot = dialogHolder != nullptr ? dialogHolder->grab() : QPixmap();
      const bool saved = !shot.isNull() && shot.save(path, "PNG");
      std::printf("dialog shot %s: %s (%dx%d)\n", saved ? "saved" : "FAILED",
                  path.toUtf8().constData(), shot.width(), shot.height());
      // WANTED VERSUS GOT, kept because a clipped right-hand column is invisible in a screenshot of a
      // dialog that fits its own grab while its CONTENT overflows.
      if (dialogHolder != nullptr) {
        const QSize want = dialogHolder->minimumSizeHint();
        const QSize have = dialogHolder->size();
        std::printf("dialog shot: wanted at least %dx%d, got %dx%d%s\n", want.width(), want.height(),
                    have.width(), have.height(), have.width() < want.width() ? "  <-- CLIPPED" : "");
        std::fflush(stdout);
      }
      std::fflush(stdout);
      quitCleanly(saved ? 0 : 1);
    });
  }

  // The UI self-test walks the rail and exits with a status a script can read. It needs a laid-out window
  // to be meaningful, so it waits for the first show before walking.
  if (parser.isSet(uiTestOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.uiSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("ui self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }
  if (parser.isSet(editTestOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.editSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("edit self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE REPLACED BANK ACROSS A REVERB CHANGE. Runs after the ROM/song import above, which is why it is
  // down here rather than beside the other import flags: the check needs a song loaded and a replaced bank.
  if (parser.isSet(reverbBankOption)) {    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.snesReverbBankSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("reverb bank self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE PSF EXPORT, HEADLESSLY. Runs after the import above (a ROM song is loaded before the window is
  // shown), prints what went into the file, and exits non-zero if any line says FAIL.
  if (parser.isSet(exportPsfOption)) {
    const QString path = parser.value(exportPsfOption);
    QTimer::singleShot(900, &window, [&window, &app, path, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.psfExportForCheck(path)) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE SAME EXPORT THROUGH THE BUTTON'S PATH. The save picker is answered with the given path so the
  // dialog's own slot, host resolution and container alignment all run - the half `--export-psf` cannot
  // see, and the half that shipped "the sequence at 0x0 is not inside the song's own overlay".
  if (parser.isSet(exportPsfDialogOption)) {
    const QString path = parser.value(exportPsfDialogOption);
    QTimer::singleShot(900, &window, [&window, &app, path, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.psfExportViaDialogForCheck(path)) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE IMPORT AS DATA. One CSV row per landed event, so the NES side of the register-call comparison
  // (the APU write trace from Mesen) can be diffed against this by script instead of by eye.
  if (parser.isSet(nesNotesOption)) {
    const QString path = parser.value(nesNotesOption);
    QTimer::singleShot(900, &window, [&window, &app, path, &quitCleanly]() {
      const auto& sequence = window.nesSequence();
      // `std::ofstream`, not `std::fopen`: the CRT deprecates the latter (C4996) and this tree holds a
      // zero-WARNING bar, not merely a zero-error one.
      std::ofstream out(path.toUtf8().constData(), std::ios::binary | std::ios::trunc);
      if (!out) {
        std::printf("nes-notes: FAIL cannot write %s\n", path.toUtf8().constData());
        std::fflush(stdout);
        quitCleanly(1);
        return;
      }
      out << "track,index,tick,category,key,duration,opcode,operand,mnemonic\n";
      std::size_t rows = 0;
      for (std::size_t t = 0; t < sequence.tracks.size(); ++t) {
        const auto& track = sequence.tracks[t];
        std::size_t index = 0;
        for (const auto& event : track.events) {
          out << t << ',' << index++ << ',' << event.tick << ','
              << static_cast<int>(event.category) << ',' << event.key << ',' << event.duration << ','
              << static_cast<unsigned>(event.opcode) << ',' << event.operand << ','
              << (event.mnemonic != nullptr ? event.mnemonic : "") << '\n';
          ++rows;
        }
      }
      out.close();
      std::printf("nes-notes: wrote %zu event(s) over %zu track(s) to %s\n", rows,
                  sequence.tracks.size(), path.toUtf8().constData());
      std::fflush(stdout);
      // BOOL -> EXIT CODE, IN THIS DIRECTION. `quitCleanly` takes an exit CODE, and `quitCleanly(out.good())`
      // passed 1 on success: measured, a complete `--nes-notes` run wrote its 4,163 events and exited 1, so a
      // script reading the exit status called a good export a failure. The `!out` branch above had the other
      // half of the same inversion (`quitCleanly(false)` = exit 0 on a failed open).
      quitCleanly(out.good() ? 0 : 1);
    });
  }

  // THE MAPPING MODAL ACROSS TWO IMPORTS. Needs only a ROM, and drives the user's own import path, so it
  // is deliberately not inside the `--snes-song` block above (that path uses the check entry point, which
  // clears the latch itself and therefore cannot see the defect this exists for).
  if (parser.isSet(snesModalOption)) {    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.snesMappingLatchReport()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("snes modal self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // EVERY DIVIDER MOVES AND IS REMEMBERED. Needs no song and no ROM: it drives the splitter's own handles
  // and the record/apply pair a drag and a restart use.
  if (parser.isSet(dividersOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.dividerSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("dividers self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE NES IMPORT AFTER ANOTHER ENGINE'S SONG. Runs after the `--nes-rom` import above, which is what
  // gives it a ROM to re-import from.
  if (parser.isSet(nesImportOption)) {
    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.nesImportSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("nes import self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // ---- THE MCP DEBUG SEAM, OFF UNLESS ASKED FOR (docs/47) ------------------------------------------
  //
  // Started HERE, after the window exists: the server's dispatcher is a QObject on this thread, and every
  // tool call it serves is marshalled onto this thread by a Qt event. Starting it any earlier would create
  // the dispatcher before there is anything to dispatch to.
  //
  // The port comes from the flag first and the environment second, and `0` means OFF in both — so a script
  // can pass a variable that happens to be empty without enabling a server on a well-known port. Absent,
  // this whole block costs one string comparison: `start(0, ...)` returns before WSAStartup.
  {
    bool portOk = false;
    int mcpPort = 0;
    if (parser.isSet(mcpPortOption)) {
      mcpPort = parser.value(mcpPortOption).toInt(&portOk);
      if (!portOk || mcpPort < 0 || mcpPort > 65535) {
        std::fprintf(stderr, "--mcp-port: expected a port number 0..65535\n");
        return 1;
      }
    } else {
      // `_dupenv_s` rather than `getenv`: the CRT deprecates the latter (C4996) and this tree holds a
      // zero-warning bar, not merely a zero-error one.
      char* envValue = nullptr;
      std::size_t envSize = 0;
      if (_dupenv_s(&envValue, &envSize, "AKSEQ_MCP_PORT") == 0 && envValue != nullptr) {
        const std::string text(envValue);
        std::free(envValue);
        if (!text.empty()) {
          mcpPort = std::atoi(text.c_str());
          if (mcpPort < 0 || mcpPort > 65535) {
            std::fprintf(stderr, "AKSEQ_MCP_PORT: expected a port number 0..65535\n");
            return 1;
          }
        }
      }
    }
    if (mcpPort > 0) {
      // The trace rings are enabled with the server and only with it: an ordinary run must not pay for a
      // diagnostic nobody asked for.
      if (akseq::mcp::DebugSeam* seam = akseq::mcp::makeShellDebugSeam(&window); seam != nullptr) {
        seam->setTraceEnabled(true);
        if (!akseq::mcp::start(mcpPort, seam)) {
          // A seam that cannot start must not stop the product from running, so this is a warning with the
          // reason on stdout and the application carries on.
          std::fprintf(stderr, "akseq-mcp: failed to start on port %d (see stdout)\n", mcpPort);
        }
        // The seam is owned by the server for the life of the process; there is one and it outlives every
        // job, so it is deliberately not deleted here (the reference implementation's contract too).
      }
      QObject::connect(&app, &QCoreApplication::aboutToQuit, [] { akseq::mcp::stop(); });
    }
  }

  return app.exec();
}
