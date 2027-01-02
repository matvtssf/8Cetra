#include "sample_to_fm_dialog.h"

#include "playback.h"

#include "akseq/loc/loc.h"
#include "akseq/codec/genesis/fm_bake.h"
#include "akseq/play/loop_alignment.h"
#include "akseq/sf2/sf2_export.h"
#include "dialog_chrome.h"
#include "knob.h"
#include "transport_button.h"
#include "value_spin.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QIntValidator>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStringList>
#include <QTableWidget>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QTextStream>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace akseq::ui {
namespace {

constexpr double kPi = 3.14159265358979323846;

constexpr std::array<std::uint8_t, 8> kYmAlgCarrierMask{
    0x08u, 0x08u, 0x08u, 0x08u, 0x0Au, 0x0Eu, 0x0Eu, 0x0Fu};

}  // namespace

// Dedicated YM2612 4-operator algorithm topology diagram painted purely with Theme colors.
// Highlights carriers with theme_.accent, modulators with neutral raised cards, routes
// modulation arrows between operators, and draws OP1's self-feedback loop.
class FmAlgorithmDiagram : public QWidget {
 public:
  explicit FmAlgorithmDiagram(const Theme& theme, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme) {
    setObjectName(QStringLiteral("sampleToFmAlgorithmDiagram"));
    setMinimumSize(210, 176);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  }

  void setAlgorithm(int algorithm, int feedback) {
    const int alg = std::clamp(algorithm, 0, 7);
    const int fb = std::clamp(feedback, 0, 7);
    if (alg == algorithm_ && fb == feedback_) return;
    algorithm_ = alg;
    feedback_ = fb;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QRectF bounds = rect().adjusted(1, 1, -1, -1);
    p.setPen(QPen(theme_.border, 1.0));
    p.setBrush(theme_.panelBg);
    p.drawRoundedRect(bounds, 5.0, 5.0);

    const qreal outX = bounds.right() - 32.0;
    const QRectF area(bounds.left() + 10, bounds.top() + 16,
                      std::max(120.0, (outX - 10.0) - (bounds.left() + 10)),
                      std::max(96.0, bounds.height() - 40));
    const qreal boxW = std::clamp(area.width() * 0.18, 24.0, 32.0);
    const qreal boxH = std::clamp(area.height() * 0.16, 18.0, 24.0);

    // Normalized (x 0..1, y 0..1) operator center coordinates for each YM2612 algorithm.
    struct Pos { qreal x; qreal y; };
    static constexpr std::array<std::array<Pos, 4>, 8> kPos{{
        {{{0.11, 0.54}, {0.37, 0.54}, {0.63, 0.54}, {0.89, 0.54}}},  // 0: 1->2->3->4
        {{{0.15, 0.30}, {0.15, 0.74}, {0.52, 0.52}, {0.88, 0.52}}},  // 1: (1+2)->3->4
        {{{0.48, 0.28}, {0.15, 0.74}, {0.50, 0.74}, {0.88, 0.52}}},  // 2: 1->4, 2->3->4
        {{{0.15, 0.28}, {0.50, 0.28}, {0.50, 0.74}, {0.88, 0.52}}},  // 3: 1->2->4, 3->4
        {{{0.28, 0.30}, {0.80, 0.30}, {0.28, 0.74}, {0.80, 0.74}}},  // 4: 1->2, 3->4
        {{{0.20, 0.52}, {0.80, 0.20}, {0.80, 0.52}, {0.80, 0.84}}},  // 5: 1->(2,3,4)
        {{{0.26, 0.22}, {0.80, 0.22}, {0.80, 0.54}, {0.80, 0.86}}},  // 6: 1->2, 3, 4
        {{{0.52, 0.16}, {0.52, 0.40}, {0.52, 0.64}, {0.52, 0.88}}},  // 7: 1,2,3,4 -> OUT
    }};

    std::array<QRectF, 4> boxes{};
    for (int i = 0; i < 4; ++i) {
      const qreal cx = area.left() + kPos[static_cast<std::size_t>(algorithm_)][static_cast<std::size_t>(i)].x * area.width();
      const qreal cy = area.top() + kPos[static_cast<std::size_t>(algorithm_)][static_cast<std::size_t>(i)].y * area.height();
      boxes[static_cast<std::size_t>(i)] = QRectF(cx - boxW * 0.5, cy - boxH * 0.5, boxW, boxH);
    }

    const auto drawArrow = [&](QPointF a, QPointF b, const QColor& col) {
      p.setPen(QPen(col, 1.4));
      p.drawLine(a, b);
      const qreal dx = b.x() - a.x();
      const qreal dy = b.y() - a.y();
      const qreal len = std::hypot(dx, dy);
      if (len > 4.0) {
        const qreal ux = dx / len;
        const qreal uy = dy / len;
        const QPointF p1(b.x() - ux * 5.0 - uy * 2.8, b.y() - uy * 5.0 + ux * 2.8);
        const QPointF p2(b.x() - ux * 5.0 + uy * 2.8, b.y() - uy * 5.0 - ux * 2.8);
        p.setBrush(col);
        p.drawPolygon(QPolygonF{b, p1, p2});
      }
    };

    const auto connectOp = [&](int from, int to) {
      const QRectF& a = boxes[static_cast<std::size_t>(from)];
      const QRectF& b = boxes[static_cast<std::size_t>(to)];
      drawArrow(QPointF(a.right(), a.center().y()), QPointF(b.left(), b.center().y()), theme_.textDim);
    };

    switch (algorithm_) {
      case 0: connectOp(0, 1); connectOp(1, 2); connectOp(2, 3); break;
      case 1: connectOp(0, 2); connectOp(1, 2); connectOp(2, 3); break;
      case 2: connectOp(0, 3); connectOp(1, 2); connectOp(2, 3); break;
      case 3: connectOp(0, 1); connectOp(1, 3); connectOp(2, 3); break;
      case 4: connectOp(0, 1); connectOp(2, 3); break;
      case 5: connectOp(0, 1); connectOp(0, 2); connectOp(0, 3); break;
      case 6: connectOp(0, 1); break;
      default: break;
    }

    // OP1 self-feedback loop above box 0.
    {
      const QRectF& b0 = boxes[0];
      QPen fbPen(feedback_ > 0 ? theme_.accent : theme_.textFaint, feedback_ > 0 ? 1.4 : 1.0,
                 feedback_ > 0 ? Qt::SolidLine : Qt::DotLine);
      p.setPen(fbPen);
      p.setBrush(Qt::NoBrush);
      const qreal topY = std::max(area.top() - 6.0, b0.top() - 10.0);
      QPainterPath path;
      path.moveTo(b0.center().x() + 6.0, b0.top());
      path.lineTo(b0.center().x() + 6.0, topY);
      path.lineTo(b0.center().x() - 6.0, topY);
      path.lineTo(b0.center().x() - 6.0, b0.top());
      p.drawPath(path);
    }

    // Output bus & carrier taps.
    const std::uint8_t carrierMask = kYmAlgCarrierMask[static_cast<std::size_t>(algorithm_)];
    p.setPen(QPen(theme_.accent, 1.6));
    p.drawLine(QPointF(outX, area.top() + 4), QPointF(outX, area.bottom() - 4));
    QFont outFont = font();
    outFont.setPixelSize(9);
    outFont.setBold(true);
    p.setFont(outFont);
    p.setPen(theme_.accent);
    p.drawText(QRectF(outX + 2, area.top(), 28, area.height()), Qt::AlignCenter, QStringLiteral("OUT"));

    for (int i = 0; i < 4; ++i) {
      if ((carrierMask & (1u << i)) == 0) continue;
      const QRectF& bi = boxes[static_cast<std::size_t>(i)];
      drawArrow(QPointF(bi.right(), bi.center().y()), QPointF(outX, bi.center().y()), theme_.accent);
    }

    // Draw operator boxes last so labels sit crisp on top of arrows.
    QFont opFont = font();
    opFont.setPixelSize(11);
    opFont.setBold(true);
    p.setFont(opFont);
    for (int i = 0; i < 4; ++i) {
      const bool carrier = (carrierMask & (1u << i)) != 0;
      QColor fill = carrier ? theme_.accent : theme_.panelAltBg;
      if (carrier) fill.setAlpha(48);
      p.setPen(QPen(carrier ? theme_.accent : theme_.border, carrier ? 1.6 : 1.0));
      p.setBrush(fill);
      p.drawRoundedRect(boxes[static_cast<std::size_t>(i)], 4.0, 4.0);
      p.setPen(carrier ? theme_.textPrimary : theme_.textDim);
      p.drawText(boxes[static_cast<std::size_t>(i)], Qt::AlignCenter,
                 QStringLiteral("%1").arg(i + 1));
    }

    // Bottom legend chips: Carrier vs Modulator.
    const qreal legY = bounds.bottom() - 18.0;
    QFont legFont = font();
    legFont.setPixelSize(9);
    p.setFont(legFont);
    QColor carFill = theme_.accent;
    carFill.setAlpha(48);
    p.setPen(QPen(theme_.accent, 1.2));
    p.setBrush(carFill);
    p.drawRoundedRect(QRectF(bounds.left() + 10, legY + 2, 10, 10), 2.5, 2.5);
    p.setPen(theme_.textDim);
    p.drawText(QRectF(bounds.left() + 24, legY, 54, 14), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Carrier"));
    p.setPen(QPen(theme_.border, 1.0));
    p.setBrush(theme_.panelAltBg);
    p.drawRoundedRect(QRectF(bounds.left() + 86, legY + 2, 10, 10), 2.5, 2.5);
    p.setPen(theme_.textDim);
    p.drawText(QRectF(bounds.left() + 100, legY, 68, 14), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("Modulator"));
  }

 private:
  Theme theme_;
  int algorithm_ = 0;
  int feedback_ = 0;
};

namespace {

[[nodiscard]] QString locText(const char* key) {
  return QString::fromStdString(akseq::loc::tr(key));
}

[[nodiscard]] QString locText(const char* key,
                              std::initializer_list<akseq::loc::Substitution> values) {
  return QString::fromStdString(akseq::loc::tr(key, values));
}

QString formatShortTime(double seconds) {
  if (seconds < 1.0) return QStringLiteral("%1 ms").arg(static_cast<int>(std::lround(seconds * 1000.0)));
  return QStringLiteral("%1 s").arg(seconds, 0, 'f', 2);
}

std::vector<float> displayEnvelope(const std::vector<std::int16_t>& pcm, int points) {
  std::vector<float> env(static_cast<std::size_t>(std::max(1, points)), 0.0f);
  if (pcm.empty()) return env;
  double peak = 0.0;
  for (int e = 0; e < points; ++e) {
    const std::size_t begin = (pcm.size() * static_cast<std::size_t>(e)) / static_cast<std::size_t>(points);
    const std::size_t end = std::max(begin + 1, (pcm.size() * static_cast<std::size_t>(e + 1)) /
                                                  static_cast<std::size_t>(points));
    double sum = 0.0;
    std::size_t count = 0;
    for (std::size_t i = begin; i < std::min(end, pcm.size()); ++i) {
      const double v = static_cast<double>(pcm[i]) / 32768.0;
      sum += v * v;
      ++count;
    }
    const double rms = count > 0 ? std::sqrt(sum / static_cast<double>(count)) : 0.0;
    env[static_cast<std::size_t>(e)] = static_cast<float>(rms);
    peak = std::max(peak, rms);
  }
  if (peak > 1.0e-9) {
    for (float& v : env) v = static_cast<float>(static_cast<double>(v) / peak);
  }
  return env;
}

std::vector<float> displayHarmonics(const std::vector<std::int16_t>& pcm, double sampleRate,
                                    double f0, int count = 16) {
  std::vector<float> out(static_cast<std::size_t>(std::max(1, count)), 0.0f);
  if (pcm.size() < 128 || sampleRate <= 0.0 || !(f0 > 0.0)) return out;
  const std::size_t start = pcm.size() >= 2048 ? std::min(pcm.size() - 2048, pcm.size() / 5) : 0;
  const std::size_t length = std::min<std::size_t>(2048, pcm.size() - start);
  if (length < 64) return out;
  std::vector<double> window(length);
  double windowSum = 0.0;
  for (std::size_t i = 0; i < length; ++i) {
    window[i] = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) /
                                     static_cast<double>(length - 1));
    windowSum += window[i];
  }
  double peak = 0.0;
  std::vector<double> amps(static_cast<std::size_t>(count), 0.0);
  for (int k = 1; k <= count; ++k) {
    const double hz = f0 * static_cast<double>(k);
    if (hz >= sampleRate * 0.5) break;
    const double omega = 2.0 * kPi * std::fmod(hz, sampleRate) / sampleRate;
    const double rotCos = std::cos(omega);
    const double rotSin = std::sin(omega);
    double c = 1.0;
    double s = 0.0;
    double re = 0.0;
    double im = 0.0;
    for (std::size_t i = 0; i < length; ++i) {
      const double x = static_cast<double>(pcm[start + i]) / 32768.0 * window[i];
      re += x * c;
      im -= x * s;
      const double nextC = c * rotCos - s * rotSin;
      const double nextS = s * rotCos + c * rotSin;
      c = nextC;
      s = nextS;
    }
    const double amp = windowSum > 0.0 ? 2.0 * std::hypot(re, im) / windowSum : 0.0;
    amps[static_cast<std::size_t>(k - 1)] = amp;
    peak = std::max(peak, amp);
  }
  for (int k = 0; k < count; ++k) {
    out[static_cast<std::size_t>(k)] =
        peak > 1.0e-12 ? static_cast<float>(amps[static_cast<std::size_t>(k)] / peak) : 0.0f;
  }
  return out;
}

double midiToHz(double key) { return 440.0 * std::pow(2.0, (key - 69.0) / 12.0); }

ValueSpin* makeValueSpin(const Theme& theme, int lo, int hi, int value, int width,
                         const QString& objectName, QWidget* parent) {
  auto* spin = new ValueSpin(theme, parent);
  spin->configure(lo, hi, std::clamp(value, lo, hi), std::numeric_limits<int>::min());
  spin->setFixedWidth(width);
  spin->setFixedHeight(26);
  spin->setObjectName(objectName);
  return spin;
}

QLabel* makeCaption(const QString& text, QWidget* parent) {
  auto* label = new QLabel(text, parent);
  label->setObjectName(QStringLiteral("formLabel"));
  return label;
}

QLabel* makeHint(const QString& text, QWidget* parent) {
  auto* label = new QLabel(text, parent);
  label->setObjectName(QStringLiteral("formHint"));
  label->setWordWrap(true);
  return label;
}

}  // namespace

// ---------------------------------------------------------------------------
// Chart
// ---------------------------------------------------------------------------

class SampleToFmChart final : public QWidget {
 public:
  enum class Mode { Waveform, Envelope, Harmonics };

  SampleToFmChart(const Theme& theme, Mode mode, QWidget* parent = nullptr)
      : QWidget(parent), theme_(theme), mode_(mode) {
    setObjectName(mode == Mode::Waveform ? QStringLiteral("sampleToFmWaveChart")
                                          : mode == Mode::Envelope ? QStringLiteral("sampleToFmEnvelopeChart")
                                                                   : QStringLiteral("sampleToFmHarmonicChart"));
    setMinimumHeight(118);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  }

  void setWaveforms(const std::vector<std::int16_t>& source, unsigned sourceRate,
                    const std::vector<std::int16_t>& result, unsigned resultRate) {
    sourceWave_ = source;
    resultWave_ = result;
    sourceRate_ = sourceRate;
    resultRate_ = resultRate;
    update();
  }

  void setEnvelopes(const std::vector<float>& source, const std::vector<float>& result) {
    sourceEnv_ = source;
    resultEnv_ = result;
    update();
  }

  void setHarmonics(const std::vector<float>& source, const std::vector<float>& result) {
    sourceHarm_ = source;
    resultHarm_ = result;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const QRect full = rect().adjusted(0, 0, -1, -1);
    painter.fillRect(full, theme_.panelAltBg);
    painter.setPen(theme_.border);
    painter.drawRect(full);
    QFont small = font();
    small.setPointSizeF(std::max(7.0, small.pointSizeF() - 1.0));
    painter.setFont(small);
    const QRect plot = rect().adjusted(10, 22, -10, -9);
    if (plot.width() < 20 || plot.height() < 16) return;
    const auto drawLegend = [&](const QString& sourceName, const QString& resultName) {
      int x = 10;
      const QFontMetrics fm(small);
      painter.setPen(theme_.textFaint);
      painter.drawText(x, 15, sourceName);
      x += fm.horizontalAdvance(sourceName) + 8;
      painter.setPen(theme_.accent);
      painter.drawText(x, 15, resultName);
    };
    const auto drawGrid = [&]() {
      painter.save();
      QPen grid(theme_.gridLine);
      grid.setWidthF(1.0);
      painter.setPen(grid);
      for (int i = 1; i < 4; ++i) {
        const int y = plot.top() + (plot.height() * i) / 4;
        painter.drawLine(plot.left(), y, plot.right(), y);
      }
      painter.setPen(theme_.border);
      painter.drawLine(plot.left(), plot.center().y(), plot.right(), plot.center().y());
      painter.restore();
    };
    if (mode_ == Mode::Waveform) {
      drawLegend(locText("smp2fm.chart.source"), locText("smp2fm.chart.result"));
      drawGrid();
      const auto drawWave = [&](const std::vector<std::int16_t>& samples, const QColor& color) {
        if (samples.empty()) return;
        QColor c = color;
        c.setAlpha(205);
        QPen pen(c, 1.1);
        painter.setPen(pen);
        const int w = plot.width();
        const int mid = plot.center().y();
        const double half = static_cast<double>(plot.height()) * 0.46;
        for (int x = 0; x < w; ++x) {
          const std::size_t begin = (samples.size() * static_cast<std::size_t>(x)) / static_cast<std::size_t>(w);
          const std::size_t end = std::max(begin + 1, (samples.size() * static_cast<std::size_t>(x + 1)) /
                                                        static_cast<std::size_t>(w));
          std::int16_t lo = 32767;
          std::int16_t hi = -32768;
          for (std::size_t i = begin; i < std::min(end, samples.size()); ++i) {
            lo = std::min(lo, samples[i]);
            hi = std::max(hi, samples[i]);
          }
          if (begin >= samples.size()) break;
          const double yHi = mid - static_cast<double>(hi) / 32768.0 * half;
          const double yLo = mid - static_cast<double>(lo) / 32768.0 * half;
          painter.drawLine(QPointF(plot.left() + x, yHi), QPointF(plot.left() + x, yLo));
        }
      };
      drawWave(sourceWave_, theme_.textFaint);
      drawWave(resultWave_, theme_.accent);
      return;
    }
    if (mode_ == Mode::Envelope) {
      drawLegend(locText("smp2fm.chart.source"), locText("smp2fm.chart.result"));
      drawGrid();
      const auto drawEnv = [&](const std::vector<float>& env, const QColor& color, double width) {
        if (env.size() < 2) return;
        QColor c = color;
        c.setAlpha(220);
        painter.setPen(QPen(c, width));
        QPainterPath path;
        for (std::size_t i = 0; i < env.size(); ++i) {
          const double x = static_cast<double>(plot.left()) +
                           static_cast<double>(i) / static_cast<double>(env.size() - 1) *
                               static_cast<double>(plot.width());
          const double y = static_cast<double>(plot.bottom()) -
                           std::clamp(static_cast<double>(env[i]), 0.0, 1.0) *
                               static_cast<double>(plot.height());
          if (i == 0) path.moveTo(x, y);
          else path.lineTo(x, y);
        }
        painter.drawPath(path);
      };
      drawEnv(sourceEnv_, theme_.textFaint, 1.4);
      drawEnv(resultEnv_, theme_.accent, 1.6);
      return;
    }
    drawLegend(locText("smp2fm.chart.source"), locText("smp2fm.chart.result"));
    const int count = std::max({1, static_cast<int>(sourceHarm_.size()), static_cast<int>(resultHarm_.size())});
    const double slot = static_cast<double>(plot.width()) / static_cast<double>(count);
    const double barWidth = std::max(1.5, slot * 0.32);
    const auto drawHarmonicSet = [&](const std::vector<float>& h, const QColor& color, double offset) {
      QColor c = color;
      c.setAlpha(215);
      painter.setPen(Qt::NoPen);
      painter.setBrush(c);
      for (int i = 0; i < count && i < static_cast<int>(h.size()); ++i) {
        const double x = static_cast<double>(plot.left()) + slot * static_cast<double>(i) +
                         slot * offset;
        const double height = std::clamp(static_cast<double>(h[static_cast<std::size_t>(i)]), 0.0, 1.0) *
                              static_cast<double>(plot.height());
        painter.drawRect(QRectF(x, static_cast<double>(plot.bottom()) - height, barWidth, height));
      }
    };
    drawHarmonicSet(sourceHarm_, theme_.textFaint, 0.10);
    drawHarmonicSet(resultHarm_, theme_.accent, 0.54);
    painter.setPen(theme_.textFaint);
    for (int i = 0; i < count; i += 4) {
      const double x = static_cast<double>(plot.left()) + slot * static_cast<double>(i);
      painter.drawText(QPointF(x, plot.bottom() + 8), QString::number(i + 1));
    }
  }

 private:
  Theme theme_;
  Mode mode_ = Mode::Waveform;
  std::vector<std::int16_t> sourceWave_;
  std::vector<std::int16_t> resultWave_;
  unsigned sourceRate_ = 44100;
  unsigned resultRate_ = 44100;
  std::vector<float> sourceEnv_;
  std::vector<float> resultEnv_;
  std::vector<float> sourceHarm_;
  std::vector<float> resultHarm_;
};

// ---------------------------------------------------------------------------
// Dialog
// ---------------------------------------------------------------------------

