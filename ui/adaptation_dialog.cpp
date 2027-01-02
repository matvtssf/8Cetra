#include "adaptation_dialog.h"

#include "akseq/config/driver.h"
#include "akseq/loc/loc.h"
#include "dialog_chrome.h"
#include "driver_picker.h"
#include "transport_button.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#include <QWindow>

#include <algorithm>
#include <array>
#include <initializer_list>
#include <utility>

namespace akseq::ui {

namespace {

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

[[nodiscard]] QString locText(const char* key,
                              std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

[[nodiscard]] QString formatBytesK(std::uint64_t bytes) {
  if (bytes < 1024u) return QStringLiteral("%1 B").arg(bytes);
  return QStringLiteral("%1 KiB").arg((bytes + 512u) / 1024u);
}

constexpr std::array<std::uint32_t, 6> kRateStepsHz{
    32000u, 24000u, 18000u, 14000u, 11025u, 8000u,
};

void setComboByIntData(QComboBox* combo, int value) {
  if (combo == nullptr) return;
  for (int i = 0; i < combo->count(); ++i) {
    if (combo->itemData(i).toInt() == value) {
      combo->setCurrentIndex(i);
      return;
    }
  }
}

void setComboByRate(QComboBox* combo, std::uint32_t rateHz) {
  if (combo == nullptr) return;
  for (int i = 0; i < combo->count(); ++i) {
    if (combo->itemData(i).toUInt() == rateHz) {
      combo->setCurrentIndex(i);
      return;
    }
  }
}

}  // namespace

class RamBudgetMeterWidget final : public QWidget {
 public:
  explicit RamBudgetMeterWidget(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setFixedHeight(16);
    setMinimumWidth(260);
  }

  void setValues(std::uint64_t usedBytes, std::uint64_t limitBytes) {
    usedBytes_ = usedBytes;
    limitBytes_ = limitBytes;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF bounds = rect().adjusted(0.5, 0.5, -0.5, -0.5);
    p.setBrush(theme_.panelBg);
    p.setPen(QPen(theme_.border, 1.0));
    p.drawRoundedRect(bounds, 4.0, 4.0);

    if (limitBytes_ == 0) {
      return;
    }

    const double ratio = std::clamp(
        static_cast<double>(usedBytes_) / static_cast<double>(limitBytes_), 0.0, 1.0);
    if (ratio > 0.0) {
      QColor fillColor = theme_.accent;
      if (usedBytes_ > limitBytes_) {
        fillColor = theme_.danger;
      } else if (usedBytes_ >= (limitBytes_ * 88u) / 100u) {
        fillColor = theme_.caution;
      }
      const QRectF inner = bounds.adjusted(1.5, 1.5, -1.5, -1.5);
      const QRectF fillRect(inner.left(), inner.top(),
                            std::max(4.0, inner.width() * ratio), inner.height());
      p.setBrush(fillColor);
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(fillRect, 3.0, 3.0);
    }
  }

