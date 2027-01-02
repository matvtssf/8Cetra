#include "fm_to_sample_dialog.h"

#include "akseq/chip/snes_noise.h"
#include "akseq/loc/loc.h"
#include "dialog_chrome.h"
#include "loading_progress.h"
#include "transport_button.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#if AKSEQ_FM_PRESET_TRAINER
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#endif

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
    case FmLoopMode::TrimmedSingleCycle: return locText("fm2smp.mode.shortShort");
    case FmLoopMode::AttackPlusShortLoop: return locText("fm2smp.mode.shortShort");
    case FmLoopMode::PhaseCycleLoop: return locText("fm2smp.mode.phaseShort");
    case FmLoopMode::ShortLoopWithPhaseEnvelope: return locText("fm2smp.mode.phaseEnvShort");
    case FmLoopMode::OneShot: return locText("fm2smp.mode.oneShotShort");
  }
  return QStringLiteral("?");
}

[[nodiscard]] QString itemModeShortLabel(const FmInstrumentBakePlan& item) {
  if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone) {
    return locText("fm2smp.psg.toneShort");
  }
  if (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
    if (item.psgOptions.useHardwareNoiseGenerator ||
        item.psgOptions.noiseMode == PsgNoiseConvertMode::HardwareNoiseGenerator) {
      return locText("fm2smp.psg.noiseHwShort");
    }
    if (item.psgOptions.noiseMode == PsgNoiseConvertMode::ToneSample) {
      return locText("fm2smp.psg.noiseToneShort");
    }
    return locText("fm2smp.psg.noiseSampleShort");
  }
  return loopModeShortLabel(item.options.loopMode);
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
    const bool managedInPlan = i < bank.genesisPatches.size() &&
                               ((bank.genesisPatches[i].kind == akseq::config::GenesisVoiceKind::Fm &&
                                 bank.genesisPatches[i].hasFm) ||
                                bank.genesisPatches[i].kind == akseq::config::GenesisVoiceKind::PsgTone ||
                                bank.genesisPatches[i].kind == akseq::config::GenesisVoiceKind::PsgNoise);
    if (managedInPlan) continue;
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

#if AKSEQ_FM_PRESET_TRAINER
QString presetIdString(FmConversionPreset preset) {
  switch (preset) {
    case FmConversionPreset::SnesAramSaver: return QStringLiteral("SnesAramSaver");
    case FmConversionPreset::SnesBalanced: return QStringLiteral("SnesBalanced");
    case FmConversionPreset::Ps1SpuQuality: return QStringLiteral("Ps1SpuQuality");
    case FmConversionPreset::HighQualityIt: return QStringLiteral("HighQualityIt");
  }
  return QStringLiteral("Unknown");
}

QString loopModeString(FmLoopMode m) {
  switch (m) {
    case FmLoopMode::TrimmedSingleCycle: return QStringLiteral("TrimmedSingleCycle");
    case FmLoopMode::AttackPlusShortLoop: return QStringLiteral("AttackPlusShortLoop");
    case FmLoopMode::PhaseCycleLoop: return QStringLiteral("PhaseCycleLoop");
    case FmLoopMode::ShortLoopWithPhaseEnvelope: return QStringLiteral("ShortLoopWithPhaseEnvelope");
    case FmLoopMode::OneShot: return QStringLiteral("OneShot");
  }
  return QStringLiteral("Unknown");
}

QString detuneModeString(FmDetuneMode m) {
  switch (m) {
    case FmDetuneMode::StripForCleanLoop: return QStringLiteral("StripForCleanLoop");
    case FmDetuneMode::RecordPhaseCycle: return QStringLiteral("RecordPhaseCycle");
    case FmDetuneMode::MimicWithVolumeEnvelope: return QStringLiteral("MimicWithVolumeEnvelope");
    case FmDetuneMode::KeepRaw: return QStringLiteral("KeepRaw");
  }
  return QStringLiteral("Unknown");
}

QString blockAlignString(FmBlockAlignTarget t) {
  switch (t) {
    case FmBlockAlignTarget::Auto: return QStringLiteral("Auto");
    case FmBlockAlignTarget::None: return QStringLiteral("None");
    case FmBlockAlignTarget::SnesBrr16: return QStringLiteral("SnesBrr16");
    case FmBlockAlignTarget::PsxSpu28: return QStringLiteral("PsxSpu28");
  }
  return QStringLiteral("Unknown");
}

QString psgNoiseModeString(PsgNoiseConvertMode m) {
  switch (m) {
    case PsgNoiseConvertMode::SampledLoopedNoise: return QStringLiteral("SampledLoopedNoise");
    case PsgNoiseConvertMode::ToneSample: return QStringLiteral("ToneSample");
    case PsgNoiseConvertMode::HardwareNoiseGenerator: return QStringLiteral("HardwareNoiseGenerator");
  }
  return QStringLiteral("Unknown");
}

QString psgWaveformString(PsgToneWaveform w) {
  switch (w) {
    case PsgToneWaveform::Square50: return QStringLiteral("Square50");
    case PsgToneWaveform::Pulse25: return QStringLiteral("Pulse25");
    case PsgToneWaveform::Pulse12: return QStringLiteral("Pulse12");
    case PsgToneWaveform::Triangle: return QStringLiteral("Triangle");
  }
  return QStringLiteral("Unknown");
}

QJsonObject fmPatchToJson(const akseq::config::FmPatch& patch) {
  QJsonObject obj;
  obj.insert(QStringLiteral("alg"), static_cast<int>(patch.algorithm));
  obj.insert(QStringLiteral("fb"), static_cast<int>(patch.feedback));
  QJsonArray ops;
  for (const auto& op : patch.operators) {
    QJsonObject o;
    o.insert(QStringLiteral("mul"), static_cast<int>(op.mul));
    o.insert(QStringLiteral("dt"), static_cast<int>(op.detune));
    o.insert(QStringLiteral("tl"), static_cast<int>(op.totalLevel));
    o.insert(QStringLiteral("rs"), static_cast<int>(op.rateScaling));
    o.insert(QStringLiteral("ar"), static_cast<int>(op.attackRate));
    o.insert(QStringLiteral("am"), op.amplitudeModulation ? 1 : 0);
    o.insert(QStringLiteral("dr"), static_cast<int>(op.decayRate));
    o.insert(QStringLiteral("sr"), static_cast<int>(op.sustainRate));
    o.insert(QStringLiteral("sl"), static_cast<int>(op.sustainLevel));
    o.insert(QStringLiteral("rr"), static_cast<int>(op.releaseRate));
    o.insert(QStringLiteral("ssg"), static_cast<int>(op.ssgEg));
    ops.push_back(o);
  }
  obj.insert(QStringLiteral("ops"), ops);
  return obj;
}

QJsonObject fmOptionsToJson(const FmBakeOptions& opt) {
  QJsonObject o;
  o.insert(QStringLiteral("loopMode"), loopModeString(opt.loopMode));
  o.insert(QStringLiteral("detuneMode"), detuneModeString(opt.detuneMode));
  o.insert(QStringLiteral("blockAlign"), blockAlignString(opt.blockAlign));
  o.insert(QStringLiteral("sampleRate"), static_cast<int>(opt.sampleRate));
  o.insert(QStringLiteral("decimationFactor"), opt.decimationFactor);
  o.insert(QStringLiteral("oversample"), opt.oversample);
  o.insert(QStringLiteral("loopStartSamples"), opt.loopStartSamples);
  o.insert(QStringLiteral("loopEndSamples"), opt.loopEndSamples);
  o.insert(QStringLiteral("trimStart"), opt.trimStart);
  o.insert(QStringLiteral("trimEnd"), opt.trimEnd);
  o.insert(QStringLiteral("loopCycles"), opt.loopCycles);
  o.insert(QStringLiteral("loopCrossfadeSamples"), opt.loopCrossfadeSamples);
  o.insert(QStringLiteral("maxPhaseCycleMs"), opt.maxPhaseCycleMs);
  o.insert(QStringLiteral("matchAdsr"), opt.matchAdsr);
  o.insert(QStringLiteral("flattenCarrierEnvelope"), opt.flattenCarrierEnvelope);
  o.insert(QStringLiteral("normalizePeak"), opt.normalizePeak);
  o.insert(QStringLiteral("key"), opt.key);
  QJsonArray chord;
  for (int iv : opt.chordIntervals) chord.push_back(iv);
  o.insert(QStringLiteral("chordIntervals"), chord);
  return o;
}

QJsonObject psgOptionsToJson(const PsgBakeOptions& p) {
  QJsonObject o;
  o.insert(QStringLiteral("noiseMode"), psgNoiseModeString(p.noiseMode));
  o.insert(QStringLiteral("toneWaveform"), psgWaveformString(p.toneWaveform));
  o.insert(QStringLiteral("sampleRate"), static_cast<int>(p.sampleRate));
  o.insert(QStringLiteral("loopLengthSamples"), p.loopLengthSamples);
  o.insert(QStringLiteral("useHardwareNoiseGenerator"), p.useHardwareNoiseGenerator);
  o.insert(QStringLiteral("hardwareNoiseClock"), p.hardwareNoiseClock);
  o.insert(QStringLiteral("periodicNoise"), p.periodicNoise);
  o.insert(QStringLiteral("gainPercent"), p.gainPercent);
  return o;
}

QJsonArray diffFmOptions(const FmBakeOptions& base, const FmBakeOptions& cur) {
  QJsonArray changed;
  if (base.loopMode != cur.loopMode) changed.push_back(QStringLiteral("loopMode"));
  if (base.detuneMode != cur.detuneMode) changed.push_back(QStringLiteral("detuneMode"));
  if (base.blockAlign != cur.blockAlign) changed.push_back(QStringLiteral("blockAlign"));
  if (base.sampleRate != cur.sampleRate) changed.push_back(QStringLiteral("sampleRate"));
  if (base.decimationFactor != cur.decimationFactor) changed.push_back(QStringLiteral("decimationFactor"));
  if (base.oversample != cur.oversample) changed.push_back(QStringLiteral("oversample"));
  if (base.loopStartSamples != cur.loopStartSamples) changed.push_back(QStringLiteral("loopStartSamples"));
  if (base.loopEndSamples != cur.loopEndSamples) changed.push_back(QStringLiteral("loopEndSamples"));
  if (base.trimStart != cur.trimStart) changed.push_back(QStringLiteral("trimStart"));
  if (base.trimEnd != cur.trimEnd) changed.push_back(QStringLiteral("trimEnd"));
  if (base.loopCycles != cur.loopCycles) changed.push_back(QStringLiteral("loopCycles"));
  if (base.loopCrossfadeSamples != cur.loopCrossfadeSamples) changed.push_back(QStringLiteral("loopCrossfadeSamples"));
  if (std::abs(base.maxPhaseCycleMs - cur.maxPhaseCycleMs) > 0.5) changed.push_back(QStringLiteral("maxPhaseCycleMs"));
  if (base.matchAdsr != cur.matchAdsr) changed.push_back(QStringLiteral("matchAdsr"));
  if (base.flattenCarrierEnvelope != cur.flattenCarrierEnvelope) changed.push_back(QStringLiteral("flattenCarrierEnvelope"));
  if (base.normalizePeak != cur.normalizePeak) changed.push_back(QStringLiteral("normalizePeak"));
  if (base.key != cur.key) changed.push_back(QStringLiteral("key"));
  auto normChord = [](const std::vector<int>& v) {
    return (v.size() == 1u && v[0] == 0) ? std::vector<int>{} : v;
  };
  if (normChord(base.chordIntervals) != normChord(cur.chordIntervals)) {
    changed.push_back(QStringLiteral("chordIntervals"));
  }
  return changed;
}

QJsonArray diffPsgOptions(const PsgBakeOptions& base, const PsgBakeOptions& cur) {
  QJsonArray changed;
  if (base.noiseMode != cur.noiseMode) changed.push_back(QStringLiteral("noiseMode"));
  if (base.toneWaveform != cur.toneWaveform) changed.push_back(QStringLiteral("toneWaveform"));
  if (base.sampleRate != cur.sampleRate) changed.push_back(QStringLiteral("sampleRate"));
  if (base.loopLengthSamples != cur.loopLengthSamples) changed.push_back(QStringLiteral("loopLengthSamples"));
  if (base.useHardwareNoiseGenerator != cur.useHardwareNoiseGenerator) changed.push_back(QStringLiteral("useHardwareNoiseGenerator"));
  if (base.hardwareNoiseClock != cur.hardwareNoiseClock) changed.push_back(QStringLiteral("hardwareNoiseClock"));
  if (base.periodicNoise != cur.periodicNoise) changed.push_back(QStringLiteral("periodicNoise"));
  if (base.gainPercent != cur.gainPercent) changed.push_back(QStringLiteral("gainPercent"));
  return changed;
}
#endif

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