SampleToFmDialog::SampleToFmDialog(const Theme& theme,
                                   const akseq::play::AkaoBank* sourceBank,
                                   QWidget* parent)
    : QDialog(parent), theme_(theme), sourceBank_(sourceBank) {
  setWindowTitle(locText("smp2fm.title"));
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setMinimumSize(1240, 760);
  resize(1400, 896);
  setStyleSheet(theme_.dialogStyleSheet());
  buildUi();
  populateSourceTable();
  if (!sources_.empty()) {
    selectSourceRow(0);
  } else {
    updateTargetUi();
    updateModeUi();
    updateApplyState();
  }
  // Headless selection aid: the dialog's source table uses zero-based row indices.
  const int requestedSource = qEnvironmentVariableIntValue("AKSEQ_SMP2FM_UI_SOURCE");
  if (requestedSource > 0 && requestedSource < static_cast<int>(sources_.size())) {
    selectSourceRow(requestedSource);
  }
  // Headless aids for the list search and the per-row DAC designation.
  const QString search = qEnvironmentVariable("AKSEQ_SMP2FM_UI_SEARCH");
  if (!search.isEmpty() && sourceSearch_ != nullptr) {
    sourceSearch_->setText(search);
  }
  const QString dacRows = qEnvironmentVariable("AKSEQ_SMP2FM_UI_DAC_ROWS");
  if (!dacRows.isEmpty()) {
    for (const QString& part : dacRows.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
      bool ok = false;
      const int bankRow = part.trimmed().toInt(&ok);
      if (ok && bankRow >= 0) setSampleDacForCheck(bankRow, true);
    }
  }
  // Inert capture aid: lets a headless check photograph the DAC/Sega CD/X32
  // pages of the same dialog without a live click client.
  const QString uiState = qEnvironmentVariable("AKSEQ_SMP2FM_UI_STATE");
  if (uiState == QLatin1String("dac-segacd") || uiState == QLatin1String("dac-32x")) {
    targetCombo_->setCurrentIndex(uiState == QLatin1String("dac-segacd") ? 1 : 2);
    modeCombo_->setCurrentIndex(0);
    if (destinationCombo_->currentData().toString() !=
        QString::number(uiState == QLatin1String("dac-segacd") ? 1 : 2)) {
      destinationCombo_->setCurrentIndex(uiState == QLatin1String("dac-segacd") ? 1 : 2);
    }
  } else if (uiState == QLatin1String("psg-tone") || uiState == QLatin1String("psg-noise")) {
    // Capture aid for the PSG options page: the mode's options stack only shows that page
    // when PSG Tone or PSG Noise is selected through the real mode combo.
    setCurrentMode(uiState == QLatin1String("psg-tone")
                       ? akseq::codec::genesis::SampleToFmMode::PsgTone
                       : akseq::codec::genesis::SampleToFmMode::PsgNoise);
    updateModeUi();
  }
  // Inert unless a diagnostic run asks for a report.  This exercises the
  // shipping dialog path (worker, editor load, preview callbacks) without
  // changing anything a normal user can reach.
  const QString uiReportPath = qEnvironmentVariable("AKSEQ_SMP2FM_UI_REPORT");
  const bool uiAutoAccept = qEnvironmentVariableIsSet("AKSEQ_SMP2FM_UI_ACCEPT");
  const bool uiAutoAll = qEnvironmentVariableIsSet("AKSEQ_SMP2FM_UI_AUTO_ALL");
  if (!uiReportPath.isEmpty() || uiAutoAccept || uiAutoAll) {
    previewCallback_ = [](const PreviewRequest&) {};
    stopPreviewCallback_ = []() {};
    QTimer::singleShot(150, this, [this, uiReportPath, uiAutoAccept, uiAutoAll]() {
      if (uiAutoAll) {
        if (!uiReportPath.isEmpty()) {
          QFile file(uiReportPath);
          if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream out(&file);
            out << "autoAll=1\n" << summary() << "\n";
          }
        }
        startAutoConvert();
        return;
      }
      const bool dacMode = currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy;
      const bool fitted = dacMode ? false : fitNowForCheck();
      previewSource();
      previewResult();
      if (!uiReportPath.isEmpty()) {
        QFile file(uiReportPath);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream out(&file);
        out << "fitted=" << (fitted ? 1 : 0) << "\n";
        out << summary() << "\n";
        out << "mode=" << modeCombo_->currentIndex() << " target=" << targetCombo_->currentIndex()
            << " destination=" << destinationCombo_->currentData().toInt() << "\n";
        out << previewSummary() << "\n";
        if (qEnvironmentVariableIsSet("AKSEQ_SMP2FM_UI_EDIT") &&
            selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
          const double beforeScore = candidates_[static_cast<std::size_t>(selectedCandidate_)].score;
          const int beforeMul = opKnobs_[0][0]->value();
          opKnobs_[0][0]->setValue(beforeMul == 1 ? 2 : 1);
          evaluateEditedPatchNow();
          const double afterScore = candidates_[static_cast<std::size_t>(selectedCandidate_)].score;
          out << "edit=" << beforeMul << "->" << opKnobs_[0][0]->value()
              << " score=" << beforeScore << "->" << afterScore << "\n";
        }
        if (dacMode) {
          out << "dacOk=" << (dacPreview_.ok ? 1 : 0) << " dacFrames=" << dacPreview_.pcm.size()
              << " dacRate=" << dacPreview_.sampleRate << " dacBytes=" << dacPreview_.encodedBytes << "\n";
        }
        if (selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
          out << "op0=";
          for (int col = 0; col < 10; ++col) {
            out << (col == 0 ? "" : ",") << opKnobs_[0][static_cast<std::size_t>(col)]->value();
          }
          out << "\n";
          out << "feedback=" << feedbackSpin_->value() << " algorithm=" << algorithmSpin_->value() << "\n";
        }
        }
      }
      if (uiAutoAccept) {
        applyAndAccept();
      }
    });
  }
}

SampleToFmDialog::~SampleToFmDialog() {
  stopSongPreview();
  cancelAndJoinWorker();
  if (previewPlayback_ != nullptr) previewPlayback_->stopAudition();
}

void SampleToFmDialog::setPreviewCallback(PreviewFn fn, StopPreviewFn stop) {
  previewCallback_ = std::move(fn);
  stopPreviewCallback_ = std::move(stop);
}

void SampleToFmDialog::setPreviewSongCallback(PreviewSongFn fn, StopPreviewSongFn stop,
                                              UpdatePreviewSongFn liveUpdate) {
  previewSongCallback_ = std::move(fn);
  stopPreviewSongCallback_ = std::move(stop);
  updatePreviewSongCallback_ = std::move(liveUpdate);
  if (previewSongBtn_ != nullptr) {
    previewSongBtn_->setVisible(previewSongCallback_ != nullptr);
  }
}

void SampleToFmDialog::setExistingConvertedBank(const akseq::play::AkaoBank* convertedBank) {
  existingConvertedBank_ = convertedBank;
  populateSourceTable();
  if (!sources_.empty()) {
    int initialRow = 0;
    for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
      if (sources_[static_cast<std::size_t>(i)].usedInSong) {
        initialRow = i;
        break;
      }
    }
    selectSourceRow(initialRow);
  }
}

void SampleToFmDialog::setUsedBankRows(std::vector<int> bankRows) {
  usedBankRows_.clear();
  for (int row : bankRows) {
    if (row >= 0) usedBankRows_.insert(row);
  }
  int firstUsedListIndex = -1;
  if (sourceTable_ != nullptr) {
    const QSignalBlocker blocker(sourceTable_);
    for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
      SourceRow& src = sources_[static_cast<std::size_t>(i)];
      src.usedInSong = usedBankRows_.count(static_cast<int>(src.bankRow)) != 0;
      if (src.usedInSong && firstUsedListIndex < 0) firstUsedListIndex = i;
      updateSourceRowVisuals(i);
    }
  }
  // Auto-select the first instrument actually used by the current song when
  // no explicit headless row override is active.
  if (firstUsedListIndex >= 0 && firstUsedListIndex != selectedSource_ &&
      !qEnvironmentVariableIsSet("AKSEQ_SMP2FM_UI_SOURCE") && !(workerRunning_ && batchWorker_)) {
    selectSourceRow(firstUsedListIndex);
  }
  if (firstUsedListIndex >= 0 && sourceTable_ != nullptr) {
    if (QTableWidgetItem* firstItem = sourceTable_->item(firstUsedListIndex, 0)) {
      sourceTable_->scrollToItem(firstItem, QAbstractItemView::PositionAtCenter);
    }
  }
}

void SampleToFmDialog::setSongTracks(std::vector<SongTrackInfo> tracks,
                                     bool suggestOverflowRouting) {
  trackRoutes_.clear();
  trackRoutes_.reserve(tracks.size());
  for (SongTrackInfo& info : tracks) {
    TrackRouteRow row;
    row.info = std::move(info);
    trackRoutes_.push_back(row);
  }
  suggestOverflowRouting_ = suggestOverflowRouting;
  populateTrackTable();
}

int SampleToFmDialog::listIndexForBankRow(int bankRow) const {
  if (bankRow < 0) return -1;
  for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
    if (sources_[static_cast<std::size_t>(i)].bankRow == static_cast<std::size_t>(bankRow)) {
      return i;
    }
  }
  return -1;
}

akseq::config::GenesisPatch SampleToFmDialog::psgPatchForTrack(const TrackRouteRow& row,
                                                               bool noise) const {
  using namespace akseq::codec::genesis;
  config::GenesisPatch patch;
  patch.kind = noise ? config::GenesisVoiceKind::PsgNoise : config::GenesisVoiceKind::PsgTone;
  patch.hasFm = false;
  patch.psgGain = 0.7;
  patch.psgEnvActive = false;
  patch.sourceChannel = noise ? 3 : -1;
  const int listIndex = listIndexForBankRow(row.info.primaryBankRow);
  if (listIndex < 0) return patch;
  const SampleToFmSource source = sourceAt(listIndex);
  if (source.pcm.empty()) return patch;
  SampleToFmOptions opts = collectOptions();
  opts.mode = noise ? SampleToFmMode::PsgNoise : SampleToFmMode::PsgTone;
  opts.fitKey = source.rootKey >= 0 ? source.rootKey : opts.fitKey;
  const SampleToFmPsgResult converted = convertSampleToPsg(source, opts);
  if (!converted.ok) return patch;
  patch = converted.patch;
  patch.kind = noise ? config::GenesisVoiceKind::PsgNoise : config::GenesisVoiceKind::PsgTone;
  patch.hasFm = false;
  if (!noise) patch.sourceChannel = -1;
  return patch;
}

void SampleToFmDialog::populateTrackTable() {
  if (trackTable_ == nullptr) return;
  const bool hasTracks = !trackRoutes_.empty();
  if (trackTitleLabel_ != nullptr) trackTitleLabel_->setVisible(hasTracks);
  trackTable_->setVisible(hasTracks);
  if (trackHintLabel_ != nullptr) trackHintLabel_->setVisible(hasTracks);
  trackTable_->setRowCount(static_cast<int>(trackRoutes_.size()));
  int melodicFmSeen = 0;
  for (int i = 0; i < static_cast<int>(trackRoutes_.size()); ++i) {
    TrackRouteRow& row = trackRoutes_[static_cast<std::size_t>(i)];
    auto* number = new QTableWidgetItem(QString::number(row.info.trackIndex + 1));
    number->setTextAlignment(Qt::AlignCenter);
    trackTable_->setItem(i, 0, number);
    const std::string fallbackName = "Track " + std::to_string(row.info.trackIndex + 1);
    trackTable_->setItem(i, 1, new QTableWidgetItem(
                                    QString::fromStdString(row.info.name.empty() ? fallbackName
                                                                                 : row.info.name)));
    auto* combo = new QComboBox(trackTable_);
    combo->setObjectName(QStringLiteral("sampleToFmTrackRoute%1").arg(row.info.trackIndex));
    combo->setMinimumWidth(132);
    combo->addItem(locText("smp2fm.track.auto"), 0);
    combo->addItem(locText("smp2fm.track.fm"), 1);
    combo->addItem(locText("smp2fm.track.psg_tone"), 2);
    combo->addItem(locText("smp2fm.track.psg_noise"), 3);
    int defaultChoice = 0;
    if (existingConvertedBank_ != nullptr && row.info.trackIndex >= 0 &&
        static_cast<std::size_t>(row.info.trackIndex) <
            existingConvertedBank_->genesisTrackRoutes.size()) {
      const auto& saved =
          existingConvertedBank_->genesisTrackRoutes[static_cast<std::size_t>(row.info.trackIndex)];
      if (saved.active) {
        if (saved.kind == akseq::config::GenesisVoiceKind::Fm) {
          defaultChoice = 1;
        } else if (saved.kind == akseq::config::GenesisVoiceKind::PsgTone) {
          defaultChoice = 2;
        } else if (saved.kind == akseq::config::GenesisVoiceKind::PsgNoise) {
          defaultChoice = 3;
        }
      }
    } else if (suggestOverflowRouting_ && !row.info.percussion) {
      const int listIndex = listIndexForBankRow(row.info.primaryBankRow);
      const bool melodicSource =
          listIndex < 0 ||
          sources_[static_cast<std::size_t>(listIndex)].mode ==
              akseq::codec::genesis::SampleToFmMode::FmRebuild;
      if (melodicSource) {
        ++melodicFmSeen;
        if (melodicFmSeen > 6 && melodicFmSeen <= 9) defaultChoice = 2;
      }
    }
    const int index = combo->findData(defaultChoice);
    combo->setCurrentIndex(index >= 0 ? index : 0);
    connect(combo, &QComboBox::currentIndexChanged, this, [this](int) {
      scheduleSongPreviewRefresh();
    });
    row.combo = combo;
    trackTable_->setCellWidget(i, 2, combo);
  }
}

std::vector<akseq::play::AkaoBank::GenesisTrackRoute>
SampleToFmDialog::genesisTrackRoutes() const {
  std::size_t count = 0;
  for (const TrackRouteRow& row : trackRoutes_) {
    if (row.info.trackIndex >= 0) {
      count = std::max(count, static_cast<std::size_t>(row.info.trackIndex) + 1u);
    }
  }
  std::vector<akseq::play::AkaoBank::GenesisTrackRoute> routes(count);
  for (const TrackRouteRow& row : trackRoutes_) {
    if (row.combo == nullptr || row.info.trackIndex < 0) continue;
    const int choice = row.combo->currentData().toInt();
    if (choice <= 0) continue;
    auto& route = routes[static_cast<std::size_t>(row.info.trackIndex)];
    route.active = true;
    if (choice == 1) {
      route.kind = akseq::config::GenesisVoiceKind::Fm;
      continue;
    }
    const bool noise = choice == 3;
    route.kind = noise ? akseq::config::GenesisVoiceKind::PsgNoise
                       : akseq::config::GenesisVoiceKind::PsgTone;
    route.psgPatch = psgPatchForTrack(row, noise);
    route.psgPatch.kind = route.kind;
    route.psgPatch.hasFm = false;
  }
  return routes;
}

void SampleToFmDialog::stopSongPreview() {
  if (songPreviewRefreshTimer_ != nullptr) songPreviewRefreshTimer_->stop();
  if (!songPreviewPlaying_) return;
  songPreviewPlaying_ = false;
  if (stopPreviewSongCallback_) stopPreviewSongCallback_();
  if (previewSongBtn_ != nullptr) {
    setModalSongPreviewButtonState(previewSongBtn_, theme_, false, locText("modal.previewSong"),
                                   locText("modal.stopPreview"));
  }
}

void SampleToFmDialog::scheduleSongPreviewRefresh() {
  if (!songPreviewPlaying_ || (!previewSongCallback_ && !updatePreviewSongCallback_) ||
      songPreviewRefreshTimer_ == nullptr) {
    return;
  }
  songPreviewRefreshTimer_->start(75);
}

void SampleToFmDialog::toggleSongPreview() {
  if (songPreviewPlaying_) {
    stopSongPreview();
    return;
  }
  if (!previewSongCallback_) return;
  stopPreview();
  if (editDebounce_ != nullptr && editDebounce_->isActive()) {
    editDebounce_->stop();
    evaluateEditedPatchNow();
  }
  songPreviewPlaying_ = true;
  if (previewSongBtn_ != nullptr) {
    setModalSongPreviewButtonState(previewSongBtn_, theme_, true, locText("modal.previewSong"),
                                   locText("modal.stopPreview"));
  }
  const auto target =
      static_cast<akseq::codec::genesis::SampleToFmTarget>(targetCombo_->currentData().toInt());
  songPreviewTarget_ = target;
  previewSongCallback_(target, collectPendingConversions(), genesisTrackRoutes());
}

void SampleToFmDialog::setInitialTarget(akseq::codec::genesis::SampleToFmTarget target) {
  if (targetCombo_ != nullptr) targetCombo_->setCurrentIndex(static_cast<int>(target));
}

void SampleToFmDialog::setSourceImage(std::vector<std::uint8_t> image) {
  sourceImage_ = std::move(image);
  const int keepBankRow = selectedBankRow_;
  cancelAndJoinWorker();
  stopPreview();
  populateSourceTable();
  if (!sources_.empty()) {
    int pick = 0;
    if (keepBankRow >= 0) {
      for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
        if (static_cast<int>(sources_[static_cast<std::size_t>(i)].bankRow) == keepBankRow) {
          pick = i;
          break;
        }
      }
    }
    selectSourceRow(pick);
  } else {
    selectedSource_ = -1;
    selectedBankRow_ = -1;
    sourceData_ = {};
    candidates_.clear();
    selectedCandidate_ = -1;
    result_ = {};
    dacPreview_ = {};
    rebuildCandidateTable();
    updateSourceHeader();
    updateCharts();
    updateApplyState();
  }
}