 private:
  Theme theme_;
  std::uint64_t usedBytes_ = 0;
  std::uint64_t limitBytes_ = 0;
};

AdaptationDialog::AdaptationDialog(const Theme& theme,
                                   akseq::hub::HubScore sourceScore,
                                   const akseq::play::AkaoBank* sourceBank,
                                   std::string targetDriverId,
                                   const akseq::hub::AdaptationOptions& initialOptions,
                                   bool autoApplyOnOpen,
                                   QWidget* parent)
    : QDialog(parent),
      theme_(theme),
      sourceScore_(std::move(sourceScore)),
      sourceBank_(sourceBank),
      targetDriverId_(std::move(targetDriverId)),
      options_(initialOptions) {
  analysis_ = akseq::hub::analyzeAdaptation(sourceScore_, sourceBank_, targetDriverId_);
  if (autoApplyOnOpen) {
    options_ = akseq::hub::recommendedAdaptationOptions(analysis_);
  }
  if (options_.trackPriorities.size() != analysis_.tracks.size()) {
    options_.trackPriorities.assign(analysis_.tracks.size(), akseq::hub::TrackPriority::Auto);
  }
  options_.samples.buildOptimizedBank = false;

  setWindowTitle(locText("adaptation.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(780, 620);
  resize(840, 660);
  setStyleSheet(theme_.dialogStyleSheet());

  buildUi();
  populateTrackTable();
  populateSampleTable();
  syncControlsFromOptions();
  recomputePreview();
}

void AdaptationDialog::setInitialTab(int index) {
  if (tabs_ != nullptr && index >= 0 && index < tabs_->count()) {
    tabs_->setCurrentIndex(index);
  }
}

void AdaptationDialog::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(16, 16, 16, 16);
  root->setSpacing(10);

  // Header strip
  auto* headerFrame = new QFrame(this);
  headerFrame->setObjectName(QStringLiteral("dialogHeaderStrip"));
  auto* headerLayout = new QVBoxLayout(headerFrame);
  headerLayout->setContentsMargins(4, 2, 4, 4);
  headerLayout->setSpacing(2);

  auto* titleRow = new QHBoxLayout();
  titleRow->setContentsMargins(0, 0, 0, 0);
  auto* titleLabel = new QLabel(locText("adaptation.title"), headerFrame);
  titleLabel->setObjectName(QStringLiteral("openCardTitle"));
  titleLabel->setFont(theme_.uiFont(3, true));
  titleRow->addWidget(titleLabel);
  titleRow->addStretch(1);
  titleRow->addWidget(makeModalCloseButton(this));
  headerLayout->addLayout(titleRow);

  QString targetDisplay = QString::fromStdString(targetDriverId_);
  if (const auto* drv = akseq::config::driverById(targetDriverId_)) {
    targetDisplay = QString::fromStdString(akseq::loc::tr(std::string(drv->title)));
  }
  subtitleLabel_ = new QLabel(
      locText("adaptation.subtitle", {{"target", targetDisplay.toStdString()}}), headerFrame);
  subtitleLabel_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
  headerLayout->addWidget(subtitleLabel_);
  root->addWidget(headerFrame);

  // Summary Card + RAM Meter
  auto* summaryCard = new QFrame(this);
  summaryCard->setObjectName(QStringLiteral("dialogCard"));
  auto* summaryLayout = new QGridLayout(summaryCard);
  summaryLayout->setContentsMargins(14, 10, 14, 10);
  summaryLayout->setHorizontalSpacing(18);
  summaryLayout->setVerticalSpacing(6);

  summaryTracksLabel_ = new QLabel(summaryCard);
  summaryVoicesLabel_ = new QLabel(summaryCard);
  summaryNotesLabel_ = new QLabel(summaryCard);
  summaryRamLabel_ = new QLabel(summaryCard);
  ramMeter_ = new RamBudgetMeterWidget(theme_, summaryCard);

  summaryLayout->addWidget(summaryTracksLabel_, 0, 0);
  summaryLayout->addWidget(summaryVoicesLabel_, 0, 1);
  summaryLayout->addWidget(summaryNotesLabel_, 1, 0);
  summaryLayout->addWidget(summaryRamLabel_, 1, 1);
  summaryLayout->addWidget(ramMeter_, 2, 0, 1, 2);
  root->addWidget(summaryCard);

  // Tabs
  tabs_ = new QTabWidget(this);

  // ---- Tab 0: Chords & Channels ----
  auto* chordsPage = new QWidget(tabs_);
  auto* chordsLayout = new QVBoxLayout(chordsPage);
  chordsLayout->setContentsMargins(10, 10, 10, 10);
  chordsLayout->setSpacing(10);

  auto* policyForm = new QGridLayout();
  policyForm->setHorizontalSpacing(14);
  policyForm->setVerticalSpacing(8);

  chordPolicyCombo_ = new QComboBox(chordsPage);
  chordPolicyCombo_->addItem(locText("adaptation.chord.voiceLead"),
                             static_cast<int>(akseq::hub::ChordPolicy::SplitVoiceLeading));
  chordPolicyCombo_->addItem(locText("adaptation.chord.perTrack"),
                             static_cast<int>(akseq::hub::ChordPolicy::SplitPerTrack));
  chordPolicyCombo_->addItem(locText("adaptation.chord.keepHighest"),
                             static_cast<int>(akseq::hub::ChordPolicy::KeepHighest));
  chordPolicyCombo_->addItem(locText("adaptation.chord.keepLowest"),
                             static_cast<int>(akseq::hub::ChordPolicy::KeepLowest));
  chordPolicyCombo_->addItem(locText("adaptation.chord.arpeggiate"),
                             static_cast<int>(akseq::hub::ChordPolicy::Arpeggiate));

  overflowPolicyCombo_ = new QComboBox(chordsPage);
  overflowPolicyCombo_->addItem(locText("adaptation.overflow.consolidate"),
                                static_cast<int>(akseq::hub::OverflowPolicy::ConsolidateFreeGaps));
  overflowPolicyCombo_->addItem(locText("adaptation.overflow.stealQuietest"),
                                static_cast<int>(akseq::hub::OverflowPolicy::StealQuietest));
  overflowPolicyCombo_->addItem(locText("adaptation.overflow.truncate"),
                                static_cast<int>(akseq::hub::OverflowPolicy::TruncateExtraTracks));

  arpStepSpin_ = new QSpinBox(chordsPage);
  arpStepSpin_->setRange(1, 48);
  arpStepSpin_->setFixedWidth(90);

  bakeMultisampleCheck_ = new QCheckBox(locText("adaptation.bakeMultisample"), chordsPage);
  insertProgChangesCheck_ = new QCheckBox(locText("adaptation.overflow.consolidate"), chordsPage);
  insertProgChangesCheck_->setVisible(false);

  policyForm->addWidget(new QLabel(locText("adaptation.chordPolicy"), chordsPage), 0, 0);
  policyForm->addWidget(chordPolicyCombo_, 0, 1);
  policyForm->addWidget(new QLabel(locText("adaptation.arpStep"), chordsPage), 0, 2);
  policyForm->addWidget(arpStepSpin_, 0, 3);
  policyForm->addWidget(new QLabel(locText("adaptation.overflowPolicy"), chordsPage), 1, 0);
  policyForm->addWidget(overflowPolicyCombo_, 1, 1);
  policyForm->addWidget(bakeMultisampleCheck_, 1, 2, 1, 2);
  policyForm->setColumnStretch(1, 1);
  chordsLayout->addLayout(policyForm);

  trackTable_ = new QTableWidget(chordsPage);
  trackTable_->setColumnCount(5);
  trackTable_->setHorizontalHeaderLabels({
      locText("adaptation.col.track"),
      locText("adaptation.col.instrument"),
      locText("adaptation.col.notes"),
      locText("adaptation.col.peak"),
      locText("adaptation.col.action"),
  });
  trackTable_->verticalHeader()->setVisible(false);
  trackTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  trackTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  trackTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  trackTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
  trackTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  trackTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  trackTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
  chordsLayout->addWidget(trackTable_, 1);
  tabs_->addTab(chordsPage, locText("adaptation.tab.chords"));

  // ---- Tab 1: Samples & RAM ----
  auto* samplesPage = new QWidget(tabs_);
  auto* samplesLayout = new QVBoxLayout(samplesPage);
  samplesLayout->setContentsMargins(10, 10, 10, 10);
  samplesLayout->setSpacing(10);

  auto* sampleGrid = new QGridLayout();
  sampleGrid->setHorizontalSpacing(14);
  sampleGrid->setVerticalSpacing(8);

  autoFitRamCheck_ = new QCheckBox(locText("adaptation.samples.autoFit"), samplesPage);
  stripUnusedCheck_ = new QCheckBox(locText("adaptation.samples.stripUnused"), samplesPage);
  trimLoopsCheck_ = new QCheckBox(locText("adaptation.samples.trimLoops"), samplesPage);
  foldStereoCheck_ = new QCheckBox(locText("adaptation.samples.foldStereo"), samplesPage);

  globalMaxRateCombo_ = new QComboBox(samplesPage);
  globalMaxRateCombo_->addItem(locText("adaptation.samples.rateOriginal"), 0u);
  for (const std::uint32_t r : kRateStepsHz) {
    globalMaxRateCombo_->addItem(QStringLiteral("%1 Hz").arg(r), r);
  }

  maxPreLoopSpin_ = new QSpinBox(samplesPage);
  maxPreLoopSpin_->setRange(0, 5000);
  maxPreLoopSpin_->setSingleStep(50);
  maxPreLoopSpin_->setSuffix(locText("adaptation.samples.msSuffix"));
  maxPreLoopSpin_->setMinimumWidth(140);

  sampleGrid->addWidget(autoFitRamCheck_, 0, 0, 1, 2);
  sampleGrid->addWidget(stripUnusedCheck_, 0, 2, 1, 2);
  sampleGrid->addWidget(trimLoopsCheck_, 1, 0, 1, 2);
  sampleGrid->addWidget(foldStereoCheck_, 1, 2, 1, 2);
  sampleGrid->addWidget(new QLabel(locText("adaptation.samples.globalRate"), samplesPage), 2, 0);
  sampleGrid->addWidget(globalMaxRateCombo_, 2, 1);
  sampleGrid->addWidget(new QLabel(locText("adaptation.samples.maxPreLoop"), samplesPage), 2, 2);
  sampleGrid->addWidget(maxPreLoopSpin_, 2, 3);
  sampleGrid->setColumnStretch(1, 1);
  sampleGrid->setColumnStretch(3, 1);
  samplesLayout->addLayout(sampleGrid);

  sampleTable_ = new QTableWidget(samplesPage);
  sampleTable_->setColumnCount(8);
  sampleTable_->setHorizontalHeaderLabels({
      locText("adaptation.samples.colName"),
      locText("adaptation.samples.colUsed"),
      locText("adaptation.samples.colLoop"),
      locText("adaptation.samples.colOrigRate"),
      locText("adaptation.samples.colTargetRate"),
      locText("adaptation.samples.colOrigBytes"),
      locText("adaptation.samples.colEstBytes"),
      locText("adaptation.samples.colAudition"),
  });
  sampleTable_->verticalHeader()->setVisible(false);
  sampleTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  sampleTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  sampleTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
  for (int col = 1; col < 8; ++col) {
    sampleTable_->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
  }
  samplesLayout->addWidget(sampleTable_, 1);
  tabs_->addTab(samplesPage, locText("adaptation.tab.samples"));

  // ---- Tab 2: Driver Capabilities & Report ----
  auto* reportPage = new QWidget(tabs_);
  auto* reportLayout = new QVBoxLayout(reportPage);
  reportLayout->setContentsMargins(10, 10, 10, 10);
  reportLayout->setSpacing(10);

  auto* capCard = new QFrame(reportPage);
  capCard->setObjectName(QStringLiteral("dialogCard"));
  auto* capForm = new QFormLayout(capCard);
  capForm->setContentsMargins(12, 10, 12, 10);
  capForm->setVerticalSpacing(6);

  const auto& lim = analysis_.limits;
  const QString tracksVoicesText = QStringLiteral("%1 / %2")
                                       .arg(lim.maxTracks > 0 ? QString::number(lim.maxTracks)
                                                              : locText("adaptation.summary.unlimited"))
                                       .arg(lim.maxVoices > 0 ? QString::number(lim.maxVoices)
                                                              : locText("adaptation.summary.unlimited"));
  const QString ramCapText =
      lim.totalSampleRamBytes > 0
          ? QStringLiteral("%1 (%2 usable, %3, %4-sample block)")
                .arg(formatBytesK(lim.totalSampleRamBytes))
                .arg(formatBytesK(lim.usableSampleRamBytes))
                .arg(QString::fromStdString(lim.sampleEncoding))
                .arg(lim.loopBlockSamples)
          : locText("adaptation.summary.unlimited");

  capForm->addRow(locText("adaptation.cap.driver"), new QLabel(targetDisplay, capCard));
  capForm->addRow(locText("adaptation.cap.tracksVoices"), new QLabel(tracksVoicesText, capCard));
  capForm->addRow(locText("adaptation.cap.mono"),
                  new QLabel(lim.monophonicTracks ? locText("adaptation.cap.monoSingle")
                                                  : locText("adaptation.cap.monoPoly"),
                             capCard));
  capForm->addRow(locText("adaptation.cap.multisample"),
                  new QLabel(lim.supportsMultisample ? locText("adaptation.samples.yes")
                                                     : locText("adaptation.samples.no"),
                             capCard));
  capForm->addRow(locText("adaptation.cap.ram"), new QLabel(ramCapText, capCard));
  auto* notesCapLabel = new QLabel(driverCapabilitySummary(targetDriverId_), capCard);
  notesCapLabel->setObjectName(QStringLiteral("dialogNote"));
  notesCapLabel->setWordWrap(true);
  capForm->addRow(locText("adaptation.cap.notes"), notesCapLabel);
  reportLayout->addWidget(capCard);

  reportLayout->addWidget(new QLabel(locText("adaptation.reportHeading"), reportPage));
  reportView_ = new QPlainTextEdit(reportPage);
  reportView_->setReadOnly(true);
  reportView_->setFont(Theme::monoFont());
  reportLayout->addWidget(reportView_, 1);
  tabs_->addTab(reportPage, locText("adaptation.tab.report"));

  root->addWidget(tabs_, 1);

  // Footer
  auto* footerRow = new QHBoxLayout();
  footerRow->setContentsMargins(0, 4, 0, 0);
  autoFitButton_ = new QPushButton(locText("adaptation.autoFit"), this);
  previewRefreshTimer_ = new QTimer(this);
  previewRefreshTimer_->setSingleShot(true);
  connect(previewRefreshTimer_, &QTimer::timeout, this, [this]() {
    if (songPreviewPlaying_ && previewSongCallback_) {
      readOptionsFromControls();
      previewSongCallback_(options_);
    }
  });

  previewSongBtn_ = makeModalPlayButton(theme_, locText("modal.previewSong"),
                                        locText("modal.previewSong.desc"), this);
  previewSongBtn_->setVisible(previewSongCallback_ != nullptr);
  auto* cancelButton = new QPushButton(locText("adaptation.cancel"), this);
  applyButton_ = new QPushButton(locText("adaptation.apply"), this);
  applyButton_->setObjectName(QStringLiteral("primaryButton"));
  applyButton_->setDefault(true);

  footerRow->addWidget(autoFitButton_);
  footerRow->addWidget(previewSongBtn_);
  footerRow->addStretch(1);
  footerRow->addWidget(cancelButton);
  footerRow->addWidget(applyButton_);
  root->addLayout(footerRow);

  // Signals
  auto onPolicyChanged = [this]() {
    if (syncLock_) return;
    readOptionsFromControls();
    recomputePreview();
  };
  connect(chordPolicyCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          onPolicyChanged);
  connect(overflowPolicyCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          onPolicyChanged);
  connect(arpStepSpin_, qOverload<int>(&QSpinBox::valueChanged), this, onPolicyChanged);
  connect(bakeMultisampleCheck_, &QCheckBox::toggled, this, onPolicyChanged);
  connect(autoFitRamCheck_, &QCheckBox::toggled, this, onPolicyChanged);
  connect(stripUnusedCheck_, &QCheckBox::toggled, this, onPolicyChanged);
  connect(trimLoopsCheck_, &QCheckBox::toggled, this, onPolicyChanged);
  connect(foldStereoCheck_, &QCheckBox::toggled, this, onPolicyChanged);
  connect(globalMaxRateCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          onPolicyChanged);
  connect(maxPreLoopSpin_, qOverload<int>(&QSpinBox::valueChanged), this, onPolicyChanged);

  connect(autoFitButton_, &QPushButton::clicked, this, &AdaptationDialog::applyRecommendedPreset);
  connect(previewSongBtn_, &QToolButton::clicked, this, &AdaptationDialog::toggleSongPreview);
  connect(cancelButton, &QPushButton::clicked, this, [this]() {
    stopSongPreview();
    reject();
  });
  connect(applyButton_, &QPushButton::clicked, this, &AdaptationDialog::onAcceptClicked);
}

void AdaptationDialog::populateTrackTable() {
  trackActionCombos_.clear();
  trackTable_->setRowCount(static_cast<int>(analysis_.tracks.size()));
  for (int row = 0; row < static_cast<int>(analysis_.tracks.size()); ++row) {
    const auto& ts = analysis_.tracks[static_cast<std::size_t>(row)];
    auto makeItem = [](const QString& txt, Qt::Alignment align) {
      auto* item = new QTableWidgetItem(txt);
      item->setFlags(item->flags() & ~Qt::ItemIsEditable);
      item->setTextAlignment(align);
      return item;
    };
    trackTable_->setItem(row, 0, makeItem(QString::fromStdString(ts.name), Qt::AlignLeft | Qt::AlignVCenter));
    trackTable_->setItem(
        row, 1,
        makeItem(ts.primaryProgram >= 0 ? QString::number(ts.primaryProgram) : QStringLiteral("-"),
                 Qt::AlignCenter));
    trackTable_->setItem(row, 2, makeItem(QString::number(ts.noteCount), Qt::AlignRight | Qt::AlignVCenter));
    trackTable_->setItem(row, 3, makeItem(QString::number(ts.peakPolyphony), Qt::AlignRight | Qt::AlignVCenter));

    auto* combo = new QComboBox(trackTable_);
    combo->addItem(locText("adaptation.action.auto"), static_cast<int>(akseq::hub::TrackPriority::Auto));
    combo->addItem(locText("adaptation.action.pin"), static_cast<int>(akseq::hub::TrackPriority::Pin));
    combo->addItem(locText("adaptation.action.merge"), static_cast<int>(akseq::hub::TrackPriority::Merge));
    combo->addItem(locText("adaptation.action.drop"), static_cast<int>(akseq::hub::TrackPriority::Drop));
    connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
      if (syncLock_) return;
      readOptionsFromControls();
      recomputePreview();
    });
    trackTable_->setCellWidget(row, 4, combo);
    trackTable_->setRowHeight(row, 28);
    trackActionCombos_.push_back(combo);
  }
}

void AdaptationDialog::populateSampleTable() {
  sampleRateCombos_.clear();
  sampleTable_->setRowCount(static_cast<int>(analysis_.samples.size()));
  for (int row = 0; row < static_cast<int>(analysis_.samples.size()); ++row) {
    const auto& smp = analysis_.samples[static_cast<std::size_t>(row)];
    auto makeItem = [](const QString& txt, Qt::Alignment align) {
      auto* item = new QTableWidgetItem(txt);
      item->setFlags(item->flags() & ~Qt::ItemIsEditable);
      item->setTextAlignment(align);
      return item;
    };
    QString displayName = QString::fromStdString(smp.name);
    if (smp.stereoPairCandidate) {
      displayName += QLatin1Char(' ') + locText("adaptation.samples.stereoBadge");
    }

    sampleTable_->setItem(row, 0, makeItem(displayName, Qt::AlignLeft | Qt::AlignVCenter));
    sampleTable_->setItem(
        row, 1,
        makeItem(smp.usedByScore ? locText("adaptation.samples.yes")
                                 : locText("adaptation.samples.no"),
                 Qt::AlignCenter));
    sampleTable_->setItem(
        row, 2,
        makeItem(smp.looped ? locText("adaptation.samples.yes") : locText("adaptation.samples.no"),
                 Qt::AlignCenter));
    sampleTable_->setItem(row, 3,
                          makeItem(QStringLiteral("%1 Hz").arg(smp.sourceRateHz),
                                   Qt::AlignRight | Qt::AlignVCenter));

    auto* rateCombo = new QComboBox(sampleTable_);
    rateCombo->addItem(locText("adaptation.action.auto"), 0u);
    for (const std::uint32_t r : kRateStepsHz) {
      rateCombo->addItem(QStringLiteral("%1 Hz").arg(r), r);
    }
    connect(rateCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
      if (syncLock_) return;
      readOptionsFromControls();
      recomputePreview();
    });
    sampleTable_->setCellWidget(row, 4, rateCombo);
    sampleRateCombos_.push_back(rateCombo);

    sampleTable_->setItem(
        row, 5, makeItem(formatBytesK(smp.sourceBytes), Qt::AlignRight | Qt::AlignVCenter));
    sampleTable_->setItem(
        row, 6, makeItem(formatBytesK(smp.estimatedTargetBytes), Qt::AlignRight | Qt::AlignVCenter));

    auto* playCell = new QWidget(sampleTable_);
    playCell->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* playLayout = new QHBoxLayout(playCell);
    playLayout->setContentsMargins(0, 0, 0, 0);
    playLayout->setAlignment(Qt::AlignCenter);
    auto* playBtn =
        makeModalPlayButton(theme_, QString(), locText("adaptation.samples.auditionBtn"), playCell, 24);
    playBtn->setEnabled(sourceBank_ != nullptr && smp.sourceBytes > 0);
    connect(playBtn, &QToolButton::clicked, this, [this, idx = smp.articulationIndex]() {
      if (auditionCallback_) {
        stopSongPreview();
        readOptionsFromControls();
        auto auditionOpts = options_.samples;
        auditionOpts.enabled = true;
        auditionCallback_(idx, auditionOpts);
      }
    });
    playLayout->addWidget(playBtn);
    sampleTable_->setCellWidget(row, 7, playCell);
    sampleTable_->setRowHeight(row, 28);
  }
}

