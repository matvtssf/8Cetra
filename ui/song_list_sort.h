// The song lists' sortation dropdown, shared by the SongListDialog modal and the SongListPane sidebar.
//
// WHY A HELPER. Both surfaces sit over the same collections (folder files, SNES/NES ROMs, disc catalogues,
// N64 sets, GC/Wii sets) and share their filter bar (`song_list_filter.h`) and tab strip
// (`song_list_tabs.h`). One header keeps the two surfaces identical: same two options ("Sort by Name" and
// "Sort by Filename"), same ascending/descending toggle on re-selection, same natural collator ordering,
// and the same logical-index mapping so previews, info panels, selection, and open actions always address
// the real collection row even after items are reordered visually.
//
// LOGICAL VS VISUAL INDEXES. Once sorted, row 0 in the QListWidget is no longer necessarily entry 0 of
// `folderPaths_` / `romSongs_` / `nesTitles_` / `catalog_.rows(activeKind_)`. Every item therefore carries
// its original logical index in `kSongListRoleLogicalIndex`, and callers resolve visual <-> logical rows
// through the helpers below.

#pragma once

#include "theme.h"

#include "akseq/loc/loc.h"

#include <QCollator>
#include <QComboBox>
#include <QListWidget>
#include <QPalette>
#include <QSignalBlocker>
#include <QString>
#include <QVariant>
#include <QWidget>

#include <algorithm>
#include <vector>

namespace akseq::ui {

inline constexpr int kSongListSortByName = 0;
inline constexpr int kSongListSortByFilename = 1;

inline constexpr int kSongListRoleLogicalIndex = Qt::UserRole + 1;
inline constexpr int kSongListRoleNameLabel = Qt::UserRole + 2;
inline constexpr int kSongListRoleNameSortKey = Qt::UserRole + 3;
inline constexpr int kSongListRoleFilenameLabel = Qt::UserRole + 4;
inline constexpr int kSongListRoleFilenameSortKey = Qt::UserRole + 5;
inline constexpr int kSongListRoleIsActive = Qt::UserRole + 6;

enum class SongListSortKey {
  None,
  Name,
  Filename,
};

struct SongListSortState {
  SongListSortKey key = SongListSortKey::None;
  bool ascending = true;

