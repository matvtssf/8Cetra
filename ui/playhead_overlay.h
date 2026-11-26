// PlayheadOverlay — ONE position indicator across every pane.
//
// THE USER'S WORDS: "the sequencer divider shouldn't be unique to the divider for the timeline, they should
// be one divider synced together. The zoom and scale of the timeline / piano roll sequencer and effects
// pane should all be the exact same pane, as such the position indicator should be one long bar across the
// entire screen and not unique. There should be no deviations between any of them."
//
// WHAT WAS THERE BEFORE, and why it could not be fixed by tuning. Each pane drew its own indicator in its
// own `paintEvent`:
//
//   * the arrangement drew a line AND a polygon head, driven by `playheadTick_` — which the shell set to 0
//     at load and NEVER UPDATED, so its indicator sat at tick 0 for the life of the session;
//   * the notation drew its own line and head from a tick the shell DID push;
//   * the effect rack drew nothing, and had no `setPlayheadTick` to draw from.
//
// Three panes, three positions, two of them wrong. That is not something a shared scale can fix: no amount
// of agreeing about zoom makes three separate drawings into one bar. So the panes stopped drawing it and
// this widget draws it once, over the whole editor.
//
// WHY AN OVERLAY AND NOT A SHARED PAINT PASS. The panes are children of a QSplitter and clip to their own
// rectangles, so a "single bar" cannot be produced from inside any of them. A transparent child of the
// splitter's PARENT, raised above it, can — and because it spans every pane, a bar drawn in it is
// continuous through the seams between them by construction rather than by three paintings that agree.
//
// IT IS STRUCTURALLY NON-INTERACTIVE. `WA_TransparentForMouseEvents` means it cannot receive a click, a
// drag or a wheel event, so it can never steal a gesture from the ruler underneath it. That matters: an
// overlay that spans the editor is the easiest possible way to break scrubbing, and the flag is what makes
// that impossible rather than merely unlikely.

#pragma once

#include "theme.h"
#include "timeline_scale.h"

#include <QPointer>
#include <QWidget>

class QSplitter;

namespace akseq::ui {

class EffectRackView;

class PlayheadOverlay : public QWidget {
  Q_OBJECT

 public:
  explicit PlayheadOverlay(QWidget* parent = nullptr);

  // The splitter and rack whose layout bounds the playhead respects (skipping dividers and tabs).
  void setSplitter(QSplitter* splitter, EffectRackView* rack = nullptr);

  // The one axis every pane draws on. Not owned.
  void setScale(const TimelineScale* scale);
  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }
  // The tick the transport is at. Positive ticks only; a negative value hides the bar, which is what an
  // empty window should show rather than a bar parked at the left edge.
  void setPlayheadTick(std::int32_t tick);
  // THE POSITION WITH ITS FRACTION. The transport's smooth read is exact to a fraction of a tick; a
  // bar drawn from the truncated whole tick jumps several pixels at a working zoom, which is the
  // jerkiness neither the timer nor the extrapolation could remove. This stores the fraction and
  // repaints only when the bar's SUB-PIXEL x moves, so the bar glides at the poll rate.
  void setPlayheadTickF(double tickF);

  [[nodiscard]] std::int32_t playheadTick() const { return tick_; }
  // The x the bar is drawn at, and whether it is inside the widget at all. Reported so the shell's
  // self-test can assert that this ONE bar is where the shared axis says it is, rather than trusting that
  // a line appeared somewhere on screen.
  [[nodiscard]] int barX() const;
  [[nodiscard]] double barXF() const;
  [[nodiscard]] bool barVisible() const;
  // Counters for the headless check. "The bar is not visible" has three different causes — it was never
  // told a tick, it was told one but never asked to paint, or it painted onto a widget with no size — and
  // the screenshot cannot tell them apart. These can.
  [[nodiscard]] int tickSetCount() const { return tickSetCount_; }
  [[nodiscard]] int paintCount() const { return paintCount_; }
  [[nodiscard]] int earlyOutNoTick() const { return earlyOutNoTick_; }
  [[nodiscard]] int earlyOutOffscreen() const { return earlyOutOffscreen_; }
  [[nodiscard]] int drawnCount() const { return drawnCount_; }
  [[nodiscard]] QSize lastPaintSize() const { return lastPaintSize_; }

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  const TimelineScale* scale_ = nullptr;
  QPointer<QSplitter> splitter_;
  QPointer<EffectRackView> rack_;
  Theme theme_ = Theme::dark();
  std::int32_t tick_ = -1;
  double tickF_ = -1.0;
  double lastDrawnX_ = -1.0;
  int tickSetCount_ = 0;
  int paintCount_ = 0;
  int earlyOutNoTick_ = 0;
  int earlyOutOffscreen_ = 0;
  int drawnCount_ = 0;
  QSize lastPaintSize_;
};

}  // namespace akseq::ui