void AdaptationDialog::syncControlsFromOptions() {
  syncLock_ = true;
  setComboByIntData(chordPolicyCombo_, static_cast<int>(options_.chordPolicy));
  setComboByIntData(overflowPolicyCombo_, static_cast<int>(options_.overflowPolicy));
  arpStepSpin_->setValue(options_.arpStepTicks);
  arpStepSpin_->setEnabled(options_.chordPolicy == akseq::hub::ChordPolicy::Arpeggiate);
  bakeMultisampleCheck_->setChecked(options_.bakeMultisamples);
  bakeMultisampleCheck_->setEnabled(!analysis_.limits.supportsMultisample);

  for (std::size_t i = 0; i < trackActionCombos_.size(); ++i) {
    const auto prio = i < options_.trackPriorities.size() ? options_.trackPriorities[i]
                                                          : akseq::hub::TrackPriority::Auto;
    setComboByIntData(trackActionCombos_[i], static_cast<int>(prio));
  }

  autoFitRamCheck_->setChecked(options_.samples.autoFitTargetRam);
  stripUnusedCheck_->setChecked(options_.samples.stripUnusedSamples);
  trimLoopsCheck_->setChecked(options_.samples.trimLoopsForRam);
  foldStereoCheck_->setChecked(options_.samples.foldStereoPairs);
  setComboByRate(globalMaxRateCombo_, options_.samples.globalMaxSampleRateHz);
  maxPreLoopSpin_->setValue(static_cast<int>(options_.samples.maxPreLoopMs));

  for (std::size_t i = 0; i < sampleRateCombos_.size(); ++i) {
    const auto it = options_.samples.perSampleMaxRateHz.find(i);
    const std::uint32_t rate = (it != options_.samples.perSampleMaxRateHz.end()) ? it->second : 0u;
    setComboByRate(sampleRateCombos_[i], rate);
  }
  syncLock_ = false;
}

