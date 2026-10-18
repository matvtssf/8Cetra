#include "help_dialogs.h"
#include "dialog_chrome.h"

#include <QDialogButtonBox>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWindow>

#include "akseq/loc/loc.h"
#include "akseq/version.h"
#include "theme.h"

namespace akseq::ui {

namespace {

QString locText(const char* key) {
  return QString::fromUtf8(akseq::loc::tr(key));
}

QHBoxLayout* makeHeaderRow(QDialog* dialog, const QString& title) {
  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(0, 0, 0, 0);

  auto* titleLabel = new QLabel(title, dialog);
  titleLabel->setObjectName(QStringLiteral("dialogHeaderTitle"));
  topRow->addWidget(titleLabel);
  topRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(dialog);
  topRow->addWidget(closeBtn);

  return topRow;
}

}  // namespace

// ============================================================================
// PreferencesDialog
// ============================================================================

PreferencesDialog::PreferencesDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("preferences.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(440, 260);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(14);

  column->addLayout(makeHeaderRow(this, locText("preferences.title")));

  // The preferences content area is intentionally blank as requested
  // ("nothing will be in the preferences menu yet, leave it blank").
  auto* blankCard = new QFrame(this);
  blankCard->setObjectName(QStringLiteral("dialogCard"));
  column->addWidget(blankCard, 1);

  auto* buttons = new QDialogButtonBox(this);
  auto* closeBtn = buttons->addButton(locText("dialog.close"), QDialogButtonBox::AcceptRole);
  closeBtn->setObjectName(QStringLiteral("primaryButton"));
  closeBtn->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void PreferencesDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

// ============================================================================
// AboutDialog
// ============================================================================

AboutDialog::AboutDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("about.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(560, 580);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(14);

  column->addLayout(makeHeaderRow(this, locText("about.title")));

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(18, 16, 18, 16);
  cardLayout->setSpacing(8);

  auto* appName = new QLabel(QStringLiteral("8Cetra"), card);
  QFont nameFont = appName->font();
  nameFont.setPointSize(nameFont.pointSize() + 4);
  nameFont.setBold(true);
  appName->setFont(nameFont);
  cardLayout->addWidget(appName);

  const std::string versionStr =
      akseq::loc::tr("about.version", {{"version", std::string(akseq::version::kDisplayString)}});
  auto* versionLabel = new QLabel(QString::fromUtf8(versionStr), card);
  versionLabel->setObjectName(QStringLiteral("dialogNote"));
  cardLayout->addWidget(versionLabel);

  cardLayout->addSpacing(4);

  auto* descLabel = new QLabel(locText("about.description"), card);
  descLabel->setWordWrap(true);
  cardLayout->addWidget(descLabel);

  cardLayout->addSpacing(4);

  auto* buildLabel = new QLabel(locText("about.build"), card);
  buildLabel->setObjectName(QStringLiteral("dialogNote"));
  cardLayout->addWidget(buildLabel);

  cardLayout->addSpacing(6);

  // Acknowledgements section
  auto* ackHeading = new QLabel(locText("about.ack.heading"), card);
  QFont headingFont = ackHeading->font();
  headingFont.setBold(true);
  ackHeading->setFont(headingFont);
  cardLayout->addWidget(ackHeading);

  const char* ackEntries[] = {"about.ack.sources", "about.ack.oracles"};
  for (const char* k : ackEntries) {
    auto* label = new QLabel(locText(k), card);
    label->setWordWrap(true);
    cardLayout->addWidget(label);
  }

  cardLayout->addSpacing(6);

  // Licence section
  auto* licenceHeading = new QLabel(locText("about.license.heading"), card);
  licenceHeading->setFont(headingFont);
  cardLayout->addWidget(licenceHeading);

  auto* licenceLabel = new QLabel(locText("about.license.body"), card);
  licenceLabel->setWordWrap(true);
  cardLayout->addWidget(licenceLabel);

  auto* disclaimerLabel = new QLabel(locText("about.disclaimer"), card);
  disclaimerLabel->setObjectName(QStringLiteral("dialogNote"));
  disclaimerLabel->setWordWrap(true);
  cardLayout->addWidget(disclaimerLabel);

  cardLayout->addStretch(1);
  column->addWidget(card, 1);

  auto* buttons = new QDialogButtonBox(this);
  auto* closeBtn = buttons->addButton(locText("dialog.close"), QDialogButtonBox::AcceptRole);
  closeBtn->setObjectName(QStringLiteral("primaryButton"));
  closeBtn->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void AboutDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

// ============================================================================
// HelpDialog
// ============================================================================

HelpDialog::HelpDialog(const Theme& theme, QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(locText("help.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(540, 420);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(12);

  column->addLayout(makeHeaderRow(this, locText("help.title")));

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(16, 14, 16, 14);
  cardLayout->setSpacing(10);

  // Keyboard section
  auto* keysTitle = new QLabel(locText("help.keys"), card);
  QFont boldFont = keysTitle->font();
  boldFont.setBold(true);
  keysTitle->setFont(boldFont);
  cardLayout->addWidget(keysTitle);

  const char* keyEntries[] = {
      "help.keys.1",
      "help.keys.2",
      "help.keys.3",
      "help.keys.4",
      "help.keys.5",
  };
  for (const char* k : keyEntries) {
    auto* item = new QLabel(locText(k), card);
    item->setWordWrap(true);
    cardLayout->addWidget(item);
  }

  cardLayout->addSpacing(6);

  // Mouse section
  auto* mouseTitle = new QLabel(locText("help.mouse"), card);
  mouseTitle->setFont(boldFont);
  cardLayout->addWidget(mouseTitle);

  const char* mouseEntries[] = {
      "help.mouse.1",
      "help.mouse.2",
      "help.mouse.3",
      "help.mouse.4",
  };
  for (const char* m : mouseEntries) {
    auto* item = new QLabel(locText(m), card);
    item->setWordWrap(true);
    cardLayout->addWidget(item);
  }

  cardLayout->addStretch(1);
  column->addWidget(card, 1);

  auto* buttons = new QDialogButtonBox(this);
  auto* closeBtn = buttons->addButton(locText("dialog.close"), QDialogButtonBox::AcceptRole);
  closeBtn->setObjectName(QStringLiteral("primaryButton"));
  closeBtn->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
}

void HelpDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
