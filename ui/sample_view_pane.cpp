#include "sample_view_pane.h"

#include "akseq/chip/spu_adpcm.h"
#include "akseq/loc/loc.h"  // akseq::loc::tr — the pane's title, list heading and empty state

#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>

namespace akseq::ui {

namespace {
// THE SHAPE, and it is the user's own list: "put the sample view section at the top, the sample list should
// be on the right, the waveform view should be ... maximized to its column. The waveform view should be
// showing any sample loop start values. Please also put the sample meta data under it."
//
// So: the waveform is the pane's MAIN column and grows with it (it is no longer a fixed 320x96 thumbnail —
// "maximized to its column"), the sample list is the narrow RIGHT-hand column, and the metadata sits UNDER
// the waveform where the numbers belong to the picture above them.
constexpr int kWaveMinWidth = 320;
constexpr int kWaveMinHeight = 132;
// The waveform's own ceiling. It is the pane's main column, so it takes the WIDTH it is given; its height is
// capped because the envelope and the keyboard share the same window, and a pane that grows without limit is a
// pane that hides the two below it.
constexpr int kWaveMaxHeight = 200;
constexpr int kListWidth = 260;
constexpr int kListMinHeight = 120;
}  // namespace

// The waveform, as its own widget so the LAYOUT places it. See the `wave_` member's comment for why it is
// not painted by the pane itself. It reaches the pane's data through `setData` rather than by being a
// friend: the pane owns the decoded samples and pushes them, so the picture cannot outlive its source.
class SampleWave : public QWidget {
 public:
  SampleWave(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
    // EXPANDS to the width it is given — "maximized to its column" means the pane's width is the waveform's
    // width — and STOPS at a height that leaves the other two panes in the stack on screen. The whole stack
    // (sample view, envelope, keyboard) has to fit one window; a waveform that ate every spare pixel would push
    // the keyboard below the fold, which is the same defect as a pane nobody can see.
    setMinimumSize(kWaveMinWidth, kWaveMinHeight);
    setMaximumHeight(kWaveMaxHeight);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  void setData(const std::vector<std::int16_t>* samples, int loopStart, int loopEnd,
               std::uint32_t startAddress, std::uint32_t loopStartAddress,
               std::uint32_t loopEndAddress) {
    samples_ = samples;
    loopStart_ = loopStart;
    loopEnd_ = loopEnd;
    startAddress_ = startAddress;
    loopStartAddress_ = loopStartAddress;
    loopEndAddress_ = loopEndAddress;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  Theme theme_;
  const std::vector<std::int16_t>* samples_ = nullptr;
  int loopStart_ = -1;
  int loopEnd_ = -1;
  std::uint32_t startAddress_ = 0;
  std::uint32_t loopStartAddress_ = 0;
  std::uint32_t loopEndAddress_ = 0;
};

SampleViewPane::SampleViewPane(const Theme& theme, QWidget* parent) : QWidget(parent) {
  theme_ = theme;

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);

  heading_ = new QLabel(this);
  heading_->setObjectName(QStringLiteral("panelHeader"));
  heading_->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPadSmall);
  // The pane's own title, from the catalog (`pane.sample` = "SAMPLE VIEW"). It used to be the word for one
  // sample, which the info line below now says with the id in it.
  heading_->setText(QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr("pane.sample"))));
  column->addWidget(heading_);

  // THE TWO COLUMNS. The waveform takes the width it is given (left), the list is the narrow right-hand
  // column, and the metadata sits under the waveform.
  auto* row = new QHBoxLayout();
  row->setContentsMargins(metrics::kPad, 0, metrics::kPad, 0);
  row->setSpacing(metrics::kPad);

  auto* waveColumn = new QVBoxLayout();
  waveColumn->setContentsMargins(0, 0, 0, 0);
  waveColumn->setSpacing(2);
  auto* wave = new SampleWave(theme_, this);
  wave_ = wave;
  waveColumn->addWidget(wave_, 1);
  // The line that names what is on screen, then the hardware numbers — both UNDER the waveform, where the
  // user asked for the metadata.
  title_ = new QLabel(this);
  title_->setObjectName(QStringLiteral("sampleTitle"));
  title_->setWordWrap(true);
  title_->setText(QString::fromStdString(akseq::loc::tr("instrument.sample")));
  waveColumn->addWidget(title_);
  metadata_ = new QLabel(this);
  metadata_->setObjectName(QStringLiteral("sampleMeta"));
  metadata_->setWordWrap(true);
  metadata_->setFont(theme_.uiFont(-1));
  waveColumn->addWidget(metadata_);

  // ---- THE LOOP-START CONTROL, UNDER THE METADATA IT BELONGS WITH ------------------------------
  //
  // The user: *"you need to give me looping controls in the sample menu so I can fiddle with the sample
  // looping"*, then narrowed to **"all I need is loop start."** One row: a label and a spin box holding the
  // repeat address in SPU 16-byte blocks, which is the only granularity the hardware's register has. The
  // waveform above it already marks the loop, so the control and the picture move together.
  {
    auto* loopRow = new QHBoxLayout();
    loopRow->setContentsMargins(0, 0, 0, 0);
    loopRow->setSpacing(metrics::kPad);
    loopStartLabel_ = new QLabel(this);
    loopStartLabel_->setObjectName(QStringLiteral("sampleLoopStartLabel"));
    loopStartLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.loopStart")));
    loopStartLabel_->setFont(theme_.uiFont(-1));
    loopRow->addWidget(loopStartLabel_);
    loopStartSpin_ = new QSpinBox(this);
    loopStartSpin_->setObjectName(QStringLiteral("sampleLoopStart"));
    loopStartSpin_->setRange(0, 65535);
    loopStartSpin_->setKeyboardTracking(false);
    loopStartSpin_->setToolTip(QString::fromStdString(akseq::loc::tr("sample.loopStart.hint")));
    loopRow->addWidget(loopStartSpin_);
    // WRITTEN FROM INSIDE `setArticulation`, so the pane must not treat its own update as the user's edit --
    // without the guard, selecting a sample would emit an edit for the value it had just read.
    QObject::connect(loopStartSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this,
                     [this](int block) {
                       if (loopStartSyncing_) return;
                       emit loopStartEdited(articulationId_, block);
                     });
    loopRow->addStretch(1);
    waveColumn->addLayout(loopRow);
  }

  // --- Chrono Trigger PWM Pulse settings (WP-I) ---
  {
    pwmBox_ = new QWidget(this);
    pwmBox_->setObjectName(QStringLiteral("pwmBox"));
    auto* pwmLayout = new QVBoxLayout(pwmBox_);
    pwmLayout->setContentsMargins(0, metrics::kPad, 0, 0);
    pwmLayout->setSpacing(metrics::kPad);

    pwmTitle_ = new QLabel(pwmBox_);
    pwmTitle_->setObjectName(QStringLiteral("pwmTitle"));
    pwmTitle_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.title")));
    pwmTitle_->setFont(theme_.uiFont(0));
    pwmLayout->addWidget(pwmTitle_);

    auto* grid = new QHBoxLayout();
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setSpacing(metrics::kPad);

    // Duty Min %
    pwmDutyMinLabel_ = new QLabel(pwmBox_);
    pwmDutyMinLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.dutyMin")));
    pwmDutyMinLabel_->setFont(theme_.uiFont(-1));
    grid->addWidget(pwmDutyMinLabel_);
    pwmDutyMinSpin_ = new QSpinBox(pwmBox_);
    pwmDutyMinSpin_->setRange(0, 100);
    pwmDutyMinSpin_->setKeyboardTracking(false);
    grid->addWidget(pwmDutyMinSpin_);

    // Duty Max %
    pwmDutyMaxLabel_ = new QLabel(pwmBox_);
    pwmDutyMaxLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.dutyMax")));
    pwmDutyMaxLabel_->setFont(theme_.uiFont(-1));
    grid->addWidget(pwmDutyMaxLabel_);
    pwmDutyMaxSpin_ = new QSpinBox(pwmBox_);
    pwmDutyMaxSpin_->setRange(0, 100);
    pwmDutyMaxSpin_->setKeyboardTracking(false);
    grid->addWidget(pwmDutyMaxSpin_);

    // LFO Hz (x10)
    pwmLfoLabel_ = new QLabel(pwmBox_);
    pwmLfoLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.lfoHz")));
    pwmLfoLabel_->setFont(theme_.uiFont(-1));
    grid->addWidget(pwmLfoLabel_);
    pwmLfoSpin_ = new QSpinBox(pwmBox_);
    pwmLfoSpin_->setRange(1, 200);  // 0.1 .. 20.0 Hz
    pwmLfoSpin_->setKeyboardTracking(false);
    grid->addWidget(pwmLfoSpin_);

    // Update Hz
    pwmUpdateLabel_ = new QLabel(pwmBox_);
    pwmUpdateLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.updateHz")));
    pwmUpdateLabel_->setFont(theme_.uiFont(-1));
    grid->addWidget(pwmUpdateLabel_);
    pwmUpdateSpin_ = new QSpinBox(pwmBox_);
    pwmUpdateSpin_->setRange(1, 240);  // 1 .. 240 Hz
    pwmUpdateSpin_->setKeyboardTracking(false);
    grid->addWidget(pwmUpdateSpin_);

    grid->addStretch(1);
    pwmLayout->addLayout(grid);

    auto emitPwmChange = [this]() {
      if (pwmSyncing_ || bank_ == nullptr || !bank_->pwmPulse.has_value()) return;
      const double minDuty = static_cast<double>(pwmDutyMinSpin_->value()) / 100.0;
      const double maxDuty = static_cast<double>(pwmDutyMaxSpin_->value()) / 100.0;
      const double lfoHz = static_cast<double>(pwmLfoSpin_->value()) / 10.0;
      const double updateHz = static_cast<double>(pwmUpdateSpin_->value());
      emit pwmPulseSettingsEdited(minDuty, maxDuty, lfoHz, updateHz);
    };

    connect(pwmDutyMinSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, emitPwmChange);
    connect(pwmDutyMaxSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, emitPwmChange);
    connect(pwmLfoSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, emitPwmChange);
    connect(pwmUpdateSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, emitPwmChange);

    pwmBox_->setVisible(false);
    waveColumn->addWidget(pwmBox_);
  }
  row->addLayout(waveColumn, 1);

  auto* listColumn = new QVBoxLayout();
  listColumn->setContentsMargins(0, 0, 0, 0);
  listColumn->setSpacing(2);
  listHeading_ = new QLabel(this);
  listHeading_->setObjectName(QStringLiteral("sectionHeader"));
  listHeading_->setText(QString::fromStdString(akseq::loc::tr("pane.samples")));
  listHeading_->setFont(theme_.uiFont(-1));
  listColumn->addWidget(listHeading_);

  list_ = new QListWidget(this);
  list_->setUniformItemSizes(true);
  list_->setFrameShape(QFrame::NoFrame);
  list_->setFixedWidth(kListWidth);
  list_->setMinimumHeight(kListMinHeight);
  // The catalog's own sentence for this list is its tooltip rather than a second heading: it explains the
  // relationship between the list and the keys, which is exactly what a reader needs once and a heading
  // cannot hold ("click a sample to show it; the keys above show the sample number that serves them").
  list_->setToolTip(QString::fromStdString(akseq::loc::tr("sample.list.hint")));
  listColumn->addWidget(list_, 1);

  // THE TWO FILE VERBS (the user, 2026-11-21: "add sample saving in the sample tab, and sample importation
  // buttons"). Save writes the sample the waveform is showing - both the bank decode and a source PCM sample
  // arrive here through the same `samples_`, so one button serves every family. Import is the shell's job
  // (it owns the model and the session's sample table), so the button only asks for it.
  {
    auto* fileRow = new QHBoxLayout();
    fileRow->setContentsMargins(0, 0, 0, 0);
    fileRow->setSpacing(metrics::kPadSmall);
    saveSampleBtn_ = new QPushButton(this);
    saveSampleBtn_->setObjectName(QStringLiteral("sampleSaveButton"));
    saveSampleBtn_->setText(QString::fromStdString(akseq::loc::tr("sample.save")));
    saveSampleBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("sample.save.hint")));
    saveSampleBtn_->setCursor(Qt::PointingHandCursor);
    fileRow->addWidget(saveSampleBtn_, 1);
    importSampleBtn_ = new QPushButton(this);
    importSampleBtn_->setObjectName(QStringLiteral("sampleImportButton"));
    importSampleBtn_->setText(QString::fromStdString(akseq::loc::tr("sample.import")));
    importSampleBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("sample.import.hint")));
    importSampleBtn_->setCursor(Qt::PointingHandCursor);
    fileRow->addWidget(importSampleBtn_, 1);
    connect(saveSampleBtn_, &QPushButton::clicked, this, [this]() {
      if (samples_.empty()) return;
      const QString suggested = QDir(QDir::homePath()).filePath(QStringLiteral("sample-%1.wav").arg(articulationId_));
      const QString path = QFileDialog::getSaveFileName(this, QString::fromStdString(akseq::loc::tr("sample.save.title")),
                                                        suggested, QStringLiteral("WAV (*.wav)"));
      if (path.isEmpty()) return;
      QString error;
      if (!saveSelectedSample(path, &error)) {
        QMessageBox::warning(this, QString::fromStdString(akseq::loc::tr("sample.save.title")), error);
      }
    });
    connect(importSampleBtn_, &QPushButton::clicked, this, &SampleViewPane::sampleImportRequested);
    listColumn->addLayout(fileRow);
  }
  row->addLayout(listColumn);

  // NO STRETCH AFTER THE COLUMNS: the waveform's own column is the stretch (it was given stretch 1 above), so
  // "maximized to its column" is the layout's rule rather than the waveform's own fixed size. Anything left
  // over would have been a third column of nothing.
  column->addLayout(row, 1);
  column->addStretch(0);

  // The left column's own selection IS the selection: clicking a row shows that sample and tells the caller,
  // which is what puts the sample's number on the keyboard.
  connect(list_, &QListWidget::currentRowChanged, this, [this](int rowIndex) {
    if (loading_ || rowIndex < 0) return;
    QListWidgetItem* item = list_->item(rowIndex);
    if (item == nullptr) return;
    const int id = item->data(Qt::UserRole).toInt();
    if (id == articulationId_) return;
    setArticulation(id);
    emit sampleSelected(id);
  });

  setMinimumHeight(kWaveMinHeight + 76);

  // Styled here as well as in `setTheme`, for the reason InstrumentPanel's constructor records: the shell
  // never calls `setTheme` on the instrument pane, so a rule that lives only in that method never runs — and
  // this one is what makes the sample list look like part of the pane rather than like a default widget.
  setTheme(theme);
}