void AdaptationDialog::readOptionsFromControls() {
  options_.chordPolicy = static_cast<akseq::hub::ChordPolicy>(chordPolicyCombo_->currentData().toInt());
  options_.overflowPolicy =
      static_cast<akseq::hub::OverflowPolicy>(overflowPolicyCombo_->currentData().toInt());
  options_.arpStepTicks = arpStepSpin_->value();
  arpStepSpin_->setEnabled(options_.chordPolicy == akseq::hub::ChordPolicy::Arpeggiate);
  options_.bakeMultisamples = bakeMultisampleCheck_->isChecked();

  options_.trackPriorities.resize(trackActionCombos_.size());
  for (std::size_t i = 0; i < trackActionCombos_.size(); ++i) {
    options_.trackPriorities[i] =
        static_cast<akseq::hub::TrackPriority>(trackActionCombos_[i]->currentData().toInt());
  }

  options_.samples.autoFitTargetRam = autoFitRamCheck_->isChecked();
  options_.samples.stripUnusedSamples = stripUnusedCheck_->isChecked();
  options_.samples.trimLoopsForRam = trimLoopsCheck_->isChecked();
  options_.samples.foldStereoPairs = foldStereoCheck_->isChecked();
  options_.samples.globalMaxSampleRateHz = globalMaxRateCombo_->currentData().toUInt();
  options_.samples.maxPreLoopMs = static_cast<std::uint32_t>(maxPreLoopSpin_->value());

  options_.samples.perSampleMaxRateHz.clear();
  for (std::size_t i = 0; i < sampleRateCombos_.size(); ++i) {
    const std::uint32_t r = sampleRateCombos_[i]->currentData().toUInt();
    if (r > 0u) options_.samples.perSampleMaxRateHz[i] = r;
  }

  options_.samples.enabled = options_.samples.autoFitTargetRam ||
                             options_.samples.trimLoopsForRam ||
                             options_.samples.foldStereoPairs ||
                             options_.samples.globalMaxSampleRateHz > 0u ||
                             options_.samples.maxPreLoopMs > 0u ||
                             !options_.samples.perSampleMaxRateHz.empty() ||
                             !options_.samples.excludedSamples.empty() ||
                             (analysis_.needsSampleOptimization && options_.samples.stripUnusedSamples);
  options_.samples.buildOptimizedBank = false;
}

