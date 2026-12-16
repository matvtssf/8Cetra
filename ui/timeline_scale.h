// TimelineScale — the ONE time axis the sequencer tab's panes share.
//
// WHY THIS EXISTS, AND WHAT IT REPLACES.
//
// Before this file each pane answered "where is tick t on screen?" for itself:
//
//   * `ArrangementView` squeezed the whole song into a fixed `kBlockWidth = 1400` pixels
//     (`ui/arrangement_view.cpp`), which is a scale of its own that nothing else knew;
//   * `PianoRollView` used `viewport width / lastTick` when it had no zoom and its own
//     `pixelsPerTick_` otherwise (`ui/piano_roll_view.cpp::pixelsPerTick`);
//   * `EffectLanesView` was handed the notation's numbers once per poll (`setSharedScale`).
//
// Two panes at two scales cannot be zoom-matched, and the request is explicit: "Both top and bottom
// panes should match zoom", and the effect view "will also match the zoom of the current views".
// Copying a number between views once per frame would satisfy a screenshot and still be two opinions
// about where a tick is — the failure `docs/09` §9.14 names for this pane. So the scale is a real
// object with one owner and the panes read it.
//
// THE THREE NUMBERS.
//
//   * `originX`     — the x where tick 0 sits at zero scroll. It is the left gutter: the arrangement's
//                     label column, the notation's pitch axis, the lanes' label column. All three
//                     panes pass the SAME value, so their timeline bodies start on the same pixel and
//                     a bar line in the arrangement is a bar line in the notation.
//   * `pixelsPerTick` — 0 means FIT, and is resolved against `span`. Fit is the default rather than a
//                     computed number because the pane width is not known until the first layout,
//                     and a stored number resolved at the wrong moment is a stale zoom. Everything
//                     READS the resolved value through `resolvedPixelsPerTick()`.
//   * `scrollX`     — pixels scrolled off the left of the timeline body. One value for all panes:
//                     scrolling the notation cannot leave the arrangement showing a different part
//                     of the song, which is what the playhead spanning both panes requires.
//
// WHAT THIS IS NOT. It is not a widget and it owns no painting. The panes draw; this says where.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "akseq/config/settings.h"
#include <utility>

namespace akseq::ui {

// The left gutter every timed pane shares. It was two constants before this (the notation's
// `metrics::kAxisWidth = 56` and the arrangement's own `kLabelWidth = 132`), which is exactly why the
// two panes could not line up. Wide enough for the arrangement's one-line track row — the channel
// number, the instrument name, the pan pot and the M/S buttons — which is the row the user asked for:
// "It should read for track one for example: 1 <currently playing instrument name> <pan pot> [M] [S]".
//
// AND IT IS A DEFAULT NOW, NOT A LAW: the same number is the settings file's `timelineOrigin`, because the
// user drags the divider between the track list and the timeline and the whole gutter has to follow. The
// default lives in core so the settings and the views cannot disagree about it.
inline constexpr int kTimelineOrigin = akseq::config::kDefaultTimelineOrigin;

// How wide the PIANO KEYS themselves are drawn inside the shared gutter. The column is `kTimelineOrigin`
// wide so the notation's bars line up with the arrangement's and the rack's — which the user asked for in
// these words: "the timeline pane and the sequencer pane bars need to align with each other. If that means
// having a bit of blank space before bar 1 then that will be fine." The keys occupy the left of the column
// and the remainder is drawn as part of the column, so that blank space IS this strip. A 236px-wide
// keyboard would be a keyboard with letterbox keys, which is why the two numbers are separate rather than
// one constant used for both jobs.
inline constexpr int kPitchKeyWidth = 56;

// How much horizontal room a pane's own scrollbars take, so `fitSpan` can be computed without asking
// the widget. Kept here because all three panes reserve the same amount.
inline constexpr int kTimelineScrollBarReserve = 15;

// The zoom factor for one wheel event, sized BY the event's delta. A notched wheel sends 120 units
// per event, so one notch multiplies by exactly the 1.15 a step-per-event code produced — the feel is
// unchanged for a normal mouse. High-resolution wheels and trackpads send many small deltas instead,
// and sizing the factor by them turns a pinch into a proportional glide rather than a series of 15%
// jumps, which is the difference between zooming that looks smooth and zooming that merely happens.
inline double zoomFactorForWheelDelta(double delta) noexcept {
  constexpr double kStepUnit = 120.0;   // angleDelta units per wheel notch
  constexpr double kStepFactor = 1.15;  // what one notch has always zoomed here
  constexpr double kMaxNotches = 3.0;   // cap a huge delta so one event cannot jump the view
  const double notches = std::clamp(delta / kStepUnit, -kMaxNotches, kMaxNotches);
  return std::pow(kStepFactor, notches);
}

// THE MEASURE-NUMBER STRIDE FOR THE RULERS.
//
// A ruler labels every measure at a readable zoom. Zoomed out a measure can be a handful of pixels wide,
// so every number would overlap its neighbours and the header becomes a smear. The user (2026-10-24):
// "we should definitely work on the sequencer header measure numbers to only show certain groups of
// numbers so when someone zooms out the numbers don't all get mashed together."
//
// The stride is the smallest power of two whose on-screen spacing is at least `minSpacingPx` apart — 1,
// 2, 4, 8, 16 … measures between labels. Labels are the measures where (number - 1) % stride == 0, so
// measure 1 is always labelled and the numbers come in groups (1, 5, 9, 13 at stride 4; 1, 9, 17 at 8).
// An overlap guard in each painter remains the last line of defence, because a metre change or a
// four-digit number can still eat the chosen spacing.
[[nodiscard]] inline int measureLabelStride(double pixelsPerMeasure, int minSpacingPx = 34) noexcept {
  if (!(pixelsPerMeasure > 0.0) || !std::isfinite(pixelsPerMeasure)) return 1;
  int stride = 1;
  while (pixelsPerMeasure * static_cast<double>(stride) < static_cast<double>(minSpacingPx) &&
         stride < 4096) {
    stride *= 2;
  }
  return stride;
}

class TimelineScale {
 public:
  [[nodiscard]] int originX() const noexcept { return originX_; }
  void setOriginX(int x) noexcept { originX_ = x; }

