#include "playhead_overlay.h"
#include "effect_rack_view.h"
#include "piano_roll_view.h"

#include <QAbstractScrollArea>
#include <QPainter>
#include <QPolygon>
#include <QSplitter>
#include <QStackedWidget>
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
  scale_ = scale;
  update();
}

void PlayheadOverlay::setSplitter(QSplitter* splitter, EffectRackView* rack) {
  splitter_ = splitter;
  rack_ = rack;
  update();
}

void PlayheadOverlay::setPlayheadTick(std::int32_t tick) {
  if (tick_ == tick) return;
  // THE BAR REPAINTS ONLY WHERE IT MOVED. A full-widget `update()` here repaints the whole editor-
  // wide translucent surface once per timer tick while playing — a 2560x1440 window re-composited at
  // 60 Hz just to move a 2px line. The bar, its halo and the head all live within a few pixels of the
  // old and new x, so scheduling only those two strips lets Qt composite the rest of the widget for
  // free (it is unchanged). The strips are full height because the bar is.
  const int oldX = barX();
  tick_ = tick;
  ++tickSetCount_;
  const int newX = barX();
  constexpr int kMargin = 8;  // the head is ±5px, the halo pen ±3px; cover both with room to spare
  QRegion dirty;
  if (oldX >= 0) dirty += QRect(oldX - kMargin, 0, kMargin * 2 + 1, height());
  if (newX >= 0) dirty += QRect(newX - kMargin, 0, kMargin * 2 + 1, height());
  if (dirty.isEmpty()) {
    update();  // no scale yet (both x unknown): the next paint is a no-op anyway
  } else {
    update(dirty);
  }
}

int PlayheadOverlay::barX() const {
  if (scale_ == nullptr || tick_ < 0) return -1;
  return scale_->xForTick(tick_);
}

bool PlayheadOverlay::barVisible() const {
  const int x = barX();
  return x >= 0 && x <= width();
}

void PlayheadOverlay::paintEvent(QPaintEvent* event) {
  // The event rect is deliberately unused: the bar spans the widget's whole height by definition, and
  // clipping it to a partial update rect would draw a bar with a gap in it — the opposite of one bar.
  Q_UNUSED(event);
  ++paintCount_;
  lastPaintSize_ = size();
  if (scale_ == nullptr || tick_ < 0) {
    ++earlyOutNoTick_;
    return;
  }

  const int sharedX = scale_->xForTick(tick_);

  // Collect vertical segments where the timeline body lives, skipping dividers (splitter handles),
  // scrollbars, and the effect rack tabs at the bottom. Each segment computes its own x based on that
  // pane's timeline origin (e.g. at the edge of the piano keys in the piano roll view).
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
      int paneX = sharedX;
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
    if (sharedX >= scale_->originX() && sharedX <= width()) {
      spans.push_back({0, height(), sharedX});
    } else {
      ++earlyOutOffscreen_;
      return;
    }
  }
  ++drawnCount_;

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  // A SOFT HALO, then the bar.
  QColor halo = theme_.playhead;
  halo.setAlpha(64);
  for (const auto& s : spans) {
    if (s.bottom <= s.top) continue;
    p.setPen(QPen(halo, kBarWidth + 4));
    p.drawLine(s.x, s.top, s.x, s.bottom);
    p.setPen(QPen(theme_.playhead, kBarWidth));
    p.drawLine(s.x, s.top, s.x, s.bottom);
  }

  // The head, at the top of the first span.
  const int headTop = spans.front().top;
  const int headX = spans.front().x;
  QPolygon head;
  head << QPoint(headX - kHeadWidth / 2, headTop)
       << QPoint(headX + kHeadWidth / 2, headTop)
       << QPoint(headX, headTop + kHeadHeight);
  p.setPen(Qt::NoPen);
  p.setBrush(theme_.playhead);
  p.drawPolygon(head);
}

}  // namespace akseq::ui