void SampleViewPane::retranslate() {
  heading_->setText(QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr("pane.sample"))));
  if (listHeading_ != nullptr) {
    listHeading_->setText(QString::fromStdString(akseq::loc::tr("pane.samples")));
  }
  if (pwmTitle_ != nullptr) {
    pwmTitle_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.title")));
  }
  if (pwmDutyMinLabel_ != nullptr) {
    pwmDutyMinLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.dutyMin")));
  }
  if (pwmDutyMaxLabel_ != nullptr) {
    pwmDutyMaxLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.dutyMax")));
  }
  if (pwmLfoLabel_ != nullptr) {
    pwmLfoLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.lfoHz")));
  }
  if (pwmUpdateLabel_ != nullptr) {
    pwmUpdateLabel_->setText(QString::fromStdString(akseq::loc::tr("sample.pwm.updateHz")));
  }
  if (saveSampleBtn_ != nullptr) {
    saveSampleBtn_->setText(QString::fromStdString(akseq::loc::tr("sample.save")));
    saveSampleBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("sample.save.hint")));
  }
  if (importSampleBtn_ != nullptr) {
    importSampleBtn_->setText(QString::fromStdString(akseq::loc::tr("sample.import")));
    importSampleBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("sample.import.hint")));
  }
  // The info line and the metadata carry NUMBERS the catalog composes sentences around, so they are rebuilt
  // rather than re-worded: `rebuild` re-resolves every key and re-derives the numbers from the same bank.
  if (articulationId_ >= 0) {
    rebuild();
    pushWave();
  } else {
    title_->setText(QString::fromStdString(akseq::loc::tr("instrument.sample")));
    metadataHardware_.clear();
    updateMetadata();
  }
  update();
}

