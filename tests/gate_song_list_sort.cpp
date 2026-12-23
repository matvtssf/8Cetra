// gate_song_list_sort — verifies the shared song-list sort dropdown ("Sort by Name" / "Sort by Filename")
// on both SongListDialog (modal) and SongListPane (sidebar).

#include "song_list_dialog.h"
#include "song_list_pane.h"
#include "song_list_sort.h"
#include "theme.h"
#include "transport_button.h"

#include "akseq/collection/song_catalog.h"
#include "akseq/loc/loc.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QTemporaryDir>
#include <QToolButton>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& label, const std::string& detail = {}) {
  if (cond) {
    std::printf("PASS: %s\n", label.c_str());
  } else {
    ++gFailures;
    if (detail.empty()) {
      std::printf("FAIL: %s\n", label.c_str());
    } else {
      std::printf("FAIL: %s (%s)\n", label.c_str(), detail.c_str());
    }
  }
}

void writeTestSpc(const std::filesystem::path& path, const char* songTitle) {
  std::vector<std::uint8_t> bytes(0x10200, 0);
  const char magic[] = "SNES-SPC700 Sound File Data v0.30";
  std::memcpy(bytes.data(), magic, sizeof(magic) - 1);
  bytes[0x23] = 26;  // has ID666 tag
  const std::size_t len = std::min<std::size_t>(std::strlen(songTitle), 32);
  std::memcpy(bytes.data() + 0x2E, songTitle, len);
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<std::string> listTexts(const QListWidget* list) {
  std::vector<std::string> out;
  if (list == nullptr) return out;
  out.reserve(static_cast<std::size_t>(list->count()));
  for (int i = 0; i < list->count(); ++i) {
    out.push_back(list->item(i)->text().toStdString());
  }
  return out;
}

std::vector<int> listLogicalIndices(const QListWidget* list) {
  std::vector<int> out;
  if (list == nullptr) return out;
  out.reserve(static_cast<std::size_t>(list->count()));
  for (int i = 0; i < list->count(); ++i) {
    out.push_back(akseq::ui::songListLogicalRow(list, i));
  }
  return out;
}

std::string joinVec(const std::vector<std::string>& v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (i > 0) out += ", ";
    out += "\"" + v[i] + "\"";
  }
  out += "]";
  return out;
}

std::string joinInts(const std::vector<int>& v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (i > 0) out += ", ";
    out += std::to_string(v[i]);
  }
  out += "]";
  return out;
}

void maybeSaveShot(QWidget& widget, const QString& shotDir, const QString& filename) {
  if (shotDir.isEmpty()) return;
  QDir().mkpath(shotDir);
  widget.show();
  QApplication::processEvents();
  const QString fullPath = QDir(shotDir).filePath(filename);
  widget.grab().save(fullPath);
  std::printf("SHOT: %s\n", fullPath.toUtf8().constData());
}

void activateSort(QComboBox* combo, int index) {
  QMetaObject::invokeMethod(combo, "activated", Qt::DirectConnection, Q_ARG(int, index));
  QApplication::processEvents();
}

void testLocaleKeys() {
  const char* keys[] = {
      "songlist.sort.placeholder",
      "songlist.sort.byName",
      "songlist.sort.byFilename",
      "songlist.sort.hint",
  };
  for (const auto loc : {akseq::loc::Locale::English, akseq::loc::Locale::Japanese}) {
    akseq::loc::setLocale(loc);
    const char* lang = akseq::loc::localeName(loc);
    for (const char* key : keys) {
      const std::string val = akseq::loc::tr(key);
      check(!val.empty() && val != key, std::string("loc ") + lang + " " + key, "got: " + val);
    }
  }
  akseq::loc::setLocale(akseq::loc::Locale::English);
}

