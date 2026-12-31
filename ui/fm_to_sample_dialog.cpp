#include "fm_to_sample_dialog.h"

#include "akseq/loc/loc.h"
#include "dialog_chrome.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace akseq::ui {

namespace {

using namespace akseq::codec::genesis;

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

[[nodiscard]] QString formatBytesShort(std::uint64_t bytes) {
  if (bytes < 1024u) return QStringLiteral("%1 B").arg(bytes);
  return QStringLiteral("%1 KiB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
}

[[nodiscard]] QString loopModeShortLabel(FmLoopMode mode) {
  switch (mode) {
    case FmLoopMode::TrimmedSingleCycle: return locText("fm2smp.mode.trimShort");
    case FmLoopMode::AttackPlusShortLoop: return locText("fm2smp.mode.attackShort");
    case FmLoopMode::PhaseCycleLoop: return locText("fm2smp.mode.phaseShort");
    case FmLoopMode::ShortLoopWithPhaseEnvelope: return locText("fm2smp.mode.phaseEnvShort");
    case FmLoopMode::OneShot: return locText("fm2smp.mode.oneShotShort");
  }
  return QStringLiteral("?");
}

struct ChordPresetEntry {
  const char* key;
  const char* intervals;
};

constexpr std::array<ChordPresetEntry, 13> kChordPresets{{
    {"fm2smp.chord.single", "0"},
    {"fm2smp.chord.octave", "0, 12"},
    {"fm2smp.chord.fifth", "0, 7"},
    {"fm2smp.chord.maj3", "0, 4"},
    {"fm2smp.chord.min3", "0, 3"},
    {"fm2smp.chord.p4", "0, 5"},
    {"fm2smp.chord.majTriad", "0, 4, 7"},
    {"fm2smp.chord.minTriad", "0, 3, 7"},
    {"fm2smp.chord.sus4", "0, 5, 7"},
    {"fm2smp.chord.maj7", "0, 4, 7, 11"},
    {"fm2smp.chord.min7", "0, 3, 7, 10"},
    {"fm2smp.chord.dom7", "0, 4, 7, 10"},
    {"fm2smp.chord.custom", ""},
}};

constexpr std::array<unsigned, 8> kBaseRates{
    44100u, 32000u, 24000u, 22050u, 16000u, 12000u, 11025u, 8000u,
};

constexpr std::array<int, 4> kOversampleOptions{1, 2, 4, 8};

std::vector<int> parseIntervals(const QString& text) {
  std::vector<int> out;
  const QStringList parts = text.split(',', Qt::SkipEmptyParts);
  for (const QString& part : parts) {
    bool ok = false;
    const int val = part.trimmed().toInt(&ok);
    if (ok && val >= -24 && val <= 36) {
      if (std::find(out.begin(), out.end(), val) == out.end()) {
        out.push_back(val);
      }
    }
  }
  if (out.empty()) out.push_back(0);
  if (out.size() > 6u) out.resize(6u);
  return out;
}

QString formatIntervals(const std::vector<int>& intervals) {
  if (intervals.empty()) return QStringLiteral("0");
  QStringList parts;
  for (int v : intervals) parts.push_back(QString::number(v));
  return parts.join(QStringLiteral(", "));
}

int findChordPresetIndex(const std::vector<int>& intervals) {
  const QString norm = formatIntervals(intervals);
  for (std::size_t i = 0; i + 1u < kChordPresets.size(); ++i) {
    if (norm == QLatin1String(kChordPresets[i].intervals)) return static_cast<int>(i);
  }
  if (intervals.empty() || (intervals.size() == 1u && intervals[0] == 0)) return 0;
  return static_cast<int>(kChordPresets.size() - 1u);
}

void setComboByIntData(QComboBox* combo, int value) {
  if (combo == nullptr) return;
  for (int i = 0; i < combo->count(); ++i) {
    if (combo->itemData(i).toInt() == value) {
      combo->setCurrentIndex(i);
      return;
    }
  }
}

void setComboByUIntData(QComboBox* combo, unsigned value) {
  if (combo == nullptr) return;
  for (int i = 0; i < combo->count(); ++i) {
    if (combo->itemData(i).toUInt() == value) {
      combo->setCurrentIndex(i);
      return;
    }
  }
}

std::uint32_t nonFmBankBytes(const akseq::play::AkaoBank& bank, std::string_view targetDriverId) {
  std::uint32_t total = 0;
  for (std::size_t i = 0; i < bank.articulations.size(); ++i) {
    const bool isFm = i < bank.genesisPatches.size() &&
                      bank.genesisPatches[i].kind == akseq::config::GenesisVoiceKind::Fm &&
                      bank.genesisPatches[i].hasFm;
    if (isFm) continue;
    const std::size_t len = i < bank.sourcePcm.size() ? bank.sourcePcm[i].pcm.size() : 0u;
    if (len == 0u) continue;
    if (isSnesDriverId(targetDriverId)) {
      total += static_cast<std::uint32_t>(((len + 15u) / 16u) * 9u);
    } else if (isPsxDriverId(targetDriverId)) {
      total += static_cast<std::uint32_t>(((len + 27u) / 28u) * 16u);
    } else {
      total += static_cast<std::uint32_t>(len * 2u);
    }
  }
  return total;
}

}  // namespace

class FmRamMeterWidget final : public QWidget {
 public:
  explicit FmRamMeterWidget(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setFixedHeight(14);
    setMinimumWidth(180);
  }

  void setValues(std::uint64_t used, std::uint64_t limit) {
    used_ = used;
    limit_ = limit;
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
    if (limit_ == 0u) return;
    const double ratio = std::clamp(static_cast<double>(used_) / static_cast<double>(limit_), 0.0, 1.0);
    if (ratio <= 0.0) return;
    QColor fill = theme_.accent;
    if (used_ > limit_) fill = theme_.danger;
    else if (used_ >= (limit_ * 88u) / 100u) fill = theme_.caution;
    const QRectF inner = bounds.adjusted(1.5, 1.5, -1.5, -1.5);
    p.setBrush(fill);
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(QRectF(inner.left(), inner.top(), std::max(4.0, inner.width() * ratio), inner.height()),
                      3.0, 3.0);
  }

 private:
  Theme theme_;
  std::uint64_t used_ = 0;
  std::uint64_t limit_ = 0;
};

class FmWaveformPreviewWidget final : public QWidget {
 public:
  explicit FmWaveformPreviewWidget(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setFixedHeight(132);
    setMinimumWidth(360);
    setCursor(Qt::PointingHandCursor);
  }

  void setData(const FmBakeResult* baked, bool canDragLoop) {
    if (baked == nullptr) {
      hasData_ = false;
      pcm_.clear();
      sampleRate_ = 0;
      looped_ = false;
      loopStart_ = 0;
      loopEnd_ = 0;
      envelope_ = {};
      phaseEnv_ = false;
      canDragLoop_ = false;
    } else {
      hasData_ = true;
      pcm_ = baked->pcm;
      sampleRate_ = baked->sampleRate;
      looped_ = baked->looped;
      loopStart_ = baked->loopStart;
      loopEnd_ = baked->loopEnd;
      envelope_ = baked->volumeEnvelope;
      phaseEnv_ = baked->phaseEnvelopeSynthesized;
      canDragLoop_ = canDragLoop;
    }
    update();
  }

