// The Qt 6 desktop shell — thin entry point (docs/archive/17-qt-migration-plan.md).
//
// This file is deliberately small. Everything it used to do — opening the window, laying out the
// regions, loading a song — now belongs to MainWindow in shell.cpp, which is the point of the
// migration: the Win32 version had all of this in a 9,883-line main.cpp.

#include "shell.h"
#include "fm_to_sample_dialog.h"
#include "akseq/archive/archive_reader.h"
#include "io_dialogs.h"  // songPath: a CLI path argument is a QString, and path() must not narrow it
#include "akseq/config/settings.h"
#include "akseq/config/instrument_catalog.h"
#include "akseq/codec/psx/disc_streams.h"  // --disc-streams: the survey, before the window exists
#include "akseq/loc/loc.h"
#include "mcp/akseq_debug_seams.h"
#include "mcp/akseq_mcp.h"
#include "theme.h"
#include "command_line.h"
#include "akseq/update/http_client.h"
#include "akseq/update/update_feed.h"
#include "akseq/update/update_install.h"
#include "akseq/update/update_state.h"

#include <QApplication>
#include <QAbstractItemView>
#include <QComboBox>
#include <QCommandLineParser>
#include <QFile>
#include <QIcon>
#include <QStatusBar>
#include <QStyleFactory>
#include <QTabWidget>
#include <QTimer>

#include <cstdio>
#include "akseq/version.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

// THE UPDATER'S OWN MODE (docs/146).
//
// When an update is applied, `spawnSwapper` copies THIS executable to %TEMP% and starts it with
// `--apply-update`. That copy does its filesystem work and exits: it must not construct a QApplication, must
// not open a window, and must not depend on the Qt runtime being resolvable from %TEMP%. So this scan happens
// on raw argv before the QApplication line, and the paths travel in a UTF-8 JSON file beside the copy (a
// non-ASCII %TEMP% path would be mangled by the narrow argv CreateProcess receives).
bool hasApplyUpdateArgument(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (argv[i] != nullptr && std::strcmp(argv[i], "--apply-update") == 0) return true;
  }
  return false;
}

