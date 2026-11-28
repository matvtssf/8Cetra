// InstrumentEnvelopeCurve — the tracker instrument envelope's drawing and gestures (docs/221).

#include "instrument_envelope_curve.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace akseq::ui {
namespace {

constexpr int kPlotPad = 8;
constexpr int kPreferredHeight = 170;
constexpr int kNodeRadius = 3;
constexpr int kHitRadius = 7;

}  // namespace

InstrumentEnvelopeCurve::InstrumentEnvelopeCurve(const Theme& theme, QWidget* parent)
    : QWidget(parent), theme_(theme) {
  setMinimumHeight(140);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  setMouseTracking(false);
}

void InstrumentEnvelopeCurve::setTheme(const Theme& theme) {
  theme_ = theme;
  update();
}

void InstrumentEnvelopeCurve::setEnvelope(const akseq::config::TrackerEnvelope* envelope,
                                          akseq::config::TrackerEnvelopeKind kind) {
  kind_ = kind;
  envelope_ = envelope != nullptr ? *envelope : akseq::config::TrackerEnvelope{};
  dragIndex_ = -1;
  update();
}

void InstrumentEnvelopeCurve::clear() {
  envelope_ = akseq::config::TrackerEnvelope{};
  dragIndex_ = -1;
  update();
}

QString InstrumentEnvelopeCurve::summary() const {
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(kind_);
  return QStringLiteral("kind=%1 points=%2 on=%3 loop=%4 sustain=%5 cutoffMode=%6 range %7..%8 lastTick=%9")
      .arg(static_cast<int>(kind_))
      .arg(pointCount())
      .arg(envelope_.enabled ? 1 : 0)
      .arg(envelope_.loop ? 1 : 0)
      .arg(envelope_.sustain ? 1 : 0)
      .arg(envelope_.cutoffMode ? 1 : 0)
      .arg(range.minimum)
      .arg(range.maximum)
      .arg(lastTick());
}

QRect InstrumentEnvelopeCurve::plotRect() const {
  return QRect(kPlotPad, kPlotPad, std::max(1, width() - 2 * kPlotPad),
               std::max(1, height() - 2 * kPlotPad));
}

int InstrumentEnvelopeCurve::lastTick() const {
  int last = 0;
  for (const akseq::config::TrackerEnvelopePoint& point : envelope_.points) {
    last = std::max(last, point.tick);
  }
  // A constant envelope (one node, or all nodes at tick 0) still needs a readable x span.
  return std::max(last, 32);
}

int InstrumentEnvelopeCurve::valueForY(int y) const {
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(kind_);
  const QRect plot = plotRect();
  const double f = std::clamp(static_cast<double>(plot.bottom() - y) / std::max(1, plot.height()), 0.0, 1.0);
  const double value = range.minimum + f * (range.maximum - range.minimum);
  return std::clamp(static_cast<int>(std::lround(value)), range.minimum, range.maximum);
}

int InstrumentEnvelopeCurve::tickForX(int x) const {
  const QRect plot = plotRect();
  const double f = std::clamp(static_cast<double>(x - plot.left()) / std::max(1, plot.width()), 0.0, 1.0);
  return std::clamp(static_cast<int>(std::lround(f * lastTick())), 0, lastTick());
}

int InstrumentEnvelopeCurve::xForTick(int tick) const {
  const QRect plot = plotRect();
  const double f = static_cast<double>(std::clamp(tick, 0, lastTick())) / std::max(1, lastTick());
  return plot.left() + static_cast<int>(std::lround(f * plot.width()));
}

int InstrumentEnvelopeCurve::yForValue(int value) const {
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(kind_);
  const QRect plot = plotRect();
  const double span = std::max(1, range.maximum - range.minimum);
  const double f = static_cast<double>(std::clamp(value, range.minimum, range.maximum) - range.minimum) / span;
  return plot.bottom() - static_cast<int>(std::lround(f * plot.height()));
}

int InstrumentEnvelopeCurve::nodeAt(const QPoint& pos, int radius) const {
  int best = -1;
  int bestDistance = radius + 1;
  for (std::size_t i = 0; i < envelope_.points.size(); ++i) {
    const akseq::config::TrackerEnvelopePoint& point = envelope_.points[i];
    const QPoint pixel(xForTick(point.tick), yForValue(point.value));
    const int distance = std::max(std::abs(pixel.x() - pos.x()), std::abs(pixel.y() - pos.y()));
    if (distance <= radius && distance < bestDistance) {
      best = static_cast<int>(i);
      bestDistance = distance;
    }
  }
  return best;
}

void InstrumentEnvelopeCurve::clampNode(int* tick, int* value) const {
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(kind_);
  *tick = std::clamp(*tick, 0, 9999);
  *value = std::clamp(*value, range.minimum, range.maximum);
}