void checkLayout(QWidget& surface, const std::string& prefix, QLineEdit** outFilter,
                 QComboBox** outCombo, QListWidget** outList) {
  auto* filter = surface.findChild<QLineEdit*>(QStringLiteral("songListFilter"));
  auto* combo = surface.findChild<QComboBox*>(QStringLiteral("songListSort"));
  auto* list = surface.findChild<QListWidget*>(QStringLiteral("songListDialogList"));
  check(filter != nullptr, prefix + " filter widget exists");
  check(combo != nullptr, prefix + " sort combo exists");
  check(list != nullptr, prefix + " list widget exists");
  if (filter != nullptr && combo != nullptr) {
    QWidget* parent = filter->parentWidget();
    const bool sameParent = parent != nullptr && parent == combo->parentWidget();
    auto* row = parent != nullptr ? qobject_cast<QHBoxLayout*>(parent->layout()) : nullptr;
    const bool rightOfFilter =
        sameParent && row != nullptr && row->indexOf(combo) > row->indexOf(filter);
    check(rightOfFilter, prefix + " sort combo sits right of filter in horizontal row");
    check(combo->count() == 2, prefix + " sort combo has 2 options",
          "count=" + std::to_string(combo->count()));
    check(combo->currentIndex() == -1, prefix + " sort combo starts unselected (source order)",
          "index=" + std::to_string(combo->currentIndex()));
  }
  *outFilter = filter;
  *outCombo = combo;
  *outList = list;
}

