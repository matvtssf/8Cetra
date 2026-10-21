// The song lists' search row, shared by the SongListDialog modal and the SongListPane sidebar.
//
// WHY A HELPER. Both surfaces list a collection on the left (a folder's MiniPSF files, a ROM's songs,
// an NES image's track table) and both grew past the height where scrolling for a title is the
// bottleneck - the same reason the mapping modal's dropdowns got their popup search. One implementation
// keeps the two surfaces from drifting: same placeholder, same matching rule, same reselect behaviour.
//
// THE MATCHING RULE IS THE VISIBLE TEXT, and the ROW INDEXES NEVER RENUMBER: rows are hidden with
// setRowHidden, not removed, so every caller's existing wiring - selectedRow(), the preview buttons'
// currentRow() reads, the signals that carry a row - keeps meaning what it meant. This is the
// difference from the mapping modal's combo filter, which had to go data-keyed because a proxy model
// reshuffles its rows; here nothing is reshuffled, only hidden.

#pragma once

#include <QLineEdit>
#include <QListWidget>

#include "akseq/loc/loc.h"

namespace akseq::ui {

// HIDES every row whose text does not contain `needle` (case-insensitive substring; empty means all
// visible). When the highlighted row is hidden by the new filter, the first visible row is selected
// so the info column never describes a row the list does not show; when nothing matches, the
// selection is left alone - a list that found nothing keeps pointing at what the user had.
inline void applySongListFilter(QListWidget* list, const QString& needle) {
  const QString text = needle.trimmed();
  int firstVisible = -1;
  for (int i = 0; i < list->count(); ++i) {
    const bool match =
        text.isEmpty() || list->item(i)->text().contains(text, Qt::CaseInsensitive);
    list->setRowHidden(i, !match);
    if (match && firstVisible < 0) firstVisible = i;
  }
  const int current = list->currentRow();
  if (firstVisible >= 0 && (current < 0 || list->isRowHidden(current))) {
    list->setCurrentRow(firstVisible);
  }
}

// THE FILTER BOX, built and wired to its list. The placeholder comes from the catalog
// (`songlist.filter.placeholder`); a persistent surface (the sidebar pane) re-translates it through
// its own retranslate() by keeping the returned pointer.
inline QLineEdit* makeSongListFilterBox(QWidget* parent, QListWidget* list) {
  auto* box = new QLineEdit(parent);
  box->setObjectName(QStringLiteral("songListFilter"));
  box->setPlaceholderText(QString::fromStdString(akseq::loc::tr("songlist.filter.placeholder")));
  box->setClearButtonEnabled(true);
  QObject::connect(box, &QLineEdit::textChanged, list,
                   [list](const QString& text) { applySongListFilter(list, text); });
  return box;
}

}  // namespace akseq::ui
