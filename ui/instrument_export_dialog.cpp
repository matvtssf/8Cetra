#include "instrument_export_dialog.h"

#include "dialog_chrome.h"
#include "akseq/loc/loc.h"

#include <QCheckBox>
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
namespace {

QString trText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

QString trText(const char* key, std::initializer_list<akseq::loc::Substitution> vars) {
  return QString::fromStdString(akseq::loc::tr(key, vars));
}

}  // namespace

InstrumentExportDialog::InstrumentExportDialog(const Theme& theme, bool individual,
                                               const QString& instrumentName, int instrumentCount,
                                               int sampleCount, QWidget* parent)
    : QDialog(parent),
      theme_(theme),
      individual_(individual),
      instrumentName_(instrumentName),
      instrumentCount_(instrumentCount),
      sampleCount_(sampleCount) {
  setWindowTitle(trText("instrument.export.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setStyleSheet(theme.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 18, 18, 18);
  column->setSpacing(12);

  auto* header = new QFrame(this);
  header->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(header);
  headerLayout->setContentsMargins(14, 12, 14, 12);
  headerLayout->setSpacing(4);
  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);
  auto* title = new QLabel(trText("instrument.export.title"), header);
  title->setObjectName(QStringLiteral("openCardTitle"));
  titleRow->addWidget(title);
  titleRow->addStretch(1);
  titleRow->addWidget(makeModalCloseButton(this));
  headerLayout->addLayout(titleRow);
  auto* subtitle = new QLabel(
      individual_ ? trText("instrument.export.individual.note", {{"name", instrumentName_.toStdString()}})
                  : trText("instrument.export.bank.note", {{"instruments", std::to_string(instrumentCount_)},
                                                           {"samples", std::to_string(sampleCount_)}}),
      header);
  subtitle->setObjectName(QStringLiteral("openCardDesc"));
  subtitle->setWordWrap(true);
  subtitle->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  subtitle->setFixedHeight(36);
  headerLayout->addWidget(subtitle);
  column->addWidget(header);

  auto* card = new QFrame(this);
  card->setObjectName(QStringLiteral("dialogCard"));
  auto* cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(16, 14, 16, 14);
  cardLayout->setSpacing(10);

  auto* form = new QFormLayout();
  form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
  form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
  form->setHorizontalSpacing(14);
  form->setVerticalSpacing(10);

  auto* scopeValue = new QLabel(individual_ ? instrumentName_ : trText("instrument.export.scope.bank"), card);
  scopeValue->setObjectName(QStringLiteral("instrumentExportScope"));
  scopeValue->setFixedWidth(360);
  scopeValue->setTextInteractionFlags(Qt::TextSelectableByMouse);
  form->addRow(trText("instrument.export.scope"), scopeValue);

  format_ = new QComboBox(card);
  format_->setObjectName(QStringLiteral("instrumentExportFormat"));
  format_->setFixedWidth(240);
  format_->addItem(trText("instrument.export.format.sf2"));
  format_->addItem(trText("instrument.export.format.sfz"));
  format_->addItem(trText("instrument.export.format.sfc"));
  form->addRow(trText("instrument.export.format"), format_);
  cardLayout->addLayout(form);

  description_ = new QLabel(card);
  description_->setObjectName(QStringLiteral("instrumentExportDescription"));
  description_->setWordWrap(true);
  description_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  description_->setFixedHeight(46);
  cardLayout->addWidget(description_);

  envelope_ = new QCheckBox(trText("instrument.export.matchEnvelope"), card);
  envelope_->setObjectName(QStringLiteral("instrumentExportEnvelope"));
  envelope_->setChecked(true);
  envelope_->setToolTip(trText("instrument.export.matchEnvelope.tip"));
  cardLayout->addWidget(envelope_);

  vibrato_ = new QCheckBox(trText("instrument.export.matchVibrato"), card);
  vibrato_->setObjectName(QStringLiteral("instrumentExportVibrato"));
  vibrato_->setChecked(true);
  vibrato_->setToolTip(trText("instrument.export.matchVibrato.tip"));
  cardLayout->addWidget(vibrato_);

  ccMatrix_ = new QCheckBox(trText("instrument.export.sfcCcMatrix"), card);
  ccMatrix_->setObjectName(QStringLiteral("instrumentExportCcMatrix"));
  ccMatrix_->setChecked(false);
  ccMatrix_->setToolTip(trText("instrument.export.sfcCcMatrix.tip"));
  cardLayout->addWidget(ccMatrix_);

  limitNote_ = new QLabel(card);
  limitNote_->setObjectName(QStringLiteral("instrumentExportLimitNote"));
  limitNote_->setWordWrap(true);
  limitNote_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  limitNote_->setFixedHeight(44);
  cardLayout->addWidget(limitNote_);
  cardLayout->addStretch(1);
  column->addWidget(card, 1);

  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
  exportButton_ = buttons->button(QDialogButtonBox::Ok);
  exportButton_->setText(trText("instrument.export.go"));
  exportButton_->setObjectName(QStringLiteral("primaryButton"));
  exportButton_->setDefault(true);
  buttons->button(QDialogButtonBox::Cancel)->setText(trText("dialog.cancel"));
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);
  connect(format_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { syncText(); });
  syncText();

  // One size for every scope and every format.  The text is inside fixed-height reserves above, so a
  // longer format explanation does not push a single button, checkbox or frame edge.
  setFixedSize(560, 468);
}