  // 0 == fit to `span`. Any positive value is a real zoom the user chose.
  [[nodiscard]] double storedPixelsPerTick() const noexcept { return pixelsPerTick_; }
  [[nodiscard]] bool isFit() const noexcept { return pixelsPerTick_ <= 0.0; }

  // WAS THE SCALE CHOSEN, OR FITTED?
  //
  // `isFit()` cannot answer this and neither can `storedPixelsPerTick()`: the latter returns the DERIVED
  // `fitSpan/span` ratio when no scale was chosen, so a fitted axis and a zoomed one both report non-zero. Every
  // check built on those two therefore treated a fit as a choice - which is how a fitted default came to be saved
  // as an absolute scale, and why no song after the first was ever fitted.
  //
  // One flag, set in exactly two places: `markFitted()` by the fit resolver, `setPixelsPerTick()` (any non-zero
  // value) by a zoom or a restore.
  [[nodiscard]] bool scaleWasChosen() const noexcept { return scaleChosen_; }
  void markFitted() noexcept {
    scaleChosen_ = false;
    pixelsPerTick_ = 0.0;
  }

  // The number a painter must use. Never 0, so a tick's x is always defined; falls back to a scale
  // that puts one tick per pixel when there is no span to fit to yet.
  [[nodiscard]] double pixelsPerTick() const noexcept {
    if (pixelsPerTick_ > 0.0) return pixelsPerTick_;
    if (span_ > 0 && fitSpan_ > 0) {
      return static_cast<double>(fitSpan_) / static_cast<double>(span_);
    }
    return 1.0;
  }

  // `span` is the last tick on the axis being drawn — the MUSIC timeline's length, not the model's.
  // The two differ by every counted loop's extra passes, which is why both are passed in explicitly
  // rather than derived here.
  [[nodiscard]] std::int32_t span() const noexcept { return span_; }
  void setSpan(std::int32_t span) noexcept { span_ = std::max<std::int32_t>(span, 1); }

  // The width of the timeline body the scale has to fit into, in logical pixels: the viewport minus
  // the left gutter minus whatever the scrollbars reserve.
  [[nodiscard]] int fitSpan() const noexcept { return fitSpan_; }

  [[nodiscard]] std::int32_t scrollX() const noexcept { return scrollX_; }

  // The maximum useful scroll, in pixels: everything past this shows nothing. Never negative.
  [[nodiscard]] std::int32_t maxScrollX() const noexcept {
    const double content = static_cast<double>(span_) * pixelsPerTick();
    const double room = static_cast<double>(std::max(1, fitSpan_ - (originX_ - kTimelineOrigin)));
    const double tailPad = isFit() ? 0.0 : 24.0;
    return static_cast<std::int32_t>(std::max(0.0, std::round(content + tailPad - room)));
  }