void SampleToFmDialog::buildUi() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(14, 12, 14, 12);
  root->setSpacing(8);

  // Header
  auto* headerRow = new QHBoxLayout();
  headerRow->setSpacing(10);
  auto* titleColumn = new QVBoxLayout();
  titleColumn->setSpacing(1);
  titleLabel_ = new QLabel(locText("smp2fm.title"), this);
  titleLabel_->setObjectName(QStringLiteral("dialogTitle"));
  titleColumn->addWidget(titleLabel_);
  auto* subtitle = makeHint(locText("smp2fm.subtitle"), this);
  subtitle->setWordWrap(false);
  titleColumn->addWidget(subtitle);
  headerRow->addLayout(titleColumn);
  headerRow->addStretch(1);
  auto* headerClose = makeModalCloseButton(this);
  headerRow->addWidget(headerClose);
  root->addLayout(headerRow);

  // Target row
  auto* targetRow = new QHBoxLayout();
  targetRow->setSpacing(8);
  targetRow->addWidget(makeCaption(locText("smp2fm.target"), this));
  targetCombo_ = new QComboBox(this);
  targetCombo_->setObjectName(QStringLiteral("sampleToFmTarget"));
  for (int i = 0; i < 4; ++i) {
    const auto target = static_cast<akseq::codec::genesis::SampleToFmTarget>(i);
    targetCombo_->addItem(QString::fromUtf8(akseq::codec::genesis::sampleToFmTargetName(target)), i);
  }
  targetRow->addWidget(targetCombo_);
  capabilityLabel_ = makeHint(QString(), this);
  capabilityLabel_->setWordWrap(false);
  targetRow->addWidget(capabilityLabel_, 1);
  root->addLayout(targetRow);

  // Main splitter
  auto* splitter = new QSplitter(Qt::Horizontal, this);
  splitter->setObjectName(QStringLiteral("sampleToFmSplitter"));
  splitter->setChildrenCollapsible(false);

  auto* leftCard = new QFrame(splitter);
  leftCard->setObjectName(QStringLiteral("sampleToFmSourceCard"));
  leftCard->setMinimumWidth(450);
  leftCard->setMaximumWidth(560);
  auto* leftLayout = new QVBoxLayout(leftCard);
  leftLayout->setContentsMargins(10, 10, 10, 10);
  leftLayout->setSpacing(6);
  leftLayout->addWidget(makeCaption(locText("smp2fm.source.title"), leftCard));
  sourceSearch_ = new QLineEdit(leftCard);
  sourceSearch_->setObjectName(QStringLiteral("sampleToFmSourceSearch"));
  sourceSearch_->setPlaceholderText(locText("smp2fm.source.search"));
  sourceSearch_->setClearButtonEnabled(true);
  leftLayout->addWidget(sourceSearch_);
  sourceTable_ = new QTableWidget(leftCard);
  sourceTable_->setObjectName(QStringLiteral("sampleToFmSourceTable"));
  sourceTable_->setColumnCount(5);
  sourceTable_->setHorizontalHeaderLabels({QStringLiteral("#"), locText("smp2fm.source.col.name"),
                                           locText("smp2fm.source.col.info"),
                                           locText("smp2fm.source.col.dac"),
                                           locText("smp2fm.source.col.status")});
  sourceTable_->verticalHeader()->setVisible(false);
  sourceTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  sourceTable_->setSelectionMode(QAbstractItemView::SingleSelection);
  sourceTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  sourceTable_->setShowGrid(false);
  sourceTable_->setStyleSheet(QStringLiteral(
      "QTableWidget#sampleToFmSourceTable::item { padding: 2px 5px; } "
      "QTableWidget#sampleToFmSourceTable QHeaderView::section { padding: 4px 5px; }"));
  sourceTable_->horizontalHeader()->setMinimumSectionSize(28);
  sourceTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  sourceTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  sourceTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
  sourceTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
  sourceTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
  if (QTableWidgetItem* dacHeader = sourceTable_->horizontalHeaderItem(3)) {
    dacHeader->setToolTip(locText("smp2fm.source.dac.hint"));
  }
  leftLayout->addWidget(sourceTable_, 1);
  auto* leftHint = makeHint(locText("smp2fm.source.hint"), leftCard);
  leftLayout->addWidget(leftHint);
  trackTitleLabel_ = makeCaption(locText("smp2fm.track.title"), leftCard);
  leftLayout->addWidget(trackTitleLabel_);
  trackTable_ = new QTableWidget(0, 3, leftCard);
  trackTable_->setObjectName(QStringLiteral("sampleToFmTrackTable"));
  trackTable_->setHorizontalHeaderLabels({QStringLiteral("#"), locText("smp2fm.track.col.track"),
                                          locText("smp2fm.track.col.chip")});
  trackTable_->verticalHeader()->setVisible(false);
  trackTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
  trackTable_->setSelectionMode(QAbstractItemView::NoSelection);
  trackTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  trackTable_->setShowGrid(false);
  trackTable_->verticalHeader()->setDefaultSectionSize(26);
  trackTable_->horizontalHeader()->setMinimumSectionSize(28);
  trackTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
  trackTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  trackTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Fixed);
  trackTable_->setColumnWidth(2, 142);
  trackTable_->setMinimumHeight(240);
  trackTable_->setMaximumHeight(260);
  leftLayout->addWidget(trackTable_);
  trackHintLabel_ = makeHint(locText("smp2fm.track.hint"), leftCard);
  trackHintLabel_->setObjectName(QStringLiteral("sampleToFmTrackHint"));
  trackHintLabel_->setWordWrap(true);
  leftLayout->addWidget(trackHintLabel_);
  splitter->addWidget(leftCard);

  auto* rightCard = new QFrame(splitter);
  rightCard->setObjectName(QStringLiteral("sampleToFmWorkCard"));
  auto* rightLayout = new QVBoxLayout(rightCard);
  rightLayout->setContentsMargins(12, 10, 12, 10);
  rightLayout->setSpacing(7);

  auto* sourceHead = new QHBoxLayout();
  sourceHead->setSpacing(8);
  sourceTitleLabel_ = new QLabel(locText("smp2fm.source.empty"), rightCard);
  sourceTitleLabel_->setObjectName(QStringLiteral("panelHeader"));
  sourceMetaLabel_ = makeHint(QString(), rightCard);
  sourceMetaLabel_->setWordWrap(false);
  sourceHead->addWidget(sourceTitleLabel_);
  sourceHead->addWidget(sourceMetaLabel_);
  sourceHead->addStretch(1);
  rightLayout->addLayout(sourceHead);

  analysisLabel_ = makeHint(locText("smp2fm.analysis.waiting"), rightCard);
  analysisLabel_->setObjectName(QStringLiteral("sampleToFmAnalysis"));
  analysisLabel_->setWordWrap(true);
  rightLayout->addWidget(analysisLabel_);
  recommendationLabel_ = makeHint(QString(), rightCard);
  recommendationLabel_->setObjectName(QStringLiteral("sampleToFmRecommendation"));
  recommendationLabel_->setWordWrap(true);
  rightLayout->addWidget(recommendationLabel_);

  auto* modeRow = new QHBoxLayout();
  modeRow->setSpacing(8);
  modeRow->addWidget(makeCaption(locText("smp2fm.method"), rightCard));
  modeCombo_ = new QComboBox(rightCard);
  modeCombo_->setObjectName(QStringLiteral("sampleToFmMode"));
  modeCombo_->addItem(locText("smp2fm.mode.dac"),
                      static_cast<int>(akseq::codec::genesis::SampleToFmMode::DacCopy));
  modeCombo_->addItem(locText("smp2fm.mode.fm"),
                      static_cast<int>(akseq::codec::genesis::SampleToFmMode::FmRebuild));
  modeCombo_->addItem(locText("smp2fm.mode.psg_tone"),
                      static_cast<int>(akseq::codec::genesis::SampleToFmMode::PsgTone));
  modeCombo_->addItem(locText("smp2fm.mode.psg_noise"),
                      static_cast<int>(akseq::codec::genesis::SampleToFmMode::PsgNoise));
  modeCombo_->setCurrentIndex(1);
  modeRow->addWidget(modeCombo_);
  destinationLabel_ = makeCaption(locText("smp2fm.output"), rightCard);
  modeRow->addSpacing(8);
  modeRow->addWidget(destinationLabel_);
  destinationCombo_ = new QComboBox(rightCard);
  destinationCombo_->setObjectName(QStringLiteral("sampleToFmDestination"));
  modeRow->addWidget(destinationCombo_);
  modeRow->addStretch(1);
  seedLabel_ = makeCaption(locText("smp2fm.seed"), rightCard);
  seedSpin_ = makeValueSpin(theme_, 1, 999999, 1, 82, QStringLiteral("sampleToFmSeed"), rightCard);
  seedSpin_->setToolTip(locText("smp2fm.seed.hint"));
  modeRow->addWidget(seedLabel_);
  modeRow->addWidget(seedSpin_);
  fitButton_ = new QPushButton(locText("smp2fm.fit"), rightCard);
  fitButton_->setObjectName(QStringLiteral("sampleToFmFitButton"));
  fitButton_->setToolTip(locText("smp2fm.fit.hint"));
  modeRow->addWidget(fitButton_);
  rightLayout->addLayout(modeRow);

  // Options stack: page 0 = DAC copy, page 1 = FM rebuild.
  modeOptionsStack_ = new QStackedWidget(rightCard);
  modeOptionsStack_->setObjectName(QStringLiteral("sampleToFmOptions"));
  auto* dacPage = new QFrame(modeOptionsStack_);
  auto* dacLayout = new QHBoxLayout(dacPage);
  dacLayout->setContentsMargins(10, 7, 10, 7);
  dacLayout->setSpacing(10);
  normalizeCheck_ = new QCheckBox(locText("smp2fm.normalize"), dacPage);
  normalizeCheck_->setObjectName(QStringLiteral("sampleToFmNormalize"));
  normalizeCheck_->setChecked(true);
  quantizeCheck_ = new QCheckBox(locText("smp2fm.quantize"), dacPage);
  quantizeCheck_->setObjectName(QStringLiteral("sampleToFmQuantize"));
  quantizeCheck_->setChecked(true);
  jitterCheck_ = new QCheckBox(locText("smp2fm.jitter"), dacPage);
  jitterCheck_->setObjectName(QStringLiteral("sampleToFmJitter"));
  jitterAmountSpin_ =
      makeValueSpin(theme_, 0, 100, 35, 62, QStringLiteral("sampleToFmJitterAmount"), dacPage);
  auto* jitterUnit = makeHint(QStringLiteral("%"), dacPage);
  loopCheck_ = new QCheckBox(locText("smp2fm.loop"), dacPage);
  loopCheck_->setObjectName(QStringLiteral("sampleToFmLoop"));
  dacLayout->addWidget(normalizeCheck_);
  dacLayout->addWidget(quantizeCheck_);
  dacLayout->addWidget(jitterCheck_);
  dacLayout->addWidget(jitterAmountSpin_);
  dacLayout->addWidget(jitterUnit);
  dacLayout->addWidget(loopCheck_);
  auto* dacNote = makeHint(locText("smp2fm.dac.note"), dacPage);
  dacLayout->addWidget(dacNote, 1);
  modeOptionsStack_->addWidget(dacPage);

  auto* fmPage = new QFrame(modeOptionsStack_);
  auto* fmLayout = new QVBoxLayout(fmPage);
  fmLayout->setContentsMargins(10, 7, 10, 7);
  fmLayout->setSpacing(6);
  auto* fmTop = new QHBoxLayout();
  fmTop->setSpacing(8);
  fmTop->addWidget(makeCaption(locText("smp2fm.rootkey"), fmPage));
  rootKeySpin_ = makeValueSpin(theme_, 0, 127, 60, 62, QStringLiteral("sampleToFmRootKey"), fmPage);
  rootKeySpin_->setToolTip(locText("smp2fm.rootkey.hint"));
  fmTop->addWidget(rootKeySpin_);
  fmTop->addSpacing(12);
  fmTop->addWidget(makeCaption(locText("smp2fm.quality"), fmPage));
  qualityCombo_ = new QComboBox(fmPage);
  qualityCombo_->setObjectName(QStringLiteral("sampleToFmQuality"));
  qualityCombo_->addItem(locText("smp2fm.quality.fast"));
  qualityCombo_->addItem(locText("smp2fm.quality.balanced"));
  qualityCombo_->addItem(locText("smp2fm.quality.thorough"));
  qualityCombo_->setCurrentIndex(1);
  fmTop->addWidget(qualityCombo_);
  fmTop->addSpacing(12);
  fmTop->addWidget(makeCaption(locText("smp2fm.objective"), fmPage));
  const std::array<const char*, 3> weightKeys{
      "smp2fm.weight.harmonic", "smp2fm.weight.envelope", "smp2fm.weight.attack"};
  const std::array<int, 3> weightDefaults{50, 32, 25};
  for (int i = 0; i < 3; ++i) {
    auto* label = makeCaption(locText(weightKeys[static_cast<std::size_t>(i)]), fmPage);
    weightSliders_[static_cast<std::size_t>(i)] = new QSlider(Qt::Horizontal, fmPage);
    weightSliders_[static_cast<std::size_t>(i)]->setRange(0, 100);
    weightSliders_[static_cast<std::size_t>(i)]->setValue(weightDefaults[static_cast<std::size_t>(i)]);
    weightSliders_[static_cast<std::size_t>(i)]->setMinimumWidth(64);
    weightSliders_[static_cast<std::size_t>(i)]->setMaximumWidth(110);
    weightValueLabels_[static_cast<std::size_t>(i)] =
        makeHint(QString::number(weightDefaults[static_cast<std::size_t>(i)]), fmPage);
    weightValueLabels_[static_cast<std::size_t>(i)]->setMinimumWidth(22);
    weightValueLabels_[static_cast<std::size_t>(i)]->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    fmTop->addWidget(label);
    fmTop->addWidget(weightSliders_[static_cast<std::size_t>(i)]);
    fmTop->addWidget(weightValueLabels_[static_cast<std::size_t>(i)]);
  }
  fmTop->addStretch(1);
  fmLayout->addLayout(fmTop);
  auto* algorithmRow = new QHBoxLayout();
  algorithmRow->setSpacing(6);
  algorithmRow->addWidget(makeCaption(locText("smp2fm.algorithms"), fmPage));
  for (int i = 0; i < 8; ++i) {
    auto* check = new QCheckBox(QString::number(i), fmPage);
    check->setObjectName(QStringLiteral("sampleToFmAlg%1").arg(i));
    check->setChecked(true);
    algorithmChecks_[static_cast<std::size_t>(i)] = check;
    algorithmRow->addWidget(check);
  }
  algorithmRow->addSpacing(10);
  fitDetuneCheck_ = new QCheckBox(locText("smp2fm.fit.detune"), fmPage);
  fitDetuneCheck_->setObjectName(QStringLiteral("sampleToFmFitDetune"));
  fitDetuneCheck_->setChecked(true);
  fitAttackSustainCheck_ = new QCheckBox(locText("smp2fm.fit.attacksustain"), fmPage);
  fitAttackSustainCheck_->setObjectName(QStringLiteral("sampleToFmFitAttackSustain"));
  fitAttackSustainCheck_->setChecked(true);
  fitTimeMorphCheck_ = new QCheckBox(locText("smp2fm.fit.morph"), fmPage);
  fitTimeMorphCheck_->setObjectName(QStringLiteral("sampleToFmFitMorph"));
  fitTimeMorphCheck_->setChecked(false);
  fitTimeMorphCheck_->setToolTip(locText("smp2fm.fit.morph.hint"));
  morphStepSpin_ =
      makeValueSpin(theme_, 15, 200, 40, 62, QStringLiteral("sampleToFmMorphStep"), fmPage);
  auto* morphStepUnit = makeHint(QStringLiteral("ms"), fmPage);
  morphStepSpin_->setEnabled(false);
  algorithmRow->addWidget(fitDetuneCheck_);
  algorithmRow->addWidget(fitAttackSustainCheck_);
  algorithmRow->addWidget(fitTimeMorphCheck_);
  algorithmRow->addWidget(morphStepSpin_);
  algorithmRow->addWidget(morphStepUnit);
  algorithmRow->addStretch(1);
  fmLayout->addLayout(algorithmRow);
  connect(fitTimeMorphCheck_, &QCheckBox::toggled, this,
          [this](bool checked) { morphStepSpin_->setEnabled(checked); });
  modeOptionsStack_->addWidget(fmPage);

  auto* psgPage = new QFrame(modeOptionsStack_);
  auto* psgLayout = new QHBoxLayout(psgPage);
  psgLayout->setContentsMargins(10, 7, 10, 7);
  psgLayout->setSpacing(10);
  psgLayout->addWidget(makeCaption(locText("smp2fm.psg.noise_type"), psgPage));
  psgNoiseTypeCombo_ = new QComboBox(psgPage);
  psgNoiseTypeCombo_->setObjectName(QStringLiteral("sampleToFmPsgNoiseType"));
  psgNoiseTypeCombo_->addItem(locText("smp2fm.psg.noise.auto"), 0);
  psgNoiseTypeCombo_->addItem(locText("smp2fm.psg.noise.white"), 1);
  psgNoiseTypeCombo_->addItem(locText("smp2fm.psg.noise.periodic"), 2);
  psgLayout->addWidget(psgNoiseTypeCombo_);
  psgInfoLabel_ = makeHint(locText("smp2fm.psg.note"), psgPage);
  psgInfoLabel_->setObjectName(QStringLiteral("sampleToFmPsgInfo"));
  psgInfoLabel_->setWordWrap(true);
  psgLayout->addWidget(psgInfoLabel_, 1);
  modeOptionsStack_->addWidget(psgPage);

  rightLayout->addWidget(modeOptionsStack_);

  chartTabs_ = new QTabWidget(rightCard);
  chartTabs_->setObjectName(QStringLiteral("sampleToFmCharts"));
  waveformChart_ = new SampleToFmChart(theme_, SampleToFmChart::Mode::Waveform, chartTabs_);
  envelopeChart_ = new SampleToFmChart(theme_, SampleToFmChart::Mode::Envelope, chartTabs_);
  harmonicChart_ = new SampleToFmChart(theme_, SampleToFmChart::Mode::Harmonics, chartTabs_);
  chartTabs_->addTab(waveformChart_, locText("smp2fm.chart.wave"));
  chartTabs_->addTab(envelopeChart_, locText("smp2fm.chart.envelope"));
  chartTabs_->addTab(harmonicChart_, locText("smp2fm.chart.harmonics"));
  chartTabs_->setMinimumHeight(112);
  chartTabs_->setMaximumHeight(134);
  rightLayout->addWidget(chartTabs_, 0);

  // Lower row: dedicated algorithm diagram pane on the left, operator editor on the right.
  auto* lowerRow = new QHBoxLayout();
  lowerRow->setSpacing(8);
  algorithmBox_ = new QGroupBox(
      locText("smp2fm.alg.diagram", {{"alg", "0"}, {"fb", "0"}}), rightCard);
  algorithmBox_->setObjectName(QStringLiteral("sampleToFmAlgorithmBox"));
  algorithmBox_->setMinimumWidth(210);
  algorithmBox_->setMaximumWidth(226);
  auto* algBoxLayout = new QVBoxLayout(algorithmBox_);
  algBoxLayout->setContentsMargins(6, 6, 6, 6);
  algBoxLayout->setSpacing(4);
  algorithmDiagram_ = new FmAlgorithmDiagram(theme_, algorithmBox_);
  algBoxLayout->addWidget(algorithmDiagram_, 1);
  lowerRow->addWidget(algorithmBox_, 0);

  auto* editorBox = new QGroupBox(locText("smp2fm.editor.title"), rightCard);
  editorBox_ = editorBox;
  editorBox->setObjectName(QStringLiteral("sampleToFmEditorBox"));
  auto* editorLayout = new QVBoxLayout(editorBox);
  editorLayout->setContentsMargins(8, 6, 8, 6);
  editorLayout->setSpacing(6);

  auto* channelRow = new QHBoxLayout();
  channelRow->setSpacing(4);
  auto* algCap = makeCaption(QStringLiteral("Alg"), editorBox);
  algCap->setToolTip(QStringLiteral("YM2612 Algorithm (0..7) - operator modulation routing topology"));
  channelRow->addWidget(algCap);
  algorithmSpin_ = makeValueSpin(theme_, 0, 7, 0, 50, QStringLiteral("sampleToFmAlgorithm"), editorBox);
  algorithmSpin_->setToolTip(algCap->toolTip());
  channelRow->addWidget(algorithmSpin_);
  channelRow->addSpacing(2);
  auto* fbCap = makeCaption(QStringLiteral("FB"), editorBox);
  fbCap->setToolTip(QStringLiteral("OP1 Self-Feedback (0..7) - adds harmonics and grit to Operator 1"));
  channelRow->addWidget(fbCap);
  feedbackSpin_ = makeValueSpin(theme_, 0, 7, 0, 50, QStringLiteral("sampleToFmFeedback"), editorBox);
  feedbackSpin_->setToolTip(fbCap->toolTip());
  channelRow->addWidget(feedbackSpin_);
  channelRow->addSpacing(4);
  lfoEnableCheck_ = new QCheckBox(locText("smp2fm.editor.lfo"), editorBox);
  lfoEnableCheck_->setObjectName(QStringLiteral("sampleToFmLfoEnable"));
  lfoEnableCheck_->setToolTip(QStringLiteral("Global YM2612 Low-Frequency Oscillator (vibrato / tremolo)"));
  channelRow->addWidget(lfoEnableCheck_);
  auto* rateCap = makeCaption(locText("smp2fm.editor.lfo.rate"), editorBox);
  rateCap->setToolTip(QStringLiteral("LFO Rate (0..7) - speed of global LFO modulation"));
  channelRow->addWidget(rateCap);
  lfoRateSpin_ = makeValueSpin(theme_, 0, 7, 0, 50, QStringLiteral("sampleToFmLfoRate"), editorBox);
  lfoRateSpin_->setToolTip(rateCap->toolTip());
  channelRow->addWidget(lfoRateSpin_);
  auto* amsCap = makeCaption(QStringLiteral("AMS"), editorBox);
  amsCap->setToolTip(QStringLiteral("Amplitude Modulation Sensitivity (0..3) - LFO tremolo depth for AM-enabled operators"));
  channelRow->addWidget(amsCap);
  amsSpin_ = makeValueSpin(theme_, 0, 3, 0, 50, QStringLiteral("sampleToFmAms"), editorBox);
  amsSpin_->setToolTip(amsCap->toolTip());
  channelRow->addWidget(amsSpin_);
  auto* pmsCap = makeCaption(QStringLiteral("PMS"), editorBox);
  pmsCap->setToolTip(QStringLiteral("Phase Modulation Sensitivity (0..7) - LFO vibrato depth"));
  channelRow->addWidget(pmsCap);
  pmsSpin_ = makeValueSpin(theme_, 0, 7, 0, 50, QStringLiteral("sampleToFmPms"), editorBox);
  pmsSpin_->setToolTip(pmsCap->toolTip());
  channelRow->addWidget(pmsSpin_);
  channelRow->addStretch(1);

  auto* candCap = makeCaption(QStringLiteral("Candidate"), editorBox);
  candCap->setToolTip(QStringLiteral("Step through fitted FM candidates ranked by match score"));
  channelRow->addWidget(candCap);
  candidateSpin_ = makeValueSpin(theme_, 1, 1, 1, 52, QStringLiteral("sampleToFmCandidate"), editorBox);
  candidateSpin_->setToolTip(candCap->toolTip());
  candidateSpin_->setEnabled(false);
  channelRow->addWidget(candidateSpin_);
  candidateInfoLabel_ = makeHint(QStringLiteral("-"), editorBox);
  candidateInfoLabel_->setObjectName(QStringLiteral("sampleToFmCandidateInfo"));
  channelRow->addWidget(candidateInfoLabel_);
  editorLayout->addLayout(channelRow);

  operatorTable_ = new QTableWidget(4, 12, editorBox);
  operatorTable_->setObjectName(QStringLiteral("sampleToFmOperatorTable"));
  operatorTable_->setHorizontalHeaderLabels(
      {locText("smp2fm.editor.op"), QStringLiteral("MUL"), QStringLiteral("DT"), QStringLiteral("TL"),
       QStringLiteral("RS"), QStringLiteral("AR"), QStringLiteral("DR"), QStringLiteral("SR"),
       QStringLiteral("RR"), QStringLiteral("SL"), QStringLiteral("SSG"), QStringLiteral("AM")});
  const std::array<QString, 12> kOpHeaderTips{
      QStringLiteral("Operator & Role - Modulator (MOD) shapes tone; Carrier (CAR) outputs audio"),
      QStringLiteral("Multiplier (MUL, 0..15) - frequency multiple of note pitch (0 = 0.5x)"),
      QStringLiteral("Detune (DT, 0..7) - fine frequency offset for chorus and warmth"),
      QStringLiteral("Total Level (TL, 0..127) - operator attenuation (0 = loudest, 127 = silent)"),
      QStringLiteral("Rate Scaling (RS, 0..3) - speeds up envelopes on higher pitches"),
      QStringLiteral("Attack Rate (AR, 0..31) - how fast the operator rises on note-on"),
      QStringLiteral("Decay Rate (DR, 0..31) - fall speed from peak to sustain level"),
      QStringLiteral("Sustain Rate (SR, 0..31) - secondary decay rate while note is held"),
      QStringLiteral("Release Rate (RR, 0..15) - fade-out speed after note-off"),
      QStringLiteral("Sustain Level (SL, 0..15) - level where decay transitions to sustain"),
      QStringLiteral("SSG-EG Mode (0..15) - hardware envelope repeat / invert shape"),
      QStringLiteral("Amplitude Modulation (AM) - enables global LFO tremolo on this operator")};
  for (int col = 0; col < 12; ++col) {
    if (QTableWidgetItem* hdr = operatorTable_->horizontalHeaderItem(col)) {
      hdr->setToolTip(kOpHeaderTips[static_cast<std::size_t>(col)]);
    }
  }
  operatorTable_->verticalHeader()->setVisible(false);
  operatorTable_->setSelectionMode(QAbstractItemView::NoSelection);
  operatorTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  operatorTable_->setShowGrid(false);
  operatorTable_->setTextElideMode(Qt::ElideNone);
  operatorTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  operatorTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
  operatorTable_->setColumnWidth(0, 88);
  operatorTable_->horizontalHeader()->setSectionResizeMode(11, QHeaderView::Fixed);
  operatorTable_->setColumnWidth(11, 42);
  operatorTable_->horizontalHeader()->setMinimumSectionSize(34);
  operatorTable_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  // 4 operators stretch evenly across the pane height with zero scrolling; keep ScrollBarAsNeeded
  // (and switch to fixed row height when rowCount > 4) for future >4-op chips.
  operatorTable_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  constexpr int kOpMinRowHeight = 40;
  constexpr int kOpHeaderHeight = 24;
  operatorTable_->verticalHeader()->setDefaultSectionSize(kOpMinRowHeight);
  operatorTable_->verticalHeader()->setMinimumSectionSize(kOpMinRowHeight);
  operatorTable_->verticalHeader()->setSectionResizeMode(
      operatorTable_->rowCount() <= 4 ? QHeaderView::Stretch : QHeaderView::Fixed);
  operatorTable_->horizontalHeader()->setFixedHeight(kOpHeaderHeight);
  operatorTable_->setMinimumHeight(kOpHeaderHeight + 4 * kOpMinRowHeight + 4);
  const std::array<int, 10> spinMax{15, 7, 127, 3, 31, 31, 31, 15, 15, 15};
  const std::array<const char*, 10> spinNames{
      "Mul", "Dt", "Tl", "Rs", "Ar", "Dr", "Sr", "Rr", "Sl", "Ssg"};
  for (int row = 0; row < 4; ++row) {
    auto* roleCell = new QWidget(operatorTable_);
    roleCell->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* roleLayout = new QHBoxLayout(roleCell);
    roleLayout->setContentsMargins(6, 0, 4, 0);
    roleLayout->setSpacing(5);
    roleLayout->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    auto* opNumLabel = new QLabel(QStringLiteral("OP%1").arg(row + 1), roleCell);
    opNumLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-weight: 700; font-size: 11px; background: transparent; }")
            .arg(theme_.textPrimary.name()));
    auto* badgeLabel = new QLabel(locText("smp2fm.op.modulator"), roleCell);
    badgeLabel->setObjectName(QStringLiteral("sampleToFmOp%1Role").arg(row + 1));
    badgeLabel->setAlignment(Qt::AlignCenter);
    badgeLabel->setFixedSize(38, 18);
    opRoleLabels_[static_cast<std::size_t>(row)] = badgeLabel;
    roleLayout->addWidget(opNumLabel);
    roleLayout->addWidget(badgeLabel);
    roleLayout->addStretch(1);
    operatorTable_->setCellWidget(row, 0, roleCell);
    for (int col = 0; col < 10; ++col) {
      auto* cell = new QWidget(operatorTable_);
      cell->setStyleSheet(QStringLiteral("background: transparent;"));
      auto* cellLayout = new QHBoxLayout(cell);
      cellLayout->setContentsMargins(0, 0, 0, 0);
      cellLayout->setSpacing(0);
      cellLayout->setAlignment(Qt::AlignCenter);
      auto* knob = new Knob(
          theme_, spinMax[static_cast<std::size_t>(col)],
          [this](int) { onEditorChanged(); }, cell, 28);
      knob->setCenteredValue(true);
      knob->setObjectName(QStringLiteral("sampleToFmOp%1%2")
                              .arg(row + 1)
                              .arg(QLatin1String(spinNames[static_cast<std::size_t>(col)])));
      knob->setToolTip(QStringLiteral("%1 - drag, wheel, or double-click to type")
                           .arg(kOpHeaderTips[static_cast<std::size_t>(col + 1)]));
      opKnobs_[static_cast<std::size_t>(row)][static_cast<std::size_t>(col)] = knob;
      cellLayout->addWidget(knob, 0, Qt::AlignCenter);
      operatorTable_->setCellWidget(row, col + 1, cell);
    }
    auto* amCell = new QWidget(operatorTable_);
    amCell->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* amLayout = new QHBoxLayout(amCell);
    amLayout->setContentsMargins(0, 0, 0, 0);
    amLayout->setSpacing(0);
    amLayout->setAlignment(Qt::AlignCenter);
    auto* am = new QCheckBox(amCell);
    am->setObjectName(QStringLiteral("sampleToFmOp%1Am").arg(row + 1));
    am->setToolTip(kOpHeaderTips[11]);
    opAmChecks_[static_cast<std::size_t>(row)] = am;
    amLayout->addWidget(am);
    operatorTable_->setCellWidget(row, 11, amCell);
    connect(am, &QCheckBox::toggled, this, [this](bool) { onEditorChanged(); });
  }
  updateOperatorRolesAndDiagram(0, 0);
  editorLayout->addWidget(operatorTable_, 1);
  editorHintLabel_ = makeHint(locText("smp2fm.editor.hint"), editorBox);
  editorHintLabel_->setObjectName(QStringLiteral("sampleToFmEditorHint"));
  editorLayout->addWidget(editorHintLabel_);
  lowerRow->addWidget(editorBox, 1);
  rightLayout->addLayout(lowerRow, 1);

  auto* progressRow = new QHBoxLayout();
  progressRow->setSpacing(8);
  progressBar_ = new QProgressBar(rightCard);
  progressBar_->setObjectName(QStringLiteral("sampleToFmProgress"));
  progressBar_->setRange(0, 1000);
  progressBar_->setTextVisible(true);
  progressBar_->setAlignment(Qt::AlignCenter);
  progressBar_->setFormat(QStringLiteral("%p%"));
  progressBar_->setFixedHeight(22);
  progressBar_->setVisible(false);
  progressRow->addWidget(progressBar_, 1);
  rightLayout->addLayout(progressRow);

  auto* footer = new QHBoxLayout();
  footer->setSpacing(8);
  previewSourceButton_ = makeModalPlayButton(theme_, locText("smp2fm.preview.source"),
                                             locText("smp2fm.preview.source"), rightCard);
  previewSourceButton_->setObjectName(QStringLiteral("sampleToFmPreviewSource"));
  previewResultButton_ = makeModalPlayButton(theme_, locText("smp2fm.preview.fm"),
                                             locText("smp2fm.preview.fm"), rightCard);
  previewResultButton_->setObjectName(QStringLiteral("sampleToFmPreviewResult"));
  stopPreviewButton_ =
      makeModalStopButton(theme_, locText("smp2fm.preview.stop"), rightCard, 30);
  stopPreviewButton_->setObjectName(QStringLiteral("sampleToFmStopPreview"));
  previewSongBtn_ = makeModalPlayButton(theme_, locText("modal.previewSong"),
                                        locText("modal.previewSong.desc"), rightCard);
  previewSongBtn_->setObjectName(QStringLiteral("sampleToFmPreviewSong"));
  previewSongBtn_->setVisible(previewSongCallback_ != nullptr);
  autoConvertButton_ = new QPushButton(locText("smp2fm.auto"), rightCard);
  autoConvertButton_->setObjectName(QStringLiteral("sampleToFmAutoConvert"));
  autoConvertButton_->setToolTip(locText("smp2fm.auto.hint"));
  footer->addWidget(previewSourceButton_);
  footer->addWidget(previewResultButton_);
  footer->addWidget(stopPreviewButton_);
  footer->addWidget(previewSongBtn_);
  footer->addWidget(autoConvertButton_);
  footer->addStretch(1);
  applyButton_ = new QPushButton(locText("smp2fm.apply.fm"), rightCard);
  applyButton_->setObjectName(QStringLiteral("sampleToFmApply"));
  applyButton_->setEnabled(false);
  footer->addWidget(applyButton_);
  closeButton_ = new QPushButton(locText("smp2fm.close"), rightCard);
  closeButton_->setObjectName(QStringLiteral("sampleToFmClose"));
  closeButton_->setAutoDefault(false);
  footer->addWidget(closeButton_);
  rightLayout->addLayout(footer);

  splitter->addWidget(rightCard);
  splitter->setStretchFactor(0, 0);
  splitter->setStretchFactor(1, 1);
  splitter->setSizes({470, 910});
  root->addWidget(splitter, 1);

  songPreviewRefreshTimer_ = new QTimer(this);
  songPreviewRefreshTimer_->setSingleShot(true);
  connect(songPreviewRefreshTimer_, &QTimer::timeout, this, [this]() {
    if (!songPreviewPlaying_) return;
    const auto target =
        static_cast<akseq::codec::genesis::SampleToFmTarget>(targetCombo_->currentData().toInt());
    const auto entries = collectPendingConversions();
    if (updatePreviewSongCallback_ && target == songPreviewTarget_) {
      if (updatePreviewSongCallback_(target, entries, genesisTrackRoutes())) {
        return;
      }
    }
    if (previewSongCallback_) {
      songPreviewTarget_ = target;
      previewSongCallback_(target, entries, genesisTrackRoutes());
    }
  });

  workerPollTimer_ = new QTimer(this);
  workerPollTimer_->setInterval(60);
  connect(workerPollTimer_, &QTimer::timeout, this, &SampleToFmDialog::pollWorker);
  workerPollTimer_->start();
  editDebounce_ = new QTimer(this);
  editDebounce_->setSingleShot(true);
  editDebounce_->setInterval(140);
  connect(editDebounce_, &QTimer::timeout, this, &SampleToFmDialog::evaluateEditedPatchNow);
  keyDebounce_ = new QTimer(this);
  keyDebounce_->setSingleShot(true);
  keyDebounce_->setInterval(260);
  connect(keyDebounce_, &QTimer::timeout, this, [this]() {
    if (currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild &&
        !sourceData_.pcm.empty()) {
      startFit();
    }
  });

  connect(targetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this](int) {
            updateTargetUi();
            if (currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy) refreshDacPreview();
          });
  connect(modeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this](int) {
            const auto mode = currentMode();
            const bool dac = mode == akseq::codec::genesis::SampleToFmMode::DacCopy;
            if (!syncingSources_ && selectedSource_ >= 0 &&
                selectedSource_ < static_cast<int>(sources_.size())) {
              SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
              src.dac = dac;
              src.mode = mode;
              src.manualRoute = true;
              if (dac && destinationCombo_ != nullptr && destinationCombo_->currentData().isValid()) {
                src.destination = static_cast<akseq::codec::genesis::SampleToFmDestination>(
                    destinationCombo_->currentData().toInt());
              }
              if (QTableWidgetItem* item = sourceTable_->item(selectedSource_, 3)) {
                const QSignalBlocker blocker(sourceTable_);
                item->setText(routeLabelFor(src));
              }
            }
            updateModeUi();
          });
  connect(psgNoiseTypeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this](int) {
            const auto m = currentMode();
            if (!syncingControls_ &&
                (m == akseq::codec::genesis::SampleToFmMode::PsgTone ||
                 m == akseq::codec::genesis::SampleToFmMode::PsgNoise)) {
              refreshPsgPreview();
            }
          });
  connect(destinationCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this](int) {
            const bool isDac = currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy;
            if (!syncingSources_ && selectedSource_ >= 0 &&
                selectedSource_ < static_cast<int>(sources_.size()) &&
                isDac && destinationCombo_->currentData().isValid()) {
              SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
              src.destination = static_cast<akseq::codec::genesis::SampleToFmDestination>(
                  destinationCombo_->currentData().toInt());
              src.manualRoute = true;
              if (QTableWidgetItem* item = sourceTable_->item(selectedSource_, 3)) {
                const QSignalBlocker blocker(sourceTable_);
                item->setText(routeLabelFor(src));
              }
            }
            if (isDac) refreshDacPreview();
          });
  connect(sourceSearch_, &QLineEdit::textChanged, this, [this](const QString&) {
    applySourceFilter();
    if (selectedSource_ >= 0 && selectedSource_ < sourceTable_->rowCount() &&
        sourceTable_->isRowHidden(selectedSource_)) {
      for (int row = 0; row < static_cast<int>(sources_.size()); ++row) {
        if (!sourceTable_->isRowHidden(row)) {
          selectSourceRow(row);
          break;
        }
      }
    }
  });
  connect(sourceTable_, &QTableWidget::currentCellChanged, this,
          [this](int currentRow, int, int, int) {
            if (!syncingSources_ && currentRow >= 0 && currentRow != selectedSource_) {
              selectSourceRow(currentRow);
            }
          });
  connect(sourceTable_, &QTableWidget::cellClicked, this, [this](int row, int col) {
    if (syncingSources_ || col != 3 || row < 0 || row >= static_cast<int>(sources_.size())) return;
    using namespace akseq::codec::genesis;
    const auto target = static_cast<SampleToFmTarget>(targetCombo_->currentData().toInt());
    SourceRow& src = sources_[static_cast<std::size_t>(row)];
    src.manualRoute = true;
    // Cycle: FM -> PSG -> PSG Noise -> YM DAC -> Sega CD (if enabled) -> 32X PWM (if enabled) -> FM.
    if (src.mode == SampleToFmMode::FmRebuild) {
      src.mode = SampleToFmMode::PsgTone;
      src.dac = false;
    } else if (src.mode == SampleToFmMode::PsgTone) {
      src.mode = SampleToFmMode::PsgNoise;
      src.dac = false;
    } else if (src.mode == SampleToFmMode::PsgNoise) {
      src.mode = SampleToFmMode::DacCopy;
      src.destination = SampleToFmDestination::Ym2612Dac;
      src.dac = true;
    } else if (src.destination == SampleToFmDestination::Ym2612Dac &&
               sampleToFmDestinationAvailable(target, SampleToFmDestination::SegaCdRf5c164)) {
      src.destination = SampleToFmDestination::SegaCdRf5c164;
      src.dac = true;
    } else if ((src.destination == SampleToFmDestination::Ym2612Dac ||
                src.destination == SampleToFmDestination::SegaCdRf5c164) &&
               sampleToFmDestinationAvailable(target, SampleToFmDestination::Pwm32x)) {
      src.destination = SampleToFmDestination::Pwm32x;
      src.dac = true;
    } else {
      src.mode = SampleToFmMode::FmRebuild;
      src.destination = SampleToFmDestination::Ym2612Dac;
      src.dac = false;
    }
    if (QTableWidgetItem* item = sourceTable_->item(row, 3)) {
      const QSignalBlocker blocker(sourceTable_);
      item->setText(routeLabelFor(src));
    }
    if (row == selectedSource_) {
      syncingSources_ = true;
      setCurrentMode(src.mode);
      if (src.dac && destinationCombo_ != nullptr) {
        const int idx = destinationCombo_->findData(static_cast<int>(src.destination));
        if (idx >= 0) destinationCombo_->setCurrentIndex(idx);
      }
      updateModeUi();
      syncingSources_ = false;
    }
  });
  connect(fitButton_, &QPushButton::clicked, this, &SampleToFmDialog::startFit);
  connect(previewSourceButton_, &QToolButton::clicked, this, &SampleToFmDialog::previewSource);
  connect(previewResultButton_, &QToolButton::clicked, this, &SampleToFmDialog::previewResult);
  connect(stopPreviewButton_, &QToolButton::clicked, this, &SampleToFmDialog::stopPreview);
  connect(previewSongBtn_, &QToolButton::clicked, this, &SampleToFmDialog::toggleSongPreview);
  connect(autoConvertButton_, &QPushButton::clicked, this, [this]() {
    if (workerRunning_ && batchWorker_) {
      workerCancel_.store(true, std::memory_order_relaxed);
      return;
    }
    startAutoConvert();
  });
  connect(applyButton_, &QPushButton::clicked, this, &SampleToFmDialog::applyAndAccept);
  connect(closeButton_, &QPushButton::clicked, this, [this]() {
    stopSongPreview();
    reject();
  });
  candidateSpin_->setChanged([this](int value) {
    const int idx = value - 1;
    if (idx >= 0 && idx != selectedCandidate_ && idx < static_cast<int>(candidates_.size())) {
      selectCandidate(idx);
    }
  });

  for (QCheckBox* check : algorithmChecks_) {
    connect(check, &QCheckBox::toggled, this, [this](bool) {
      if (!syncingControls_) {
        updateApplyState();
        if (currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild &&
            !sourceData_.pcm.empty()) {
          keyDebounce_->start();
        }
      }
    });
  }
  for (int i = 0; i < 3; ++i) {
    connect(weightSliders_[static_cast<std::size_t>(i)], &QSlider::valueChanged, this, [this, i](int v) {
      weightValueLabels_[static_cast<std::size_t>(i)]->setText(QString::number(v));
    });
    connect(weightSliders_[static_cast<std::size_t>(i)], &QSlider::sliderReleased, this, [this]() {
      if (currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild &&
          !sourceData_.pcm.empty()) {
        keyDebounce_->start();
      }
    });
  }
  connect(qualityCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
    if (currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild &&
        !sourceData_.pcm.empty()) {
      startFit();
    }
  });
  seedSpin_->setChanged([this](int) {
    if (!syncingControls_ && modeCombo_ != nullptr &&
        currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild &&
        !sourceData_.pcm.empty()) {
      startFit();
    }
  });
  rootKeySpin_->setChanged([this](int) {
    if (syncingControls_ || modeCombo_ == nullptr ||
        currentMode() != akseq::codec::genesis::SampleToFmMode::FmRebuild ||
        sourceData_.pcm.empty()) {
      return;
    }
    refreshAnalysis();
    keyDebounce_->start();
  });
  connect(normalizeCheck_, &QCheckBox::toggled, this, [this](bool) {
    if (!syncingControls_ && currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy) refreshDacPreview();
  });
  connect(quantizeCheck_, &QCheckBox::toggled, this, [this](bool) {
    if (!syncingControls_ && currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy) refreshDacPreview();
  });
  connect(jitterCheck_, &QCheckBox::toggled, this, [this](bool) {
    if (!syncingControls_ && currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy) refreshDacPreview();
  });
  jitterAmountSpin_->setChanged([this](int) {
    if (!syncingControls_ && currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy) refreshDacPreview();
  });
  connect(loopCheck_, &QCheckBox::toggled, this, [this](bool) {
    if (!syncingControls_ && currentMode() == akseq::codec::genesis::SampleToFmMode::DacCopy) refreshDacPreview();
  });
  algorithmSpin_->setChanged([this](int alg) {
    updateOperatorRolesAndDiagram(alg, feedbackSpin_ != nullptr ? feedbackSpin_->value() : 0);
    onEditorChanged();
  });
  feedbackSpin_->setChanged([this](int fb) {
    updateOperatorRolesAndDiagram(algorithmSpin_ != nullptr ? algorithmSpin_->value() : 0, fb);
    onEditorChanged();
  });
  connect(lfoEnableCheck_, &QCheckBox::toggled, this, [this](bool) { onEditorChanged(); });
  lfoRateSpin_->setChanged([this](int) { onEditorChanged(); });
  amsSpin_->setChanged([this](int) { onEditorChanged(); });
  pmsSpin_->setChanged([this](int) { onEditorChanged(); });

  updateDestinationOptions();
  updateTargetUi();
  syncingControls_ = true;
  modeOptionsStack_->setCurrentIndex(1);
  syncingControls_ = false;
  updateModeUi();
}