void InstrumentExportDialog::syncText() {
  const auto format = this->format();
  const char* descriptionKey = "instrument.export.desc.sf2.bank";
  const char* limitKey = "instrument.export.limit.sf2";
  if (format == akseq::exporter::InstrumentExportFormat::Sfz) {
    descriptionKey = individual_ ? "instrument.export.desc.sfz.single" : "instrument.export.desc.sfz.bank";
    limitKey = "instrument.export.limit.sfz";
  } else if (format == akseq::exporter::InstrumentExportFormat::ChipsynthSfc) {
    descriptionKey = individual_ ? "instrument.export.desc.sfc.single" : "instrument.export.desc.sfc.bank";
    limitKey = "instrument.export.limit.sfc";
  } else if (individual_) {
    descriptionKey = "instrument.export.desc.sf2.single";
  }
  description_->setText(trText(descriptionKey));
  limitNote_->setText(trText(limitKey));
  if (ccMatrix_ != nullptr) {
    ccMatrix_->setEnabled(format == akseq::exporter::InstrumentExportFormat::ChipsynthSfc);
  }
  exportButton_->setToolTip(summary());
}

akseq::exporter::InstrumentExportFormat InstrumentExportDialog::format() const {
  switch (format_ == nullptr ? 0 : format_->currentIndex()) {
    case 1: return akseq::exporter::InstrumentExportFormat::Sfz;
    case 2: return akseq::exporter::InstrumentExportFormat::ChipsynthSfc;
    default: return akseq::exporter::InstrumentExportFormat::Sf2;
  }
}

bool InstrumentExportDialog::includeEnvelope() const {
  return envelope_ != nullptr && envelope_->isChecked();
}

bool InstrumentExportDialog::includeVibrato() const {
  return vibrato_ != nullptr && vibrato_->isChecked();
}

bool InstrumentExportDialog::includeChipsynthCcMatrix() const {
  return ccMatrix_ != nullptr && ccMatrix_->isChecked();
}

QString InstrumentExportDialog::summary() const {
  const char* format = "sf2";
  if (this->format() == akseq::exporter::InstrumentExportFormat::Sfz) format = "sfz";
  if (this->format() == akseq::exporter::InstrumentExportFormat::ChipsynthSfc) format = "sfc";
  return QStringLiteral("instrument export %1  scope=%2  envelope=%3  vibrato=%4  ccMatrix=%5")
      .arg(QString::fromLatin1(format))
      .arg(individual_ ? instrumentName_ : QStringLiteral("bank"))
      .arg(includeEnvelope() ? 1 : 0)
      .arg(includeVibrato() ? 1 : 0)
      .arg(includeChipsynthCcMatrix() ? 1 : 0);
}

void InstrumentExportDialog::setFormatForCheck(akseq::exporter::InstrumentExportFormat format) {
  if (format_ != nullptr) format_->setCurrentIndex(static_cast<int>(format));
}

void InstrumentExportDialog::setSettingsForCheck(bool envelope, bool vibrato, bool ccMatrix) {
  if (envelope_ != nullptr) envelope_->setChecked(envelope);
  if (vibrato_ != nullptr) vibrato_->setChecked(vibrato);
  if (ccMatrix_ != nullptr) ccMatrix_->setChecked(ccMatrix);
}

void InstrumentExportDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 36 && windowHandle() != nullptr) {
    windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
