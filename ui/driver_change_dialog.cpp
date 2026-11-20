#include "driver_change_dialog.h"
#include "dialog_chrome.h"
#include "driver_picker.h"  // driverPickerLabel: "<system> - <game>", the one label every picker composes

#include "akseq/config/driver.h"
#include "akseq/driver/driver_repository.h"
#include "akseq/loc/loc.h"  // akseq::loc::tr — the driver names are CATALOG keys, resolved here

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWindow>

namespace akseq::ui {

DriverChangeDialog::DriverChangeDialog(const Theme& theme, QWidget* parent) : QDialog(parent) {
  theme_ = theme;
  setWindowTitle(QString::fromStdString(akseq::loc::tr("driver.dialog.title")));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setMinimumWidth(460);

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  // The frameless header row, the same shape the New Song dialog uses: a title and a close glyph, with the
  // press-and-drag handled below so a frameless dialog can still be moved.
  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);
  auto* dialogTitle =
      new QLabel(QString::fromStdString(akseq::loc::tr("driver.dialog.title")), this);
  dialogTitle->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(dialogTitle);
  topRow->addStretch(1);
  auto* closeBtn = makeModalCloseButton(this);
  topRow->addWidget(closeBtn);
  column->addLayout(topRow);

  // ONE ROW: the New Song dialog's own label for this field, and the driver list. The user asked for
  // exactly this much ("has only the label (the same label from the New Song modal) 'Music system driver'
  // and have the dropdown"), so there is no track spinner, no note, and no second field.
  auto* form = new QFormLayout();
  form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
  driver_ = new QComboBox(this);
  // NAMED FOR THE CHECK THAT READS IT (`--selftest-ui` asserts the items and their data keys in order).
  driver_->setObjectName(QStringLiteral("driverChangeCombo"));
  int index = 0;
  for (const akseq::config::MusicSystemDriver& d : akseq::config::drivers()) {
    if (d.status != akseq::config::DriverStatus::Current) continue;  // see the header: not a possible answer
    // `title` is a catalogue key, not a display name — the registry is deliberately language-neutral, so
    // the key travels and the catalog resolves it, exactly as the New Song dialog does. The shared helper
    // puts the SYSTEM before the game ("SFC/SNES - FINAL FANTASY IV", the user's 2026-11-08 request) and
    // this list keeps the registry's release order.
    driver_->addItem(driverPickerLabel(d));
    driver_->setItemData(index, QString::fromLatin1(d.id.data(), static_cast<int>(d.id.size())),
                         Qt::UserRole);
    ++index;
  }
  // A BUILD WITH NO PLAYABLE DRIVER WOULD HAVE AN EMPTY COMBO, which reads as a broken dialog rather than
  // as a statement about the build. `config/driver.h` asserts at compile time that the driver this build
  // plays has a legato mode, and the registry's own static_asserts require a Current entry, so this is a
  // belt-and-braces fallback rather than a path anyone should reach.
  if (driver_->count() == 0) {
    const akseq::config::MusicSystemDriver& fallback = akseq::config::defaultDriver();
    driver_->addItem(driverPickerLabel(fallback));
    driver_->setItemData(0, QString::fromLatin1(fallback.id.data(), static_cast<int>(fallback.id.size())),
                         Qt::UserRole);
  }
  form->addRow(QString::fromStdString(akseq::loc::tr("newsong.driver")), driver_);

  warningLabel_ = new QLabel(this);
  warningLabel_->setObjectName(QStringLiteral("driverWarningLabel"));
  warningLabel_->setWordWrap(true);
  warningLabel_->setStyleSheet(QStringLiteral("color: #E5A030; font-size: 11px; margin-top: 4px;"));
  warningLabel_->setVisible(false);
  form->addRow(QString(), warningLabel_);

  column->addLayout(form);

  auto* capCard = new QFrame(this);
  capCard->setObjectName(QStringLiteral("dialogCard"));
  auto* capLayout = new QVBoxLayout(capCard);
  capLayout->setContentsMargins(12, 8, 12, 8);
  capabilityLabel_ = new QLabel(capCard);
  capabilityLabel_->setObjectName(QStringLiteral("dialogNote"));
  capabilityLabel_->setWordWrap(true);
  capLayout->addWidget(capabilityLabel_);
  column->addWidget(capCard);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  // QT'S OWN STANDARD-BUTTON TEXT IS ENGLISH HERE, because this build loads no qtbase_ja translator — the
  // Japanese run otherwise shows a translated dialog with an English "OK"/"Cancel" row. The catalog already
  // carries the words (`dialog.ok`, `dialog.cancel`), so resolve them explicitly.
  okButton_ = buttons->button(QDialogButtonBox::Ok);
  okButton_->setText(QString::fromStdString(akseq::loc::tr("dialog.ok")));
  buttons->button(QDialogButtonBox::Cancel)->setText(QString::fromStdString(akseq::loc::tr("dialog.cancel")));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  const auto updateLockStatus = [this]() {
    const std::string id = driverId();
    if (capabilityLabel_ != nullptr) {
      capabilityLabel_->setText(driverCapabilitySummary(id));
    }
    const bool unlocked = akseq::driver::isDriverUnlocked(id);
    if (unlocked) {
      warningLabel_->setVisible(false);
      if (okButton_) okButton_->setEnabled(true);
    } else {
      const std::string req = akseq::driver::driverRequirementDescription(id);
      warningLabel_->setText(QString::fromStdString(req));
      warningLabel_->setVisible(true);
      if (okButton_) okButton_->setEnabled(false);
    }
    if (isVisible()) adjustSize();
  };
  connect(driver_, &QComboBox::currentIndexChanged, this, [updateLockStatus](int) {
    updateLockStatus();
  });
  updateLockStatus();

  setStyleSheet(theme_.dialogStyleSheet());
}

void DriverChangeDialog::setDriverId(const std::string& id) {
  const QString want = QString::fromStdString(id);
  for (int i = 0; i < driver_->count(); ++i) {
    if (driver_->itemData(i, Qt::UserRole).toString() == want) {
      driver_->setCurrentIndex(i);
      return;
    }
  }
  // NOT FOUND IS NOT AN ERROR HERE: the driver in force may be one this dialog cannot offer (a registry
  // edit, or a session restored from a build that had another Current driver). Leaving the first — and
  // today only — entry selected is the honest outcome, and `driverId()` reports what would be applied.
}

std::string DriverChangeDialog::driverId() const {
  // Not `data`: QObject has a `data()` member, so a local of that name hides it (C4458) — the same trap
  // new_song_dialog.cpp records.
  const QVariant current = driver_->currentData(Qt::UserRole);
  return current.toString().toStdString();
}

bool DriverChangeDialog::isSelectedDriverUnlocked() const {
  return akseq::driver::isDriverUnlocked(driverId());
}

QString DriverChangeDialog::summary() const {
  return QStringLiteral("driver=%1 options=%2")
      .arg(QString::fromStdString(driverId()))
      .arg(driver_->count());
}

void DriverChangeDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