void testFolderAndCatalogOnDialog(const std::vector<std::filesystem::path>& spcPaths,
                                  const QString& shotDir) {
  const akseq::ui::Theme theme = akseq::ui::Theme::dark();
  akseq::ui::SongListDialog dialog(theme, akseq::ui::SongListDialog::Mode::Folder);
  QLineEdit* filter = nullptr;
  QComboBox* combo = nullptr;
  QListWidget* list = nullptr;
  checkLayout(dialog, "dialog", &filter, &combo, &list);
  if (filter == nullptr || combo == nullptr || list == nullptr) return;

  int lastPreviewRow = -1;
  QObject::connect(&dialog, &akseq::ui::SongListDialog::previewPlayRequested,
                   [&lastPreviewRow](int row) { lastPreviewRow = row; });

  dialog.setFolderSongs(spcPaths, 0);
  QApplication::processEvents();
  check(listLogicalIndices(list) == std::vector<int>({0, 1, 2}), "dialog folder initial order",
        joinInts(listLogicalIndices(list)));
  maybeSaveShot(dialog, shotDir, QStringLiteral("dialog_folder_default.png"));

  // Sort by Name ascending: z_01(Alpha)=0, m_03(Middle)=2, a_02(Zebra)=1
  activateSort(combo, akseq::ui::kSongListSortByName);
  check(listLogicalIndices(list) == std::vector<int>({0, 2, 1}), "dialog folder Name asc order",
        joinInts(listLogicalIndices(list)));
  check(combo->itemText(0).endsWith(QStringLiteral("\u25b2")), "dialog Name asc shows up arrow",
        combo->itemText(0).toStdString());
  check(!combo->itemText(1).contains(QStringLiteral("\u25b2")) &&
            !combo->itemText(1).contains(QStringLiteral("\u25bc")),
        "dialog Filename has no arrow while Name active");
  maybeSaveShot(dialog, shotDir, QStringLiteral("dialog_folder_name_asc.png"));

  // Selecting visual row 2 (a_02 / Zebra) must return logical index 1 and emit logical 1 on preview
  list->setCurrentRow(2);
  QApplication::processEvents();
  check(dialog.selectedRow() == 1, "dialog selectedRow returns logical index after sort",
        "got=" + std::to_string(dialog.selectedRow()));
  auto* playBtn = dialog.findChild<QToolButton*>();
  if (playBtn != nullptr) {
    playBtn->click();
    check(lastPreviewRow == 1, "dialog previewPlayRequested emits logical index",
          "got=" + std::to_string(lastPreviewRow));
  }

  // Re-activate Name -> descending: 1, 2, 0
  activateSort(combo, akseq::ui::kSongListSortByName);
  check(listLogicalIndices(list) == std::vector<int>({1, 2, 0}), "dialog folder Name desc order",
        joinInts(listLogicalIndices(list)));
  check(combo->itemText(0).endsWith(QStringLiteral("\u25bc")), "dialog Name desc shows down arrow",
        combo->itemText(0).toStdString());

  // Activate Filename -> ascending: a_02.spc(1), m_03.spc(2), z_01.spc(0)
  activateSort(combo, akseq::ui::kSongListSortByFilename);
  check(listLogicalIndices(list) == std::vector<int>({1, 2, 0}), "dialog folder Filename asc order",
        joinInts(listLogicalIndices(list)));
  check(listTexts(list) == std::vector<std::string>({"a_02.spc", "m_03.spc", "z_01.spc"}),
        "dialog folder Filename asc switches labels to filenames", joinVec(listTexts(list)));
  check(combo->itemText(1).endsWith(QStringLiteral("\u25b2")), "dialog Filename asc shows up arrow",
        combo->itemText(1).toStdString());

  // Re-activate Filename -> descending: z_01.spc(0), m_03.spc(2), a_02.spc(1)
  activateSort(combo, akseq::ui::kSongListSortByFilename);
  check(listLogicalIndices(list) == std::vector<int>({0, 2, 1}),
        "dialog folder Filename desc order", joinInts(listLogicalIndices(list)));
  check(listTexts(list) == std::vector<std::string>({"z_01.spc", "m_03.spc", "a_02.spc"}),
        "dialog folder Filename desc labels", joinVec(listTexts(list)));
  maybeSaveShot(dialog, shotDir, QStringLiteral("dialog_folder_filename_desc.png"));

  // Switch back to Name -> restores song name labels sorted ascending
  activateSort(combo, akseq::ui::kSongListSortByName);
  const auto restored = listTexts(list);
  const bool namesRestored = restored.size() == 3 &&
                             restored[0].find("Alpha Theme") != std::string::npos &&
                             restored[1].find("Middle Tune") != std::string::npos &&
                             restored[2].find("Zebra March") != std::string::npos;
  check(namesRestored, "dialog switching back to Name restores song names", joinVec(restored));

  // Catalog / ROM mode with sequence subtitles
  akseq::collection::SongCatalog catalog;
  catalog.driverId = "n64";
  catalog.sourceName = "Test N64 ROM";
  catalog.music = {
      {akseq::collection::SongKind::Music, "Zelda's Lullaby", 10, 0, 100, false, true},
      {akseq::collection::SongKind::Music, "Boss Battle", 20, 0, 200, false, true},
      {akseq::collection::SongKind::Music, "Title Theme", 30, 0, 300, false, true},
  };
  const std::vector<std::string> subtitles = {"seq_103.aseq", "seq_2.aseq", "seq_50.aseq"};

  akseq::ui::SongListDialog romDialog(theme, akseq::ui::SongListDialog::Mode::N64);
  QLineEdit* romFilter = nullptr;
  QComboBox* romCombo = nullptr;
  QListWidget* romList = nullptr;
  checkLayout(romDialog, "romDialog", &romFilter, &romCombo, &romList);
  romDialog.setCatalogSongs(catalog, akseq::ui::SongListDialog::Mode::N64, {}, "n64", 0, -1,
                            subtitles);
  QApplication::processEvents();

  activateSort(romCombo, akseq::ui::kSongListSortByName);
  check(listTexts(romList) ==
            std::vector<std::string>({"Boss Battle", "Title Theme", "Zelda's Lullaby"}),
        "romDialog Name asc", joinVec(listTexts(romList)));

  activateSort(romCombo, akseq::ui::kSongListSortByName);
  check(listTexts(romList) ==
            std::vector<std::string>({"Zelda's Lullaby", "Title Theme", "Boss Battle"}),
        "romDialog Name desc", joinVec(listTexts(romList)));

  activateSort(romCombo, akseq::ui::kSongListSortByFilename);
  check(listTexts(romList) ==
            std::vector<std::string>({"seq_2.aseq", "seq_50.aseq", "seq_103.aseq"}),
        "romDialog Filename asc uses natural sequence names", joinVec(listTexts(romList)));
  romList->setCurrentRow(0);
  QApplication::processEvents();
  check(romDialog.selectedSong() != nullptr && romDialog.selectedSong()->sourceIndex == 20,
        "romDialog selectedSong sourceIndex matches seq_2.aseq (20)");
  romList->setCurrentRow(1);
  QApplication::processEvents();
  check(romDialog.selectedSong() != nullptr && romDialog.selectedSong()->sourceIndex == 30,
        "romDialog selectedSong sourceIndex matches seq_50.aseq (30)");
  romList->setCurrentRow(2);
  QApplication::processEvents();
  check(romDialog.selectedSong() != nullptr && romDialog.selectedSong()->sourceIndex == 10,
        "romDialog selectedSong sourceIndex matches seq_103.aseq (10)");

  activateSort(romCombo, akseq::ui::kSongListSortByFilename);
  check(listTexts(romList) ==
            std::vector<std::string>({"seq_103.aseq", "seq_50.aseq", "seq_2.aseq"}),
        "romDialog Filename desc", joinVec(listTexts(romList)));

  // Filter + Sort composition
  romFilter->setText(QStringLiteral("seq_50"));
  QApplication::processEvents();
  int visibleCount = 0;
  for (int i = 0; i < romList->count(); ++i) {
    if (!romList->isRowHidden(i)) ++visibleCount;
  }
  check(visibleCount == 1 && romDialog.selectedSong() != nullptr &&
            romDialog.selectedSong()->sourceIndex == 30,
        "romDialog filter+sort keeps only seq_50.aseq and selects sourceIndex 30");

  // ROM catalog with EMPTY subtitles falls back to song.title
  romFilter->clear();
  romDialog.setCatalogSongs(catalog, akseq::ui::SongListDialog::Mode::N64, {}, "n64", 0, -1, {});
  QApplication::processEvents();
  check(listTexts(romList) ==
            std::vector<std::string>({"Zelda's Lullaby", "Title Theme", "Boss Battle"}),
        "romDialog empty subtitles Filename desc falls back to title", joinVec(listTexts(romList)));
}

