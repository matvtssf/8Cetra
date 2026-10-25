#include "cakewalk_zoom_widget.h"
#include "svg_icons.h"

#include <QApplication>
#include <QCursor>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QScreen>

#include <algorithm>
#include <cmath>

namespace akseq::ui {

namespace {

// THE PLUS GLYPH. The user assigned `glyph.zoom.plus` in the workbench; there is no assignment for the minus
// (`glyph.zoom.minus` has never been stored), so the minus keeps its drawn form. Returns a null pixmap when
// this build carries no asset, and every caller then keeps the drawn glyph — an unassigned control must never
// become an empty square.
//
// The text path below is deliberately kept as well: the ZoomTrackModal's two +/- labels needed a character
// before this, and the modal is the one place where the plus is a LABEL rather than a hit area.
QPixmap plusGlyph(const Theme& theme, int size, qreal dpr) {
  const QString id = QStringLiteral("glyph.zoom.plus");
  if (!svgIconAvailable(id)) return {};
  return svgIconPixmap(id, theme.textPrimary, size, dpr);
}

}  // namespace

// -------------------------------------------------------------------------------------------------
// ZoomTrackModal — the click-and-hold zoom track modal popup.
// -------------------------------------------------------------------------------------------------
class ZoomTrackModal : public QWidget {
 public:
  ZoomTrackModal(Qt::Orientation orientation, const Theme& theme, QWidget* /*parent*/ = nullptr)
      : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
        orientation_(orientation),
        theme_(theme) {
    setAttribute(Qt::WA_DeleteOnClose, false);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  void setCenterGlobalPos(const QPoint& globalCenter) {
    const QSize s = sizeHint();
    resize(s);
    move(globalCenter.x() - s.width() / 2, globalCenter.y() - s.height() / 2);
    offset_ = 0;
    update();
  }

  void setDragOffset(int delta) {
    offset_ = delta;
    update();
  }

  [[nodiscard]] QSize sizeHint() const override {
    return orientation_ == Qt::Vertical ? QSize(36, 140) : QSize(140, 36);
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRect r = rect();
    // Modal card background and border:
    p.setPen(QPen(theme_.borderStrong, 1.2));
    p.setBrush(theme_.panelAltBg);
    p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 4.0, 4.0);

    p.setFont(theme_.uiFont(0, true));

    // Draws an assigned glyph (a pixmap that carries its own device pixel ratio) centred in `r`.
    const auto drawGlyph = [&p](const QPixmap& glyph, const QRect& r) {
      const QSizeF g = glyph.deviceIndependentSize();
      p.drawPixmap(QPointF(r.left() + (r.width() - g.width()) / 2.0,
                           r.top() + (r.height() - g.height()) / 2.0),
                   glyph);
    };

    if (orientation_ == Qt::Vertical) {
      // Top "-" label, bottom "+" label. The plus is the user's assigned SVG when this build carries it; the
      // minus has no assignment and keeps the text character.
      p.setPen(theme_.textPrimary);
      p.drawText(QRect(0, 5, width(), 16), Qt::AlignCenter, QStringLiteral("−"));
      const QPixmap plus = plusGlyph(theme_, 16, p.device()->devicePixelRatioF());
      if (!plus.isNull()) {
        drawGlyph(plus, QRect(0, height() - 21, width(), 16));
      } else {
        p.drawText(QRect(0, height() - 21, width(), 16), Qt::AlignCenter, QStringLiteral("+"));
      }

      // Central track groove:
      const int trackX = width() / 2;
      const int topY = 24;
      const int botY = height() - 24;
      p.setPen(QPen(theme_.border, 2.0));
      p.drawLine(trackX, topY, trackX, botY);

      // Center reference tick mark (starting position):
      const int midY = height() / 2;
      p.setPen(QPen(theme_.textDim, 1.5));
      p.drawLine(trackX - 5, midY, trackX + 5, midY);

      // Thumb handle, starting at vertical center:
      const int thumbY = std::clamp(midY + offset_, topY, botY);
      const QRect thumb(trackX - 8, thumbY - 5, 16, 10);

      p.setPen(QPen(theme_.borderStrong, 1.0));
      p.setBrush(theme_.accent);
      p.drawRoundedRect(thumb, 3.0, 3.0);
    } else {
      // Left "-" label, right "+" label. Same rule: assigned SVG for the plus, text character for the minus.
      p.setPen(theme_.textPrimary);
      p.drawText(QRect(5, 0, 16, height()), Qt::AlignCenter, QStringLiteral("−"));
      const QPixmap plus = plusGlyph(theme_, 16, p.device()->devicePixelRatioF());
      if (!plus.isNull()) {
        drawGlyph(plus, QRect(width() - 21, 0, 16, height()));
      } else {
        p.drawText(QRect(width() - 21, 0, 16, height()), Qt::AlignCenter, QStringLiteral("+"));
      }

      // Central track groove:
      const int trackY = height() / 2;
      const int leftX = 24;
      const int rightX = width() - 24;
      p.setPen(QPen(theme_.border, 2.0));
      p.drawLine(leftX, trackY, rightX, trackY);

      // Center reference tick mark (starting position):
      const int midX = width() / 2;
      p.setPen(QPen(theme_.textDim, 1.5));
      p.drawLine(midX, trackY - 5, midX, trackY + 5);

      // Thumb handle, starting at horizontal center:
      const int thumbX = std::clamp(midX + offset_, leftX, rightX);
      const QRect thumb(thumbX - 5, trackY - 8, 10, 16);

      p.setPen(QPen(theme_.borderStrong, 1.0));
      p.setBrush(theme_.accent);
      p.drawRoundedRect(thumb, 3.0, 3.0);
    }
  }

