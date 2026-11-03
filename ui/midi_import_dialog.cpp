// Akao Sequencer — the MIDI import optimization modal (docs/153 §153.2/151.3).
//
// DESIGN NOTES THAT ARE NOT OBVIOUS FROM THE LAYOUT.
//   * The detection pane is the ANALYSIS's own deterministic lines, in file order. That is deliberate:
//     the user approves an import; the report they read before Import and the lines the converter emits
//     afterwards come from the same parse, so the two cannot disagree.
//   * "Recommended" and "Match current behaviour" are different starting points, not decoration. The
//     second is what the old importer did before this round (no markers, no driver-native effects), so a
//     user who wants yesterday's result can have it exactly.
//   * A control exists only for a policy the converter implements. Families whose converter has not
//     landed are still described in the detection pane; adding a control that changes nothing would be
//     the same silent half-feature this project keeps finding.

#include "midi_import_dialog.h"

#include "dialog_chrome.h"

#include "akseq/config/driver.h"
#include "akseq/config/target_effects.h"
#include "akseq/loc/loc.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QWindow>

#include <cstddef>
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

namespace akseq::ui {
namespace {

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

[[nodiscard]] QString locText(const char* key,
                              std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

[[nodiscard]] QString fromId(std::string_view id) {
  return QString::fromUtf8(id.data(), static_cast<int>(id.size()));
}

}  // namespace

MidiImportDialog::MidiImportDialog(const Theme& theme, akseq::midi::MidiAnalysis analysis,
                                   std::string targetDriverId, QWidget* parent)
    : QDialog(parent), theme_(theme), analysis_(std::move(analysis)),
      targetDriverId_(std::move(targetDriverId)) {
  setWindowTitle(locText("midiimport.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumWidth(680);
  setStyleSheet(theme_.dialogStyleSheet());

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(18, 16, 18, 18);
  column->setSpacing(10);

  // ---- header --------------------------------------------------------------------------------
  auto* headerRow = new QHBoxLayout();
  headerRow->setContentsMargins(0, 0, 0, 0);
  auto* title = new QLabel(locText("midiimport.title"), this);
  title->setObjectName(QStringLiteral("dialogHeaderTitle"));
  headerRow->addWidget(title);
  headerRow->addStretch(1);
  headerRow->addWidget(makeModalCloseButton(this));
  column->addLayout(headerRow);

  // ---- file summary --------------------------------------------------------------------------
  auto* summary = new QLabel(
      locText("midiimport.summary",
              {{"format", std::to_string(analysis_.format)},
               {"division", std::to_string(analysis_.division)},
               {"tracks", std::to_string(analysis_.foundTracks)},
               {"channels", std::to_string(analysis_.activeChannels)},
               {"notes", std::to_string(analysis_.noteCount)},
               {"seconds", std::to_string(static_cast<long long>(analysis_.estimatedSeconds))}}),
      this);
  summary->setWordWrap(true);
  summary->setObjectName(QStringLiteral("midiImportSummary"));
  column->addWidget(summary);

  // ---- target driver and its budget -----------------------------------------------------------
  auto* targetRow = new QHBoxLayout();
  targetRow->setContentsMargins(0, 0, 0, 0);
  targetRow->setSpacing(metrics::kPadSmall);
  auto* targetLabel = new QLabel(locText("midiimport.target"), this);
  targetLabel->setObjectName(QStringLiteral("formLabel"));
  const akseq::config::MusicSystemDriver* driver =
      akseq::config::driverById(targetDriverId_);
  auto* targetValue = new QLabel(
      driver != nullptr ? QString::fromStdString(akseq::loc::tr(driver->title))
                        : QString::fromStdString(akseq::loc::tr("driver.unknown")),
      this);
  targetValue->setObjectName(QStringLiteral("midiImportTarget"));
  targetRow->addWidget(targetLabel);
  targetRow->addWidget(targetValue);
  targetRow->addStretch(1);
  column->addLayout(targetRow);

  budget_ = new QLabel(this);
  budget_->setWordWrap(true);
  budget_->setObjectName(QStringLiteral("midiImportBudget"));
  buildTargetLine();
  column->addWidget(budget_);

  // ---- what the file contains -----------------------------------------------------------------
  auto* detectedLabel = new QLabel(locText("midiimport.detected"), this);
  detectedLabel->setObjectName(QStringLiteral("formLabel"));
  column->addWidget(detectedLabel);
  detected_ = new QPlainTextEdit(this);
  detected_->setReadOnly(true);
  detected_->setObjectName(QStringLiteral("midiImportDetected"));
  detected_->setMinimumHeight(150);
  detected_->setMaximumHeight(220);
  {
    std::ostringstream pane;
    for (std::size_t i = 0; i < analysis_.lines.size(); ++i) {
      if (i != 0) pane << '\n';
      pane << analysis_.lines[i];
    }
    const QString calibration = calibrationSummary();
    if (!calibration.isEmpty()) pane << '\n' << calibration.toStdString();
    detected_->setPlainText(QString::fromStdString(pane.str()));
  }
  column->addWidget(detected_);

  // ---- presets and wired choices ---------------------------------------------------------------
  auto* presetRow = new QHBoxLayout();
  presetRow->setContentsMargins(0, 0, 0, 0);
  presetRow->setSpacing(metrics::kPadSmall);
  auto* presetLabel = new QLabel(locText("midiimport.preset"), this);
  presetLabel->setObjectName(QStringLiteral("formLabel"));
  preset_ = new QComboBox(this);
  preset_->setObjectName(QStringLiteral("midiImportPreset"));
  preset_->addItem(locText("midiimport.preset.recommended"));
  preset_->addItem(locText("midiimport.preset.current"));
  presetRow->addWidget(presetLabel);
  presetRow->addWidget(preset_);
  presetRow->addStretch(1);
  column->addLayout(presetRow);

  auto* levelsRow = new QHBoxLayout();
  levelsRow->setContentsMargins(0, 0, 0, 0);
  levelsRow->setSpacing(metrics::kPadSmall);
  auto* levelsLabel = new QLabel(locText("midiimport.levels"), this);
  levelsLabel->setObjectName(QStringLiteral("formLabel"));
  levels_ = new QComboBox(this);
  levels_->setObjectName(QStringLiteral("midiImportLevels"));
  levels_->addItem(locText("midiimport.levels.ramp"));
  levels_->addItem(locText("midiimport.levels.oneToOne"));
  levelsRow->addWidget(levelsLabel);
  levelsRow->addWidget(levels_);
  levelsRow->addStretch(1);
  column->addLayout(levelsRow);

  auto* reverbRow = new QHBoxLayout();
  reverbRow->setContentsMargins(0, 0, 0, 0);
  reverbRow->setSpacing(metrics::kPadSmall);
  auto* reverbLabel = new QLabel(locText("midiimport.reverb"), this);
  reverbLabel->setObjectName(QStringLiteral("formLabel"));
  reverb_ = new QComboBox(this);
  reverb_->setObjectName(QStringLiteral("midiImportReverb"));
  reverb_->addItem(locText("midiimport.reverb.file"));
  reverb_->addItem(locText("midiimport.reverb.off"));
  reverbRow->addWidget(reverbLabel);
  reverbRow->addWidget(reverb_);
  reverbRow->addStretch(1);
  column->addLayout(reverbRow);

  markers_ = new QCheckBox(locText("midiimport.markers"), this);
  markers_->setObjectName(QStringLiteral("midiImportMarkers"));
  column->addWidget(markers_);

  auto* calibrationNote = new QLabel(locText("midiimport.calibration.defaults"), this);
  calibrationNote->setWordWrap(true);
  calibrationNote->setObjectName(QStringLiteral("midiImportCalibrationNote"));
  column->addWidget(calibrationNote);

  // ---- footer --------------------------------------------------------------------------------
  auto* buttons = new QDialogButtonBox(this);
  buttons->addButton(locText("dialog.cancel"), QDialogButtonBox::RejectRole);
  auto* importButton = buttons->addButton(locText("midiimport.import"),
                                          QDialogButtonBox::AcceptRole);
  importButton->setObjectName(QStringLiteral("primaryButton"));
  importButton->setDefault(true);
  connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
    readControlsIntoChoices();
    accept();
  });
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  column->addWidget(buttons);

  // The preset is applied last so it can set every control it owns; a user edit after this point is not
  // re-interpreted as a preset change (the preset combo simply keeps showing what was last selected).
  connect(preset_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this](int index) { applyPreset(index); });
  applyPreset(0);
}

void MidiImportDialog::buildTargetLine() {
  const akseq::config::TargetVoiceBudget budget =
      akseq::config::targetVoiceBudget(targetDriverId_);
  const bool over = budget.voices > 0 && analysis_.peakNotes > budget.voices;
  if (budget.voices <= 0) {
    budget_->setText(locText("midiimport.budget.unknown", {{"peak", std::to_string(analysis_.peakNotes)}}));
    return;
  }
  if (over) {
    budget_->setText(locText("midiimport.budget.over",
                             {{"peak", std::to_string(analysis_.peakNotes)},
                              {"voices", std::to_string(budget.voices)},
                              {"tracks", std::to_string(budget.maxTracks)}}));
    budget_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.warning.name()));
  } else {
    budget_->setText(locText("midiimport.budget",
                             {{"peak", std::to_string(analysis_.peakNotes)},
                              {"voices", std::to_string(budget.voices)},
                              {"tracks", std::to_string(budget.maxTracks)}}));
  }
}

