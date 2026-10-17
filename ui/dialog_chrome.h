// Akao Sequencer — the one modal close button.
//
// AUDIT UI-14: nine dialogs each copy-pasted the same six lines to build the U+2715 close button. Only one
// of them set a tooltip, and none set an accessible name, so a screen reader announced the glyph. One helper
// means the next modal cannot get a different (or missing) tooltip/name by accident.
#pragma once

#include <QDialog>
#include <QObject>
#include <QPushButton>
#include <QString>

#include "akseq/loc/loc.h"

namespace akseq::ui {

// Parented to `dialog`; the caller adds it to its own header layout (which reparents it to that widget).
[[nodiscard]] inline QPushButton* makeModalCloseButton(QDialog* dialog) {
  const QString label = QString::fromStdString(akseq::loc::tr("dialog.cancel"));
  auto* closeBtn = new QPushButton(QStringLiteral("\u2715"), dialog);
  closeBtn->setObjectName(QStringLiteral("modalCloseButton"));
  closeBtn->setFixedSize(24, 24);
  closeBtn->setCursor(Qt::PointingHandCursor);
  closeBtn->setToolTip(label);
  closeBtn->setAccessibleName(label);
  QObject::connect(closeBtn, &QPushButton::clicked, dialog, &QDialog::reject);
  return closeBtn;
}

}  // namespace akseq::ui
