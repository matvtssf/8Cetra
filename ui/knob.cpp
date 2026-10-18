#include "knob.h"

#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace akseq::ui {
namespace {

// The sweep of a knob, in the usual DAW sense: 270 degrees, opening downward so the label above it and
// the value inside it are not crossed by the pointer at either end of the range.
constexpr double kSweepDegrees = 270.0;
constexpr double kStartDegrees = 225.0;
constexpr double kPi = 3.14159265358979323846;

}  // namespace

void paintKnobFace(QPainter& p, const QRectF& rect, const Theme& theme, double fraction,
                   const QColor& valueColour, qreal penWidth, bool showBody) {
  fraction = std::clamp(fraction, 0.0, 1.0);

  // The unfilled track, then the value arc over it: the arc is how a knob is read at a glance, and the
  // pointer is how it is read exactly. The track is drawn a little stronger than a grid line so it still
  // reads when the raised body is off.
  p.setPen(QPen(theme.borderStrong, penWidth * 0.7, Qt::SolidLine, Qt::FlatCap));
  p.drawArc(rect, static_cast<int>(kStartDegrees * 16), static_cast<int>(-kSweepDegrees * 16));
  if (fraction > 0.0) {
    p.setPen(QPen(valueColour, penWidth, Qt::SolidLine, Qt::FlatCap));
    p.drawArc(rect, static_cast<int>(kStartDegrees * 16),
              static_cast<int>(-kSweepDegrees * fraction * 16));
  }

  // The body: a raised disc, so the control reads as something to grab rather than as a hole. The inset
  // scales with the knob so a 12px track-list knob keeps a visible rim, not a filled circle.
  const qreal inset = std::clamp(rect.width() * 0.15, 2.0, 5.0);
  const QRectF body = rect.adjusted(inset, inset, -inset, -inset);
  if (showBody) {
    p.setPen(QPen(theme.borderStrong, 1));
    p.setBrush(theme.panelAltBg);
    p.drawEllipse(body);
  }

  // The pointer, at the same angle the arc ended at. It occupies the OUTER PART of the body only, so a
  // value printed in the centre stays clear of it at every angle — drawn from the centre outward, the
  // number and the pointer crossed each other at the ends of the range. The inner end sits at 0.6 of the
  // radius rather than 0.45: a three-digit value on the key-map strips is wide enough to touch a pointer
  // that reaches further in (measured on a screenshot, 2026-10-18).
  const double radians = (kStartDegrees - kSweepDegrees * fraction) * kPi / 180.0;
  const QPointF centre = body.center();
  const double radius = body.width() / 2.0 - 1.0;
  p.setPen(QPen(theme.textPrimary, penWidth > 2 ? 2 : 1));
  p.drawLine(QPointF(centre.x() + radius * 0.60 * std::cos(radians),
                     centre.y() - radius * 0.60 * std::sin(radians)),
             QPointF(centre.x() + radius * std::cos(radians),
                     centre.y() - radius * std::sin(radians)));
}

Knob::Knob(const Theme& theme, int maximum, Changed changed, QWidget* parent, int diameter)
    : QWidget(parent), theme_(theme), max_(std::max(1, maximum)), changed_(std::move(changed)) {
  // Small by default on purpose: eight of them plus their labels share the envelope pane with a graph, and
  // a knob's job is to be turned, not to be admired. The instrument tab's strips ask for a larger one.
  setFixedSize(diameter, diameter);
  // A vertical drag is the gesture, so the pointer says so: a knob that looks clickable is a knob nobody
  // tries to drag.
  setCursor(Qt::SizeVerCursor);
  setFocusPolicy(Qt::StrongFocus);
}

void Knob::setValue(int value) {
  const int clamped = std::clamp(value, 0, max_);
  if (clamped == value_) return;
  value_ = clamped;
  update();
}

void Knob::setTheme(const Theme& theme) {
  theme_ = theme;
  update();
}

void Knob::setValueFormatter(Formatter formatter) {
  formatter_ = std::move(formatter);
  update();
}

void Knob::setBodyVisible(bool visible) {
  bodyVisible_ = visible;
  update();
}