 private:
  Qt::Orientation orientation_ = Qt::Vertical;
  Theme theme_ = Theme::dark();
  int offset_ = 0;
};

// -------------------------------------------------------------------------------------------------
// CakewalkZoomWidget
// -------------------------------------------------------------------------------------------------
CakewalkZoomWidget::CakewalkZoomWidget(Qt::Orientation orientation, QWidget* parent)
    : QWidget(parent), orientation_(orientation) {
  setMouseTracking(true);
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  setFixedSize(sizeHint());
  modal_ = new ZoomTrackModal(orientation_, theme_, this);
}

CakewalkZoomWidget::~CakewalkZoomWidget() {
  if (modal_ != nullptr) {
    modal_->hide();
    delete modal_;
    modal_ = nullptr;
  }
}

void CakewalkZoomWidget::setTheme(const Theme& theme) {
  theme_ = theme;
  if (modal_ != nullptr) modal_->setTheme(theme);
  update();
}

void CakewalkZoomWidget::setZoomRange(double minZoom, double maxZoom) {
  minZoom_ = std::max(1e-6, minZoom);
  maxZoom_ = std::max(minZoom_ + 1e-4, maxZoom);
  update();
}

void CakewalkZoomWidget::setZoomQuery(std::function<double()> query) {
  zoomQuery_ = std::move(query);
  update();
}

void CakewalkZoomWidget::setZoomStep(std::function<void(bool zoomIn)> step) {
  zoomStep_ = std::move(step);
}

void CakewalkZoomWidget::setZoomContinuous(std::function<void(double newZoom)> continuous) {
  zoomContinuous_ = std::move(continuous);
}

void CakewalkZoomWidget::triggerZoomIn() {
  if (zoomStep_) zoomStep_(true);
  update();
}

void CakewalkZoomWidget::triggerZoomOut() {
  if (zoomStep_) zoomStep_(false);
  update();
}

int CakewalkZoomWidget::thickness() const {
  return metrics::kScrollBarThickness;
}

QSize CakewalkZoomWidget::sizeHint() const {
  const int t = metrics::kScrollBarThickness;
  const int m = std::max(4, t / 2);
  const int total = t + m + t;
  return orientation_ == Qt::Vertical ? QSize(t, total) : QSize(total, t);
}

QSize CakewalkZoomWidget::minimumSizeHint() const {
  return sizeHint();
}

QRect CakewalkZoomWidget::minusRect() const {
  const int t = thickness();
  return QRect(0, 0, t, t);
}

QRect CakewalkZoomWidget::meterRect() const {
  const int t = thickness();
  const int m = std::max(4, t / 2);
  return orientation_ == Qt::Vertical ? QRect(0, t, t, m) : QRect(t, 0, m, t);
}

QRect CakewalkZoomWidget::plusRect() const {
  const int t = thickness();
  const int m = std::max(4, t / 2);
  return orientation_ == Qt::Vertical ? QRect(0, t + m, t, t) : QRect(t + m, 0, t, t);
}

CakewalkZoomWidget::Part CakewalkZoomWidget::partAt(const QPoint& pt) const {
  if (minusRect().contains(pt)) return Part::Minus;
  if (meterRect().contains(pt)) return Part::Meter;
  if (plusRect().contains(pt)) return Part::Plus;
  return Part::None;
}

double CakewalkZoomWidget::currentZoom() const {
  if (zoomQuery_) return zoomQuery_();
  return 1.0;
}

double CakewalkZoomWidget::zoomFillRatio() const {
  const double z = currentZoom();
  const double logMin = std::log(minZoom_);
  const double logMax = std::log(maxZoom_);
  if (logMax <= logMin) return 0.5;
  const double logZ = std::log(std::clamp(z, minZoom_, maxZoom_));
  return std::clamp((logZ - logMin) / (logMax - logMin), 0.0, 1.0);
}

void CakewalkZoomWidget::paintEvent(QPaintEvent* /*event*/) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  p.fillRect(rect(), theme_.paneBg);

