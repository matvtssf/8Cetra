#include "effect_lanes_view.h"

#include "akseq/loc/loc.h"

#include <QElapsedTimer>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QScrollBar>

#include <algorithm>
#include <string>

namespace akseq::ui {

namespace {

// One lane's height, and the gap between lanes. The Win32 shell used the same shape and its comment
// records why the gap matters: lanes are not a fixed grid, and a lane drawn over the one above it
// hides an effect entirely.
constexpr int kLaneHeight = 46;
constexpr int kLaneGap = 6;
constexpr int kLabelWidth = 132;
constexpr int kRulerHeight = 18;

int kindOrdinal(akseq::edit::EffectKind kind) { return static_cast<int>(kind); }

}  // namespace

EffectLanesView::EffectLanesView(QWidget* parent) : QAbstractScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  viewport()->setAutoFillBackground(false);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
}

void EffectLanesView::setTheme(const Theme& theme) {
  theme_ = theme;
  viewport()->update();
}

void EffectLanesView::setSequence(const akseq::codec::akao::Sequence* seq) {
  seq_ = seq;
  hasLanes_ = false;
  viewport()->update();
}

void EffectLanesView::setTrack(int track) {
  if (track_ == track) return;
  track_ = track;
  hasLanes_ = false;
  viewport()->update();
}

void EffectLanesView::setSharedScale(double pixelsPerTick, int scrollX) {
  sharedPpt_ = pixelsPerTick;
  sharedScrollX_ = scrollX;
  viewport()->update();
}

void EffectLanesView::setScale(const TimelineScale* scale) {
  scale_ = scale;
  applyScale();
}

void EffectLanesView::applyScale() {
  viewport()->update();
}

void EffectLanesView::setPlayheadTick(std::int32_t tick) {
  if (playheadTick_ == tick) return;
  playheadTick_ = tick;
  // One line over a cached lane body, so this is a repaint rather than a rebuild.
  viewport()->update();
}

void EffectLanesView::rebuildLanes() {
  lanes_.clear();
  hasLanes_ = true;
  if (seq_ == nullptr || track_ < 0 || track_ >= static_cast<int>(seq_->tracks.size())) return;

  // No velocity table: this front end has none yet, and the model is explicit that passing null means
  // "no velocity lane" rather than one drawn at a fictional 127.
  lanes_ = akseq::edit::effectLanes(*seq_, static_cast<std::uint8_t>(track_), nullptr);

  const int content = kRulerHeight + static_cast<int>(lanes_.size()) * (kLaneHeight + kLaneGap);
  const int avail = std::max(1, viewport()->height());
  verticalScrollBar()->setRange(0, std::max(0, content - avail));
  verticalScrollBar()->setPageStep(avail);
  verticalScrollBar()->setSingleStep(kLaneHeight);
}

void EffectLanesView::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  hasLanes_ = false;
  viewport()->update();
}

QColor EffectLanesView::laneColour(akseq::edit::EffectKind kind) const {
  // From the THEME, not literals. The values are byte-identical to the Win32 shell's per-kind colours —
  // what moved is only where they live. A colour a painter names itself is a colour the theme cannot
  // change, and that is the whole rule this shell's design system rests on; sixteen exceptions to it
  // (these nine plus the keyboard's five and the modulation modal's two) made the rule decorative.
  switch (kind) {
    case akseq::edit::EffectKind::Volume:       return theme_.effectVolume;
    case akseq::edit::EffectKind::Pan:          return theme_.effectPan;
    case akseq::edit::EffectKind::VibratoDepth: return theme_.effectVibrato;
    case akseq::edit::EffectKind::TremoloDepth: return theme_.effectTremolo;
    case akseq::edit::EffectKind::ReverbDepth:  return theme_.effectReverb;
    case akseq::edit::EffectKind::SampleOffset: return theme_.effectSampleOffset;
    case akseq::edit::EffectKind::Velocity:     return theme_.effectVelocity;
    case akseq::edit::EffectKind::PanLfo:       return theme_.effectPanLfo;
    // A kind this build does not know still draws in a DEFINED colour rather than an undefined one, so a
    // core that grows a kind does not produce invisible lanes in an older shell.
    default:                                    return theme_.effectUnknown;
  }
}