void Knob::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  const QRectF outer = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
  const double fraction = static_cast<double>(value_) / static_cast<double>(max_);
  paintKnobFace(p, outer, theme_, fraction, theme_.accentHover, 3, bodyVisible_);

  // THE VALUE, INSIDE THE KNOB. Eight numbers that a reader has to compare; a knob without its value on
  // it is a knob you have to drag to find out about.
  const QRectF body = outer.adjusted(5.0, 5.0, -5.0, -5.0);
  const QPointF centre = body.center();
  p.setPen(theme_.textPrimary);
  // THE VALUE'S SIZE FOLLOWS THE CONTROL'S: a 34px knob keeps the envelope pane's -3pt readout, a 40px
  // strip knob has room for -1pt, which is the difference between a number that can be read and a smudge.
  // The bigger knob centres its number because the value is three digits there and the pointer's inner end
  // reaches into the lower half at the extremes of the sweep; the small knob keeps its long-standing
  // below-centre position so the envelope pane's look does not move.
  const QString displayed = formatter_ ? formatter_(value_) : QString::number(value_);
  if (width() >= 38) {
    p.setFont(theme_.uiFont(-2, true));
    p.drawText(body, Qt::AlignCenter, displayed);
  } else {
    p.setFont(theme_.uiFont(-3, true));
    p.drawText(QRectF(body.left(), centre.y() + 2.0, body.width(), 10.0),
               Qt::AlignHCenter | Qt::AlignTop, displayed);
  }
}

void Knob::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mousePressEvent(event);
    return;
  }
  dragFromY_ = event->position().toPoint().y();
  dragFromValue_ = value_;
  dragging_ = true;
  event->accept();
}

void Knob::mouseMoveEvent(QMouseEvent* event) {
  if (!dragging_) {
    QWidget::mouseMoveEvent(event);
    return;
  }
  // DRAG UP TO TURN UP, at a rate that makes the WHOLE RANGE reachable in about a hundred pixels whatever
  // the field's width is: a 7-bit rate and a 1-bit mode cannot share one pixels-per-unit constant, and a
  // mode that toggled on a 1px twitch would be unusable.
  const int pixelsPerUnit = std::max(1, 100 / max_);
  const int dy = dragFromY_ - event->position().toPoint().y();
  applyUserValue(dragFromValue_ + dy / pixelsPerUnit);
  event->accept();
}

void Knob::mouseReleaseEvent(QMouseEvent* event) {
  dragging_ = false;
  QWidget::mouseReleaseEvent(event);
}

void Knob::wheelEvent(QWheelEvent* event) {
  const int notches = event->angleDelta().y() / 120;
  if (notches == 0) {
    QWidget::wheelEvent(event);
    return;
  }
  // Accepted, so the wheel turns the knob instead of scrolling the pane it lives in.
  applyUserValue(value_ + (notches > 0 ? 1 : -1));
  event->accept();
}

void Knob::mouseDoubleClickEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) {
    QWidget::mouseDoubleClickEvent(event);
    return;
  }
  beginTyping();
  event->accept();
}

void Knob::applyUserValue(int value) {
  const int clamped = std::clamp(value, 0, max_);
  if (clamped == value_) return;
  value_ = clamped;
  update();
  if (changed_) changed_(value_);
}

void Knob::beginTyping() {
  // "or click it and type a number" — the other half of `instrument.knob.hint`. A field over the knob
  // rather than a dialog: a modal for one integer costs the user a window, and the value belongs where
  // the knob is.
  if (editor_ == nullptr) {
    editor_ = new QLineEdit(this);
    editor_->setObjectName(QStringLiteral("envelopeKnobEditor"));
    editor_->setAlignment(Qt::AlignCenter);
    editor_->setFont(theme_.uiFont(-2));
    connect(editor_, &QLineEdit::editingFinished, editor_, [this]() { commitTyping(); });
  }
  editor_->setGeometry(rect().adjusted(1, 1, -1, -1));
  editor_->setText(QString::number(value_));
  editor_->show();
  editor_->selectAll();
  editor_->setFocus();
}

void Knob::commitTyping() {
  // Guarded: hiding the editor takes the focus away from it, which emits `editingFinished` again — a
  // re-entrancy that would apply the value twice and, worse, read a text the user never typed.
  if (committing_ || editor_ == nullptr || !editor_->isVisible()) return;
  committing_ = true;
  bool ok = false;
  const int typed = editor_->text().toInt(&ok);
  editor_->hide();
  if (ok) applyUserValue(typed);
  committing_ = false;
  setFocus();
}

}  // namespace akseq::ui