void testFolderAndCatalogOnPane(const std::vector<std::filesystem::path>& spcPaths,
                                const QString& shotDir) {
  const akseq::ui::Theme theme = akseq::ui::Theme::dark();
  akseq::ui::SongListPane pane(theme);
  pane.resize(900, 540);
  QLineEdit* filter = nullptr;
  QComboBox* combo = nullptr;
  QListWidget* list = nullptr;
  checkLayout(pane, "pane", &filter, &combo, &list);
  if (filter == nullptr || combo == nullptr || list == nullptr) return;

  int lastPreviewRow = -1;
  QObject::connect(&pane, &akseq::ui::SongListPane::previewPlayRequested,
                   [&lastPreviewRow](int row) { lastPreviewRow = row; });

  // Active row is logical index 1 (a_02.spc / Zebra March)
  pane.setFolderSongs(spcPaths, 1, 1);
  QApplication::processEvents();
  check(listLogicalIndices(list) == std::vector<int>({0, 1, 2}), "pane folder initial order");
  maybeSaveShot(pane, shotDir, QStringLiteral("pane_folder_default.png"));

  activateSort(combo, akseq::ui::kSongListSortByName);
  check(listLogicalIndices(list) == std::vector<int>({0, 2, 1}), "pane folder Name asc order",
        joinInts(listLogicalIndices(list)));
  const auto paneNameTexts = listTexts(list);
  check(paneNameTexts.size() == 3 &&
            paneNameTexts[2].find("[Active]") != std::string::npos &&
            paneNameTexts[0].find("[Active]") == std::string::npos,
        "pane Name asc keeps [Active] on active logical song", joinVec(paneNameTexts));
  check(pane.clickPreviewForCheck(1) && lastPreviewRow == 1,
        "pane clickPreviewForCheck maps logical row 1 after sort",
        "got=" + std::to_string(lastPreviewRow));
  maybeSaveShot(pane, shotDir, QStringLiteral("pane_folder_name_asc.png"));

  activateSort(combo, akseq::ui::kSongListSortByFilename);
  check(listLogicalIndices(list) == std::vector<int>({1, 2, 0}), "pane folder Filename asc order",
        joinInts(listLogicalIndices(list)));
  const auto paneFileTexts = listTexts(list);
  check(paneFileTexts ==
            std::vector<std::string>({"a_02.spc  [Active]", "m_03.spc", "z_01.spc"}),
        "pane Filename asc switches labels and preserves [Active]", joinVec(paneFileTexts));

  activateSort(combo, akseq::ui::kSongListSortByFilename);
  check(listLogicalIndices(list) == std::vector<int>({0, 2, 1}), "pane folder Filename desc order",
        joinInts(listLogicalIndices(list)));
  maybeSaveShot(pane, shotDir, QStringLiteral("pane_folder_filename_desc.png"));

  // Retranslate to Japanese while Filename desc is active
  akseq::loc::setLocale(akseq::loc::Locale::Japanese);
  pane.retranslate();
  QApplication::processEvents();
  check(combo->itemText(1).contains(QString::fromStdString(akseq::loc::tr("songlist.sort.byFilename"))) &&
            combo->itemText(1).endsWith(QStringLiteral("\u25bc")),
        "pane retranslate updates sort combo to Japanese and preserves arrow",
        combo->itemText(1).toStdString());
  maybeSaveShot(pane, shotDir, QStringLiteral("pane_folder_filename_desc_ja.png"));
  akseq::loc::setLocale(akseq::loc::Locale::English);
  pane.retranslate();
  QApplication::processEvents();

  // Catalog mode with sequence subtitles on pane
  akseq::collection::SongCatalog catalog;
  catalog.driverId = "n64";
  catalog.sourceName = "Test N64 ROM";
  catalog.music = {
      {akseq::collection::SongKind::Music, "Zelda's Lullaby", 10, 0, 100, false, true},
      {akseq::collection::SongKind::Music, "Boss Battle", 20, 0, 200, false, true},
      {akseq::collection::SongKind::Music, "Title Theme", 30, 0, 300, false, true},
  };
  const std::vector<std::string> subtitles = {"seq_103.aseq", "seq_2.aseq", "seq_50.aseq"};
  pane.clearCollection();
  check(combo->currentIndex() == -1, "pane clearCollection resets sort combo");
  pane.setCatalogSongs(catalog, akseq::ui::SongListPane::Mode::N64, {}, "n64", 0, 0, -1, -1,
                       subtitles);
  QApplication::processEvents();
  activateSort(combo, akseq::ui::kSongListSortByFilename);
  check(listTexts(list) ==
            std::vector<std::string>({"seq_2.aseq", "seq_50.aseq", "seq_103.aseq  [Active]"}),
        "pane catalog Filename asc uses sequence names and preserves [Active]",
        joinVec(listTexts(list)));
  list->setCurrentRow(0);
  QApplication::processEvents();
  check(pane.selectedSong() != nullptr && pane.selectedSong()->sourceIndex == 20,
        "pane selectedSong sourceIndex matches seq_2.aseq (20)");
}

}  // namespace

int main(int argc, char** argv) {
  QApplication app(argc, argv);
  const QString shotDir = qEnvironmentVariable("AKSEQ_SORT_SHOT_DIR");

  testLocaleKeys();

  QTemporaryDir tempDir;
  check(tempDir.isValid(), "temp dir created");
  const std::filesystem::path root = tempDir.path().toStdWString();
  const std::filesystem::path f0 = root / "z_01.spc";
  const std::filesystem::path f1 = root / "a_02.spc";
  const std::filesystem::path f2 = root / "m_03.spc";
  writeTestSpc(f0, "Alpha Theme");
  writeTestSpc(f1, "Zebra March");
  writeTestSpc(f2, "Middle Tune");
  const std::vector<std::filesystem::path> spcPaths = {f0, f1, f2};

  testFolderAndCatalogOnDialog(spcPaths, shotDir);
  testFolderAndCatalogOnPane(spcPaths, shotDir);

  if (gFailures == 0) {
    std::printf("gate_song_list_sort: ALL PASSED\n");
    return 0;
  }
  std::printf("gate_song_list_sort: %d FAILURE(S)\n", gFailures);
  return 1;
}