QString MidiImportDialog::calibrationSummary() const {
  // Only the channels that OVERRIDE the GM defaults are worth a line; the defaults themselves are stated
  // in midiimport.calibration.defaults below the pane.
  QString out;
  for (const akseq::midi::MidiChannelAnalysis& channel : analysis_.channels) {
    const bool nonDefault = channel.bendSemitones != 2 || channel.modulationDepthCents != 50 ||
                            channel.fineTuneCents != 0 || channel.coarseTuneSemitones != 0;
    if (!nonDefault) continue;
    if (!out.isEmpty()) out += QLatin1Char('\n');
    out += locText("midiimport.calibration.line",
                   {{"channel", std::to_string(channel.channel)},
                    {"bend", std::to_string(channel.bendSemitones)},
                    {"depth", std::to_string(channel.modulationDepthCents)}});
  }
  return out;
}

void MidiImportDialog::applyPreset(int presetIndex) {
  // 0 = Recommended (use what the file declares where the converter supports it), 1 = Match current
  // behaviour (the old merged import: ramp detector, no markers, CC91 as carried).
  const bool recommended = presetIndex == 0;
  if (levels_ != nullptr) levels_->setCurrentIndex(0);  // ramp detector in both presets
  if (reverb_ != nullptr) reverb_->setCurrentIndex(0);   // from the file in both presets
  if (markers_ != nullptr) markers_->setChecked(recommended);
  readControlsIntoChoices();
}

