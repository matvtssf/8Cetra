#include "playhead_overlay.h"
#include "effect_rack_view.h"
#include "piano_roll_view.h"

#include <QAbstractScrollArea>
#include <QPainter>
#include <QPolygon>
#include <QSplitter>
#include <QStackedWidget>
#include <cmath>
#include <vector>

namespace akseq::ui {

namespace {

// The bar is 2px and sits 1px left of its tick, so the tick's own pixel column carries the bar rather than
// the bar straddling two columns. The head is a small triangle at the top, pointing down at the bar, which
// is what makes it read as a position marker rather than as a stray vertical line.
constexpr int kBarWidth = 2;
constexpr int kHeadWidth = 11;
constexpr int kHeadHeight = 9;

}  // namespace

PlayheadOverlay::PlayheadOverlay(QWidget* parent) : QWidget(parent) {
  // IT MUST NEVER TAKE A GESTURE. This widget spans the whole editor, so without this flag it would stand
  // between the user and every ruler, note and region underneath it — the exact failure that makes an
  // overlay the wrong tool when it is added carelessly. With the flag, Qt cannot deliver it a mouse event
  // at all, so scrubbing, dragging and wheel-zoom keep working by construction.
  setAttribute(Qt::WA_TransparentForMouseEvents, true);
  // And it must not paint a background: the panes below are the picture, and this only adds a bar to it.
  setAttribute(Qt::WA_NoSystemBackground, true);
  setAttribute(Qt::WA_TranslucentBackground, true);
  setFocusPolicy(Qt::NoFocus);
}

void PlayheadOverlay::setScale(const TimelineScale* scale) {
  // THE BAR MOVES ONLY WHERE IT MOVED — same rule as setPlayheadTickF. This is called from
  // refreshTimelineScale, which the zoom pump drives at 125 Hz during a glide; a full-widget
  // update() here re-composited the whole editor-wide translucent surface per glide frame. When a
  // scale already exists, the bar's old and new x are known, so two strips cover it; a FIRST scale
  // (or a null one) still gets the full update because there is no old position to bridge from.
  const double oldX = barXF();
  scale_ = scale;
  const double newX = barXF();
  if (oldX < 0 || newX < 0) {
    update();
    return;
  }
  constexpr int kMargin = 8;
  QRegion dirty;
  dirty += QRect(static_cast<int>(oldX) - kMargin, 0, kMargin * 2 + 1, height());
  dirty += QRect(static_cast<int>(newX) - kMargin, 0, kMargin * 2 + 1, height());
  update(dirty);
}

void PlayheadOverlay::setSplitter(QSplitter* splitter, EffectRackView* rack) {
  splitter_ = splitter;
  rack_ = rack;
  update();
}

void PlayheadOverlay::setPlayheadTick(std::int32_t tick) {
  setPlayheadTickF(static_cast<double>(tick));
}

void PlayheadOverlay::setPlayheadTickF(double tickF) {
  if (tickF_ == tickF) return;
  // THE BAR REPAINTS ONLY WHERE IT MOVED. A full-widget `update()` here repaints the whole editor-
  // wide translucent surface once per timer tick while playing — a 2560x1600 window re-composited at
  // 60 Hz just to move a 2px line. The bar, its halo and the head all live within a few pixels of the
  // old and new x, so scheduling only those two strips lets Qt composite the rest of the widget for
  // free (it is unchanged). The strips are full height because the bar is.
  const double oldX = barXF();
  tickF_ = tickF;
  tick_ = tickF_ >= 0.0 ? static_cast<std::int32_t>(tickF_) : -1;
  ++tickSetCount_;
  const double newX = barXF();
  // SUB-PIXEL EARLY-OUT: below a twentieth of a pixel the strip would paint an identical picture, and
  // at fit zoom a 125 Hz poll moves the bar less than that. Skipping keeps the idle cost zero.
  if (oldX >= 0 && newX >= 0 && std::abs(newX - oldX) < 0.05) return;
  constexpr int kMargin = 8;  // the head is ±5px, the halo pen ±3px; cover both with room to spare
  QRegion dirty;
  if (oldX >= 0) dirty += QRect(static_cast<int>(oldX) - kMargin, 0, kMargin * 2 + 1, height());
  if (newX >= 0) dirty += QRect(static_cast<int>(newX) - kMargin, 0, kMargin * 2 + 1, height());
  if (dirty.isEmpty()) {
    update();  // no scale yet (both x unknown): the next paint is a no-op anyway
  } else {
    update(dirty);
  }
}

int PlayheadOverlay::barX() const {
  const double x = barXF();
  return x < 0.0 ? -1 : static_cast<int>(std::lround(x));
}

double PlayheadOverlay::barXF() const {
  if (scale_ == nullptr || tickF_ < 0.0) return -1.0;
  return scale_->xForTickF(tickF_);
}

bool PlayheadOverlay::barVisible() const {
  const int x = barX();
  return x >= 0 && x <= width();
}

void PlayheadOverlay::paintEvent(QPaintEvent* event) {
  // The event rect is deliberately unused: the bar spans the widget's whole height by definition, and
  // clipping it to a partial update rect would draw a bar with a gap in it — the opposite of one bar.
  // Qt still clips the painter to the update region, which is how the strip updates stay cheap.
  Q_UNUSED(event);
  ++paintCount_;
  lastPaintSize_ = size();
  if (scale_ == nullptr || tickF_ < 0.0) {
    ++earlyOutNoTick_;
    return;
  }

  // THE FRACTIONAL X. Rounding here would undo the sub-tick read: the painter anti-aliases fractional
  // coordinates, so drawing at the exact x is what makes the bar glide instead of stepping.
  const double sharedX = scale_->xForTickF(tickF_);
  const int sharedXi = static_cast<int>(std::lround(sharedX));

  // Collect vertical segments where the timeline body lives, skipping dividers (splitter handles),
  // scrollbars, and the effect rack tabs at the bottom. Each span re-tests visibility against the
  // pane's own x (e.g. at the edge of the piano keys in the piano roll view) but DRAWS at the shared
  // fractional x, so the bar is one continuous line through every seam by construction.
  struct Span {
    int top = 0;
    int bottom = 0;
    int x = 0;
  };
  std::vector<Span> spans;

  if (splitter_ != nullptr) {
    for (int i = 0; i < splitter_->count(); ++i) {
      QWidget* w = splitter_->widget(i);
      if (w == nullptr || !w->isVisible()) continue;

      int spanTop = 0;
      int spanBottom = 0;
      int paneX = sharedXi;
      int minX = scale_->originX();

      if (auto* roll = qobject_cast<PianoRollView*>(w)) {
        QWidget* vp = roll->viewport();
        if (vp != nullptr && vp->isVisible()) {
          const QPoint pos = vp->mapTo(splitter_, QPoint(0, 0));
          spanTop = pos.y();
          spanBottom = pos.y() + vp->height();
          paneX = roll->xForTick(tick_);
          minX = roll->originX();
        }
      } else if (rack_ != nullptr && w == rack_) {
        QWidget* stack = rack_->stackWidget();
        if (stack != nullptr && stack->isVisible()) {
          const QPoint pos = stack->mapTo(splitter_, QPoint(0, 0));
          spanTop = pos.y();
          spanBottom = pos.y() + stack->height();
        }
      } else if (auto* sa = qobject_cast<QAbstractScrollArea*>(w)) {
        QWidget* vp = sa->viewport();
        if (vp != nullptr && vp->isVisible()) {
          const QPoint pos = vp->mapTo(splitter_, QPoint(0, 0));
          spanTop = pos.y();
          spanBottom = pos.y() + vp->height();
        }
      } else {
        const QPoint pos = w->mapTo(splitter_, QPoint(0, 0));
        spanTop = pos.y();
        spanBottom = pos.y() + w->height();
      }

      if (spanBottom > spanTop && paneX >= minX && paneX <= width()) {
        spans.push_back({spanTop, spanBottom, paneX});
      }
    }
  }

  if (spans.empty()) {
    if (sharedXi >= scale_->originX() && sharedXi <= width()) {
      spans.push_back({0, height(), sharedXi});
    } else {
      ++earlyOutOffscreen_;
      return;
    }
  }
  ++drawnCount_;

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  // A SOFT HALO, then the bar — both at the fractional x, so the bar is one continuous sub-pixel line.
  QColor halo = theme_.playhead;
  halo.setAlpha(64);
  for (const auto& s : spans) {
    if (s.bottom <= s.top) continue;
    p.setPen(QPen(halo, kBarWidth + 4));
    p.drawLine(QPointF(sharedX, s.top), QPointF(sharedX, s.bottom));
    p.setPen(QPen(theme_.playhead, kBarWidth));
    p.drawLine(QPointF(sharedX, s.top), QPointF(sharedX, s.bottom));
  }

  // The head, at the top of the first span.
  const double headTop = spans.front().top;
  QPolygonF head;
  head << QPointF(sharedX - kHeadWidth / 2.0, headTop)
       << QPointF(sharedX + kHeadWidth / 2.0, headTop)
       << QPointF(sharedX, headTop + kHeadHeight);
  p.setPen(Qt::NoPen);
  p.setBrush(theme_.playhead);
  p.drawPolygon(head);
}

}  // namespace akseq::ui