  // Re-fit the axis: `fitSpan` is the body width and `span` the last tick. Called from `resizeEvent`
  // and from every `setSequence`, which is what keeps a fitted axis fitted after a window resize
  // rather than leaving it at the width it happened to be when the song was opened.
  void fit(int fitSpan, std::int32_t span) noexcept {
    fitSpan_ = std::max(fitSpan, 1);
    setSpan(span);
    if (pixelsPerTick_ <= 0.0) {
      // Fit means "start at the beginning": there is nothing to the left of it.
      scrollX_ = 0;
      scrollXExact_ = 0.0;
    } else {
      clampScroll();
    }
  }

  void setPixelsPerTick(double ppt) noexcept {
    // ANY REAL VALUE HERE IS A CHOICE. 0 means fit, so a caller passing 0 is asking to fit and is not recorded as
    // having chosen anything.
    scaleChosen_ = ppt > 0.0;
    pixelsPerTick_ = ppt > 0.0 ? ppt : 0.0;
    clampScroll();
  }

  // A stepped zoom that starts from the RESOLVED scale. Multiplying the stored 0 by anything leaves
  // the view at fit forever, which is how a zoom control ends up present but inert — `PianoRollView`
  // already records that failure for its own `zoomBy`, and this is the same rule one level up.
  void zoomBy(double factor) noexcept {
    if (factor <= 0.0) return;
    setPixelsPerTick(pixelsPerTick() * factor);
  }

  // Zoom about a screen position in the timeline body: the tick under `anchorX` stays under it. The
  // arithmetic is `tick * ppt` before and after, which is the same relation `xForTick` uses, so the
  // anchor cannot drift from the painter. Zooming about the left edge instead makes the user chase
  // the music across the pane — the usual reason a zoom feels wrong when its arithmetic is right.
  //
  // THE ANCHOR READS AND WRITES THE EXACT SCROLL. Rounding the scroll to whole pixels before the math
  // dragged the content by up to half a pixel per step, and at a continuous wheel zoom's step rate the
  // whole timeline visibly shimmered while it scaled. Integers return at the paint (`xForTick`), so no
  // painter changes — the error just stops accumulating across steps.
  void zoomAbout(double factor, double anchorX) noexcept {
    if (factor <= 0.0) return;
    const double before = pixelsPerTick();
    const double anchorTick = (anchorX - originX_ + scrollXExact_) / before;
    setPixelsPerTick(before * factor);
    const double after = pixelsPerTick();
    scrollXExact_ = std::clamp(anchorTick * after - (anchorX - originX_), 0.0,
                               static_cast<double>(maxScrollX()));
    scrollX_ = static_cast<std::int32_t>(std::llround(scrollXExact_));
  }

  void setScrollX(std::int32_t x) noexcept {
    scrollX_ = x;
    scrollXExact_ = x;
    clampScroll();
  }

  // The scroll at full precision. `scrollX()` rounds to whole pixels because scrollbars and painters
  // are integer surfaces; the zoom anchor must NOT go through that rounding — see `zoomAbout`.
  [[nodiscard]] double scrollXExact() const noexcept { return scrollXExact_; }

  // ---- the mapping. ONE definition, used by every painter and every hit test ----
  [[nodiscard]] int xForTick(std::int32_t tick) const noexcept {
    return originX_ + static_cast<int>(std::lround(static_cast<double>(tick) * pixelsPerTick())) -
           scrollX_;
  }

  // THE SAME MAPPING WITHOUT THE ROUNDING, for the one drawing that moves every frame: the playhead
  // bar. An integer x steps a whole pixel at a time, which at a working zoom is a whole tick or more
  // — the bar visibly jerks between ticks even when the position read is smooth. The painter
  // anti-aliases fractional coordinates, so a bar drawn at this x glides. The exact scroll (not the
  // rounded one) keeps the fractional part honest.
  [[nodiscard]] double xForTickF(double tick) const noexcept {
    return static_cast<double>(originX_) + tick * pixelsPerTick() - scrollXExact_;
  }

  // ---- ANIMATED ZOOM ----
  //
  // A notched mouse wheel delivers ONE event per click. Zooming per event therefore jumps a whole
  // 15% step per click — however fast the frames render, the picture arrives in discrete leaps, and
  // next to a DAW whose input arrives as a continuous stream it reads as broken. So wheel zooms
  // accumulate a TARGET scale and the actual scale approaches it exponentially: one click glides
  // through its 15% in about a tenth of a second, a fast spin reads as one continuous accelerating
  // motion, and a trackpad's many small deltas blend instead of stacking. The anchor is held for the
  // whole glide — the tick under the pointer when the gesture began stays under the pointer until
  // the scale settles — so the music does not swim while it scales.