void SampleToFmDialog::populateSourceTable() {
  const std::vector<SourceRow> previousRows = sources_;
  sources_.clear();
  decodedPcm_.clear();
  if (sourceBank_ != nullptr) {
    const akseq::play::AkaoBank* existingBank =
        existingConvertedBank_ != nullptr ? existingConvertedBank_ : sourceBank_;
    const std::size_t rows = sourceBank_->articulations.size();
    for (std::size_t i = 0; i < rows; ++i) {
      SourceRow row;
      row.bankRow = i;
      bool hadPreviousChoice = false;
      for (const SourceRow& previous : previousRows) {
        if (previous.bankRow != i) continue;
        row.dac = previous.dac;
        row.mode = previous.mode;
        row.destination = previous.destination;
        row.manualRoute = previous.manualRoute;
        hadPreviousChoice = true;
        break;
      }
      const bool hasExistingPatch =
          existingBank != nullptr && i < existingBank->genesisPatches.size();
      const auto existingVoice =
          hasExistingPatch ? existingBank->genesisPatches[i] : akseq::config::GenesisPatch{};
      const bool hasExistingConvertedFm =
          hasExistingPatch && existingVoice.kind == akseq::config::GenesisVoiceKind::Fm &&
          existingVoice.hasFm;
      if (!hadPreviousChoice && hasExistingPatch &&
          existingVoice.kind != akseq::config::GenesisVoiceKind::Fm && !existingVoice.hasFm) {
        const auto kind = existingVoice.kind;
        if (kind == akseq::config::GenesisVoiceKind::PsgTone) {
          row.dac = false;
          row.mode = akseq::codec::genesis::SampleToFmMode::PsgTone;
        } else if (kind == akseq::config::GenesisVoiceKind::PsgNoise) {
          row.dac = false;
          row.mode = akseq::codec::genesis::SampleToFmMode::PsgNoise;
        } else {
          row.dac = true;
          row.mode = akseq::codec::genesis::SampleToFmMode::DacCopy;
          if (kind == akseq::config::GenesisVoiceKind::Rf5c164) {
            row.destination = akseq::codec::genesis::SampleToFmDestination::SegaCdRf5c164;
          } else if (kind == akseq::config::GenesisVoiceKind::Pwm) {
            row.destination = akseq::codec::genesis::SampleToFmDestination::Pwm32x;
          } else {
            row.destination = akseq::codec::genesis::SampleToFmDestination::Ym2612Dac;
          }
        }
      }
      const bool hasPcm = i < sourceBank_->sourcePcm.size() && !sourceBank_->sourcePcm[i].pcm.empty();
      std::vector<std::int16_t> decodedPcm;
      std::string decodedName;
      if (hasPcm) {
        const auto& sp = sourceBank_->sourcePcm[i];
        row.frames = sp.pcm.size();
        row.sampleRate = sp.sampleRate > 0 ? sp.sampleRate : sourceBank_->articulations[i].storedRateHz;
        row.rootKey = sp.rootKey >= 0 ? sp.rootKey : sourceBank_->articulations[i].unityKey;
        row.fineTuneCents =
            sp.rootKey >= 0 ? sp.tuneCents
                            : (sourceBank_->articulations[i].fineTuneCents + sp.tuneCents);
        row.looped = sp.looped;
        row.loopStart = sp.loopStart;
        row.loopEnd = sp.loopEnd;
      } else {
        const akseq::play::AkaoArticulation& art = sourceBank_->articulations[i];
        bool decodedOk = false;
        if (!sourceImage_.empty() && art.sourceBrrOffset > 0 && art.sourceBrrBytes >= 18 &&
            static_cast<std::uint64_t>(art.sourceBrrOffset) + art.sourceBrrBytes <=
                sourceImage_.size()) {
          const auto brr = akseq::play::decodeBrr(std::span<const std::uint8_t>(
              sourceImage_.data() + art.sourceBrrOffset, art.sourceBrrBytes));
          if (!brr.pcm.empty()) {
            const akseq::play::RateTuningShift rateShift = akseq::play::rateTuningShift(
                art.storedRateHz > 0 ? static_cast<double>(art.storedRateHz) : 44100.0);
            row.frames = brr.pcm.size();
            row.sampleRate = 32000;
            row.rootKey = art.unityKey + rateShift.semitones;
            row.fineTuneCents =
                art.fineTuneCents - rateShift.cents - art.loopPitchCorrectionCents;
            while (row.fineTuneCents > 50) {
              row.fineTuneCents -= 100;
              --row.rootKey;
            }
            while (row.fineTuneCents < -50) {
              row.fineTuneCents += 100;
              ++row.rootKey;
            }
            row.looped = brr.looped && brr.pcm.size() > 16;
            row.loopStart = 0;
            row.loopEnd = static_cast<std::uint32_t>(brr.pcm.size());
            if (row.looped) {
              std::uint32_t loopByte = 0;
              if (art.sourceBrrLoop > 0 && art.sourceBrrLoop < art.sourceBrrBytes) {
                loopByte = art.sourceBrrLoop;
              } else if (art.sourceBrrLoop >= art.sourceBrrOffset &&
                         art.sourceBrrLoop < art.sourceBrrOffset + art.sourceBrrBytes) {
                loopByte = art.sourceBrrLoop - art.sourceBrrOffset;
              }
              const std::size_t loopSample = static_cast<std::size_t>(loopByte / 9u) * 16u;
              row.loopStart = static_cast<std::uint32_t>(
                  std::min(loopSample, brr.pcm.size() > 16 ? brr.pcm.size() - 16 : static_cast<std::size_t>(0)));
            }
            row.decodedFromBank = true;
            decodedPcm = std::move(brr.pcm);
            decodedOk = true;
          }
        }
        if (!decodedOk && (sourceBank_->sourceDriverId.empty() ||
                           akseq::codec::genesis::isPsxDriverId(sourceBank_->sourceDriverId))) {
          // Sample-domain banks from PS1 and other image-backed families keep
          // their PCM in the firmware encoding rather than SourcePcm.  Decode
          // through the same helper the SF2 exporter uses.
          akseq::sf2::Sf2PcmSample decoded;
          if (akseq::sf2::decodeBankArticulationPcm(*sourceBank_, i, &decoded) &&
              !decoded.pcm.empty()) {
            row.frames = decoded.pcm.size();
            row.sampleRate = decoded.sampleRate > 0 ? static_cast<unsigned>(decoded.sampleRate)
                                                    : sourceBank_->articulations[i].storedRateHz;
            row.rootKey = decoded.unityKey;
            row.fineTuneCents = decoded.fineTuneCents;
            row.looped = decoded.loopRepeat;
            row.loopStart = decoded.loopStart;
            row.loopEnd = decoded.loopEnd;
            row.decodedFromBank = true;
            decodedName = decoded.name;
            decodedPcm = std::move(decoded.pcm);
            decodedOk = true;
          }
        }
        if (!decodedOk) continue;
      }
      {
        const auto& art = sourceBank_->articulations[i];
        bool anyAdsr = false;
        for (std::uint8_t b : art.adsrFields) {
          if (b != 0) {
            anyAdsr = true;
            break;
          }
        }
        if (anyAdsr) {
          row.adsrFields = art.adsrFields;
          row.hasAdsr = true;
        }
      }
      row.name = (i < sourceBank_->articulationNames.size() && !sourceBank_->articulationNames[i].empty())
                     ? sourceBank_->articulationNames[i]
                     : (!decodedName.empty() ? decodedName : "Sample " + std::to_string(i + 1));
      if (row.sampleRate == 0 || row.frames == 0) continue;
      row.rootKey = std::clamp(row.rootKey, 0, 127);
      row.usedInSong = usedBankRows_.count(static_cast<int>(row.bankRow)) != 0;
      {
        const auto& art = sourceBank_->articulations[i];
        row.isDrum = art.percussionIndex >= 0 || art.drumUnityKey >= 0 || art.fixedPitch;
        if (!row.isDrum) {
          const QString lower = QString::fromStdString(row.name).toLower();
          static const QStringList kDrumWords{
              QStringLiteral("kick"), QStringLiteral("snare"), QStringLiteral("hihat"),
              QStringLiteral("hi-hat"), QStringLiteral("hat"), QStringLiteral("cymbal"),
              QStringLiteral("crash"), QStringLiteral("ride"), QStringLiteral("bongo"),
              QStringLiteral("conga"), QStringLiteral("tom"), QStringLiteral("clap"),
              QStringLiteral("rim"), QStringLiteral("perc"), QStringLiteral("drum"),
              QStringLiteral("shaker"), QStringLiteral("tambourine"), QStringLiteral("woodblock"),
              QStringLiteral("clave"), QStringLiteral("cowbell"), QStringLiteral("yoshi")};
          for (const QString& w : kDrumWords) {
            if (lower.contains(w)) {
              row.isDrum = true;
              break;
            }
          }
        }
        if (!row.isDrum) {
          for (const auto& layout : sourceBank_->instrumentLayout) {
            if (!layout.drum) continue;
            for (const auto& reg : layout.regions) {
              if (reg.articulation == static_cast<int>(row.bankRow)) {
                row.isDrum = true;
                break;
              }
            }
            if (row.isDrum) break;
          }
        }
      }
      if (!hadPreviousChoice && hasExistingConvertedFm) {
        // Reopening Samples to FM on an already-converted song: keep the row visible
        // with its existing FM patch loaded so the user can tweak knobs or reconvert it.
        row.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
        row.dac = false;
        row.status = RowStatus::Converted;
        row.matchScore = 1.0;
        row.hasConvertedResult = true;
        row.convertedCandidateIndex = 0;
        row.convertedEntry.bankRow = row.bankRow;
        row.convertedEntry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
        row.convertedEntry.fmPatch = existingVoice.fm;
        akseq::codec::genesis::SampleToFmCandidate existingCand;
        existingCand.algorithm = existingVoice.fm.algorithm;
        existingCand.score = 1.0;
        existingCand.patch = existingVoice.fm;
        existingCand.previewKey = row.rootKey;
        existingCand.label = "Current FM patch (Algorithm " +
                             std::to_string(static_cast<int>(existingVoice.fm.algorithm)) + ")";
        row.convertedResult.ok = true;
        row.convertedResult.options.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
        row.convertedResult.candidates.push_back(std::move(existingCand));
        row.convertedResult.bestCandidate = 0;
      } else if (!hadPreviousChoice && hasExistingPatch &&
                 (existingVoice.kind == akseq::config::GenesisVoiceKind::PsgTone ||
                  existingVoice.kind == akseq::config::GenesisVoiceKind::PsgNoise)) {
        row.status = RowStatus::Converted;
        row.matchScore = 1.0;
        row.hasConvertedResult = true;
        row.convertedEntry.bankRow = row.bankRow;
        row.convertedEntry.mode = row.mode;
        row.convertedEntry.psgPatch = existingVoice;
        row.convertedResult.ok = true;
        row.convertedResult.options.mode = row.mode;
        row.convertedResult.psg.ok = true;
        row.convertedResult.psg.patch = existingVoice;
      } else if (!hadPreviousChoice && (!hasExistingPatch ||
                                        existingVoice.kind == akseq::config::GenesisVoiceKind::Fm)) {
        // Auto-route drums -> DAC/PCM, 100% square waves -> PSG Tone, noise -> 2-ch PSG Noise.
        akseq::codec::genesis::SampleToFmSource probe;
        if (!decodedPcm.empty()) probe.pcm = decodedPcm;
        else if (i < sourceBank_->sourcePcm.size()) probe.pcm = sourceBank_->sourcePcm[i].pcm;
        probe.sampleRate = row.sampleRate;
        probe.rootKey = row.rootKey;
        probe.fineTuneCents = row.fineTuneCents;
        probe.looped = row.looped;
        probe.loopStart = row.loopStart;
        probe.loopEnd = row.loopEnd;
        probe.adsrFields = row.adsrFields;
        probe.hasAdsr = row.hasAdsr;
        probe.isDrum = row.isDrum;
        akseq::codec::genesis::SampleToFmOptions probeOpts;
        if (targetCombo_ != nullptr && targetCombo_->currentData().isValid()) {
          probeOpts.target = static_cast<akseq::codec::genesis::SampleToFmTarget>(
              targetCombo_->currentData().toInt());
        }
        const auto a = akseq::codec::genesis::analyzeSampleToFm(probe, probeOpts);
        if (a.valid) {
          row.mode = a.recommendedMode;
          row.destination = a.recommendedDestination;
          row.dac = (row.mode == akseq::codec::genesis::SampleToFmMode::DacCopy);
        }
      }
      row.usable = true;
      sources_.push_back(std::move(row));
      decodedPcm_.push_back(std::move(decodedPcm));
    }
  }
  sourceTable_->blockSignals(true);
  sourceTable_->setRowCount(static_cast<int>(sources_.size()));
  for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
    const SourceRow& src = sources_[static_cast<std::size_t>(i)];
    auto* number = new QTableWidgetItem(QString::number(src.bankRow + 1));
    number->setTextAlignment(Qt::AlignCenter);
    sourceTable_->setItem(i, 0, number);
    sourceTable_->setItem(i, 1, new QTableWidgetItem(QString::fromStdString(src.name)));
    const double seconds = src.sampleRate > 0 ? static_cast<double>(src.frames) / src.sampleRate : 0.0;
    sourceTable_->setItem(i, 2, new QTableWidgetItem(QStringLiteral("%1 / %2 s")
                                                         .arg(static_cast<qulonglong>(src.frames))
                                                         .arg(seconds, 0, 'f', 1)));
    auto* routeItem = new QTableWidgetItem();
    routeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    routeItem->setTextAlignment(Qt::AlignCenter);
    routeItem->setToolTip(locText("smp2fm.source.route.hint"));
    sourceTable_->setItem(i, 3, routeItem);
    auto* statusItem = new QTableWidgetItem();
    statusItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    statusItem->setTextAlignment(Qt::AlignCenter);
    sourceTable_->setItem(i, 4, statusItem);
    updateSourceRowVisuals(i);
    sourceTable_->setRowHeight(i, 27);
  }
  sourceTable_->blockSignals(false);
  if (sourceSearch_ != nullptr) sourceSearch_->setEnabled(!sources_.empty());
  applySourceFilter();
  if (sources_.empty()) {
    sourceTitleLabel_->setText(locText("smp2fm.source.empty"));
    sourceMetaLabel_->clear();
    analysisLabel_->setText(locText("smp2fm.analysis.waiting"));
    recommendationLabel_->setText(locText("smp2fm.source.hint"));
  }
}

