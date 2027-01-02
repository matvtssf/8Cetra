#include "knob.h"

#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>
#include <utility>

namespace akseq::ui {
namespace {

// The sweep of a knob, in the usual DAW sense: 270 degrees, opening downward so the label above it and
// the value inside it are not crossed by the value arc at either end of the range.
constexpr double kSweepDegrees = 270.0;
constexpr double kStartDegrees = 225.0;

}  // namespace

void paintKnobFace(QPainter& p, const QRectF& rect, const Theme& theme, double fraction,
                   const QColor& valueColour, qreal penWidth) {
  fraction = std::clamp(fraction, 0.0, 1.0);

  // THE TRACK, THEN THE VALUE ARC. That is the whole control now (see knob.h for the user's words): the
  // raised disc is gone and so is the pointer, so nothing is filled and the surface behind the knob shows
  // through. The track is drawn a little stronger than a grid line so the sweep is still readable; the
  // value arc carries the caller's indicator colour, which is the one colour the user asked to keep.
  p.setPen(QPen(theme.borderStrong, penWidth * 0.7, Qt::SolidLine, Qt::FlatCap));
  p.drawArc(rect, static_cast<int>(kStartDegrees * 16), static_cast<int>(-kSweepDegrees * 16));
  if (fraction > 0.0) {
    p.setPen(QPen(valueColour, penWidth, Qt::SolidLine, Qt::FlatCap));
    p.drawArc(rect, static_cast<int>(kStartDegrees * 16),
              static_cast<int>(-kSweepDegrees * fraction * 16));
  }
}

Knob::Knob(const Theme& theme, int maximum, Changed changed, QWidget* parent, int diameter)
    : QWidget(parent), theme_(theme), max_(std::max(1, maximum)), changed_(std::move(changed)) {
  // Small by default on purpose: eight of them plus their labels share the envelope pane with a graph, and
  // a knob's job is to be turned, not to be admired. The instrument tab's strips ask for a larger one.
  setFixedSize(diameter, diameter);
  setObjectName(QStringLiteral("knob"));
  setAttribute(Qt::WA_StyledBackground, false);
  // A vertical drag is the gesture, so the pointer says so: a knob that looks clickable is a knob nobody
  // tries to drag.
  setCursor(Qt::SizeVerCursor);
  setFocusPolicy(Qt::StrongFocus);
}

void Knob::setRange(int minimum, int maximum) {
  min_ = minimum;
  max_ = std::max(minimum + 1, maximum);
  const int clamped = std::clamp(value_, min_, max_);
  if (clamped != value_) value_ = clamped;
  update();
}

void Knob::setValue(int value) {
  const int clamped = std::clamp(value, min_, max_);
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

void Knob::setCenteredValue(bool centered) {
  if (centeredValue_ == centered) return;
  centeredValue_ = centered;
  update();
}

void Knob::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  const QRectF outer = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
  const double span = static_cast<double>(std::max(1, max_ - min_));
  const double fraction = static_cast<double>(value_ - min_) / span;
  const qreal penWidth = width() <= 30 ? 2.4 : 3.0;
  paintKnobFace(p, outer, theme_, fraction, theme_.accentHover, penWidth);

  // THE VALUE, INSIDE THE KNOB. Eight numbers that a reader has to compare; a knob without its value on
  // it is a knob you have to drag to find out about.
  const qreal inset = width() <= 30 ? 3.5 : 5.0;
  const QRectF body = outer.adjusted(inset, inset, -inset, -inset);
  const QPointF centre = body.center();
  p.setPen(theme_.textPrimary);
  // THE VALUE'S SIZE FOLLOWS THE CONTROL'S: a 34px knob keeps the envelope pane's -3pt readout, a 40px
  // strip knob has room for -2pt centred inside the arc. Compact knobs that opt into `centeredValue_`
  // match the Instrument Editor's centred-inside-the-ring layout at a smaller diameter.
  const QString displayed = formatter_ ? formatter_(value_) : QString::number(value_);
  if (centeredValue_ || width() >= 38) {
    p.setFont(theme_.uiFont(width() >= 38 ? -2 : -3, true));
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
  const int pixelsPerUnit = std::max(1, 100 / std::max(1, max_ - min_));
  const int dy = dragFromY_ - event->position().toPoint().y();
  applyUserValue(dragFromValue_ + dy / pixelsPerUnit);
  event->accept();
}

void Knob::mouseReleaseEvent(QMouseEvent* event) {
  dragging_ = false;
  QWidget::mouseReleaseEvent(event);
}

void Knob::wheelEvent(QWheelEvent* event) {
  // TRACKPADS AND FREE-SCROLL WHEELS send deltas smaller than one notch's 120 units, and integer
  // division turned every one of them into 0 — the knob never moved and the pane underneath
  // scrolled instead. The fractional part is kept between events (capped like
  // `zoomFactorForWheelDelta` caps a zoom delta), so small deltas still produce one step between
  // them while a normal notched wheel behaves exactly as before.
  wheelAccum_ = std::clamp(wheelAccum_ + event->angleDelta().y() / 120.0, -3.0, 3.0);
  const int notches = static_cast<int>(wheelAccum_);
  wheelAccum_ -= notches;
  if (notches == 0) {
    event->accept();
    return;
  }
  // Accepted, so the wheel turns the knob instead of scrolling the pane it lives in.
  applyUserValue(value_ + notches);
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
  const int clamped = std::clamp(value, min_, max_);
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