int EffectLanesView::xForTick(std::int32_t tick) const {
  if (scale_ != nullptr) return scale_->xForTick(tick);
  if (sharedPpt_ <= 0.0) return -1;
  return originX() + static_cast<int>(std::lround(static_cast<double>(tick) * sharedPpt_)) -
         sharedScrollX_;
}

int EffectLanesView::originX() const {
  // The shared left gutter, so a lane's tick 0 is at the same x as the notation's and the arrangement's.
  // "This view will also match the zoom of the current views" is only half of it: it has to match the
  // ORIGIN too, or the same tick is at two different x's and the playhead lands in two places.
  return scale_ != nullptr ? scale_->originX() : kLabelWidth;
}

void EffectLanesView::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();

  QPainter p(viewport());
  p.fillRect(event->rect(), theme_.paneBg);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.setFont(theme_.uiFont(-1));

  if (seq_ == nullptr) {
    p.setPen(theme_.textFaint);
    // Same sentence as the arrangement and notation panes' empty state: no song is open.
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }
  if (!hasLanes_) rebuildLanes();

  // The "nothing here" states are distinguished, because they mean different things: no track chosen
  // is a UI state, and a track that uses no effects is a fact about the song.
  if (track_ < 0) {
    p.setPen(theme_.textFaint);
    // The catalog's existing "select a track first" line, reused rather than duplicated: it is the
    // same instruction, and it already says where the selection is made.
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.track.none")));
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }
  if (lanes_.empty()) {
    p.setPen(theme_.textFaint);
    const QString noEffects = QString::fromStdString(
        akseq::loc::tr("lanes.none", {{"track", std::to_string(track_ + 1)}}));
    p.drawText(rect(), Qt::AlignCenter, noEffects);
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  const int scrollY = verticalScrollBar()->value();
  const int viewW = viewport()->width();

  // A ruler strip, so the lanes can be read against the notes above them.
  p.fillRect(QRect(0, 0, viewW, kRulerHeight), theme_.headerBg);
  p.setPen(theme_.border);
  p.drawLine(0, kRulerHeight - 1, viewW, kRulerHeight - 1);

  int y = kRulerHeight - scrollY;
  for (const auto& lane : lanes_) {
    const int origin = originX();
    const QRect band(origin, y, std::max(1, viewW - origin), kLaneHeight);
    if (band.bottom() < kRulerHeight || band.top() > viewport()->height()) {
      y += kLaneHeight + kLaneGap;
      continue;
    }

    const QColor ink = laneColour(lane.kind);

    // The band's surface and its top edge. The edge is what separates one lane from the next when a
    // lane is scrolled half out of view.
    p.fillRect(band, theme_.windowBg);
    p.setPen(theme_.border);
    p.drawLine(band.left(), band.top(), band.right(), band.top());

    // The lane's label, in the left column, so it is never drawn over the data. The name comes from
    // the core's `effectKindName` (a name for an AKAO effect, the same class of term as an opcode or
    // a register name), so it is NOT translated here: L-10 keeps those identifiers as they are.
    p.setPen(ink);
    p.drawText(QRect(metrics::kPad, y, origin - metrics::kPad * 2, kLaneHeight),
               Qt::AlignLeft | Qt::AlignVCenter,
               QString::fromLatin1(akseq::edit::effectKindName(lane.kind)));
    p.setPen(theme_.textFaint);
    // The one/many pair: `lanes.points.one` for a single breakpoint, `lanes.points` otherwise. The
    // count is passed as a substitution as well, so the sentence owns its own word order (L-2).
    const auto pointCount = lane.points.size();
    const QString pointCountLabel = QString::fromStdString(
        akseq::loc::trPlural("lanes.points", static_cast<long long>(pointCount),
                             {{"count", std::to_string(pointCount)}}));
    p.drawText(QRect(metrics::kPad, y, origin - metrics::kPad * 2, kLaneHeight),
               Qt::AlignLeft | Qt::AlignBottom, pointCountLabel);

    // Values are 0..127 for the AKAO effects; the velocity extension is 1..127 and the reverb is
    // 16-bit. A single scale keeps lanes comparable, and where a lane exceeds it the plot is clamped
    // rather than rescaled per lane — a lane that quietly changes scale is a lane that lies.
    constexpr double kValueMax = 127.0;
    const int pad = 6;
    const int plotTop = band.top() + pad;
    const int plotBottom = band.bottom() - pad;
    const int plotH = std::max(1, plotBottom - plotTop);
    const auto yForValue = [&](int value) {
      const double f = std::clamp(static_cast<double>(value) / kValueMax, 0.0, 1.0);
      return plotBottom - static_cast<int>(std::lround(f * plotH));
    };

    p.save();
    p.setClipRect(band.adjusted(1, 1, -1, -1));

    // A centre guide, so a pan lane's zero and a level lane's midpoint are readable without a grid.
    p.setPen(theme_.rowLine);
    const int midY = (plotTop + plotBottom) / 2;
    p.drawLine(band.left() + 1, midY, band.right() - 1, midY);

    // The panbrello band first, so the centre line is drawn on top of it. `banded` means at least one
    // point carries an LFO excursion; where it does not, low == high and the band is a zero-height
    // line, which is exactly the "no panbrello here" the model describes.
    if (lane.banded) {
      QPainterPath upper;
      QPainterPath lower;
      bool started = false;
      for (const auto& pt : lane.points) {
        const int x = xForTick(pt.tick);
        if (x < 0) continue;
        if (!started) {
          upper.moveTo(x, yForValue(pt.bandHigh));
          lower.moveTo(x, yForValue(pt.bandLow));
          started = true;
        } else {
          upper.lineTo(x, yForValue(pt.bandHigh));
          lower.lineTo(x, yForValue(pt.bandLow));
        }
      }
      if (started) {
        QPainterPath closed = upper;
        // Walk the lower edge backwards to close the band.
        for (auto it = lane.points.rbegin(); it != lane.points.rend(); ++it) {
          const int x = xForTick(it->tick);
          if (x >= 0) closed.lineTo(x, yForValue(it->bandLow));
        }
        p.setPen(Qt::NoPen);
        QColor fill = ink;
        fill.setAlpha(46);
        p.setBrush(fill);
        p.drawPath(closed);
      }
    }

    // The lane's own curve: straight segments between breakpoints, because that is what the value
    // actually does — the model states the curve once rather than re-deriving the player's per-frame
    // emission, which would be a second implementation of the same arithmetic.
    p.setPen(QPen(ink, 1.6));
    p.setBrush(Qt::NoBrush);
    QPainterPath curve;
    bool haveCurve = false;
    for (const auto& pt : lane.points) {
      const int x = xForTick(pt.tick);
      if (x < 0) continue;
      const int py = yForValue(pt.value);
      if (!haveCurve) {
        curve.moveTo(x, py);
        haveCurve = true;
      } else {
        curve.lineTo(x, py);
      }
    }
    if (haveCurve) p.drawPath(curve);

    // Breakpoint dots, so a lane with a single point is still visibly a value rather than an empty band.
    p.setPen(Qt::NoPen);
    p.setBrush(ink);
    for (const auto& pt : lane.points) {
      const int x = xForTick(pt.tick);
      if (x < 0) continue;
      if (lane.points.size() <= 64) p.drawEllipse(QPointF(x, yForValue(pt.value)), 2.0, 2.0);
    }

    p.restore();
    y += kLaneHeight + kLaneGap;
  }

  // The label column's right edge, drawn last so no lane paints over it.
  p.setPen(theme_.border);
  p.drawLine(originX() - 1, 0, originX() - 1, viewport()->height());

  // ---- the playhead, at the same tick and on the same axis as the two panes above ------------------
  //
  // The user asked for "a working indicator bar that spans the top and bottom pane". This view is the
  // bottom of the bottom pane, and the tick it uses is the tick the shell pushes to all three, so the bar
  // is one line down the whole editor rather than three lines that happen to agree.
  {
    const std::int32_t tick = playheadTick_;
    const int phx = xForTick(tick);
    if (phx >= originX() - 1 && phx <= viewport()->width()) {
      p.setPen(QPen(QColor(theme_.playhead.red(), theme_.playhead.green(), theme_.playhead.blue(), 70),
                    5));
      p.drawLine(phx, 0, phx, viewport()->height());
      p.setPen(QPen(theme_.playhead, 1.5));
      p.drawLine(phx, 0, phx, viewport()->height());
    }
  }

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

}  // namespace akseq::ui