void SampleToFmDialog::updateSourceRowVisuals(int row) {
  if (sourceTable_ == nullptr || row < 0 || row >= static_cast<int>(sources_.size()) ||
      row >= sourceTable_->rowCount()) {
    return;
  }
  const SourceRow& src = sources_[static_cast<std::size_t>(row)];
  const QSignalBlocker blocker(sourceTable_);

  QColor tint = theme_.accent;
  tint.setAlpha(28);
  const QBrush usedBrush = src.usedInSong ? QBrush(tint) : QBrush();
  const QString usedTip = src.usedInSong ? locText("smp2fm.source.used.hint") : QString();

  if (QTableWidgetItem* numItem = sourceTable_->item(row, 0)) {
    QFont f = numItem->font();
    f.setBold(src.usedInSong);
    numItem->setFont(f);
    numItem->setForeground(src.usedInSong ? QBrush(theme_.accent) : QBrush(theme_.textDim));
    numItem->setBackground(usedBrush);
    numItem->setToolTip(usedTip);
  }
  if (QTableWidgetItem* nameItem = sourceTable_->item(row, 1)) {
    const QString baseName = QString::fromStdString(src.name);
    nameItem->setText(src.usedInSong ? (QStringLiteral("* ") + baseName) : baseName);
    QFont f = nameItem->font();
    f.setBold(src.usedInSong);
    nameItem->setFont(f);
    nameItem->setForeground(src.usedInSong ? QBrush(theme_.accent) : QBrush(theme_.textPrimary));
    nameItem->setBackground(usedBrush);
    nameItem->setToolTip(usedTip);
  }
  if (QTableWidgetItem* lenItem = sourceTable_->item(row, 2)) {
    lenItem->setBackground(usedBrush);
    if (!usedTip.isEmpty()) lenItem->setToolTip(usedTip);
  }
  if (QTableWidgetItem* routeItem = sourceTable_->item(row, 3)) {
    routeItem->setText(routeLabelFor(src));
    routeItem->setBackground(usedBrush);
  }
  if (QTableWidgetItem* statusItem = sourceTable_->item(row, 4)) {
    QFont f = statusItem->font();
    f.setBold(src.status == RowStatus::Converted);
    statusItem->setFont(f);
    statusItem->setBackground(usedBrush);
    switch (src.status) {
      case RowStatus::Pending:
        statusItem->setText(locText("smp2fm.row.pending"));
        statusItem->setForeground(QBrush(theme_.textFaint));
        break;
      case RowStatus::Analyzed:
        statusItem->setText(locText("smp2fm.row.analyzed"));
        statusItem->setForeground(QBrush(theme_.textDim));
        break;
      case RowStatus::Converted: {
        QString label;
        if (src.convertedEntry.mode == akseq::codec::genesis::SampleToFmMode::FmRebuild) {
          const int pct =
              src.matchScore >= 0.0
                  ? static_cast<int>(std::lround(std::clamp(src.matchScore, 0.0, 1.0) * 100.0))
                  : 0;
          label = QStringLiteral("FM %1%").arg(pct);
        } else if (src.convertedEntry.mode == akseq::codec::genesis::SampleToFmMode::PsgTone) {
          label = QStringLiteral("PSG OK");
        } else if (src.convertedEntry.mode == akseq::codec::genesis::SampleToFmMode::PsgNoise) {
          label = QStringLiteral("Noise OK");
        } else if (src.convertedEntry.dac.destination ==
                   akseq::codec::genesis::SampleToFmDestination::SegaCdRf5c164) {
          label = QStringLiteral("CD OK");
        } else if (src.convertedEntry.dac.destination ==
                   akseq::codec::genesis::SampleToFmDestination::Pwm32x) {
          label = QStringLiteral("32X OK");
        } else {
          label = QStringLiteral("DAC OK");
        }
        statusItem->setText(label);
        statusItem->setForeground(QBrush(theme_.transportPlay));
        break;
      }
      case RowStatus::Failed:
        statusItem->setText(locText("smp2fm.row.failed"));
        statusItem->setForeground(QBrush(theme_.danger));
        break;
    }
  }
}

akseq::codec::genesis::SampleToFmMode SampleToFmDialog::currentMode() const {
  if (modeCombo_ == nullptr || !modeCombo_->currentData().isValid()) {
    return akseq::codec::genesis::SampleToFmMode::FmRebuild;
  }
  return static_cast<akseq::codec::genesis::SampleToFmMode>(modeCombo_->currentData().toInt());
}

void SampleToFmDialog::setCurrentMode(akseq::codec::genesis::SampleToFmMode mode) {
  if (modeCombo_ == nullptr) return;
  const QSignalBlocker blocker(modeCombo_);
  const int idx = modeCombo_->findData(static_cast<int>(mode));
  if (idx >= 0) modeCombo_->setCurrentIndex(idx);
}

QString SampleToFmDialog::routeLabelFor(const SourceRow& row) const {
  switch (row.mode) {
    case akseq::codec::genesis::SampleToFmMode::FmRebuild: return QStringLiteral("FM");
    case akseq::codec::genesis::SampleToFmMode::PsgTone: return QStringLiteral("PSG");
    case akseq::codec::genesis::SampleToFmMode::PsgNoise: return QStringLiteral("PSG Noise");
    case akseq::codec::genesis::SampleToFmMode::DacCopy:
      return row.destination == akseq::codec::genesis::SampleToFmDestination::SegaCdRf5c164
                 ? QStringLiteral("Sega CD")
                 : (row.destination == akseq::codec::genesis::SampleToFmDestination::Pwm32x
                        ? QStringLiteral("32X PWM")
                        : QStringLiteral("YM DAC"));
  }
  return QStringLiteral("FM");
}

std::vector<akseq::codec::genesis::SampleToFmBatchEntry>
SampleToFmDialog::collectPendingConversions() const {
  std::vector<akseq::codec::genesis::SampleToFmBatchEntry> entries;
  for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
    const SourceRow& src = sources_[static_cast<std::size_t>(i)];
    if (!src.hasConvertedResult) continue;
    auto entry = src.convertedEntry;
    if (i == selectedSource_ && modeCombo_ != nullptr &&
        currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild &&
        selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
      entry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
      entry.fmPatch = readPatchFromControls();
    }
    entries.push_back(std::move(entry));
  }
  return entries;
}

void SampleToFmDialog::applySourceFilter() {
  if (sourceTable_ == nullptr || sourceSearch_ == nullptr) return;
  const QString needle = sourceSearch_->text().trimmed();
  for (int row = 0; row < sourceTable_->rowCount(); ++row) {
    if (row < 0 || row >= static_cast<int>(sources_.size())) {
      sourceTable_->setRowHidden(row, true);
      continue;
    }
    const SourceRow& src = sources_[static_cast<std::size_t>(row)];
    const QString name = QString::fromStdString(src.name);
    const QString padded = QStringLiteral("%1").arg(src.bankRow, 3, 10, QLatin1Char('0'));
    const QString plainNumber = QString::number(src.bankRow + 1);
    const bool match =
        needle.isEmpty() || name.contains(needle, Qt::CaseInsensitive) ||
        padded.contains(needle, Qt::CaseInsensitive) ||
        plainNumber.contains(needle, Qt::CaseInsensitive);
    sourceTable_->setRowHidden(row, !match);
  }
}

int SampleToFmDialog::visibleSourceCount() const {
  if (sourceTable_ == nullptr) return 0;
  int count = 0;
  for (int row = 0; row < sourceTable_->rowCount(); ++row) {
    if (!sourceTable_->isRowHidden(row)) ++count;
  }
  return count;
}

void SampleToFmDialog::setSourceSearchText(const QString& text) {
  if (sourceSearch_ != nullptr) sourceSearch_->setText(text);
}

void SampleToFmDialog::setSampleDacForCheck(int bankRow, bool dac) {
  for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
    if (static_cast<int>(sources_[static_cast<std::size_t>(i)].bankRow) != bankRow) continue;
    SourceRow& src = sources_[static_cast<std::size_t>(i)];
    src.dac = dac;
    src.mode = dac ? akseq::codec::genesis::SampleToFmMode::DacCopy
                   : akseq::codec::genesis::SampleToFmMode::FmRebuild;
    if (dac) src.destination = akseq::codec::genesis::SampleToFmDestination::Ym2612Dac;
    if (QTableWidgetItem* item = sourceTable_->item(i, 3)) {
      const QSignalBlocker blocker(sourceTable_);
      item->setText(dac ? QStringLiteral("YM DAC") : QStringLiteral("FM"));
    }
    if (i == selectedSource_ && modeCombo_ != nullptr) {
      setCurrentMode(src.mode);
      updateModeUi();
    }
    return;
  }
}

akseq::codec::genesis::SampleToFmSource SampleToFmDialog::sourceAt(int listIndex) const {
  akseq::codec::genesis::SampleToFmSource out;
  if (sourceBank_ == nullptr || listIndex < 0 || listIndex >= static_cast<int>(sources_.size())) return out;
  const SourceRow& row = sources_[static_cast<std::size_t>(listIndex)];
  if (row.bankRow >= sourceBank_->articulations.size()) {
    return out;
  }
  const std::vector<std::int16_t>* decoded =
      listIndex < static_cast<int>(decodedPcm_.size()) ? &decodedPcm_[static_cast<std::size_t>(listIndex)]
                                                      : nullptr;
  if (decoded != nullptr && !decoded->empty()) {
    out.pcm = *decoded;
  } else if (row.bankRow < sourceBank_->sourcePcm.size()) {
    out.pcm = sourceBank_->sourcePcm[row.bankRow].pcm;
  }
  out.sampleRate = row.sampleRate;
  out.rootKey = row.rootKey;
  out.fineTuneCents = row.fineTuneCents;
  out.looped = row.looped;
  out.loopStart = row.loopStart;
  out.loopEnd = row.loopEnd;
  out.adsrFields = row.adsrFields;
  out.hasAdsr = row.hasAdsr;
  out.isDrum = row.isDrum;
  return out;
}

akseq::codec::genesis::SampleToFmSource SampleToFmDialog::currentSource() const {
  return sourceAt(selectedSource_);
}

void SampleToFmDialog::selectSourceRow(int listIndex) {
  if (listIndex < 0 || listIndex >= static_cast<int>(sources_.size())) return;
  if (workerRunning_ && batchWorker_) return;
  cancelAndJoinWorker();
  stopPreview();
  selectedSource_ = listIndex;
  const SourceRow& row = sources_[static_cast<std::size_t>(listIndex)];
  selectedBankRow_ = static_cast<int>(row.bankRow);
  sourceData_ = sourceAt(listIndex);
  syncingSources_ = true;
  sourceTable_->setCurrentCell(listIndex, 1);
  syncingSources_ = false;
  syncingControls_ = true;
  rootKeySpin_->setValue(row.rootKey);
  loopCheck_->setChecked(!sourceData_.looped ? false : true);
  syncingControls_ = false;
  setCurrentMode(row.mode);
  if (row.dac && destinationCombo_ != nullptr) {
    const QSignalBlocker blocker(destinationCombo_);
    const int idx = destinationCombo_->findData(static_cast<int>(row.destination));
    if (idx >= 0) destinationCombo_->setCurrentIndex(idx);
  }
  if (row.hasConvertedResult) {
    result_ = row.convertedResult;
    dacPreview_ = result_.dac;
    psgPreview_ = result_.psg;
    candidates_ = result_.candidates;
    selectedCandidate_ =
        (row.convertedCandidateIndex >= 0 &&
         row.convertedCandidateIndex < static_cast<int>(candidates_.size()))
            ? row.convertedCandidateIndex
            : (!candidates_.empty() ? 0 : -1);
    updateSourceHeader();
    refreshAnalysis();
    rebuildCandidateTable();
    if (selectedCandidate_ >= 0 &&
        currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild) {
      selectCandidate(selectedCandidate_);
    } else {
      updateCharts();
    }
    updateModeUi();
    return;
  }
  candidates_.clear();
  selectedCandidate_ = -1;
  result_ = {};
  editedResult_ = {};
  dacPreview_ = {};
  psgPreview_ = {};
  rebuildCandidateTable();
  updateSourceHeader();
  refreshAnalysis();
  updateModeUi();
}