int runSwapperMode() {
  akseq::update::ApplyRequest request;
  std::string detail;
  const std::filesystem::path config = akseq::update::swapperConfigPathForCurrentExe();
  if (!akseq::update::readSwapperConfig(config, &request, &detail)) {
    akseq::update::appendUpdateLog(akseq::update::resolveUpdatePaths().logFile,
                                   "swapper: cannot read its configuration: " + detail);
    return 1;
  }
  const akseq::update::ApplyResult result = akseq::update::applyUpdate(request);
  if (!result.detail.empty()) akseq::update::appendUpdateLog(request.logFile, "swapper: " + result.detail);
  return result.ok ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  // Never search the current working directory for DLLs (prevents CWD DLL hijacking).
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
#endif
  // BEFORE QApplication, deliberately. See runSwapperMode.
  if (hasApplyUpdateArgument(argc, argv)) return runSwapperMode();

  QApplication app(argc, argv);
#ifdef Q_OS_MACOS
  // macOS Aqua QMacStyle elides QTabBar tabs and uses FieldsStayAtSizeHint / native combo heights
  // that clash with our dark QSS; Fusion matches the Windows layout geometry across all dialogs.
  QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
#endif
  // THE APPLICATION IS 8CETRA. "We called this Cetra, why is it called Akao sequencer?" — AKAO is the FORMAT the
  // songs are in; the program is 8Cetra. The window title in `ui/shell.cpp` says the same name, which is why
  // both carry this comment: two strings, one product name.
  //
  // THE 8 IS AN OCTAVE MARK, not a version number or a count — hence `8Cetra` and not `Cetra 8`. It is a
  // musical pun and the user's own choice of spelling, so it is written exactly as they gave it.
  QApplication::setApplicationName(QStringLiteral("8Cetra"));
  QApplication::setOrganizationName(QStringLiteral("8Cetra"));
  QApplication::setApplicationVersion(QString::fromUtf8(akseq::version::kDisplayString));

  // The application desktop icon: embedded via Qt resource and Windows .rc, with fallback to exe directory.
  QIcon appIcon(QStringLiteral(":/app/8Cetra.ico"));
  if (appIcon.isNull()) {
    const QString beside = QCoreApplication::applicationDirPath() + QStringLiteral("/8Cetra.ico");
    if (QFile::exists(beside)) appIcon = QIcon(beside);
  }
  if (!appIcon.isNull()) {
    QApplication::setWindowIcon(appIcon);
  }

  QCommandLineParser parser;
  parser.setApplicationDescription(QStringLiteral("8Cetra — Akao Sequencer"));
  parser.addHelpOption();
  parser.addVersionOption();
  akseq::ui::CommandLineOptions opts;
  akseq::ui::registerOptions(parser, opts);
  parser.process(app);

  // THE HEADLESS UPDATE CHECK (docs/146). Runs before the window is constructed: the ctest and a support script
  // need a deterministic textual answer, not GUI startup. Exit codes are the contract (stdout is a WIN32
  // subsystem binary's, so a check must not depend on capturing it): 0 = a newer version is available,
  // 3 = up to date (or the release is filtered out by the channel), 2 = the check itself failed.
  if (parser.isSet(opts.checkUpdatesOption)) {
    const std::string sourceOverride = parser.value(opts.updateSourceOption).toStdString();
    const akseq::update::UpdatePaths paths = akseq::update::resolveUpdatePaths();
    std::string gateError;
    const akseq::update::ReleaseGate gate = akseq::update::readReleaseGate(paths.appDir, &gateError);
    std::string source = sourceOverride;
    const bool allowPrerelease = gate.channel == "beta";
    if (source.empty()) {
      if (!gate.enabled) {
        std::printf("update-check: FAIL no release gate beside the executable (%s)\n", gateError.c_str());
        std::fflush(stdout);
        return 2;
      }
      source = akseq::update::effectiveFeedUrl(gate);
    }
    std::string body;
    std::string fetchError;
    const akseq::update::HttpOutcome fetched =
        akseq::update::fetchText(source, akseq::update::kMaxFeedBytes, &body, &fetchError);
    if (fetched != akseq::update::HttpOutcome::Ok) {
      std::printf("update-check: FAIL %s\n", fetchError.c_str());
      std::fflush(stdout);
      return 2;
    }
    akseq::update::ReleaseInfo release;
    std::string feedError;
    if (!akseq::update::parseReleaseFeed(body, &release, &feedError)) {
      std::printf("update-check: FAIL %s\n", feedError.c_str());
      std::fflush(stdout);
      return 2;
    }
    const akseq::update::Version current = akseq::update::currentVersion();
    const akseq::update::UpdateDecision decision =
        akseq::update::decideUpdate(current, release, allowPrerelease, std::string_view());
    std::printf("update-check: current=%s feed=%s decision=%s available=%s\n",
                current.display().c_str(), source.c_str(), akseq::update::decisionName(decision),
                release.version.display().c_str());
    const akseq::update::ReleaseAsset* zip = release.zipAsset();
    if (zip != nullptr) std::printf("update-check: package=%s\n", zip->url.c_str());
    std::fflush(stdout);
    return decision == akseq::update::UpdateDecision::Newer ? 0 : 3;
  }


  // ⚠ THE LOCALE IS SET BEFORE THE WINDOW IS CONSTRUCTED — which is what the comment below always CLAIMED and
  // what the code did not do: `MainWindow window;` came first, so every label had already been resolved in the
  // default language by the time `--locale` was read. That is why `--locale ja --report` printed English field
  // labels, and it is the same ordering mistake a persisted language setting would have hidden: the flag looked
  // like it worked while the window ignored it.
  if (parser.isSet(opts.localeOption)) {
    const QString code = parser.value(opts.localeOption).trimmed().toLower();
    akseq::loc::setLocale(code.startsWith(QStringLiteral("ja")) ? akseq::loc::Locale::Japanese
                                                               : akseq::loc::Locale::English);
  }

  // THE INSTRUMENT CATALOGUE FOLLOWS THE EXECUTABLE, NOT THE WORKING DIRECTORY
  // (config/instrument_catalog.h). A portable copy is normally launched by double-click, whose working
  // directory IS the exe's folder, but a shortcut, a debugger or a check can start it elsewhere.
  // Registering the exe's folder and its parents means `library/banks/` — where the per-game definitions
  // now live, inside the portable library repository — shipped beside `8Cetra.exe`, is found either way.
  // The pre-2026-11-13 top-level `instruments/` folder is still registered as a legacy fallback so an
  // older portable copy keeps working. This happens BEFORE the window is constructed because the window
  // loads the FF7 articulation names in its own startup and those come from the same folder.
  {
    std::vector<std::filesystem::path> catalogDirs;
    std::filesystem::path dir = akseq::ui::songPath(QCoreApplication::applicationDirPath());
    for (int depth = 0; depth < 4 && !dir.empty(); ++depth) {
      catalogDirs.push_back(dir / "library" / "banks");
      catalogDirs.push_back(dir / "instruments");  // legacy location (pre-2026-11-13 copies)
      const std::filesystem::path parent = dir.parent_path();
      if (parent == dir) break;
      dir = parent;
    }
    akseq::config::setInstrumentCatalogSearchDirs(std::move(catalogDirs));
  }

  // ---- THE DISC STREAM SURVEY (2026-11-15, docs/201), BEFORE THE WINDOW EXISTS ----------------------
  //
  // The answer to "will my PlayStation ISO work?" for a disc the `--iso` router cannot open: scan the image
  // for every family signature this build knows (the ISO9660 files AND the data outside them) and print
  // what is there. It runs before `MainWindow` for the same reason the update check does: a support run
  // must get a deterministic textual answer without a GUI, and the survey is core code with no state.
  // Exit codes: 0 = the image was read (even with zero streams; the detail says what was walked),
  // 1 = the image itself could not be read (not ISO9660, unreadable extent).
  if (parser.isSet(opts.discStreamsOption)) {
    const std::string shownPath = parser.value(opts.discStreamsOption).toStdString();
    auto scanned =
        akseq::codec::psx::scanDiscStreams(akseq::ui::songPath(parser.value(opts.discStreamsOption)));
    if (!scanned.ok()) {
      std::fprintf(stderr, "disc-streams: %s: %s\n",
                   akseq::base::codeName(scanned.error.code), scanned.error.detail.c_str());
      return 1;
    }
    const auto hex = [](std::uint64_t value) {
      char buffer[24];
      std::snprintf(buffer, sizeof(buffer), "0x%llX", static_cast<unsigned long long>(value));
      return std::string(buffer);
    };
    std::printf("disc-streams: %s\n", shownPath.c_str());
    std::printf("detail: %s\n", scanned.value.detail.c_str());
    for (const auto& stream : scanned.value.streams) {
      const std::string where = (stream.carrier.empty() ? std::string("raw ") : stream.carrier + " ") +
                                "+" + hex(stream.offset) + " (" + hex(stream.bytes) + " bytes)";
      std::printf("  %-6s %-9s %-28s %s\n", stream.playable ? "play" : "detect",
                  akseq::codec::psx::discStreamFamilyId(stream.family), stream.label.c_str(),
                  where.c_str());
      if (!stream.note.empty()) std::printf("         note: %s\n", stream.note.c_str());
    }
    std::printf("%zu stream(s)\n", scanned.value.streams.size());
    std::fflush(stdout);
    return 0;
  }

  akseq::ui::MainWindow window;

  // THE SERVER IS STOPPED ON EVERY EXIT PATH, not only the clean one (2026-11-12, the io-driver audit;
  // measured on the shipped 0.8.8 exe: `--spc <refused image>` printed its refusal sentence and then
  // crash-exited 0xC0000409 — the same FAST_FAIL the 2026-10-22 settings-driven crash below documents,
  // because the `aboutToQuit` connection fires only when `app.exec()`'s loop runs to a quit, and an
  // early `return 1` from main — any refused CLI load, any argument error — skips `exec()` entirely,
  // leaving the listener thread alive into process teardown). The MCP listener can already be running
  // here: the window's constructor starts it from the settings switch. `stop()` is a no-op when nothing
  // is running, so this guard and the `aboutToQuit` connect below are both unconditional and idempotent.
  struct McpStopOnAnyExit {
    ~McpStopOnAnyExit() { akseq::mcp::stop(); }
  } mcpStopOnAnyExit;

  if (parser.isSet(opts.debugVelocityOption)) {
    window.setShowKeyboardVelocityMeter(true);
  }

  // A persisted choice is honoured when no flag overrides it. It is read AFTER the flag and BEFORE the window
  // for the same ordering reason; without a settings file this is a no-op, which is the normal first run.
  if (!parser.isSet(opts.localeOption)) {
    for (const std::filesystem::path& candidate : akseq::ui::settingsCandidatesForStartup()) {
      std::error_code ec;
      if (!std::filesystem::exists(candidate, ec)) continue;
      auto loaded = akseq::config::loadSettings(candidate);
      if (!loaded.ok()) continue;
      if (loaded.value.locale == "ja") akseq::loc::setLocale(akseq::loc::Locale::Japanese);
      break;
    }
  }

  if (parser.isSet(opts.folderOption)) {
    window.setSongFolder(akseq::ui::songPath(parser.value(opts.folderOption)));
  }

  // THE SESSION'S DRIVER, BEFORE ANY SONG. Printed because the measurement this exists for is "which catalogue
  // did the mapping modal resolve", and a run that silently ignored the flag would otherwise look identical
  // to one that honoured it. An unknown or non-`Current` id is refused here rather than half-applied.
  if (parser.isSet(opts.outputDriverOption)) {
    const QString wanted = parser.value(opts.outputDriverOption).trimmed();
    const std::string inForce = window.setOutputDriverForCheck(wanted);
    if (inForce.empty() || inForce != wanted.toStdString()) {
      std::fprintf(stderr, "--output-driver: '%s' is not a driver this build can run\n",
                   wanted.toUtf8().constData());
      return 1;
    }
    std::printf("output-driver: %s in force\n", inForce.c_str());
  }

  // THE DRIVER-BASE DOCUMENT for a non-FF7 PSF export (docs/83 §6). Applied after the driver so the check
  // names the copy it used; ignored by the FF7 host-image path.
  if (parser.isSet(opts.driverBaseOption)) {
    window.setOutputDriverBaseForCheck(parser.value(opts.driverBaseOption));
  }

  // THE MAPPING MODAL'S CONSOLIDATION ANSWER, headless: `--consolidate-to N` applies the same budget
  // the accepted modal returns, before a `--convert-original` and the export, so a script can measure
  // the consolidated path (and its writer loops) without clicking.
  if (parser.isSet(opts.consolidateToOption)) {
    window.setSnesConsolidateForCheck(parser.value(opts.consolidateToOption).toInt());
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
                        parser.isSet(opts.editAudioTestOption) ||
                        parser.isSet(opts.projectTestOption) ||
                        parser.isSet(opts.recoveryTestOption) ||
                        parser.isSet(opts.adaptationTestOption) ||
                        parser.isSet(QStringLiteral("mml-click")) ||
                        parser.isSet(QStringLiteral("mml-spans")) ||
                        parser.isSet(QStringLiteral("selftest-reverb-bank")) ||
                        parser.isSet(QStringLiteral("selftest-snes-modal")) ||
                        parser.isSet(QStringLiteral("selftest-mapping-matrix")) ||
                        parser.isSet(QStringLiteral("selftest-dividers")) ||
                        parser.isSet(QStringLiteral("selftest-nes-import")) ||
                        parser.isSet(QStringLiteral("selftest-songlist-preview")) ||
                        parser.isSet(opts.previewSongOption) ||
                        parser.isSet(opts.psxImportTestOption) ||
                        parser.isSet(opts.individualTestOption) ||
                        parser.isSet(QStringLiteral("selftest-convert")) ||
                        parser.isSet(QStringLiteral("convert-original")) ||
                        parser.isSet(opts.importMidiOption) ||
                        parser.isSet(opts.consolidateToOption) ||
                        parser.isSet(QStringLiteral("export-psf")) ||
                        parser.isSet(QStringLiteral("export-psf-dialog")) ||
                        parser.isSet(opts.exportMidSf2Option) ||
                        parser.isSet(opts.exportHubOption) ||
                        parser.isSet(opts.exportItOption) ||
                        parser.isSet(QStringLiteral("ui-strings")) ||
                        parser.isSet(opts.mcpPortOption) ||
                        parser.isSet(opts.nesRomOption) ||
                        parser.isSet(opts.n64RomOption) ||
                        parser.isSet(opts.n64TestOption) ||
                        parser.isSet(opts.loadingProgressSelfTestOption) ||
                        parser.isSet(opts.gcSetOption) ||
                        parser.isSet(opts.songTabsOption) ||
                        parser.isSet(opts.isoOption) ||
                        parser.isSet(opts.nesSfxOption) ||
                        parser.isSet(opts.snesSfxOption) ||
                        parser.isSet(opts.scoreReportOption) ||
                        parser.isSet(opts.scorePrintPdfOption) ||
                        parser.isSet(opts.scoreGroupOption) ||
                        parser.isSet(opts.scorePartOption) ||
                        parser.isSet(opts.scoreKeyOption) ||
                        parser.isSet(opts.scoreDensityOption) ||
                        parser.isSet(opts.scoreResolutionOption) ||
                        parser.isSet(opts.snesEffectsOption);
  window.setSuppressModals(checkRun);

  if (parser.isSet(opts.nesRomOption)) {
    // The NES path is drivable end to end: identify the image, import the song, hand it to the
    // player through the synthesized bank. A failure is a non-zero exit with the decoder's own
    // sentence, which is what makes this a check rather than a demonstration.
    const int index = parser.isSet(opts.nesSongOption) ? parser.value(opts.nesSongOption).toInt() : 0;
    QString nesError;
    if (!window.openNesRomForCheck(akseq::ui::songPath(parser.value(opts.nesRomOption)), index, &nesError)) {
      std::fprintf(stderr, "--nes-rom: %s\n", nesError.toUtf8().constData());
      return 1;
    }
    // The song's own name comes from the ROM-order table (docs/41): the image stores no titles, so
    // printing it here is what proves the naming path runs in the application, not just in a test.
    const std::string nesTitle = window.nesSongTitle(index);
    std::printf("nes-rom: %s -> driver %s, song %d of %d%s%s%s\n",
                parser.value(opts.nesRomOption).toUtf8().constData(), window.nesDriverId().c_str(), index,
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
    // THE SOUND-EFFECT ROWS, drivable by a check (docs/124 W2): `--nes-rom <rom> --nes-sfx K` opens the
    // Kth effect through the same `openNesSoundEffect` the Effects tab calls. This is the half a list
    // screenshot cannot prove: that the effect DECODES and lands in the editor as a sequence.
    if (parser.isSet(opts.nesSfxOption)) {
      const int effectIndex = parser.value(opts.nesSfxOption).toInt();
      QString sfxError;
      if (!window.openNesSoundEffectForCheck(effectIndex, &sfxError)) {
        std::fprintf(stderr, "--nes-sfx %d: %s\n", effectIndex, sfxError.toUtf8().constData());
        return 1;
      }
      std::printf("nes-sfx: opened sound effect %d\n", effectIndex);
      std::fflush(stdout);
    }
  }

  if (parser.isSet(opts.gcSetOption)) {
    // THE GAMECUBE / WII JAUDIO OPEN ROUTE, END TO END (docs/194/195). One call runs the shipping path:
    // assemble the GCJ1 set (an extracted tree) or read a `.gcset`, list the `gc` driver's catalogue,
    // import the chosen document hub-first, adopt it (the funnel adopts the driver's hubScore) and load
    // it into the Player through the declared-GC-DSP / running-PS1-SPU fallback. `-1` asks when the set
    // offers more than one song; a headless run has suppressions on, so a script must pass --gc-song.
    const int index = parser.isSet(opts.gcSongOption) ? parser.value(opts.gcSongOption).toInt() : -1;
    QString gcError;
    if (!window.openGcFileForCheck(akseq::ui::songPath(parser.value(opts.gcSetOption)), index, &gcError)) {
      std::fprintf(stderr, "--gc-set: %s\n", gcError.toUtf8().constData());
      return 1;
    }
    std::printf("gc-set: %s -> driver gc, song %d of %zu\n",
                parser.value(opts.gcSetOption).toUtf8().constData(), window.gcActiveSongIndex(),
                window.gcSongTitles().size());
    // THE CATALOGUE LISTING (see command_line.cpp): `N title` per line, then stop - a script picks the
    // `--gc-song` value from this list and reruns without it.
    if (parser.isSet(opts.gcSongsOption)) {
      int listed = 0;
      for (const std::string& title : window.gcSongTitles()) {
        std::printf("%d %s\n", listed++, title.c_str());
      }
      std::fflush(stdout);
      return 0;
    }
    for (const std::string& line : window.gcImportReport()) std::printf("%s\n", line.c_str());
    if (parser.isSet(opts.gcEngineReportOption)) {
      std::printf("%s\n", window.gcEngineReportForCheck().toUtf8().constData());
    }
    // THE SHIPPED SAMPLE AUDITION (docs/194 §194.11 item 5): the same call the Samples tab's keyboard makes,
    // measured by the sandbox renderer's peak rather than by "playing" alone.
    if (parser.isSet(opts.gcAuditionSampleOption)) {
      std::string auditionReport;
      const bool auditionOk = window.auditionNativeSampleForCheck(
          parser.value(opts.gcAuditionSampleOption).toInt(), -1, &auditionReport);
      std::printf("%s\n", auditionReport.c_str());
      std::fflush(stdout);
      if (!auditionOk) return 1;
    }
    // THE "OPEN GROUP" BUTTON, PRESSED (2026-12-06): the song-list modal's own button, through the same accept
    // branch the shell runs after `exec()`. A failure is a failed check, not a note.
    if (parser.isSet(opts.gcOpenGroupOption)) {
      QString groupReport;
      const bool groupOk = window.clickOpenGroupForCheck(&groupReport);
      std::printf("%s\n", groupReport.toUtf8().constData());
      std::fflush(stdout);
      if (!groupOk) return 1;
    }
    // THE RECENT ENTRY'S GROUP RESTORE (2026-12-07): the button's own open, the recorded entry through a
    // settings round-trip, then the menu's own restore body — the chain a recents click follows after a
    // restart. A failure is a failed check, not a note.
    if (parser.isSet(opts.gcOpenGroupRecentOption)) {
      QString recentGroupReport;
      const bool recentGroupOk = window.reopenRecentGroupForCheck(&recentGroupReport);
      std::printf("%s\n", recentGroupReport.toUtf8().constData());
      std::fflush(stdout);
      if (!recentGroupOk) return 1;
    }
    std::fflush(stdout);
  }

  // CLICK A RECENT ENTRY THE WAY THE MENU DOES (2026-12-07, the duplicated SEQ_STAFFROLL report): the
  // entries come from the active settings file — point AKSEQ_SETTINGS_FILE at a private copy so the run
  // neither reads nor writes the real one — and what loads is exactly what File > Open Recent > Songs
  // loads. The printed line names the document, its driver and its hub shape.
  if (parser.isSet(opts.recentClickOption)) {
    std::printf("%s\n",
                window.recentClickListForCheck(parser.value(opts.recentClickOption))
                    .toUtf8()
                    .constData());
    std::fflush(stdout);
  }
  if (parser.isSet(opts.recentMenuLabelsOption)) {
    std::printf("%s\n", window.recentMenuLabelReportForCheck().toUtf8().constData());
    std::fflush(stdout);
  }

  if (parser.isSet(opts.n64RomOption)) {
    // THE NINTENDO 64 OPEN ROUTE, END TO END (docs/165-170). One call runs the shipping path: read the
    // user's source (read-only), build/locate the loader's SET IMAGE, install it, and import a member
    // through the registered `n64` driver. `-1` means "the first music member" (member 0 is the engine's SFX
    // program on both ABIs), so a bare --n64-rom opens something playable without a second flag.
    const int index = parser.isSet(opts.n64SongOption) ? parser.value(opts.n64SongOption).toInt() : -1;
    QString n64Error;
    if (!window.openN64FileForCheck(akseq::ui::songPath(parser.value(opts.n64RomOption)), index,
                                    &n64Error)) {
      std::fprintf(stderr, "--n64-rom: %s\n", n64Error.toUtf8().constData());
      return 1;
    }
    std::printf("n64-rom: %s -> driver %s, member %d of %zu\n",
                parser.value(opts.n64RomOption).toUtf8().constData(),
                window.n64DriverIdForCheck().c_str(), window.n64ActiveSongIndex(),
                window.n64SongCount());
    // EVERY MEMBER'S NAME AND BYTE LENGTH, so the located offer is visible without a screenshot — the same
    // half the NES/SNES checks print (titles/counts) and the number the Song List rows are built from.
    const std::vector<std::string> titles = window.n64SongTitles();
    for (std::size_t i = 0; i < titles.size(); ++i) {
      std::printf("  member %zu: %s\n", i, titles[i].c_str());
    }
    for (const std::string& line : window.n64ImportReport()) std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  }

  if (parser.isSet(opts.romOption)) {
    QString romError;
    if (!window.openSnesRomForCheck(akseq::ui::songPath(parser.value(opts.romOption)), &romError)) {
      std::fprintf(stderr, "--rom: %s\n", romError.toUtf8().constData());
      return 1;
    }
    std::printf("rom: %s (%zu song(s))\n", parser.value(opts.romOption).toUtf8().constData(),
                window.snesSongCount());
    if (parser.isSet(opts.snesSongOption)) {
      const int index = parser.value(opts.snesSongOption).toInt();
      QString songError;
      if (!window.openSnesSongForCheck(index, /*autoMap=*/true, &songError,
                                       parser.isSet(opts.replaceBankOption))) {
        std::fprintf(stderr, "--snes-song %d: %s\n", index, songError.toUtf8().constData());
        return 1;
      }
      std::printf("snes-song: %d imported\n", index);
      // Printed so a script can read the mapping the scorer chose rather than infer it from an image.
      for (const std::string& line : window.snesImportReport()) std::printf("%s\n", line.c_str());
      std::fflush(stdout);
    }
    // THE SNES SOUND-EFFECT ROWS (docs/124 W3), the cartridge sibling of `--nes-sfx`.
    if (parser.isSet(opts.snesSfxOption)) {
      const int effectIndex = parser.value(opts.snesSfxOption).toInt();
      QString sfxError;
      if (!window.openSnesSoundEffectForCheck(effectIndex, &sfxError)) {
        std::fprintf(stderr, "--snes-sfx %d: %s\n", effectIndex, sfxError.toUtf8().constData());
        return 1;
      }
      std::printf("snes-sfx: opened sound effect %d\n", effectIndex);
      // THE BANK, because the play-side route is the half a decode check cannot see: docs/127 §8 says an
      // effect plays from the game's RESIDENT samples, and this line is that statement on the shipped
      // path (FF4/FF5/FF6 name their resident bank; a fallback says so instead).
      std::printf("snes-sfx bank: %s\n", window.snesBankDetail().c_str());
      std::fflush(stdout);
    }
    // EXPORT EVERY DETECTED EFFECT AS A .spc (2026-10-22, docs/128 follow-up). The user wants to hear the
    // converted effects through the hardware driver in an accurate emulator, independent of this build's
    // player and bank: `--rom <snes rom> --snes-effects <dir>` writes <driver>_sfx_NNN.spc + manifest.tsv
    // and prints one line per effect (the summary names any failures and dropped events). A failure line
    // makes the run exit 1, so a script cannot mistake a partial folder for a complete one.
    if (parser.isSet(opts.snesEffectsOption)) {
      const std::string outDir = parser.value(opts.snesEffectsOption).toStdString();
      const std::vector<std::string> lines = window.exportSnesSoundEffects(outDir);
      bool failed = false;
      for (const std::string& line : lines) {
        std::printf("%s\n", line.c_str());
        if (line.rfind("FAIL", 0) == 0) failed = true;
      }
      std::fflush(stdout);
      if (failed) return 1;
    }
  }

  // ---- A DISC IMAGE (docs/124 W4): scan, list, and open a row headlessly --------------------------
  //
  // The File picker's `.iso` route runs the same `openIsoDisc`; this is that route without a click. The
  // listing is printed BEFORE the row opens so a failure to open still leaves the catalogue evidence on
  // stdout, which is what a check of "the disc was recognised" needs.
  if (parser.isSet(opts.isoOption)) {
    QString isoError;
    if (!window.openIsoDiscForCheck(akseq::ui::songPath(parser.value(opts.isoOption)), &isoError)) {
      std::fprintf(stderr, "--iso: %s\n", isoError.toUtf8().constData());
      return 1;
    }
    std::printf("iso: %s -> driver %s, %zu music, %zu sound effects; %s\n",
                parser.value(opts.isoOption).toUtf8().constData(), window.isoDriverId().c_str(),
                window.isoMusicCount(), window.isoEffectCount(),
                window.isoScanDetail().c_str());
    int row = 0;
    akseq::collection::SongKind kind = akseq::collection::SongKind::Music;
    if (parser.isSet(opts.isoSfxOption)) {
      kind = akseq::collection::SongKind::SoundEffect;
      row = parser.value(opts.isoSfxOption).toInt();
    } else if (parser.isSet(opts.isoSongOption)) {
      row = parser.value(opts.isoSongOption).toInt();
    }
    if (!window.openIsoRowForCheck(kind, row, &isoError)) {
      std::fprintf(stderr, "--iso row: %s\n", isoError.toUtf8().constData());
      return 1;
    }
    std::printf("iso: opened %s row %d\n",
                kind == akseq::collection::SongKind::SoundEffect ? "sound effect" : "music", row);
    std::fflush(stdout);
  }

  if (parser.isSet(opts.spcOption)) {
    QString spcError;
    if (!window.openSpc(akseq::ui::songPath(parser.value(opts.spcOption)), &spcError, /*label=*/QString(),
                        /*replaceBank=*/parser.isSet(opts.replaceBankOption))) {
      // THE SHELL'S OWN SENTENCE, so a refusal a script reads is the refusal a user sees.
      std::fprintf(stderr, "--spc: %s\n", spcError.toUtf8().constData());
      return 1;
    }
    // Printed so a script can read what was LOADED rather than infer it from the absence of an error:
    // the title, the tick length and a per-track note/tie/rest split. The split matters because the
    // decoder records every walked note event, so comparing against notes alone looks like a large
    // loss that is really a category difference — a mistake this session has already made twice.
    std::printf("spc: %s\n", parser.value(opts.spcOption).toUtf8().constData());
    // Printed so a script can read what was LOADED rather than infer it from the absence of an error.
    for (const std::string& line : window.spcImportReport()) std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  }

  const QStringList args = parser.positionalArguments();
  if (!args.isEmpty()) {
    const std::filesystem::path argPath = akseq::ui::songPath(args.first());
    if (akseq::archive::hasArchiveExtension(argPath)) {
      window.openArchiveFile(argPath, /*showDialog=*/false);
    } else {
      QString error;
      if (!window.openSong(args.first(), &error)) {
        // THE CATALOG'S OWN SENTENCES, not literals beside them. `status.load.failed` and `status.nosong` both
        // already existed and were reached by nothing on this path — the shell wrote the same two sentences as
        // English literals here (docs/21). The locale is already resolved by this point (see `--locale` above),
        // which is what makes these two readable in Japanese.
        window.statusBar()->showMessage(QString::fromStdString(
            akseq::loc::tr("status.load.failed", {{"detail", error.toStdString()}})));
      }
    }
  } else if (!parser.isSet(opts.nesRomOption) && !parser.isSet(opts.spcOption) &&
             !parser.isSet(opts.romOption) && !parser.isSet(opts.newSongOption) &&
             window.restoreRestartSession()) {
    // Restored previous session state after soft restart
  } else if (!parser.isSet(opts.nesRomOption) && !parser.isSet(opts.spcOption) &&
             !parser.isSet(opts.romOption) && !parser.isSet(opts.newSongOption) &&
             !parser.isSet(opts.n64RomOption) && !parser.isSet(opts.n64TestOption) &&
             !parser.isSet(opts.isoOption) && !parser.isSet(opts.gcSetOption)) {
    // ONLY WHEN NOTHING WAS ASKED FOR. This branch used to fire for `--spc` and `--nes-rom` too, so the
    // status bar said "No song argument. Pass a .minipsf path." over a song those flags had just loaded —
    // visible in the packaged `--spc` screenshot of the hex viewer (docs/89 §4.6). `--iso` is the same
    // defect for the disc source: its load was overwritten by the no-song notice. `--gc-set` was the same
    // again: the packaged Samples-tab screenshot (docs/194 §194.11) showed the no-song notice under a loaded
    // GameCube/Wii bank, so the branch now excludes every load flag.
    window.statusBar()->showMessage(QString::fromStdString(akseq::loc::tr("status.nosong")));
  }

  // A command-line song load opens the picker once the window has painted — deferred so the dialog shows
  // OVER the shell rather than before it exists, and skipped for the check runs above.
  if (!args.isEmpty() && !checkRun) {
    QTimer::singleShot(200, &window,
                       [&window]() { window.showSongListDialog(akseq::ui::SongListDialog::Mode::Folder); });
  }

  // CONVERT ORIGINAL AT LOAD, WITHOUT THE MODAL. Runs after the song is loaded and the target is in force
  // (`--output-driver`), so the app can then be queried live through `--mcp-port`: `akseq_status` names the
  // bank the converted session is playing and `akseq_snapshot` carries the bake line. A failure is printed
  // and the run exits non-zero only when `--exit-after`/MCP is not keeping it alive to be inspected.
  if (parser.isSet(opts.convertOriginalOption)) {
    std::vector<std::string> report;
    const bool converted = window.applyConvertOriginalForCheck(&report);
    std::printf("convert-original: %s\n", converted ? "applied" : "FAILED");
    for (const std::string& line : report) std::printf("  %s\n", line.c_str());
    std::fflush(stdout);
  }

  // ARRANGE AT LOAD, WITHOUT THE MODAL — the mapping modal's other answer (`--arrange`). Runs after the song
  // is loaded and the target is in force, exactly like `--convert-original` above.
  if (parser.isSet(opts.arrangeOption)) {
    std::vector<std::string> report;
    const bool arranged = window.applyArrangeForCheck(&report);
    std::printf("arrange: %s\n", arranged ? "applied" : "FAILED");
    for (const std::string& line : report) std::printf("  %s\n", line.c_str());
    std::fflush(stdout);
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

  // THE SCORE TAB'S REPORT (docs/149). Deferred like every other post-show check: the page is built from the
  // model at load, but its viewport width (and therefore its system count) is only known once the window is
  // laid out. The print is the number side of "the page shows the song": a screenshot can look plausible with
  // a note missing, while `notes=N` cannot.
  if (parser.isSet(opts.scoreReportOption)) {
    QTimer::singleShot(1200, &window, [&window]() {
      std::printf("%s\n", window.scoreReport().c_str());
      std::fflush(stdout);
      QCoreApplication::exit(0);
    });
  }
  // THE SCORE TAB'S PRINT PATH, RENDERED TO A PDF (the follow-up to the owner's "it just scaled the entire
  // song to one page" report): the same sheets the preview and the printer get, with no dialog. The line
  // carries the layout's sheet count and the PDF's own page count, so a check can require them to agree.
  if (parser.isSet(opts.scorePrintPdfOption)) {
    const QString path = parser.value(opts.scorePrintPdfOption);
    QTimer::singleShot(1400, &window, [&window, path]() {
      const std::string line = window.scorePrintPdfForCheck(path);
      std::printf("%s\n", line.c_str());
      std::fflush(stdout);
      QCoreApplication::exit(line.find("FAILED") == std::string::npos ? 0 : 1);
    });
  }

  // THE CONFIRMATION HALF OF A SELF-UPDATE (docs/146). A swapped-in build counts as an update only once it
  // STARTS: this is what removes the previous installation's "-old-" backup and any abandoned staging folder.
  // If the new build cannot reach this line, the backup stays on disk for a human -- the other half of the
  // rollback story the swap itself relies on. Runs for every launch, including build-tree runs (where no such
  // folders exist, so it is a directory scan and nothing else).
  akseq::update::confirmInstallation(akseq::update::resolveUpdatePaths().appDir);

  // THE AUTOMATIC UPDATE CHECK (docs/146). After the window is up, off the UI thread, and only for a packaged
  // public release: `shouldAutoCheckAtStartup` decides that inside ui/update_flow.cpp. Passing `checkRun` is
  // what keeps --screenshot/--selftest/--report runs off the network.
  window.maybeAutoCheckForUpdates(checkRun, parser.isSet(opts.noUpdateCheckOption),
                                  parser.value(opts.updateSourceOption).toStdString());
  window.maybeOfferCrashRecovery(checkRun);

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

  // THE VU METERS DURING A PREVIEW (the user, 2026-11-03: "Is there a way to make the VU meters play when a
  // song is previewing?"). Starts the Song List preview through the Songs tab's own Preview button, then
  // reports the channel strip's own counts AFTER the play timer has fed it: `previewSong` proves the audition
  // started, `channelMeters` proves the strip is showing the preview's voices rather than the paused main
  // Player's zeros. The report is a separate timer so it reads what the SHIPPED poll produced, not the result
  // of a second call to the feeder.
  if (parser.isSet(opts.previewSongOption)) {
    bool rowParsed = false;
    const int previewRow = parser.value(opts.previewSongOption).toInt(&rowParsed);
    QTimer::singleShot(900, &window, [&window, previewRow, rowParsed]() {
      const bool playing = rowParsed && window.previewSongByIndexForCheck(previewRow);
      std::printf("previewSong %d: %s\n", previewRow, playing ? "playing" : "FAILED to start");
      std::fflush(stdout);
    });
    // TWO SAMPLES, because the claim is "the meters PLAY", not "one was lit in the still": the strip's own
    // counts and the sounding masks are read again after another 0.7 s of preview audio, so a strip frozen on
    // one frame is visible as two identical lines. `stripMask=` is the exact voice mask TransportBar was fed,
    // `previewMask=` the preview Player's mask now, and `mainMask=` the main Player's - a strip showing the
    // paused main Player would carry zeros while the preview mask is not.
    for (const int atMs : {1500, 2200}) {
      QTimer::singleShot(atMs, &window, [&window, atMs]() {
        std::printf("channelMeters t=%dms: %s\n", atMs, window.channelMeterReport().c_str());
        std::fflush(stdout);
      });
    }
  }

  if (parser.isSet(opts.exitAfterOption)) {
    bool ok = false;
    const int ms = parser.value(opts.exitAfterOption).toInt(&ok);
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
    // THE ENGINE AND ITS MATERIAL, as the session holds them. `--report` otherwise shows the
    // DECLARED-vs-RUNNING label but not the refusal that caused a fallback, which is exactly the
    // fact a family route needs when a loaded song sounds unlike its own preview (docs/237).
    if (window.hasSong()) {
      std::printf("  engine refusal: %s\n", window.sdspEngineRefusalForCheck().toUtf8().constData());
      std::printf("  engine material: %s\n", window.sdspMaterialReportForCheck().toUtf8().constData());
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
    std::printf("arrPaint %6.2f ms  rackPaint %6.2f ms\n", window.arrangementPaintMs(),
                window.rackPaintMs());
    if (window.zoomPumpFrames() > 0) {
      std::printf("zoomFrame %6.2f ms last / %6.2f ms worst over %d frames (state half; panes paint after)\n",
                  window.zoomPumpLastMs(), window.zoomPumpMaxMs(), window.zoomPumpFrames());
    }
    for (const std::string& line : window.transportReport()) std::printf("  %s\n", line.c_str());
    std::fflush(stdout);
  });
  report.start(2000);

  // --play makes the transport start itself, so "does it actually play, and does the playhead follow
  // the Player rather than a clock of its own" is answered by numbers in a log. A playhead cannot be
  // verified by looking at a screenshot, and an audio device cannot be verified at all that way.
  if (parser.isSet(opts.playOption)) {
    QTimer::singleShot(800, [&window]() { window.startPlaybackForCheck(); });
  }
  if (parser.isSet(opts.zoomOption)) {
    bool ok = false;
    const double factor = parser.value(opts.zoomOption).toDouble(&ok);
    if (ok && factor > 0.0) {
      QTimer::singleShot(900, [&window, factor]() { window.hZoomForCheck(factor); });
    }
  }
  if (parser.isSet(opts.scrollOption)) {
    bool ok = false;
    const int x = parser.value(opts.scrollOption).toInt(&ok);
    if (ok) QTimer::singleShot(900, [&window, x]() { window.hScrollForCheck(x); });
  }
  if (parser.isSet(opts.trackOption)) {
    bool ok = false;
    const int n = parser.value(opts.trackOption).toInt(&ok);
    if (ok) QTimer::singleShot(700, [&window, n]() { window.selectTrackForCheck(n - 1); });
  }
  if (parser.isSet(opts.railOption)) {
    bool ok = false;
    const int n = parser.value(opts.railOption).toInt(&ok);
    if (ok) QTimer::singleShot(600, [&window, n]() { window.selectRailForCheck(n - 1); });
  }
  // docs/175 WP-I: the Samples page's PWM Pulse group renders only while the PWM row is selected, and a
  // mouse is not available to a headless check. `pwm` selects that row by its measured SPU start; a number
  // selects a 1-based sample row. Both go through the pane's own selection path, after the rail switch.
  if (parser.isSet(opts.sampleOption)) {
    const QString value = parser.value(opts.sampleOption).trimmed();
    if (value == QStringLiteral("pwm")) {
      QTimer::singleShot(950, [&window]() { window.selectPwmSampleForCheck(); });
    } else {
      bool ok = false;
      const int n = value.toInt(&ok);
      if (ok) QTimer::singleShot(950, [&window, n]() { window.selectSampleForCheck(n - 1); });
    }
  }
  // docs/221: select a 1-based instrument row on the Instruments page, through the pane's own path.
  if (parser.isSet(opts.instrumentOption)) {
    bool ok = false;
    const int n = parser.value(opts.instrumentOption).toInt(&ok);
    if (ok) QTimer::singleShot(950, [&window, n]() { window.selectInstrumentForCheck(n - 1); });
  }
  if (parser.isSet(opts.envelopeOption)) {
    bool ok = false;
    const int kind = parser.value(opts.envelopeOption).toInt(&ok);
    if (ok) QTimer::singleShot(1100, [&window, kind]() { window.selectEnvelopeKindForCheck(kind); });
  }
  // THE SCORE HEADER BAR'S TWO CHOICES, before the screenshot timer fires. Grouping first (it rebuilds the
  // part list), then the part, so the second selection is not wiped by the first.
  if (parser.isSet(opts.scoreGroupOption)) {
    bool ok = false;
    const int n = parser.value(opts.scoreGroupOption).toInt(&ok);
    if (ok) QTimer::singleShot(800, [&window, n]() { window.setScoreGroupingForCheck(n); });
  }
  if (parser.isSet(opts.scorePartOption)) {
    bool ok = false;
    const int n = parser.value(opts.scorePartOption).toInt(&ok);
    if (ok) QTimer::singleShot(1000, [&window, n]() { window.setScorePartForCheck(n); });
  }
  if (parser.isSet(opts.scoreKeyOption)) {
    bool ok = false;
    const int n = parser.value(opts.scoreKeyOption).toInt(&ok);
    if (ok) QTimer::singleShot(1150, [&window, n]() { window.setScoreKeyForCheck(n); });
  }
  if (parser.isSet(opts.scoreDensityOption)) {
    bool ok = false;
    const int n = parser.value(opts.scoreDensityOption).toInt(&ok);
    if (ok) QTimer::singleShot(1100, [&window, n]() { window.setScoreDensityForCheck(n); });
  }
  if (parser.isSet(opts.scoreResolutionOption)) {
    bool ok = false;
    const int n = parser.value(opts.scoreResolutionOption).toInt(&ok);
    if (ok) QTimer::singleShot(1180, [&window, n]() { window.setScoreResolutionForCheck(n); });
  }
  if (parser.isSet(opts.rackTabOption)) {
    bool ok = false;
    const int n = parser.value(opts.rackTabOption).toInt(&ok);
    // LATE ENOUGH TO OUTLIVE THE LOAD'S RACK REBUILD. At 800 ms the rack still had only Main/Tempo/Markers
    // for this fixture, so index 8 was refused and the image showed the Markers page; the load's refresh
    // lands after the track selection. The second shot is the belt-and-braces for a rebuild that lands
    // between the two (the tab strip and the stack both follow now).
    if (ok) {
      QTimer::singleShot(1800, [&window, n]() { window.selectRackTabForCheck(n); });
      QTimer::singleShot(6000, [&window, n]() { window.selectRackTabForCheck(n); });
    }
  }
  // THE TRACKER'S CHORD EXPANSION, turned on before the screenshot fires. `--rail 5` selects the tab; this
  // only asks the pane for the deeper view, so the two images differ by exactly the option under test.
  if (parser.isSet(opts.trackerExpandOption)) {
    QTimer::singleShot(1100, [&window]() { (void)window.setTrackerChordExpansionForCheck(true); });
  }
  // MUTE/SOLO FOR A TRACKER SCREENSHOT (`<mute>:<solo>`, 1-based, 0 = none). Applied through the real handlers
  // so the image shows what the product shows.
  if (parser.isSet(opts.trackerMuteSoloOption)) {
    const QString spec = parser.value(opts.trackerMuteSoloOption);
    const int colon = spec.indexOf(QLatin1Char(':'));
    const int mute = colon > 0 ? spec.left(colon).toInt() : 0;
    const int solo = colon > 0 ? spec.mid(colon + 1).toInt() : 0;
    QTimer::singleShot(1100, [&window, mute, solo]() {
      window.setTrackerMuteSoloForCheck(mute, solo);
    });
  }
  // THE SNAP GUIDE, switched on and aimed before the screenshot fires (the still has no pointer of its own).
  if (parser.isSet(opts.snapGuideOption)) {
    bool ok = false;
    const int x = parser.value(opts.snapGuideOption).toInt(&ok);
    if (ok) {
      QTimer::singleShot(1200, [&window, x]() { window.setSnapGuideForCheck(x); });
    }
  }
  if (parser.isSet(opts.newSongOption)) {
    const QString spec = parser.value(opts.newSongOption);
    const int colon = spec.indexOf(QLatin1Char(':'));
    const QString driver = colon > 0 ? spec.left(colon) : QStringLiteral("ff7");
    const int tracks = colon > 0 ? spec.mid(colon + 1).toInt() : 16;
    QTimer::singleShot(700, [&window, driver, tracks]() { window.newSong(driver, tracks); });
  }

  // THE MIDI IMPORT, HEADLESSLY (`--import-midi`, docs/153 §153.11h). Scheduled AFTER `--new-song`'s 700 ms
  // timer, because the order the user reported — a PSF loaded for its samples, then New Song, then the
  // import — is what makes a failed Player load leave the PREVIOUS song's timeline feeding the sequence views.
  // That order has to be reproducible in one launch or the defect cannot be measured. The report carries the
  // conversion lines and a `state:` block; a failure exits non-zero so the run can gate.
  if (parser.isSet(opts.importMidiOption)) {
    const QString midiPath = parser.value(opts.importMidiOption);
    QTimer::singleShot(1600, &window, [&window, &quitCleanly, midiPath]() {
      std::vector<std::string> importReport;
      QString importError;
      const bool imported = window.importMidiForCheck(midiPath, &importReport, &importError);
      std::printf("import-midi: %s\n", imported ? "applied" : "FAILED");
      for (const std::string& line : importReport) std::printf("  %s\n", line.c_str());
      if (!imported) std::printf("  error: %s\n", importError.toUtf8().constData());
      std::fflush(stdout);
      if (!imported) quitCleanly(1);
    });
  }

  if (parser.isSet(opts.spanOption)) {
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

  if (parser.isSet(opts.mmlClickOption)) {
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

  // THE HEX VIEWER'S OWN CHECK (docs/89). The fixture directories are compile-time, the same user-supplied
  // ones the core gates use; a machine without them reports SKIPPED and exits 3, which CTest treats as a skip
  // and never as a pass.
  if (parser.isSet(opts.hexTestOption)) {
    QTimer::singleShot(1000, [&window, &quitCleanly]() {
      bool ok = true;
      bool skipped = false;
#ifdef AKSEQ_FIXTURE_DIR
      const QString fixtureDir = QStringLiteral(AKSEQ_FIXTURE_DIR);
#else
      const QString fixtureDir = QStringLiteral("FF7PSF");
#endif
#ifdef AKSEQ_SPC_FIXTURE_DIR
      const QString spcDir = QStringLiteral(AKSEQ_SPC_FIXTURE_DIR);
#else
      const QString spcDir;
#endif
      for (const std::string& line : window.hexSelfTest(fixtureDir, spcDir)) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        if (line.find("SKIPPED") != std::string::npos) skipped = true;
        std::printf("%s\n", line.c_str());
        // Flushed per line: if a later step crashes, the transcript must end at the step that crashed
        // rather than disappear with the buffer. Measured the hard way — the first run of this check exited
        // 0xC0000005 with an EMPTY stdout, which named nothing.
        std::fflush(stdout);
      }
      std::fflush(stdout);
      quitCleanly(ok ? (skipped ? 3 : 0) : 1);
    });
  }
  // The photograph seams: select a real byte first, then let `--screenshot` fire. `--hex-show` names the row and
  // offset explicitly; `--hex-note` finds the first note, so the picture needs no knowledge of the fixture.
  if (parser.isSet(opts.hexShowOption)) {
    const QString spec = parser.value(opts.hexShowOption);
    const int colon = spec.indexOf(QLatin1Char(':'));
    bool parsed = false;
    int source = 0;
    qint64 offset = 0;
    if (colon > 0) {
      source = spec.left(colon).toInt(&parsed);
      offset = spec.mid(colon + 1).toLongLong(&parsed);
      if (source < 0 || offset < 0) parsed = false;
    } else {
      offset = spec.toLongLong(&parsed);
    }
    if (parsed) {
      QTimer::singleShot(950, [&window, source, offset]() {
        window.showHexSelectionForCheck(source, offset);
      });
    } else {
      std::fprintf(stderr,
                   "warning: --hex-show wants <sourceIndex>:<byteOffset>; '%s' was ignored\n",
                   spec.toStdString().c_str());
    }
  }
  if (parser.isSet(opts.hexNoteOption)) {
    QTimer::singleShot(950, [&window]() { window.showFirstNoteHexByteForCheck(); });
  }

  // THE MUSIC / SOUND EFFECTS TABS AND THE ISO CATALOGUE (docs/124, 2026-10-22). Runs after the window is
  // up because it opens cartridges through the shipping entry points; the surfaces are then driven through
  // their real QTabBar. Exit codes follow the repository's convention: a FAIL line is 1, and a run whose
  // every case was SKIPPED (the gitignored ROM fixtures are absent) is 3 - a skip is never a pass.
  if (parser.isSet(opts.songTabsOption)) {
    QTimer::singleShot(800, &window, [&window, &app, &quitCleanly]() {
      bool failed = false;
      bool sawPass = false;
      for (const std::string& line : window.songTabsSelfTest()) {
        if (line.find("FAIL") != std::string::npos) failed = true;
        if (line.find("PASS") != std::string::npos) sawPass = true;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      if (failed) {
        quitCleanly(1);
      } else if (!sawPass) {
        quitCleanly(3);
      } else {
        quitCleanly(0);
      }
    });
  }

  if (parser.isSet(opts.transportOption)) {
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

  // PREVIEW == SEQUENCER, IN THE SHIPPED BINARY (2026-11-15, the user's "they should be exactly the same except one is
  // in its own sandbox"). The same measurement `gate_song_info` section [P] makes, exposed here so the PACKAGED exe
  // can prove the property on the binary the user actually runs (AGENTS.md §5). Fixture-gated: no fixture at all is a
  // clean SKIP (exit 3), like every other fixture-dependent check.
  if (parser.isSet(opts.snesParityOption)) {
    QTimer::singleShot(900, &window, [&window, &app, &quitCleanly]() {
      const std::pair<const char*, const char*> cases[] = {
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
      std::vector<std::string> fixtures;
      for (const auto& [family, path] : cases) {
        std::error_code existsError;
        if (std::filesystem::exists(path, existsError)) {
          fixtures.push_back(path);
        } else {
          std::printf("snes-preview-parity %s: SKIP (no fixture at %s)\n", family, path);
        }
      }
      if (fixtures.empty()) {
        std::printf("snes-preview-parity: SKIP (no SNES fixture on this machine)\n");
        std::fflush(stdout);
        quitCleanly(3);
        return;
      }
      bool ok = true;
      for (const std::string& line : window.snesPreviewParityForCheck(fixtures)) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("snes-preview-parity %s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE SONG LIST'S PREVIEW FOR EVERY DRIVER FAMILY. One function serves the sidebar and the Open
  // modal, so this drives it directly; each line names its driver and the measured audio peak, and any
  // FAIL makes the exit code non-zero. Delayed like the other checks so the window, the bank parse and
  // the audio device are up before the first preview starts.
  if (parser.isSet(opts.songListPreviewOption)) {
    QTimer::singleShot(800, &window, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.songListPreviewSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.psxImportTestOption)) {
    // THE PLAYSTATION NON-AKAO INPUT DRIVERS THROUGH THE REAL OPEN PATH (2026-10-20, docs/100-105). One
    // document per family, opened by `openSong` the way a Song List click opens it; the check asserts the
    // session state an import has to establish (driver id, notes, the song's own sample bank, the default
    // ff9 output target), not merely that a decoder returned something.
    QTimer::singleShot(800, &window, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.psxImportSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.individualTestOption)) {
    // INDIVIDUAL SPC/PSF FILES (docs/108). The user's request is about what a USER sees when one file is
    // opened, so the check has to run the same entry points a click runs and read the status-bar notice
    // back; a core-only test would prove the bank builder and say nothing about either. Any FAIL line
    // makes the flag exit non-zero.
    QTimer::singleShot(800, &window, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.individualFileSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.stringsOption)) {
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
  if (parser.isSet(opts.shotOption) && !parser.isSet(opts.loadingProgressSelfTestOption)) {
    const QString path = parser.value(opts.shotOption);
    bool ok = false;
    const int delayMs = parser.value(opts.shotDelayOption).toInt(&ok);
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
  if (parser.isSet(opts.shotDialogOption)) {
    const QString which = parser.value(opts.shotDialogOption);
    const QString dir = parser.value(QStringLiteral("shot-dialog-dir"));
    // A DIALOG NAME MAY CARRY ARGUMENTS (`instdest:ff4` selects the target driver), and ':' is not legal in
    // a Windows file name: the photo path is sanitized while `which` keeps its meaning for dialogForCheck.
    QString fileStem = which;
    fileStem.replace(QLatin1Char(':'), QLatin1Char('-'));
    const QString path = dir.isEmpty() ? fileStem + QStringLiteral(".png")
                                       : dir + QLatin1Char('/') + fileStem + QStringLiteral(".png");
    // The dialog is kept alive here because the capture timer below needs it: a stack local in the show
    // lambda is gone by then, and grabbing the PARENT window does not include a child top-level dialog
    // (all three shots came back byte-identical until this grabbed the dialog itself).
    static QWidget* dialogHolder = nullptr;
    // A DROPDOWN'S LIST IS A SEPARATE POPUP WINDOW, so the dialog grab below cannot photograph the thing
    // the user actually opens. `AKSEQ_SHOT_COMBO=<objectName>` (+ `AKSEQ_SHOT_COMBO_PATH=<file.png>`)
    // opens that picker's popup and saves the popup itself. Inert unless both are set, the same rule as
    // the app's other capture hooks (AKSEQ_MAP_POPUP_SHOT): this changes nothing a user can reach.
    const QString shotCombo = qEnvironmentVariable("AKSEQ_SHOT_COMBO");
    const QString shotComboPath = qEnvironmentVariable("AKSEQ_SHOT_COMBO_PATH");
    static QComboBox* comboHolder = nullptr;
    QTimer::singleShot(900, &window, [&window, which, shotCombo]() {
      if (QWidget* dlg = window.dialogForCheck(which)) {
        dialogHolder = dlg;
        // A TABBED MODAL'S OTHER PAGES ARE PART OF THE MODAL. A capture that can only ever show tab 0 is how
        // the Preferences round photographed a dialog whose three other pages were never looked at; the env
        // var selects the page (0-based) for the run, so every page can be photographed. It changes nothing
        // a user can reach without setting it, the same rule as the app's other capture hooks.
        bool tabOk = false;
        const int tab = qEnvironmentVariableIntValue("AKSEQ_SHOT_TAB", &tabOk);
        if (tabOk) {
          if (auto* tabs = dlg->findChild<QTabWidget*>(); tabs != nullptr && tab >= 0 && tab < tabs->count()) {
            tabs->setCurrentIndex(tab);
          }
        }
        dlg->show();
        // CENTRE IT OVER THE SHELL, which is where a real modal appears. Shown without this it lands at
        // the window manager's default offset and is clipped by the grab, which made the first review
        // read padding off a screenshot that did not match what the user sees.
        dlg->move(window.geometry().center() - dlg->rect().center());
        dlg->raise();
        // OPEN THE NAMED PICKER, after the dialog is in place: the popup's width and scroll position are
        // part of what the photograph is for, and a popup opened before the move would be positioned by
        // the window manager's default offset instead of under its combo.
        if (!shotCombo.isEmpty()) {
          comboHolder = dlg->findChild<QComboBox*>(shotCombo);
          if (comboHolder != nullptr) {
            comboHolder->showPopup();
          } else {
            std::printf("dialog %s: no combo named '%s'\n", which.toUtf8().constData(),
                        shotCombo.toUtf8().constData());
            std::fflush(stdout);
          }
        }
      } else {
        std::printf("dialog %s: UNKNOWN NAME\n", which.toUtf8().constData());
        std::fflush(stdout);
      }
    });
    QTimer::singleShot(1800, &window, [&app, path, shotComboPath, &quitCleanly]() {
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
      // THE OPEN DROPDOWN, IF ASKED FOR. It is a Qt::Popup top-level, not a child of the dialog, so the
      // dialog grab above cannot contain it — grab the popup's own window instead.
      bool comboOk = true;
      if (comboHolder != nullptr && !shotComboPath.isEmpty()) {
        const QPixmap popup = comboHolder->view()->window()->grab();
        comboOk = !popup.isNull() && popup.save(shotComboPath, "PNG");
        std::printf("dialog combo shot %s: %s (%dx%d)\n", comboOk ? "saved" : "FAILED",
                    shotComboPath.toUtf8().constData(), popup.width(), popup.height());
        std::fflush(stdout);
      }
      std::fflush(stdout);
      quitCleanly(saved && comboOk ? 0 : 1);
    });
  }

  // The UI self-test walks the rail and exits with a status a script can read. It needs a laid-out window
  // to be meaningful, so it waits for the first show before walking.
  if (parser.isSet(opts.uiTestOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.uiSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
        // FLUSHED PER LINE (2026-11-20). The lines are the only record of how far the walk got, and a crash
        // inside one of the checks used to lose everything still buffered — the run then looked like "it
        // printed up to <some earlier check>" no matter where it actually died. A check that can crash must not
        // swallow its own trail.
        std::fflush(stdout);
      }
      {
        std::unique_ptr<QWidget> fmDlg(window.dialogForCheck(QStringLiteral("fm-to-samples")));
        if (auto* d = dynamic_cast<akseq::ui::FmToSampleDialog*>(fmDlg.get())) {
          std::string report;
          const bool lockOk = d->runLoopLockSelfTest(&report);
          if (!lockOk) ok = false;
          std::printf("  fm2smp loop-lock: %s\n", report.c_str());
          std::fflush(stdout);
        }
      }
      std::printf("ui self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }
  if (parser.isSet(opts.editTestOption)) {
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
  // THE EDIT-TIME AUDIO SEAM (docs/161). Its own flag because it is the only check that measures PCM: it
  // stands in for the audio device for a few seconds of real-time playback, edits a note through the shipped
  // funnel, and reports the stream gap and the sample step at the seam. Scheduled after `--selftest-edit`'s
  // slot so a run that passes both is unambiguous about which produced a failure.
  if (parser.isSet(opts.editAudioTestOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.editAudioSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("edit audio self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.projectTestOption)) {
    QTimer::singleShot(1200, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.projectSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("project self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.recoveryTestOption)) {
    QTimer::singleShot(1200, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.recoverySelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("recovery self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.adaptationTestOption)) {
    QTimer::singleShot(900, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.adaptationSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("adaptation self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE REPLACED BANK ACROSS A REVERB CHANGE. Runs after the ROM/song import above, which is why it is
  // down here rather than beside the other import flags: the check needs a song loaded and a replaced bank.
  if (parser.isSet(opts.reverbBankOption)) {    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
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

  // THE CHANGE BUTTON, HEADLESSLY, AFTER THE LOAD (2026-11-21). `--output-driver` is applied BEFORE any song
  // opens, so the load's own `applyOutputTarget` decides the target from the source; the order a user takes is
  // "open the song, then Change the output driver", and that order runs `onDriverChange`. Placing this at
  // 600 ms puts it after every load flag and before the 900 ms export seams, so one command line can
  // reproduce load -> change -> export and the file it writes is the one the report describes.
  if (parser.isSet(opts.driverChangeOption)) {
    const QString wanted = parser.value(opts.driverChangeOption);
    QTimer::singleShot(600, &window, [&window, wanted]() {
      const std::string inForce = window.changeDriverAfterLoadForCheck(wanted);
      if (inForce.empty()) {
        std::printf("driver-change: FAIL - '%s' is not a Current driver this build can run, or no song is "
                    "loaded\n", wanted.toUtf8().constData());
      } else {
        std::printf("driver-change: %s in force\n", inForce.c_str());
      }
      std::fflush(stdout);
    });
  }

  // THE PSF EXPORT, HEADLESSLY. Runs after the import above (a ROM song is loaded before the window is
  // shown), prints what went into the file, and exits non-zero if any line says FAIL.
  if (parser.isSet(opts.exportPsfOption)) {
    const QString path = parser.value(opts.exportPsfOption);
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

  // WHEN BOTH EXPORT FLAGS ARE GIVEN, they run in ONE app instance and BOTH must finish before it exits. Two
  // independent timers that each call `quitCleanly` raced: the first one to fire ended the event loop while the
  // other export was still running (measured: `--export-hub` + `--export-mid-sf2` wrote only the hub, and a
  // second run left a process holding the exe). One shared counter decides which one is last.
  auto pendingExports = std::make_shared<int>(0);
  // ONE FAILURE FLAG FOR THE PAIR. Each timer used to decide the process exit code from its OWN result, so a
  // failed `--export-mid-sf2` still exited 0 when the hub dump (which ran later and succeeded) was the last to
  // fire - the audit's "exit-masks-failure" finding. The code is the verdict on BOTH requested exports.
  auto anyExportFailed = std::make_shared<bool>(false);
  if (parser.isSet(opts.exportMidSf2Option)) ++*pendingExports;
  if (parser.isSet(opts.exportHubOption)) ++*pendingExports;

  // THE MIDI/SF2 EXPORT WITHOUT A DIALOG (2026-11-16, the --export-psf seam's pattern): after ANY load
  // path has run, `--export-mid-sf2 <stem>` writes the pair and reports, so a script can parse the files
  // the same way the user's DAW will read them. The timer gives the load flags (gc-set/psf/spc/rom) the
  // same synchronous-before-loop ordering the psf export above relies on.
  if (parser.isSet(opts.exportMidSf2Option)) {
    const QString stem = parser.value(opts.exportMidSf2Option);
    // THE MIDI IMPORT RUNS AFTER THIS TIMER BY ITS OWN DESIGN (1600 ms), so exporting a MIDI-imported
    // session headlessly has to wait for it; otherwise the flag reports "no song is loaded" for a session
    // the same command line just built.
    const int exportDelayMs = parser.isSet(opts.importMidiOption) ? 2400 : 900;
    QTimer::singleShot(exportDelayMs, &window,
                       [&window, &app, stem, &quitCleanly, pendingExports, anyExportFailed]() {
      std::string exportError;
      std::vector<std::string> exportReport;
      const bool wrote = window.exportMidiSf2ForCheck(stem, &exportReport, &exportError);
      for (const std::string& line : exportReport) std::printf("%s\n", line.c_str());
      std::printf("export-mid-sf2: %s%s\n", wrote ? "wrote the pair" : "FAILED",
                  exportError.empty() ? "" : (" - " + exportError).c_str());
      std::fflush(stdout);
      if (!wrote) *anyExportFailed = true;
      if (--*pendingExports == 0) quitCleanly(*anyExportFailed ? 1 : 0);
    });
  }

  // THE CENTRAL FORMAT ITSELF (2026-11-16): the pair above is only as right as the hub it describes, so the
  // check reads the very document the export consumed (the same HUB0 JSON a project file stores).
  if (parser.isSet(opts.exportHubOption)) {
    const QString path = parser.value(opts.exportHubOption);
    // AFTER the pair's own timer: the hub must describe the session the pair was written from, and a dump that
    // fires first would be a document the export never read.
    const int hubDelayMs = parser.isSet(opts.importMidiOption) ? 3000 : 1400;
    QTimer::singleShot(hubDelayMs, &window,
                       [&window, &app, path, &quitCleanly, pendingExports, anyExportFailed]() {
      std::string error;
      const bool wrote = window.exportHubForCheck(path, &error);
      // THE PROJECTION'S OWN REPORT prints with the dump: the hub is what both exported files describe, and its
      // report names every lane and every count the projection decided (including the named losses).
      const QStringList hubReport = window.sessionHubReportForCheck().split(QLatin1Char('\n'));
      for (const QString& line : hubReport) {
        if (!line.isEmpty()) std::printf("%s\n", line.toUtf8().constData());
      }
      std::printf("export-hub: %s%s\n", wrote ? "wrote the session hub" : "FAILED",
                  error.empty() ? "" : (" - " + error).c_str());
      std::fflush(stdout);
      if (!wrote) *anyExportFailed = true;
      if (--*pendingExports == 0) quitCleanly(*anyExportFailed ? 1 : 0);
    });
  }

  // THE IMPULSE TRACKER EXPORT WITHOUT A DIALOG (2026-12-03). The report behind this seam was the Conker
  // "Rock Solid" -> `.it` conversion's cutoff calibration, so the check drives the Export dialog's own
  // `exportItModule` - the body that hands the writer the source driver, which is what makes a Conker
  // key-tracked CC34 become an absolute Zxx - and prints the module's own report.
  if (parser.isSet(opts.exportItOption)) {
    ++*pendingExports;
    const QString path = parser.value(opts.exportItOption);
    QTimer::singleShot(900, &window,
                       [&window, &app, path, &quitCleanly, pendingExports, anyExportFailed]() {
      const std::vector<std::string> lines = window.itExportForCheck(path);
      bool failed = false;
      for (const std::string& line : lines) {
        std::printf("%s\n", line.c_str());
        if (line.find("FAIL") != std::string::npos) failed = true;
      }
      std::fflush(stdout);
      if (failed) *anyExportFailed = true;
      if (--*pendingExports == 0) quitCleanly(*anyExportFailed ? 1 : 0);
    });
  }

  // THE SAME EXPORT THROUGH THE BUTTON'S PATH. The save picker is answered with the given path so the
  // dialog's own slot, host resolution and container alignment all run - the half `--export-psf` cannot
  // see, and the half that shipped "the sequence at 0x0 is not inside the song's own overlay".
  if (parser.isSet(opts.exportPsfDialogOption)) {
    const QString path = parser.value(opts.exportPsfDialogOption);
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

  // THE USER'S SCENARIO 1. Runs after the song is loaded; it drives the three SNES writers itself, so it
  // needs no `--output-driver`. Any FAIL line makes the run exit non-zero.
  if (parser.isSet(opts.convertTestOption)) {
    const QString outDir = parser.value(opts.convertTestOption).isEmpty()
                               ? QStringLiteral("scratch/selftest-convert")
                               : parser.value(opts.convertTestOption);
    QTimer::singleShot(900, [&window, &app, outDir, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.convertSelfTest(outDir)) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("convert self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // THE IMPORT AS DATA. One CSV row per landed event, so the NES side of the register-call comparison
  // (the APU write trace from Mesen) can be diffed against this by script instead of by eye.
  if (parser.isSet(opts.nesNotesOption)) {
    const QString path = parser.value(opts.nesNotesOption);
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
  if (parser.isSet(opts.snesModalOption)) {    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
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

  // EVERY INPUT DRIVER TO EVERY OUTPUT DRIVER (the user's 2026-11-12 rule). The matrix is long-running
  // (every family's load, then every registered output driver), so it runs from a single-shot after the
  // window exists - the same seam the other check flags use.
  if (parser.isSet(QStringLiteral("selftest-mapping-matrix"))) {
    QTimer::singleShot(800, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.mappingMatrixReport()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("%s\n", line.c_str());
      }
      std::printf("mapping matrix self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  // EVERY DIVIDER MOVES AND IS REMEMBERED. Needs no song and no ROM: it drives the splitter's own handles
  // and the record/apply pair a drag and a restart use.
  if (parser.isSet(opts.dividersOption)) {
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
  if (parser.isSet(opts.nesImportOption)) {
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

  // THE NINTENDO 64 OPEN ROUTE'S SELF-TEST (docs/165-170, 2026-11-09). Drives `openN64FileForCheck` — the
  // shipping loader + driver import — on whatever `AKSEQ_N64_DIR` names, and reports the located song count,
  // the imported model and the bank/degraded reason. A FAIL line exits non-zero; absent fixtures are a SKIP,
  // never a pass.
  if (parser.isSet(opts.n64TestOption)) {
    QTimer::singleShot(700, [&window, &app, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.n64ImportSelfTest()) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("n64 import self-test: %s\n", ok ? "PASS" : "FAIL");
      std::fflush(stdout);
      quitCleanly(ok ? 0 : 1);
    });
  }

  if (parser.isSet(opts.loadingProgressSelfTestOption)) {
    const QString shotPath =
        parser.isSet(opts.shotOption) ? parser.value(opts.shotOption) : QString();
    QTimer::singleShot(700, [&window, shotPath, &quitCleanly]() {
      bool ok = true;
      for (const std::string& line : window.loadingProgressSelfTest(shotPath)) {
        if (line.find("FAIL") != std::string::npos) ok = false;
        std::printf("  %s\n", line.c_str());
      }
      std::printf("loading progress self-test: %s\n", ok ? "PASS" : "FAIL");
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
    if (parser.isSet(opts.mcpPortOption)) {
      mcpPort = parser.value(opts.mcpPortOption).toInt(&portOk);
      if (!portOk || mcpPort < 0 || mcpPort > 65535) {
        std::fprintf(stderr, "--mcp-port: expected a port number 0..65535\n");
        return 1;
      }
    } else {
      // `_dupenv_s` rather than `getenv`: the CRT deprecates the latter (C4996) and this tree holds a
      // zero-warning bar, not merely a zero-error one.
#ifdef _WIN32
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
#else
      if (const char* envValue = std::getenv("AKSEQ_MCP_PORT"); envValue != nullptr && envValue[0] != '\0') {
        mcpPort = std::atoi(envValue);
        if (mcpPort < 0 || mcpPort > 65535) {
          std::fprintf(stderr, "AKSEQ_MCP_PORT: expected a port number 0..65535\n");
          return 1;
        }
      }
#endif
    }
    if (mcpPort > 0) {
      // THE WINDOW OWNS THE SEAM. It has already applied the stored switch in its constructor; this
      // call pushes the command line's port through the SAME members, so the flag and the settings
      // file converge on one listener path instead of racing two. The seam's own rules are unchanged:
      // the trace rings are enabled only with the server, and a seam that cannot start is a warning
      // rather than a failure to launch.
      window.startMcpFromCommandLine(mcpPort);
    }
    // THE SERVER IS STOPPED HOWEVER IT STARTED, and that is a defect fix rather than tidying: the stored
    // switch in the settings file starts the listener from the WINDOW's constructor, so the shutdown
    // handler used to be connected only for `--mcp-port` - and a launch whose settings said `mcpActive=1`
    // (this workspace's settings did) exited with 0xC0000409 FAST_FAIL_FATAL_APP_EXIT in ucrtbase at
    // teardown: every `--ui-strings`/`--selftest-*` run reported its result and then crash-exited.
    // Measured 2026-10-22: same binary, exit 0 with no settings file, crash with `mcpActive=1`;
    // `stop()` is a no-op when nothing started, so the connect is unconditional.
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [] { akseq::mcp::stop(); });
  }


  std::fflush(stderr);

  return app.exec();
}