  const QRect mRect = minusRect();
  const QRect lvlRect = meterRect();
  const QRect pRect = plusRect();

  // Helper lambda for button drawing
  auto drawButton = [&](const QRect& r, Part part, bool isPlus) {
    const bool isHovered = (hoverPart_ == part && pressedPart_ == Part::None);
    const bool isPressed = (pressedPart_ == part);
    const QColor bg = isPressed   ? theme_.controlBgPressed
                      : isHovered ? theme_.controlBgHover
                                  : theme_.panelBg;
    p.fillRect(r, bg);
    p.setPen(QPen(theme_.border, 1.0));
    p.drawRect(r.adjusted(0, 0, -1, -1));

    // Glyph. The "+" is the user's assigned `glyph.zoom.plus` SVG when this build carries it, drawn at the
    // glyph's own catalog size; otherwise — and always for the minus, which has no assignment — the drawn
    // arms. The buttons' hit areas are the rects above and are untouched by this.
    const int cx = r.center().x();
    const int cy = r.center().y();
    if (isPlus) {
      const QPixmap plus = plusGlyph(theme_, 16, p.device()->devicePixelRatioF());
      if (!plus.isNull()) {
        const QSizeF g = plus.deviceIndependentSize();
        p.drawPixmap(QPointF(cx - g.width() / 2.0, cy - g.height() / 2.0), plus);
        return;
      }
    }
    const int arm = std::max(2, (std::min(r.width(), r.height()) - 6) / 2);
    p.setPen(QPen(theme_.textPrimary, 1.2));
    p.drawLine(cx - arm, cy, cx + arm, cy);
    if (isPlus) {
      p.drawLine(cx, cy - arm, cx, cy + arm);
    }
  };

  // 1. "-" button (perfectly square)
  drawButton(mRect, Part::Minus, false);

  // 2. Meter (half size of button, fills in horizontally for vertical)
  {
    const bool isHovered = (hoverPart_ == Part::Meter || pressedPart_ == Part::Meter);
    p.fillRect(lvlRect, theme_.windowBg);
    p.setPen(QPen(isHovered ? theme_.accentHover : theme_.borderStrong, 1.0));
    p.drawRect(lvlRect.adjusted(0, 0, -1, -1));

    const double ratio = zoomFillRatio();
    const QColor meterFill = isHovered ? theme_.accentHover : theme_.accent;
    const int innerW = std::max(0, lvlRect.width() - 2);
    const int fw = static_cast<int>(std::lround(ratio * innerW));
    if (fw > 0) {
      p.fillRect(QRect(lvlRect.left() + 1, lvlRect.top() + 1, fw, lvlRect.height() - 2), meterFill);
    }
  }

  // 3. "+" button (perfectly square)
  drawButton(pRect, Part::Plus, true);
}