void AdaptationDialog::recomputePreview() {
  result_ = akseq::hub::applyAdaptation(sourceScore_, sourceBank_, targetDriverId_, options_);

  const auto& lim = analysis_.limits;
  const QString limitTrackStr =
      lim.maxTracks > 0 ? QString::number(lim.maxTracks) : locText("adaptation.summary.unlimited");
  const QString limitVoiceStr =
      lim.maxVoices > 0 ? QString::number(lim.maxVoices) : locText("adaptation.summary.unlimited");

  summaryTracksLabel_->setText(locText("adaptation.summary.tracks",
                                       {{"before", std::to_string(analysis_.sourceTrackCount)},
                                        {"after", std::to_string(result_.outputTrackCount)},
                                        {"limit", limitTrackStr.toStdString()}}));
  summaryTracksLabel_->setStyleSheet(
      QStringLiteral("color: %1; font-weight: 600;")
          .arg((result_.fitsTrackLimit ? theme_.textPrimary : theme_.danger).name()));

  summaryVoicesLabel_->setText(locText("adaptation.summary.voices",
                                       {{"before", std::to_string(analysis_.sourcePeakPolyphony)},
                                        {"after", std::to_string(result_.outputPeakPolyphony)},
                                        {"limit", limitVoiceStr.toStdString()}}));
  summaryVoicesLabel_->setStyleSheet(
      QStringLiteral("color: %1; font-weight: 600;")
          .arg((result_.fitsVoiceLimit ? theme_.textPrimary : theme_.danger).name()));

  summaryNotesLabel_->setText(locText("adaptation.summary.notes",
                                      {{"kept", std::to_string(result_.keptNotes)},
                                       {"total", std::to_string(analysis_.totalSourceNotes)},
                                       {"dropped", std::to_string(result_.droppedNotes)}}));
  summaryNotesLabel_->setStyleSheet(
      QStringLiteral("color: %1;")
          .arg((result_.droppedNotes == 0 ? theme_.textPrimary : theme_.caution).name()));

  const QString unitStr = lim.ramUnit.empty() ? QStringLiteral("RAM")
                                              : QString::fromStdString(lim.ramUnit);
  const QString ramLimitStr = lim.usableSampleRamBytes > 0
                                  ? formatBytesK(lim.usableSampleRamBytes)
                                  : locText("adaptation.summary.unlimited");
  summaryRamLabel_->setText(
      locText("adaptation.summary.ram",
              {{"unit", unitStr.toStdString()},
               {"used", formatBytesK(result_.estimatedTargetSampleBytes).toStdString()},
               {"limit", ramLimitStr.toStdString()}}));
  summaryRamLabel_->setStyleSheet(
      QStringLiteral("color: %1; font-weight: 600;")
          .arg((result_.fitsRamLimit ? theme_.textPrimary : theme_.danger).name()));

  ramMeter_->setVisible(lim.usableSampleRamBytes > 0);
  ramMeter_->setValues(result_.estimatedTargetSampleBytes, lim.usableSampleRamBytes);

  // Refresh per-sample estimated sizes column dynamically.
  for (int row = 0; row < sampleTable_->rowCount(); ++row) {
    if (static_cast<std::size_t>(row) < result_.sampleSummaries.size()) {
      const auto& s = result_.sampleSummaries[static_cast<std::size_t>(row)];
      if (auto* item = sampleTable_->item(row, 6)) {
        item->setText(s.kept ? formatBytesK(s.estimatedTargetBytes) : QStringLiteral("0 B"));
      }
    }
  }

  // Update capabilities / report log.
  QString reportText;
  for (const std::string& w : analysis_.warnings) {
    reportText += QStringLiteral("! %1\n").arg(QString::fromStdString(w));
  }
  if (!analysis_.warnings.empty() && !result_.report.empty()) {
    reportText += QStringLiteral("\n");
  }
  for (const std::string& line : result_.report) {
    reportText += QStringLiteral("- %1\n").arg(QString::fromStdString(line));
  }
  reportView_->setPlainText(reportText);
  scheduleSongPreviewRefresh();
}