void SampleToFmDialog::updateSourceHeader() {
  if (sourceData_.pcm.empty()) {
    sourceTitleLabel_->setText(locText("smp2fm.source.empty"));
    sourceMetaLabel_->clear();
    return;
  }
  const SourceRow& row = sources_[static_cast<std::size_t>(selectedSource_)];
  sourceTitleLabel_->setText(QString::fromStdString(row.name));
  const double seconds = sourceData_.sampleRate > 0
                             ? static_cast<double>(sourceData_.pcm.size()) / sourceData_.sampleRate
                             : 0.0;
  sourceMetaLabel_->setText(locText("smp2fm.source.meta",
                                    {{"frames", std::to_string(sourceData_.pcm.size())},
                                     {"rate", std::to_string(sourceData_.sampleRate)},
                                     {"key", std::to_string(rootKeySpin_->value())},
                                     {"seconds", formatShortTime(seconds).toStdString()}}));
}

void SampleToFmDialog::refreshAnalysis() {
  if (sourceData_.pcm.empty()) return;
  akseq::codec::genesis::SampleToFmOptions opts;
  if (rootKeySpin_ != nullptr) opts.fitKey = rootKeySpin_->value();
  analysis_ = akseq::codec::genesis::analyzeSampleToFm(sourceData_, opts);
  if (!analysis_.valid) {
    analysisLabel_->setText(locText("smp2fm.analysis.error", {{"error", analysis_.error}}));
    recommendationLabel_->clear();
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
      SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
      if (!src.hasConvertedResult) {
        src.status = RowStatus::Failed;
        updateSourceRowVisuals(selectedSource_);
      }
    }
    return;
  }
  if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
    SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
    if (src.status == RowStatus::Pending) {
      src.status = RowStatus::Analyzed;
      updateSourceRowVisuals(selectedSource_);
    }
  }
  analysis_.rootKey = rootKeySpin_ != nullptr ? rootKeySpin_->value() : analysis_.rootKey;
  analysis_.fundamentalHz = analysis_.fundamentalHz > 0.0
                                ? analysis_.fundamentalHz
                                : midiToHz(static_cast<double>(analysis_.rootKey));
  analysisLabel_->setText(locText("smp2fm.analysis.info",
                                  {{"seconds", formatShortTime(analysis_.analysedSeconds).toStdString()},
                                   {"hz", QString::number(analysis_.fundamentalHz, 'f', 1).toStdString()},
                                   {"key", std::to_string(analysis_.rootKey)},
                                   {"harmonic", QString::number((1.0 - analysis_.noiseRatio) * 100.0, 'f', 0).toStdString()},
                                   {"attack", QString::number(analysis_.attackMs, 'f', 0).toStdString()}}));
  recommendationLabel_->setText(QString::fromStdString(analysis_.recommendation));
  updateSourceHeader();
  updateCharts();
}

void SampleToFmDialog::updateTargetUi() {
  if (targetCombo_ == nullptr) return;
  const auto target = static_cast<akseq::codec::genesis::SampleToFmTarget>(targetCombo_->currentData().toInt());
  const auto caps = akseq::codec::genesis::sampleToFmTargetCapabilities(target);
  QString text = QStringLiteral("6 FM / 1 DAC (shared with FM6)  |  3 tone + 1 noise PSG");
  if (caps.segaCdPcm) text += QStringLiteral("  |  8 RF5C164 / 64 KiB");
  if (caps.pwm32x) text += QStringLiteral("  |  %1 PWM").arg(caps.pwmChannels);
  capabilityLabel_->setText(text);
  updateDestinationOptions();
  // Update non-manual DAC routes to the best available chip for the new target,
  // and fall back any manual route whose chip is absent on the new target.
  if (sourceTable_ != nullptr) {
    const auto bestDest =
        akseq::codec::genesis::sampleToFmDestinationAvailable(
            target, akseq::codec::genesis::SampleToFmDestination::SegaCdRf5c164)
            ? akseq::codec::genesis::SampleToFmDestination::SegaCdRf5c164
            : (akseq::codec::genesis::sampleToFmDestinationAvailable(
                   target, akseq::codec::genesis::SampleToFmDestination::Pwm32x)
                   ? akseq::codec::genesis::SampleToFmDestination::Pwm32x
                   : akseq::codec::genesis::SampleToFmDestination::Ym2612Dac);
    const QSignalBlocker blocker(sourceTable_);
    for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
      SourceRow& src = sources_[static_cast<std::size_t>(i)];
      if (src.mode != akseq::codec::genesis::SampleToFmMode::DacCopy) continue;
      if (!src.manualRoute) {
        src.destination = bestDest;
      } else if (!akseq::codec::genesis::sampleToFmDestinationAvailable(target, src.destination)) {
        src.destination = akseq::codec::genesis::SampleToFmDestination::Ym2612Dac;
      }
      if (QTableWidgetItem* item = sourceTable_->item(i, 3)) {
        item->setText(routeLabelFor(src));
      }
      if (i == selectedSource_ && destinationCombo_ != nullptr) {
        const QSignalBlocker db(destinationCombo_);
        const int idx = destinationCombo_->findData(static_cast<int>(src.destination));
        if (idx >= 0) destinationCombo_->setCurrentIndex(idx);
      }
    }
  }
  updateSourceHeader();
}

void SampleToFmDialog::updateDestinationOptions() {
  if (destinationCombo_ == nullptr || targetCombo_ == nullptr) return;
  const auto target = static_cast<akseq::codec::genesis::SampleToFmTarget>(targetCombo_->currentData().toInt());
  const int previous = destinationCombo_->currentData().isValid() ? destinationCombo_->currentData().toInt() : 0;
  destinationCombo_->blockSignals(true);
  destinationCombo_->clear();
  auto* model = qobject_cast<QStandardItemModel*>(destinationCombo_->model());
  for (int i = 0; i < 3; ++i) {
    const auto dest = static_cast<akseq::codec::genesis::SampleToFmDestination>(i);
    const bool available = akseq::codec::genesis::sampleToFmDestinationAvailable(target, dest);
    destinationCombo_->addItem(locText(i == 0 ? "smp2fm.dest.ymdac" : i == 1 ? "smp2fm.dest.rf5" : "smp2fm.dest.pwm"),
                               i);
    if (!available && model != nullptr && model->item(i) != nullptr) {
      model->item(i)->setEnabled(false);
      model->item(i)->setToolTip(locText("smp2fm.dest.unavailable"));
    } else if (model != nullptr && model->item(i) != nullptr) {
      model->item(i)->setToolTip(locText("smp2fm.dest.available"));
    }
  }
  int select = previous;
  if (select < 0 || select > 2 ||
      !akseq::codec::genesis::sampleToFmDestinationAvailable(
          target, static_cast<akseq::codec::genesis::SampleToFmDestination>(select))) {
    select = 0;
    for (int i = 0; i < 3; ++i) {
      if (akseq::codec::genesis::sampleToFmDestinationAvailable(
              target, static_cast<akseq::codec::genesis::SampleToFmDestination>(i))) {
        select = i;
        break;
      }
    }
  }
  destinationCombo_->setCurrentIndex(select);
  destinationCombo_->blockSignals(false);
}

void SampleToFmDialog::updateModeUi() {
  if (modeCombo_ == nullptr) return;
  const auto mode = currentMode();
  const bool fm = mode == akseq::codec::genesis::SampleToFmMode::FmRebuild;
  const bool dac = mode == akseq::codec::genesis::SampleToFmMode::DacCopy;
  const bool psg = mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
                   mode == akseq::codec::genesis::SampleToFmMode::PsgNoise;
  modeOptionsStack_->setCurrentIndex(dac ? 0 : fm ? 1 : 2);
  destinationLabel_->setVisible(dac);
  destinationCombo_->setVisible(dac);
  if (psgNoiseTypeCombo_ != nullptr) {
    psgNoiseTypeCombo_->setEnabled(mode == akseq::codec::genesis::SampleToFmMode::PsgNoise);
  }
  if (seedLabel_ != nullptr) seedLabel_->setVisible(fm);
  if (seedSpin_ != nullptr) seedSpin_->setVisible(fm);
  fitButton_->setVisible(fm);
  if (algorithmBox_ != nullptr) algorithmBox_->setVisible(fm);
  if (editorBox_ != nullptr) editorBox_->setVisible(fm);
  chartTabs_->setMaximumHeight(fm ? 158 : QWIDGETSIZE_MAX);
  chartTabs_->setMinimumHeight(fm ? 136 : 220);
  if (fm) {
    if (candidates_.empty() && !sourceData_.pcm.empty() && !workerRunning_) {
      startFit();
    }
  } else if (dac) {
    cancelAndJoinWorker();
    refreshDacPreview();
  } else if (psg) {
    cancelAndJoinWorker();
    refreshPsgPreview();
  }
  updateApplyState();
}

void SampleToFmDialog::updateApplyState() {
  if (applyButton_ == nullptr) return;
  const auto mode = currentMode();
  const bool fm = mode == akseq::codec::genesis::SampleToFmMode::FmRebuild;
  const bool psg = mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
                   mode == akseq::codec::genesis::SampleToFmMode::PsgNoise;
  const auto pendingEntries = collectPendingConversions();
  const int pendingCount = static_cast<int>(pendingEntries.size());
  if (!sourceData_.pcm.empty()) {
    const bool ready = fm ? (selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size()) &&
                             !candidates_.empty() && selectedAlgorithmMask() != 0)
                          : (psg ? (psgPreview_.ok && !psgPreview_.renderedPcm.empty())
                                 : (dacPreview_.ok && !dacPreview_.pcm.empty()));
    applyButton_->setEnabled((ready || pendingCount > 0) && !workerRunning_);
    previewSourceButton_->setEnabled(true);
    previewResultButton_->setEnabled(ready && !workerRunning_);
    fitButton_->setEnabled(fm && !workerRunning_ && selectedAlgorithmMask() != 0);
    fitButton_->setText(candidates_.empty() ? locText("smp2fm.fit") : locText("smp2fm.refit"));
  } else {
    applyButton_->setEnabled(pendingCount > 0 && !workerRunning_);
    previewSourceButton_->setEnabled(false);
    previewResultButton_->setEnabled(false);
    fitButton_->setEnabled(false);
  }
  const QString previewLabel =
      fm ? locText("smp2fm.preview.fm")
         : (psg ? locText("smp2fm.preview.psg") : locText("smp2fm.preview.dac"));
  previewResultButton_->setLabel(previewLabel);
  previewResultButton_->setToolTip(previewLabel);
  if (pendingCount >= 2) {
    applyButton_->setText(
        locText("smp2fm.apply.batch", {{"count", std::to_string(pendingCount)}}));
  } else {
    applyButton_->setText(
        fm ? locText("smp2fm.apply.fm")
           : (psg ? locText("smp2fm.apply.psg") : locText("smp2fm.apply.dac")));
  }
  if (autoConvertButton_ != nullptr) {
    const bool cancelling = workerRunning_ && batchWorker_;
    autoConvertButton_->setEnabled(cancelling || (!workerRunning_ && !sources_.empty()));
    autoConvertButton_->setText(cancelling ? locText("smp2fm.auto.cancel") : locText("smp2fm.auto"));
  }
  const bool editing = fm && selectedCandidate_ >= 0 && !workerRunning_;
  operatorTable_->setEnabled(editing);
  algorithmSpin_->setEnabled(editing);
  feedbackSpin_->setEnabled(editing);
  lfoEnableCheck_->setEnabled(editing);
  lfoRateSpin_->setEnabled(editing);
  amsSpin_->setEnabled(editing);
  pmsSpin_->setEnabled(editing);
  if (!editing) editorHintLabel_->setText(locText("smp2fm.editor.hint.disabled"));
}

void SampleToFmDialog::updateCharts() {
  if (waveformChart_ == nullptr) return;
  const auto mode = currentMode();
  const bool fm = mode == akseq::codec::genesis::SampleToFmMode::FmRebuild;
  const bool psg = mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
                   mode == akseq::codec::genesis::SampleToFmMode::PsgNoise;
  std::vector<std::int16_t> resultPcm;
  unsigned resultRate = 44100;
  int resultKey = rootKeySpin_->value();
  if (fm) {
    if (selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
      resultPcm = candidates_[static_cast<std::size_t>(selectedCandidate_)].renderedPcm;
      resultRate = candidates_[static_cast<std::size_t>(selectedCandidate_)].previewRate;
      resultKey = candidates_[static_cast<std::size_t>(selectedCandidate_)].previewKey;
    }
  } else if (psg) {
    resultPcm = psgPreview_.renderedPcm;
    resultRate = psgPreview_.previewRate;
    resultKey = psgPreview_.previewKey;
  } else {
    resultPcm = dacPreview_.pcm;
    resultRate = dacPreview_.sampleRate;
    resultKey = dacPreview_.rootKey;
  }
  waveformChart_->setWaveforms(sourceData_.pcm, sourceData_.sampleRate, resultPcm, resultRate);
  envelopeChart_->setEnvelopes(analysis_.envelope, displayEnvelope(resultPcm, 24));
  harmonicChart_->setHarmonics(analysis_.harmonics,
                               displayHarmonics(resultPcm, resultRate, midiToHz(static_cast<double>(resultKey)), 16));
}

akseq::codec::genesis::SampleToFmOptions SampleToFmDialog::collectOptions() const {
  using namespace akseq::codec::genesis;
  SampleToFmOptions opts;
  opts.mode = currentMode();
  opts.psgNoiseTypeOverride =
      psgNoiseTypeCombo_ != nullptr && psgNoiseTypeCombo_->currentData().isValid()
          ? psgNoiseTypeCombo_->currentData().toInt()
          : 0;
  opts.target = static_cast<SampleToFmTarget>(targetCombo_->currentData().toInt());
  if (destinationCombo_->currentData().isValid()) {
    opts.destination = static_cast<SampleToFmDestination>(destinationCombo_->currentData().toInt());
  }
  opts.fitKey = rootKeySpin_->value();
  opts.algorithmMask = selectedAlgorithmMask();
  const int q = std::clamp(qualityCombo_->currentIndex(), 0, 2);
  opts.screenCandidates = q == 0 ? 8 : q == 1 ? 16 : 36;
  opts.refineRounds = q == 0 ? 1 : q == 1 ? 1 : 2;
  opts.refineBudget = q == 0 ? 12 : q == 1 ? 20 : 32;
  opts.maxAnalysisSeconds = 0.85;
  opts.harmonicWeight = static_cast<double>(weightSliders_[0]->value()) / 50.0;
  opts.envelopeWeight = static_cast<double>(weightSliders_[1]->value()) / 50.0;
  opts.attackWeight = static_cast<double>(weightSliders_[2]->value()) / 50.0;
  opts.dacNormalize = normalizeCheck_->isChecked();
  opts.dacQuantize = quantizeCheck_->isChecked();
  opts.dacJitter = jitterCheck_->isChecked();
  opts.dacJitterAmount = static_cast<double>(jitterAmountSpin_->value()) / 100.0;
  opts.dacLoop = loopCheck_->isChecked();
  opts.dacLoopStart = 0;
  opts.dacLoopEnd = 0;
  const int seedNum = seedSpin_ != nullptr ? seedSpin_->value() : 1;
  opts.dacSeed = (seedNum <= 1)
                     ? 0x2612u
                     : std::max<std::uint32_t>(
                           1u, 0x2612u ^ (static_cast<std::uint32_t>(seedNum) * 0x9E3779B9u));
  opts.fitDetune = fitDetuneCheck_ != nullptr ? fitDetuneCheck_->isChecked() : true;
  opts.fitAttackSustain =
      fitAttackSustainCheck_ != nullptr ? fitAttackSustainCheck_->isChecked() : true;
  opts.fitTimeMorph = fitTimeMorphCheck_ != nullptr ? fitTimeMorphCheck_->isChecked() : false;
  opts.morphStepMs = morphStepSpin_ != nullptr ? morphStepSpin_->value() : 40;
  return opts;
}

int SampleToFmDialog::selectedAlgorithmMask() const {
  int mask = 0;
  for (int i = 0; i < 8; ++i) {
    if (algorithmChecks_[static_cast<std::size_t>(i)]->isChecked()) mask |= (1 << i);
  }
  return mask;
}

void SampleToFmDialog::refreshDacPreview() {
  if (currentMode() != akseq::codec::genesis::SampleToFmMode::DacCopy) return;
  if (sourceData_.pcm.empty()) {
    dacPreview_ = {};
    result_ = {};
    updateCharts();
    updateApplyState();
    return;
  }
  const auto opts = collectOptions();
  dacPreview_ = akseq::codec::genesis::convertSampleToYmDac(sourceData_, opts);
  quantizeCheck_->setVisible(dacPreview_.destination == akseq::codec::genesis::SampleToFmDestination::Ym2612Dac);
  result_ = {};
  result_.source = sourceData_;
  result_.options = opts;
  result_.analysis = analysis_;
  result_.dac = dacPreview_;
  result_.ok = dacPreview_.ok;
  result_.error = dacPreview_.error;
  if (!dacPreview_.ok) {
    recommendationLabel_->setText(locText("smp2fm.dac.error", {{"error", dacPreview_.error}}));
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
      SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
      src.status = RowStatus::Failed;
      src.hasConvertedResult = false;
      updateSourceRowVisuals(selectedSource_);
    }
  } else {
    recommendationLabel_->setText(
        locText("smp2fm.dac.summary",
                {{"destination", akseq::codec::genesis::sampleToFmDestinationName(dacPreview_.destination)},
                 {"summary", dacPreview_.summary}}));
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
      SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
      src.status = RowStatus::Converted;
      src.matchScore = 1.0;
      src.hasConvertedResult = true;
      src.convertedResult = result_;
      src.convertedCandidateIndex = -1;
      src.convertedEntry.bankRow = src.bankRow;
      src.convertedEntry.mode = akseq::codec::genesis::SampleToFmMode::DacCopy;
      src.convertedEntry.dac = dacPreview_;
      updateSourceRowVisuals(selectedSource_);
      scheduleSongPreviewRefresh();
    }
  }
  updateCharts();
  updateApplyState();
}

void SampleToFmDialog::refreshPsgPreview() {
  const auto mode = currentMode();
  if (mode != akseq::codec::genesis::SampleToFmMode::PsgTone &&
      mode != akseq::codec::genesis::SampleToFmMode::PsgNoise) {
    return;
  }
  if (sourceData_.pcm.empty()) {
    psgPreview_ = {};
    result_ = {};
    updateCharts();
    updateApplyState();
    return;
  }
  const auto opts = collectOptions();
  psgPreview_ = akseq::codec::genesis::convertSampleToPsg(sourceData_, opts);
  result_ = {};
  result_.source = sourceData_;
  result_.options = opts;
  result_.analysis = analysis_;
  result_.psg = psgPreview_;
  result_.ok = psgPreview_.ok;
  result_.error = psgPreview_.error;
  if (!psgPreview_.ok) {
    if (psgInfoLabel_ != nullptr) psgInfoLabel_->setText(QString::fromStdString(psgPreview_.error));
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
      SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
      src.status = RowStatus::Failed;
      src.hasConvertedResult = false;
      updateSourceRowVisuals(selectedSource_);
    }
  } else {
    if (psgInfoLabel_ != nullptr) {
      psgInfoLabel_->setText(QString::fromStdString(psgPreview_.summary) +
                             QStringLiteral("  |  %1% match").arg(
                                 static_cast<int>(std::lround(psgPreview_.score * 100.0))));
    }
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
      SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
      src.status = RowStatus::Converted;
      src.matchScore = psgPreview_.score;
      src.hasConvertedResult = true;
      src.convertedResult = result_;
      src.convertedCandidateIndex = -1;
      src.convertedEntry.bankRow = src.bankRow;
      src.convertedEntry.mode = mode;
      src.convertedEntry.psgPatch = psgPreview_.patch;
      updateSourceRowVisuals(selectedSource_);
      scheduleSongPreviewRefresh();
    }
  }
  updateCharts();
  updateApplyState();
}

void SampleToFmDialog::rebuildCandidateTable() {
  if (candidateSpin_ == nullptr) return;
  const int count = static_cast<int>(candidates_.size());
  if (count <= 0) {
    candidateSpin_->configure(1, 1, 1, std::numeric_limits<int>::min());
    candidateSpin_->setEnabled(false);
    if (candidateInfoLabel_ != nullptr) {
      candidateInfoLabel_->setText(QStringLiteral("-"));
      candidateInfoLabel_->setToolTip(locText("smp2fm.candidates.empty"));
    }
    return;
  }
  const int clamped = std::clamp(selectedCandidate_, 0, count - 1);
  candidateSpin_->configure(1, count, clamped + 1, std::numeric_limits<int>::min());
  candidateSpin_->setEnabled(!workerRunning_);
  const auto& c = candidates_[static_cast<std::size_t>(clamped)];
  if (candidateInfoLabel_ != nullptr) {
    const int pct = static_cast<int>(std::lround(std::clamp(c.score, 0.0, 1.0) * 100.0));
    candidateInfoLabel_->setText(QStringLiteral("/ %1 (%2%)").arg(count).arg(pct));
    candidateInfoLabel_->setToolTip(
        QStringLiteral("Algorithm %1 | Match %2% (Harmonic %3% / Envelope %4% / Attack %5% / Wave %6%)")
            .arg(c.algorithm)
            .arg(pct)
            .arg(static_cast<int>(std::lround(std::clamp(c.harmonicScore, 0.0, 1.0) * 100.0)))
            .arg(static_cast<int>(std::lround(std::clamp(c.envelopeScore, 0.0, 1.0) * 100.0)))
            .arg(static_cast<int>(std::lround(std::clamp(c.attackScore, 0.0, 1.0) * 100.0)))
            .arg(static_cast<int>(std::lround(std::clamp(c.waveformScore, 0.0, 1.0) * 100.0))));
  }
}