void CakewalkZoomWidget::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) return;
  const Part part = partAt(event->pos());
  pressedPart_ = part;

  if (part == Part::Meter) {
    dragStartZoom_ = currentZoom();

    // Determine the screen containing this meter so we never clip off-screen when maximized
    const QPoint meterTopLeftGlobal = mapToGlobal(meterRect().topLeft());
    const QRect meterG(meterTopLeftGlobal, meterRect().size());
    QScreen* screen = QGuiApplication::screenAt(meterG.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    const QRect avail = screen ? screen->availableGeometry() : QRect(0, 0, 1920, 1080);

    const QSize mSize = modal_->sizeHint();
    int mx = 0;
    int my = 0;

    if (orientation_ == Qt::Vertical) {
      // Cakewalk jumps the modal to the left of the scrollbar, and up/down to stay within the screen
      mx = meterG.left() - mSize.width() - 6;
      if (mx < avail.left() + 6) mx = meterG.right() + 6;
      my = meterG.center().y() - mSize.height() / 2;
      my = std::clamp(my, avail.top() + 6, avail.bottom() - mSize.height() - 6);
    } else {
      // For bottom horizontal zoom control, jumps the modal above the scrollbar, and left/right to stay within the screen
      my = meterG.top() - mSize.height() - 6;
      if (my < avail.top() + 6) my = meterG.bottom() + 6;
      mx = meterG.center().x() - mSize.width() / 2;
      mx = std::clamp(mx, avail.left() + 6, avail.right() - mSize.width() - 6);
    }

    const QRect modalRect(mx, my, mSize.width(), mSize.height());
    if (modal_ != nullptr) {
      modal_->setGeometry(modalRect);
      modal_->setDragOffset(0);
      modal_->show();
    }

    // The mouse cursor jumps to where the modal does too (its center)
    const QPoint modalCenter = modalRect.center();
    QCursor::setPos(modalCenter);
    dragStartGlobalPos_ = modalCenter;

    grabMouse();
  }

  update();
}

void CakewalkZoomWidget::mouseMoveEvent(QMouseEvent* event) {
  if (pressedPart_ == Part::Meter) {
    const QPoint curGlobal = QCursor::pos();
    const int delta = orientation_ == Qt::Vertical
                          ? (curGlobal.y() - dragStartGlobalPos_.y())
                          : (curGlobal.x() - dragStartGlobalPos_.x());

    if (modal_ != nullptr) modal_->setDragOffset(delta);

    // Track scaling: moving towards "-" zooms out; moving towards "+" zooms in.
    // In vertical: top is "-", bottom is "+", so delta < 0 is towards "-" (zoom out), delta > 0 is zoom in.
    // In horizontal: left is "-", right is "+", so delta < 0 is towards "-" (zoom out), delta > 0 is zoom in.
    const double ratio = std::clamp(static_cast<double>(delta) / 50.0, -1.0, 1.0);
    const double factor = std::pow(3.0, ratio);
    const double targetZoom = std::clamp(dragStartZoom_ * factor, minZoom_, maxZoom_);

    if (zoomContinuous_) zoomContinuous_(targetZoom);
    update();
    return;
  }

  const Part newHover = partAt(event->pos());
  if (newHover != hoverPart_) {
    hoverPart_ = newHover;
    update();
  }
}

void CakewalkZoomWidget::mouseReleaseEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton) return;

  if (pressedPart_ == Part::Meter) {
    releaseMouse();
    if (modal_ != nullptr) modal_->hide();
  } else if (pressedPart_ == Part::Minus && minusRect().contains(event->pos())) {
    triggerZoomOut();
  } else if (pressedPart_ == Part::Plus && plusRect().contains(event->pos())) {
    triggerZoomIn();
  }

  pressedPart_ = Part::None;
  hoverPart_ = partAt(event->pos());
  update();
}

void CakewalkZoomWidget::enterEvent(QEnterEvent* event) {
  hoverPart_ = partAt(event->position().toPoint());
  update();
}

void CakewalkZoomWidget::leaveEvent(QEvent* /*event*/) {
  hoverPart_ = Part::None;
  update();
}

void CakewalkZoomWidget::hideEvent(QHideEvent* event) {
  if (pressedPart_ == Part::Meter) {
    releaseMouse();
    if (modal_ != nullptr) modal_->hide();
    pressedPart_ = Part::None;
  }
  QWidget::hideEvent(event);
}

}  // namespace akseq::ui