void AdaptationDialog::applyRecommendedPreset() {
  options_ = akseq::hub::recommendedAdaptationOptions(analysis_);
  if (analysis_.limits.usableSampleRamBytes > 0 && !options_.samples.enabled) {
    options_.samples.enabled = true;
    options_.samples.stripUnusedSamples = true;
    options_.samples.autoFitTargetRam = true;
  }
  syncControlsFromOptions();
  recomputePreview();
}

AdaptationDialog::~AdaptationDialog() {
  stopSongPreview();
}

void AdaptationDialog::setPreviewSongCallback(PreviewSongFn callback) {
  previewSongCallback_ = std::move(callback);
  if (previewSongBtn_ != nullptr) {
    previewSongBtn_->setVisible(previewSongCallback_ != nullptr);
  }
}

void AdaptationDialog::stopSongPreview() {
  if (previewRefreshTimer_ != nullptr) previewRefreshTimer_->stop();
  if (!songPreviewPlaying_) return;
  songPreviewPlaying_ = false;
  if (stopPreviewSongCallback_) stopPreviewSongCallback_();
  if (previewSongBtn_ != nullptr) {
    setModalSongPreviewButtonState(previewSongBtn_, theme_, false, locText("modal.previewSong"),
                                   locText("modal.stopPreview"));
  }
}