void SampleViewPane::setMetadataExtra(const QString& text) {
  metadataExtra_ = text;
  updateMetadata();
}

void SampleViewPane::updateMetadata() {
  if (metadata_ == nullptr) return;
  metadata_->setText(metadataExtra_.isEmpty() ? metadataHardware_
                                              : metadataHardware_ + QStringLiteral("\n") + metadataExtra_);
}

void SampleViewPane::setSampleList(const std::vector<Entry>& entries) {
  // Guarded, because clearing and refilling the list moves the current row and the selection signal is what
  // drives the rest of the pane: an unguarded rebuild would report a selection the user never made.
  loading_ = true;
  list_->clear();
  for (const Entry& entry : entries) {
    auto* item = new QListWidgetItem(entry.label, list_);
    item->setData(Qt::UserRole, entry.id);
    if (!entry.tip.isEmpty()) item->setToolTip(entry.tip);
  }
  loading_ = false;
  selectRowSilently(articulationId_);
}

void SampleViewPane::selectRowSilently(int id) {
  if (list_ == nullptr) return;
  loading_ = true;
  int rowIndex = -1;
  for (int i = 0; i < list_->count(); ++i) {
    if (list_->item(i)->data(Qt::UserRole).toInt() == id) {
      rowIndex = i;
      break;
    }
  }
  if (rowIndex >= 0) {
    list_->setCurrentRow(rowIndex);
    list_->scrollToItem(list_->item(rowIndex));
  } else {
    list_->setCurrentRow(-1);
  }
  loading_ = false;
}