class FmLoopLockButton final : public QPushButton {
 public:
  FmLoopLockButton(const Theme& theme, QWidget* topAnchor, QWidget* bottomAnchor,
                   QWidget* parent = nullptr)
      : QPushButton(parent),
        theme_(theme),
        topAnchor_(topAnchor),
        bottomAnchor_(bottomAnchor) {
    setObjectName(QStringLiteral("fmLoopLockBtn"));
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFixedWidth(28);
    setMinimumHeight(56);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    setFocusPolicy(Qt::NoFocus);
    setToolTip(locText("fm2smp.lockLoopTip"));
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const bool active = isChecked() && isEnabled();
    const double h = static_cast<double>(height());
    double topY = h * 0.25;
    double botY = h * 0.75;
    if (topAnchor_ && bottomAnchor_) {
      const QPoint tc = mapFromGlobal(topAnchor_->mapToGlobal(topAnchor_->rect().center()));
      const QPoint bc = mapFromGlobal(bottomAnchor_->mapToGlobal(bottomAnchor_->rect().center()));
      topY = std::clamp(static_cast<double>(tc.y()), 4.0, h * 0.45);
      botY = std::clamp(static_cast<double>(bc.y()), h * 0.55, h - 4.0);
    }
    const double cy = 0.5 * (topY + botY);
    const double cx = 16.0;
    const QRectF pill(cx - 11.0, cy - 11.0, 22.0, 22.0);

    // Curved bracket arms anchored to the exact centers of Loop Start and Loop End spinboxes.
    QColor linkColor = active ? theme_.accent : theme_.textDim;
    if (!active) linkColor.setAlpha(isEnabled() ? 150 : 70);
    p.setPen(QPen(linkColor, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);

    const double rTop = std::clamp(pill.top() - topY, 1.5, 4.5);
    QPainterPath topArm;
    topArm.moveTo(1.0, topY);
    topArm.lineTo(cx - rTop, topY);
    topArm.quadTo(cx, topY, cx, topY + rTop);
    topArm.lineTo(cx, pill.top());
    p.drawPath(topArm);

    const double rBot = std::clamp(botY - pill.bottom(), 1.5, 4.5);
    QPainterPath botArm;
    botArm.moveTo(1.0, botY);
    botArm.lineTo(cx - rBot, botY);
    botArm.quadTo(cx, botY, cx, botY - rBot);
    botArm.lineTo(cx, pill.bottom());
    p.drawPath(botArm);

    // Toggle pill background & border.
    if (active) {
      QColor fill = theme_.accent;
      fill.setAlpha(42);
      p.setBrush(fill);
      p.setPen(QPen(theme_.accent, 1.2));
    } else {
      p.setBrush((underMouse() && isEnabled()) ? theme_.panelAltBg : theme_.panelBg);
      p.setPen(QPen(theme_.border, 1.0));
    }
    p.drawRoundedRect(pill, 4.0, 4.0);

    // Vector padlock glyph centered inside the pill.
    const QColor glyph = !isEnabled() ? theme_.border
                         : isChecked() ? theme_.accent
                                       : theme_.textDim;
    const double gx = pill.center().x();
    const double gy = pill.center().y();

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(glyph, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath shackle;
    if (isChecked()) {
      shackle.moveTo(gx - 3.0, gy - 0.5);
      shackle.lineTo(gx - 3.0, gy - 3.5);
      shackle.arcTo(QRectF(gx - 3.0, gy - 6.5, 6.0, 6.0), 180.0, -180.0);
      shackle.lineTo(gx + 3.0, gy - 0.5);
    } else {
      shackle.moveTo(gx - 3.0, gy - 0.5);
      shackle.lineTo(gx - 3.0, gy - 4.5);
      shackle.arcTo(QRectF(gx - 3.0, gy - 7.5, 6.0, 6.0), 180.0, -180.0);
      shackle.lineTo(gx + 3.0, gy - 3.0);
    }
    p.drawPath(shackle);

    p.setPen(Qt::NoPen);
    p.setBrush(glyph);
    p.drawRoundedRect(QRectF(gx - 5.0, gy - 0.5, 10.0, 7.5), 1.5, 1.5);

    p.setBrush(theme_.windowBg);
    p.drawRoundedRect(QRectF(gx - 1.0, gy + 2.0, 2.0, 2.5), 1.0, 1.0);
  }

 private:
  Theme theme_;
  QPointer<QWidget> topAnchor_;
  QPointer<QWidget> bottomAnchor_;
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

  std::function<void(int samples)> onLoopStartDraggedSample;
  std::function<void(int samples)> onLoopEndDraggedSample;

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
    if (!hasData_ || pcm_.empty()) return;
    const double innerW = std::max(1.0, static_cast<double>(width() - 12));
    const double frac = std::clamp((xPos - 6.0) / innerW, 0.0, 1.0);
    const int smp = static_cast<int>(std::lround(frac * static_cast<double>(pcm_.size())));
    if (dragTarget_ == DragTarget::End) {
      if (onLoopEndDraggedSample) onLoopEndDraggedSample(smp);
    } else if (dragTarget_ == DragTarget::Start) {
      if (onLoopStartDraggedSample) onLoopStartDraggedSample(smp);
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
      sequence_(sequence),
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
  stopSongPreview();
  if (stopAudition_) stopAudition_();
}

void FmToSampleDialog::setPreviewSongCallback(PreviewSongFn cb) {
  previewSong_ = std::move(cb);
  if (previewSongBtn_ != nullptr) {
    previewSongBtn_->setVisible(sequence_ != nullptr && previewSong_ != nullptr);
  }
}

void FmToSampleDialog::stopSongPreview() {
  if (previewRefreshTimer_ != nullptr) previewRefreshTimer_->stop();
  if (!songPreviewPlaying_) return;
  songPreviewPlaying_ = false;
  if (stopPreviewSong_) stopPreviewSong_();
  if (previewSongBtn_ != nullptr) {
    setModalSongPreviewButtonState(previewSongBtn_, theme_, false, locText("modal.previewSong"),
                                   locText("modal.stopPreview"));
  }
}

void FmToSampleDialog::scheduleSongPreviewRefresh() {
  if (!songPreviewPlaying_ || !previewSong_ || previewRefreshTimer_ == nullptr) return;
  previewRefreshTimer_->start(180);
}

void FmToSampleDialog::toggleSongPreview() {
  if (songPreviewPlaying_) {
    stopSongPreview();
    return;
  }
  if (!previewSong_) return;
  if (stopAudition_) stopAudition_();
  songPreviewPlaying_ = true;
  if (previewSongBtn_ != nullptr) {
    setModalSongPreviewButtonState(previewSongBtn_, theme_, true, locText("modal.previewSong"),
                                   locText("modal.stopPreview"));
  }
  previewSong_(plan_);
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

  akaoLegatoCheck_ = new QCheckBox(locText("fm2smp.akaoLegato"), this);
  akaoLegatoCheck_->setToolTip(locText("fm2smp.akaoLegatoTip"));
  akaoLegatoCheck_->setObjectName(QStringLiteral("fmAkaoLegatoCheck"));
  akaoLegatoCheck_->setChecked(plan_.enableAkaoLegatoMode);
  akaoLegatoCheck_->setVisible(isAkaoLegatoDriverId(plan_.targetDriverId));
  connect(akaoLegatoCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    plan_.enableAkaoLegatoMode = checked;
    scheduleSongPreviewRefresh();
  });
  toolbar->addWidget(akaoLegatoCheck_);

#if AKSEQ_FM_PRESET_TRAINER
  trainPresetCheck_ = new QCheckBox(locText("fm2smp.trainPreset"), this);
  trainPresetCheck_->setToolTip(locText("fm2smp.trainPresetTip"));
  trainPresetCheck_->setObjectName(QStringLiteral("fmTrainPresetCheck"));
  toolbar->addWidget(trainPresetCheck_);

  trainSaveBtn_ = new QPushButton(locText("fm2smp.trainSave"), this);
  trainSaveBtn_->setObjectName(QStringLiteral("fmTrainSaveBtn"));
  trainSaveBtn_->setVisible(false);
  toolbar->addWidget(trainSaveBtn_);

  connect(trainPresetCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    trainSaveBtn_->setVisible(checked);
    if (checked) {
      resetTrainingBaseline(QStringLiteral("training_enabled"));
      const QString presetName = presetCombo_->currentText();
      diagnosticLabel_->setText(
          QStringLiteral("[Diagnostic] Training preset '%1' -> %2")
              .arg(presetName, resolveTrainingLogPath()));
    } else if (diagnosticLabel_) {
      diagnosticLabel_->clear();
    }
  });
  connect(presetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
    if (trainPresetCheck_ && trainPresetCheck_->isChecked()) {
      const auto preset = static_cast<FmConversionPreset>(presetCombo_->currentData().toInt());
      recordTrainAction(-1, QStringLiteral("preset_selected"), presetIdString(preset));
      diagnosticLabel_->setText(
          QStringLiteral("[Diagnostic] Training preset '%1' -> %2")
              .arg(presetCombo_->currentText(), resolveTrainingLogPath()));
    }
  });
  connect(trainSaveBtn_, &QPushButton::clicked, this, [this]() {
    QString savedPath;
    if (saveTrainingLogEntry({}, &savedPath)) {
      diagnosticLabel_->setText(
          QStringLiteral("[Diagnostic] Saved training log (%1 actions) -> %2")
              .arg(trainActionLog_.size())
              .arg(savedPath));
    } else {
      diagnosticLabel_->setText(QStringLiteral("[Diagnostic] Failed to save training log"));
    }
  });
#endif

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
  waveform_->onLoopStartDraggedSample = [this](int smp) {
    if (syncLock_ || selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(cachedBakes_.size())) return;
    const auto& baked = cachedBakes_[static_cast<std::size_t>(selectedIndex_)];
    const auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
    if (item.sourceKind != GenesisInstrumentSourceKind::Fm) return;
    const unsigned effRate = std::clamp<unsigned>(
        item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
        4000u, 48000u);
    const double rateScale = (baked.sampleRate > 0u)
                                 ? (static_cast<double>(effRate) / static_cast<double>(baked.sampleRate))
                                 : 1.0;
    const int baseOffset = (item.options.trimStart && baked.untrimmedLoopStart > 0u)
                               ? static_cast<int>(baked.untrimmedLoopStart)
                               : 0;
    const int absSmp = std::clamp(baseOffset + static_cast<int>(std::lround(smp * rateScale)),
                                  0, loopStartSpin_->maximum());
    applyLoopStartChange(absSmp);
  };
  waveform_->onLoopEndDraggedSample = [this](int smp) {
    if (syncLock_ || selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(cachedBakes_.size())) return;
    const auto& baked = cachedBakes_[static_cast<std::size_t>(selectedIndex_)];
    const auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
    if (item.sourceKind != GenesisInstrumentSourceKind::Fm) return;
    const unsigned effRate = std::clamp<unsigned>(
        item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
        4000u, 48000u);
    const double rateScale = (baked.sampleRate > 0u)
                                 ? (static_cast<double>(effRate) / static_cast<double>(baked.sampleRate))
                                 : 1.0;
    const int baseOffset = (item.options.trimStart && baked.untrimmedLoopStart > 0u)
                               ? static_cast<int>(baked.untrimmedLoopStart)
                               : 0;
    const int mappedSmp = baseOffset + static_cast<int>(std::lround(smp * rateScale));
    const bool locked = loopLockBtn_ && loopLockBtn_->isChecked();
    const int absSmp = locked
                           ? std::clamp(mappedSmp, 1, loopEndSpin_->maximum())
                           : std::clamp(std::max(mappedSmp, loopStartSpin_->value() + 8),
                                        0, loopEndSpin_->maximum());
    applyLoopEndChange(absSmp);
  };
  right->addWidget(waveform_);

  auto* statsRow = new QHBoxLayout();
  statsLabel_ = new QLabel(rightFrame);
  statsLabel_->setWordWrap(true);
  statsRow->addWidget(statsLabel_, 1);