void MidiImportDialog::readControlsIntoChoices() {
  choices_ = akseq::midi::MidiImportChoices{};
  choices_.levels.law = levels_ != nullptr && levels_->currentIndex() == 1
                            ? akseq::midi::MidiLevelChoice::Law::OneToOne
                            : akseq::midi::MidiLevelChoice::Law::RampDetector;
  choices_.reverb = reverb_ != nullptr && reverb_->currentIndex() == 1
                        ? akseq::midi::MidiEffectChoice::Off
                        : akseq::midi::MidiEffectChoice::Native;
  choices_.importMarkers = markers_ != nullptr && markers_->isChecked();
}

QString MidiImportDialog::summary() const {
  return QStringLiteral("midiimport: target=%1 preset=%2 levels=%3 reverb=%4 markers=%5 peak=%6")
      .arg(fromId(targetDriverId_))
      .arg(preset_ != nullptr ? preset_->currentText() : QString())
      .arg(levels_ != nullptr ? levels_->currentText() : QString())
      .arg(reverb_ != nullptr ? reverb_->currentText() : QString())
      .arg(markers_ != nullptr && markers_->isChecked() ? QStringLiteral("keep")
                                                        : QStringLiteral("drop"))
      .arg(analysis_.peakNotes);
}

void MidiImportDialog::mousePressEvent(QMouseEvent* event) {
  // The dialog is frameless, so it carries its own drag strip: pressing the header row starts a system
  // move, exactly like the other modals.
  if (event->button() == Qt::LeftButton && event->position().y() < 36.0) {
    if (windowHandle() != nullptr) windowHandle()->startSystemMove();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

}  // namespace akseq::ui