  std::function<void(double ms)> onLoopStartDraggedMs;
  std::function<void(double ms)> onLoopEndDraggedMs;

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF r = rect().adjusted(0.5, 0.5, -0.5, -0.5);
    p.setBrush(theme_.windowBg);
    p.setPen(QPen(theme_.border, 1.0));
    p.drawRoundedRect(r, 4.0, 4.0);

    const QRectF inner = r.adjusted(6.0, 8.0, -6.0, -8.0);
    if (!hasData_ || pcm_.empty()) {
      p.setPen(theme_.textDim);
      p.drawText(inner, Qt::AlignCenter, locText("fm2smp.preview.empty"));
      return;
    }

    const double total = static_cast<double>(pcm_.size());
    const double midY = inner.center().y();
    const double halfH = inner.height() * 0.44;

    // Shade pre-loop attack zone, active loop zone, and untrimmed post-loop tail.
    if (looped_ && loopEnd_ > loopStart_) {
      const double lx0 = inner.left() + (static_cast<double>(loopStart_) / total) * inner.width();
      const double lx1 = inner.left() + (static_cast<double>(loopEnd_) / total) * inner.width();
      if (loopStart_ > 0u) {
        QColor atkFill = theme_.panelAltBg;
        atkFill.setAlpha(90);
        p.fillRect(QRectF(inner.left(), inner.top(), lx0 - inner.left(), inner.height()), atkFill);
      }
      QColor loopFill = theme_.accent;
      loopFill.setAlpha(32);
      p.fillRect(QRectF(lx0, inner.top(), std::max(1.0, lx1 - lx0), inner.height()), loopFill);
      if (loopEnd_ < pcm_.size()) {
        QColor tailFill = theme_.panelBg;
        tailFill.setAlpha(155);
        p.fillRect(QRectF(lx1, inner.top(), std::max(0.0, inner.right() - lx1), inner.height()), tailFill);
      }
    }

    // Center axis.
    p.setPen(QPen(theme_.gridLineStrong, 1.0));
    p.drawLine(QPointF(inner.left(), midY), QPointF(inner.right(), midY));

    // Waveform min/max envelope per pixel column.
    const int widthPx = std::max(1, static_cast<int>(inner.width()));
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(theme_.accent, 1.2));
    if (pcm_.size() <= static_cast<std::size_t>(widthPx) * 2u) {
      QPainterPath path;
      for (std::size_t i = 0; i < pcm_.size(); ++i) {
        const double x = inner.left() + (pcm_.size() > 1u
                                             ? (static_cast<double>(i) / static_cast<double>(pcm_.size() - 1u)) * inner.width()
                                             : 0.0);
        const double y = midY - (static_cast<double>(pcm_[i]) / 32768.0) * halfH;
        if (i == 0u) path.moveTo(x, y);
        else path.lineTo(x, y);
      }
      p.drawPath(path);
    } else {
      for (int px = 0; px < widthPx; ++px) {
        const std::size_t i0 = (static_cast<std::size_t>(px) * pcm_.size()) / static_cast<std::size_t>(widthPx);
        const std::size_t i1 = std::min(
            pcm_.size(),
            std::max(i0 + 1u, ((static_cast<std::size_t>(px + 1) * pcm_.size()) / static_cast<std::size_t>(widthPx))));
        std::int16_t mn = 32767;
        std::int16_t mx = -32768;
        for (std::size_t i = i0; i < i1; ++i) {
          mn = std::min(mn, pcm_[i]);
          mx = std::max(mx, pcm_[i]);
        }
        const double x = inner.left() + static_cast<double>(px);
        const double y0 = midY - (static_cast<double>(mx) / 32768.0) * halfH;
        const double y1 = midY - (static_cast<double>(mn) / 32768.0) * halfH;
        p.drawLine(QPointF(x, y0), QPointF(x, std::max(y0 + 1.0, y1)));
      }
    }

    // Loop marker lines with draggable top handles.
    if (looped_ && loopEnd_ > loopStart_) {
      const double lx0 = inner.left() + (static_cast<double>(loopStart_) / total) * inner.width();
      const double lx1 = inner.left() + (static_cast<double>(loopEnd_) / total) * inner.width();
      p.setPen(QPen(theme_.caution, 1.5, Qt::DashLine));
      p.drawLine(QPointF(lx0, inner.top()), QPointF(lx0, inner.bottom()));
      p.setPen(QPen(theme_.accent, 1.5, Qt::DashLine));
      p.drawLine(QPointF(lx1, inner.top()), QPointF(lx1, inner.bottom()));
      if (canDragLoop_) {
        p.setPen(Qt::NoPen);
        p.setBrush(theme_.caution);
        p.drawRoundedRect(QRectF(lx0 - 4.0, inner.top(), 8.0, 8.0), 2.0, 2.0);
        p.setBrush(theme_.accent);
        p.drawRoundedRect(QRectF(lx1 - 4.0, inner.top(), 8.0, 8.0), 2.0, 2.0);
      }
    }