void InstrumentEnvelopeCurve::paintEvent(QPaintEvent* event) {
  (void)event;
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const QRect plot = plotRect();
  p.fillRect(rect(), theme_.panelAltBg);
  p.setPen(QPen(theme_.border, 1.0));
  p.setBrush(Qt::NoBrush);
  p.drawRect(rect().adjusted(0, 0, -1, -1));

  // THE GRID: ticks on a readable step, values at quarters of the range. The centre line is stronger for
  // the bipolar envelopes (panning and pitch), where 0 is "no offset" rather than "empty".
  const akseq::config::TrackerEnvelopeRange range = akseq::config::trackerEnvelopeRange(kind_);
  p.setPen(QPen(theme_.gridLine, 1.0, Qt::DotLine));
  const int tickStep = std::max(1, lastTick() / 8);
  for (int tick = tickStep; tick < lastTick(); tick += tickStep) {
    p.drawLine(xForTick(tick), plot.top(), xForTick(tick), plot.bottom());
  }
  for (int q = 1; q < 4; ++q) {
    const int value = range.minimum + (range.maximum - range.minimum) * q / 4;
    p.drawLine(plot.left(), yForValue(value), plot.right(), yForValue(value));
  }
  p.setPen(QPen(theme_.gridLineStrong, 1.0));
  p.drawLine(plot.left(), plot.bottom(), plot.right(), plot.bottom());
  if (range.minimum < 0 && range.maximum > 0) {
    p.setPen(QPen(theme_.gridLineStrong, 1.0, Qt::DashLine));
    p.drawLine(plot.left(), yForValue(0), plot.right(), yForValue(0));
  }

  // THE LOOP AND SUSTAIN BANDS: translucent, behind the curve, so the range each one repeats is visible.
  const auto bandRect = [&](int begin, int end, const QColor& colour) {
    const int left = xForTick(envelope_.points.empty() ? 0 : begin);
    const int right = xForTick(envelope_.points.empty() ? 0 : end);
    p.fillRect(QRect(std::min(left, right), plot.top(), std::max(1, std::abs(right - left)),
                     plot.height()),
               colour);
  };
  if (!envelope_.points.empty()) {
    const auto nodeTick = [this](int index) {
      const std::size_t clamped = std::min<std::size_t>(
          static_cast<std::size_t>(std::max(index, 0)), envelope_.points.size() - 1);
      return envelope_.points[clamped].tick;
    };
    if (envelope_.loop) {
      QColor colour = theme_.accent;
      colour.setAlpha(28);
      bandRect(nodeTick(envelope_.loopBegin), nodeTick(envelope_.loopEnd), colour);
    }
    if (envelope_.sustain) {
      QColor colour = theme_.warning;
      colour.setAlpha(24);
      bandRect(nodeTick(envelope_.sustainBegin), nodeTick(envelope_.sustainEnd), colour);
    }
  }

  if (envelope_.points.empty()) {
    p.setPen(QPen(theme_.textDim, 1.0));
    p.drawText(plot, Qt::AlignCenter, tr("No nodes"));
    return;
  }

  // THE CURVE: one straight segment between nodes, exactly what IT interpolates. A disabled envelope is
  // drawn dimmer rather than hidden - the nodes are still the instrument's data and the user must be able
  // to switch it back on.
  QPolygonF polygon;
  for (const akseq::config::TrackerEnvelopePoint& point : envelope_.points) {
    polygon << QPointF(xForTick(point.tick), yForValue(point.value));
  }
  QColor curveColour = envelope_.enabled ? theme_.accentHover : theme_.textDim;
  p.setPen(QPen(curveColour, 1.6));
  p.setBrush(Qt::NoBrush);
  p.drawPolyline(polygon);

  for (std::size_t i = 0; i < envelope_.points.size(); ++i) {
    const akseq::config::TrackerEnvelopePoint& point = envelope_.points[i];
    const QPoint pixel(xForTick(point.tick), yForValue(point.value));
    const bool active = static_cast<int>(i) == dragIndex_;
    p.setPen(QPen(theme_.panelAltBg, 1.0));
    p.setBrush(active ? theme_.accentHover : theme_.accent);
    p.drawEllipse(pixel, active ? kNodeRadius + 2 : kNodeRadius, active ? kNodeRadius + 2 : kNodeRadius);
  }
}

void InstrumentEnvelopeCurve::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::RightButton) {
    const int node = nodeAt(event->pos(), kHitRadius);
    if (node >= 0) emit pointRemoved(node);
    return;
  }
  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }
  if (envelope_.points.empty()) {
    int tick = tickForX(event->pos().x());
    int value = valueForY(event->pos().y());
    clampNode(&tick, &value);
    emit pointAdded(tick, value);
    return;
  }
  const int node = nodeAt(event->pos(), kHitRadius);
  if (node >= 0) {
    dragIndex_ = node;
    dragPos_ = event->pos();
    update();
    return;
  }
  int tick = tickForX(event->pos().x());
  int value = valueForY(event->pos().y());
  clampNode(&tick, &value);
  emit pointAdded(tick, value);
}

void InstrumentEnvelopeCurve::mouseMoveEvent(QMouseEvent* event) {
  if (dragIndex_ < 0 || dragIndex_ >= static_cast<int>(envelope_.points.size())) {
    QWidget::mouseMoveEvent(event);
    return;
  }
  int tick = tickForX(event->pos().x());
  int value = valueForY(event->pos().y());
  clampNode(&tick, &value);
  envelope_.points[static_cast<std::size_t>(dragIndex_)] = {tick, value};
  dragPos_ = event->pos();
  update();
}

void InstrumentEnvelopeCurve::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton || dragIndex_ < 0 ||
      dragIndex_ >= static_cast<int>(envelope_.points.size())) {
    QWidget::mouseReleaseEvent(event);
    return;
  }
  const akseq::config::TrackerEnvelopePoint point =
      envelope_.points[static_cast<std::size_t>(dragIndex_)];
  const int index = dragIndex_;
  dragIndex_ = -1;
  update();
  // ONE GESTURE, ONE EDIT: the panel applies the final position on release, so a drag is a single undo step.
  emit pointMoved(index, point.tick, point.value);
}

}  // namespace akseq::ui