void SampleViewPane::setSelectedSample(int id) { selectRowSilently(id); }

int SampleViewPane::selectedSample() const {
  if (list_ == nullptr || list_->currentRow() < 0) return articulationId_;
  QListWidgetItem* item = list_->item(list_->currentRow());
  return item == nullptr ? articulationId_ : item->data(Qt::UserRole).toInt();
}

int SampleViewPane::listCount() const { return list_ == nullptr ? 0 : list_->count(); }

void SampleViewPane::setTheme(const Theme& theme) {
  theme_ = theme;
  setStyleSheet(QStringLiteral(
                    "QLabel { background: transparent; color: %1; }"
                    "QLabel#panelHeader { color: %2; font-weight: bold; font-size: " AKSEQ_QSS_PX_13 "; text-transform: uppercase; }"
                    "QLabel#sectionHeader { color: %1; font-weight: bold; font-size: " AKSEQ_QSS_PX_11 "; text-transform: uppercase; }"
                    "QLabel#sampleTitle { color: %2; font-weight: bold; font-size: " AKSEQ_QSS_PX_13 "; }"
                    "QLabel#sampleMeta { color: %1; font-size: " AKSEQ_QSS_PX_11 "; font-family: monospace; }"
                    "QListWidget { background: %3; color: %2; border: 1px solid %5; border-radius: 5px; font-size: " AKSEQ_QSS_PX_12 "; selection-background-color: %6; selection-color: %7; outline: none; }"
                    "QListWidget::item { padding: 5px 10px; border-bottom: 1px solid %8; color: %2; }"
                    "QListWidget::item:hover { background: %4; color: %7; }"
                    "QListWidget::item:selected, QListWidget::item:selected:active, QListWidget::item:selected:!active { background: %6; color: %7; font-weight: bold; }")
                    .arg(theme_.textDim.name(),         // %1
                         theme_.textPrimary.name(),     // %2
                         theme_.paneBg.name(),          // %3
                         theme_.panelAltBg.name(),      // %4
                         theme_.border.name(),          // %5
                         theme_.controlBgHover.name(),  // %6
                         theme_.textOnAccent.name(),    // %7
                         theme_.itemHairline.name(QColor::HexArgb)));  // %8
  if (listHeading_ != nullptr) listHeading_->setFont(theme_.uiFont(-1, true));
  if (auto* wave = static_cast<SampleWave*>(wave_)) wave->setTheme(theme);
  update();
}

int SampleViewPane::listWidth() const { return list_ == nullptr ? 0 : list_->width(); }

int SampleViewPane::listHeight() const { return list_ == nullptr ? 0 : list_->height(); }

int SampleViewPane::waveWidth() const { return wave_ == nullptr ? 0 : wave_->width(); }

int SampleViewPane::waveHeight() const { return wave_ == nullptr ? 0 : wave_->height(); }

// ---- THE LOOP-START CONTROL, AND THE UNIT IT SPEAKS ----------------------------------------------
//
// THE UNIT IS DRIVER-DEPENDENT, AND THAT IS A REQUIREMENT RATHER THAN AN IMPLEMENTATION DETAIL. In PSX output
// mode the repeat address is a PSX SPU address whose granularity is a 16-byte block, so this control counts
// BLOCKS. When an SPC output mode arrives it must count what the S-DSP's own repeat register counts, which is
// not the same quantity or the same range -- the S-DSP loops on its own address units and its samples are BRR
// blocks with their own alignment. **The user's instruction: "the loop needs to follow PSX rules when in PSX
// mode, and SPC rules when in SPC mode, that needs to be noted. Currently we are not using an SPC output mode
// YET but that will change in the future."**
//
// So this control is built for the ONE output mode that exists (see `AkaoBank`'s PSX SPU model) and the switch
// belongs where the mode is known: when the SPC writer lands, this setter takes the mode's unit and range
// rather than gaining a second control, so there cannot be two loop numbers that disagree.
int SampleViewPane::loopStartBlock() const {
  return loopStartSpin_ != nullptr ? loopStartSpin_->value() : -1;
}

void SampleViewPane::setLoopStartBlock(int block, bool repeats) {
  if (loopStartSpin_ == nullptr) return;
  loopStartSyncing_ = true;
  loopStartSpin_->setValue(std::max(0, block));
  // A ONE-SHOT HAS NO LOOP POINT TO MOVE: its record still carries an address (FF4's build sets it equal to
  // the start), so the control would offer an edit that means nothing. Disabled rather than hidden, so the
  // number stays visible as the fact it is.
  loopStartSpin_->setEnabled(repeats);
  loopStartSyncing_ = false;
}

void SampleViewPane::setBank(std::shared_ptr<const akseq::play::AkaoBank> bank) {
  // THE OWNER GOES WITH THE VIEW (2026-11-15): the drawing code keeps its raw view of the bank, and the
  // owning handle keeps that view's object alive across the caller's reloads (see the header's note).
  bankOwner_ = std::move(bank);
  bank_ = bankOwner_.get();
  clear();
}

