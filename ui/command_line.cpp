// 8Cetra — command line registration (audit UI-22). See command_line.h.
#include "command_line.h"

#include <QCommandLineParser>

namespace akseq::ui {

void registerOptions(QCommandLineParser& parser, CommandLineOptions& opts) {
  opts.folderOption = QCommandLineOption(QStringLiteral("folder"),
                                  QStringLiteral("Folder of songs to list (PSF, SPC, 2SF, .nes and "
                                                 "Impulse Tracker .it files)."),
                                  QStringLiteral("path"));
  parser.addOption(opts.folderOption);
  // THE FF4 SIDE, on the command line. Without these the SNES import could only be reached by two file
  // dialogs and a modal that exec()s, so no script could exercise the application path at all - and the
  // two real defects of the previous round lived in exactly that unexercised seam. `--snes-song` implies
  // accepting the scorer's suggestions rather than opening the modal, because a script cannot click one.
  opts.romOption = QCommandLineOption(QStringLiteral("rom"),
                               QStringLiteral("Open a Final Fantasy IV / FF2us ROM and list its songs."),
                               QStringLiteral("path"));
  parser.addOption(opts.romOption);
  opts.snesSongOption = QCommandLineOption(QStringLiteral("snes-song"),
                                    QStringLiteral("Import ROM song N (0-based), auto-mapping the "
                                                   "instruments with the name scorer."),
                                    QStringLiteral("N"));
  parser.addOption(opts.snesSongOption);

  // ---- FF5 SNAPSHOTS GET THE SAME HEADLESS ENTRY POINT AS THE ROMS ---------------------------------
  //
  // The FF4/FF5 import is reachable only through a file dialog and the Open modal, neither of which a
  // script can drive — and the two real defects of the round before last lived in exactly that
  // unexercised seam (see the comment above `romOption`). A `.spc` is ONE song with no index to choose,
  // so this is a single flag and it calls the SAME `openSpc` a user's clicks call.
  opts.spcOption = QCommandLineOption(QStringLiteral("spc"),
                               QStringLiteral("Open an FF5 .spc snapshot (or refuse it, saying why)."),
                               QStringLiteral("path"));
  parser.addOption(opts.spcOption);
  opts.replaceBankOption = QCommandLineOption(
      QStringLiteral("replace-bank"),
      QStringLiteral("With --snes-song, import through the FF4 sample bank instead of the FF7 one "
                     "(the modal's Replace Soundbank button)."));
  parser.addOption(opts.replaceBankOption);
  // THE NES SIDE OF THE SAME SEAM (docs/40): the FF1/2/3 import is otherwise reachable only through
  // the file dialog, which is exactly the untested seam the SNES flags above exist to close.
  opts.nesRomOption = QCommandLineOption(
      QStringLiteral("nes-rom"),
      QStringLiteral("Open a Final Fantasy 1/2/3 (NES) ROM, identify it and import a song."),
      QStringLiteral("path"));
  parser.addOption(opts.nesRomOption);
  opts.nesSongOption = QCommandLineOption(QStringLiteral("nes-song"),
                                   QStringLiteral("With --nes-rom, import song N (0-based)."),
                                   QStringLiteral("N"));
  parser.addOption(opts.nesSongOption);
  // THE NINTENDO 64 ROUTE (docs/165-170, 2026-11-09). The family's input is a loader-built SET IMAGE, so the
  // headless entry point takes the user's SOURCE (ROM / extracted directory / set-image file) and the member
  // index; `--n64-rom` runs the same open + import path the Open picker and the Song List click run.
  // `--selftest-n64` drives that route against the user's fixtures and exits, like every other selftest.
  opts.n64RomOption = QCommandLineOption(
      QStringLiteral("n64-rom"),
      QStringLiteral("Open a Nintendo 64 source (.z64/.n64/.v64 ROM, extracted set directory, or N64S set "
                     "image) and import a song."),
      QStringLiteral("path"));
  parser.addOption(opts.n64RomOption);
  opts.n64SongOption = QCommandLineOption(
      QStringLiteral("n64-song"),
      QStringLiteral("With --n64-rom, import set member N (0-based; member 0 is the engine's SFX program on "
                     "both ABIs; omitted = the first music member)."),
      QStringLiteral("N"));
  parser.addOption(opts.n64SongOption);
  opts.n64TestOption = QCommandLineOption(
      QStringLiteral("selftest-n64"),
      QStringLiteral("Open the AKSEQ_N64_DIR fixtures through the shipping N64 route, report the located "
                     "songs/imported model/bank, then exit."));
  parser.addOption(opts.n64TestOption);
  opts.loadingProgressSelfTestOption = QCommandLineOption(
      QStringLiteral("selftest-loading-progress"),
      QStringLiteral("Verify the unified themed loading progress dialog, worker threading, and open-route "
                     "wiring, then exit."));
  parser.addOption(opts.loadingProgressSelfTestOption);
  // THE GAMECUBE / WII JAUDIO ROUTE (2026-11-14, docs/194/195). The family's input is a loader-built
  // GCJ1 set image, so the headless entry point takes the SOURCE (an extracted tree directory or a
  // `.gcset`) and the member index; it runs the same `openGcSource` the Open picker and Folder card run.
  opts.gcSetOption = QCommandLineOption(
      QStringLiteral("gc-set"),
      QStringLiteral("Open a GameCube JAudio source (an extracted GameCube tree or a `.gcset` image) and "
                     "import a song."),
      QStringLiteral("path"));
  parser.addOption(opts.gcSetOption);
  opts.gcSongOption = QCommandLineOption(
      QStringLiteral("gc-song"),
      QStringLiteral("With --gc-set, import document N (0-based; omitted = ask when the set offers more "
                     "than one, else the first)."),
      QStringLiteral("N"));
  parser.addOption(opts.gcSongOption);
  // THE CATALOGUE LISTING (2026-11-16): `--gc-song` needs an index, and nothing printed the catalogue a
  // script is choosing from - the user's "can you try shop4" question starts with finding shop4's index.
  // With --gc-set and --gc-songs, the set is loaded and every title prints with its 0-based index, then
  // the run ends before the window spins up.
  opts.gcSongsOption = QCommandLineOption(
      QStringLiteral("gc-songs"),
      QStringLiteral("With --gc-set, print the set's song catalogue (one title per line, `N title`) and exit."));
  parser.addOption(opts.gcSongsOption);
  // THE MIDI/SF2 EXPORT WITHOUT A DIALOG (the --export-psf seam's pattern, command_line.h): with whatever
  // song is loaded, write `<stem>.mid` + `<stem>.sf2` through the same body the menu item drives.
  opts.exportMidSf2Option = QCommandLineOption(
      QStringLiteral("export-mid-sf2"),
      QStringLiteral("With a loaded song, write the MIDI + SoundFont export pair to the given stem (no "
                     "extension) and exit."),
      QStringLiteral("stem"));
  parser.addOption(opts.exportMidSf2Option);
  // The hub half of the same seam: with a loaded song, dump the adopted central document and exit. This is how
  // a verification script reads the notes/regions/samples the MIDI and SF2 halves are supposed to describe.
  opts.exportHubOption = QCommandLineOption(
      QStringLiteral("export-hub"),
      QStringLiteral("With a loaded song, write the session's central hub document (HUB0 JSON) to this path and "
                     "exit."),
      QStringLiteral("path"));
  parser.addOption(opts.exportHubOption);

  // THE .it EXPORT WITHOUT A DIALOG (2026-12-03). The user's report was about the Impulse Tracker CONVERSION
  // ("rock solid ... fixing the calibration of the cutoff to IT"), so the check has to drive the same
  // `exportItModule` the Export dialog calls, with the module target the user actually writes.
  opts.exportItOption = QCommandLineOption(
      QStringLiteral("export-it"),
      QStringLiteral("With a loaded song, export it as an Impulse Tracker module to this path, print what "
                     "went into it, then exit."),
      QStringLiteral("path"));
  parser.addOption(opts.exportItOption);

  // THE GC DSP ENGINE REPORT (2026-11-14): the same declared-vs-running facts the other engine seams print, so a
  // headless check can read which engine actually runs a `--gc-set` session.
  opts.gcEngineReportOption = QCommandLineOption(
      QStringLiteral("gc-engine-report"),
      QStringLiteral("With --gc-set, print the GC DSP engine's declared/running/build summary."));
  parser.addOption(opts.gcEngineReportOption);
  // THE SAMPLE AUDITION, CHECKED IN THE SHIPPED BINARY (docs/194 §194.11 item 5). The Samples tab's keyboard
  // audition is the one shipped path a headless run could not reach; this flag calls the SAME
  // `auditionNativeSample` the key strip emits into, then renders the sandbox and prints the peak.
  opts.gcAuditionSampleOption = QCommandLineOption(
      QStringLiteral("gc-audition-sample"),
      QStringLiteral("With --gc-set, audition Samples-tab row N through the shipping sample-audition path and "
                     "print whether the sandbox is playing and its rendered peak."),
      QStringLiteral("N"));
  parser.addOption(opts.gcAuditionSampleOption);
  // THE "OPEN GROUP" BUTTON'S OWN CLICK (2026-12-06): the Song Info pane's button is the only way a user opens a
  // channel group, and a headless run cannot press it. This presses the SAME widget, so the connection, the signal
  // and `openWiiGroup` are all part of what the check exercises.
  opts.gcOpenGroupOption = QCommandLineOption(
      QStringLiteral("gc-open-group"),
      QStringLiteral("With --gc-set, press the Song Info pane's Open Group button and print the session's "
                     "document afterwards (title, tracks, notes)."));
  parser.addOption(opts.gcOpenGroupOption);
  // THE RECENT ENTRY'S GROUP RESTORE (2026-12-07): a group open must record an entry that re-opens the
  // GROUP, and the entry must carry that fact through a real settings round-trip before the recents
  // menu acts on it. This presses the modal's real button, then invokes the menu's own restore body.
  opts.gcOpenGroupRecentOption = QCommandLineOption(
      QStringLiteral("gc-open-group-recent"),
      QStringLiteral("With --gc-set, press the Open Group button, round-trip the recorded recent entry "
                     "through the settings writer/parser, click the recent entry as the file held it, and "
                     "require the consolidated group to come back."));
  parser.addOption(opts.gcOpenGroupRecentOption);
  opts.recentClickOption = QCommandLineOption(
      QStringLiteral("recent-click"),
      QStringLiteral("With one entry number or a comma list (3,2), read the recent-songs list from the "
                     "active settings file (AKSEQ_SETTINGS_FILE names a private copy for a check run), "
                     "run the menu's own restore body on each entry in order, and print what the session "
                     "holds after each."),
      QStringLiteral("N[,M,...]"));
  parser.addOption(opts.recentClickOption);
  // THE COLLIDING-LABEL MENU (2026-12-07): prints what File > Open Recent > Songs shows for two entries
  // whose titles are identical across two sources — the FF6 staff roll beside the MM9 staff-roll group.
  opts.recentMenuLabelsOption = QCommandLineOption(
      QStringLiteral("recent-menu-labels"),
      QStringLiteral("Seed the user's SEQ_STAFFROLL collision, rebuild the recents menu, and print its "
                     "row texts so a check can require the rows to be distinguishable."));
  parser.addOption(opts.recentMenuLabelsOption);
  // EXPORT THE PSF WITHOUT A DIALOG. The export was reachable only through the Export dialog's PSF
  // tab, so no script could check what the file it writes actually CONTAINS - which is exactly where
  // the two reported defects lived ("the PSF export still exports the FF7 samples even though we've
  // replaced the bank", "the reverb doesn't sound like it's on"). This drives the same body the button
  // drives: the same host resolution, the same sequence patch and the same bank rewrite.
  opts.exportPsfOption = QCommandLineOption(
      QStringLiteral("export-psf"),
      QStringLiteral("Export the loaded song as a PSF to this path, print what went into it, then exit."),
      QStringLiteral("path"));
  parser.addOption(opts.exportPsfOption);
  // THE BUTTON'S OWN PATH, WITH THE SAVE PICKER ANSWERED. `--export-psf` drives the headless entry point;
  // the dialog path used to be a DIFFERENT body and kept a defect the headless one did not have ("the
  // sequence at 0x0 is not inside the song's own overlay"), which is why this exists: the check has to
  // take the path the user takes.
  opts.exportPsfDialogOption = QCommandLineOption(
      QStringLiteral("export-psf-dialog"),
      QStringLiteral("Export through the Export dialog's PSF entry (the save picker is answered with "
                     "this path), print what went into it, then exit."),
      QStringLiteral("path"));
  parser.addOption(opts.exportPsfDialogOption);
  // THE USER'S SCENARIO 1 AS A CHECK: an FF7 song opened under each SNES writer, Convert Original accepted
  // through the same function the modal's accept button calls, and the resulting .spc exported and re-decoded.
  // A flag rather than a path: `selftests_all.ps1` appends bare flags, and a check that cannot be listed
  // there is a check that quietly stops running. Files go to `scratch/selftest-convert` under the cwd.
  opts.convertTestOption = QCommandLineOption(
      QStringLiteral("selftest-convert"),
      QStringLiteral("Convert the loaded PlayStation song to ff4/ff5/ff6 through Convert Original, export "
                     "each .spc and re-decode it; writes them to scratch/selftest-convert."));
  parser.addOption(opts.convertTestOption);
  // APPLY CONVERT ORIGINAL AT LOAD, WITHOUT THE MODAL. Paired with `--output-driver` and `--mcp-port` this is
  // how the converted session is queried live (the 8Cetra MCP's akseq_status/snapshot read the bank and bake
  // the session is actually playing).
  opts.consolidateToOption = QCommandLineOption(
      QStringLiteral("consolidate-to"),
      QStringLiteral("Consolidate the song to N target channels before a headless Convert Original "
                   "and export - the mapping modal's consolidation answer, without the modal."),
      QStringLiteral("tracks"));
  parser.addOption(opts.consolidateToOption);
  // THE MAPPING MODAL'S OTHER ANSWER, HEADLESS. See command_line.h: `--convert-original` drives Convert, and
  // this drives Arrange, so the arranged state is reproducible and a rendered file can be measured.
  opts.arrangeOption = QCommandLineOption(
      QStringLiteral("arrange"),
      QStringLiteral("After the song loads, answer the mapping modal with Arrange to Driver: the song is "
                     "mapped onto the output driver's own sound library, and the answer is printed."));
  parser.addOption(opts.arrangeOption);

  opts.convertOriginalOption = QCommandLineOption(
      QStringLiteral("convert-original"),
      QStringLiteral("Apply the mapping modal's Convert Original to the loaded song for the target in force "
                     "(source samples kept, baked for the driver), then continue running."));
  parser.addOption(opts.convertOriginalOption);
  // THE MIDI IMPORT AS A CHECK (docs/153). The modal path was reachable only by clicking through a native
  // file dialog, so the user's 2026-11-03 report (a MIDI imported after a PSF played nothing, and the
  // sequence view showed the PSF again) had no headless reproduction. This runs the same analyse → convert →
  // adopt path with the modal's recommended choices and prints its report; the session stays up for
  // `--mcp-port`/`--screenshot`/`--exit-after`. Scheduled after `--new-song`'s timer, so load → New Song →
  // import is reachable in one launch.
  opts.importMidiOption = QCommandLineOption(
      QStringLiteral("import-midi"),
      QStringLiteral("Import a MIDI file into the session without the dialog (recommended choices), print "
                     "the conversion report, then continue running (for --mcp-port/--screenshot/--exit-after)."),
      QStringLiteral("path"));
  parser.addOption(opts.importMidiOption);
  // WHAT THE IMPORT ACTUALLY PRODUCED, as data rather than as a picture. The comparison the NES work
  // is judged by is a REGISTER-CALL comparison: the driver's calls on the hardware (captured from
  // Mesen's APU writes) against the events this importer made of them. A CSV of every landed event is
  // the app's side of that, and unlike the MML pane it is machine-readable.
  opts.nesNotesOption = QCommandLineOption(
      QStringLiteral("nes-notes"),
      QStringLiteral("Write every landed event of a loaded NES song to this path as CSV, then exit."),
      QStringLiteral("path"));
  parser.addOption(opts.nesNotesOption);
  // THE DEBUG SEAM'S DOOR (docs/47). A loopback MCP server an LLM or a script drives, so a playback defect
  // can be answered from tool calls instead of guessed at. INERT unless this is given or AKSEQ_MCP_PORT is
  // set: no socket, no thread, no cost — which is why it can be off by default in a shipped product.
  //
  // `0` means the same as absent, deliberately, so a script can pass a port variable that may be empty
  // without accidentally enabling the server on a well-known port.
  opts.mcpPortOption = QCommandLineOption(
      QStringLiteral("mcp-port"),
      QStringLiteral("Serve the akseq-mcp debug seam on 127.0.0.1:<port> (0 or absent = off, or set "
                     "AKSEQ_MCP_PORT). See docs/47-mcp-and-debugging.md."),
      QStringLiteral("port"));
  parser.addOption(opts.mcpPortOption);
  // THE BANK MUST SURVIVE AN EDIT. A reverb-preset change in the Song Info tab rebuilds the Player, and
  // the reported defect was that the imported FF4 bank disappeared when it did. This drives the real
  // handler and prints the bank before and after, so the claim is measured rather than assumed.
  opts.reverbBankOption = QCommandLineOption(
      QStringLiteral("selftest-reverb-bank"),
      QStringLiteral("With --snes-song --replace-bank, change the reverb preset and check the replaced "
                     "bank is still in use, then exit."));
  parser.addOption(opts.reverbBankOption);
  // THE MAPPING MODAL MUST BE ASKED FOR EVERY FF4 IMPORT. This drives two imports through the USER path
  // (the headless import entry clears the latch itself, so it cannot see the defect) and reports how many
  // times the mapping step asked.
  opts.snesModalOption = QCommandLineOption(
      QStringLiteral("selftest-snes-modal"),
      QStringLiteral("With --rom, import two songs and check the mapping modal is asked for each, then "
                     "exit."));
  parser.addOption(opts.snesModalOption);
  // EVERY DIVIDER MOVES AND EVERY DIVIDER IS REMEMBERED. The user asked whether the track list's divider can
  // be moved and kept persistent, and for all of them to persist. Each handle is driven with
  // `QSplitter::moveSplitter` and both positions are taken through the record-then-apply path a drag and a
  // restart use, because the drag handler only records while a mouse button is held.
  opts.dividersOption = QCommandLineOption(
      QStringLiteral("selftest-dividers"),
      QStringLiteral("Check every divider handle moves and both positions persist, then exit."));
  parser.addOption(opts.dividersOption);
  // EVERY INPUT DRIVER TO EVERY OUTPUT DRIVER (the user's 2026-11-12 rule). Loads one representative
  // fixture per input family through the shipping open path, then runs the target-library mapping for
  // EVERY registered output driver (Impulse Tracker output is the user's stated exception). The counts and
  // one line per pair are printed; FAIL is reserved for a pair whose mapping did not apply.
  parser.addOption(QCommandLineOption(
      QStringLiteral("selftest-mapping-matrix"),
      QStringLiteral("Load one fixture per input family and run the instrument mapping for every "
                     "registered output driver, then exit.")));
  // THE NES IMPORT'S OWN CROSS-ENGINE CHECK. The user's report is about the ORDER — a song was already
  // loaded when the NES ROM was imported — so this loads another driver's song first and then re-imports
  // the NES song through the same entry point the FC/NES picker uses, and compares the track rows against
  // the bank in use. A single fresh import cannot reproduce it.
  opts.nesImportOption = QCommandLineOption(
      QStringLiteral("selftest-nes-import"),
      QStringLiteral("With --nes-rom, load another driver's song, re-import the NES song, check the track "
                     "rows name the NES bank, then exit."));
  parser.addOption(opts.nesImportOption);
  // THE SONG LIST'S PREVIEW, FOR EVERY DRIVER. The user's report: "FF8 and FF9 music previewing in the
  // song list in the sidebar and open modals are not previewing music." That preview is ONE function
  // (`previewPlaySong`, reached identically from the sidebar pane and the Open modal), so it can be
  // exercised without a mouse - and "not previewing" is a SILENCE report, so the check has to measure
  // rendered audio rather than the playing flag. It opens and previews one song from the FF7, FF8 and
  // FF9 fixture folders and prints the sandbox play count and the peak sample for each.
  //
  // THE RATE IS PART OF THE CHECK, because a preview can be audible and still wrong: the sandbox Players
  // were built at the stale `Playback::kSampleRate` (48000) while the engine and device ran at the
  // configured output rate, which with 44100 Hz plays 8.84 % slow and flat (reported 2026-10-18). The
  // check pins 44100 Hz when the settings say 48000 and prints `rate=<preview>/<output>` per driver.
  opts.songListPreviewOption = QCommandLineOption(
      QStringLiteral("selftest-songlist-preview"),
      QStringLiteral("Preview a song from the FF7, FF8 and FF9 fixture folders through the song list's "
                     "own preview, print the measured audio peak and render rate, then exit."));
  parser.addOption(opts.songListPreviewOption);
  // PREVIEW == SEQUENCER, IN THE SHIPPED BINARY (2026-11-15, the user's "they should be exactly the same except one is
  // in its own sandbox"). The same measurement as `gate_song_info` section [P]: open each SNES fixture as a session,
  // read the session engine's build summary, drive the Songs-tab preview for that row, and require the plan note
  // count, the resolved-sample count, the DIR row count, the tempo and the echo state to agree while the preview
  // renders audio. Exit 3 (ctest SKIP) when no fixture is present, like every fixture-dependent check.
  opts.snesParityOption = QCommandLineOption(
      QStringLiteral("selftest-snes-preview-parity"),
      QStringLiteral("Open each SNES fixture as a session, preview the same row through the Song List's own path, "
                     "and require the two to agree on plan, samples, tempo and echo; then exit."));
  parser.addOption(opts.snesParityOption);
  // THE PLAYSTATION NON-AKAO IMPORT, opened the way a Song List click opens it (2026-10-20, docs/100-105).
  // It checks the session state the import has to establish, not just that the decoder returns a sequence:
  // the source driver id, a non-empty model, the song's own sample bank, and the default output target
  // (ff9) resolved from the registry's source-target table.
  opts.psxImportTestOption = QCommandLineOption(
      QStringLiteral("selftest-psx"),
      QStringLiteral("Open one FF5 PSX, FF6 PSX, Chrono Trigger PSX and FF1 Origins document, check the "
                     "session's imported state (driver, notes, sample bank, default ff9 target), then exit."));
  parser.addOption(opts.psxImportTestOption);
  // ONE FILE, ONLY THE SAMPLES IT ENCLOSES (docs/108). The user's request: "start supporting individual
  // SPC files PSF files? (without psflibs) ... individual SPCs and PSFs will only take the sample
  // libraries from those files." This drives the shipping load paths for a lone FF4 `.spc`, a
  // self-contained PSF and a PSF whose `_lib` is absent, and asserts the session state AND the status-bar
  // notice - the notice is the user-visible half and no core test can see it.
  opts.individualTestOption = QCommandLineOption(
      QStringLiteral("selftest-individual"),
      QStringLiteral("Open a lone FF4 .spc, a self-contained PSF and a PSF whose psflib is missing; check "
                     "the song, its file-built sample bank and the status-bar enclosed-samples notice, "
                     "then exit."));
  parser.addOption(opts.individualTestOption);
  opts.playOption = QCommandLineOption(QStringLiteral("play"),
                                QStringLiteral("Start playback immediately (for a headless check)."));
  parser.addOption(opts.playOption);
  opts.reportOption = QCommandLineOption(QStringLiteral("report"),
                                  QStringLiteral("Print frame time and transport state every 2 s."));
  parser.addOption(opts.reportOption);
  opts.editTestOption = QCommandLineOption(QStringLiteral("selftest-edit"),
                                    QStringLiteral("Exercise delete/undo/redo/transpose, then exit."));
  parser.addOption(opts.editTestOption);
  // THE EDIT-TIME AUDIO SEAM (docs/161). A separate flag from --selftest-edit because it needs no song-state
  // assertions and DOES need a few seconds of real-time audio: it stands in for the audio device, edits a note
  // while playing, and reports the seam in frames and sample steps.
  opts.editAudioTestOption = QCommandLineOption(
      QStringLiteral("selftest-edit-audio"),
      QStringLiteral("Play the song, edit a note, and measure the audio seam; then exit."));
  parser.addOption(opts.editAudioTestOption);
  opts.projectTestOption = QCommandLineOption(
      QStringLiteral("selftest-project"),
      QStringLiteral("Save the loaded song as a .8CT project, reload and adopt it, then exit."));
  parser.addOption(opts.projectTestOption);
  opts.recoveryTestOption = QCommandLineOption(
      QStringLiteral("selftest-recovery"),
      QStringLiteral("Simulate crash recovery snapshot, scan, adopt, and cleanup, then exit."));
  parser.addOption(opts.recoveryTestOption);
  opts.uiTestOption = QCommandLineOption(
      QStringLiteral("selftest-ui"),
      QStringLiteral("Check what stays visible across rail tabs, then exit."));
  parser.addOption(opts.uiTestOption);
  // The UI language. L-2 requires the locale to be selectable and persistent; this is the selectable
  // half, and without it a Japanese build cannot be exercised at all.
  opts.localeOption = QCommandLineOption(QStringLiteral("locale"),
                                  QStringLiteral("UI language: en or ja."),
                                  QStringLiteral("code"));
  parser.addOption(opts.localeOption);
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
  opts.stringsOption = QCommandLineOption(
      QStringLiteral("ui-strings"),
      QStringLiteral("Print resolved UI strings, then exit. Takes NO argument: to choose the language, pass "
                     "--locale en|ja as well."));
  parser.addOption(opts.stringsOption);
  // Drives the transport and asserts each action. Added because the transport was reported broken — "stop
  // replays the song, pause doesn't work" — and both were true while every existing check passed.
  opts.transportOption = QCommandLineOption(
      QStringLiteral("selftest-transport"),
      QStringLiteral("Drive play/pause/stop and assert what each must do, then exit."));
  parser.addOption(opts.transportOption);
  opts.mmlClickOption = QCommandLineOption(
      QStringLiteral("mml-click"),
      QStringLiteral("Check the MML pane's click-to-tick mapping, then exit."));
  parser.addOption(opts.mmlClickOption);
  opts.spanOption = QCommandLineOption(
      QStringLiteral("mml-spans"),
      QStringLiteral("Print the MML span histogram, then exit."));
  parser.addOption(opts.spanOption);
  // THE HEX VIEWER'S SOLO CHECK (docs/89). It loads the FF7 PSF fixture and the FF5 `.spc` fixture through the
  // SHIPPING load paths, then asserts the source list, the click explanations (sequence events, PSF header and
  // tags, SPC header, S-DSP registers, FF5 ARAM events), the playhead spans and a live model edit. A missing
  // fixture reports SKIPPED and exits 3 — a skip is never a pass, exactly like the core gates.
  opts.hexTestOption = QCommandLineOption(
      QStringLiteral("selftest-hex"),
      QStringLiteral("Drive the MML tab's hex viewer (sources, click explanations, PSF/SPC/ROM fields, live "
                     "playhead spans, a model edit), then exit. Exit 3 when the fixtures are absent."));
  parser.addOption(opts.hexTestOption);
  // THE SCREENSHOT SEAM. The photograph is taken by a timer, so the selection has to exist before it fires;
  // this is the smallest switch that makes the pane photographable in a real state.
  opts.hexShowOption = QCommandLineOption(
      QStringLiteral("hex-show"),
      QStringLiteral("Select a byte for a hex-viewer screenshot: <sourceIndex>:<byteOffset>, e.g. 0:2244."),
      QStringLiteral("spec"));
  parser.addOption(opts.hexShowOption);
  opts.hexNoteOption = QCommandLineOption(
      QStringLiteral("hex-note"),
      QStringLiteral("Select the first note's opcode byte in the hex viewer (for a screenshot)."));
  parser.addOption(opts.hexNoteOption);
  // The app screenshots ITSELF and exits.
  //
  // WHY IN-APP RATHER THAN A SCRIPT. Every earlier attempt to capture the window used a helper: spawn the
  // GUI, enumerate windows, PrintWindow, kill. That needs an external script file — which on this machine
  // trips the PowerShell execution-policy prompt — and it can leave the GUI running if anything throws.
  // Here `QWidget::grab()` renders the widget tree directly, so there is no window enumeration, no P/Invoke,
  // no helper file, and the process is guaranteed to exit because it is the same timer that saves.
  opts.shotOption = QCommandLineOption(QStringLiteral("screenshot"),
                                QStringLiteral("Save a PNG of the window, then exit."),
                                QStringLiteral("path"));
  parser.addOption(opts.shotOption);
  opts.shotDelayOption = QCommandLineOption(
      QStringLiteral("shot-delay"),
      QStringLiteral("Milliseconds to wait before the screenshot (default 1500)."),
      QStringLiteral("ms"));
  parser.addOption(opts.shotDelayOption);
  // Photograph a DIALOG. The modal dialogs are only reachable through menus, so before this the Open,
  // Tempo and Meter modals could not be looked at at all - and "verify visual work by looking at it" is a
  // project rule (AGENTS.md 4). Names the dialog, saves `<dir>\<name>.png`, then exits.
  opts.shotDialogOption = QCommandLineOption(QStringLiteral("shot-dialog"),
                                      QStringLiteral("Show the named dialog, save its PNG, then exit.")
                                          + QStringLiteral(
                                                " One of: open, driverstatus, songlist, tempo, meter, reverb, "
                                                "map, ff8map, ff9map, instdest, update. Add ':driver-id' to "
                                                "instdest (e.g. instdest:ff4) to select that target driver; "
                                                "`update` reads its changelog from --update-source."),
                                      QStringLiteral("name"));
  parser.addOption(opts.shotDialogOption);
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
  opts.trackOption = QCommandLineOption(QStringLiteral("track"),
                                 QStringLiteral("Select a 1-based track, for a headless check."),
                                 QStringLiteral("n"));
  parser.addOption(opts.trackOption);
  opts.railOption = QCommandLineOption(QStringLiteral("rail"),
                                QStringLiteral("Select a 1-based rail tab (1 Song List, 2 Info, 3 Instruments, "
                                               "4 Samples, 5 Score, 6 Sequencer, 7 Tracker, 8 MML)."),
                                QStringLiteral("n"));
  parser.addOption(opts.railOption);
  opts.sampleOption = QCommandLineOption(
      QStringLiteral("sample"),
      QStringLiteral("Select a 1-based sample row on the Samples page, for a headless check (the PWM "
                     "Pulse group exists only while the PWM row itself is selected)."),
      QStringLiteral("n"));
  parser.addOption(opts.sampleOption);
  // THE INSTRUMENTS PAGE'S ROW (docs/221): the tracker envelope section follows the selected instrument,
  // so a screenshot of a filter-envelope instrument needs a way to select it without a mouse.
  opts.instrumentOption = QCommandLineOption(
      QStringLiteral("instrument"),
      QStringLiteral("Select a 1-based instrument row on the Instruments page, for a headless check."),
      QStringLiteral("n"));
  parser.addOption(opts.instrumentOption);
  // docs/221: which of the instrument's three tracker envelopes the section shows (0 volume, 1 panning,
  // 2 pitch/filter), for a screenshot of the cutoff-envelope mode.
  opts.envelopeOption = QCommandLineOption(
      QStringLiteral("envelope"),
      QStringLiteral("Select the tracker envelope shown on the Instruments page (0 volume, 1 pan, 2 pitch)."),
      QStringLiteral("n"));
  parser.addOption(opts.envelopeOption);
  opts.scoreReportOption = QCommandLineOption(
      QStringLiteral("score-report"),
      QStringLiteral("Print the Score tab's layout facts for the loaded song and exit."));
  parser.addOption(opts.scoreReportOption);
  opts.scorePrintPdfOption = QCommandLineOption(
      QStringLiteral("score-print-pdf"),
      QStringLiteral("Render the Score tab's sheets to a PDF (the print path with no dialog), report the "
                     "layout's sheet count and the opened PDF's page count, then exit."),
      QStringLiteral("path"));
  parser.addOption(opts.scorePrintPdfOption);
  opts.scoreGroupOption = QCommandLineOption(
      QStringLiteral("score-group"),
      QStringLiteral("Score tab Group by: 0 Channel, 1 Instrument, 2 Part (for a screenshot)."),
      QStringLiteral("n"));
  parser.addOption(opts.scoreGroupOption);
  opts.scorePartOption = QCommandLineOption(
      QStringLiteral("score-part"),
      QStringLiteral("Score tab Show choice: -1 all, otherwise the part index (for a screenshot)."),
      QStringLiteral("n"));
  parser.addOption(opts.scorePartOption);
  opts.scoreKeyOption = QCommandLineOption(
      QStringLiteral("score-key"),
      QStringLiteral("Score tab Key control: 0 none, 1 auto (for a screenshot)."),
      QStringLiteral("n"));
  parser.addOption(opts.scoreKeyOption);
  opts.scoreDensityOption = QCommandLineOption(
      QStringLiteral("score-density"),
      QStringLiteral("Score tab Density: 0 Compact, 1 Normal, 2 Spacious (for a screenshot)."),
      QStringLiteral("n"));
  parser.addOption(opts.scoreDensityOption);
  opts.scoreResolutionOption = QCommandLineOption(
      QStringLiteral("score-resolution"),
      QStringLiteral("Score tab Rhythm Resolution: 4 = 1/4 (normal), 8 = 1/8 (2x), 16 = 1/16 (4x), 2 = 1/2."),
      QStringLiteral("n"));
  parser.addOption(opts.scoreResolutionOption);
  opts.rackTabOption = QCommandLineOption(
      QStringLiteral("rack-tab"),
      QStringLiteral("Select a 0-based effect rack tab (0 Main, 1..N inserted effects)."),
      QStringLiteral("n"));
  parser.addOption(opts.rackTabOption);
  opts.trackerExpandOption = QCommandLineOption(
      QStringLiteral("tracker-expand"),
      QStringLiteral("Open the Tracker tab with chord expansion ON, for a headless check."));
  parser.addOption(opts.trackerExpandOption);
  // THE TRACKER'S CHANNEL-HEADER STATE, set before a screenshot: `<mute>:<solo>` as 1-based track numbers, 0
  // for none. The header's mute/solo marks are the ONLY thing this pane draws differently for the masks, so a
  // still image is the way to show they are drawn at all.
  opts.trackerMuteSoloOption = QCommandLineOption(
      QStringLiteral("tracker-mute-solo"),
      QStringLiteral("Mute/solo tracks for a Tracker screenshot: <mute>:<solo>, 1-based, 0 for none."),
      QStringLiteral("mute:solo"));
  parser.addOption(opts.trackerMuteSoloOption);
  opts.snapGuideOption = QCommandLineOption(
      QStringLiteral("snap-guide"),
      QStringLiteral("Draw the snapped guide line at this pixel x (turns snap on), for a screenshot."),
      QStringLiteral("x"));
  parser.addOption(opts.snapGuideOption);
  opts.zoomOption = QCommandLineOption(QStringLiteral("zoom"),
                                QStringLiteral("Zoom the shared axis by this factor, for a headless check."),
                                QStringLiteral("factor"));
  parser.addOption(opts.zoomOption);
  opts.scrollOption = QCommandLineOption(QStringLiteral("scroll"),
                                  QStringLiteral("Scroll the timeline to this x, for a headless check."),
                                  QStringLiteral("x"));
  parser.addOption(opts.scrollOption);
  opts.newSongOption = QCommandLineOption(
      QStringLiteral("new-song"),
      QStringLiteral("Create a new song: <driver>:<tracks>, e.g. ff7:16. For a headless check."),
      QStringLiteral("spec"));
  parser.addOption(opts.newSongOption);
  // WHICH DRIVER THE SESSION IS IN, WITHOUT THE MODAL. The Song Info pane's "Current Driver System" change
  // is otherwise reachable only by clicking through a dialog, so "do the mapping modal's OUTPUT suggestions
  // follow the currently opened output driver" could not be measured at all -- the user's own report. This
  // runs the SAME write the accepted dialog runs (`MainWindow::setOutputDriverForCheck` -> `onDriverChange`),
  // and it is applied BEFORE any song is opened so the catalogue the import resolves is the one in force.
  opts.outputDriverOption = QCommandLineOption(
      QStringLiteral("output-driver"),
      QStringLiteral("Put this driver in force for the run (e.g. ff5), as the Song Info pane's change does."),
      QStringLiteral("id"));
  parser.addOption(opts.outputDriverOption);
  // THE CHANGE BUTTON'S ORDER, WITH THE SONG ALREADY OPEN. `--output-driver` runs before the load, so a load
  // re-derives the target from the source; the user's own move is the other order, and that order is the one
  // that rebuilds the session instrument model (`onDriverChange`). Paired with `--report`/`--screenshot` this
  // makes "what does the Instruments tab say after I switch to Impulse Tracker" a measurement.
  opts.driverChangeOption = QCommandLineOption(
      QStringLiteral("driver-change"),
      QStringLiteral("After the song loads, change the output driver to this id through the same path the "
                     "Song Info pane's Change button runs (a headless check seam)."),
      QStringLiteral("id"));
  parser.addOption(opts.driverChangeOption);
  // THE DRIVER-BASE DOCUMENT for a non-FF7 export (docs/83 §6): FF8 composes around the user's
  // ff8.psflib, FF9 around any real FF9 document's 0xF0000 driver prefix. Required by the export
  // check for ff8/ff9, ignored by ff7.
  opts.driverBaseOption = QCommandLineOption(
      QStringLiteral("driver-base"),
      QStringLiteral("Driver-base document for a non-FF7 PSF export (FF9 .psf or ff8.psflib)."),
      QStringLiteral("path"));
  parser.addOption(opts.driverBaseOption);
  // Exit by itself after N milliseconds.
  //
  // THIS EXISTS BECAUSE ITS ABSENCE MADE EVERY SMOKE TEST HANG. `--rail`, `--track` and `--report` only
  // configure a GUI; the app then runs until someone closes the window, so any command that launched it
  // could never return and looked like a stuck background job. A check that needs the app to run must be
  // able to say when it is done.
  opts.exitAfterOption = QCommandLineOption(
      QStringLiteral("exit-after"),
      QStringLiteral("Quit after this many milliseconds (for a smoke test)."),
      QStringLiteral("ms"));
  parser.addOption(opts.exitAfterOption);
  opts.restoreOption = QCommandLineOption(
      QStringLiteral("restore-session"),
      QStringLiteral("Restore previous session after hot-reload restart."));
  parser.addOption(opts.restoreOption);
  // Open the Nth song in the folder partway through the run, as if it had been clicked in the sidebar.
  opts.songSwitchOption = QCommandLineOption(QStringLiteral("song"),
                                      QStringLiteral("Open the Nth song in the folder at 900ms (for checks)."),
                                      QStringLiteral("n"));
  parser.addOption(opts.songSwitchOption);
  // START A SONG LIST PREVIEW, so the VU meters can be photographed while a preview is playing (the user,
  // 2026-11-03: "Is there a way to make the VU meters play when a song is previewing?"). The preview runs
  // through the Songs tab's own Preview button - the shipped `previewPlayRequested` connection - not through
  // the slot behind it, so the still and the readout show the path a user's click takes. Pair with
  // `--screenshot` for a picture, or `--exit-after`/`--report` for a headless run; the flag itself only
  // starts the audition.
  opts.previewSongOption = QCommandLineOption(
      QStringLiteral("preview-song"),
      QStringLiteral("Start the Songs tab's preview of the Nth folder row at 900ms, printing the channel "
                     "strip's own counts (for a screenshot/check)."),
      QStringLiteral("n"));
  parser.addOption(opts.previewSongOption);
  opts.debugVelocityOption = QCommandLineOption(
      QStringLiteral("debug-keyboard-velocity"),
      QStringLiteral("Show visual velocity meter on the instrument/sample keyboard (for debugging)."));
  parser.addOption(opts.debugVelocityOption);
  // ---- THE MUSIC / SOUND EFFECTS TABS AND ISO SOURCES (docs/124, 2026-10-22) ----
  // The tab check drives the real list surfaces, not a model: a tab that exists but does not swap the
  // catalogue would pass any core test and fail a user. Fixtures absent -> SKIP, exit 3.
  opts.songTabsOption = QCommandLineOption(
      QStringLiteral("selftest-song-tabs"),
      QStringLiteral("Open a retail NES and SNES ROM, drive the Music / Sound Effects tabs and their "
                     "catalogues through the shipping list widgets, print the rows, then exit. Exit 3 "
                     "when the ROM fixtures are absent."));
  parser.addOption(opts.songTabsOption);
  opts.isoOption = QCommandLineOption(
      QStringLiteral("iso"),
      QStringLiteral("Open a PlayStation disc image (Final Fantasy VII AKAO or a TOSE SNTp game such as "
                     "Chrono Trigger PSX, whose disc also lists its embedded SNES cartridge), list its "
                     "music and sound effects, and open the first music row headlessly (for checks)."),
      QStringLiteral("path"));
  parser.addOption(opts.isoOption);
  opts.isoSongOption = QCommandLineOption(
      QStringLiteral("iso-song"),
      QStringLiteral("With --iso, open the Nth music row instead of the first."),
      QStringLiteral("n"));
  parser.addOption(opts.isoSongOption);
  opts.isoSfxOption = QCommandLineOption(
      QStringLiteral("iso-sfx"),
      QStringLiteral("With --iso, open the Nth sound-effect row."),
      QStringLiteral("n"));
  parser.addOption(opts.isoSfxOption);
  opts.discStreamsOption = QCommandLineOption(
      QStringLiteral("disc-streams"),
      QStringLiteral("Scan a PlayStation disc image for music and sound-effect streams of every family "
                     "this build recognises (AKAO V1_0/V3.x, Sony SEQ+VAB, TOSE SNTp), over the ISO9660 "
                     "files AND the data outside them, print what is found, and exit. Works on a disc the "
                     "--iso route cannot open, and says what it carries instead of refusing."),
      QStringLiteral("path"));
  parser.addOption(opts.discStreamsOption);
  opts.nesSfxOption = QCommandLineOption(
      QStringLiteral("nes-sfx"),
      QStringLiteral("With --nes-rom, open the Nth sound effect from the Sound Effects tab."),
      QStringLiteral("n"));
  parser.addOption(opts.nesSfxOption);
  opts.snesSfxOption = QCommandLineOption(
      QStringLiteral("snes-sfx"),
      QStringLiteral("With --rom, open the Nth sound effect from the Sound Effects tab."),
      QStringLiteral("n"));
  parser.addOption(opts.snesSfxOption);
  // EXPORT EVERY DETECTED EFFECT AS A .spc, for a hardware-accurate emulator (docs/128 follow-up: the user
  // tests the converted effects outside this player). Writes into the given folder.
  opts.snesEffectsOption = QCommandLineOption(
      QStringLiteral("snes-effects"),
      QStringLiteral("With --rom <snes rom>, decode every detected sound effect, write each as a "
                     "standalone .spc into the given folder plus manifest.tsv, and report re-imports."),
      QStringLiteral("dir"));
  parser.addOption(opts.snesEffectsOption);
  // THE SELF-UPDATE SURFACE (docs/146). `--check-updates` is the headless answer used by ctest; `--update-source`
  // feeds it (and the automatic check) from a local JSON file, which is how the flow is verified before the
  // release repository exists; `--no-update-check` is the one-run opt-out. The environment variable
  // AKSEQ_NO_UPDATE_CHECK does the same opt-out for tools that cannot pass flags.
  opts.checkUpdatesOption = QCommandLineOption(
      QStringLiteral("check-updates"),
      QStringLiteral("Check the update feed, print the answer and exit without opening the window."));
  parser.addOption(opts.checkUpdatesOption);
  opts.updateSourceOption = QCommandLineOption(
      QStringLiteral("update-source"),
      QStringLiteral("Update feed URL or local JSON file (default: the packaged release's feed)."),
      QStringLiteral("source"));
  parser.addOption(opts.updateSourceOption);
  opts.noUpdateCheckOption = QCommandLineOption(
      QStringLiteral("no-update-check"),
      QStringLiteral("Do not run the automatic update check on this launch."));
  parser.addOption(opts.noUpdateCheckOption);
  opts.adaptationTestOption = QCommandLineOption(
      QStringLiteral("selftest-adaptation"),
      QStringLiteral("Verify Wii Shop SEQ_4 -> ff7 and FF7PSF/101 -> ff6 target adaptation flows (chords, tracks, RAM, audio)."));
  parser.addOption(opts.adaptationTestOption);
  parser.addPositionalArgument(QStringLiteral("song"), QStringLiteral("A .minipsf file to open."));
}

}  // namespace akseq::ui
