// 8Cetra — the command line surface (audit UI-22).
//
// main.cpp used to declare all of these inline and then have a ~900-line main() body. The options are
// data: the struct below names the surface, registerOptions() is the single place that turns it into
// QCommandLineOptions, and main() only consults the struct. Behaviour is unchanged.
#pragma once

#include <QCommandLineOption>

class QCommandLineParser;

namespace akseq::ui {

struct CommandLineOptions {
  QCommandLineOption folderOption{QStringLiteral("uninitialised")};
  QCommandLineOption romOption{QStringLiteral("uninitialised")};
  QCommandLineOption snesSongOption{QStringLiteral("uninitialised")};
  QCommandLineOption spcOption{QStringLiteral("uninitialised")};
  QCommandLineOption replaceBankOption{QStringLiteral("uninitialised")};
  QCommandLineOption nesRomOption{QStringLiteral("uninitialised")};
  QCommandLineOption nesSongOption{QStringLiteral("uninitialised")};
  QCommandLineOption exportPsfOption{QStringLiteral("uninitialised")};
  QCommandLineOption exportPsfDialogOption{QStringLiteral("uninitialised")};
  // THE USER'S SCENARIO 1 (2026-10-19): an FF7 song opened under the FF4/FF5/FF6 driver, Convert Original
  // accepted, exported to .spc. A flag: the check writes its files to `scratch/selftest-convert`.
  QCommandLineOption convertTestOption{QStringLiteral("uninitialised")};
  // APPLY "CONVERT ORIGINAL" WITHOUT THE MODAL, after the song loads and the target is in force. The MCP /
  // headless seam: with `--mcp-port` the converted session stays alive to be queried (bank, bake, snapshot).
  QCommandLineOption convertOriginalOption{QStringLiteral("uninitialised")};
  // THE OTHER HALF OF THE MAPPING MODAL'S ANSWER, WITHOUT THE MODAL. `--convert-original` drives the Convert
  // button; nothing drove ARRANGE, so the arranged state (the target's own palette substituted for the
  // source's) could not be reproduced by a script at all - which is why "an FF4 song arranged to FF6 plays its
  // samples out of tune" had no measurement to argue with. This runs the same
  // `mapLoadedSongIntoOutputTarget` the modal's accept branch runs.
  QCommandLineOption arrangeOption{QStringLiteral("uninitialised")};
  // THE MIDI IMPORT WITHOUT A DIALOG. File > Import MIDI needs a native file picker and then the optimization
  // modal, so the import path had NO headless harness at all (docs/153 §153.11e item 6 said so in as many
  // words) — and a user report (2026-11-03: after loading a PSF, importing a MIDI played nothing and the
  // sequence screen showed the previous song) could not be reproduced or gated. This runs the same
  // analyse → convert (recommended choices) → adopt sequence the modal's Import button runs, and leaves the
  // session alive for `--mcp-port`/`--screenshot`/`--exit-after`. It is scheduled after `--new-song`'s own
  // timer so the reported order (song loaded, then New Song, then import) is reproducible in one launch.
  QCommandLineOption importMidiOption{QStringLiteral("uninitialised")};
  QCommandLineOption consolidateToOption{QStringLiteral("uninitialised")};
  QCommandLineOption nesNotesOption{QStringLiteral("uninitialised")};
  QCommandLineOption mcpPortOption{QStringLiteral("uninitialised")};
  QCommandLineOption reverbBankOption{QStringLiteral("uninitialised")};
  QCommandLineOption snesModalOption{QStringLiteral("uninitialised")};
  QCommandLineOption dividersOption{QStringLiteral("uninitialised")};
  QCommandLineOption nesImportOption{QStringLiteral("uninitialised")};
  QCommandLineOption songListPreviewOption{QStringLiteral("uninitialised")};
  // THE SNES PREVIEW == SEQUENCER CHECK (2026-11-15, the user's "they should be exactly the same"): opens each SNES
  // fixture as a session, drives the SHIPPED Songs-tab preview for its row, and requires the two engines to agree on
  // the plan, the sample join, the tempo and the echo state. Shipped as a flag as well as a ctest gate so the
  // PACKAGED binary can prove the property the user hears (AGENTS.md §5: verify the binary the user runs).
  QCommandLineOption snesParityOption{QStringLiteral("uninitialised")};
  // THE NINTENDO 64 ROUTE (docs/165-170, 2026-11-09): the loader-built set image is the product's open path,
  // so it gets the same headless entry point every other family has — the source path (a ROM, an extracted
  // set directory, or an N64S set image), the member index, and the open-route self-test that drives the
  // shipping functions against the `AKSEQ_N64_DIR` fixtures.
  QCommandLineOption n64RomOption{QStringLiteral("uninitialised")};
  QCommandLineOption n64SongOption{QStringLiteral("uninitialised")};
  QCommandLineOption n64TestOption{QStringLiteral("uninitialised")};
  QCommandLineOption loadingProgressSelfTestOption{QStringLiteral("uninitialised")};
  // THE GAMECUBE / WII JAUDIO OPEN ROUTE (2026-11-14, docs/194/195): the loader-built GCJ1 set image or
  // an extracted GameCube tree, plus the member index. Same shipping body the Open picker calls.
  QCommandLineOption gcSetOption{QStringLiteral("uninitialised")};
  QCommandLineOption gcSongOption{QStringLiteral("uninitialised")};
  // THE CATALOGUE LISTING (2026-11-16): with --gc-set, print every song title with its 0-based index
  // and exit, so a script can pick the `--gc-song` value (see command_line.cpp).
  QCommandLineOption gcSongsOption{QStringLiteral("uninitialised")};
  // THE MIDI/SF2 EXPORT WITHOUT A DIALOG (2026-11-16, the --export-psf seam's pattern): writes
  // `<stem>.mid` + `<stem>.sf2` for whatever song is loaded, so what the export actually CONTAINS is
  // checkable by a script.
  QCommandLineOption exportMidSf2Option{QStringLiteral("uninitialised")};
  // THE CENTRAL FORMAT, DUMPED (2026-11-16). The MIDI/SF2 export reads the session's hub document, so a check
  // that says the files are right has to be able to read the same hub: this writes it as HUB0 JSON, the exact
  // payload a `.8ct` project stores. A file the export cannot be compared against is a file nobody verified.
  QCommandLineOption exportHubOption{QStringLiteral("uninitialised")};
  // THE .it EXPORT WITHOUT A DIALOG (2026-12-03, the --export-psf seam's pattern): runs the same
  // `exportItModule` the Export dialog's module target calls, so the shipped route - and the source driver it
  // hands the writer - is checkable from a script (docs/220 §6d).
  QCommandLineOption exportItOption{QStringLiteral("uninitialised")};
  QCommandLineOption gcEngineReportOption{QStringLiteral("uninitialised")};
  // THE SAMPLE-AUDITION CHECK (2026-11-14, docs/194 §194.11 item 5): with --gc-set, audition one row of the
  // Samples tab through the shipping audition path (the same one the keyboard strip triggers) and report
  // whether the sandbox renderer is playing and how loud the rendered audio is.
  QCommandLineOption gcAuditionSampleOption{QStringLiteral("uninitialised")};
  // THE "OPEN GROUP" BUTTON, PRESSED (2026-12-06): with --gc-set, click the Song Info pane's own button so the
  // shipped wiring (button -> groupOpenRequested -> openWiiGroup) is what runs, and print what the session holds
  // afterwards. A screenshot proves the button is offered; this proves it OPENS the group.
  QCommandLineOption gcOpenGroupOption{QStringLiteral("uninitialised")};
  // THE RECENT ENTRY'S GROUP RESTORE, PRESSED (2026-12-07): with --gc-set, open the group through the
  // modal's real button, round-trip the recorded entry through the settings writer/parser, then invoke
  // `openRecentSongEntry` — the function the File > Open Recent > Songs menu calls — and require the
  // consolidated group, not the member document, to be what came back.
  QCommandLineOption gcOpenGroupRecentOption{QStringLiteral("uninitialised")};
  // CLICK A RECENT ENTRY AS THE MENU DOES (2026-12-07): with an entry number N, read the recents from the
  // active settings file (AKSEQ_SETTINGS_FILE names a private copy for a check run), run the menu's own
  // restore body on entry N, and print what the session holds afterwards.
  QCommandLineOption recentClickOption{QStringLiteral("uninitialised")};
  // THE COLLIDING-LABEL MENU, PRINTED (2026-12-07): with this flag the recents menu is rebuilt around
  // two entries whose labels are identical across two sources and its row texts are printed, so a check
  // can require them to be distinguishable.
  QCommandLineOption recentMenuLabelsOption{QStringLiteral("uninitialised")};
  // THE PLAYSTATION NON-AKAO IMPORT ROUND'S headless integration check (2026-10-20, docs/100-105): opens
  // one document per family through the same `openSong` path a Song List click uses, and asserts the
  // session state the user's imports depend on (source driver id, notes, sample bank, default ff9 target).
  QCommandLineOption psxImportTestOption{QStringLiteral("uninitialised")};
  // THE INDIVIDUAL SPC/PSF FILE CHECK (docs/108): a lone FF4 snapshot, a self-contained PSF and a PSF
  // whose `_lib` is missing, driven through the shipping load paths; it asserts the song, the bank built
  // from the file, and the status-bar notice.
  QCommandLineOption individualTestOption{QStringLiteral("uninitialised")};
  QCommandLineOption playOption{QStringLiteral("uninitialised")};
  QCommandLineOption reportOption{QStringLiteral("uninitialised")};
  QCommandLineOption editTestOption{QStringLiteral("uninitialised")};
  // THE EDIT-TIME AUDIO SEAM (docs/161): runs the device callback itself across a real note edit and reports
  // the PCM seam — the stream gap, the sample that got cut, and the step against the music's own baseline.
  // The click the user reported lives only in the audio, so the check that verifies its fix has to measure
  // audio: this is the one flag that does.
  QCommandLineOption editAudioTestOption{QStringLiteral("uninitialised")};
  // The `.8CT` project round-trip through the SAME session helpers File > Save/Open use, without a file
  // dialog: save the loaded song to a temp project, reload it, adopt it, then remove the file (docs/155/156).
  QCommandLineOption projectTestOption{QStringLiteral("uninitialised")};
  QCommandLineOption recoveryTestOption{QStringLiteral("uninitialised")};
  QCommandLineOption adaptationTestOption{QStringLiteral("uninitialised")};
  QCommandLineOption uiTestOption{QStringLiteral("uninitialised")};
  QCommandLineOption localeOption{QStringLiteral("uninitialised")};
  QCommandLineOption stringsOption{QStringLiteral("uninitialised")};
  QCommandLineOption transportOption{QStringLiteral("uninitialised")};
  QCommandLineOption mmlClickOption{QStringLiteral("uninitialised")};
  QCommandLineOption spanOption{QStringLiteral("uninitialised")};
  // THE HEX VIEWER (docs/89): its self-test, and the two ways to put a real byte under the selection before a
  // screenshot. Separate from `--screenshot` because the photograph is taken by a timer and the selection has
  // to exist before it fires.
  QCommandLineOption hexTestOption{QStringLiteral("uninitialised")};
  QCommandLineOption hexShowOption{QStringLiteral("uninitialised")};
  QCommandLineOption hexNoteOption{QStringLiteral("uninitialised")};
  QCommandLineOption shotOption{QStringLiteral("uninitialised")};
  QCommandLineOption shotDelayOption{QStringLiteral("uninitialised")};
  QCommandLineOption shotDialogOption{QStringLiteral("uninitialised")};
  QCommandLineOption trackOption{QStringLiteral("uninitialised")};
  QCommandLineOption railOption{QStringLiteral("uninitialised")};
  // docs/175 WP-I: select a 1-based sample row on the Samples page, so the PWM Pulse group can be
  // photographed for a headless check (it exists only while the PWM row itself is selected).
  QCommandLineOption sampleOption{QStringLiteral("uninitialised")};
  // docs/221: select a 1-based instrument row on the Instruments page for a headless check, so a
  // screenshot can show that instrument's tracker envelopes.
  QCommandLineOption instrumentOption{QStringLiteral("uninitialised")};
  QCommandLineOption envelopeOption{QStringLiteral("uninitialised")};
  // THE SCORE TAB'S HEADLESS REPORT (docs/149): prints the page's own layout facts (systems, staves, notes,
  // rests, annotations, meter state) for the loaded song and exits. A page can look plausible in a screenshot
  // and still have dropped a note; this is the number side of that check.
  QCommandLineOption scoreReportOption{QStringLiteral("uninitialised")};
  // THE SCORE TAB'S PRINT PATH WITHOUT A DIALOG: renders the sheets to a PDF and reports how many the layout
  // asked for, so the PDF's page count is a number a check can compare with `sheets=`. Added after the owner
  // printed a whole song onto one page (2026-10-28); printing had to become measurable.
  QCommandLineOption scorePrintPdfOption{QStringLiteral("uninitialised")};
  // The Score header bar's two choices, for a headless screenshot/check: grouping 0/1/2 and the part list's
  // data value (-1 = all). Without these the part chooser could only be exercised by a mouse.
  QCommandLineOption scoreGroupOption{QStringLiteral("uninitialised")};
  QCommandLineOption scorePartOption{QStringLiteral("uninitialised")};
  // Score Key control: 0 none, 1 auto (estimated signature), for a screenshot.
  QCommandLineOption scoreKeyOption{QStringLiteral("uninitialised")};
  // Score Density control: 0 Compact (space=5.0), 1 Normal (space=7.0), 2 Spacious (space=9.5).
  QCommandLineOption scoreDensityOption{QStringLiteral("uninitialised")};
  // Score Rhythm Resolution control (Cakewalk-style time multiplier): 4 = 1/4 (normal), 8 = 1/8 (2x), 16 = 1/16 (4x), 2 = 1/2 (1/2x).
  QCommandLineOption scoreResolutionOption{QStringLiteral("uninitialised")};
  QCommandLineOption rackTabOption{QStringLiteral("uninitialised")};
  // THE TRACKER'S CHORD EXPANSION, for a before/after screenshot: the collapsed grid and the expanded one
  // differ only in what the cells say, which a single still cannot show.
  QCommandLineOption trackerExpandOption{QStringLiteral("uninitialised")};
  // Mute/solo tracks for a Tracker screenshot (`<mute>:<solo>`, 1-based, 0 = none), so the channel headers'
  // marks can be photographed: they are the only pixel difference the masks make in this pane.
  QCommandLineOption trackerMuteSoloOption{QStringLiteral("uninitialised")};
  // The snapped guide line, for a screenshot: snap on, and every pane's guide at this pixel x.
  QCommandLineOption snapGuideOption{QStringLiteral("uninitialised")};
  QCommandLineOption zoomOption{QStringLiteral("uninitialised")};
  QCommandLineOption scrollOption{QStringLiteral("uninitialised")};
  QCommandLineOption newSongOption{QStringLiteral("uninitialised")};
  QCommandLineOption outputDriverOption{QStringLiteral("uninitialised")};
  // THE CHANGE BUTTON IN THE SONG INFO PANE, WITHOUT THE MODAL, AND AFTER A SONG IS LOADED.
  //
  // WHY IT IS A SEPARATE FLAG FROM `--output-driver`. That one is applied BEFORE any song loads, which is the
  // right seam for "encode this song with that writer" - but a load re-derives its target from the source, and
  // the order a user actually takes is the opposite one: open the song, then Change the output driver. That
  // order runs `onDriverChange`, which rebuilds the session's instrument model and refreshes every pane, and
  // those are exactly the surfaces the 2026-11-21 report names ("converting a Twilight Princess song to
  // Impulse Tracker and all the instrument names are using FF7 instruments"). Nothing could drive it headlessly.
  QCommandLineOption driverChangeOption{QStringLiteral("uninitialised")};
  // THE USER'S OWN DRIVER-BASE DOCUMENT for a non-FF7 PSF export (an FF9 .psf's 0xF0000 prefix
  // or an ff8.psflib). A check must name the copy it used; the build never ships one.
  QCommandLineOption driverBaseOption{QStringLiteral("uninitialised")};
  QCommandLineOption exitAfterOption{QStringLiteral("uninitialised")};
  QCommandLineOption restoreOption{QStringLiteral("uninitialised")};
  QCommandLineOption songSwitchOption{QStringLiteral("uninitialised")};
  // START THE SONG LIST'S PREVIEW OF FOLDER ROW n, through the Songs tab's own Preview button, so the VU
  // meters can be photographed and read back while a preview is actually playing (the user, 2026-11-03:
  // "Is there a way to make the VU meters play when a song is previewing?"). No existing flag starts one,
  // and a still needs the preview to be running when the screenshot timer fires.
  QCommandLineOption previewSongOption{QStringLiteral("uninitialised")};
  QCommandLineOption debugVelocityOption{QStringLiteral("uninitialised")};
  // ---- the Music / Sound Effects tabs and ISO disc sources (docs/124, 2026-10-22) ----
  // THE TAB CHECK: opens a retail NES and SNES ROM through the shipping load paths, then drives the
  // Music / Sound Effects tabs through their real QTabBar and asserts the catalogue, the active kind and
  // the selection agree with what the lists show. A SKIP (not a FAIL) when the fixtures are absent.
  QCommandLineOption songTabsOption{QStringLiteral("uninitialised")};
  // A DISC IMAGE, opened the way the File picker's `.iso` route opens it: scan, list, and (headless) open
  // a row. `--iso-song N` / `--iso-sfx N` choose it; the default is the first music row.
  QCommandLineOption isoOption{QStringLiteral("uninitialised")};
  QCommandLineOption isoSongOption{QStringLiteral("uninitialised")};
  QCommandLineOption isoSfxOption{QStringLiteral("uninitialised")};
  // THE DISC STREAM SURVEY, WITHOUT THE WINDOW (2026-11-15, docs/201). Prints what an image carries for
  // every family this build can recognise -- AKAO V1_0 / V3.x, Sony SEQ+VAB, TOSE SNTp -- over the ISO9660
  // files AND the user-data space outside them, then exits. It is the answer to "will my PlayStation ISO
  // work?" for a disc the router cannot open: the scan names what is there instead of refusing silently.
  QCommandLineOption discStreamsOption{QStringLiteral("uninitialised")};
  // THE SOUND-EFFECT ROWS OF THE CARTRIDGE SOURCES, drivable without a mouse: with `--nes-rom N`,
  // `--nes-sfx K` opens effect K; with `--rom`, `--snes-sfx K` opens effect K. They exist so the new
  // tab's decode path is reachable by a check, not only by a click.
  QCommandLineOption nesSfxOption{QStringLiteral("uninitialised")};
  QCommandLineOption snesSfxOption{QStringLiteral("uninitialised")};
  // EVERY DETECTED SNES SOUND EFFECT AS A .spc (2026-10-22, docs/128 follow-up): with `--rom`, decode the
  // ROM's effects through the Effects-tab entry point, write each into the app's supplied reference
  // snapshot with the game's own writer, and put `<driver>_sfx_NNN.spc` + manifest.tsv in this folder.
  QCommandLineOption snesEffectsOption{QStringLiteral("uninitialised")};
  // ---- the self-updater's CLI surface (docs/146) ----
  // `--check-updates` answers the feed question and exits before the window exists: the ctest uses it, and so
  // can a support script. `--update-source` points the check at a local JSON feed or any URL, which is how the
  // whole flow is testable before the release repository is public. `--no-update-check` suppresses the automatic
  // launch check for one run. (`--apply-update` is deliberately NOT declared here: the swapper reads raw argv
  // before QApplication exists, because it must not construct a GUI.)
  QCommandLineOption checkUpdatesOption{QStringLiteral("uninitialised")};
  QCommandLineOption updateSourceOption{QStringLiteral("uninitialised")};
  QCommandLineOption noUpdateCheckOption{QStringLiteral("uninitialised")};
};

// Adds every option and the positional SONG argument to `parser`.
void registerOptions(QCommandLineParser& parser, CommandLineOptions& opts);

}  // namespace akseq::ui