void SampleToFmDialog::selectCandidate(int index) {
  if (index < 0 || index >= static_cast<int>(candidates_.size())) return;
  selectedCandidate_ = index;
  rebuildCandidateTable();
  loadPatchToControls();
  updateCharts();
  updateApplyState();
  if (editorHintLabel_ != nullptr) {
    editorHintLabel_->setText(QString::fromStdString(candidates_[static_cast<std::size_t>(index)].label));
  }
  if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
    SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
    if (src.hasConvertedResult) {
      const auto& chosen = candidates_[static_cast<std::size_t>(index)];
      src.convertedCandidateIndex = index;
      src.convertedEntry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
      src.convertedEntry.fmPatch = chosen.patch;
      src.matchScore = chosen.score;
      updateSourceRowVisuals(selectedSource_);
      scheduleSongPreviewRefresh();
    }
  }
}

void SampleToFmDialog::updateOperatorRolesAndDiagram(int algorithm, int feedback) {
  const int alg = std::clamp(algorithm, 0, 7);
  const int fb = std::clamp(feedback, 0, 7);
  if (algorithmBox_ != nullptr) {
    algorithmBox_->setTitle(
        locText("smp2fm.alg.diagram", {{"alg", std::to_string(alg)}, {"fb", std::to_string(fb)}}));
  }
  if (algorithmDiagram_ != nullptr) {
    algorithmDiagram_->setAlgorithm(alg, fb);
  }
  if (operatorTable_ == nullptr) return;
  const std::uint8_t carrierMask = kYmAlgCarrierMask[static_cast<std::size_t>(alg)];
  const QString carTag = locText("smp2fm.op.carrier");
  const QString modTag = locText("smp2fm.op.modulator");
  const QString carTip = locText("smp2fm.op.carrier.tip");
  const QString modTip = locText("smp2fm.op.modulator.tip");
  for (int row = 0; row < 4; ++row) {
    QLabel* badge = opRoleLabels_[static_cast<std::size_t>(row)];
    if (badge == nullptr) continue;
    const bool carrier = (carrierMask & (1u << row)) != 0u;
    badge->setText(carrier ? carTag : modTag);
    badge->setStyleSheet(
        carrier ? QStringLiteral("QLabel { color: %1; background: rgba(%2,%3,%4,46); "
                                 "border: 1px solid %1; border-radius: 4px; "
                                 "font-weight: 700; font-size: 9px; padding: 0px; }")
                      .arg(theme_.accent.name())
                      .arg(theme_.accent.red())
                      .arg(theme_.accent.green())
                      .arg(theme_.accent.blue())
                : QStringLiteral("QLabel { color: %1; background: %2; "
                                 "border: 1px solid %3; border-radius: 4px; "
                                 "font-weight: 600; font-size: 9px; padding: 0px; }")
                      .arg(theme_.textDim.name())
                      .arg(theme_.panelAltBg.name())
                      .arg(theme_.border.name()));
    badge->setToolTip(carrier ? carTip : modTip);
  }
}

void SampleToFmDialog::loadPatchToControls() {
  if (selectedCandidate_ < 0 || selectedCandidate_ >= static_cast<int>(candidates_.size())) return;
  const auto& patch = candidates_[static_cast<std::size_t>(selectedCandidate_)].patch;
  syncingControls_ = true;
  algorithmSpin_->setValue(patch.algorithm & 7u);
  feedbackSpin_->setValue(patch.feedback & 7u);
  lfoEnableCheck_->setChecked(patch.lfoEnabled);
  lfoRateSpin_->setValue(patch.lfoRate & 7u);
  amsSpin_->setValue(patch.ams & 3u);
  pmsSpin_->setValue(patch.pms & 7u);
  for (int row = 0; row < 4; ++row) {
    const auto& op = patch.operators[static_cast<std::size_t>(row)];
    const std::array<int, 10> values{op.mul, op.detune, op.totalLevel, op.rateScaling, op.attackRate,
                                     op.decayRate, op.sustainRate, op.releaseRate, op.sustainLevel, op.ssgEg};
    for (int col = 0; col < 10; ++col) {
      opKnobs_[static_cast<std::size_t>(row)][static_cast<std::size_t>(col)]->setValue(
          values[static_cast<std::size_t>(col)]);
    }
    opAmChecks_[static_cast<std::size_t>(row)]->setChecked(op.amplitudeModulation);
  }
  updateOperatorRolesAndDiagram(patch.algorithm & 7u, patch.feedback & 7u);
  syncingControls_ = false;
}

akseq::config::FmPatch SampleToFmDialog::readPatchFromControls() const {
  akseq::config::FmPatch patch;
  patch.algorithm = static_cast<std::uint8_t>(algorithmSpin_->value() & 7);
  patch.feedback = static_cast<std::uint8_t>(feedbackSpin_->value() & 7);
  patch.lfoEnabled = lfoEnableCheck_->isChecked();
  patch.lfoRate = static_cast<std::uint8_t>(lfoRateSpin_->value() & 7);
  patch.ams = static_cast<std::uint8_t>(amsSpin_->value() & 3);
  patch.pms = static_cast<std::uint8_t>(pmsSpin_->value() & 7);
  for (int row = 0; row < 4; ++row) {
    auto& op = patch.operators[static_cast<std::size_t>(row)];
    const auto value = [this, row](int col) {
      return std::clamp(opKnobs_[static_cast<std::size_t>(row)][static_cast<std::size_t>(col)]->value(),
                        0, 127);
    };
    op.mul = static_cast<std::uint8_t>(std::min(value(0), 15));
    op.detune = static_cast<std::uint8_t>(std::min(value(1), 7));
    op.totalLevel = static_cast<std::uint8_t>(value(2));
    op.rateScaling = static_cast<std::uint8_t>(std::min(value(3), 3));
    op.attackRate = static_cast<std::uint8_t>(std::min(value(4), 31));
    op.decayRate = static_cast<std::uint8_t>(std::min(value(5), 31));
    op.sustainRate = static_cast<std::uint8_t>(std::min(value(6), 31));
    op.releaseRate = static_cast<std::uint8_t>(std::min(value(7), 15));
    op.sustainLevel = static_cast<std::uint8_t>(std::min(value(8), 15));
    op.ssgEg = static_cast<std::uint8_t>(std::min(value(9), 15));
    op.amplitudeModulation = opAmChecks_[static_cast<std::size_t>(row)]->isChecked();
  }
  if (selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
    const auto& srcPatch = candidates_[static_cast<std::size_t>(selectedCandidate_)].patch;
    patch.pitchOffsetCents = srcPatch.pitchOffsetCents;
    patch.morphFrames = srcPatch.morphFrames;
    patch.morphLoop = srcPatch.morphLoop;
    patch.morphLoopStartMs = srcPatch.morphLoopStartMs;
    patch.morphLoopEndMs = srcPatch.morphLoopEndMs;
  }
  return patch;
}

void SampleToFmDialog::onEditorChanged() {
  if (syncingControls_ || selectedCandidate_ < 0 || selectedCandidate_ >= static_cast<int>(candidates_.size())) {
    return;
  }
  editorHintLabel_->setText(locText("smp2fm.editor.scoring"));
  // Push live knob edits straight to the playing song preview without restarting!
  if (songPreviewPlaying_ && selectedSource_ >= 0 &&
      selectedSource_ < static_cast<int>(sources_.size())) {
    SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
    src.hasConvertedResult = true;
    src.convertedEntry.bankRow = src.bankRow;
    src.convertedEntry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
    src.convertedEntry.fmPatch = readPatchFromControls();
    scheduleSongPreviewRefresh();
  }
  editDebounce_->start();
}

void SampleToFmDialog::evaluateEditedPatchNow() {
  if (selectedCandidate_ < 0 || selectedCandidate_ >= static_cast<int>(candidates_.size()) ||
      sourceData_.pcm.empty() || workerRunning_) {
    return;
  }
  const auto opts = collectOptions();
  const akseq::config::FmPatch patch = readPatchFromControls();
  const auto evaluated =
      akseq::codec::genesis::evaluateSampleToFmPatch(sourceData_, opts, patch, rootKeySpin_->value());
  if (!evaluated.ok || evaluated.candidates.empty()) {
    editorHintLabel_->setText(locText("smp2fm.editor.error", {{"error", evaluated.error}}));
    return;
  }
  auto updated = evaluated.candidates.front();
  updated.label = QStringLiteral("Edited algorithm %1 - %2% match")
                      .arg(updated.algorithm)
                      .arg(static_cast<int>(std::lround(updated.score * 100.0)))
                      .toStdString();
  candidates_[static_cast<std::size_t>(selectedCandidate_)] = updated;
  result_.ok = true;
  result_.source = sourceData_;
  result_.options = opts;
  result_.analysis = evaluated.analysis;
  result_.candidates = candidates_;
  result_.bestCandidate = selectedCandidate_;
  rebuildCandidateTable();
  editorHintLabel_->setText(QString::fromStdString(updated.label) + QStringLiteral("  |  ") +
                            locText("smp2fm.editor.edited"));
  if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
    SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
    src.status = RowStatus::Converted;
    src.matchScore = updated.score;
    src.hasConvertedResult = true;
    src.convertedResult = result_;
    src.convertedCandidateIndex = selectedCandidate_;
    src.convertedEntry.bankRow = src.bankRow;
    src.convertedEntry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
    src.convertedEntry.fmPatch = updated.patch;
    updateSourceRowVisuals(selectedSource_);
    scheduleSongPreviewRefresh();
  }
  updateCharts();
  updateApplyState();
}

void SampleToFmDialog::startFit() {
  if (sourceData_.pcm.empty() ||
      currentMode() != akseq::codec::genesis::SampleToFmMode::FmRebuild) {
    return;
  }
  if (selectedAlgorithmMask() == 0) return;
  cancelAndJoinWorker();
  batchWorker_ = false;
  stopPreview();
  const auto opts = collectOptions();
  const auto source = sourceData_;
  candidates_.clear();
  selectedCandidate_ = -1;
  result_ = {};
  rebuildCandidateTable();
  updateCharts();
  updateApplyState();
  workerRunning_ = true;
  workerCancel_.store(false, std::memory_order_relaxed);
  workerDone_.store(false, std::memory_order_relaxed);
  workerDoneCount_.store(0, std::memory_order_relaxed);
  workerTotalCount_.store(1, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(stageMutex_);
    workerStage_.clear();
  }
  progressBar_->setValue(0);
  progressBar_->setFormat(locText("smp2fm.fit.running"));
  progressBar_->setVisible(true);
  fitButton_->setEnabled(false);
  applyButton_->setEnabled(false);
  previewResultButton_->setEnabled(false);
  editorHintLabel_->setText(locText("smp2fm.fit.running"));
  worker_ = std::thread([this, source, opts]() {
    auto callback = [this](int done, int total, const std::string& stage) {
      workerDoneCount_.store(done, std::memory_order_relaxed);
      workerTotalCount_.store(std::max(1, total), std::memory_order_relaxed);
      std::lock_guard<std::mutex> lock(stageMutex_);
      workerStage_ = stage;
    };
    auto converted = akseq::codec::genesis::convertSampleToFm(source, opts, callback, &workerCancel_);
    {
      std::lock_guard<std::mutex> lock(workerMutex_);
      pendingResult_ = std::move(converted);
    }
    workerDone_.store(true, std::memory_order_release);
  });
}

void SampleToFmDialog::setBatchControlsEnabled(bool enabled) {
  if (sourceTable_ != nullptr) sourceTable_->setEnabled(enabled);
  if (sourceSearch_ != nullptr) sourceSearch_->setEnabled(enabled && !sources_.empty());
  if (targetCombo_ != nullptr) targetCombo_->setEnabled(enabled);
  if (modeCombo_ != nullptr) modeCombo_->setEnabled(enabled);
  if (modeOptionsStack_ != nullptr) modeOptionsStack_->setEnabled(enabled);
  if (seedSpin_ != nullptr) seedSpin_->setEnabled(enabled);
  if (candidateSpin_ != nullptr) candidateSpin_->setEnabled(enabled && !candidates_.empty());
  if (editorBox_ != nullptr) editorBox_->setEnabled(enabled);
  updateApplyState();
}

void SampleToFmDialog::startAutoConvert() {
  if (workerRunning_ || sources_.empty()) return;
  const akseq::codec::genesis::SampleToFmOptions baseOptions = collectOptions();
  struct Job {
    int listIndex = -1;
    int bankRow = -1;
    std::string name;
    bool usedInSong = false;
    akseq::codec::genesis::SampleToFmMode mode =
        akseq::codec::genesis::SampleToFmMode::FmRebuild;
    akseq::codec::genesis::SampleToFmDestination destination =
        akseq::codec::genesis::SampleToFmDestination::Ym2612Dac;
    akseq::codec::genesis::SampleToFmSource source;
  };
  std::vector<Job> jobs;
  jobs.reserve(sources_.size());
  for (int i = 0; i < static_cast<int>(sources_.size()); ++i) {
    const SourceRow& row = sources_[static_cast<std::size_t>(i)];
    if (!row.usable) continue;
    auto source = sourceAt(i);
    if (source.pcm.empty()) continue;
    Job job;
    job.listIndex = i;
    job.bankRow = static_cast<int>(row.bankRow);
    job.name = row.name;
    job.usedInSong = row.usedInSong;
    job.mode = row.mode;
    job.destination = row.destination;
    job.source = std::move(source);
    jobs.push_back(std::move(job));
  }
  if (jobs.empty()) return;
  // Convert the current song's instruments first so status turns green immediately.
  std::stable_sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) {
    return a.usedInSong && !b.usedInSong;
  });
  cancelAndJoinWorker();
  stopPreview();
  batchApplied_ = false;
  batchResults_.clear();
  batchSkipped_ = 0;
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    pendingBatch_.clear();
    pendingBatchUpdates_.clear();
    pendingBatchSkipped_ = 0;
    pendingResult_ = {};
  }
  workerRunning_ = true;
  batchWorker_ = true;
  workerCancel_.store(false, std::memory_order_relaxed);
  workerDone_.store(false, std::memory_order_relaxed);
  workerDoneCount_.store(0, std::memory_order_relaxed);
  workerTotalCount_.store(
      std::max(1, static_cast<int>(jobs.size()) * 1000), std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(stageMutex_);
    workerStage_.clear();
  }
  progressBar_->setValue(0);
  progressBar_->setFormat(locText("smp2fm.auto.running"));
  progressBar_->setVisible(true);
  editorHintLabel_->setText(locText("smp2fm.auto.running"));
  setBatchControlsEnabled(false);
  worker_ = std::thread([this, jobs = std::move(jobs), baseOptions]() {
    std::vector<akseq::codec::genesis::SampleToFmBatchEntry> entries;
    int skipped = 0;
    const int total = static_cast<int>(jobs.size());
    for (int i = 0; i < total; ++i) {
      if (workerCancel_.load(std::memory_order_relaxed)) break;
      const Job& job = jobs[static_cast<std::size_t>(i)];
      const std::string prefix = "Auto " + std::to_string(i + 1) + "/" + std::to_string(total) +
                                 ": " + job.name;
      {
        std::lock_guard<std::mutex> lock(stageMutex_);
        const char* label =
            job.mode == akseq::codec::genesis::SampleToFmMode::DacCopy ? " - DAC copy"
            : job.mode == akseq::codec::genesis::SampleToFmMode::PsgTone ? " - PSG Tone"
            : job.mode == akseq::codec::genesis::SampleToFmMode::PsgNoise ? " - PSG Noise"
                                                                          : " - FM rebuild";
        workerStage_ = prefix + label;
      }
      PendingBatchUpdate upd;
      upd.listIndex = job.listIndex;
      akseq::codec::genesis::SampleToFmBatchEntry entry;
      entry.bankRow = static_cast<std::size_t>(job.bankRow);
      if (job.mode == akseq::codec::genesis::SampleToFmMode::DacCopy) {
        akseq::codec::genesis::SampleToFmOptions opts = baseOptions;
        opts.mode = akseq::codec::genesis::SampleToFmMode::DacCopy;
        opts.destination = job.destination;
        opts.fitKey = job.source.rootKey >= 0 ? job.source.rootKey : baseOptions.fitKey;
        // Each DAC job follows ITS OWN source's loop flag, not the checkbox of whichever
        // row happened to be selected when Auto Convert All started.
        opts.dacLoop = job.source.looped;
        entry.mode = akseq::codec::genesis::SampleToFmMode::DacCopy;
        entry.dac = akseq::codec::genesis::convertSampleToYmDac(job.source, opts);
        if (!entry.dac.ok || entry.dac.pcm.empty()) {
          ++skipped;
          upd.ok = false;
        } else {
          upd.ok = true;
          upd.score = 1.0;
          upd.result.ok = true;
          upd.result.source = job.source;
          upd.result.options = opts;
          upd.result.dac = entry.dac;
          upd.entry = entry;
          entries.push_back(std::move(entry));
        }
        workerDoneCount_.store((i + 1) * 1000, std::memory_order_relaxed);
      } else if (job.mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
                 job.mode == akseq::codec::genesis::SampleToFmMode::PsgNoise) {
        akseq::codec::genesis::SampleToFmOptions opts = baseOptions;
        opts.mode = job.mode;
        opts.fitKey = job.source.rootKey >= 0 ? job.source.rootKey : baseOptions.fitKey;
        entry.mode = job.mode;
        const auto psgRes = akseq::codec::genesis::convertSampleToPsg(job.source, opts);
        if (!psgRes.ok) {
          ++skipped;
          upd.ok = false;
        } else {
          entry.psgPatch = psgRes.patch;
          upd.ok = true;
          upd.score = psgRes.score;
          upd.result.ok = true;
          upd.result.source = job.source;
          upd.result.options = opts;
          upd.result.psg = psgRes;
          upd.entry = entry;
          entries.push_back(std::move(entry));
        }
        workerDoneCount_.store((i + 1) * 1000, std::memory_order_relaxed);
      } else {
        akseq::codec::genesis::SampleToFmOptions opts = baseOptions;
        opts.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
        opts.fitKey = job.source.rootKey >= 0 ? job.source.rootKey : baseOptions.fitKey;
        const auto callback = [this, i, prefix](int done, int totalStages,
                                                const std::string& stage) {
          const int local = totalStages > 0
                                ? std::clamp(done * 1000 / totalStages, 0, 1000)
                                : 0;
          workerDoneCount_.store(i * 1000 + local, std::memory_order_relaxed);
          std::lock_guard<std::mutex> lock(stageMutex_);
          workerStage_ = prefix + " - " + stage;
        };
        auto converted = akseq::codec::genesis::convertSampleToFm(
            job.source, opts, callback, &workerCancel_);
        if (workerCancel_.load(std::memory_order_relaxed)) break;
        if (!converted.ok || converted.bestCandidate < 0 ||
            converted.bestCandidate >= static_cast<int>(converted.candidates.size())) {
          ++skipped;
          upd.ok = false;
        } else {
          const auto& best =
              converted.candidates[static_cast<std::size_t>(converted.bestCandidate)];
          entry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
          entry.fmPatch = best.patch;
          upd.ok = true;
          upd.score = best.score;
          upd.result = std::move(converted);
          upd.entry = entry;
          entries.push_back(std::move(entry));
        }
        workerDoneCount_.store((i + 1) * 1000, std::memory_order_relaxed);
      }
      {
        std::lock_guard<std::mutex> lock(workerMutex_);
        pendingBatchUpdates_.push_back(std::move(upd));
      }
    }
    {
      std::lock_guard<std::mutex> lock(workerMutex_);
      pendingBatch_ = std::move(entries);
      pendingBatchSkipped_ = skipped;
    }
    workerDone_.store(true, std::memory_order_release);
  });
}

void SampleToFmDialog::drainPendingBatchUpdates() {
  std::vector<PendingBatchUpdate> updates;
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    if (pendingBatchUpdates_.empty()) return;
    updates.swap(pendingBatchUpdates_);
  }
  bool anyConverted = false;
  for (PendingBatchUpdate& upd : updates) {
    if (upd.listIndex < 0 || upd.listIndex >= static_cast<int>(sources_.size())) continue;
    SourceRow& src = sources_[static_cast<std::size_t>(upd.listIndex)];
    if (upd.ok) {
      src.status = RowStatus::Converted;
      src.matchScore = upd.score;
      src.hasConvertedResult = true;
      src.convertedResult = std::move(upd.result);
      src.convertedCandidateIndex = src.convertedResult.bestCandidate;
      src.convertedEntry = std::move(upd.entry);
      anyConverted = true;
    } else {
      src.status = RowStatus::Failed;
    }
    updateSourceRowVisuals(upd.listIndex);
  }
  // If Preview Song is playing while Auto Convert All runs, hot-swap each newly
  // converted instrument into playback immediately without restarting the song!
  if (anyConverted && songPreviewPlaying_) {
    scheduleSongPreviewRefresh();
  }
}

void SampleToFmDialog::cancelAndJoinWorker() {
  const bool wasBatch = batchWorker_;
  if (worker_.joinable()) {
    workerCancel_.store(true, std::memory_order_relaxed);
    worker_.join();
  }
  workerRunning_ = false;
  workerDone_.store(false, std::memory_order_relaxed);
  if (progressBar_ != nullptr) {
    progressBar_->setVisible(false);
  }
  if (fitButton_ != nullptr) fitButton_->setEnabled(!sourceData_.pcm.empty());
  batchWorker_ = false;
  if (wasBatch) setBatchControlsEnabled(true);
}