  playOrigBtn_ = makeModalPlayButton(theme_, locText("fm2smp.playOrig"), locText("fm2smp.playOrig"),
                                     rightFrame);
  playConvBtn_ = makeModalPlayButton(theme_, locText("fm2smp.playConv"), locText("fm2smp.playConv"),
                                     rightFrame);
  stopBtn_ = makeModalStopButton(theme_, locText("fm2smp.stop"), rightFrame, 30);
  connect(playOrigBtn_, &QToolButton::clicked, this, [this]() {
    if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(plan_.items.size())) return;
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(selectedIndex_, QStringLiteral("play_orig"), QStringLiteral("clicked"));
#endif
    if (auditionOriginal_) {
      stopSongPreview();
      const auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
      auditionOriginal_(item.rowIndex,
                        item.sourceKind == GenesisInstrumentSourceKind::Fm ? item.options.key : item.suggestedRootKey,
                        item.options.chordIntervals);
    }
  });
  connect(playConvBtn_, &QToolButton::clicked, this, [this]() {
    if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(cachedBakes_.size())) return;
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(selectedIndex_, QStringLiteral("play_conv"), QStringLiteral("clicked"));
#endif
    if (auditionConverted_) {
      stopSongPreview();
      const auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
      const bool useNoisePitch = item.sourceKind == GenesisInstrumentSourceKind::PsgNoise &&
                                 item.psgOptions.noiseMode == PsgNoiseConvertMode::SampledLoopedNoise &&
                                 !item.psgOptions.useHardwareNoiseGenerator;
      const int key = (item.sourceKind == GenesisInstrumentSourceKind::Fm)
                          ? item.options.key
                          : (useNoisePitch ? item.suggestedRootKey
                                           : cachedBakes_[static_cast<std::size_t>(selectedIndex_)].rootKey);
      auditionConverted_(cachedBakes_[static_cast<std::size_t>(selectedIndex_)], key);
    }
  });
  connect(stopBtn_, &QToolButton::clicked, this, [this]() {
    if (stopAudition_) stopAudition_();
  });
  statsRow->addWidget(playOrigBtn_);
  statsRow->addWidget(playConvBtn_);
  statsRow->addWidget(stopBtn_);
  right->addLayout(statsRow);

  const auto onAnyChange = [this]() {
    if (!syncLock_ && selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  };

  controlsStack_ = new QStackedWidget(rightFrame);

  // =========================================================================
  // Page 0: FM Controls
  // =========================================================================
  auto* fmPage = new QWidget(controlsStack_);
  auto* fmVbox = new QVBoxLayout(fmPage);
  fmVbox->setContentsMargins(0, 0, 0, 0);
  fmVbox->setSpacing(6);

  // Equal-width Loop Start / Loop End bar grid
  auto* loopGrid = new QGridLayout();
  loopGrid->setHorizontalSpacing(6);
  loopGrid->setVerticalSpacing(5);

  auto* startLabel = new QLabel(locText("fm2smp.loopStart"), fmPage);
  auto* endLabel = new QLabel(locText("fm2smp.loopEnd"), fmPage);
  const int lblW = std::max(startLabel->sizeHint().width(), endLabel->sizeHint().width()) + 4;
  startLabel->setMinimumWidth(lblW);
  endLabel->setMinimumWidth(lblW);

  loopStartSlider_ = new QSlider(Qt::Horizontal, fmPage);
  loopStartSlider_->setRange(0, 65536);
  loopStartSpin_ = new QSpinBox(fmPage);
  loopStartSpin_->setRange(0, 65536);
  loopStartSpin_->setSingleStep(16);
  loopStartSpin_->setSuffix(QStringLiteral(" smp"));
  loopStartSpin_->setMinimumWidth(90);

  trimBeforeCheck_ = new QCheckBox(locText("fm2smp.trimBefore"), fmPage);
  trimAfterCheck_ = new QCheckBox(locText("fm2smp.trimAfter"), fmPage);
  trimAfterCheck_->setChecked(true);
  const int chkW = std::max(trimBeforeCheck_->sizeHint().width(), trimAfterCheck_->sizeHint().width()) + 4;
  trimBeforeCheck_->setMinimumWidth(chkW);
  trimAfterCheck_->setMinimumWidth(chkW);

  autoShortBtn_ = new QPushButton(locText("fm2smp.autoShortLoop"), fmPage);
  autoLongBtn_ = new QPushButton(locText("fm2smp.autoLongLoop"), fmPage);
  const int autoBtnW = std::max({autoShortBtn_->sizeHint().width(), autoLongBtn_->sizeHint().width(), 120});
  autoShortBtn_->setMinimumWidth(autoBtnW);
  autoLongBtn_->setMinimumWidth(autoBtnW);

  loopEndSlider_ = new QSlider(Qt::Horizontal, fmPage);
  loopEndSlider_->setRange(0, 65536);
  loopEndSpin_ = new QSpinBox(fmPage);
  loopEndSpin_->setRange(0, 65536);
  loopEndSpin_->setSingleStep(16);
  loopEndSpin_->setSuffix(QStringLiteral(" smp"));
  loopEndSpin_->setSpecialValueText(locText("fm2smp.loopEndAuto"));
  loopEndSpin_->setMinimumWidth(90);

  loopLockBtn_ = new FmLoopLockButton(theme_, loopStartSpin_, loopEndSpin_, fmPage);

  connect(loopStartSlider_, &QSlider::valueChanged, this, [this](int val) {
    applyLoopStartChange(val);
  });
  connect(loopStartSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
    applyLoopStartChange(val);
  });
  connect(loopEndSlider_, &QSlider::valueChanged, this, [this](int val) {
    applyLoopEndChange(val);
  });
  connect(loopEndSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
    applyLoopEndChange(val);
  });
  connect(loopLockBtn_, &QPushButton::toggled, this, [this](bool checked) {
#if AKSEQ_FM_PRESET_TRAINER
    if (!syncLock_ && selectedIndex_ >= 0) {
      recordTrainAction(selectedIndex_, QStringLiteral("loop_lock"),
                        checked ? QStringLiteral("on") : QStringLiteral("off"));
    }
#endif
    if (!checked || syncLock_ || selectedIndex_ < 0 ||
        selectedIndex_ >= static_cast<int>(plan_.items.size())) {
      return;
    }
    const int curStart = loopStartSpin_->value();
    const int curEnd = (loopEndSpin_->value() > 0)
                           ? loopEndSpin_->value()
                           : resolvedCurrentLoopEnd(selectedIndex_);
    lockedLoopSpan_ = std::max(4, curEnd - curStart);
    lastLoopStart_ = curStart;
    lastLoopEnd_ = curStart + lockedLoopSpan_;
    if (loopEndSpin_->value() == 0) {
      const int maxSmp = std::max(loopEndSpin_->maximum(), lastLoopEnd_);
      sliderMaxSamples_ = std::max(sliderMaxSamples_, maxSmp);
      if (loopStartSlider_->maximum() != sliderMaxSamples_) {
        QSignalBlocker b1(loopStartSlider_);
        QSignalBlocker b2(loopStartSpin_);
        QSignalBlocker b3(loopEndSlider_);
        QSignalBlocker b4(loopEndSpin_);
        loopStartSlider_->setRange(0, sliderMaxSamples_);
        loopStartSpin_->setRange(0, sliderMaxSamples_);
        loopEndSlider_->setRange(0, sliderMaxSamples_);
        loopEndSpin_->setRange(0, sliderMaxSamples_);
      }
      {
        QSignalBlocker b1(loopEndSlider_);
        QSignalBlocker b2(loopEndSpin_);
        loopEndSlider_->setValue(lastLoopEnd_);
        loopEndSpin_->setValue(lastLoopEnd_);
      }
      auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
      if (item.sourceKind == GenesisInstrumentSourceKind::Fm) {
        const unsigned effRate = std::clamp<unsigned>(
            item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
            4000u, 48000u);
        item.options.loopEndSamples = lastLoopEnd_;
        item.options.loopEndMs =
            (static_cast<double>(lastLoopEnd_) / static_cast<double>(effRate)) * 1000.0;
      }
    }
  });
  connect(trimBeforeCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(trimAfterCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(autoShortBtn_, &QPushButton::clicked, this, [this]() {
    onAutoFindLoop(FmAutoLoopKind::ShortLoop);
  });
  connect(autoLongBtn_, &QPushButton::clicked, this, [this]() {
    onAutoFindLoop(FmAutoLoopKind::LongLoop);
  });

  loopGrid->addWidget(startLabel, 0, 0);
  loopGrid->addWidget(loopStartSlider_, 0, 1);
  loopGrid->addWidget(loopStartSpin_, 0, 2);
  loopGrid->addWidget(loopLockBtn_, 0, 3, 2, 1);
  loopGrid->addWidget(trimBeforeCheck_, 0, 4);
  loopGrid->addWidget(autoShortBtn_, 0, 5);

  loopGrid->addWidget(endLabel, 1, 0);
  loopGrid->addWidget(loopEndSlider_, 1, 1);
  loopGrid->addWidget(loopEndSpin_, 1, 2);
  loopGrid->addWidget(trimAfterCheck_, 1, 4);
  loopGrid->addWidget(autoLongBtn_, 1, 5);
  loopGrid->setColumnStretch(1, 1);
  fmVbox->addLayout(loopGrid);

  // Compact parameter grid
  auto* grid = new QGridLayout();
  grid->setHorizontalSpacing(10);
  grid->setVerticalSpacing(5);

  // Row 0: Loop Mode + Loop Cycles + Crossfade
  grid->addWidget(new QLabel(locText("fm2smp.loopMode"), fmPage), 0, 0);
  loopModeCombo_ = new QComboBox(fmPage);
  loopModeCombo_->addItem(locText("fm2smp.mode.short"), static_cast<int>(FmLoopMode::AttackPlusShortLoop));
  loopModeCombo_->addItem(locText("fm2smp.mode.phase"), static_cast<int>(FmLoopMode::PhaseCycleLoop));
  loopModeCombo_->addItem(locText("fm2smp.mode.phaseEnv"), static_cast<int>(FmLoopMode::ShortLoopWithPhaseEnvelope));
  loopModeCombo_->addItem(locText("fm2smp.mode.oneShot"), static_cast<int>(FmLoopMode::OneShot));
  connect(loopModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(loopModeCombo_, 0, 1);

  grid->addWidget(new QLabel(locText("fm2smp.loopCycles"), fmPage), 0, 2);
  auto* cycleRow = new QHBoxLayout();
  cycleRow->setSpacing(6);
  loopCyclesSpin_ = new QSpinBox(fmPage);
  loopCyclesSpin_->setRange(1, 16);
  connect(loopCyclesSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int) {
    if (syncLock_ || selectedIndex_ < 0) return;
    {
      QSignalBlocker b1(loopEndSpin_);
      QSignalBlocker b2(loopEndSlider_);
      loopEndSpin_->setValue(0);
      loopEndSlider_->setValue(0);
    }
    readControlsIntoItem(selectedIndex_);
    if (selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(cachedBakes_.size())) {
      const auto& baked = cachedBakes_[static_cast<std::size_t>(selectedIndex_)];
      auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
      if (item.sourceKind == GenesisInstrumentSourceKind::Fm &&
          item.options.loopEndSamples <= 0 && baked.looped &&
          baked.untrimmedLoopEnd > baked.untrimmedLoopStart) {
        item.options.loopEndSamples = static_cast<std::int32_t>(baked.untrimmedLoopEnd);
        const unsigned effRate = std::clamp<unsigned>(
            item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
            4000u, 48000u);
        item.options.loopEndMs =
            (static_cast<double>(item.options.loopEndSamples) / static_cast<double>(effRate)) * 1000.0;
        syncControlsFromItem(selectedIndex_);
      }
    }
  });
  cycleRow->addWidget(loopCyclesSpin_);
  cycleRow->addWidget(new QLabel(locText("fm2smp.crossfade"), fmPage));
  crossfadeSpin_ = new QSpinBox(fmPage);
  crossfadeSpin_->setRange(0, 64);
  crossfadeSpin_->setSuffix(QStringLiteral(" smp"));
  connect(crossfadeSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  cycleRow->addWidget(crossfadeSpin_);
  grid->addLayout(cycleRow, 0, 3);

  // Row 1: Base Rate + Decimation
  grid->addWidget(new QLabel(locText("fm2smp.baseRate"), fmPage), 1, 0);
  baseRateCombo_ = new QComboBox(fmPage);
  for (unsigned r : kBaseRates) {
    baseRateCombo_->addItem(QStringLiteral("%1 Hz").arg(r), r);
  }
  connect(baseRateCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(baseRateCombo_, 1, 1);

  grid->addWidget(new QLabel(locText("fm2smp.decimation"), fmPage), 1, 2);
  auto* decimRow = new QHBoxLayout();
  decimRow->setSpacing(6);
  decimationCombo_ = new QComboBox(fmPage);
  for (int d = 1; d <= 4; ++d) decimationCombo_->addItem(QStringLiteral("%1x").arg(d), d);
  connect(decimationCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  decimRow->addWidget(decimationCombo_);
  effRateLabel_ = new QLabel(fmPage);
  decimRow->addWidget(effRateLabel_, 1);
  grid->addLayout(decimRow, 1, 3);

  // Row 2: Oversample + Block Align
  grid->addWidget(new QLabel(locText("fm2smp.oversample"), fmPage), 2, 0);
  oversampleCombo_ = new QComboBox(fmPage);
  for (int os : kOversampleOptions) oversampleCombo_->addItem(QStringLiteral("%1x").arg(os), os);
  connect(oversampleCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(oversampleCombo_, 2, 1);

  grid->addWidget(new QLabel(locText("fm2smp.blockAlign"), fmPage), 2, 2);
  blockAlignCombo_ = new QComboBox(fmPage);
  blockAlignCombo_->addItem(locText("fm2smp.align.auto"), static_cast<int>(FmBlockAlignTarget::Auto));
  blockAlignCombo_->addItem(locText("fm2smp.align.brr"), static_cast<int>(FmBlockAlignTarget::SnesBrr16));
  blockAlignCombo_->addItem(locText("fm2smp.align.spu"), static_cast<int>(FmBlockAlignTarget::PsxSpu28));
  blockAlignCombo_->addItem(locText("fm2smp.align.none"), static_cast<int>(FmBlockAlignTarget::None));
  connect(blockAlignCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(blockAlignCombo_, 2, 3);

  // Row 3: Detune Handling + Max Phase Cycle
  grid->addWidget(new QLabel(locText("fm2smp.detuneMode"), fmPage), 3, 0);
  detuneModeCombo_ = new QComboBox(fmPage);
  detuneModeCombo_->addItem(locText("fm2smp.detune.strip"), static_cast<int>(FmDetuneMode::StripForCleanLoop));
  detuneModeCombo_->addItem(locText("fm2smp.detune.record"), static_cast<int>(FmDetuneMode::RecordPhaseCycle));
  detuneModeCombo_->addItem(locText("fm2smp.detune.mimic"), static_cast<int>(FmDetuneMode::MimicWithVolumeEnvelope));
  detuneModeCombo_->addItem(locText("fm2smp.detune.raw"), static_cast<int>(FmDetuneMode::KeepRaw));
  connect(detuneModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(detuneModeCombo_, 3, 1);

  grid->addWidget(new QLabel(locText("fm2smp.maxPhase"), fmPage), 3, 2);
  maxPhaseSpin_ = new QSpinBox(fmPage);
  maxPhaseSpin_->setRange(50, 4000);
  maxPhaseSpin_->setSingleStep(25);
  maxPhaseSpin_->setSuffix(QStringLiteral(" ms"));
  connect(maxPhaseSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  grid->addWidget(maxPhaseSpin_, 3, 3);

  // Row 4: ADSR & normalization flags
  auto* flagRow = new QHBoxLayout();
  flagRow->setSpacing(12);
  matchAdsrCheck_ = new QCheckBox(locText("fm2smp.matchAdsr"), fmPage);
  flattenCarrierCheck_ = new QCheckBox(locText("fm2smp.flattenCarrier"), fmPage);
  normalizeCheck_ = new QCheckBox(locText("fm2smp.normalize"), fmPage);
  drumLoopDecayCheck_ = new QCheckBox(locText("fm2smp.drumLoopDecay"), fmPage);
  connect(matchAdsrCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(flattenCarrierCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(normalizeCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  connect(drumLoopDecayCheck_, &QCheckBox::toggled, this, [onAnyChange](bool) { onAnyChange(); });
  flagRow->addWidget(matchAdsrCheck_);
  flagRow->addWidget(flattenCarrierCheck_);
  flagRow->addWidget(normalizeCheck_);
  flagRow->addWidget(drumLoopDecayCheck_);
  flagRow->addStretch(1);
  grid->addLayout(flagRow, 4, 0, 1, 4);

  // Row 5: Chord sampling
  grid->addWidget(new QLabel(locText("fm2smp.chordPreset"), fmPage), 5, 0);
  chordPresetCombo_ = new QComboBox(fmPage);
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
  grid->addWidget(chordPresetCombo_, 5, 1);

  grid->addWidget(new QLabel(locText("fm2smp.chordIntervals"), fmPage), 5, 2);
  auto* chordRow = new QHBoxLayout();
  chordRow->setSpacing(6);
  chordIntervalsEdit_ = new QLineEdit(fmPage);
  chordIntervalsEdit_->setPlaceholderText(QStringLiteral("0, 4, 7"));
  connect(chordIntervalsEdit_, &QLineEdit::editingFinished, this, [this]() {
    if (syncLock_ || selectedIndex_ < 0) return;
    readControlsIntoItem(selectedIndex_);
  });
  chordRow->addWidget(chordIntervalsEdit_, 1);
  chordRow->addWidget(new QLabel(locText("fm2smp.rootKey"), fmPage));
  rootKeySpin_ = new QSpinBox(fmPage);
  rootKeySpin_->setRange(24, 96);
  connect(rootKeySpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  chordRow->addWidget(rootKeySpin_);
  grid->addLayout(chordRow, 5, 3);

  // Row 6: Multi-sample split keys
  grid->addWidget(new QLabel(locText("fm2smp.multiSampleKeys"), fmPage), 6, 0);
  multiSampleEdit_ = new QLineEdit(fmPage);
  multiSampleEdit_->setPlaceholderText(locText("fm2smp.multiSamplePlaceholder"));
  connect(multiSampleEdit_, &QLineEdit::editingFinished, this, [this]() {
    if (syncLock_ || selectedIndex_ < 0) return;
    readControlsIntoItem(selectedIndex_);
  });
  grid->addWidget(multiSampleEdit_, 6, 1, 1, 2);
  playedRangeLabel_ = new QLabel(fmPage);
  grid->addWidget(playedRangeLabel_, 6, 3);

  grid->setColumnStretch(1, 1);
  grid->setColumnStretch(3, 1);
  fmVbox->addLayout(grid);

  chordCostLabel_ = new QLabel(fmPage);
  chordCostLabel_->setWordWrap(true);
  fmVbox->addWidget(chordCostLabel_);
  fmVbox->addStretch(1);
  controlsStack_->addWidget(fmPage);

  // =========================================================================
  // Page 1: PSG / PSG Noise Controls
  // =========================================================================
  auto* psgPage = new QWidget(controlsStack_);
  auto* psgVbox = new QVBoxLayout(psgPage);
  psgVbox->setContentsMargins(0, 4, 0, 0);
  psgVbox->setSpacing(8);

  auto* psgBox = new QGroupBox(locText("fm2smp.psg.section"), psgPage);
  auto* psgGrid = new QGridLayout(psgBox);
  psgGrid->setHorizontalSpacing(10);
  psgGrid->setVerticalSpacing(8);

  psgNoiseModeLabel_ = new QLabel(locText("fm2smp.psg.noiseMode"), psgBox);
  psgNoiseModeCombo_ = new QComboBox(psgBox);
  psgNoiseModeCombo_->addItem(locText("fm2smp.psg.noiseSampled"), static_cast<int>(PsgNoiseConvertMode::SampledLoopedNoise));
  psgNoiseModeCombo_->addItem(locText("fm2smp.psg.noiseTone"), static_cast<int>(PsgNoiseConvertMode::ToneSample));
  psgNoiseModeCombo_->addItem(locText("fm2smp.psg.noiseHw"), static_cast<int>(PsgNoiseConvertMode::HardwareNoiseGenerator));
  connect(psgNoiseModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
    if (syncLock_ || selectedIndex_ < 0) return;
    const auto mode = static_cast<PsgNoiseConvertMode>(psgNoiseModeCombo_->currentData().toInt());
    QSignalBlocker b(psgHwNoiseCheck_);
    psgHwNoiseCheck_->setChecked(mode == PsgNoiseConvertMode::HardwareNoiseGenerator);
    readControlsIntoItem(selectedIndex_);
  });
  psgGrid->addWidget(psgNoiseModeLabel_, 0, 0);
  psgGrid->addWidget(psgNoiseModeCombo_, 0, 1, 1, 3);

  psgHwNoiseCheck_ = new QCheckBox(locText("fm2smp.psg.hwNoiseToggle"), psgBox);
  connect(psgHwNoiseCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    if (syncLock_ || selectedIndex_ < 0) return;
    QSignalBlocker b(psgNoiseModeCombo_);
    if (checked) {
      setComboByIntData(psgNoiseModeCombo_, static_cast<int>(PsgNoiseConvertMode::HardwareNoiseGenerator));
    } else if (static_cast<PsgNoiseConvertMode>(psgNoiseModeCombo_->currentData().toInt()) ==
               PsgNoiseConvertMode::HardwareNoiseGenerator) {
      setComboByIntData(psgNoiseModeCombo_, static_cast<int>(PsgNoiseConvertMode::SampledLoopedNoise));
    }
    readControlsIntoItem(selectedIndex_);
  });
  psgGrid->addWidget(psgHwNoiseCheck_, 1, 0, 1, 4);

  psgHwClockLabel_ = new QLabel(locText("fm2smp.psg.hwNoiseClock"), psgBox);
  auto* hwClkRow = new QHBoxLayout();
  hwClkRow->setSpacing(8);
  psgHwClockSlider_ = new QSlider(Qt::Horizontal, psgBox);
  psgHwClockSlider_->setRange(0, 31);
  psgHwClockSpin_ = new QSpinBox(psgBox);
  psgHwClockSpin_->setRange(0, 31);
  psgHwClockSpin_->setMinimumWidth(64);
  psgHwClockHzLabel_ = new QLabel(psgBox);
  psgHwClockHzLabel_->setMinimumWidth(200);
  connect(psgHwClockSlider_, &QSlider::valueChanged, this, [this](int val) {
    if (syncLock_) return;
    QSignalBlocker b(psgHwClockSpin_);
    psgHwClockSpin_->setValue(val);
    if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  });
  connect(psgHwClockSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int val) {
    if (syncLock_) return;
    QSignalBlocker b(psgHwClockSlider_);
    psgHwClockSlider_->setValue(val);
    if (selectedIndex_ >= 0) readControlsIntoItem(selectedIndex_);
  });
  hwClkRow->addWidget(psgHwClockSlider_, 1);
  hwClkRow->addWidget(psgHwClockSpin_);
  hwClkRow->addWidget(psgHwClockHzLabel_);
  psgGrid->addWidget(psgHwClockLabel_, 2, 0);
  psgGrid->addLayout(hwClkRow, 2, 1, 1, 3);

  psgNoiseCharLabel_ = new QLabel(locText("fm2smp.psg.noiseType"), psgBox);
  psgNoiseCharCombo_ = new QComboBox(psgBox);
  psgNoiseCharCombo_->addItem(locText("fm2smp.psg.noiseWhite"), 0);
  psgNoiseCharCombo_->addItem(locText("fm2smp.psg.noisePeriodic"), 1);
  connect(psgNoiseCharCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  psgGrid->addWidget(psgNoiseCharLabel_, 3, 0);
  psgGrid->addWidget(psgNoiseCharCombo_, 3, 1);

  psgToneWaveLabel_ = new QLabel(locText("fm2smp.psg.waveform"), psgBox);
  psgToneWaveCombo_ = new QComboBox(psgBox);
  psgToneWaveCombo_->addItem(locText("fm2smp.psg.waveSquare50"), static_cast<int>(PsgToneWaveform::Square50));
  psgToneWaveCombo_->addItem(locText("fm2smp.psg.wavePulse25"), static_cast<int>(PsgToneWaveform::Pulse25));
  psgToneWaveCombo_->addItem(locText("fm2smp.psg.wavePulse12"), static_cast<int>(PsgToneWaveform::Pulse12));
  psgToneWaveCombo_->addItem(locText("fm2smp.psg.waveTriangle"), static_cast<int>(PsgToneWaveform::Triangle));
  connect(psgToneWaveCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  psgGrid->addWidget(psgToneWaveLabel_, 3, 2);
  psgGrid->addWidget(psgToneWaveCombo_, 3, 3);

  psgGrid->addWidget(new QLabel(locText("fm2smp.baseRate"), psgBox), 4, 0);
  psgSampleRateCombo_ = new QComboBox(psgBox);
  for (unsigned r : kBaseRates) {
    psgSampleRateCombo_->addItem(QStringLiteral("%1 Hz").arg(r), r);
  }
  connect(psgSampleRateCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [onAnyChange](int) { onAnyChange(); });
  psgGrid->addWidget(psgSampleRateCombo_, 4, 1);

  psgGrid->addWidget(new QLabel(locText("fm2smp.psg.loopLength"), psgBox), 4, 2);
  psgLoopLenSpin_ = new QSpinBox(psgBox);
  psgLoopLenSpin_->setRange(16, 16384);
  psgLoopLenSpin_->setSingleStep(16);
  psgLoopLenSpin_->setSuffix(QStringLiteral(" smp"));
  connect(psgLoopLenSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  psgGrid->addWidget(psgLoopLenSpin_, 4, 3);

  psgGrid->addWidget(new QLabel(locText("fm2smp.psg.gain"), psgBox), 5, 0);
  psgGainSpin_ = new QSpinBox(psgBox);
  psgGainSpin_->setRange(5, 100);
  psgGainSpin_->setSuffix(QStringLiteral(" %"));
  connect(psgGainSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [onAnyChange](int) { onAnyChange(); });
  psgGrid->addWidget(psgGainSpin_, 5, 1);

  psgGrid->setColumnStretch(1, 1);
  psgGrid->setColumnStretch(3, 1);
  psgVbox->addWidget(psgBox);
  psgVbox->addStretch(1);
  controlsStack_->addWidget(psgPage);

  right->addWidget(controlsStack_);

  // Sequence Chord & Overlap Automation panel (shown when overlaps/chords are detected).
  auto* chordAutoGroup = new QGroupBox(locText("fm2smp.seqAuto.section"), rightFrame);
  chordAutoBox_ = chordAutoGroup;
  auto* caLayout = new QVBoxLayout(chordAutoGroup);
  caLayout->setContentsMargins(8, 6, 8, 6);
  caLayout->setSpacing(4);
  auto* caRow = new QHBoxLayout();
  caRow->setSpacing(8);
  chordAutoGroupCombo_ = new QComboBox(chordAutoGroup);
  chordAutoEnableCheck_ = new QCheckBox(locText("fm2smp.seqAuto.enable"), chordAutoGroup);
  chordAutoStrategyCombo_ = new QComboBox(chordAutoGroup);
  chordAutoStrategyCombo_->addItem(locText("fm2smp.seqAuto.none"), static_cast<int>(SequenceChordStrategy::None));
  chordAutoStrategyCombo_->addItem(locText("fm2smp.seqAuto.common"), static_cast<int>(SequenceChordStrategy::SampledCommonIntervals));
  chordAutoStrategyCombo_->addItem(locText("fm2smp.seqAuto.arp"), static_cast<int>(SequenceChordStrategy::ItArpeggioEffect));
  chordAutoStrategyCombo_->addItem(locText("fm2smp.seqAuto.chorus"), static_cast<int>(SequenceChordStrategy::ChorusOverlapSample));
  caRow->addWidget(chordAutoGroupCombo_, 1);
  caRow->addWidget(chordAutoEnableCheck_);
  caRow->addWidget(chordAutoStrategyCombo_, 1);
  caLayout->addLayout(caRow);
  chordAutoSummaryLabel_ = new QLabel(chordAutoGroup);
  chordAutoSummaryLabel_->setWordWrap(true);
  caLayout->addWidget(chordAutoSummaryLabel_);

  auto syncChordAutoUi = [this](int gIdx) {
    if (!chordAutoBox_) return;
    chordAutoBox_->setVisible(!plan_.chordGroups.empty());
    if (gIdx < 0 || gIdx >= static_cast<int>(plan_.chordGroups.size())) return;
    const auto& g = plan_.chordGroups[static_cast<std::size_t>(gIdx)];
    QSignalBlocker b1(chordAutoEnableCheck_);
    QSignalBlocker b2(chordAutoStrategyCombo_);
    chordAutoEnableCheck_->setChecked(g.enabled);
    setComboByIntData(chordAutoStrategyCombo_, static_cast<int>(g.strategy));
    chordAutoSummaryLabel_->setText(QString::fromStdString(g.summary));
  };
  for (std::size_t gi = 0; gi < plan_.chordGroups.size(); ++gi) {
    chordAutoGroupCombo_->addItem(
        QStringLiteral("#%1  %2").arg(gi + 1u).arg(QString::fromStdString(plan_.chordGroups[gi].summary)),
        static_cast<int>(gi));
  }
  connect(chordAutoGroupCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [syncChordAutoUi](int row) { syncChordAutoUi(row); });
  connect(chordAutoEnableCheck_, &QCheckBox::toggled, this, [this](bool on) {
    const int gIdx = chordAutoGroupCombo_->currentIndex();
    if (gIdx < 0 || gIdx >= static_cast<int>(plan_.chordGroups.size())) return;
    plan_.chordGroups[static_cast<std::size_t>(gIdx)].enabled = on;
    scheduleSongPreviewRefresh();
  });
  connect(chordAutoStrategyCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
    const int gIdx = chordAutoGroupCombo_->currentIndex();
    if (gIdx < 0 || gIdx >= static_cast<int>(plan_.chordGroups.size())) return;
    plan_.chordGroups[static_cast<std::size_t>(gIdx)].strategy =
        static_cast<SequenceChordStrategy>(chordAutoStrategyCombo_->currentData().toInt());
    scheduleSongPreviewRefresh();
  });
  syncChordAutoUi(plan_.chordGroups.empty() ? -1 : 0);
  right->addWidget(chordAutoGroup);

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

  bakeProgressBar_ = new QProgressBar(this);
  bakeProgressBar_->setFixedWidth(180);
  bakeProgressBar_->setFixedHeight(16);
  bakeProgressBar_->setTextVisible(true);
  bakeProgressBar_->setVisible(false);
  bakeProgressBar_->setStyleSheet(
      QStringLiteral(
          "QProgressBar { background: %1; border: 1px solid %2; border-radius: 3px; "
          "color: %3; font-size: 10px; text-align: center; }"
          "QProgressBar::chunk { background: %4; border-radius: 2px; }")
          .arg(theme_.panelAltBg.name(), theme_.border.name(), theme_.textPrimary.name(),
               theme_.accent.name()));
  footer->addWidget(bakeProgressBar_);

  previewRefreshTimer_ = new QTimer(this);
  previewRefreshTimer_->setSingleShot(true);
  connect(previewRefreshTimer_, &QTimer::timeout, this, [this]() {
    if (songPreviewPlaying_ && previewSong_) previewSong_(plan_);
  });

  previewSongBtn_ = makeModalPlayButton(theme_, locText("modal.previewSong"),
                                        locText("modal.previewSong.desc"), this);
  previewSongBtn_->setVisible(sequence_ != nullptr && previewSong_ != nullptr);
  connect(previewSongBtn_, &QToolButton::clicked, this, &FmToSampleDialog::toggleSongPreview);
  footer->addWidget(previewSongBtn_);

  auto* cancelBtn = new QPushButton(locText("dialog.cancel"), this);
  connect(cancelBtn, &QPushButton::clicked, this, [this]() {
    stopSongPreview();
    reject();
  });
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
    if (!item.duplicateRowIndices.empty()) {
      name += QStringLiteral(" (x%1)").arg(item.duplicateRowIndices.size() + 1u);
    }
    if (item.sourceKind == GenesisInstrumentSourceKind::Fm && item.analysis.hasDetune) {
      name += QStringLiteral(" [DT]");
    }
    auto* nameItem = new QTableWidgetItem(name);
    auto* modeItem = new QTableWidgetItem(itemModeShortLabel(item));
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
  const int count = static_cast<int>(plan_.items.size());
  const bool showInline = (bakeProgressBar_ != nullptr && isVisible() && count > 1);
  if (showInline) {
    bakeProgressBar_->setRange(0, count);
    bakeProgressBar_->setValue(0);
    bakeProgressBar_->setFormat(QStringLiteral("%v/%m"));
    bakeProgressBar_->setVisible(true);
  }
  for (int i = 0; i < count; ++i) {
    rebakeItem(i);
    if (showInline) {
      bakeProgressBar_->setValue(i + 1);
      QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    }
  }
  if (showInline) {
    bakeProgressBar_->setVisible(false);
  }
  updateRamSummary();
  if (selectedIndex_ >= 0) updatePreviewAndInfo(selectedIndex_);
}

void FmToSampleDialog::rebakeItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  auto& item = plan_.items[static_cast<std::size_t>(index)];
  if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
      item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
    PsgBakeOptions psgOpt = item.psgOptions;
    if (psgOpt.targetDriverId.empty()) psgOpt.targetDriverId = plan_.targetDriverId;
    cachedBakes_[static_cast<std::size_t>(index)] = bakePsgVoiceToSample(item.sourceKind, psgOpt);
    updateTableRow(index);
    return;
  }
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
    modeItem->setText(itemModeShortLabel(item));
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
  sliderMaxSamples_ = 0;
  {
    QSignalBlocker b(table_);
    table_->selectRow(index);
  }
  syncControlsFromItem(index);
  lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
  updatePreviewAndInfo(index);
}

void FmToSampleDialog::syncControlsFromItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  const auto& item = plan_.items[static_cast<std::size_t>(index)];
  syncLock_ = true;

  if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
      item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
    controlsStack_->setCurrentIndex(1);
    const auto& p = item.psgOptions;
    const bool isNoise = (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise);
    const bool hwNoise = isNoise && (p.useHardwareNoiseGenerator ||
                                     p.noiseMode == PsgNoiseConvertMode::HardwareNoiseGenerator);
    const bool toneSample = !isNoise || p.noiseMode == PsgNoiseConvertMode::ToneSample;
    const bool sampledNoise = isNoise && !hwNoise && p.noiseMode == PsgNoiseConvertMode::SampledLoopedNoise;

    psgNoiseModeLabel_->setVisible(isNoise);
    psgNoiseModeCombo_->setVisible(isNoise);
    psgHwNoiseCheck_->setVisible(isNoise);
    psgHwClockLabel_->setVisible(isNoise);
    psgHwClockSlider_->setVisible(isNoise);
    psgHwClockSpin_->setVisible(isNoise);
    psgHwClockHzLabel_->setVisible(isNoise);
    psgNoiseCharLabel_->setVisible(isNoise);
    psgNoiseCharCombo_->setVisible(isNoise);

    setComboByIntData(psgNoiseModeCombo_, static_cast<int>(p.noiseMode));
    psgHwNoiseCheck_->setChecked(hwNoise);
    const int nck = std::clamp(p.hardwareNoiseClock, 0, 31);
    psgHwClockSlider_->setEnabled(hwNoise);
    psgHwClockSpin_->setEnabled(hwNoise);
    psgHwClockSlider_->setValue(nck);
    psgHwClockSpin_->setValue(nck);
    const double snesHz = akseq::chip::snesNoiseRateHz(static_cast<std::uint32_t>(nck));
    const std::uint32_t psxClk = akseq::chip::psxNoiseClockForSnesNck(static_cast<std::uint32_t>(nck));
    const double psxHz = akseq::chip::psxNoiseRateHz(psxClk);
    psgHwClockHzLabel_->setText(
        QStringLiteral("SNES %1 Hz | PS1 %2 Hz")
            .arg(static_cast<int>(std::lround(snesHz)))
            .arg(static_cast<int>(std::lround(psxHz))));

    psgNoiseCharCombo_->setEnabled(sampledNoise);
    psgNoiseCharCombo_->setCurrentIndex(p.periodicNoise ? 1 : 0);
    psgToneWaveLabel_->setVisible(toneSample);
    psgToneWaveCombo_->setVisible(toneSample);
    setComboByIntData(psgToneWaveCombo_, static_cast<int>(p.toneWaveform));
    psgSampleRateCombo_->setEnabled(!hwNoise);
    setComboByUIntData(psgSampleRateCombo_, p.sampleRate);
    psgLoopLenSpin_->setEnabled(!hwNoise);
    psgLoopLenSpin_->setValue(std::clamp(p.loopLengthSamples, 16, 16384));
    psgGainSpin_->setEnabled(!hwNoise);
    psgGainSpin_->setValue(std::clamp(p.gainPercent, 5, 100));
    syncLock_ = false;
    return;
  }

  controlsStack_->setCurrentIndex(0);
  const auto& opt = item.options;
  const FmLoopMode uiMode = (opt.loopMode == FmLoopMode::TrimmedSingleCycle)
                                ? FmLoopMode::AttackPlusShortLoop
                                : opt.loopMode;
  setComboByIntData(loopModeCombo_, static_cast<int>(uiMode));
  const bool isLoopedMode = (opt.loopMode != FmLoopMode::OneShot);
  const unsigned effRate = std::clamp<unsigned>(
      opt.sampleRate / static_cast<unsigned>(std::max(1, opt.decimationFactor)), 4000u, 48000u);
  int displayStart = opt.loopStartSamples >= 0
                         ? opt.loopStartSamples
                         : static_cast<int>(std::lround(std::max(0.0, opt.loopPositionMs) * 0.001 * effRate));
  int displayEnd = opt.loopEndSamples;
  const int minCeiling = std::max(4096, static_cast<int>(std::lround(0.5 * static_cast<double>(effRate))));
  int candidateMax = std::max({minCeiling, displayStart + 512, displayEnd + 512});
  if (index < static_cast<int>(cachedBakes_.size())) {
    const auto& baked = cachedBakes_[static_cast<std::size_t>(index)];
    if (baked.untrimmedTotalSamples > 32u) {
      candidateMax = std::max(candidateMax, static_cast<int>(baked.untrimmedTotalSamples));
    }
    if (opt.loopStartSamples < 0 && baked.untrimmedTotalSamples > 0u) {
      displayStart = static_cast<int>(baked.untrimmedLoopStart);
      candidateMax = std::max(candidateMax, displayStart + 512);
    }
  }
  sliderMaxSamples_ = std::max(sliderMaxSamples_, candidateMax);
  const int maxSamples = sliderMaxSamples_;
  if (loopStartSlider_->maximum() != maxSamples) loopStartSlider_->setRange(0, maxSamples);
  if (loopStartSpin_->maximum() != maxSamples) loopStartSpin_->setRange(0, maxSamples);
  if (loopEndSlider_->maximum() != maxSamples) loopEndSlider_->setRange(0, maxSamples);
  if (loopEndSpin_->maximum() != maxSamples) loopEndSpin_->setRange(0, maxSamples);

  loopStartSlider_->setEnabled(isLoopedMode);
  loopStartSpin_->setEnabled(isLoopedMode);
  loopStartSlider_->setValue(std::clamp(displayStart, 0, maxSamples));
  loopStartSpin_->setValue(std::clamp(displayStart, 0, maxSamples));
  trimBeforeCheck_->setEnabled(isLoopedMode);
  trimBeforeCheck_->setChecked(opt.trimStart || opt.loopMode == FmLoopMode::TrimmedSingleCycle);

  loopEndSlider_->setEnabled(isLoopedMode);
  loopEndSpin_->setEnabled(isLoopedMode);
  const int sliderEndVal = (displayEnd > 0) ? displayEnd : resolvedCurrentLoopEnd(index);
  loopEndSlider_->setValue(std::clamp(sliderEndVal, 0, maxSamples));
  loopEndSpin_->setValue(std::clamp(displayEnd, 0, maxSamples));
  loopLockBtn_->setEnabled(isLoopedMode);
  trimAfterCheck_->setEnabled(isLoopedMode);
  trimAfterCheck_->setChecked(opt.trimEnd);

  lastLoopStart_ = loopStartSpin_->value();
  lastLoopEnd_ = (loopEndSpin_->value() > 0) ? loopEndSpin_->value() : resolvedCurrentLoopEnd(index);
  if (!(loopLockBtn_ && loopLockBtn_->isChecked()) || lockedLoopSpan_ < 4) {
    lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
  }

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
  flattenCarrierCheck_->setEnabled(opt.matchAdsr && opt.loopMode != FmLoopMode::OneShot && !opt.drumLoopWithDecayEnvelope);
  normalizeCheck_->setChecked(opt.normalizePeak);
  drumLoopDecayCheck_->setChecked(opt.drumLoopWithDecayEnvelope);
  multiSampleEdit_->setText(opt.multiSampleKeys.empty() ? QString() : formatIntervals(opt.multiSampleKeys));
  playedRangeLabel_->setText(QStringLiteral("Played: %1..%2").arg(item.minPlayedKey).arg(item.maxPlayedKey));
  chordIntervalsEdit_->setText(formatIntervals(opt.chordIntervals));
  chordPresetCombo_->setCurrentIndex(findChordPresetIndex(opt.chordIntervals));
  rootKeySpin_->setValue(std::clamp(opt.key, 24, 96));

  effRateLabel_->setText(QStringLiteral("-> %1 Hz").arg(effRate));
  syncLock_ = false;
}

int FmToSampleDialog::resolvedCurrentLoopEnd(int index) const {
  if (loopEndSpin_ && loopEndSpin_->value() > 0) return loopEndSpin_->value();
  if (index >= 0 && index < static_cast<int>(cachedBakes_.size())) {
    const auto& baked = cachedBakes_[static_cast<std::size_t>(index)];
    if (baked.untrimmedLoopEnd > baked.untrimmedLoopStart) {
      return static_cast<int>(baked.untrimmedLoopEnd);
    }
    if (baked.loopEnd > baked.loopStart) {
      return loopStartSpin_->value() + static_cast<int>(baked.loopEnd - baked.loopStart);
    }
  }
  return loopStartSpin_->value() + 64;
}

void FmToSampleDialog::applyLoopStartChange(int newStart) {
  if (syncLock_ || selectedIndex_ < 0) return;
  const int maxSmp = loopStartSpin_->maximum();
  newStart = std::clamp(newStart, 0, maxSmp);
  if (loopLockBtn_ && loopLockBtn_->isChecked()) {
    const int span = std::clamp(lockedLoopSpan_ >= 4 ? lockedLoopSpan_ : (lastLoopEnd_ - lastLoopStart_),
                                4, std::max(4, maxSmp));
    lockedLoopSpan_ = span;
    newStart = std::clamp(newStart, 0, std::max(0, maxSmp - span));
    const int newEnd = newStart + span;
    {
      QSignalBlocker b1(loopStartSlider_);
      QSignalBlocker b2(loopStartSpin_);
      QSignalBlocker b3(loopEndSlider_);
      QSignalBlocker b4(loopEndSpin_);
      loopStartSlider_->setValue(newStart);
      loopStartSpin_->setValue(newStart);
      loopEndSlider_->setValue(newEnd);
      loopEndSpin_->setValue(newEnd);
    }
    lastLoopStart_ = newStart;
    lastLoopEnd_ = newEnd;
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(selectedIndex_, QStringLiteral("loop_start_locked"),
                      QStringLiteral("%1..%2").arg(newStart).arg(newEnd), true);
#endif
  } else {
    {
      QSignalBlocker b1(loopStartSlider_);
      QSignalBlocker b2(loopStartSpin_);
      loopStartSlider_->setValue(newStart);
      loopStartSpin_->setValue(newStart);
    }
    lastLoopStart_ = newStart;
    lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(selectedIndex_, QStringLiteral("loop_start"),
                      QString::number(newStart), true);
#endif
  }
  readControlsIntoItem(selectedIndex_);
}

void FmToSampleDialog::applyLoopEndChange(int newEnd) {
  if (syncLock_ || selectedIndex_ < 0) return;
  const int maxSmp = loopEndSpin_->maximum();
  newEnd = std::clamp(newEnd, 0, maxSmp);
  if (loopLockBtn_ && loopLockBtn_->isChecked() && newEnd > 0) {
    const int span = std::clamp(lockedLoopSpan_ >= 4 ? lockedLoopSpan_ : (lastLoopEnd_ - lastLoopStart_),
                                4, std::max(4, maxSmp));
    lockedLoopSpan_ = span;
    newEnd = std::clamp(newEnd, span, maxSmp);
    const int newStart = newEnd - span;
    {
      QSignalBlocker b1(loopStartSlider_);
      QSignalBlocker b2(loopStartSpin_);
      QSignalBlocker b3(loopEndSlider_);
      QSignalBlocker b4(loopEndSpin_);
      loopStartSlider_->setValue(newStart);
      loopStartSpin_->setValue(newStart);
      loopEndSlider_->setValue(newEnd);
      loopEndSpin_->setValue(newEnd);
    }
    lastLoopStart_ = newStart;
    lastLoopEnd_ = newEnd;
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(selectedIndex_, QStringLiteral("loop_end_locked"),
                      QStringLiteral("%1..%2").arg(newStart).arg(newEnd), true);
#endif
  } else {
    {
      QSignalBlocker b1(loopEndSlider_);
      QSignalBlocker b2(loopEndSpin_);
      loopEndSlider_->setValue(newEnd);
      loopEndSpin_->setValue(newEnd);
    }
    lastLoopEnd_ = (newEnd > 0) ? newEnd : resolvedCurrentLoopEnd(selectedIndex_);
    lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(selectedIndex_, QStringLiteral("loop_end"),
                      QString::number(newEnd), true);
#endif
  }
  readControlsIntoItem(selectedIndex_);
}

void FmToSampleDialog::readControlsIntoItem(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) return;
  auto& item = plan_.items[static_cast<std::size_t>(index)];
  if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
      item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
    auto& p = item.psgOptions;
#if AKSEQ_FM_PRESET_TRAINER
    const PsgBakeOptions prevPsg = p;
#endif
    const bool prevPeriodic = p.periodicNoise;
    if (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
      p.noiseMode = static_cast<PsgNoiseConvertMode>(psgNoiseModeCombo_->currentData().toInt());
      p.useHardwareNoiseGenerator = psgHwNoiseCheck_->isChecked() ||
                                    p.noiseMode == PsgNoiseConvertMode::HardwareNoiseGenerator;
      if (p.useHardwareNoiseGenerator) p.noiseMode = PsgNoiseConvertMode::HardwareNoiseGenerator;
      p.hardwareNoiseClock = psgHwClockSpin_->value();
      p.periodicNoise = (psgNoiseCharCombo_->currentData().toInt() != 0);
    }
    p.toneWaveform = static_cast<PsgToneWaveform>(psgToneWaveCombo_->currentData().toInt());
    p.sampleRate = psgSampleRateCombo_->currentData().toUInt();
    p.loopLengthSamples = psgLoopLenSpin_->value();
    if (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise && prevPeriodic != p.periodicNoise) {
      if (!p.periodicNoise && p.loopLengthSamples <= 256) {
        p.loopLengthSamples = 1024;
      } else if (p.periodicNoise && p.loopLengthSamples >= 1024) {
        p.loopLengthSamples = 128;
      }
    }
    p.gainPercent = psgGainSpin_->value();
#if AKSEQ_FM_PRESET_TRAINER
    if (prevPsg.noiseMode != p.noiseMode) recordTrainAction(index, QStringLiteral("psg_noise_mode"), psgNoiseModeString(p.noiseMode));
    if (prevPsg.toneWaveform != p.toneWaveform) recordTrainAction(index, QStringLiteral("psg_waveform"), psgWaveformString(p.toneWaveform));
    if (prevPsg.sampleRate != p.sampleRate) recordTrainAction(index, QStringLiteral("psg_sample_rate"), QString::number(p.sampleRate));
    if (prevPsg.loopLengthSamples != p.loopLengthSamples) recordTrainAction(index, QStringLiteral("psg_loop_len"), QString::number(p.loopLengthSamples));
    if (prevPsg.useHardwareNoiseGenerator != p.useHardwareNoiseGenerator) recordTrainAction(index, QStringLiteral("psg_hw_noise"), p.useHardwareNoiseGenerator ? QStringLiteral("on") : QStringLiteral("off"));
    if (prevPsg.hardwareNoiseClock != p.hardwareNoiseClock) recordTrainAction(index, QStringLiteral("psg_hw_clock"), QString::number(p.hardwareNoiseClock), true);
    if (prevPsg.periodicNoise != p.periodicNoise) recordTrainAction(index, QStringLiteral("psg_periodic"), p.periodicNoise ? QStringLiteral("periodic") : QStringLiteral("white"));
    if (prevPsg.gainPercent != p.gainPercent) recordTrainAction(index, QStringLiteral("psg_gain"), QString::number(p.gainPercent), true);
#endif
    rebakeItem(index);
    syncControlsFromItem(index);
    updateRamSummary();
    updatePreviewAndInfo(index);
    scheduleSongPreviewRefresh();
    return;
  }

  auto& opt = item.options;
#if AKSEQ_FM_PRESET_TRAINER
  const FmBakeOptions prevOpt = opt;
#endif
  const unsigned oldEffRate = std::clamp<unsigned>(
      opt.sampleRate / static_cast<unsigned>(std::max(1, opt.decimationFactor)), 4000u, 48000u);
  opt.useSmartLoop = true;
  opt.loopMode = static_cast<FmLoopMode>(loopModeCombo_->currentData().toInt());
  const bool loopModeChanged = (prevOpt.loopMode != opt.loopMode);
  opt.loopStartSamples = loopStartSpin_->value();
  opt.loopEndSamples = loopEndSpin_->value();
  if (loopModeChanged && opt.loopMode != FmLoopMode::OneShot) {
    opt.loopEndSamples = 0;
    opt.loopEndMs = 0.0;
  }
  opt.trimStart = trimBeforeCheck_->isChecked();
  opt.trimEnd = trimAfterCheck_->isChecked();
  opt.loopCycles = loopCyclesSpin_->value();
  opt.loopCrossfadeSamples = crossfadeSpin_->value();
  opt.sampleRate = baseRateCombo_->currentData().toUInt();
  opt.decimationFactor = decimationCombo_->currentData().toInt();
  const unsigned newEffRate = std::clamp<unsigned>(
      opt.sampleRate / static_cast<unsigned>(std::max(1, opt.decimationFactor)), 4000u, 48000u);
  if (newEffRate != oldEffRate && oldEffRate > 0u) {
    const double ratio = static_cast<double>(newEffRate) / static_cast<double>(oldEffRate);
    if (opt.loopStartSamples >= 0) {
      opt.loopStartSamples = static_cast<std::int32_t>(std::lround(opt.loopStartSamples * ratio));
    }
    if (opt.loopEndSamples > 0) {
      opt.loopEndSamples = static_cast<std::int32_t>(std::lround(opt.loopEndSamples * ratio));
    }
    sliderMaxSamples_ = 0;
  }
  opt.loopPositionMs = (static_cast<double>(std::max(0, opt.loopStartSamples)) / static_cast<double>(newEffRate)) * 1000.0;
  opt.loopEndMs = opt.loopEndSamples > 0
                      ? (static_cast<double>(opt.loopEndSamples) / static_cast<double>(newEffRate)) * 1000.0
                      : 0.0;
  opt.oversample = oversampleCombo_->currentData().toInt();
  opt.blockAlign = static_cast<FmBlockAlignTarget>(blockAlignCombo_->currentData().toInt());
  opt.detuneMode = static_cast<FmDetuneMode>(detuneModeCombo_->currentData().toInt());
  opt.maxPhaseCycleMs = static_cast<double>(maxPhaseSpin_->value());
  opt.matchAdsr = matchAdsrCheck_->isChecked();
  opt.flattenCarrierEnvelope = flattenCarrierCheck_->isChecked();
  opt.normalizePeak = normalizeCheck_->isChecked();
  opt.drumLoopWithDecayEnvelope = drumLoopDecayCheck_->isChecked();
  if (opt.drumLoopWithDecayEnvelope && opt.loopMode == FmLoopMode::OneShot) {
    opt.loopMode = FmLoopMode::AttackPlusShortLoop;
  }
  {
    const QString msText = multiSampleEdit_->text().trimmed();
    opt.multiSampleKeys.clear();
    if (!msText.isEmpty()) {
      for (int k : parseIntervals(msText)) {
        if (k >= 12 && k <= 108) opt.multiSampleKeys.push_back(k);
      }
      std::sort(opt.multiSampleKeys.begin(), opt.multiSampleKeys.end());
      opt.multiSampleKeys.erase(std::unique(opt.multiSampleKeys.begin(), opt.multiSampleKeys.end()),
                                opt.multiSampleKeys.end());
    }
  }
  opt.chordIntervals = parseIntervals(chordIntervalsEdit_->text());
  opt.key = rootKeySpin_->value();

#if AKSEQ_FM_PRESET_TRAINER
  if (prevOpt.loopMode != opt.loopMode) recordTrainAction(index, QStringLiteral("loop_mode"), loopModeString(opt.loopMode));
  if (prevOpt.trimStart != opt.trimStart) recordTrainAction(index, QStringLiteral("trim_before"), opt.trimStart ? QStringLiteral("on") : QStringLiteral("off"));
  if (prevOpt.trimEnd != opt.trimEnd) recordTrainAction(index, QStringLiteral("trim_after"), opt.trimEnd ? QStringLiteral("on") : QStringLiteral("off"));
  if (prevOpt.loopCycles != opt.loopCycles) recordTrainAction(index, QStringLiteral("loop_cycles"), QString::number(opt.loopCycles));
  if (prevOpt.loopCrossfadeSamples != opt.loopCrossfadeSamples) recordTrainAction(index, QStringLiteral("crossfade"), QString::number(opt.loopCrossfadeSamples));
  if (prevOpt.sampleRate != opt.sampleRate) recordTrainAction(index, QStringLiteral("sample_rate"), QString::number(opt.sampleRate));
  if (prevOpt.decimationFactor != opt.decimationFactor) recordTrainAction(index, QStringLiteral("decimation"), QString::number(opt.decimationFactor));
  if (prevOpt.oversample != opt.oversample) recordTrainAction(index, QStringLiteral("oversample"), QString::number(opt.oversample));
  if (prevOpt.blockAlign != opt.blockAlign) recordTrainAction(index, QStringLiteral("block_align"), blockAlignString(opt.blockAlign));
  if (prevOpt.detuneMode != opt.detuneMode) recordTrainAction(index, QStringLiteral("detune_mode"), detuneModeString(opt.detuneMode));
  if (std::abs(prevOpt.maxPhaseCycleMs - opt.maxPhaseCycleMs) > 0.5) recordTrainAction(index, QStringLiteral("max_phase_ms"), QString::number(opt.maxPhaseCycleMs), true);
  if (prevOpt.matchAdsr != opt.matchAdsr) recordTrainAction(index, QStringLiteral("match_adsr"), opt.matchAdsr ? QStringLiteral("on") : QStringLiteral("off"));
  if (prevOpt.flattenCarrierEnvelope != opt.flattenCarrierEnvelope) recordTrainAction(index, QStringLiteral("flatten_carrier"), opt.flattenCarrierEnvelope ? QStringLiteral("on") : QStringLiteral("off"));
  if (prevOpt.normalizePeak != opt.normalizePeak) recordTrainAction(index, QStringLiteral("normalize"), opt.normalizePeak ? QStringLiteral("on") : QStringLiteral("off"));
  if (prevOpt.chordIntervals != opt.chordIntervals) recordTrainAction(index, QStringLiteral("chord"), formatIntervals(opt.chordIntervals));
  if (prevOpt.key != opt.key) recordTrainAction(index, QStringLiteral("root_key"), QString::number(opt.key));
#endif

  rebakeItem(index);
  if ((loopModeChanged || newEffRate != oldEffRate) && opt.loopMode != FmLoopMode::OneShot &&
      opt.loopEndSamples <= 0 && index < static_cast<int>(cachedBakes_.size())) {
    const auto& baked = cachedBakes_[static_cast<std::size_t>(index)];
    if (baked.looped && baked.untrimmedLoopEnd > baked.untrimmedLoopStart) {
      opt.loopEndSamples = static_cast<std::int32_t>(baked.untrimmedLoopEnd);
      opt.loopEndMs =
          (static_cast<double>(opt.loopEndSamples) / static_cast<double>(newEffRate)) * 1000.0;
    }
  }
  syncControlsFromItem(index);
  if (newEffRate != oldEffRate || loopModeChanged) {
    lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
  }
  updateRamSummary();
  updatePreviewAndInfo(index);
  scheduleSongPreviewRefresh();
}

void FmToSampleDialog::updatePreviewAndInfo(int index) {
  if (index < 0 || index >= static_cast<int>(plan_.items.size())) {
    waveform_->setData(nullptr, false);
    return;
  }
  const auto& item = plan_.items[static_cast<std::size_t>(index)];
  const auto& baked = cachedBakes_[static_cast<std::size_t>(index)];

  instTitleLabel_->setText(
      QStringLiteral("#%1  %2").arg(item.rowIndex + 1u).arg(QString::fromStdString(item.name)));

  if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
      item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
    const bool isNoise = (item.sourceKind == GenesisInstrumentSourceKind::PsgNoise);
    instAnalysisLabel_->setText(
        isNoise ? QStringLiteral("SN76489 PSG Noise (ctrl 0x%1) | Choose sampled noise, Sonic-style tone, or target HW noise")
                      .arg(item.psgOptions.psgNoiseControl & 7u, 2, 16, QLatin1Char('0'))
                : QStringLiteral("SN76489 PSG Tone | Single-cycle hardware waveform sample"));
    waveform_->setData(&baked, false);
    statsLabel_->setText(
        QStringLiteral("%1 smp | %2 Hz | Root: %3 | BRR: %4 | SPU: %5")
            .arg(baked.pcm.size())
            .arg(baked.sampleRate)
            .arg(baked.rootKey)
            .arg(formatBytesShort(baked.brrBytes))
            .arg(formatBytesShort(baked.spuBytes)));
    QStringList notes;
    for (const auto& line : baked.notes) notes.push_back(QString::fromStdString(line));
    diagnosticLabel_->setText(notes.join(QStringLiteral(" | ")));
    return;
  }

  const auto& info = item.analysis;
  QString dtText = info.hasDetune
                       ? (info.estimatedPhaseCycleMs > 0.0
                              ? QStringLiteral("Detune ~%1 Hz (%2 ms)%3")
                                    .arg(info.estimatedBeatHz, 0, 'f', 1)
                                    .arg(static_cast<int>(std::lround(info.estimatedPhaseCycleMs)))
                                    .arg(info.oddOrLongDetune ? QStringLiteral(" [long]") : QString())
                              : QStringLiteral("Detune present (odd/slow)"))
                       : QStringLiteral("No detune");
  QStringList tags;
  if (info.hasTimeVaryingModulation) tags.push_back(QStringLiteral("Mod-Evolving/Brass"));
  if (info.hasCarrierDetune || (info.hasDetune && info.estimatedBeatHz >= 0.4)) {
    tags.push_back(QStringLiteral("Detune Phase -> Vol Env"));
  }
  if (info.isPercussive) {
    tags.push_back(isSnesDriverId(plan_.targetDriverId)
                       ? QStringLiteral("Percussive (<=32kHz)")
                       : QStringLiteral("Percussive"));
  }
  if (item.options.multiSampleKeys.size() >= 2u) {
    tags.push_back(QStringLiteral("Multi-sample: %1 zones").arg(item.options.multiSampleKeys.size()));
  }
  instAnalysisLabel_->setText(
      QStringLiteral("Alg %1 | %2 carrier(s) | Mod settle ~%3 ms | %4%5")
          .arg(info.algorithm)
          .arg(info.carrierCount)
          .arg(static_cast<int>(std::lround(info.estimatedModSettleMs)))
          .arg(dtText)
          .arg(tags.isEmpty() ? QString() : (QStringLiteral(" | ") + tags.join(QStringLiteral(", ")))));

  const bool canDrag = (item.options.loopMode != FmLoopMode::OneShot);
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
      QStringLiteral("%1 instrument(s) | BRR: %2 | SPU: %3")
          .arg(plan_.items.size())
          .arg(formatBytesShort(totalBrr))
          .arg(formatBytesShort(totalSpu)));
}

void FmToSampleDialog::applyPresetToAll() {
  const auto preset = static_cast<FmConversionPreset>(presetCombo_->currentData().toInt());
  const bool snesTarget = isSnesDriverId(plan_.targetDriverId);
  if (isVisible() && plan_.items.size() >= 2u) {
    GenesisBankBakePlan workingPlan = plan_;
    const std::size_t itemCount = workingPlan.items.size();
    std::vector<FmBakeResult> newBakes(itemCount);
    const akseq::play::AkaoBank bankCopy = sourceBank_;
    const akseq::codec::akao::Sequence* seqPtr = sequence_;
    runWithLoadingProgress(
        this, theme_, false, locText("fm2smp.progress.title"), locText("fm2smp.progress.preset"),
        [&](LoadingProgressReporter& reporter) {
          const int totalSteps = std::max(1, static_cast<int>(itemCount) * 2);
          int step = 0;
          for (auto& item : workingPlan.items) {
            reporter.setProgress((step * 100) / totalSteps, item.name);
            if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
                item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
              item.psgOptions = recommendPsgBakeOptions(item.sourceKind, item.psgOptions.psgNoiseControl,
                                                        workingPlan.targetDriverId, preset);
              ++step;
              continue;
            }
            if (item.rowIndex >= bankCopy.genesisPatches.size()) {
              ++step;
              continue;
            }
            const auto& voice = bankCopy.genesisPatches[item.rowIndex];
            if (!voice.hasFm) {
              ++step;
              continue;
            }
            item.options = recommendFmBakeOptions(voice.fm, item.suggestedRootKey, workingPlan.targetDriverId, preset);
            const unsigned effRate = std::clamp<unsigned>(
                item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
                4000u, 48000u);
            const double loopEstSamples =
                (item.options.loopEndSamples > item.options.loopStartSamples && item.options.loopStartSamples >= 0)
                    ? static_cast<double>(item.options.loopEndSamples - item.options.loopStartSamples)
                    : ((static_cast<double>(effRate) /
                        std::max(20.0, 440.0 * std::pow(2.0, (static_cast<double>(item.options.key) - 69.0) / 12.0))) *
                       std::max(1, item.options.loopCycles));
            const bool isUltraShortLoop =
                item.options.loopMode != FmLoopMode::OneShot &&
                (item.options.trimStart || item.options.loopMode == FmLoopMode::TrimmedSingleCycle ||
                 (item.options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope && item.options.trimStart)) &&
                loopEstSamples <= 160.0;
            item.options.multiSampleKeys = recommendMultiSampleKeys(
                item.minPlayedKey, item.maxPlayedKey, snesTarget, isUltraShortLoop, item.analysis.isPercussive, preset);
            ++step;
          }
          if (seqPtr != nullptr) {
            workingPlan.chordGroups = analyzeGenesisSequenceChords(*seqPtr, bankCopy, workingPlan.targetDriverId, preset);
          }
          for (std::size_t idx = 0; idx < itemCount; ++idx) {
            const auto& item = workingPlan.items[idx];
            reporter.setProgress((step * 100) / totalSteps, item.name);
            if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
                item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
              PsgBakeOptions psgOpt = item.psgOptions;
              if (psgOpt.targetDriverId.empty()) psgOpt.targetDriverId = workingPlan.targetDriverId;
              newBakes[idx] = bakePsgVoiceToSample(item.sourceKind, psgOpt);
            } else if (item.rowIndex < bankCopy.genesisPatches.size() &&
                       bankCopy.genesisPatches[item.rowIndex].hasFm) {
              FmBakeOptions opt = item.options;
              opt.useSmartLoop = true;
              if (opt.targetDriverId.empty()) opt.targetDriverId = workingPlan.targetDriverId;
              auto baked = bakeFmPatchToSample(bankCopy.genesisPatches[item.rowIndex].fm, opt);
              if (baked.ok()) {
                newBakes[idx] = std::move(baked.value);
              } else {
                FmBakeResult errRes;
                errRes.notes.push_back(baked.error.detail);
                newBakes[idx] = std::move(errRes);
              }
            }
            ++step;
          }
          reporter.setProgress(100, "Done");
        });
    plan_ = std::move(workingPlan);
    cachedBakes_ = std::move(newBakes);
    if (sequence_ != nullptr && chordAutoGroupCombo_ && chordAutoBox_) {
      QSignalBlocker b(chordAutoGroupCombo_);
      chordAutoGroupCombo_->clear();
      for (std::size_t gi = 0; gi < plan_.chordGroups.size(); ++gi) {
        chordAutoGroupCombo_->addItem(
            QStringLiteral("#%1  %2").arg(gi + 1u).arg(QString::fromStdString(plan_.chordGroups[gi].summary)),
            static_cast<int>(gi));
      }
      chordAutoBox_->setVisible(!plan_.chordGroups.empty());
      if (!plan_.chordGroups.empty()) {
        const auto& g = plan_.chordGroups.front();
        QSignalBlocker b1(chordAutoEnableCheck_);
        QSignalBlocker b2(chordAutoStrategyCombo_);
        chordAutoEnableCheck_->setChecked(g.enabled);
        setComboByIntData(chordAutoStrategyCombo_, static_cast<int>(g.strategy));
        chordAutoSummaryLabel_->setText(QString::fromStdString(g.summary));
      }
    }
    for (int i = 0; i < static_cast<int>(plan_.items.size()); ++i) updateTableRow(i);
    updateRamSummary();
    if (selectedIndex_ >= 0) updatePreviewAndInfo(selectedIndex_);
    sliderMaxSamples_ = 0;
    if (selectedIndex_ >= 0) {
      syncControlsFromItem(selectedIndex_);
      lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
    }
    scheduleSongPreviewRefresh();
#if AKSEQ_FM_PRESET_TRAINER
    if (trainPresetCheck_ && trainPresetCheck_->isChecked()) {
      resetTrainingBaseline(QStringLiteral("apply_preset"));
    }
#endif
    return;
  }

  for (auto& item : plan_.items) {
    if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
        item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
      item.psgOptions = recommendPsgBakeOptions(item.sourceKind, item.psgOptions.psgNoiseControl,
                                                plan_.targetDriverId, preset);
      continue;
    }
    if (item.rowIndex >= sourceBank_.genesisPatches.size()) continue;
    const auto& voice = sourceBank_.genesisPatches[item.rowIndex];
    if (!voice.hasFm) continue;
    item.options = recommendFmBakeOptions(voice.fm, item.suggestedRootKey, plan_.targetDriverId, preset);
    const unsigned effRate = std::clamp<unsigned>(
        item.options.sampleRate / static_cast<unsigned>(std::max(1, item.options.decimationFactor)),
        4000u, 48000u);
    const double loopEstSamples =
        (item.options.loopEndSamples > item.options.loopStartSamples && item.options.loopStartSamples >= 0)
            ? static_cast<double>(item.options.loopEndSamples - item.options.loopStartSamples)
            : ((static_cast<double>(effRate) /
                std::max(20.0, 440.0 * std::pow(2.0, (static_cast<double>(item.options.key) - 69.0) / 12.0))) *
               std::max(1, item.options.loopCycles));
    const bool isUltraShortLoop =
        item.options.loopMode != FmLoopMode::OneShot &&
        (item.options.trimStart || item.options.loopMode == FmLoopMode::TrimmedSingleCycle ||
         (item.options.loopMode == FmLoopMode::ShortLoopWithPhaseEnvelope && item.options.trimStart)) &&
        loopEstSamples <= 160.0;
    item.options.multiSampleKeys = recommendMultiSampleKeys(
        item.minPlayedKey, item.maxPlayedKey, snesTarget, isUltraShortLoop, item.analysis.isPercussive, preset);
  }
  if (sequence_ != nullptr) {
    plan_.chordGroups = analyzeGenesisSequenceChords(*sequence_, sourceBank_, plan_.targetDriverId, preset);
    if (chordAutoGroupCombo_ && chordAutoBox_) {
      QSignalBlocker b(chordAutoGroupCombo_);
      chordAutoGroupCombo_->clear();
      for (std::size_t gi = 0; gi < plan_.chordGroups.size(); ++gi) {
        chordAutoGroupCombo_->addItem(
            QStringLiteral("#%1  %2").arg(gi + 1u).arg(QString::fromStdString(plan_.chordGroups[gi].summary)),
            static_cast<int>(gi));
      }
      chordAutoBox_->setVisible(!plan_.chordGroups.empty());
      if (!plan_.chordGroups.empty()) {
        const auto& g = plan_.chordGroups.front();
        QSignalBlocker b1(chordAutoEnableCheck_);
        QSignalBlocker b2(chordAutoStrategyCombo_);
        chordAutoEnableCheck_->setChecked(g.enabled);
        setComboByIntData(chordAutoStrategyCombo_, static_cast<int>(g.strategy));
        chordAutoSummaryLabel_->setText(QString::fromStdString(g.summary));
      }
    }
  }
  if (akaoLegatoCheck_ != nullptr) {
    QSignalBlocker b(akaoLegatoCheck_);
    akaoLegatoCheck_->setChecked(plan_.enableAkaoLegatoMode);
    akaoLegatoCheck_->setVisible(isAkaoLegatoDriverId(plan_.targetDriverId));
  }
  rebakeAll();
  sliderMaxSamples_ = 0;
  if (selectedIndex_ >= 0) {
    syncControlsFromItem(selectedIndex_);
    lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
  }
  scheduleSongPreviewRefresh();
#if AKSEQ_FM_PRESET_TRAINER
  if (trainPresetCheck_ && trainPresetCheck_->isChecked()) {
    resetTrainingBaseline(QStringLiteral("apply_preset"));
  }
#endif
}