  // Feed one wheel event: multiply the TARGET scale by `factor`, anchored at `anchorX`. Direct,
  // immediate zoom stays available through `zoomAbout`.
  void zoomToward(double factor, double anchorX) noexcept {
    if (factor <= 0.0) return;
    const double now = pixelsPerTick();
    // The tick under the pointer right now; it stays under the pointer for the whole glide.
    zoomAnchorTick_ = (anchorX - originX_ + scrollXExact_) / now;
    zoomAnchorX_ = anchorX;
    targetPpt_ = now * factor;
    // A settle check needs a finite state even at absurd factors; clamp like zoom_set does.
    if (!(targetPpt_ > 0.0) || !std::isfinite(targetPpt_)) targetPpt_ = now;
  }

  // Advance the glide by `dtSeconds`. Returns true while the scale is still moving, so the caller
  // knows whether to keep repainting; when it returns false the target has been reached exactly and
  // the animation state is cleared.
  bool approachZoom(double dtSeconds) noexcept {
    if (targetPpt_ <= 0.0) return false;
    const double now = pixelsPerTick();
    const double remaining = targetPpt_ / now;
    if (!std::isfinite(remaining) || remaining <= 0.0) {
      targetPpt_ = 0.0;
      return false;
    }
    // Settled: within a tenth of a percent the rest of the glide is invisible — snap to the target.
    if (std::abs(std::log(remaining)) < 0.001) {
      applyAnimatedScale(targetPpt_);
      targetPpt_ = 0.0;
      return false;
    }
    // Exponential in log-space: a constant FRACTION of the remaining distance per unit time, so the
    // glide is fast at first, eases out, and repeated wheel clicks blend into one continuous chase.
    constexpr double kTauSeconds = 0.045;
    const double k = 1.0 - std::exp(-std::max(dtSeconds, 0.0) / kTauSeconds);
    applyAnimatedScale(now * std::pow(remaining, k));
    return true;
  }

  [[nodiscard]] bool hasZoomTarget() const noexcept { return targetPpt_ > 0.0; }

  [[nodiscard]] std::int32_t tickForX(int x) const noexcept {
    const double tick =
        (x - originX_ + scrollXExact_) / pixelsPerTick();
    return static_cast<std::int32_t>(std::clamp(std::round(tick), 0.0, static_cast<double>(span_)));
  }

  // Left-to-right ordering test that does not rely on two views rounding the same way: `a` is
  // strictly before `b` when a's tick is. Kept here so no view re-derives an off-by-one.
  [[nodiscard]] bool tickBefore(std::int32_t a, std::int32_t b) const noexcept { return a < b; }

 private:
  // Set the live scale to `ppt` and re-derive the scroll from the held anchor, exactly as `zoomAbout`
  // does — the anchor arithmetic is the same relation `xForTick` uses, so nothing drifts from the
  // painter while the scale animates.
  void applyAnimatedScale(double ppt) noexcept {
    setPixelsPerTick(ppt);
    scrollXExact_ = std::clamp(zoomAnchorTick_ * ppt - (zoomAnchorX_ - originX_), 0.0,
                               static_cast<double>(maxScrollX()));
    scrollX_ = static_cast<std::int32_t>(std::llround(scrollXExact_));
  }

  void clampScroll() noexcept {
    scrollX_ = std::clamp(scrollX_, 0, maxScrollX());
    scrollXExact_ = std::clamp(scrollXExact_, 0.0, static_cast<double>(maxScrollX()));
  }

  int originX_ = kTimelineOrigin;
  double pixelsPerTick_ = 0.0;  // 0 == fit
  // True when the scale came from a user's zoom or from the settings file; false when it was fitted.
  bool scaleChosen_ = false;
  std::int32_t span_ = 1;
  int fitSpan_ = 1;
  std::int32_t scrollX_ = 0;
  // `scrollX_` at full precision, kept in lockstep everywhere the scroll changes. Zooming keeps its
  // anchor exact through this field; see `zoomAbout`.
  double scrollXExact_ = 0.0;
  // The animated zoom's destination scale and the anchor held across the glide. `targetPpt_ <= 0`
  // means no glide is in flight.
  double targetPpt_ = 0.0;
  double zoomAnchorX_ = 0.0;
  double zoomAnchorTick_ = 0.0;
};

}  // namespace akseq::ui
