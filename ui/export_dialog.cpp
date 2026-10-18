#include "export_dialog.h"

#include "akseq/config/driver.h"
#include "akseq/driver/registry.h"
#include "akseq/loc/loc.h"
#include "dialog_chrome.h"

#include "akseq/loc/loc.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QSpinBox>
#include <QComboBox>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <cmath>

namespace akseq::ui {

namespace {

QString text(const char* key) { return QString::fromStdString(akseq::loc::tr(key)); }

QSpinBox* makeSeconds(QWidget* parent, double value, int maxSeconds) {
  auto* s = new QSpinBox(parent);
  s->setRange(0, maxSeconds);
  s->setValue(static_cast<int>(value + 0.5));
  s->setSuffix(text("export.secondsSuffix"));
  s->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  s->setFixedWidth(110);
  return s;
}

}  // namespace

double ExportDialog::defaultFadeFor(double lengthSeconds) {
  // A FADE IS ONLY MEANINGFUL ON SOMETHING THAT LOOPS. A song with a declared length that ends on its own is
  // already complete, and giving it a fade would cut its last bar off — so the rule is "fade only the ones that
  // need it", with the length as the signal that a file has an ending at all.
  //
  // Four seconds is the usual broadcast tail and is short enough not to swallow a short cue; it is capped at an
  // eighth of the song so a twelve-second cue does not spend a third of itself fading.
  if (lengthSeconds <= 0.0) return 0.0;
  const double eighth = lengthSeconds / 8.0;
  return std::floor(std::min(4.0, std::max(0.0, eighth)) * 10.0 + 0.5) / 10.0;
}

ExportDialog::ExportDialog(const Theme& theme, const QString& songTitle, const QString& songSystem,
                           double lengthSeconds, const QString& outputDriverId, QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(text("export.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(520);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  // ---- HEADER CARD ----
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);

  auto* headerTitle = new QLabel(text("export.title"), headerFrame);
  headerTitle->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(headerTitle);
  titleRow->addStretch(1);

  auto* closeBtn = makeModalCloseButton(this);
  titleRow->addWidget(closeBtn);

  headerLayout->addLayout(titleRow);

  auto* note = new QLabel(text("export.note"), headerFrame);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("openCardDesc"));
  headerLayout->addWidget(note);

  column->addWidget(headerFrame);

  // ---- THE FORMAT TABS ----
  tabs_ = new QTabWidget(this);
  tabs_->addTab(new QWidget(this), text("export.tab.psf"));
  tabs_->addTab(new QWidget(this), text("export.tab.mid"));
  tabs_->addTab(new QWidget(this), text("export.tab.wav"));
  column->addWidget(tabs_);

  // ---- METADATA & SETTINGS CARD ----
  auto* formCard = new QFrame(this);
  formCard->setObjectName(QStringLiteral("dialogCard"));
  auto* formCardLayout = new QVBoxLayout(formCard);
  formCardLayout->setContentsMargins(16, 14, 16, 14);
  formCardLayout->setSpacing(8);

  auto* form = new QFormLayout();
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
  form->setSpacing(8);

  title_ = new QLineEdit(songTitle, formCard);
  title_->setObjectName(QStringLiteral("exportTitle"));
  form->addRow(text("export.meta.title"), title_);

  artist_ = new QLineEdit(formCard);
  artist_->setObjectName(QStringLiteral("exportArtist"));
  artist_->setPlaceholderText(text("export.meta.artistPlaceholder"));
  form->addRow(text("export.meta.artist"), artist_);

  comment_ = new QLineEdit(formCard);
  comment_->setObjectName(QStringLiteral("exportComment"));
  form->addRow(text("export.meta.comment"), comment_);

  system_ = new QLabel(songSystem, formCard);
  system_->setObjectName(QStringLiteral("openCardBadge"));
  form->addRow(text("export.meta.system"), system_);

  // WHICH ENCODER WRITES THE PSF. Built from the plugin registry (docs/83 §2), not from the config
  // catalogue: a driver is offered here exactly when this build can encode with it. Hidden on the other
  // two tabs, where a PSF container is not being written at all.
  outputDriver_ = new QComboBox(formCard);
  outputDriver_->setObjectName(QStringLiteral("exportOutputDriver"));
  for (const akseq::driver::OutputDriver* driver : akseq::driver::outputDrivers()) {
    const akseq::config::MusicSystemDriver* system = akseq::config::driverById(driver->id());
    const QString label = system != nullptr
                              ? QString::fromStdString(akseq::loc::tr(system->title))
                              : QString::fromStdString(std::string(driver->id()));
    outputDriver_->addItem(label);
    outputDriver_->setItemData(outputDriver_->count() - 1,
                               QString::fromLatin1(driver->id().data(),
                                                   static_cast<int>(driver->id().size())),
                               Qt::UserRole);
  }
  if (const int wanted = outputDriver_->findData(outputDriverId); wanted >= 0) {
    outputDriver_->setCurrentIndex(wanted);
  }
  form->addRow(text("export.meta.outputDriver"), outputDriver_);

  length_ = makeSeconds(formCard, lengthSeconds, 3600);
  form->addRow(text("export.length"), length_);
  fade_ = makeSeconds(formCard, defaultFadeFor(lengthSeconds), 600);
  form->addRow(text("export.fadeout"), fade_);

  includeSf2_ = new QCheckBox(text("export.includeSf2"), formCard);
  includeSf2_->setChecked(true);
  form->addRow(QString(), includeSf2_);

  formCardLayout->addLayout(form);
  column->addWidget(formCard);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  auto* okBtn = buttons->button(QDialogButtonBox::Ok);
  okBtn->setText(text("dialog.ok"));
  okBtn->setObjectName(QStringLiteral("primaryButton"));
  okBtn->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  // The SF2 sibling only exists for the MID/SF2 tab — it is the samples half of that pair and means nothing on
  // the other two. Hidden rather than greyed, so the dialog does not offer a control that does nothing.
  const auto syncSf2 = [this]() {
    const bool midi = format() == ExportFormat::MidiSf2;
    includeSf2_->setVisible(midi);
    // The output driver is a PSF concept; showing it on the MIDI/WAV tabs would offer a choice that
    // changes nothing. Hidden rather than disabled, like the SF2 checkbox beside it.
    if (outputDriver_ != nullptr) outputDriver_->setVisible(format() == ExportFormat::Psf);
    // Fadeout applies to rendered audio only: a PSF is a container and a MIDI is notes, so neither has a tail to
    // fade. Disabled rather than hidden, because the value is still worth SEEING — it is what a WAV would use.
    fade_->setEnabled(format() == ExportFormat::Wav);
  };
  connect(tabs_, &QTabWidget::currentChanged, this, [syncSf2](int) { syncSf2(); });
  syncSf2();
}

QString ExportDialog::outputDriverId() const {
  const QVariant current = outputDriver_ == nullptr ? QVariant() : outputDriver_->currentData(Qt::UserRole);
  return current.toString();
}

ExportFormat ExportDialog::format() const {
  switch (tabs_ == nullptr ? 0 : tabs_->currentIndex()) {
    case 1:
      return ExportFormat::MidiSf2;
    case 2:
      return ExportFormat::Wav;
    default:
      return ExportFormat::Psf;
  }
}

QString ExportDialog::title() const { return title_ == nullptr ? QString() : title_->text(); }
QString ExportDialog::artist() const { return artist_ == nullptr ? QString() : artist_->text(); }
QString ExportDialog::comment() const { return comment_ == nullptr ? QString() : comment_->text(); }
bool ExportDialog::includeSf2() const { return includeSf2_ != nullptr && includeSf2_->isChecked(); }
double ExportDialog::lengthSeconds() const {
  return length_ == nullptr ? 0.0 : static_cast<double>(length_->value());
}
double ExportDialog::fadeSeconds() const {
  return fade_ == nullptr ? 0.0 : static_cast<double>(fade_->value());
}

void ExportDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

QString ExportDialog::summary() const {
  const char* which = "psf";
  if (format() == ExportFormat::MidiSf2) which = "mid/sf2";
  if (format() == ExportFormat::Wav) which = "wav";
  return QStringLiteral("export %1  \"%2\"  artist \"%3\"  length %4s  fade %5s  sf2=%6")
      .arg(QString::fromLatin1(which))
      .arg(title())
      .arg(artist())
      .arg(static_cast<int>(lengthSeconds()))
      .arg(static_cast<int>(fadeSeconds()))
      .arg(includeSf2() ? 1 : 0);
}

}  // namespace akseq::ui
