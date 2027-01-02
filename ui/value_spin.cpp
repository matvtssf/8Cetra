#include "value_spin.h"

#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QWheelEvent>

#include <algorithm>
#include <limits>

namespace akseq::ui {

namespace {
// THE CATALOG'S EM DASH, as a widget-internal glyph. It is the same character the pane has always used for
// "no value" (a QSpinBox `specialValueText`); it is punctuation, not a translatable word.
QString emptyText() { return QString::fromUtf8("\xE2\x80\x94"); }
}  // namespace

ValueSpin::ValueSpin(const Theme& theme, QWidget* parent) : QLineEdit(parent), theme_(theme) {
  setObjectName(QStringLiteral("valueSpin"));
  setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  // THE PAINTED BUTTONS' ROOM, so the digits never sit under them. `textMargins` is part of the line edit's
  // own layout; the stylesheet's padding is not, which is why this is not done in QSS.
  setTextMargins(2, 0, kButtonWidth + 3, 0);
  setMouseTracking(true);
  setToolTip(toolTip());
}

void ValueSpin::configure(int minimum, int maximum, int value, int emptyValue) {
  minimum_ = minimum;
  maximum_ = maximum;
  emptyValue_ = emptyValue;
  setValue(value);
}

void ValueSpin::setTheme(const Theme& theme) {
  theme_ = theme;
  update();
}

void ValueSpin::setChanged(Changed changed) { changed_ = std::move(changed); }

void ValueSpin::setValue(int value) {
  const bool hasEmpty = emptyValue_ != std::numeric_limits<int>::min();
  const int low = hasEmpty ? std::min(minimum_, emptyValue_) : minimum_;
  const int high = hasEmpty ? std::max(maximum_, emptyValue_) : maximum_;
  value_ = std::clamp(value, low, high);
  refreshText();
}

QSize ValueSpin::sizeHint() const {
  QSize hint = QLineEdit::sizeHint();
  hint.setWidth(std::max(hint.width(), 58));
  return hint;
}

void ValueSpin::refreshText() {
  if (refreshing_) return;
  refreshing_ = true;
  const bool hasEmpty = emptyValue_ != std::numeric_limits<int>::min();
  setText(hasEmpty && value_ == emptyValue_ ? emptyText() : QString::number(value_));
  refreshing_ = false;
}

void ValueSpin::paintEvent(QPaintEvent* event) {
  QLineEdit::paintEvent(event);
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const QRect up(rect().right() - kButtonWidth, rect().top() + 1, kButtonWidth,
                 rect().height() / 2 - 1);
  const QRect down(rect().right() - kButtonWidth, rect().top() + rect().height() / 2, kButtonWidth,
                   rect().height() / 2 - 1);
  const auto button = [&](const QRect& buttonRect, bool hovered, bool isUp) {
    p.setPen(QPen(theme_.borderStrong, 1));
    p.setBrush((isEnabled() && hovered) ? theme_.controlBgHover : theme_.controlBg);
    p.drawRoundedRect(QRectF(buttonRect).adjusted(0.5, 0.5, -1.5, -1.5), 4, 4);
    const QPointF centre = QRectF(buttonRect).center();
    QPolygonF arrow;
    if (isUp) {
      arrow << QPointF(centre.x() - 4.0, centre.y() + 2.0) << QPointF(centre.x() + 4.0, centre.y() + 2.0)
            << QPointF(centre.x(), centre.y() - 2.5);
    } else {
      arrow << QPointF(centre.x() - 4.0, centre.y() - 2.0) << QPointF(centre.x() + 4.0, centre.y() - 2.0)
            << QPointF(centre.x(), centre.y() + 2.5);
    }
    p.setPen(Qt::NoPen);
    p.setBrush(isEnabled() ? theme_.textPrimary : theme_.textFaint);
    p.drawPolygon(arrow);
  };
  button(up, hoverUp_, true);
  button(down, hoverDown_, false);
}

int ValueSpin::buttonAt(const QPoint& position) const {
  if (position.x() < width() - kButtonWidth - 1) return 0;
  return position.y() < height() / 2 ? 1 : 2;
}

void ValueSpin::mouseMoveEvent(QMouseEvent* event) {
  const int hit = buttonAt(event->position().toPoint());
  const bool up = hit == 1;
  const bool down = hit == 2;
  if (up != hoverUp_ || down != hoverDown_) {
    hoverUp_ = up;
    hoverDown_ = down;
    update();
  }
  QLineEdit::mouseMoveEvent(event);
}

void ValueSpin::leaveEvent(QEvent* event) {
  hoverUp_ = false;
  hoverDown_ = false;
  update();
  QLineEdit::leaveEvent(event);
}

void ValueSpin::mousePressEvent(QMouseEvent* event) {
  if (event->button() == Qt::LeftButton) {
    const int hit = buttonAt(event->position().toPoint());
    if (hit != 0) {
      // A CLICKED BUTTON COMMITS AT ONCE. The field may be mid-edit; the user asked the button to change
      // the value, so the typed text is discarded rather than fighting the click.
      if (hasFocus()) {
        value_ = std::clamp(text().trimmed() == emptyText() ? emptyValue_ : text().trimmed().toInt(),
                            minimum_, maximum_);
      }
      step(hit == 1 ? 1 : -1);
      event->accept();
      return;
    }
  }
  QLineEdit::mousePressEvent(event);
}

void ValueSpin::wheelEvent(QWheelEvent* event) {
  const int notches = event->angleDelta().y() / 120;
  if (notches == 0) {
    QLineEdit::wheelEvent(event);
    return;
  }
  step(notches > 0 ? 1 : -1);
  event->accept();
}

void ValueSpin::keyPressEvent(QKeyEvent* event) {
  if (event->key() == Qt::Key_Up) {
    step(1);
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Down) {
    step(-1);
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
    // ENTER COMMITS THE TYPED TEXT NOW. `editingFinished` follows, and the panel's handler reads `value()`;
    // without this the model would be committed from the value before the user's keystrokes.
    commitText();
    QLineEdit::keyPressEvent(event);
    return;
  }
  QLineEdit::keyPressEvent(event);
}

void ValueSpin::focusOutEvent(QFocusEvent* event) {
  commitText();
  QLineEdit::focusOutEvent(event);
  refreshText();
}

void ValueSpin::step(int delta) {
  const bool hasEmpty = emptyValue_ != std::numeric_limits<int>::min();
  int base = value_;
  // FROM THE EMPTY STATE, STEP TOWARDS THE REAL VALUES. A GM program's empty value is -1 and the first real
  // value is 0; a kit note's empty is 0 and 1 is the next representable integer (the note picker's own
  // range handles which of those are meaningful).
  if (hasEmpty && value_ == emptyValue_) {
    base = emptyValue_;
  }
  const int next = (hasEmpty && base == emptyValue_)
                       ? (delta > 0 ? std::max(emptyValue_ + delta, minimum_) : emptyValue_)
                       : std::clamp(base + delta, minimum_, maximum_);
  const int low = hasEmpty ? std::min(minimum_, emptyValue_) : minimum_;
  const int high = hasEmpty ? std::max(maximum_, emptyValue_) : maximum_;
  const int committed = std::clamp(next, low, high);
  if (committed == value_) return;
  value_ = committed;
  refreshText();
  if (changed_) changed_(value_);
}

void ValueSpin::commitText() {
  const bool hasEmpty = emptyValue_ != std::numeric_limits<int>::min();
  const QString textValue = text().trimmed();
  int parsed = value_;
  if (textValue.isEmpty() || textValue == emptyText()) {
    parsed = hasEmpty ? emptyValue_ : std::clamp(0, minimum_, maximum_);
  } else {
    bool ok = false;
    const int typed = textValue.toInt(&ok);
    if (!ok) {
      refreshText();
      return;
    }
    parsed = typed;
  }
  const int low = hasEmpty ? std::min(minimum_, emptyValue_) : minimum_;
  const int high = hasEmpty ? std::max(maximum_, emptyValue_) : maximum_;
  parsed = std::clamp(parsed, low, high);
  const bool changed = parsed != value_;
  value_ = parsed;
  if (changed && changed_) changed_(value_);
  refreshText();
}

}  // namespace akseq::ui
