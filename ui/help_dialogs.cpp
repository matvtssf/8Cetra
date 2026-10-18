#include "help_dialogs.h"
#include "dialog_chrome.h"

#include <QDialogButtonBox>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QTextBrowser>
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
  // FIXED IN BOTH STATES: the story expands INSIDE this footprint and never resizes the modal,
  // which is why the collapsed view stays compact and the detail lives behind the link.
  setFixedSize(560, 540);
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

  cardLayout->addSpacing(4);

  auto* devLabel = new QLabel(locText("about.dev.line"), card);
  devLabel->setObjectName(QStringLiteral("dialogNote"));
  devLabel->setWordWrap(true);
  cardLayout->addWidget(devLabel);

  auto* storyLink = new QLabel(card);
  storyLink->setTextFormat(Qt::RichText);
  storyLink->setTextInteractionFlags(Qt::TextBrowserInteraction);
  storyLink->setText(
      QStringLiteral("<a href=\"#story\">%1</a>").arg(locText("about.more.link")));
  cardLayout->addWidget(storyLink);

  // The full story — how this was made, the acknowledgements, the licence — is built once, hidden,
  // and opens INSIDE the space the modal already had. The paragraphs stay in the locale catalog
  // like every other user-visible string; the HTML here is only the wrapping.
  auto* story = new QTextBrowser(card);
  story->setObjectName(QStringLiteral("aboutStory"));
  story->setOpenExternalLinks(false);
  story->setFrameShape(QFrame::NoFrame);
  story->setVisible(false);
  {
    QString html = QStringLiteral("<html><body>");
    html += QStringLiteral("<b>%1</b>").arg(locText("about.story.heading").toHtmlEscaped());
    for (const char* k : {"about.story.dev", "about.story.slop", "about.story.tools"}) {
      html += QStringLiteral("<p>%1</p>").arg(locText(k).toHtmlEscaped());
    }
    html += QStringLiteral("<b>%1</b>").arg(locText("about.ack.heading").toHtmlEscaped());
    for (const char* k : {"about.ack.sources", "about.ack.oracles"}) {
      html += QStringLiteral("<p>%1</p>").arg(locText(k).toHtmlEscaped());
    }
    html += QStringLiteral("<b>%1</b>").arg(locText("about.license.heading").toHtmlEscaped());
    html += QStringLiteral("<p>%1</p>").arg(locText("about.license.body").toHtmlEscaped());
    html += QStringLiteral("<p><i>%1</i></p>").arg(locText("about.disclaimer").toHtmlEscaped());
    html += QStringLiteral("</body></html>");
    story->setHtml(html);
  }
  cardLayout->addWidget(story, 3);

  connect(storyLink, &QLabel::linkActivated, story, [story, storyLink]() {
    const bool showing = !story->isVisible();
    story->setVisible(showing);
    storyLink->setText(QStringLiteral("<a href=\"#story\">%1</a>").arg(
        locText(showing ? "about.less.link" : "about.more.link")));
  });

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