void FmToSampleDialog::onAutoFindLoop(FmAutoLoopKind kind) {
  if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(plan_.items.size())) return;
  auto& item = plan_.items[static_cast<std::size_t>(selectedIndex_)];
  if (item.sourceKind != GenesisInstrumentSourceKind::Fm) return;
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
  item.options.loopStartSamples = static_cast<std::int32_t>(res.loopStartSamples);
  item.options.loopEndSamples = static_cast<std::int32_t>(res.loopEndSamples);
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
#if AKSEQ_FM_PRESET_TRAINER
  recordTrainAction(
      selectedIndex_,
      kind == FmAutoLoopKind::ShortLoop ? QStringLiteral("auto_short_loop") : QStringLiteral("auto_long_loop"),
      QStringLiteral("%1..%2 (%3 cyc)").arg(res.loopStartSamples).arg(res.loopEndSamples).arg(res.detectedCycles));
#endif
  rebakeItem(selectedIndex_);
  syncControlsFromItem(selectedIndex_);
  lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
  updateRamSummary();
  updatePreviewAndInfo(selectedIndex_);
  if (!res.summary.empty()) {
    diagnosticLabel_->setText(QString::fromStdString(res.summary));
  }
  scheduleSongPreviewRefresh();
}

void FmToSampleDialog::onAutoFitRam() {
  if (isVisible() && plan_.items.size() >= 2u) {
    GenesisBankBakePlan workingPlan = plan_;
    const akseq::play::AkaoBank bankCopy = sourceBank_;
    std::vector<FmBakeResult> newBakes(workingPlan.items.size());
    runWithLoadingProgress(
        this, theme_, false, locText("fm2smp.progress.title"), locText("fm2smp.progress.autofit"),
        [&](LoadingProgressReporter& reporter) {
          reporter.setProgress(5, locText("fm2smp.progress.autofit").toStdString());
          autoFitFmBakePlanToBudget(bankCopy, workingPlan);
          const int total = std::max(1, static_cast<int>(workingPlan.items.size()));
          for (std::size_t idx = 0; idx < workingPlan.items.size(); ++idx) {
            const auto& item = workingPlan.items[idx];
            reporter.setProgress(10 + (static_cast<int>(idx) * 90) / total, item.name);
            if (item.sourceKind == GenesisInstrumentSourceKind::PsgTone ||
                item.sourceKind == GenesisInstrumentSourceKind::PsgNoise) {
              PsgBakeOptions psgOpt = item.psgOptions;
              if (psgOpt.targetDriverId.empty()) psgOpt.targetDriverId = workingPlan.targetDriverId;
              newBakes[idx] = bakePsgVoiceToSample(item.sourceKind, psgOpt);
            } else if (item.rowIndex < bankCopy.genesisPatches.size() &&
                       bankCopy.genesisPatches[item.rowIndex].hasFm) {
              FmBakeOptions opt = item.options;
              opt.useSmartLoop = true;
              if (opt.targetDriverId.empty()) opt.targetDriverId = workingPlan.targetDriverId;
              auto baked = bakeFmPatchToSample(bankCopy.genesisPatches[item.rowIndex].fm, opt);
              if (baked.ok()) {
                newBakes[idx] = std::move(baked.value);
              } else {
                FmBakeResult errRes;
                errRes.notes.push_back(baked.error.detail);
                newBakes[idx] = std::move(errRes);
              }
            }
          }
          reporter.setProgress(100, "Done");
        });
    plan_ = std::move(workingPlan);
    cachedBakes_ = std::move(newBakes);
#if AKSEQ_FM_PRESET_TRAINER
    recordTrainAction(-1, QStringLiteral("auto_fit_ram"), QStringLiteral("applied"));
#endif
    for (int i = 0; i < static_cast<int>(plan_.items.size()); ++i) updateTableRow(i);
    updateRamSummary();
    if (selectedIndex_ >= 0) updatePreviewAndInfo(selectedIndex_);
    sliderMaxSamples_ = 0;
    if (selectedIndex_ >= 0) {
      syncControlsFromItem(selectedIndex_);
      lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
    }
    scheduleSongPreviewRefresh();
    return;
  }
  autoFitFmBakePlanToBudget(sourceBank_, plan_);
#if AKSEQ_FM_PRESET_TRAINER
  recordTrainAction(-1, QStringLiteral("auto_fit_ram"), QStringLiteral("applied"));
#endif
  rebakeAll();
  sliderMaxSamples_ = 0;
  if (selectedIndex_ >= 0) {
    syncControlsFromItem(selectedIndex_);
    lockedLoopSpan_ = std::max(4, lastLoopEnd_ - lastLoopStart_);
  }
  scheduleSongPreviewRefresh();
}