void SampleToFmDialog::pollWorker() {
  if (!workerRunning_) return;
  const bool batch = batchWorker_;
  if (batch) drainPendingBatchUpdates();
  const int total = std::max(1, workerTotalCount_.load(std::memory_order_relaxed));
  const int done = std::clamp(workerDoneCount_.load(std::memory_order_relaxed), 0, total);
  progressBar_->setValue(std::clamp(static_cast<int>(1000LL * done / total), 0, 1000));
  {
    std::lock_guard<std::mutex> lock(stageMutex_);
    if (!workerStage_.empty()) {
      progressBar_->setFormat(QString::fromStdString(workerStage_) + QStringLiteral("  %p%"));
    }
  }
  if (!workerDone_.load(std::memory_order_acquire)) return;
  if (worker_.joinable()) worker_.join();
  workerRunning_ = false;
  workerDone_.store(false, std::memory_order_relaxed);
  if (batch) drainPendingBatchUpdates();
  akseq::codec::genesis::SampleToFmResult converted;
  std::vector<akseq::codec::genesis::SampleToFmBatchEntry> batchEntries;
  int batchSkipped = 0;
  {
    std::lock_guard<std::mutex> lock(workerMutex_);
    if (batch) {
      batchEntries = std::move(pendingBatch_);
      batchSkipped = pendingBatchSkipped_;
      pendingBatch_.clear();
      pendingBatchSkipped_ = 0;
    } else {
      converted = std::move(pendingResult_);
    }
  }
  progressBar_->setVisible(false);
  if (workerCancel_.load(std::memory_order_relaxed)) {
    workerCancel_.store(false, std::memory_order_relaxed);
    if (batch) {
      batchWorker_ = false;
      batchResults_ = collectPendingConversions();
      batchSkipped_ = batchSkipped;
      setBatchControlsEnabled(true);
    }
    updateApplyState();
    return;
  }
  if (batch) {
    batchWorker_ = false;
    batchResults_ = collectPendingConversions();
    batchSkipped_ = batchSkipped;
    batchApplied_ = false;
    setBatchControlsEnabled(true);
    if (batchResults_.empty()) {
      recommendationLabel_->setText(locText("smp2fm.auto.none"));
      editorHintLabel_->setText(locText("smp2fm.editor.hint.disabled"));
      updateApplyState();
      return;
    }
    // Reload the selected row from its converted cache so the user can inspect
    // or tweak it immediately without closing the modal.
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size()) &&
        sources_[static_cast<std::size_t>(selectedSource_)].hasConvertedResult) {
      const auto& row = sources_[static_cast<std::size_t>(selectedSource_)];
      result_ = row.convertedResult;
      dacPreview_ = result_.dac;
      psgPreview_ = result_.psg;
      candidates_ = result_.candidates;
      selectedCandidate_ = row.convertedCandidateIndex;
      rebuildCandidateTable();
      if (selectedCandidate_ >= 0 &&
          currentMode() == akseq::codec::genesis::SampleToFmMode::FmRebuild) {
        selectCandidate(selectedCandidate_);
      } else {
        updateCharts();
      }
    }
    const QString doneText = locText(
        "smp2fm.auto.done",
        {{"count", std::to_string(batchResults_.size())}, {"skipped", std::to_string(batchSkipped)}});
    recommendationLabel_->setText(doneText);
    editorHintLabel_->setText(doneText);
    scheduleSongPreviewRefresh();
    updateApplyState();
    if (qEnvironmentVariableIsSet("AKSEQ_SMP2FM_UI_ACCEPT")) {
      stopSongPreview();
      stopPreview();
      batchApplied_ = true;
      applied_ = true;
      accept();
    }
    return;
  }
  if (!converted.ok) {
    recommendationLabel_->setText(locText("smp2fm.fit.error", {{"error", converted.error}}));
    editorHintLabel_->setText(locText("smp2fm.editor.hint.disabled"));
    if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size())) {
      SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
      if (!src.hasConvertedResult) {
        src.status = RowStatus::Failed;
        updateSourceRowVisuals(selectedSource_);
      }
    }
    updateCharts();
    updateApplyState();
    return;
  }
  result_ = converted;
  dacPreview_ = converted.dac;
  analysis_ = converted.analysis;
  candidates_ = converted.candidates;
  selectedCandidate_ = converted.bestCandidate;
  if (selectedSource_ >= 0 && selectedSource_ < static_cast<int>(sources_.size()) &&
      selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
    SourceRow& src = sources_[static_cast<std::size_t>(selectedSource_)];
    const auto& best = candidates_[static_cast<std::size_t>(selectedCandidate_)];
    src.status = RowStatus::Converted;
    src.matchScore = best.score;
    src.hasConvertedResult = true;
    src.convertedResult = result_;
    src.convertedCandidateIndex = selectedCandidate_;
    src.convertedEntry.bankRow = src.bankRow;
    src.convertedEntry.mode = akseq::codec::genesis::SampleToFmMode::FmRebuild;
    src.convertedEntry.fmPatch = best.patch;
    updateSourceRowVisuals(selectedSource_);
    scheduleSongPreviewRefresh();
  }
  rebuildCandidateTable();
  if (selectedCandidate_ >= 0) {
    selectCandidate(selectedCandidate_);
  } else {
    updateCharts();
    updateApplyState();
  }
  const QString doneText = locText("smp2fm.fit.done",
                                   {{"seconds", QString::number(converted.elapsedSeconds, 'f', 2).toStdString()},
                                    {"evals", std::to_string(converted.evaluations)}});
  editorHintLabel_->setText(doneText);
  updateApplyState();
}

void SampleToFmDialog::previewSource() {
  if (sourceData_.pcm.empty()) return;
  stopSongPreview();
  lastPreviewWasSource_ = true;
  const int fitKey = rootKeySpin_ != nullptr ? rootKeySpin_->value()
                                             : (sourceData_.rootKey >= 0 ? sourceData_.rootKey : 60);
  const int rootKey = sourceData_.rootKey >= 0 ? sourceData_.rootKey : fitKey;
  const double srcSec = sourceData_.sampleRate > 0
                            ? static_cast<double>(sourceData_.pcm.size()) / sourceData_.sampleRate
                            : 1.0;
  PreviewRequest request;
  request.kind = PreviewRequest::Kind::Pcm;
  request.pcm = &sourceData_.pcm;
  request.sampleRate = sourceData_.sampleRate;
  request.key = fitKey;
  request.rootKey = rootKey;
  request.fineTuneCents = sourceData_.fineTuneCents;
  request.looped = sourceData_.looped;
  request.loopStart = sourceData_.loopStart;
  request.loopEnd = sourceData_.loopEnd;
  request.adsrFields = sourceData_.adsrFields;
  request.hasAdsr = sourceData_.hasAdsr;
  request.holdSeconds = sourceData_.looped ? 1.6 : std::clamp(srcSec, 0.25, 3.0);
  previewInstrument(request);
}

void SampleToFmDialog::previewResult() {
  stopSongPreview();
  const int fitKey = rootKeySpin_ != nullptr ? rootKeySpin_->value()
                                             : (sourceData_.rootKey >= 0 ? sourceData_.rootKey : 60);
  const auto mode = currentMode();
  if (mode == akseq::codec::genesis::SampleToFmMode::DacCopy) {
    if (!dacPreview_.ok || dacPreview_.pcm.empty()) return;
    lastPreviewWasSource_ = false;
    const double dacSec = dacPreview_.sampleRate > 0
                              ? static_cast<double>(dacPreview_.pcm.size()) / dacPreview_.sampleRate
                              : 1.0;
    PreviewRequest request;
    request.kind = PreviewRequest::Kind::Pcm;
    request.pcm = &dacPreview_.pcm;
    request.sampleRate = dacPreview_.sampleRate;
    request.key = fitKey;
    request.rootKey = dacPreview_.rootKey;
    request.fineTuneCents = sourceData_.fineTuneCents;
    request.looped = dacPreview_.looped;
    request.loopStart = dacPreview_.loopStart;
    request.loopEnd = dacPreview_.loopEnd;
    request.adsrFields = sourceData_.adsrFields;
    request.hasAdsr = sourceData_.hasAdsr;
    request.holdSeconds = dacPreview_.looped ? 1.6 : std::clamp(dacSec, 0.25, 3.0);
    previewInstrument(request);
    return;
  }
  if (mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
      mode == akseq::codec::genesis::SampleToFmMode::PsgNoise) {
    if (!psgPreview_.ok) refreshPsgPreview();
    if (!psgPreview_.ok) return;
    lastPreviewWasSource_ = false;
    PreviewRequest request;
    request.kind = PreviewRequest::Kind::PsgPatch;
    request.sampleRate = 44100;
    request.key = fitKey;
    request.holdSeconds = 1.2;
    request.psgPatch = psgPreview_.patch;
    previewInstrument(request);
    return;
  }
  // A Preview click must hear what the editor currently says, not the last
  // debounced score. Flush a pending operator edit synchronously first.
  if (editDebounce_ != nullptr && editDebounce_->isActive()) {
    editDebounce_->stop();
    evaluateEditedPatchNow();
  }
  if (selectedCandidate_ < 0 || selectedCandidate_ >= static_cast<int>(candidates_.size())) return;
  const auto& candidate = candidates_[static_cast<std::size_t>(selectedCandidate_)];
  lastPreviewWasSource_ = false;
  PreviewRequest request;
  request.kind = PreviewRequest::Kind::FmPatch;
  request.sampleRate = static_cast<unsigned>(candidate.previewRate);
  request.key = fitKey;
  request.holdSeconds = 1.6;
  request.fmPatch = readPatchFromControls();
  previewInstrument(request);
}

void SampleToFmDialog::stopPreview() {
  if (stopPreviewCallback_) stopPreviewCallback_();
  else if (previewPlayback_ != nullptr) previewPlayback_->stopAudition();
}

void SampleToFmDialog::recordPreview(const PreviewRequest& request) {
  ++previewRequests_;
  lastPreviewKind_ = request.kind;
  lastPreviewFrames_ = request.kind == PreviewRequest::Kind::Pcm && request.pcm != nullptr
                           ? request.pcm->size()
                           : 0;
  lastPreviewRate_ = request.sampleRate;
  lastPreviewKey_ = std::clamp(request.key, 0, 127);
  std::uint64_t hash = 1469598103934665603ull;
  if (request.kind == PreviewRequest::Kind::Pcm && request.pcm != nullptr) {
    for (const std::int16_t sample : *request.pcm) {
      const std::uint16_t raw = static_cast<std::uint16_t>(sample);
      hash = (hash ^ (raw & 0xFFu)) * 1099511628211ull;
      hash = (hash ^ ((raw >> 8) & 0xFFu)) * 1099511628211ull;
    }
  } else if (request.kind == PreviewRequest::Kind::PsgPatch) {
    hash = (hash ^ static_cast<std::uint8_t>(request.psgPatch.kind)) * 1099511628211ull;
    hash = (hash ^ request.psgPatch.psgNoiseControl) * 1099511628211ull;
    hash = (hash ^ static_cast<std::uint64_t>(std::lround(request.psgPatch.psgNoiseHz))) * 1099511628211ull;
  } else {
    const auto& patch = request.fmPatch;
    hash = (hash ^ patch.algorithm) * 1099511628211ull;
    hash = (hash ^ patch.feedback) * 1099511628211ull;
    for (const auto& op : patch.operators) {
      hash = (hash ^ op.mul) * 1099511628211ull;
      hash = (hash ^ op.totalLevel) * 1099511628211ull;
      hash = (hash ^ op.attackRate) * 1099511628211ull;
    }
  }
  lastPreviewPcmHash_ = hash;
  lastPreviewFmAlgorithm_ = request.fmPatch.algorithm;
  lastPreviewFmFeedback_ = request.fmPatch.feedback;
  lastPreviewFmOp0Mul_ = request.fmPatch.operators[0].mul;
  PreviewRecord& record = lastPreviewWasSource_ ? sourcePreview_ : resultPreview_;
  ++record.calls;
  record.frames = lastPreviewFrames_;
  record.rate = lastPreviewRate_;
  record.key = lastPreviewKey_;
  record.hash = lastPreviewPcmHash_;
  record.fmAlgorithm = lastPreviewFmAlgorithm_;
  record.fmFeedback = lastPreviewFmFeedback_;
  record.fmOp0Mul = lastPreviewFmOp0Mul_;
}

void SampleToFmDialog::previewInstrument(const PreviewRequest& request) {
  if (request.kind == PreviewRequest::Kind::Pcm &&
      (request.pcm == nullptr || request.pcm->empty() || request.sampleRate == 0)) {
    return;
  }
  PreviewRequest normalized = request;
  normalized.key = std::clamp(request.key, 0, 127);
  recordPreview(normalized);
  if (previewCallback_) {
    previewCallback_(normalized);
    return;
  }
  if (previewPlayback_ == nullptr) previewPlayback_ = std::make_unique<Playback>();
  akseq::codec::genesis::SampleToFmAuditionRequest audition;
  if (normalized.kind == PreviewRequest::Kind::FmPatch) {
    audition.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::FmPatch;
  } else if (normalized.kind == PreviewRequest::Kind::PsgPatch) {
    audition.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::PsgPatch;
  } else {
    audition.kind = akseq::codec::genesis::SampleToFmAuditionRequest::Kind::Pcm;
  }
  if (normalized.pcm != nullptr) audition.pcm = *normalized.pcm;
  audition.sampleRate = normalized.sampleRate;
  audition.key = normalized.key;
  audition.rootKey = normalized.rootKey;
  audition.fineTuneCents = normalized.fineTuneCents;
  audition.looped = normalized.looped;
  audition.loopStart = normalized.loopStart;
  audition.loopEnd = normalized.loopEnd;
  audition.adsrFields = normalized.adsrFields;
  audition.hasAdsr = normalized.hasAdsr;
  audition.fmPatch = normalized.fmPatch;
  audition.psgPatch = normalized.psgPatch;
  auto bank = std::make_shared<akseq::play::AkaoBank>(
      akseq::codec::genesis::makeSampleToFmAuditionBank(audition));
  previewPlayback_->playAuditionGenesisTimed(bank, normalized.key, normalized.holdSeconds, 0.55);
}

void SampleToFmDialog::applyAndAccept() {
  if (workerRunning_) return;
  if (editDebounce_ != nullptr && editDebounce_->isActive()) {
    editDebounce_->stop();
    evaluateEditedPatchNow();
  }
  auto pendingEntries = collectPendingConversions();
  if (pendingEntries.size() >= 2) {
    stopSongPreview();
    stopPreview();
    batchResults_ = std::move(pendingEntries);
    batchApplied_ = true;
    applied_ = true;
    accept();
    return;
  }
  if (sourceData_.pcm.empty()) {
    if (pendingEntries.size() == 1) {
      stopSongPreview();
      stopPreview();
      batchResults_ = std::move(pendingEntries);
      batchApplied_ = true;
      applied_ = true;
      accept();
    }
    return;
  }
  const auto mode = currentMode();
  if (mode == akseq::codec::genesis::SampleToFmMode::DacCopy) {
    if (!dacPreview_.ok) refreshDacPreview();
    if (!result_.ok || !result_.dac.ok) return;
  } else if (mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
             mode == akseq::codec::genesis::SampleToFmMode::PsgNoise) {
    if (!psgPreview_.ok) refreshPsgPreview();
    if (!result_.ok || !result_.psg.ok) return;
  } else {
    if (selectedCandidate_ < 0 || selectedCandidate_ >= static_cast<int>(candidates_.size()) ||
        candidates_.empty()) {
      return;
    }
    const auto opts = collectOptions();
    result_.ok = true;
    result_.source = sourceData_;
    result_.options = opts;
    result_.analysis = analysis_;
    result_.candidates = candidates_;
    result_.bestCandidate = selectedCandidate_;
    if (!dacPreview_.ok) dacPreview_ = akseq::codec::genesis::convertSampleToYmDac(sourceData_, opts);
    result_.dac = dacPreview_;
  }
  stopSongPreview();
  stopPreview();
  applied_ = true;
  accept();
}

QString SampleToFmDialog::previewSummary() const {
  const auto recordLine = [](const char* name, const PreviewRecord& row) {
    return QStringLiteral("%1 calls=%2 frames=%3 rate=%4 key=%5 hash=%6 fmAlg=%7 fmFeedback=%8 fmOp0Mul=%9")
        .arg(QString::fromLatin1(name))
        .arg(row.calls)
        .arg(static_cast<qulonglong>(row.frames))
        .arg(row.rate)
        .arg(row.key)
        .arg(QStringLiteral("%1").arg(row.hash, 16, 16, QLatin1Char('0')))
        .arg(row.fmAlgorithm)
        .arg(row.fmFeedback)
        .arg(row.fmOp0Mul);
  };
  return QStringLiteral("previewCalls=%1 lastKind=%2 lastFrames=%3 lastRate=%4 lastKey=%5 "
                        "lastHash=%6 lastFmAlg=%7 lastFmFeedback=%8 lastFmOp0Mul=%9\n%10\n%11")
      .arg(previewRequests_)
      .arg(lastPreviewKind_ == PreviewRequest::Kind::FmPatch
               ? QStringLiteral("fm")
               : (lastPreviewKind_ == PreviewRequest::Kind::PsgPatch ? QStringLiteral("psg")
                                                                     : QStringLiteral("pcm")))
      .arg(lastPreviewFrames_)
      .arg(lastPreviewRate_)
      .arg(lastPreviewKey_)
      .arg(QStringLiteral("%1").arg(lastPreviewPcmHash_, 16, 16, QLatin1Char('0')))
      .arg(lastPreviewFmAlgorithm_)
      .arg(lastPreviewFmFeedback_)
      .arg(lastPreviewFmOp0Mul_)
      .arg(recordLine("sourcePreview", sourcePreview_))
      .arg(recordLine("resultPreview", resultPreview_));
}

QString SampleToFmDialog::summary() const {
  const auto mode = currentMode();
  const bool fm = mode == akseq::codec::genesis::SampleToFmMode::FmRebuild;
  const char* modeName =
      mode == akseq::codec::genesis::SampleToFmMode::DacCopy ? "dac"
      : mode == akseq::codec::genesis::SampleToFmMode::PsgTone ? "psg_tone"
      : mode == akseq::codec::genesis::SampleToFmMode::PsgNoise ? "psg_noise"
                                                                : "fm";
  QString s = QStringLiteral("source=%1 mode=%2 candidates=%3")
                  .arg(selectedBankRow_ + 1)
                  .arg(QString::fromLatin1(modeName))
                  .arg(candidates_.size());
  if (fm && selectedCandidate_ >= 0 && selectedCandidate_ < static_cast<int>(candidates_.size())) {
    const auto& c = candidates_[static_cast<std::size_t>(selectedCandidate_)];
    s += QStringLiteral(" alg=%1 score=%2").arg(c.algorithm).arg(c.score, 0, 'f', 3);
  } else if (mode == akseq::codec::genesis::SampleToFmMode::DacCopy) {
    s += QStringLiteral(" dacFrames=%1 rate=%2").arg(dacPreview_.pcm.size()).arg(dacPreview_.sampleRate);
  } else {
    s += QStringLiteral(" psgScore=%1").arg(psgPreview_.score, 0, 'f', 3);
  }
  int dacRows = 0;
  for (const SourceRow& row : sources_) {
    if (row.dac) ++dacRows;
  }
  int trackFm = 0;
  int trackPsg = 0;
  int trackAuto = 0;
  for (const TrackRouteRow& row : trackRoutes_) {
    const int choice = row.combo != nullptr ? row.combo->currentData().toInt() : 0;
    if (choice == 1) ++trackFm;
    else if (choice == 2 || choice == 3) ++trackPsg;
    else ++trackAuto;
  }
  s += QStringLiteral(" totalSources=%1 visibleSources=%2 search=\"%3\" dacRows=%4"
                      " tracks=%5 trackAuto=%6 trackFm=%7 trackPsg=%8")
           .arg(sources_.size())
           .arg(visibleSourceCount())
           .arg(sourceSearch_ != nullptr ? sourceSearch_->text() : QString())
           .arg(dacRows)
           .arg(trackRoutes_.size())
           .arg(trackAuto)
           .arg(trackFm)
           .arg(trackPsg);
  return s;
}

bool SampleToFmDialog::fitNowForCheck() {
  if (sourceData_.pcm.empty()) return false;
  if (currentMode() != akseq::codec::genesis::SampleToFmMode::FmRebuild) {
    setCurrentMode(akseq::codec::genesis::SampleToFmMode::FmRebuild);
  }
  if (!workerRunning_ && candidates_.empty()) startFit();
  while (workerRunning_) {
    pollWorker();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  pollWorker();
  return !candidates_.empty();
}

bool SampleToFmDialog::previewResultForCheck() {
  const auto mode = currentMode();
  if (mode == akseq::codec::genesis::SampleToFmMode::FmRebuild) {
    if (selectedCandidate_ < 0 || selectedCandidate_ >= static_cast<int>(candidates_.size())) return false;
    previewResult();
    return !candidates_[static_cast<std::size_t>(selectedCandidate_)].renderedPcm.empty();
  }
  if (mode == akseq::codec::genesis::SampleToFmMode::PsgTone ||
      mode == akseq::codec::genesis::SampleToFmMode::PsgNoise) {
    previewResult();
    return psgPreview_.ok && !psgPreview_.renderedPcm.empty();
  }
  previewResult();
  return dacPreview_.ok && !dacPreview_.pcm.empty();
}

void SampleToFmDialog::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton && event->position().y() < 46.0) {
    dragging_ = true;
    dragOffset_ = event->globalPosition().toPoint() - frameGeometry().topLeft();
    event->accept();
    return;
  }
  QDialog::mousePressEvent(event);
}

void SampleToFmDialog::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_) {
    move(event->globalPosition().toPoint() - dragOffset_);
    event->accept();
    return;
  }
  QDialog::mouseMoveEvent(event);
}

void SampleToFmDialog::mouseReleaseEvent(QMouseEvent* event) {
  dragging_ = false;
  QDialog::mouseReleaseEvent(event);
}

void SampleToFmDialog::done(int r) {
  if (editDebounce_ != nullptr) editDebounce_->stop();
  if (songPreviewRefreshTimer_ != nullptr) songPreviewRefreshTimer_->stop();
  stopSongPreview();
  stopPreview();
  cancelAndJoinWorker();
  QDialog::done(r);
}

void SampleToFmDialog::closeEvent(QCloseEvent* event) {
  if (editDebounce_ != nullptr) editDebounce_->stop();
  if (songPreviewRefreshTimer_ != nullptr) songPreviewRefreshTimer_->stop();
  stopSongPreview();
  stopPreview();
  cancelAndJoinWorker();
  QDialog::closeEvent(event);
}

}  // namespace akseq::ui