void SampleViewPane::setNativeSamples(std::vector<NativeSample> samples) {
  nativeSamples_ = std::move(samples);
  if (articulationId_ >= 0) setArticulation(articulationId_);
}

void SampleViewPane::addNativeSample(NativeSample sample) {
  nativeSamples_.push_back(std::move(sample));
  // The pane already draws an imported sample through the native lane, so selecting it is all that is
  // needed for the waveform; the shell owns the list row and the model entry.
  if (articulationId_ < 0 && !nativeSamples_.empty()) setArticulation(nativeSamples_.back().id);
}

bool SampleViewPane::saveSelectedSample(const QString& path, QString* error) const {
  if (samples_.empty()) {
    if (error != nullptr) *error = QStringLiteral("there is no sample on screen to save");
    return false;
  }
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    if (error != nullptr) *error = file.errorString();
    return false;
  }
  QByteArray bytes;
  bytes.resize(static_cast<int>(samples_.size() * 2));
  for (std::size_t i = 0; i < samples_.size(); ++i) {
    const std::uint16_t value = static_cast<std::uint16_t>(samples_[i]);
    bytes[static_cast<int>(i * 2)] = static_cast<char>(value & 0xFF);
    bytes[static_cast<int>(i * 2 + 1)] = static_cast<char>((value >> 8) & 0xFF);
  }
  const auto write32 = [&file](std::uint32_t value) {
    const char out[4] = {static_cast<char>(value & 0xFF), static_cast<char>((value >> 8) & 0xFF),
                         static_cast<char>((value >> 16) & 0xFF), static_cast<char>((value >> 24) & 0xFF)};
    file.write(out, 4);
  };
  const auto write16 = [&file](std::uint16_t value) {
    const char out[2] = {static_cast<char>(value & 0xFF), static_cast<char>((value >> 8) & 0xFF)};
    file.write(out, 2);
  };
  const std::uint32_t dataBytes = static_cast<std::uint32_t>(bytes.size());
  const std::uint32_t rate = static_cast<std::uint32_t>(currentSampleRate_ > 0 ? currentSampleRate_ : 44100);
  file.write("RIFF", 4);
  write32(36u + dataBytes);
  file.write("WAVE", 4);
  file.write("fmt ", 4);
  write32(16);          // PCM fmt chunk size
  write16(1);           // PCM
  write16(1);           // mono: a sample is one channel
  write32(rate);
  write32(rate * 2);    // byte rate
  write16(2);           // block align
  write16(16);          // bits per sample
  file.write("data", 4);
  write32(dataBytes);
  if (file.write(bytes) != bytes.size() || !file.flush()) {
    if (error != nullptr) *error = file.errorString();
    return false;
  }
  return true;
}

void SampleViewPane::clear() {
  samples_.clear();
  loopStart_ = loopEnd_ = -1;
  loopRepeats_ = false;
  loopAddress_ = 0;
  articulationId_ = -1;
  title_->setText(QString::fromStdString(akseq::loc::tr("instrument.sample")));
  metadataHardware_.clear();
  updateMetadata();
  pushWave();
  update();
}

void SampleViewPane::pushWave() {
  if (auto* wave = static_cast<SampleWave*>(wave_)) {
    wave->setData(&samples_, loopStart_, loopEnd_, addressOfIndex(0), addressOfIndex(loopStart_),
                  addressOfIndex(loopEnd_));
  }
}

std::uint32_t SampleViewPane::addressOfIndex(int sampleIndex) const {
  // 28 decoded samples per 16-byte block, so an index maps to an address through the block it lands in. Clamped
  // at zero: a negative index would otherwise wrap into a huge unsigned offset and print an address from
  // nowhere.
  return sampleStartAddr_ + static_cast<std::uint32_t>(std::max(0, sampleIndex) /
                                                       akseq::chip::spu::kSamplesPerBlock) *
                              akseq::chip::spu::kBlockBytes;
}

void SampleViewPane::setArticulation(int id) {
  if (id < 0) {
    clear();
    return;
  }
  articulationId_ = id;
  rebuild();
  // The waveform follows the articulation this pane just resolved, and the LIST highlights it — the
  // highlighted sample is the one the instrument uses (docs/19 item 4), and a pane showing sample 5 while
  // row 0 stayed highlighted would be saying two different things.
  pushWave();
  selectRowSilently(id);
  update();
}