void AdaptationDialog::scheduleSongPreviewRefresh() {
  if (!songPreviewPlaying_ || !previewSongCallback_ || previewRefreshTimer_ == nullptr) return;
  previewRefreshTimer_->start(150);
}

void AdaptationDialog::toggleSongPreview() {
  if (songPreviewPlaying_) {
    stopSongPreview();
    return;
  }
  if (!previewSongCallback_) return;
  readOptionsFromControls();
  songPreviewPlaying_ = true;
  if (previewSongBtn_ != nullptr) {
    setModalSongPreviewButtonState(previewSongBtn_, theme_, true, locText("modal.previewSong"),
                                   locText("modal.stopPreview"));
  }
  previewSongCallback_(options_);
}

void AdaptationDialog::onAcceptClicked() {
  stopSongPreview();
  readOptionsFromControls();
  if (options_.samples.enabled && sourceBank_ != nullptr) {
    options_.samples.buildOptimizedBank = true;
    result_ = akseq::hub::applyAdaptation(sourceScore_, sourceBank_, targetDriverId_, options_);
  }
  accept();
}

void AdaptationDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 56.0) {
    if (auto* handle = windowHandle()) {
      handle->startSystemMove();
      event->accept();
      return;
    }
    dragging_ = true;
    dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

void AdaptationDialog::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_ && (event->buttons() & Qt::LeftButton)) {
    move(event->globalPosition().toPoint() - dragOffset_);
    event->accept();
    return;
  }
  QDialog::mouseMoveEvent(event);
}

void AdaptationDialog::mouseReleaseEvent(QMouseEvent* event) {
  dragging_ = false;
  QDialog::mouseReleaseEvent(event);
}

}  // namespace akseq::ui
