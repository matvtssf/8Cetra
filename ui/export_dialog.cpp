#include "export_dialog.h"

#include "akseq/loc/loc.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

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
                           double lengthSeconds, QWidget* parent)
    : QDialog(parent), theme_(theme) {
  setWindowTitle(text("export.title"));
  setModal(true);
  setMinimumWidth(460);
  // The last unstyled modal. It already held a Theme member and simply never applied it, so it came out in
  // Qt's default light styling unlike every other dialog.
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);

  // ---- THE FORMAT TABS, FIRST SO THE CHOICE LEADS ----
  tabs_ = new QTabWidget(this);
  tabs_->addTab(new QWidget(this), text("export.tab.psf"));
  tabs_->addTab(new QWidget(this), text("export.tab.mid"));
  tabs_->addTab(new QWidget(this), text("export.tab.wav"));
  column->addWidget(tabs_);

  // THE NOTE UNDER THE TABS explains what the selected format can and cannot do, because the three are genuinely
  // different: PSF patches the original container, MID/SF2 hands the notes and samples to another sampler, and
  // WAV is the audio itself.
  auto* note = new QLabel(text("export.note"), this);
  note->setWordWrap(true);
  note->setObjectName(QStringLiteral("dialogNote"));
  column->addWidget(note);

  // ---- METADATA, PREFILLED ----
  auto* form = new QFormLayout();
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);

  title_ = new QLineEdit(songTitle, this);
  title_->setObjectName(QStringLiteral("exportTitle"));
  form->addRow(text("export.meta.title"), title_);

  artist_ = new QLineEdit(this);
  artist_->setObjectName(QStringLiteral("exportArtist"));
  artist_->setPlaceholderText(text("export.meta.artistPlaceholder"));
  form->addRow(text("export.meta.artist"), artist_);

  comment_ = new QLineEdit(this);
  comment_->setObjectName(QStringLiteral("exportComment"));
  form->addRow(text("export.meta.comment"), comment_);

  // THE SOURCE SYSTEM, stated rather than entered: which music system the song is for is a fact about the FILE,
  // so a text field would invite the user to write something the export cannot honour.
  system_ = new QLabel(songSystem, this);
  system_->setObjectName(QStringLiteral("exportSystem"));
  form->addRow(text("export.meta.system"), system_);

  // ---- LENGTH AND FADEOUT, BOTH PREFILLED FROM THE SONG ----
  length_ = makeSeconds(this, lengthSeconds, 3600);
  form->addRow(text("export.length"), length_);
  fade_ = makeSeconds(this, defaultFadeFor(lengthSeconds), 600);
  form->addRow(text("export.fadeout"), fade_);

  includeSf2_ = new QCheckBox(text("export.includeSf2"), this);
  includeSf2_->setChecked(true);
  form->addRow(QString(), includeSf2_);

  column->addLayout(form);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  buttons->button(QDialogButtonBox::Ok)->setText(text("dialog.ok"));
  buttons->button(QDialogButtonBox::Cancel)->setText(text("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  // The SF2 sibling only exists for the MID/SF2 tab — it is the samples half of that pair and means nothing on
  // the other two. Hidden rather than greyed, so the dialog does not offer a control that does nothing.
  const auto syncSf2 = [this]() {
    const bool midi = format() == ExportFormat::MidiSf2;
    includeSf2_->setVisible(midi);
    // Fadeout applies to rendered audio only: a PSF is a container and a MIDI is notes, so neither has a tail to
    // fade. Disabled rather than hidden, because the value is still worth SEEING — it is what a WAV would use.
    fade_->setEnabled(format() == ExportFormat::Wav);
  };
  connect(tabs_, &QTabWidget::currentChanged, this, [syncSf2](int) { syncSf2(); });
  syncSf2();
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