void FmToSampleDialog::onApplyClicked() {
  stopSongPreview();
  if (stopAudition_) stopAudition_();
  auto baked = runWithLoadingProgress(
      this, theme_, !isVisible(), locText("fm2smp.progress.title"),
      locText("fm2smp.progress.baking"),
      [&](LoadingProgressReporter& reporter) {
        return bakeGenesisBankWithPlan(
            sourceBank_, plan_, nullptr,
            [&](int done, int total, std::string_view itemName) {
              const int pct = total > 0 ? std::clamp((done * 100) / total, 0, 100) : 0;
              reporter.setProgress(pct, std::string(itemName));
            });
      });
  if (!baked.ok()) {
    diagnosticLabel_->setText(QString::fromStdString(baked.error.detail));
    return;
  }
#if AKSEQ_FM_PRESET_TRAINER
  if (trainPresetCheck_ && trainPresetCheck_->isChecked() && trainDirty_) {
    (void)saveTrainingLogEntry();
  }
#endif
  result_ = std::move(baked.value);
  accept();
}

#if AKSEQ_FM_PRESET_TRAINER
void FmToSampleDialog::resetTrainingBaseline(const QString& reason) {
  trainBaselineItems_ = plan_.items;
  trainActionLog_.clear();
  trainDirty_ = false;
  const auto preset = static_cast<FmConversionPreset>(presetCombo_->currentData().toInt());
  TrainActionEntry entry;
  entry.itemIndex = -1;
  entry.action = reason;
  entry.toVal = presetIdString(preset);
  trainActionLog_.push_back(entry);
}

