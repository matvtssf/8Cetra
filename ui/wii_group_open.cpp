// Akao Sequencer — the Wii 2A03 channel-group open, the shell side of "Open Group" (2026-12-06).
//
// THE USER'S REPORT. "when a Mega Man 9 or 10 song is loaded, it loads the sequence in individual channels
// because the original composer did it that way so that real time sound effects could mimic the channel
// limitations of the 2A03 NES ... When MM9 or 10 is loaded, allow a new button called 'Open Group' which
// opens all 4 sequences consolidated in order (s1/s2/TR/NO) so all sequences can play back together." The
// button lives in the song-list preview modal, beside Open, and acts on the row the user highlighted.
//
// WHAT LIVES HERE. The shell entry points that verb needs: whether a CATALOGUE ROW of the loaded set belongs
// to a channel group, which documents the group would consolidate (the button's hint), the open itself, the
// accept branch the modal's button leads to, and a check hook that presses the real button. The import is
// `codec::wii::importBrsarGroup` behind `ImportOptions::groupSequences`, and the result funnels through the
// SAME `loadGcImportedSong` a single-document open uses, so a group document is adopted exactly like any other
// song (hub score, bank, native material, velocities, effect rack, song list).
//
// WHY ITS OWN TRANSLATION UNIT. `shell.cpp` is the shared file several agents edit at once; keeping this
// feature's shell code out of it means the group open can be built, reviewed and committed without touching
// a line of it.

#include "shell.h"

#include "akseq/codec/wii/wii_import.h"
#include "akseq/driver/registry.h"
#include "io_dialogs.h"

#include <QPushButton>
#include <QStatusBar>

#include <cctype>