  void activateOption(int comboIndex) noexcept {
    const SongListSortKey chosen =
        (comboIndex == kSongListSortByFilename) ? SongListSortKey::Filename : SongListSortKey::Name;
    if (key == chosen) {
      ascending = !ascending;
    } else {
      key = chosen;
      ascending = true;
    }
  }
};

inline void setSongListItemSortData(QListWidgetItem* item, int logicalIndex,
                                    const QString& nameLabel, const QString& nameSortKey,
                                    const QString& filenameLabel, const QString& filenameSortKey,
                                    bool isActive = false) {
  if (item == nullptr) return;
  item->setData(kSongListRoleLogicalIndex, logicalIndex);
  item->setData(kSongListRoleNameLabel, nameLabel);
  item->setData(kSongListRoleNameSortKey, nameSortKey);
  item->setData(kSongListRoleFilenameLabel, filenameLabel);
  item->setData(kSongListRoleFilenameSortKey, filenameSortKey);
  item->setData(kSongListRoleIsActive, isActive);
}

[[nodiscard]] inline int songListLogicalRow(const QListWidget* list, int visualRow) {
  if (list == nullptr || visualRow < 0 || visualRow >= list->count()) return -1;
  const QListWidgetItem* item = list->item(visualRow);
  if (item == nullptr) return -1;
  const QVariant data = item->data(kSongListRoleLogicalIndex);
  return data.isValid() ? data.toInt() : visualRow;
}

[[nodiscard]] inline int songListCurrentLogicalRow(const QListWidget* list) {
  if (list == nullptr) return -1;
  return songListLogicalRow(list, list->currentRow());
}

[[nodiscard]] inline int songListVisualRowForLogical(const QListWidget* list, int logicalRow) {
  if (list == nullptr || logicalRow < 0) return -1;
  for (int i = 0; i < list->count(); ++i) {
    if (songListLogicalRow(list, i) == logicalRow) return i;
  }
  return -1;
}

// REORDERS `list` and updates item labels according to `state`. Preserves the currently selected item's
// logical row and appends `activeSuffix` only to items flagged `kSongListRoleIsActive`.
inline void applySongListSort(QListWidget* list, const SongListSortState& state,
                              const QString& activeSuffix = QString()) {
  if (list == nullptr || list->count() == 0) return;

  const int selectedLogical = songListCurrentLogicalRow(list);

  const QSignalBlocker blocker(list);

  std::vector<QListWidgetItem*> items;
  items.reserve(static_cast<std::size_t>(list->count()));
  while (list->count() > 0) {
    items.push_back(list->takeItem(0));
  }

  const bool showFilename = (state.key == SongListSortKey::Filename);
  for (QListWidgetItem* item : items) {
    if (item == nullptr) continue;
    QString text = item->data(showFilename ? kSongListRoleFilenameLabel : kSongListRoleNameLabel)
                       .toString();
    if (!activeSuffix.isEmpty() && item->data(kSongListRoleIsActive).toBool()) {
      text += activeSuffix;
    }
    item->setText(text);
  }

  if (state.key == SongListSortKey::None) {
    std::sort(items.begin(), items.end(), [](const QListWidgetItem* a, const QListWidgetItem* b) {
      return a->data(kSongListRoleLogicalIndex).toInt() <
             b->data(kSongListRoleLogicalIndex).toInt();
    });
  } else {
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    const int keyRole = showFilename ? kSongListRoleFilenameSortKey : kSongListRoleNameSortKey;
    const bool ascending = state.ascending;
    std::sort(items.begin(), items.end(),
              [&collator, keyRole, ascending](const QListWidgetItem* a, const QListWidgetItem* b) {
                const QString aKey = a->data(keyRole).toString();
                const QString bKey = b->data(keyRole).toString();
                const int cmp = collator.compare(aKey, bKey);
                if (cmp != 0) return ascending ? (cmp < 0) : (cmp > 0);
                return a->data(kSongListRoleLogicalIndex).toInt() <
                       b->data(kSongListRoleLogicalIndex).toInt();
              });
  }

  int newVisualSelection = -1;
  for (std::size_t i = 0; i < items.size(); ++i) {
    QListWidgetItem* item = items[i];
    list->addItem(item);
    if (selectedLogical >= 0 && item->data(kSongListRoleLogicalIndex).toInt() == selectedLogical) {
      newVisualSelection = static_cast<int>(i);
    }
  }

  if (newVisualSelection >= 0) {
    list->setCurrentRow(newVisualSelection);
    list->scrollToItem(list->item(newVisualSelection));
  }
}

[[nodiscard]] inline QString songListSortOptionLabel(SongListSortKey option,
                                                     const SongListSortState& state) {
  QString label = QString::fromStdString(akseq::loc::tr(
      option == SongListSortKey::Filename ? "songlist.sort.byFilename" : "songlist.sort.byName"));
  if (state.key == option) {
    label += state.ascending ? QStringLiteral(" \u25b2") : QStringLiteral(" \u25bc");
  }
  return label;
}

inline void syncSongListSortCombo(QComboBox* combo, const SongListSortState& state) {
  if (combo == nullptr) return;
  const QSignalBlocker blocker(combo);
  combo->setPlaceholderText(QString::fromStdString(akseq::loc::tr("songlist.sort.placeholder")));
  if (combo->count() >= 2) {
    combo->setItemText(kSongListSortByName,
                       songListSortOptionLabel(SongListSortKey::Name, state));
    combo->setItemText(kSongListSortByFilename,
                       songListSortOptionLabel(SongListSortKey::Filename, state));
  }
  int activeIndex = -1;
  if (state.key == SongListSortKey::Name) {
    activeIndex = kSongListSortByName;
  } else if (state.key == SongListSortKey::Filename) {
    activeIndex = kSongListSortByFilename;
  }
  combo->setCurrentIndex(activeIndex);
  combo->setToolTip(QString::fromStdString(akseq::loc::tr("songlist.sort.hint")));
}

[[nodiscard]] inline QComboBox* makeSongListSortCombo(QWidget* parent) {
  auto* combo = new QComboBox(parent);
  combo->setObjectName(QStringLiteral("songListSort"));
  combo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
  combo->setCursor(Qt::PointingHandCursor);
  combo->addItem(QString());
  combo->addItem(QString());
  syncSongListSortCombo(combo, SongListSortState{});
  return combo;
}

// Styled strictly from Theme tokens. The `::drop-down` sub-control is intentionally left unstyled so Qt
// draws a visible native dropdown arrow (see theme.cpp).
inline void applySongListSortTheme(QComboBox* combo, const Theme& theme) {
  if (combo == nullptr) return;
  QPalette pal = combo->palette();
  pal.setColor(QPalette::PlaceholderText, theme.textDim);
  combo->setPalette(pal);

  const QString sheet = QStringLiteral(
                            "QComboBox#songListSort { background: %1; color: %2;"
                            " border: 1px solid %3; border-radius: %4px;"
                            " padding: 2px 6px; min-height: 22px;"
                            " font-size: " AKSEQ_QSS_PX_11 "; }"
                            "QComboBox#songListSort:focus { border: 1px solid %5; }"
                            "QComboBox#songListSort QAbstractItemView { background: %6; color: %2;"
                            " border: 1px solid %3; selection-background-color: %5;"
                            " selection-color: %7; padding: 4px; outline: none; }")
                            .arg(theme.controlBg.name(),                 // %1
                                 theme.textPrimary.name(),               // %2
                                 theme.border.name(),                    // %3
                                 QString::number(metrics::kRadius),      // %4
                                 theme.accent.name(),                    // %5
                                 theme.panelAltBg.name(),                // %6
                                 theme.textOnAccent.name());             // %7
  combo->setStyleSheet(sheet);
}

}  // namespace akseq::ui