void SampleViewPane::rebuild() {
  samples_.clear();
  loopStart_ = loopEnd_ = -1;
  loopRepeats_ = false;
  sampleStartAddr_ = sampleEndAddr_ = 0;
  emptyReason_.clear();
  // An AKAO bank's sample plays at the SPU's own rate; a source sample states its rate below.
  currentSampleRate_ = 44100;

  // GC/WII SOURCE PCM FIRST. These samples are decoded PCM, not PSX ADPCM blocks; there is no AkaoBank to
  // parse, which is why the Samples tab used to show 459 names beside "no bank parsed".
  for (const NativeSample& native : nativeSamples_) {
    if (native.id != articulationId_) continue;
    samples_ = native.samples;
    loopStart_ = native.loopStart;
    loopEnd_ = native.loopEnd >= 0 ? native.loopEnd : static_cast<int>(samples_.size());
    loopRepeats_ = native.loopRepeats;
    currentSampleRate_ = native.sampleRate > 0 ? native.sampleRate : 44100;
    sampleStartAddr_ = 0;
    sampleEndAddr_ = static_cast<std::uint32_t>(samples_.size() * 2);
    title_->setText(QStringLiteral("  %1  %2 Hz  root %3")
                        .arg(QString::fromStdString(akseq::loc::tr("instrument.sample")))
                        .arg(native.sampleRate)
                        .arg(native.rootKey));
    metadataHardware_ = QStringLiteral("%1 Hz · root key %2 · %3 sample(s) · %4")
                            .arg(native.sampleRate)
                            .arg(native.rootKey)
                            .arg(samples_.size())
                            .arg(loopRepeats_ ? QStringLiteral("looped") : QStringLiteral("one-shot"));
    updateMetadata();
    setLoopStartBlock(loopStart_ >= 0 ? loopStart_ : 0, loopRepeats_);
    return;
  }

  if (bank_ == nullptr || bank_->empty()) {
    emptyReason_ = QStringLiteral("no bank parsed");
    title_->setText(QStringLiteral("  %1").arg(
        QString::fromStdString(akseq::loc::tr("sample.title.nobank"))));
    return;
  }
  const int count = static_cast<int>(bank_->articulationCount());
  if (articulationId_ < 0 || articulationId_ >= count) {
    emptyReason_ = QStringLiteral("art %1 out of range (0..%2)")
                       .arg(articulationId_)
                       .arg(count - 1);
    title_->setText(QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr("instrument.sample"))));
    return;
  }

  // The COLLECTION this articulation belongs to, not the merged list: both collections upload into SPU
  // RAM and they OVERLAP, so the same address means different bytes depending on which collection is
  // meant. Asking the bank which collection owns this articulation is the only correct way to read its
  // sample data.
  const auto& art = bank_->articulations[static_cast<std::size_t>(articulationId_)];
  const auto* coll = bank_->collectionForArticulation(static_cast<std::size_t>(articulationId_));
  // Not `data`: QObject has a `data()` member, so a local of that name hides it (C4458). The bytes this
  // names are the section's raw SPU samples, so the name says that.
  const std::uint8_t* sampleBytes = coll ? coll->samples.data() : bank_->samples.data();
  const std::size_t size = coll ? coll->samples.size() : bank_->samples.size();
  const std::uint32_t spuDest = coll ? coll->spuDest : bank_->spuDest;

  if (sampleBytes == nullptr || size == 0) {
    emptyReason_ = QStringLiteral("the %1 section has no sample bytes")
                       .arg(coll ? QStringLiteral("collection") : QStringLiteral("primary"));
    title_->setText(QStringLiteral("  %1").arg(QString::fromStdString(
        akseq::loc::tr("sample.title.nodata", {{"id", std::to_string(articulationId_)}}))));
    return;
  }
  if (art.spuStart < spuDest) {
    emptyReason_ = QStringLiteral("spuStart 0x%1 is below the section base 0x%2")
                       .arg(art.spuStart, 0, 16)
                       .arg(spuDest, 0, 16);
    title_->setText(QStringLiteral("  %1").arg(QString::fromStdString(
        akseq::loc::tr("sample.title.nodata", {{"id", std::to_string(articulationId_)}}))));
    return;
  }
  const std::size_t offset = art.spuStart - spuDest;
  if (offset >= size) {
    emptyReason_ = QStringLiteral("spuStart offset 0x%1 is past the section size 0x%2")
                       .arg(offset, 0, 16)
                       .arg(size, 0, 16);
    title_->setText(QStringLiteral("  %1").arg(QString::fromStdString(
        akseq::loc::tr("sample.title.outside", {{"id", std::to_string(articulationId_)}}))));
    return;
  }

  // THE END IS THE NEXT ARTICULATION THAT STARTS AFTER THIS ONE, else the end of the section. The loop is
  // a region inside the sample, never its end — taking it as the end is what drew only the attack.
  std::size_t endOffset = size;
  for (int i = 0; i < count; ++i) {
    if (i == articulationId_) continue;
    const auto& other = bank_->articulations[static_cast<std::size_t>(i)];
    if (other.spuStart <= art.spuStart || other.spuStart < spuDest) continue;
    const std::size_t otherOffset = other.spuStart - spuDest;
    if (otherOffset < endOffset) endOffset = otherOffset;
  }
  if (endOffset <= offset) endOffset = std::min(size, offset + akseq::chip::spu::kBlockBytes);

  sampleStartAddr_ = art.spuStart;
  sampleEndAddr_ = spuDest + static_cast<std::uint32_t>(endOffset);

  // Decode block by block, carrying the history. A partial trailing block is decoded as far as it goes
  // rather than dropped, because a sample that ends mid-block is a real thing in this format.
  akseq::chip::spu::History history{};
  std::size_t at = offset;
  const std::size_t blocks = (endOffset - offset) / akseq::chip::spu::kBlockBytes;
  if (blocks == 0) {
    emptyReason_ = QStringLiteral("0 blocks: start 0x%1 end 0x%2 (%3 bytes)")
                       .arg(sampleStartAddr_, 0, 16)
                       .arg(sampleEndAddr_, 0, 16)
                       .arg(endOffset - offset);
  }
  samples_.reserve(blocks * akseq::chip::spu::kSamplesPerBlock);

  for (std::size_t b = 0; b < blocks; ++b) {
    akseq::chip::spu::Block block{};
    akseq::chip::spu::decodeBlock(sampleBytes + at, block, history);
    at += akseq::chip::spu::kBlockBytes;

    // The loop start is the FIRST block carrying the start flag; the repeat flag is read from the blocks
    // because that is where the hardware keeps it — the articulation record's `spuLoop` is an address
    // the blocks must agree with, not the authority on whether looping happens.
    if (block.loopStart && loopStart_ < 0) {
      loopStart_ = static_cast<int>(samples_.size());
    }
    if (block.loopEnd && block.loopRepeat) loopRepeats_ = true;

    for (std::int16_t sample : block.samples) samples_.push_back(sample);
  }

  // WHERE THE LOOP IS, FROM THE TWO PLACES THAT KNOW IT - AND THEY ARE NOT THE SAME FIELD.
  //
  //   * the BLOCKS carry the Loop-Start flag (PSX ADPCM bit 2), and the hardware latches its repeat
  //     address from that block. Read above, into `loopStart_`, as the loop's START.
  //   * the ARTICULATION RECORD carries the loop address. It is the authority for the FF7 bank, whose
  //     blocks set no start flag at all (measured: 0 of its 30,201 blocks), and it is also the START.
  //
  // Neither of them is the loop's END. The repeat returns FROM the block carrying END|REPEAT, which is
  // the sample's LAST block - so the loop ends where the sample ends, and that is what `loopEnd_` holds.
  //
  // THIS USED TO BE INVERTED: the record's loop START was stored in `loopEnd_`, and the range was then
  // printed as `loopStart..loopEnd` - the loop's start, then the loop's start again. For any sample whose
  // loop begins at its first block the pane therefore read "0..0", which looks like a sample that does
  // not loop at all. That is what the user saw on an FF4 bank ("they technically do [loop], but they
  // don't follow their proper sample looping positions"): FF4's strings loop from block 0, and its flute
  // from block 41, and both were displayed as if the loop had no length.
  loopAddress_ = art.spuLoop;
  // A LOOP EXISTS ONLY IF THE DATA REPEATS. The END|REPEAT flag on the last block is what the hardware
  // obeys, and a one-shot's record still carries a loop address (FF4's build sets it equal to the
  // start), so taking the record alone as proof of a loop is how a sample that simply ends got a range.
  if (loopRepeats_ && !samples_.empty()) {
    if (loopStart_ < 0 && art.spuLoop >= art.spuStart && art.spuLoop < sampleEndAddr_) {
      // The record's address, as a sample index - used only when the blocks did not already say where
      // the loop starts, which is the FF7 bank's case (0 of its 30,201 blocks carries the start flag).
      const std::uint32_t byteOffset = art.spuLoop - art.spuStart;
      loopStart_ = static_cast<int>(byteOffset / akseq::chip::spu::kBlockBytes) *
                   static_cast<int>(akseq::chip::spu::kSamplesPerBlock);
    }
    if (loopStart_ < 0) loopStart_ = 0;  // it repeats, but nothing says from where: the whole sample
    // AND WHERE IT ENDS: at the end of the sample. This used to hold the record's loop START, so the
    // range printed as `start..start` - "0..0" for anything looping from its first block.
    loopEnd_ = static_cast<int>(samples_.size());
  }
  // SHOW THE LOOP START IN THE CONTROL, in the unit the control speaks: PSX SPU blocks. `loopStart_` is a
  // SAMPLE index (it comes from the decoded blocks), so the conversion is explicit rather than implied -- and
  // it is the one place a driver's unit is turned into a number a person edits.
  setLoopStartBlock(loopStart_ >= 0
                        ? loopStart_ / static_cast<int>(akseq::chip::spu::kSamplesPerBlock)
                        : 0,
                    loopRepeats_);

  // ONE sentence with its numbers as placeholders, not a composed line. The loop range and the sample
  // count belong to the same statement, so a translator has to be able to reorder them as a unit
  // (docs/07 §7.3) — which assembling it from `%1..%4` fragments would prevent.
  //
  // The repeat suffix is the `repeat` key wrapped in its own punctuation, so the WORD is translatable
  // while the fact that it is parenthesised stays a layout decision rather than a translation one.
  const std::string repeatSuffix =
      loopRepeats_ ? QStringLiteral(" (%1)")
                         .arg(QString::fromStdString(akseq::loc::tr("sample.repeat")))
                         .toStdString()
                   : std::string();
  title_->setText(QString::fromStdString(akseq::loc::tr(
      "sample.title.info",
      {{"id", std::to_string(articulationId_)},
       {"count", std::to_string(samples_.size())},
       {"start", std::to_string(loopStart_)},
       {"end", std::to_string(loopEnd_)},
       {"repeat", repeatSuffix}})));

  // THE METADATA, UNDER THE WAVEFORM (the user's own request: "Please also put the sample meta data under
  // it"). It used to be a "Sample Details" block in the INSTRUMENT pane, which docs/19 item 5 removed for
  // duplicating this tab — this IS the tab it duplicated, so this is where it belongs: the numbers sit
  // directly under the picture they describe.
  //
  // The three MARKER keys (`instrument.marker.start` / `.loopstart` / `.loopend`) label the three vertical
  // markers the waveform draws, so the legend under the picture and the lines on it are the same three words.
  // Every address comes from `addressOfIndex`, the same derivation the markers use, so the line under the
  // picture and the label on it cannot point at two different bytes.
  metadataHardware_ =
      QStringLiteral("%1 0x%2   %3 0x%4   %5 0x%6\n%7 %8   %9 %10 cents")
          .arg(QString::fromStdString(akseq::loc::tr("instrument.marker.start")))
          .arg(addressOfIndex(0), 0, 16)
          .arg(QString::fromStdString(akseq::loc::tr("instrument.marker.loopstart")))
          .arg(addressOfIndex(loopStart_), 0, 16)
          .arg(QString::fromStdString(akseq::loc::tr("instrument.marker.loopend")))
          .arg(addressOfIndex(loopEnd_), 0, 16)
          .arg(QString::fromStdString(akseq::loc::tr("instrument.unity")))
          .arg(art.unityKey)
          .arg(QString::fromStdString(akseq::loc::tr("instrument.finetune")))
          .arg(art.fineTuneCents);
  updateMetadata();

  // PWM Pulse UI visibility & sync: show when this bank has pwmPulse and selected sample is the PWM row
  if (pwmBox_ != nullptr) {
    const bool isPwm = bank_ != nullptr && bank_->pwmPulse.has_value() &&
                       bank_->pwmPulse->startAddress == art.spuStart;
    pwmBox_->setVisible(isPwm);
    if (isPwm && bank_->pwmPulse.has_value()) {
      pwmSyncing_ = true;
      const auto& pulse = *bank_->pwmPulse;
      if (pwmDutyMinSpin_ != nullptr) pwmDutyMinSpin_->setValue(static_cast<int>(std::round(pulse.dutyMin * 100.0)));
      if (pwmDutyMaxSpin_ != nullptr) pwmDutyMaxSpin_->setValue(static_cast<int>(std::round(pulse.dutyMax * 100.0)));
      if (pwmLfoSpin_ != nullptr) pwmLfoSpin_->setValue(static_cast<int>(std::round(pulse.lfoHz * 10.0)));
      if (pwmUpdateSpin_ != nullptr) pwmUpdateSpin_->setValue(static_cast<int>(std::round(pulse.updateHz)));
      pwmSyncing_ = false;
    }
  }
}