    // Volume envelope overlay (phase-mimic or matched ADSR).
    if (envelope_.enabled && envelope_.points.size() >= 2u) {
      const int maxTick = std::max(1, envelope_.points.back().tick);
      QPainterPath envPath;
      for (std::size_t i = 0; i < envelope_.points.size(); ++i) {
        const auto& pt = envelope_.points[i];
        const double x = inner.left() + (static_cast<double>(pt.tick) / static_cast<double>(maxTick)) * inner.width();
        const double y = inner.bottom() - (std::clamp(pt.value, 0, 64) / 64.0) * (inner.height() * 0.85);
        if (i == 0u) envPath.moveTo(x, y);
        else envPath.lineTo(x, y);
      }
      p.setBrush(Qt::NoBrush);
      p.setPen(QPen(phaseEnv_ ? theme_.caution : theme_.textDim, phaseEnv_ ? 1.8 : 1.3));
      p.drawPath(envPath);
      if (phaseEnv_) {
        p.setPen(theme_.caution);
        p.drawText(inner.adjusted(4, 0, -4, 0), Qt::AlignTop | Qt::AlignRight,
                   locText("fm2smp.preview.phaseEnvBadge"));
      }
    }
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (canDragLoop_ && event->button() == Qt::LeftButton && hasData_ && !pcm_.empty()) {
      const double innerW = std::max(1.0, static_cast<double>(width() - 12));
      const double total = static_cast<double>(pcm_.size());
      const double lx0 = 6.0 + (static_cast<double>(loopStart_) / total) * innerW;
      const double lx1 = 6.0 + (static_cast<double>(loopEnd_) / total) * innerW;
      const double x = event->position().x();
      dragTarget_ = (std::abs(x - lx1) < std::abs(x - lx0)) ? DragTarget::End : DragTarget::Start;
      emitDragMs(x);
      event->accept();
      return;
    }
    QWidget::mousePressEvent(event);
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    if (dragTarget_ != DragTarget::None) {
      emitDragMs(event->position().x());
      event->accept();
      return;
    }
    QWidget::mouseMoveEvent(event);
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    if (dragTarget_ != DragTarget::None) {
      dragTarget_ = DragTarget::None;
      event->accept();
      return;
    }
    QWidget::mouseReleaseEvent(event);
  }

 private:
  enum class DragTarget { None, Start, End };

  void emitDragMs(double xPos) {
    if (!hasData_ || pcm_.empty() || sampleRate_ == 0u) return;
    const double innerW = std::max(1.0, static_cast<double>(width() - 12));
    const double frac = std::clamp((xPos - 6.0) / innerW, 0.0, 1.0);
    const double totalMs = (static_cast<double>(pcm_.size()) / static_cast<double>(sampleRate_)) * 1000.0;
    const double ms = std::clamp(frac * std::max(totalMs, 250.0), 0.0, 1500.0);
    if (dragTarget_ == DragTarget::End) {
      if (onLoopEndDraggedMs) onLoopEndDraggedMs(ms);
    } else if (dragTarget_ == DragTarget::Start) {
      if (onLoopStartDraggedMs) onLoopStartDraggedMs(ms);
    }
  }

  Theme theme_;
  bool hasData_ = false;
  std::vector<std::int16_t> pcm_;
  unsigned sampleRate_ = 0;
  bool looped_ = false;
  std::uint32_t loopStart_ = 0;
  std::uint32_t loopEnd_ = 0;
  akseq::config::TrackerEnvelope envelope_{};
  bool phaseEnv_ = false;
  bool canDragLoop_ = false;
  DragTarget dragTarget_ = DragTarget::None;
};