void FmToSampleDialog::recordTrainAction(int itemIndex, const QString& action,
                                         const QString& value, bool coalesce) {
  if (!trainPresetCheck_ || !trainPresetCheck_->isChecked() || syncLock_) return;
  if (coalesce && !trainActionLog_.empty() &&
      trainActionLog_.back().itemIndex == itemIndex &&
      trainActionLog_.back().action == action) {
    trainActionLog_.back().toVal = value;
  } else {
    TrainActionEntry entry;
    entry.itemIndex = itemIndex;
    entry.action = action;
    entry.toVal = value;
    trainActionLog_.push_back(entry);
  }
  trainDirty_ = true;
}

QString FmToSampleDialog::resolveTrainingLogPath() const {
  const QString appDir = QCoreApplication::applicationDirPath();
  const QStringList candidates = {
      QDir::currentPath() + QStringLiteral("/scratch"),
      QDir::cleanPath(appDir + QStringLiteral("/../../scratch")),
      QStringLiteral("C:/AI_Work/Akao_Sequencer/scratch"),
  };
  for (const QString& dir : candidates) {
    if (QFileInfo::exists(dir) && QFileInfo(dir).isDir()) {
      return QDir(dir).filePath(QStringLiteral("fm_preset_training.jsonl"));
    }
  }
  return QDir(appDir).filePath(QStringLiteral("fm_preset_training.jsonl"));
}