namespace akseq::ui {

namespace {

// The BRSAR of the loaded Wii set, or nothing when the session's source is not a Wii JAudio2 set. `parseWiiSet`
// answers with a span INTO `setBytes`, so this returns a view the caller must not outlive the session.
[[nodiscard]] akseq::codec::wii::Result<std::span<const std::uint8_t>> loadedWiiBrsar(
    const std::vector<std::uint8_t>& setBytes) {
  if (setBytes.empty() || !akseq::codec::wii::looksLikeWiiSet(setBytes)) {
    return {.error = {.code = akseq::base::Code::BadSignature,
                      .detail = "the session's source is not a Wii JAudio2 set", .offset = 0}};
  }
  return akseq::codec::wii::parseWiiSet(setBytes);
}

}  // namespace

// IS THIS SET MEGA MAN 9 / MEGA MAN 10? (the user, 2026-12-07: "make the Open Group button only show when Mega
// Man 9 and Mega Man 10 music is played ... right now it's showing for other drivers, and when you click it, it
// opens an unrelated Mega Man song".)
//
// THE SIGNAL IS THE ARCHIVE'S OWN NAME, which travels INSIDE the set envelope (`rockman9.brsar`; Mega Man 10's
// is the same shape). Nothing inside the BRSAR names the game - measured on the fixture: 232 symbol names, not
// one carrying a game name - so the member name is the only positive answer. Because it lives in the envelope,
// the answer cannot outlive the bytes it describes: a session that loads another source has another envelope.
// A set whose archive is named anything else (the Wii Shop Channel's `IplSound.brsar`, FF4 Wii, a GameCube
// set, a PSF folder) is NOT offered the button at all.
namespace {

[[nodiscard]] bool looksLikeMegaManArchive(std::string_view name) {
  if (name.empty()) return false;
  std::string flat;
  flat.reserve(name.size());
  for (const char c : name) {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      flat += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
  }
  // Rockman is the Japanese name of the same series, and both spellings appear on rips; the digits are what
  // separate the two games this feature is for from every other Wii JAudio2 title.
  for (const char* token : {"rockman9", "rockman10", "megaman9", "megaman10", "mm9", "mm10"}) {
    if (flat.find(token) != std::string::npos) return true;
  }
  return false;
}

}  // namespace

bool MainWindow::canOpenWiiGroup(int row) const {
  if (row < 0) return false;
  if (!looksLikeMegaManArchive(akseq::codec::wii::wiiSetBrsarName(gcSetBytes_))) return false;
  const auto brsar = loadedWiiBrsar(gcSetBytes_);
  if (!brsar.ok()) return false;
  // A group needs the row's own document name to carry a channel suffix AND at least one sibling; the lookup
  // refuses both by name, and a refusal is exactly "there is no group to open".
  return akseq::codec::wii::listBrsarGroup(brsar.value, row).ok();
}

QString MainWindow::wiiGroupDetail(int row) const {
  if (row < 0) return QString();
  const auto brsar = loadedWiiBrsar(gcSetBytes_);
  if (!brsar.ok()) return QString();
  const auto members = akseq::codec::wii::listBrsarGroup(brsar.value, row);
  if (!members.ok()) return QString();
  QStringList parts;
  parts.reserve(static_cast<int>(members.value.size()));
  for (const akseq::codec::wii::WiiGroupMember& member : members.value) {
    parts << QString::fromStdString(member.part);
  }
  return parts.join(QStringLiteral(" / "));
}

bool MainWindow::openWiiGroup(int row, QString* error) {
  if (error != nullptr) error->clear();
  if (!canOpenWiiGroup(row)) {
    if (error != nullptr) {
      *error = QString::fromStdString(akseq::loc::tr("songlist.group.open.none"));
    }
    return false;
  }
  // THE SAME UNSAVED-EDIT QUESTION EVERY OTHER OPEN ASKS. A group open replaces the session's document, so
  // an edited song must not be thrown away without the user's answer.
  if (isSongUnsaved() && !suppressModals_) {
    UnsavedChangesDialog dlg(theme_, this);
    if (dlg.exec() != QDialog::Accepted) return false;
  }
  stopSongListPreview();

  const akseq::driver::InputDriver* gcDriver = nullptr;
  for (const akseq::driver::InputDriver* driver : akseq::driver::inputDrivers()) {
    if (driver->id() == "gc") gcDriver = driver;
  }
  if (gcDriver == nullptr) {
    if (error != nullptr) *error = QStringLiteral("the gc input driver is not registered in this build");
    return false;
  }

  const std::string rowTitle =
      (row < static_cast<int>(gcSongTitles_.size())) ? gcSongTitles_[static_cast<std::size_t>(row)]
                                                     : std::string();
  akseq::driver::InputBytes input;
  input.kind = akseq::driver::InputKind::SetImage;
  input.image = gcSetBytes_;
  akseq::driver::ImportOptions options;
  options.sourceSlot = row;
  options.groupSequences = true;
  auto imported = runWithLoadingProgress(
      QString::fromStdString(akseq::loc::tr("progress.gc.importing", {{"title", rowTitle}})),
      QString::fromStdString(gcSourcePath_.filename().string()),
      [&](akseq::ui::LoadingProgressReporter&) { return gcDriver->read(input, options); });
  if (!imported.ok()) {
    if (error != nullptr) *error = QString::fromStdString(imported.error.detail);
    return false;
  }

  // THE TITLE IS THE GROUP'S OWN — the base name its documents share (`SEQ_STAGESELECT`), not the row that was
  // highlighted (`SEQ_STAGESELECT_S1`) — so the window and the Song Info pane name what is actually on screen.
  const std::string title = imported.value.songName;
  const std::size_t tracks = imported.value.hubScore.tracks.size();
  std::size_t documents = 0;
  {
    // The member count for the status line, read from the same lookup that decided the group exists rather
    // than parsed back out of a rendered string.
    const auto brsar = loadedWiiBrsar(gcSetBytes_);
    if (brsar.ok()) {
      const auto members = akseq::codec::wii::listBrsarGroup(brsar.value, row);
      if (members.ok()) documents = members.value.size();
    }
  }
  const std::string provenance = "gc: " + gcSourcePath_.string();
  // `groupOpen` RIDES INTO THE RECENT ENTRY (2026-12-07, the recents report): this fact is what makes
  // File > Open Recent > Songs restore the consolidated group instead of the member row's single
  // document. Without it the entry's label said "SEQ_STAGESELECT" while the click loaded "_S2" alone.
  if (!loadGcImportedSong(std::move(imported.value), title, provenance, row, error,
                          /*groupOpen=*/true)) {
    return false;
  }
  statusBar()->showMessage(
      QString::fromStdString(akseq::loc::tr("status.gc.group", {{"title", title},
                                                                {"documents", std::to_string(documents)},
                                                                {"tracks", std::to_string(tracks)}})),
      8000);
  return true;
}

bool MainWindow::applyGroupOpenFromDialog(SongListDialog& dialog, QString* error) {
  // THE PICKER MUST BE THE SET'S OWN. This is the defect the user reported: a picker over ANY other source
  // (a PSF folder, a ROM, an N64 set) answered the row query out of the Mega Man set the session still held,
  // so the button appeared there and pressing it imported that row number out of the stale Mega Man archive.
  // A group open is only ever legal from the GameCube/Wii picker's own list, whose rows ARE this set's rows.
  if (dialog.mode() != SongListDialog::Mode::Gc) {
    if (error != nullptr) {
      *error = QStringLiteral("Open Group belongs to the GameCube/Wii song picker, not to this list");
    }
    return false;
  }
  if (!dialog.groupOpenRequested()) {
    if (error != nullptr) *error = QStringLiteral("the dialog was not accepted with Open Group");
    return false;
  }
  return openWiiGroup(dialog.selectedRow(), error);
}

// THE RECENT ENTRY'S RESTORE BODY (2026-12-07, the user's recents report): "when a user selects the most
// recent slot, it's not loading the 4 sequences grouped, it's only loading the one sequence that was
// loaded ... the grouped opening should open when someone opens the recent entry". A group entry carries
// the set path plus the member row that was highlighted; the set must be installed before `openWiiGroup`
// can answer anything about it, and the install must import NOTHING — a suppressed auto-open of document
// 0 would both waste an import and record a single-document entry no group asked for.
bool MainWindow::reopenWiiGroupFromSource(const std::filesystem::path& sourcePath, int row,
                                          QString* error) {
  if (error != nullptr) error->clear();
  if (gcSourcePath_ != sourcePath || gcSetBytes_.empty()) {
    if (!openGcSource(sourcePath, -1, error, QString(), /*installOnly=*/true)) return false;
  }
  return openWiiGroup(row, error);
}

// THE CHECK HOOK, AND WHAT IT WOULD CATCH. Each stage fails on a distinct absence: no record means the
// group open never reached the recents tail; a `groupOpen`-less record means the fact is lost at
// recording; a round-trip mismatch means the settings file cannot carry it across a restart; and a
// track count that drops between the button's own open and `openRecentSongEntry` is the original
// report itself — the menu click loading the one member document. The menu action is called for real,
// not a twin of it, because the defect this exists to catch lived exactly there.
bool MainWindow::reopenRecentGroupForCheck(QString* report) {
  if (report != nullptr) report->clear();
  const auto fail = [report](const char* why) {
    if (report != nullptr) *report = QStringLiteral("recent-group: FAIL ") + QString::fromLatin1(why);
    return false;
  };
  QString openReport;
  if (!clickOpenGroupForCheck(&openReport)) {
    return fail(("the group open itself did not pass: " + openReport.toStdString()).c_str());
  }
  // THE RECORD the button's load left behind — the label the menu shows and the fact a restart reads.
  if (recentSongRecordCalls_ == 0) return fail("the group open recorded no recent-song entry");
  const akseq::config::Settings::RecentSongEntry recorded = lastRecentSongRecord_;
  if (recorded.kind != "gc") return fail("the recorded entry is not a gc entry");
  if (!recorded.groupOpen) return fail("the group open recorded a single-document entry");
  if (recorded.songIndex != gcActiveSongIndex_) {
    return fail("the recorded row is not the row the button opened");
  }
  if (recorded.label != songDisplayTitle_) {
    return fail("the recorded label is not the group's own name");
  }
  const std::size_t directTracks = sessionHubScore_.tracks.size();
  const QString directTitle = QString::fromStdString(songDisplayTitle_);

  // THE FILE IS THE ONLY THING THAT SURVIVES A RESTART: the entry goes through the real writer and
  // parser, and what the parser hands back is what the menu click gets.
  akseq::config::Settings persisted;
  persisted.recentSongs.push_back(recorded);
  const akseq::config::Settings readBack =
      akseq::config::parseSettings(akseq::config::formatSettings(persisted));
  if (readBack.recentSongs.size() != 1) return fail("the entry did not survive the settings round-trip");
  const akseq::config::Settings::RecentSongEntry restored = readBack.recentSongs.front();
  if (!restored.groupOpen || restored.songIndex != recorded.songIndex ||
      restored.sourcePath != recorded.sourcePath || restored.label != recorded.label) {
    return fail("the group fact did not survive the settings round-trip");
  }

  // THE MENU ACTION ITSELF: `File > Open Recent > Songs`, clicked on the entry as the file held it —
  // and in the state a recents click usually finds the app in, NOTHING installed: the set has to come
  // back from the entry's own path before the group can open. Clearing it here is what a restart looks
  // like to this body, so the install-only first step of the restore is part of what runs.
  gcSetBytes_.clear();
  gcSongTitles_.clear();
  gcSourcePath_.clear();
  openRecentSongEntry(restored);
  if (sessionHubScore_.tracks.size() != directTracks) {
    return fail(("the recent entry loaded " +
                 std::to_string(sessionHubScore_.tracks.size()) + " track(s) where the group has " +
                 std::to_string(directTracks))
                    .c_str());
  }
  if (songDisplayTitle_ != directTitle.toStdString()) {
    return fail("the recent entry loaded a different title");
  }
  if (gcActiveSongIndex_ != restored.songIndex) {
    return fail("the recent entry left the active row elsewhere");
  }
  std::size_t notes = 0;
  for (const akseq::hub::HubTrack& track : sessionHubScore_.tracks) notes += track.notes.size();
  if (report != nullptr) {
    *report = QStringLiteral("recent-group: PASS row %1 -> %2, %3 track(s), %4 note(s) "
                             "(restored through a settings round-trip)")
                  .arg(restored.songIndex)
                  .arg(directTitle)
                  .arg(static_cast<qulonglong>(directTracks))
                  .arg(static_cast<qulonglong>(notes));
  }
  return true;
}

// A CHECK HOOK, NOT A SECOND PATH. The modal is what a user presses, and a headless run cannot press it, so
// this builds the SAME dialog `showSongListDialog` builds for a GameCube/Wii set, seeds it on row 0 and clicks
// the real button; the accept branch it then runs is `applyGroupOpenFromDialog`, the one the shell runs after
// `exec()`. A check that called `openWiiGroup` directly would pass with the button unwired, which is exactly
// the defect this shape exists to catch.
bool MainWindow::clickOpenGroupForCheck(QString* report) {
  if (report != nullptr) report->clear();
  const auto fail = [report](const char* why) {
    if (report != nullptr) *report = QStringLiteral("open-group: FAIL ") + QString::fromLatin1(why);
    return false;
  };
  if (gcSetBytes_.empty() || gcSongTitles_.empty()) return fail("no GameCube/Wii set is installed");
  // THE OTHER PICKERS OFFER NOTHING (the user's report, 2026-12-07): a picker over any other source must not
  // show the button even while a Mega Man set is installed, because the shell installs the query for the
  // GameCube/Wii picker only. This builds a folder picker the way `showSongListDialog` builds one - no query -
  // over a row of its own, and requires the button to stay hidden.
  {
    SongListDialog folderDialog(theme_, SongListDialog::Mode::Folder, this);
    folderDialog.setFolderSongs({std::filesystem::path("song.minipsf")}, 0);
    auto* folderButton = folderDialog.findChild<QPushButton*>(QStringLiteral("songListGroupOpen"));
    if (folderButton == nullptr) return fail("the song-list modal has no Open Group button");
    if (!folderButton->isHidden()) {
      return fail("a folder picker offers Open Group while a Mega Man set is installed");
    }
  }
  SongListDialog dialog(theme_, SongListDialog::Mode::Gc, this);
  dialog.setGroupQuery([this](int row, QString* detail) {
    if (!canOpenWiiGroup(row)) return false;
    if (detail != nullptr) *detail = wiiGroupDetail(row);
    return true;
  });
  dialog.setCatalogSongs(gcCollectionCatalog(), SongListDialog::Mode::Gc, {}, "gc", 0, -1);
  auto* button = dialog.findChild<QPushButton*>(QStringLiteral("songListGroupOpen"));
  if (button == nullptr) return fail("the song-list modal has no Open Group button");
  // `isHidden()`, not `isVisible()`: the check never shows the modal, so the button's own state is the fact.
  if (button->isHidden()) return fail("the Open Group button is not offered for row 0");
  button->click();
  if (!dialog.groupOpenRequested()) return fail("the button did not carry its intent to the shell");
  QString error;
  if (!applyGroupOpenFromDialog(dialog, &error)) {
    return fail(error.isEmpty() ? "the group did not open" : error.toUtf8().constData());
  }
  std::size_t notes = 0;
  for (const akseq::hub::HubTrack& track : sessionHubScore_.tracks) notes += track.notes.size();
  if (report != nullptr) {
    *report = QStringLiteral("open-group: PASS row %1 -> %2, %3 track(s), %4 note(s)")
                  .arg(dialog.selectedRow())
                  .arg(QString::fromStdString(songDisplayTitle_))
                  .arg(static_cast<qulonglong>(sessionHubScore_.tracks.size()))
                  .arg(static_cast<qulonglong>(notes));
  }
  return true;
}

}  // namespace akseq::ui