FmToSampleDialog::FmToSampleDialog(const Theme& theme,
                                   const akseq::play::AkaoBank& sourceBank,
                                   const akseq::codec::akao::Sequence* sequence,
                                   std::string targetDriverId,
                                   const GenesisBankBakePlan* initialPlan,
                                   QWidget* parent)
    : QDialog(parent),
      theme_(theme),
      sourceBank_(sourceBank),
      targetDriverId_(std::move(targetDriverId)) {
  if (initialPlan != nullptr && !initialPlan->items.empty()) {
    plan_ = *initialPlan;
    if (plan_.targetDriverId.empty()) plan_.targetDriverId = targetDriverId_;
  } else {
    const FmConversionPreset defaultPreset =
        isSnesDriverId(targetDriverId_) ? FmConversionPreset::SnesAramSaver
        : isPsxDriverId(targetDriverId_) ? FmConversionPreset::Ps1SpuQuality
                                         : FmConversionPreset::HighQualityIt;
    plan_ = buildDefaultFmBakePlan(sourceBank_, sequence, targetDriverId_, defaultPreset);
  }
  nonFmBytes_ = nonFmBankBytes(sourceBank_, plan_.targetDriverId);

  setWindowTitle(locText("fm2smp.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(1040, 690);
  resize(1100, 740);
  setStyleSheet(theme_.dialogStyleSheet());

  buildUi();
  populateInstrumentTable();
  rebakeAll();
  if (!plan_.items.empty()) {
    selectItem(0);
  }
}

FmToSampleDialog::~FmToSampleDialog() {
  if (stopAudition_) stopAudition_();
}

void FmToSampleDialog::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(14, 12, 14, 12);
  root->setSpacing(8);

  // Header row
  auto* header = new QHBoxLayout();
  header->setSpacing(10);
  auto* title = new QLabel(locText("fm2smp.title"), this);
  title->setObjectName(QStringLiteral("dialogTitle"));
  header->addWidget(title);

  targetBadge_ = new QLabel(
      QStringLiteral("%1: %2")
          .arg(locText("fm2smp.target"),
               QString::fromStdString(plan_.targetDriverId.empty() ? "snes" : plan_.targetDriverId)),
      this);
  targetBadge_->setObjectName(QStringLiteral("panelHeader"));
  header->addWidget(targetBadge_);
  header->addStretch(1);

  ramMeter_ = new FmRamMeterWidget(theme_, this);
  header->addWidget(ramMeter_);
  ramReadoutLabel_ = new QLabel(this);
  ramReadoutLabel_->setMinimumWidth(145);
  ramReadoutLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  header->addWidget(ramReadoutLabel_);
  header->addWidget(makeModalCloseButton(this));
  root->addLayout(header);

  // Preset toolbar
  auto* toolbar = new QHBoxLayout();
  toolbar->setSpacing(8);
  toolbar->addWidget(new QLabel(locText("fm2smp.preset"), this));
  presetCombo_ = new QComboBox(this);
  presetCombo_->addItem(locText("fm2smp.preset.snesSaver"), static_cast<int>(FmConversionPreset::SnesAramSaver));
  presetCombo_->addItem(locText("fm2smp.preset.snesBalanced"), static_cast<int>(FmConversionPreset::SnesBalanced));
  presetCombo_->addItem(locText("fm2smp.preset.ps1Quality"), static_cast<int>(FmConversionPreset::Ps1SpuQuality));
  presetCombo_->addItem(locText("fm2smp.preset.hqIt"), static_cast<int>(FmConversionPreset::HighQualityIt));
  if (isPsxDriverId(plan_.targetDriverId)) presetCombo_->setCurrentIndex(2);
  else if (!isSnesDriverId(plan_.targetDriverId)) presetCombo_->setCurrentIndex(3);
  toolbar->addWidget(presetCombo_);

  auto* applyPresetBtn = new QPushButton(locText("fm2smp.applyPreset"), this);
  connect(applyPresetBtn, &QPushButton::clicked, this, &FmToSampleDialog::applyPresetToAll);
  toolbar->addWidget(applyPresetBtn);

  auto* autoFitBtn = new QPushButton(locText("fm2smp.autoFit"), this);
  connect(autoFitBtn, &QPushButton::clicked, this, &FmToSampleDialog::onAutoFitRam);
  autoFitBtn->setEnabled(plan_.ramBudgetBytes > 0u);
  toolbar->addWidget(autoFitBtn);

  toolbar->addStretch(1);
  toolbar->addWidget(new QLabel(locText("fm2smp.globalOversample"), this));
  globalOversampleCombo_ = new QComboBox(this);
  for (int os : kOversampleOptions) {
    globalOversampleCombo_->addItem(QStringLiteral("%1x").arg(os), os);
  }
  setComboByIntData(globalOversampleCombo_, 2);
  connect(globalOversampleCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
    const int os = globalOversampleCombo_->currentData().toInt();
    for (auto& item : plan_.items) item.options.oversample = os;
    rebakeAll();
    if (selectedIndex_ >= 0) syncControlsFromItem(selectedIndex_);
  });
  toolbar->addWidget(globalOversampleCombo_);
  root->addLayout(toolbar);

  // Main 2-column body
  auto* body = new QHBoxLayout();
  body->setSpacing(10);

  // Left: instrument table
  table_ = new QTableWidget(this);
  table_->setColumnCount(5);
  table_->setHorizontalHeaderLabels({
      locText("fm2smp.col.index"),
      locText("fm2smp.col.name"),
      locText("fm2smp.col.mode"),
      locText("fm2smp.col.rate"),
      locText("fm2smp.col.size"),
  });
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->verticalHeader()->setVisible(false);
  table_->horizontalHeader()->setStretchLastSection(false);
  table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
  table_->setMinimumWidth(395);
  table_->setMaximumWidth(450);
  connect(table_, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
    if (row >= 0 && row < static_cast<int>(plan_.items.size())) selectItem(row);
  });
  body->addWidget(table_, 0);

  // Right: inspector card
  auto* rightFrame = new QFrame(this);
  rightFrame->setFrameShape(QFrame::StyledPanel);
  auto* right = new QVBoxLayout(rightFrame);
  right->setContentsMargins(10, 8, 10, 8);
  right->setSpacing(6);

  instTitleLabel_ = new QLabel(locText("fm2smp.noSelection"), rightFrame);
  instTitleLabel_->setObjectName(QStringLiteral("panelHeader"));
  right->addWidget(instTitleLabel_);

  instAnalysisLabel_ = new QLabel(rightFrame);
  instAnalysisLabel_->setWordWrap(true);
  right->addWidget(instAnalysisLabel_);

  waveform_ = new FmWaveformPreviewWidget(theme_, rightFrame);
  waveform_->onLoopStartDraggedMs = [this](double ms) {
    if (syncLock_ || selectedIndex_ < 0) return;
    QSignalBlocker b1(loopPosSpin_);
    QSignalBlocker b2(loopPosSlider_);
    loopPosSpin_->setValue(ms);
    loopPosSlider_->setValue(static_cast<int>(std::lround(ms)));
    readControlsIntoItem(selectedIndex_);
  };
  waveform_->onLoopEndDraggedMs = [this](double ms) {
    if (syncLock_ || selectedIndex_ < 0) return;
    const double minEnd = loopPosSpin_->value() + 0.5;
    const double clamped = std::clamp(std::max(ms, minEnd), 0.0, 1500.0);
    QSignalBlocker b1(loopEndSpin_);
    QSignalBlocker b2(loopEndSlider_);
    loopEndSpin_->setValue(clamped);
    loopEndSlider_->setValue(static_cast<int>(std::lround(clamped)));
    readControlsIntoItem(selectedIndex_);
  };
  right->addWidget(waveform_);

  auto* statsRow = new QHBoxLayout();
  statsLabel_ = new QLabel(rightFrame);
  statsLabel_->setWordWrap(true);
  statsRow->addWidget(statsLabel_, 1);

  playOrigBtn_ = new QPushButton(locText("fm2smp.playOrig"), rightFrame);
  playConvBtn_ = new QPushButton(locText("fm2smp.playConv"), rightFrame);
  stopBtn_ = new QPushButton(locText("fm2smp.stop"), rightFrame);
  connect(playOrigBtn_, &QPushButton::clicked, this, [this]() {
    if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(plan_.items.size())) return;
    if (auditionOriginal_) {
      const auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
      auditionOriginal_(item.rowIndex, item.options.key, item.options.chordIntervals);
    }
  });
  connect(playConvBtn_, &QPushButton::clicked, this, [this]() {
    if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(cachedBakes_.size())) return;
    if (auditionConverted_) {
      const auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
      auditionConverted_(cachedBakes_[static_cast<std::size_t>(selectedIndex_)], item.options.key);
    }
  });
  connect(stopBtn_, &QPushButton::clicked, this, [this]() {
    if (stopAudition_) stopAudition_();
  });
  statsRow->addWidget(playOrigBtn_);
  statsRow->addWidget(playConvBtn_);
  statsRow->addWidget(stopBtn_);
  right->addLayout(statsRow);

  // Compact parameter grid
  auto* grid = new QGridLayout();
  grid->setHorizontalSpacing(10);
  grid->setVerticalSpacing(5);

  const auto onAnyChange = [this]() {
    if (!syncLock_ && selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  };

  // Row 0: Loop Mode + Loop Cycles
  grid->addWidget(new QLabel(locText("fm2smp.loopMode"), rightFrame), 0, 0);
  loopModeCombo_ = new QComboBox(rightFrame);
  loopModeCombo_->addItem(locText("fm2smp.mode.trim"), static_cast<int>(FmLoopMode::TrimmedSingleCycle));
  loopModeCombo_->addItem(locText("fm2smp.mode.attack"), static_cast<int>(FmLoopMode::AttackPlusShortLoop));
  loopModeCombo_->addItem(locText("fm2smp.mode.phase"), static_cast<int>(FmLoopMode::PhaseCycleLoop));
  loopModeCombo_->addItem(locText("fm2smp.mode.phaseEnv"), static_cast<int>(FmLoopMode::ShortLoopWithPhaseEnvelope));
  loopModeCombo_->addItem(locText("fm2smp.mode.oneShot"), static_cast<int>(FmLoopMode::OneShot));
  connect(loopModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(loopModeCombo_, 0, 1);

  grid->addWidget(new QLabel(locText("fm2smp.loopCycles"), rightFrame), 0, 2);
  auto* cycleRow = new QHBoxLayout();
  cycleRow->setSpacing(6);
  loopCyclesSpin_ = new QSpinBox(rightFrame);
  loopCyclesSpin_->setRange(1, 16);
  connect(loopCyclesSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
    if (syncLock_ || selectedIndex_ < 0) return;
    {
      QSignalBlocker b1(loopEndSpin_);
      QSignalBlocker b2(loopEndSlider_);
      loopEndSpin_->setValue(0.0);
      loopEndSlider_->setValue(0);
    }
    readControlsIntoItem(selectedIndex_);
  });
  cycleRow->addWidget(loopCyclesSpin_);
  cycleRow->addWidget(new QLabel(locText("fm2smp.crossfade"), rightFrame));
  crossfadeSpin_ = new QSpinBox(rightFrame);
  crossfadeSpin_->setRange(0, 64);
  crossfadeSpin_->setSuffix(QStringLiteral(" smp"));
  connect(crossfadeSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  cycleRow->addWidget(crossfadeSpin_);
  grid->addLayout(cycleRow, 0, 3);

  // Row 1: Loop Start (ms) + Auto Short / Long Loop buttons
  grid->addWidget(new QLabel(locText("fm2smp.loopStart"), rightFrame), 1, 0);
  auto* posRow = new QHBoxLayout();
  posRow->setSpacing(6);
  loopPosSlider_ = new QSlider(Qt::Horizontal, rightFrame);
  loopPosSlider_->setRange(0, 1500);
  loopPosSpin_ = new QDoubleSpinBox(rightFrame);
  loopPosSpin_->setRange(0.0, 1500.0);
  loopPosSpin_->setDecimals(1);
  loopPosSpin_->setSuffix(QStringLiteral(" ms"));
  loopPosSpin_->setMinimumWidth(86);
  connect(loopPosSlider_, &QSlider::valueChanged, this, [this](int val) {
    if (syncLock_) return;
    QSignalBlocker b(loopPosSpin_);
    loopPosSpin_->setValue(static_cast<double>(val));
    if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  });
  connect(loopPosSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double val) {
    if (syncLock_) return;
    QSignalBlocker b(loopPosSlider_);
    loopPosSlider_->setValue(static_cast<int>(std::lround(val)));
    if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  });
  posRow->addWidget(loopPosSlider_, 1);
  posRow->addWidget(loopPosSpin_);
  autoShortBtn_ = new QPushButton(locText("fm2smp.autoShortLoop"), rightFrame);
  autoLongBtn_ = new QPushButton(locText("fm2smp.autoLongLoop"), rightFrame);
  connect(autoShortBtn_, &QPushButton::clicked, this, [this]() {
    onAutoFindLoop(FmAutoLoopKind::ShortLoop);
  });
  connect(autoLongBtn_, &QPushButton::clicked, this, [this]() {
    onAutoFindLoop(FmAutoLoopKind::LongLoop);
  });
  posRow->addWidget(autoShortBtn_);
  posRow->addWidget(autoLongBtn_);
  grid->addLayout(posRow, 1, 1, 1, 3);

  // Row 2: Loop End (ms) + Trim End checkbox
  grid->addWidget(new QLabel(locText("fm2smp.loopEnd"), rightFrame), 2, 0);
  auto* endRow = new QHBoxLayout();
  endRow->setSpacing(6);
  loopEndSlider_ = new QSlider(Qt::Horizontal, rightFrame);
  loopEndSlider_->setRange(0, 1500);
  loopEndSpin_ = new QDoubleSpinBox(rightFrame);
  loopEndSpin_->setRange(0.0, 1500.0);
  loopEndSpin_->setDecimals(1);
  loopEndSpin_->setSuffix(QStringLiteral(" ms"));
  loopEndSpin_->setSpecialValueText(locText("fm2smp.loopEndAuto"));
  loopEndSpin_->setMinimumWidth(86);
  connect(loopEndSlider_, &QSlider::valueChanged, this, [this](int val) {
    if (syncLock_) return;
    QSignalBlocker b(loopEndSpin_);
    loopEndSpin_->setValue(static_cast<double>(val));
    if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  });
  connect(loopEndSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double val) {
    if (syncLock_) return;
    QSignalBlocker b(loopEndSlider_);
    loopEndSlider_->setValue(static_cast<int>(std::lround(val)));
    if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  });
  endRow->addWidget(loopEndSlider_, 1);
  endRow->addWidget(loopEndSpin_);
  trimEndCheck_ = new QCheckBox(locText("fm2smp.trimEnd"), rightFrame);
  trimEndCheck_->setChecked(true);
  connect(trimEndCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  endRow->addWidget(trimEndCheck_);
  grid->addLayout(endRow, 2, 1, 1, 3);

  // Row 3: Base Rate + Decimation
  grid->addWidget(new QLabel(locText("fm2smp.baseRate"), rightFrame), 3, 0);
  baseRateCombo_ = new QComboBox(rightFrame);
  for (unsigned r : kBaseRates) {
    baseRateCombo_->addItem(QStringLiteral("%1 Hz").arg(r), r);
  }
  connect(baseRateCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(baseRateCombo_, 3, 1);

  grid->addWidget(new QLabel(locText("fm2smp.decimation"), rightFrame), 3, 2);
  auto* decimRow = new QHBoxLayout();
  decimRow->setSpacing(6);
  decimationCombo_ = new QComboBox(rightFrame);
  for (int d = 1; d <= 4; ++d) decimationCombo_->addItem(QStringLiteral("%1x").arg(d), d);
  connect(decimationCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  decimRow->addWidget(decimationCombo_);
  effRateLabel_ = new QLabel(rightFrame);
  decimRow->addWidget(effRateLabel_, 1);
  grid->addLayout(decimRow, 3, 3);

  // Row 4: Oversample + Block Align
  grid->addWidget(new QLabel(locText("fm2smp.oversample"), rightFrame), 4, 0);
  oversampleCombo_ = new QComboBox(rightFrame);
  for (int os : kOversampleOptions) oversampleCombo_->addItem(QStringLiteral("%1x").arg(os), os);
  connect(oversampleCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(oversampleCombo_, 4, 1);

  grid->addWidget(new QLabel(locText("fm2smp.blockAlign"), rightFrame), 4, 2);
  blockAlignCombo_ = new QComboBox(rightFrame);
  blockAlignCombo_->addItem(locText("fm2smp.align.auto"), static_cast<int>(FmBlockAlignTarget::Auto));
  blockAlignCombo_->addItem(locText("fm2smp.align.brr"), static_cast<int>(FmBlockAlignTarget::SnesBrr16));
  blockAlignCombo_->addItem(locText("fm2smp.align.spu"), static_cast<int>(FmBlockAlignTarget::PsxSpu28));
  blockAlignCombo_->addItem(locText("fm2smp.align.none"), static_cast<int>(FmBlockAlignTarget::None));
  connect(blockAlignCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(blockAlignCombo_, 4, 3);

  // Row 5: Detune Handling + Max Phase Cycle
  grid->addWidget(new QLabel(locText("fm2smp.detuneMode"), rightFrame), 5, 0);
  detuneModeCombo_ = new QComboBox(rightFrame);
  detuneModeCombo_->addItem(locText("fm2smp.detune.strip"), static_cast<int>(FmDetuneMode::StripForCleanLoop));
  detuneModeCombo_->addItem(locText("fm2smp.detune.record"), static_cast<int>(FmDetuneMode::RecordPhaseCycle));
  detuneModeCombo_->addItem(locText("fm2smp.detune.mimic"), static_cast<int>(FmDetuneMode::MimicWithVolumeEnvelope));
  detuneModeCombo_->addItem(locText("fm2smp.detune.raw"), static_cast<int>(FmDetuneMode::KeepRaw));
  connect(detuneModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(detuneModeCombo_, 5, 1);

  grid->addWidget(new QLabel(locText("fm2smp.maxPhase"), rightFrame), 5, 2);
  maxPhaseSpin_ = new QSpinBox(rightFrame);
  maxPhaseSpin_->setRange(50, 1500);
  maxPhaseSpin_->setSingleStep(25);
  maxPhaseSpin_->setSuffix(QStringLiteral(" ms"));
  connect(maxPhaseSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(maxPhaseSpin_, 5, 3);

  // Row 6: ADSR & normalization flags
  auto* flagRow = new QHBoxLayout();
  flagRow->setSpacing(12);
  matchAdsrCheck_ = new QCheckBox(locText("fm2smp.matchAdsr"), rightFrame);
  flattenCarrierCheck_ = new QCheckBox(locText("fm2smp.flattenCarrier"), rightFrame);
  normalizeCheck_ = new QCheckBox(locText("fm2smp.normalize"), rightFrame);
  connect(matchAdsrCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(flattenCarrierCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(normalizeCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  flagRow->addWidget(matchAdsrCheck_);
  flagRow->addWidget(flattenCarrierCheck_);
  flagRow->addWidget(normalizeCheck_);
  flagRow->addStretch(1);
  grid->addLayout(flagRow, 6, 0, 1, 4);

  // Row 7: Chord sampling
  grid->addWidget(new QLabel(locText("fm2smp.chordPreset"), rightFrame), 7, 0);
  chordPresetCombo_ = new QComboBox(rightFrame);
  for (const auto& entry : kChordPresets) {
    chordPresetCombo_->addItem(locText(entry.key), QString::fromLatin1(entry.intervals));
  }
  connect(chordPresetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
    if (syncLock_ || idx < 0) return;
    const QString presetText = chordPresetCombo_->itemData(idx).toString();
    if (!presetText.isEmpty()) {
      QSignalBlocker b(chordIntervalsEdit_);
      chordIntervalsEdit_->setText(presetText);
      if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
    }
  });
  grid->addWidget(chordPresetCombo_, 7, 1);

  grid->addWidget(new QLabel(locText("fm2smp.chordIntervals"), rightFrame), 7, 2);
  auto* chordRow = new QHBoxLayout();
  chordRow->setSpacing(6);
  chordIntervalsEdit_ = new QLineEdit(rightFrame);
  chordIntervalsEdit_->setPlaceholderText(QStringLiteral("0, 4, 7"));
  connect(chordIntervalsEdit_, &QLineEdit::editingFinished, this, [this]() {
    if (syncLock_ || selectedIndex_ < 0) return;
    readControlsIntoItem(selectedIndex_);
  });
  chordRow->addWidget(chordIntervalsEdit_, 1);
  chordRow->addWidget(new QLabel(locText("fm2smp.rootKey"), rightFrame));
  rootKeySpin_ = new QSpinBox(rightFrame);
  rootKeySpin_->setRange(24, 96);
  connect(rootKeySpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  chordRow->addWidget(rootKeySpin_);
  grid->addLayout(chordRow, 7, 3);

  grid->setColumnStretch(1, 1);
  grid->setColumnStretch(3, 1);
  right->addLayout(grid);

  chordCostLabel_ = new QLabel(rightFrame);
  chordCostLabel_->setWordWrap(true);
  right->addWidget(chordCostLabel_);

  diagnosticLabel_ = new QLabel(rightFrame);
  diagnosticLabel_->setWordWrap(true);
  right->addWidget(diagnosticLabel_);
  right->addStretch(1);

  body->addWidget(rightFrame, 1);
  root->addLayout(body, 1);

  // Footer
  auto* footer = new QHBoxLayout();
  footer->setSpacing(10);
  footerSummaryLabel_ = new QLabel(this);
  footer->addWidget(footerSummaryLabel_, 1);

  auto* cancelBtn = new QPushButton(locText("dialog.cancel"), this);
  connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
  footer->addWidget(cancelBtn);

  applyBtn_ = new QPushButton(locText("fm2smp.apply"), this);
  applyBtn_->setDefault(true);
  applyBtn_->setEnabled(!plan_.items.empty());
  connect(applyBtn_, &QPushButton::clicked, this, &FmToSampleDialog::onApplyClicked);
  footer->addWidget(applyBtn_);
  root->addLayout(footer);
}

void FmToSampleDialog::populateInstrumentTable() {
  table_->setRowCount(static_cast<int>(plan_.items.size()));
  for (int i = 0; i < static_cast<int>(plan_.items.size()); ++i) {
    const auto& item = plan_.items[static_cast<std::size_t>(i)];
    auto* idItem = new QTableWidgetItem(QString::number(item.rowIndex + 1u));
    idItem->setTextAlignment(Qt::AlignCenter);
    QString name = QString::fromStdString(item.name);
    if (item.analysis.hasDetune) name += QStringLiteral(" [DT]");
    auto* nameItem = new QTableWidgetItem(name);
    auto* modeItem = new QTableWidgetItem(loopModeShortLabel(item.options.loopMode));
    auto* rateItem = new QTableWidgetItem(QStringLiteral("--"));
    auto* sizeItem = new QTableWidgetItem(QStringLiteral("--"));
    sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    table_->setItem(i, 0, idItem);
    table_->setItem(i, 1, nameItem);
    table_->setItem(i, 2, modeItem);
    table_->setItem(i, 3, rateItem);
    table_->setItem(i, 4, sizeItem);
  }
}

void FmToSampleDialog::rebakeAll() {
  cachedBakes_.assign(plan_.items.size(), FmBakeResult{});
  for (int i = 0; i < static_cast<int>(plan_.items.size()); ++i) {
    rebakeItem(i);
  }
  updateRamSummary();
  if (selectedIndex_ >= 0) updatePreviewAndInfo(selectedIndex_);
}

void FmToSampleDialog::rebakeItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  auto& item = plan_.items[static_cast<std::size_t>(index)];
  if (item.rowIndex >= sourceBank_.genesisPatches.size()) return;
  const auto& voice = sourceBank_.genesisPatches[item.rowIndex];
  if (!voice.hasFm) return;

  FmBakeOptions opt = item.options;
  opt.useSmartLoop = true;
  if (opt.targetDriverId.empty()) opt.targetDriverId = plan_.targetDriverId;
  auto baked = bakeFmPatchToSample(voice.fm, opt);
  if (baked.ok()) {
    cachedBakes_[static_cast<std::size_t>(index)] = std::move(baked.value);
  } else {
    FmBakeResult errRes;
    errRes.notes.push_back(baked.error.detail);
    cachedBakes_[static_cast<std::size_t>(index)] = std::move(errRes);
  }
  updateTableRow(index);
}

void FmToSampleDialog::updateTableRow(int index) {
  if (index < 0 || index >= table_->rowCount()) return;
  const auto& item = plan_.items[static_cast<std::size_t>(index)];
  const auto& baked = cachedBakes_[static_cast<std::size_t>(index)];
  if (auto* modeItem = table_->item(index, 2)) {
    modeItem->setText(loopModeShortLabel(item.options.loopMode));
  }
  if (auto* rateItem = table_->item(index, 3)) {
    rateItem->setText(baked.sampleRate > 0u
                          ? QStringLiteral("%1k").arg(static_cast<double>(baked.sampleRate) / 1000.0, 0, 'f', 1)
                          : QStringLiteral("--"));
  }
  if (auto* sizeItem = table_->item(index, 4)) {
    sizeItem->setText(formatBytesShort(estimateBytesForTarget(baked, plan_.targetDriverId)));
  }
}

void FmToSampleDialog::selectItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  selectedIndex_ = index;
  {
    QSignalBlocker b(table_);
    table_->selectRow(index);
  }
  syncControlsFromItem(index);
  updatePreviewAndInfo(index);
}

void FmToSampleDialog::syncControlsFromItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  const auto& item = plan_.items[static_cast<std::size_t>(index)];
  const auto& opt = item.options;
  syncLock_ = true;
  setComboByIntData(loopModeCombo_, static_cast<int>(opt.loopMode));
  const bool canMoveLoop = (opt.loopMode == FmLoopMode::AttackPlusShortLoop ||
                            opt.loopMode == FmLoopMode::PhaseCycleLoop);
  const bool isLoopedMode = (opt.loopMode != FmLoopMode::OneShot);
  loopPosSlider_->setEnabled(canMoveLoop);
  loopPosSpin_->setEnabled(canMoveLoop);
  loopPosSlider_->setValue(static_cast<int>(std::lround(std::clamp(opt.loopPositionMs, 0.0, 1500.0))));
  loopPosSpin_->setValue(std::clamp(opt.loopPositionMs, 0.0, 1500.0));
  loopEndSlider_->setEnabled(isLoopedMode);
  loopEndSpin_->setEnabled(isLoopedMode);
  loopEndSlider_->setValue(static_cast<int>(std::lround(std::clamp(opt.loopEndMs, 0.0, 1500.0))));
  loopEndSpin_->setValue(std::clamp(opt.loopEndMs, 0.0, 1500.0));
  trimEndCheck_->setEnabled(isLoopedMode);
  trimEndCheck_->setChecked(opt.trimEnd);
  autoShortBtn_->setEnabled(true);
  autoLongBtn_->setEnabled(true);
  loopCyclesSpin_->setValue(std::clamp(opt.loopCycles, 1, 16));
  loopCyclesSpin_->setEnabled(isLoopedMode);
  crossfadeSpin_->setValue(std::clamp(opt.loopCrossfadeSamples, 0, 64));
  crossfadeSpin_->setEnabled(isLoopedMode);
  setComboByUIntData(baseRateCombo_, opt.sampleRate);
  setComboByIntData(decimationCombo_, std::clamp(opt.decimationFactor, 1, 4));
  setComboByIntData(oversampleCombo_, std::clamp(opt.oversample, 1, 8));
  setComboByIntData(blockAlignCombo_, static_cast<int>(opt.blockAlign));
  setComboByIntData(detuneModeCombo_, static_cast<int>(opt.detuneMode));
  maxPhaseSpin_->setValue(std::clamp(static_cast<int>(std::lround(opt.maxPhaseCycleMs)), 50, 1500));
  matchAdsrCheck_->setChecked(opt.matchAdsr);
  flattenCarrierCheck_->setChecked(opt.flattenCarrierEnvelope);
  flattenCarrierCheck_->setEnabled(opt.matchAdsr && opt.loopMode != FmLoopMode::OneShot);
  normalizeCheck_->setChecked(opt.normalizePeak);
  chordIntervalsEdit_->setText(formatIntervals(opt.chordIntervals));
  chordPresetCombo_->setCurrentIndex(findChordPresetIndex(opt.chordIntervals));
  rootKeySpin_->setValue(std::clamp(opt.key, 24, 96));

  const unsigned effRate = std::clamp<unsigned>(
      opt.sampleRate / static_cast<unsigned>(std::max(1, opt.decimationFactor)), 4000u, 48000u);
  effRateLabel_->setText(QStringLiteral("-> %1 Hz").arg(effRate));
  syncLock_ = false;
}

void FmToSampleDialog::readControlsIntoItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  auto& item = plan_.items[static_cast<std::size_t>(index)];
  auto& opt = item.options;
  opt.useSmartLoop = true;
  opt.loopMode = static_cast<FmLoopMode>(loopModeCombo_->currentData().toInt());
  opt.loopPositionMs = loopPosSpin_->value();
  opt.loopEndMs = loopEndSpin_->value();
  opt.trimEnd = trimEndCheck_->isChecked();
  opt.loopCycles = loopCyclesSpin_->value();
  opt.loopCrossfadeSamples = crossfadeSpin_->value();
  opt.sampleRate = baseRateCombo_->currentData().toUInt();
  opt.decimationFactor = decimationCombo_->currentData().toInt();
  opt.oversample = oversampleCombo_->currentData().toInt();
  opt.blockAlign = static_cast<FmBlockAlignTarget>(blockAlignCombo_->currentData().toInt());
  opt.detuneMode = static_cast<FmDetuneMode>(detuneModeCombo_->currentData().toInt());
  opt.maxPhaseCycleMs = static_cast<double>(maxPhaseSpin_->value());
  opt.matchAdsr = matchAdsrCheck_->isChecked();
  opt.flattenCarrierEnvelope = flattenCarrierCheck_->isChecked();
  opt.normalizePeak = normalizeCheck_->isChecked();
  opt.chordIntervals = parseIntervals(chordIntervalsEdit_->text());
  opt.key = rootKeySpin_->value();

  syncControlsFromItem(index);
  rebakeItem(index);
  updateRamSummary();
  updatePreviewAndInfo(index);
}

void FmToSampleDialog::updatePreviewAndInfo(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) {
    waveform_->setData(nullptr, false);
    return;
  }
  const auto& item = plan_.items[static_cast<std::size_t>(index)];
  const auto& baked = cachedBakes_[static_cast<std::size_t>(index)];
  const auto& info = item.analysis;

  instTitleLabel_->setText(
      QStringLiteral("#%1  %2").arg(item.rowIndex + 1u).arg(QString::fromStdString(item.name)));
  QString dtText = info.hasDetune
                       ? (info.estimatedPhaseCycleMs > 0.0
                              ? QStringLiteral("Detune ~%1 Hz (%2 ms)%3")
                                    .arg(info.estimatedBeatHz, 0, 'f', 1)
                                    .arg(static_cast<int>(std::lround(info.estimatedPhaseCycleMs)))
                                    .arg(info.oddOrLongDetune ? QStringLiteral(" [long]") : QString())
                              : QStringLiteral("Detune present (odd/slow)"))
                       : QStringLiteral("No detune");
  instAnalysisLabel_->setText(
      QStringLiteral("Alg %1 | %2 carrier(s) | Mod settle ~%3 ms | %4")
          .arg(info.algorithm)
          .arg(info.carrierCount)
          .arg(static_cast<int>(std::lround(info.estimatedModSettleMs)))
          .arg(dtText));

  const bool canDrag = (item.options.loopMode == FmLoopMode::AttackPlusShortLoop ||
                        item.options.loopMode == FmLoopMode::PhaseCycleLoop);
  waveform_->setData(&baked, canDrag);

  QString loopStr = baked.looped
                        ? QStringLiteral("%1..%2 (%3 smp)").arg(baked.loopStart).arg(baked.loopEnd).arg(baked.loopEnd - baked.loopStart)
                        : locText("fm2smp.mode.oneShotShort");
  QString adsrStr = baked.hasMatchedAdsr
                        ? QStringLiteral("S-DSP %1/%2")
                              .arg(baked.matchedSnesAdsr1, 2, 16, QLatin1Char('0'))
                              .arg(baked.matchedSnesAdsr2, 2, 16, QLatin1Char('0'))
                              .toUpper()
                        : QStringLiteral("--");
  statsLabel_->setText(
      QStringLiteral("%1 smp | %2 Hz | Loop: %3 | BRR: %4 | SPU: %5 | %6")
          .arg(baked.pcm.size())
          .arg(baked.sampleRate)
          .arg(loopStr)
          .arg(formatBytesShort(baked.brrBytes))
          .arg(formatBytesShort(baked.spuBytes))
          .arg(adsrStr));

  if (item.options.chordIntervals.size() > 1u) {
    chordCostLabel_->setText(
        locText("fm2smp.chord.costNote")
            .arg(item.options.chordIntervals.size())
            .arg(formatBytesShort(estimateBytesForTarget(baked, plan_.targetDriverId))));
  } else {
    chordCostLabel_->clear();
  }

  QStringList notes;
  for (const auto& line : baked.notes) notes.push_back(QString::fromStdString(line));
  diagnosticLabel_->setText(notes.join(QStringLiteral(" | ")));
}

void FmToSampleDialog::updateRamSummary() {
  std::uint32_t fmBytes = 0;
  std::uint32_t totalBrr = 0;
  std::uint32_t totalSpu = 0;
  for (const auto& baked : cachedBakes_) {
    fmBytes += estimateBytesForTarget(baked, plan_.targetDriverId);
    totalBrr += baked.brrBytes;
    totalSpu += baked.spuBytes;
  }
  const std::uint32_t total = fmBytes + nonFmBytes_;
  const char* unit = isSnesDriverId(plan_.targetDriverId) ? "BRR"
                     : isPsxDriverId(plan_.targetDriverId) ? "SPU"
                                                           : "PCM";
  ramMeter_->setValues(total, plan_.ramBudgetBytes);
  if (plan_.ramBudgetBytes > 0u) {
    ramReadoutLabel_->setText(
        QStringLiteral("%1 / %2 %3")
            .arg(formatBytesShort(total), formatBytesShort(plan_.ramBudgetBytes), QLatin1String(unit)));
  } else {
    ramReadoutLabel_->setText(QStringLiteral("%1 %2").arg(formatBytesShort(total), QLatin1String(unit)));
  }
  footerSummaryLabel_->setText(
      QStringLiteral("%1 FM instrument(s) | BRR: %2 | SPU: %3")
          .arg(plan_.items.size())
          .arg(formatBytesShort(totalBrr))
          .arg(formatBytesShort(totalSpu)));
}

void FmToSampleDialog::applyPresetToAll() {
  const auto preset = static_cast<FmConversionPreset>(presetCombo_->currentData().toInt());
  for (auto& item : plan_.items) {
    if (item.rowIndex >= sourceBank_.genesisPatches.size()) continue;
    const auto& voice = sourceBank_.genesisPatches[item.rowIndex];
    if (!voice.hasFm) continue;
    item.options = recommendFmBakeOptions(voice.fm, item.suggestedRootKey, plan_.targetDriverId, preset);
  }
  rebakeAll();
  if (selectedIndex_ >= 0) syncControlsFromItem(selectedIndex_);
}

void FmToSampleDialog::onAutoFindLoop(FmAutoLoopKind kind) {
  if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(plan_.items.size())) return;
  auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
  if (item.rowIndex >= sourceBank_.genesisPatches.size()) return;
  const auto& voice = sourceBank_.genesisPatches[item.rowIndex];
  if (!voice.hasFm) return;

  const FmAutoLoopResult res = findAutoFmLoop(voice.fm, item.options, kind);
  if (!res.found) {
    diagnosticLabel_->setText(QString::fromStdString(res.summary));
    return;
  }
  item.options.useSmartLoop = true;
  item.options.loopMode = FmLoopMode::AttackPlusShortLoop;
  item.options.loopPositionMs = res.loopStartMs;
  item.options.loopEndMs = res.loopEndMs;
  item.options.loopCycles = std::clamp(res.detectedCycles, 1, 16);
  if (kind == FmAutoLoopKind::ShortLoop) {
    if (item.options.detuneMode == FmDetuneMode::RecordPhaseCycle) {
      item.options.detuneMode = FmDetuneMode::StripForCleanLoop;
    }
  } else {
    if (item.analysis.hasDetune && item.options.detuneMode == FmDetuneMode::StripForCleanLoop) {
      item.options.detuneMode = FmDetuneMode::KeepRaw;
    }
  }
  syncControlsFromItem(selectedIndex_);
  rebakeItem(selectedIndex_);
  updateRamSummary();
  updatePreviewAndInfo(selectedIndex_);
  if (!res.summary.empty()) {
    diagnosticLabel_->setText(QString::fromStdString(res.summary));
  }
}

void FmToSampleDialog::onAutoFitRam() {
  autoFitFmBakePlanToBudget(sourceBank_, plan_);
  rebakeAll();
  if (selectedIndex_ >= 0) syncControlsFromItem(selectedIndex_);
}

void FmToSampleDialog::onApplyClicked() {
  if (stopAudition_) stopAudition_();
  auto baked = bakeGenesisBankWithPlan(sourceBank_, plan_, nullptr);
  if (!baked.ok()) {
    diagnosticLabel_->setText(QString::fromStdString(baked.error.detail));
    return;
  }
  result_ = std::move(baked.value);
  accept();
}

QString FmToSampleDialog::summary() const {
  std::uint32_t totalBrr = 0;
  std::uint32_t totalSpu = 0;
  for (const auto& baked : cachedBakes_) {
    totalBrr += baked.brrBytes;
    totalSpu += baked.spuBytes;
  }
  return QStringLiteral("fm2smp: target=%1 items=%2 brr=%3 spu=%4 selected=%5")
      .arg(QString::fromStdString(plan_.targetDriverId))
      .arg(plan_.items.size())
      .arg(totalBrr)
      .arg(totalSpu)
      .arg(selectedIndex_);
}

void FmToSampleDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 42.0) {
    dragging_ = true;
    dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

void FmToSampleDialog::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_) {
    move(event->globalPosition().toPoint() - dragOffset_);
    event->accept();
    return;
  }
  QDialog::mouseMoveEvent(event);
}

void FmToSampleDialog::mouseReleaseEvent(QMouseEvent* event) {
  dragging_ = false;
  QDialog::mouseReleaseEvent(event);
}

}  // namespace akseq::ui