bool FmToSampleDialog::saveTrainingLogEntry(const QString& overridePath, QString* outPath) {
  const QString path = overridePath.isEmpty() ? resolveTrainingLogPath() : overridePath;
  if (outPath != nullptr) *outPath = path;
  QDir().mkpath(QFileInfo(path).absolutePath());

  const auto preset = static_cast<FmConversionPreset>(presetCombo_->currentData().toInt());
  QJsonObject root;
  root.insert(QStringLiteral("timestamp"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
  root.insert(QStringLiteral("trainedPreset"), presetIdString(preset));
  root.insert(QStringLiteral("targetDriverId"), QString::fromStdString(plan_.targetDriverId));
  root.insert(QStringLiteral("ramBudgetBytes"), static_cast<qint64>(plan_.ramBudgetBytes));

  QJsonArray itemsArr;
  for (std::size_t i = 0; i < plan_.items.size(); ++i) {
    const auto& cur = plan_.items[i];
    QJsonObject io;
    io.insert(QStringLiteral("index"), static_cast<int>(i));
    io.insert(QStringLiteral("rowIndex"), static_cast<int>(cur.rowIndex));
    io.insert(QStringLiteral("name"), QString::fromStdString(cur.name));
    io.insert(QStringLiteral("suggestedRootKey"), cur.suggestedRootKey);
    if (cur.sourceKind == GenesisInstrumentSourceKind::Fm) {
      io.insert(QStringLiteral("sourceKind"), QStringLiteral("Fm"));
      if (cur.rowIndex < sourceBank_.genesisPatches.size() && sourceBank_.genesisPatches[cur.rowIndex].hasFm) {
        io.insert(QStringLiteral("patch"), fmPatchToJson(sourceBank_.genesisPatches[cur.rowIndex].fm));
      }
      QJsonObject analysisObj;
      analysisObj.insert(QStringLiteral("alg"), static_cast<int>(cur.analysis.algorithm));
      analysisObj.insert(QStringLiteral("carrierCount"), cur.analysis.carrierCount);
      analysisObj.insert(QStringLiteral("hasDetune"), cur.analysis.hasDetune);
      analysisObj.insert(QStringLiteral("hasCarrierDetune"), cur.analysis.hasCarrierDetune);
      analysisObj.insert(QStringLiteral("estimatedBeatHz"), cur.analysis.estimatedBeatHz);
      analysisObj.insert(QStringLiteral("estimatedPhaseCycleMs"), cur.analysis.estimatedPhaseCycleMs);
      analysisObj.insert(QStringLiteral("estimatedModSettleMs"), cur.analysis.estimatedModSettleMs);
      analysisObj.insert(QStringLiteral("isPercussive"), cur.analysis.isPercussive);
      io.insert(QStringLiteral("analysis"), analysisObj);
      if (i < trainBaselineItems_.size() &&
          trainBaselineItems_[i].sourceKind == GenesisInstrumentSourceKind::Fm) {
        io.insert(QStringLiteral("baseline"), fmOptionsToJson(trainBaselineItems_[i].options));
        io.insert(QStringLiteral("changedFields"),
                  diffFmOptions(trainBaselineItems_[i].options, cur.options));
      }
      io.insert(QStringLiteral("final"), fmOptionsToJson(cur.options));
    } else {
      io.insert(QStringLiteral("sourceKind"),
                cur.sourceKind == GenesisInstrumentSourceKind::PsgTone
                    ? QStringLiteral("PsgTone")
                    : QStringLiteral("PsgNoise"));
      if (i < trainBaselineItems_.size() &&
          trainBaselineItems_[i].sourceKind == cur.sourceKind) {
        io.insert(QStringLiteral("baseline"), psgOptionsToJson(trainBaselineItems_[i].psgOptions));
        io.insert(QStringLiteral("changedFields"),
                  diffPsgOptions(trainBaselineItems_[i].psgOptions, cur.psgOptions));
      }
      io.insert(QStringLiteral("final"), psgOptionsToJson(cur.psgOptions));
    }
    if (i < cachedBakes_.size()) {
      const auto& b = cachedBakes_[i];
      QJsonObject bakeObj;
      bakeObj.insert(QStringLiteral("pcmSamples"), static_cast<qint64>(b.pcm.size()));
      bakeObj.insert(QStringLiteral("sampleRate"), static_cast<int>(b.sampleRate));
      bakeObj.insert(QStringLiteral("loopStart"), static_cast<qint64>(b.loopStart));
      bakeObj.insert(QStringLiteral("loopEnd"), static_cast<qint64>(b.loopEnd));
      bakeObj.insert(QStringLiteral("brrBytes"), static_cast<qint64>(b.brrBytes));
      bakeObj.insert(QStringLiteral("spuBytes"), static_cast<qint64>(b.spuBytes));
      bakeObj.insert(QStringLiteral("usesHardwareNoise"), b.usesHardwareNoise);
      io.insert(QStringLiteral("baked"), bakeObj);
    }
    itemsArr.push_back(io);
  }
  root.insert(QStringLiteral("items"), itemsArr);

  QJsonArray actionsArr;
  for (const auto& entry : trainActionLog_) {
    QJsonObject ao;
    ao.insert(QStringLiteral("item"), entry.itemIndex);
    ao.insert(QStringLiteral("action"), entry.action);
    if (!entry.fromVal.isEmpty()) ao.insert(QStringLiteral("from"), entry.fromVal);
    ao.insert(QStringLiteral("value"), entry.toVal);
    actionsArr.push_back(ao);
  }
  root.insert(QStringLiteral("actions"), actionsArr);

  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
    return false;
  }
  file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
  file.write("\n");
  file.close();
  trainDirty_ = false;
  return true;
}
#endif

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

bool FmToSampleDialog::runLoopLockSelfTest(std::string* outReport) {
  auto fail = [&](const std::string& msg) {
    if (outReport != nullptr) *outReport = "FAIL: " + msg;
    return false;
  };
  int fmIdx = -1;
  for (int i = 0; i < static_cast<int>(plan_.items.size()); ++i) {
    if (plan_.items[static_cast<std::size_t>(i)].sourceKind == GenesisInstrumentSourceKind::Fm) {
      fmIdx = i;
      break;
    }
  }
  if (fmIdx < 0) return fail("no FM item in dialog");
  selectItem(fmIdx);

  // 1. Default preset on sustained FM must pick a looped mode (not OneShot) + auto loop bounds.
  const auto& firstOpt = plan_.items[static_cast<std::size_t>(fmIdx)].options;
  if (firstOpt.loopMode != FmLoopMode::AttackPlusShortLoop &&
      firstOpt.loopMode != FmLoopMode::ShortLoopWithPhaseEnvelope &&
      firstOpt.loopMode != FmLoopMode::PhaseCycleLoop) {
    return fail("default preset did not pick a looped mode");
  }
  if (firstOpt.loopStartSamples < 0 || firstOpt.loopEndSamples <= firstOpt.loopStartSamples) {
    return fail("default preset did not populate auto loop bounds");
  }

  // 2. Unlocked explicit bounds: 4000..4500 (span = 500).
  loopLockBtn_->setChecked(false);
  loopStartSlider_->setValue(4000);
  loopEndSlider_->setValue(4500);
  const int maxBefore = loopStartSlider_->maximum();
  const FmBakeResult bakedBefore = cachedBakes_[static_cast<std::size_t>(fmIdx)];
  const auto& itemOpt = plan_.items[static_cast<std::size_t>(fmIdx)].options;
  const double effRate = static_cast<double>(std::clamp<unsigned>(
      itemOpt.sampleRate / static_cast<unsigned>(std::max(1, itemOpt.decimationFactor)),
      4000u, 48000u));

  // 3. Locked start move by -553 samples: end must move by exact -553, range must not shrink,
  //    exact untrimmed loop span must stay 500, fineTuneCents == 0, and audible loop Hz must match.
  loopLockBtn_->setChecked(true);
  loopStartSlider_->setValue(4000 - 553);
  if (loopStartSpin_->value() != 3447 || loopEndSpin_->value() != 3947) {
    return fail("locked start -553 expected 3447..3947, got " +
                std::to_string(loopStartSpin_->value()) + ".." +
                std::to_string(loopEndSpin_->value()));
  }
  if (loopStartSlider_->maximum() != maxBefore || loopEndSlider_->maximum() != maxBefore) {
    return fail("slider range changed during locked start drag");
  }
  const FmBakeResult bakedAfter = cachedBakes_[static_cast<std::size_t>(fmIdx)];
  if ((bakedBefore.untrimmedLoopEnd - bakedBefore.untrimmedLoopStart) != 500u ||
      (bakedAfter.untrimmedLoopEnd - bakedAfter.untrimmedLoopStart) != 500u) {
    return fail("exact loop span drifted during locked move");
  }
  if (bakedBefore.fineTuneCents != 0 || bakedAfter.fineTuneCents != 0) {
    return fail("fineTuneCents double-compensation non-zero after block alignment");
  }
  auto audibleLoopHz = [&](const FmBakeResult& b) {
    const double loopLen = static_cast<double>(std::max<std::uint32_t>(1u, b.loopEnd - b.loopStart));
    const double expectedOut = 500.0 * (static_cast<double>(b.sampleRate) / effRate);
    const double copies = std::max(1.0, std::round(loopLen / std::max(1.0, expectedOut)));
    return (static_cast<double>(b.sampleRate) * copies) / loopLen;
  };
  const double centsDrift = std::abs(1200.0 * std::log2(audibleLoopHz(bakedBefore) / audibleLoopHz(bakedAfter)));
  if (centsDrift >= 2.0) {
    return fail("locked move shifted loop pitch by " + std::to_string(centsDrift) + " cents");
  }

  // 4. Locked end move by +211 samples: start must move by exact +211.
  loopEndSlider_->setValue(3947 + 211);
  if (loopStartSpin_->value() != 3658 || loopEndSpin_->value() != 4158) {
    return fail("locked end +211 expected 3658..4158, got " +
                std::to_string(loopStartSpin_->value()) + ".." +
                std::to_string(loopEndSpin_->value()));
  }

  // 5. Auto end materialization on lock + exact -553 move.
  loopLockBtn_->setChecked(false);
  loopEndSpin_->setValue(0);
  const int s0 = loopStartSpin_->value();
  loopLockBtn_->setChecked(true);
  const int e0 = loopEndSpin_->value();
  if (e0 <= s0) {
    return fail("locking with Auto end did not materialize numeric loop end");
  }
  loopStartSlider_->setValue(s0 - 553);
  if (loopStartSpin_->value() != s0 - 553 || loopEndSpin_->value() != e0 - 553) {
    return fail("locked auto-materialized start -553 expected " +
                std::to_string(s0 - 553) + ".." + std::to_string(e0 - 553) + ", got " +
                std::to_string(loopStartSpin_->value()) + ".." +
                std::to_string(loopEndSpin_->value()));
  }

#if AKSEQ_FM_PRESET_TRAINER
  // 6. Diagnostic preset training mode JSONL logger round-trip.
  {
    QTemporaryDir tmpDir;
    if (!tmpDir.isValid()) return fail("could not create temp dir for trainer test");
    const QString logPath = tmpDir.filePath(QStringLiteral("train_test.jsonl"));
    trainPresetCheck_->setChecked(true);
    const bool prevTrim = trimBeforeCheck_->isChecked();
    trimBeforeCheck_->setChecked(!prevTrim);
    if (!saveTrainingLogEntry(logPath)) {
      trainPresetCheck_->setChecked(false);
      return fail("saveTrainingLogEntry returned false");
    }
    trimBeforeCheck_->setChecked(prevTrim);
    trainPresetCheck_->setChecked(false);

    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
      return fail("could not read back trainer log");
    }
    const QByteArray line = f.readLine().trimmed();
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
      return fail("trainer log JSON parse failed");
    }
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("trainedPreset")).toString().isEmpty() ||
        obj.value(QStringLiteral("items")).toArray().isEmpty() ||
        obj.value(QStringLiteral("actions")).toArray().isEmpty()) {
      return fail("trainer log missing trainedPreset/items/actions");
    }
    bool sawTrimStart = false;
    for (const auto& iv : obj.value(QStringLiteral("items")).toArray()) {
      const QJsonArray changed = iv.toObject().value(QStringLiteral("changedFields")).toArray();
      for (const auto& cv : changed) {
        if (cv.toString() == QLatin1String("trimStart")) sawTrimStart = true;
      }
    }
    if (!sawTrimStart) return fail("trainer log did not record trimStart change");
  }
#endif

  // 6b. Changing sample rate or loop mode must never leave Loop End slider at 0 (left edge).
  {
    loopLockBtn_->setChecked(false);
    setComboByUIntData(baseRateCombo_, 22050u);
    if (loopEndSlider_->value() <= 0) {
      return fail("changing sample rate left loopEndSlider_ at 0");
    }
    setComboByIntData(loopModeCombo_, static_cast<int>(FmLoopMode::PhaseCycleLoop));
    if (loopEndSlider_->value() <= 0) {
      return fail("switching to PhaseCycleLoop left loopEndSlider_ at 0");
    }
    setComboByIntData(loopModeCombo_, static_cast<int>(FmLoopMode::AttackPlusShortLoop));
    if (loopEndSlider_->value() <= 0) {
      return fail("switching back to AttackPlusShortLoop left loopEndSlider_ at 0");
    }
  }

  if (outReport != nullptr) {
    *outReport = "PASS (default short loop, exact -553/+211 delta, auto-end materialize, stable range, trainer JSONL, loop-end non-zero)";
  }
  return true;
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