void SampleWave::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  // The plot is the WIDGET'S OWN rect. No arithmetic about where the title or the list ended: the layout
  // already decided that, which is why this is a child widget rather than a region of the pane's paint.
  const QRect plot = rect().adjusted(2, 2, -2, -2);
  if (plot.height() < 20 || plot.width() < 20) return;

  QPainter p(this);
  p.fillRect(rect(), theme_.windowBg);

  const std::vector<std::int16_t>* samples = samples_;
  if (samples == nullptr || samples->empty()) {
    // The catalog's own sentence for the empty waveform well (`instrument.nosample`), which is exactly
    // where the Win32 shell drew it (app/main.cpp:4706). The reason there is nothing to draw is carried by
    // the pane's `emptyReason`, not repeated here.
    p.setPen(theme_.textFaint);
    p.drawText(plot, Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("instrument.nosample")));
    p.setPen(theme_.border);
    p.drawRect(plot.adjusted(0, 0, -1, -1));
    return;
  }

  // The loop boundary lines.
  const int n = static_cast<int>(samples->size());
  if (loopStart_ >= 0 && loopEnd_ > loopStart_ && n > 0) {
    const int x0 = plot.left() + loopStart_ * plot.width() / n;
    const int x1 = plot.left() + loopEnd_ * plot.width() / n;
    p.setPen(QPen(theme_.accent, 1, Qt::DashLine));
    p.drawLine(x0, plot.top(), x0, plot.bottom());
    p.drawLine(x1, plot.top(), x1, plot.bottom());
  }

  const int mid = plot.center().y();
  const double half = std::max(1.0, (plot.height() - 8) / 2.0);
  const std::size_t count = samples->size();
  const int columns = plot.width();

  // Baseline
  p.setPen(theme_.rowLine);
  p.drawLine(plot.left(), mid, plot.right(), mid);

  // Line waveform: a single clean, continuous line waveform connecting the peak sample of each column
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setPen(QPen(theme_.accentHover, 1.5));
  QPainterPath wavePath;
  bool started = false;

  for (int x = 0; x < columns; ++x) {
    const std::size_t from = static_cast<std::size_t>(x) * count / static_cast<std::size_t>(columns);
    std::size_t to = static_cast<std::size_t>(x + 1) * count / static_cast<std::size_t>(columns);
    if (to <= from) to = from + 1;
    if (to > count) to = count;

    std::int16_t peak = 0;
    for (std::size_t i = from; i < to; ++i) {
      const std::int16_t val = (*samples)[i];
      if (std::abs(val) > std::abs(peak)) {
        peak = val;
      }
    }

    const qreal px = plot.left() + x;
    const qreal py = mid - (static_cast<qreal>(peak) / 32768.0 * half);

    if (!started) {
      wavePath.moveTo(px, py);
      started = true;
    } else {
      wavePath.lineTo(px, py);
    }
  }

  p.drawPath(wavePath);

  // THE LOOP START VALUES, ON THE PICTURE (the user: "The waveform view should be showing any sample loop
  // start values"). Three labels in the catalog's own marker words, each at the line it names, each with the
  // ADDRESS and the sample index — an address is what the file holds and an index is what the picture shows, so
  // both are printed rather than making the reader convert between them.
  //
  // ⚠ THE ADDRESS IS THE ONE THE PANE COMPUTED FOR THAT INDEX (`addressOfIndex`), not a neighbouring field: the
  // first version paired the decoded loop START index with the record's loop ADDRESS, so the marker read
  // "0x1030 #0" — an address 0x20 bytes past the point it was labelling. A marker's two numbers must describe
  // the same place.
  const auto marker = [&](const char* key, int sampleIndex, std::uint32_t address, const QColor& ink) {
    if (sampleIndex < 0 || n <= 0) return;
    const int x = plot.left() + sampleIndex * plot.width() / n;
    p.setPen(ink);
    p.drawLine(x, plot.top(), x, plot.bottom());
    const QString text = QStringLiteral("%1 0x%2  #%3")
                             .arg(QString::fromStdString(akseq::loc::tr(key)))
                             .arg(address, 0, 16)
                             .arg(sampleIndex);
    const QRect box(x + 3, plot.top() + 2, 150, 11);
    const QRect clamped = box.right() <= plot.right() ? box : QRect(x - 153, plot.top() + 2, 150, 11);
    p.drawText(clamped, Qt::AlignLeft | Qt::AlignVCenter, text);
  };
  marker("instrument.marker.start", 0, startAddress_, theme_.textFaint);
  marker("instrument.marker.loopstart", loopStart_, loopStartAddress_, theme_.accentHover);
  if (loopEnd_ > loopStart_) {
    marker("instrument.marker.loopend", loopEnd_, loopEndAddress_, theme_.textFaint);
  }

  p.setPen(theme_.border);
  p.drawRect(plot.adjusted(0, 0, -1, -1));
}

}  // namespace akseq::ui
