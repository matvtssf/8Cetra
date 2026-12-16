#include "effect_lanes_view.h"

#include "effect_names.h"  // the effect words the user reads (catalog), not the format identifiers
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
  // THE SNAP GUIDE NEEDS THE POINTER'S POSITION WITHOUT A BUTTON HELD, which is what tracking is for.
  viewport()->setMouseTracking(true);
  setMouseTracking(true);
}

void EffectLanesView::setTheme(const Theme& theme) {
  theme_ = theme;
  viewport()->update();
}

void EffectLanesView::setEffectNameFamily(akseq::edit::EffectNameFamily family) {
  if (nameFamily_ == family) return;
  nameFamily_ = family;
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

void EffectLanesView::setNoteVelocities(const akseq::edit::NoteVelocities* velocities) {
  if (velocities_ == velocities) return;
  velocities_ = velocities;
  // Rebuild rather than repaint: the Velocity lane appears or disappears with the table, so the lane
  // COUNT changes (the model reports no lane for a track with no non-default velocity).
  hasLanes_ = false;
  viewport()->update();
}

void EffectLanesView::rebuildLanes() {
  lanes_.clear();
  hasLanes_ = true;
  if (seq_ == nullptr || track_ < 0 || track_ >= static_cast<int>(seq_->tracks.size())) return;

  // The velocity table is the ONLY source of the Velocity lane (`edit/effect_lanes.h`): null means "this
  // front end has none", not "draw a fictional 127". The shell passes its table here once an IT import
  // has filled it (docs/138 §4.6).
  lanes_ = akseq::edit::effectLanes(*seq_, static_cast<std::uint8_t>(track_), velocities_);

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
  return theme_.effectColour(kind, Theme::EffectSegmentType::Set);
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

// THE INVERSE OF `xForTick`, from the same two numbers, so the guide line and the lanes cannot disagree about
// where a tick is.
std::int32_t EffectLanesView::tickForX(int x) const {
  if (scale_ != nullptr) return scale_->tickForX(x);
  if (sharedPpt_ <= 0.0) return 0;
  const double tick = static_cast<double>(x - originX() + sharedScrollX_) / sharedPpt_;
  return static_cast<std::int32_t>(std::max(0.0, tick + 0.5));
}

void EffectLanesView::setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure,
                                  double bpm) {
  const int nextTpb = std::max(1, ticksPerBeat);
  const int nextBeats = std::max(1, beatsPerMeasure);
  const double nextBpm = bpm > 0.0 ? bpm : 120.0;
  if (snapGrid_ == grid && snapTicksPerBeat_ == nextTpb &&
      snapBeatsPerMeasure_ == nextBeats && std::abs(snapBpm_ - nextBpm) < 1e-6) {
    return;
  }
  snapGrid_ = grid;
  snapTicksPerBeat_ = nextTpb;
  snapBeatsPerMeasure_ = nextBeats;
  snapBpm_ = nextBpm;
  if (!grid.enabled) snapGuideTick_ = -1;
  update();
}

void EffectLanesView::updateSnapGuide(int x) {
  if (!snapGrid_.enabled) {
    if (snapGuideTick_ != -1) {
      snapGuideTick_ = -1;
      update();
    }
    return;
  }
  const double ppt = scale_ != nullptr ? scale_->pixelsPerTick() : sharedPpt_;
  const std::int32_t raw = tickForX(x);
  const std::int32_t snapped =
      snapGrid_.snapTick(raw, snapTicksPerBeat_, snapBeatsPerMeasure_, snapBpm_, ppt);
  if (snapped == snapGuideTick_) return;
  snapGuideTick_ = snapped;
  update();
}

std::int32_t EffectLanesView::snapGuideForCheck(int x) {
  updateSnapGuide(x);
  return snapGuideTick_;
}

void EffectLanesView::mouseMoveEvent(QMouseEvent* event) {
  updateSnapGuide(event->position().toPoint().x());
  QWidget::mouseMoveEvent(event);
}

void EffectLanesView::leaveEvent(QEvent* event) {
  if (snapGuideTick_ != -1) {
    snapGuideTick_ = -1;
    update();
  }
  QWidget::leaveEvent(event);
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

    // The lane's label, in the left column, so it is never drawn over the data. The WORD comes from the
    // catalog through `effect_names.h`; the core's `effectKindName()` is the format identifier used by the
    // documentation and --report, not UI text (docs/21 Part III follow-up: these lanes read English).
    p.setPen(ink);
    p.drawText(QRect(metrics::kPad, y, origin - metrics::kPad * 2, kLaneHeight),
               Qt::AlignLeft | Qt::AlignVCenter,
               effectDisplayName(lane.kind, nameFamily_));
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
    const int midY = (plotTop + plotBottom) / 2;
    const bool isSwitch = akseq::edit::isSwitchEffect(lane.kind);
    const int yOn = plotTop + 4;
    const int yOff = plotBottom - 2;
    const bool isPitchWheel = (lane.kind == akseq::edit::EffectKind::PitchWheel);
    constexpr double kPitchWheelMax = 12.0;
    const auto yForValue = [&](int value) {
      if (isSwitch) return value > 0 ? yOn : yOff;
      if (isPitchWheel) {
        const double norm = std::clamp(static_cast<double>(value) / kPitchWheelMax, -1.0, 1.0);
        return midY - static_cast<int>(std::lround(norm * (plotH / 2.0)));
      }
      const double f = std::clamp(static_cast<double>(value) / kValueMax, 0.0, 1.0);
      return plotBottom - static_cast<int>(std::lround(f * plotH));
    };

    // Guide labels drawn in the left column so they are NEVER obscured by the envelope pane or fill:
    p.setFont(theme_.uiFont(-3, true));
    p.setPen(theme_.textFaint);
    const int leftGutterW = origin - metrics::kPad * 2;
    if (isSwitch) {
      p.drawText(QRect(metrics::kPad, yOn - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QString::fromStdString(akseq::loc::tr("effect.rack.on")));
      p.drawText(QRect(metrics::kPad, yOff - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QString::fromStdString(akseq::loc::tr("effect.rack.off")));
    } else if (isPitchWheel) {
      p.drawText(QRect(metrics::kPad, plotTop - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("+12st"));
      p.drawText(QRect(metrics::kPad, midY - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("0"));
      p.drawText(QRect(metrics::kPad, plotBottom - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("-12st"));
    } else {
      p.drawText(QRect(metrics::kPad, plotTop - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("127"));
      p.drawText(QRect(metrics::kPad, midY - 7, leftGutterW, 14),
                 Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("64"));
      p.drawText(QRect(metrics::kPad, plotBottom - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("0"));
    }
    p.setFont(theme_.uiFont(-1));

    p.save();
    p.setClipRect(band.adjusted(1, 1, -1, -1));

    if (isSwitch) {
      // Reference line at the off position:
      p.setPen(theme_.rowLine);
      p.drawLine(band.left() + 1, yOff, band.right() - 1, yOff);
    } else {
      // A centre guide, so a pan/pitch-wheel lane's zero and a level lane's midpoint are readable without a grid.
      p.setPen(theme_.rowLine);
      p.drawLine(band.left() + 1, midY, band.right() - 1, midY);
    }

    std::int32_t lastTick = 0;
    if (seq_ != nullptr) {
      if (track_ >= 0 && track_ < static_cast<int>(seq_->tracks.size())) {
        lastTick = seq_->tracks[track_].endTick;
      } else {
        for (const auto& trk : seq_->tracks) lastTick = std::max(lastTick, trk.endTick);
      }
    }
    if (!lane.points.empty() && lastTick < lane.points.back().tick) {
      lastTick = lane.points.back().tick;
    }

    // The panbrello band first, so the centre line is drawn on top of it.
    if (lane.banded && !lane.points.empty()) {
      QPainterPath upper;
      QPainterPath lower;
      const int x0 = xForTick(lane.points.front().tick);
      upper.moveTo(x0, yForValue(lane.points.front().bandHigh));
      lower.moveTo(x0, yForValue(lane.points.front().bandLow));

      for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
        const auto& ptA = lane.points[i];
        const auto& ptB = lane.points[i + 1];
        const int xB = xForTick(ptB.tick);
        if (ptA.fadeStart) {
          upper.lineTo(xB, yForValue(ptB.bandHigh));
          lower.lineTo(xB, yForValue(ptB.bandLow));
        } else {
          upper.lineTo(xB, yForValue(ptA.bandHigh));
          upper.lineTo(xB, yForValue(ptB.bandHigh));
          lower.lineTo(xB, yForValue(ptA.bandLow));
          lower.lineTo(xB, yForValue(ptB.bandLow));
        }
      }

      const auto& ptLast = lane.points.back();
      const int xEnd = xForTick(lastTick);
      if (xEnd > xForTick(ptLast.tick)) {
        upper.lineTo(xEnd, yForValue(ptLast.bandHigh));
        lower.lineTo(xEnd, yForValue(ptLast.bandLow));
      }

      QPainterPath closed = upper;
      closed.connectPath(lower.toReversed());
      p.setPen(Qt::NoPen);
      QColor fill = ink;
      fill.setAlpha(46);
      p.setBrush(fill);
      p.drawPath(closed);
    }

    // Switch envelope fill at bottom: for On segments, fill underneath the envelope down to the lane bottom.
    if (isSwitch && !lane.points.empty()) {
      QColor fill = ink;
      fill.setAlpha(46);
      if (lane.points.size() == 1) {
        if (lane.points.front().value > 0) {
          const int xA = xForTick(lane.points.front().tick);
          const int xEnd = std::max(xA, xForTick(lastTick));
          if (xEnd > xA) {
            p.fillRect(QRect(xA, yOn, xEnd - xA, plotBottom - yOn), fill);
          }
        }
      } else {
        for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
          if (lane.points[i].value > 0) {
            const int xA = xForTick(lane.points[i].tick);
            const int xB = xForTick(lane.points[i + 1].tick);
            if (xB > xA) {
              p.fillRect(QRect(xA, yOn, xB - xA, plotBottom - yOn), fill);
            }
          }
        }
        if (lane.points.back().value > 0) {
          const int xLast = xForTick(lane.points.back().tick);
          const int xEnd = xForTick(lastTick);
          if (xEnd > xLast) {
            p.fillRect(QRect(xLast, yOn, xEnd - xLast, plotBottom - yOn), fill);
          }
        }
      }
    }

    // Pitch Wheel bipolar fill: fill between the envelope and the ZERO line (midY), so positive
    // semitone glides fill upward and negative glides fill downward. That is what makes the ramp
    // read as "the pitch went from here to there" rather than as a level.
    if (isPitchWheel && lane.points.size() > 1) {
      QColor fill = ink;
      fill.setAlpha(46);
      p.setPen(Qt::NoPen);
      p.setBrush(fill);
      for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
        const auto& ptA = lane.points[i];
        const auto& ptB = lane.points[i + 1];
        const int xA = xForTick(ptA.tick);
        const int xB = xForTick(ptB.tick);
        if (xB <= xA) continue;
        const int yA = yForValue(ptA.value);
        const int yB = yForValue(ptB.value);
        if (ptA.fadeStart) {
          if ((yA < midY && yB > midY) || (yA > midY && yB < midY)) {
            const double frac = static_cast<double>(midY - yA) / static_cast<double>(yB - yA);
            const double xCross = static_cast<double>(xA) + frac * static_cast<double>(xB - xA);
            QPolygonF poly1;
            poly1 << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xCross, midY);
            p.drawPolygon(poly1);
            QPolygonF poly2;
            poly2 << QPointF(xCross, midY) << QPointF(xB, yB) << QPointF(xB, midY);
            p.drawPolygon(poly2);
          } else {
            QPolygonF poly;
            poly << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xB, yB) << QPointF(xB, midY);
            p.drawPolygon(poly);
          }
        } else {
          QPolygonF hold;
          hold << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xB, yA) << QPointF(xB, midY);
          p.drawPolygon(hold);
          if (yA != yB) {
            p.fillRect(QRectF(xB - 0.5, std::min(yA, yB), 1.5, std::abs(yA - yB)), fill);
          }
        }
      }
      // Hold the last value to the end of the track:
      if (!lane.points.empty()) {
        const int xLast = xForTick(lane.points.back().tick);
        const int xEnd = xForTick(lastTick);
        if (xEnd > xLast) {
          const int yLast = yForValue(lane.points.back().value);
          QPolygonF poly;
          poly << QPointF(xLast, midY) << QPointF(xLast, yLast) << QPointF(xEnd, yLast)
               << QPointF(xEnd, midY);
          p.drawPolygon(poly);
        }
      }
    }

    // The envelope segments:
    // - A fade continuously ramps diagonally between its start and target.
    // - A static set value holds straight horizontally (jump interpolation) until the next breakpoint.
    // - Distinct colors signify the action: fade out, fade in, and static set.
    const auto segColour = [&](const akseq::edit::EffectPoint& ptA,
                               const akseq::edit::EffectPoint& ptB) -> QColor {
      if (ptA.fadeStart) {
        if (ptB.value > ptA.value) {
          return theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn);
        } else if (ptB.value < ptA.value) {
          return theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
        }
      }
      return theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
    };

    // Draw faint 0 or off status line BEFORE the first effect is used, so no effect randomly starts:
    if (!akseq::edit::isDiscreteEffect(lane.kind) && lane.kind != akseq::edit::EffectKind::Velocity) {
      const auto defaultValForLane = [](akseq::edit::EffectKind kind, bool isSwitchEffect) -> int {
        if (isSwitchEffect) return 0;
        if (kind == akseq::edit::EffectKind::Pan || kind == akseq::edit::EffectKind::Crossfade) return 64;
        if (kind == akseq::edit::EffectKind::Volume) return 127;
        return 0;
      };

      const int defaultVal = defaultValForLane(lane.kind, isSwitch);
      const int yInit = yForValue(defaultVal);
      const int x0 = std::max(originX(), xForTick(0));

      QColor faintOff = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      faintOff.setAlpha(110);
      p.setPen(QPen(faintOff, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));

      if (lane.points.empty()) {
        const int xEnd = std::max(x0, xForTick(lastTick));
        if (xEnd > x0) p.drawLine(x0, yInit, xEnd, yInit);
      } else if (lane.points.front().tick > 0) {
        const int xFirst = xForTick(lane.points.front().tick);
        if (xFirst > x0) {
          p.drawLine(x0, yInit, xFirst, yInit);
          const int yFirst = yForValue(lane.points.front().value);
          if (yFirst != yInit) {
            const QColor stepCol = (lane.points.front().value > defaultVal)
                                       ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
                                       : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
            p.setPen(QPen(stepCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(xFirst, yInit, xFirst, yFirst);
          }
        }
      }
    }

    // THE ADSR RAIL IS DISCRETE (isDiscreteEffect): its points are the eight independent envelope registers,
    // and a line between an attack rate and a sustain level would draw an interpolation between different
    // parameters. The dots below still mark each command; only the connecting curve is suppressed.
    if (!akseq::edit::isDiscreteEffect(lane.kind)) {
      if (lane.points.size() == 1) {
        const auto& pt = lane.points.front();
        const int xA = xForTick(pt.tick);
        const int xEnd = std::max(xA, xForTick(lastTick));
        const int py = yForValue(pt.value);
        p.setPen(QPen(theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set), 2.2, Qt::SolidLine,
                      Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(xA, py, xEnd, py);
      } else if (lane.points.size() > 1) {
      for (std::size_t i = 0; i + 1 < lane.points.size(); ++i) {
        const auto& ptA = lane.points[i];
        const auto& ptB = lane.points[i + 1];
        const int xA = xForTick(ptA.tick);
        const int xB = xForTick(ptB.tick);
        const int yA = yForValue(ptA.value);
        const int yB = yForValue(ptB.value);

        if (ptA.fadeStart) {
          // Continuous ramp: bright neon for fade in, deep dark for fade out.
          QColor rampCol;
          if (ptB.value > ptA.value) {
            rampCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn);
          } else if (ptB.value < ptA.value) {
            rampCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
          } else {
            rampCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
          }
          p.setPen(QPen(rampCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p.drawLine(xA, yA, xB, yB);
        } else {
          // Static set value (hold node type): stays horizontal at set value.
          const QColor holdCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
          p.setPen(QPen(holdCol, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p.drawLine(xA, yA, xB, yA);

          // When a value change (jump/step) happens at xB:
          if (yA != yB) {
            const QColor stepCol = (ptB.value > ptA.value)
                ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
                : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
            p.setPen(QPen(stepCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(xB, yA, xB, yB);
          }
        }
      }

      // After the last breakpoint: value stays static to the end of the track.
      const auto& ptLast = lane.points.back();
      const int xLast = xForTick(ptLast.tick);
      const int xEnd = xForTick(lastTick);
      if (xEnd > xLast) {
        const int yLast = yForValue(ptLast.value);
        p.setPen(QPen(theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set), 2.0,
                      Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(xLast, yLast, xEnd, yLast);
      }
    }
    }

    // Breakpoint dots: distinct action colors and crisp node indicators.
    for (std::size_t i = 0; i < lane.points.size(); ++i) {
      const auto& pt = lane.points[i];
      const int x = xForTick(pt.tick);
      if (x < 0) continue;
      if (lane.points.size() <= 64 || isSwitch) {
        QColor dotCol;
        if (isSwitch) {
          dotCol = (pt.value > 0)
              ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
              : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
        } else if (pt.fadeStart && i + 1 < lane.points.size()) {
          dotCol = (lane.points[i + 1].value > pt.value)
              ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
              : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
        } else if (pt.fadeEnd && i > 0) {
          dotCol = (pt.value > lane.points[i - 1].value)
              ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
              : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
        } else if (i > 0 && lane.points[i - 1].value != pt.value) {
          dotCol = (pt.value > lane.points[i - 1].value)
              ? theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn)
              : theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
        } else {
          dotCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
        }
        p.setPen(QPen(theme_.windowBg, 1.0));
        p.setBrush(dotCol);
        p.drawEllipse(QPointF(x, yForValue(pt.value)), 3.0, 3.0);
      }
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

  // ---- THE SNAP GUIDE (the user, 2026-10-24) ----
  //
  // The line for the automation pane: drawn last, over the lanes and over the playhead highlight, at the grid line
  // nearest the pointer. Same `SnapGrid` as the two panes above, so all three lines agree by construction.
  if (snapGrid_.enabled && snapGuideTick_ >= 0) {
    const int x = xForTick(snapGuideTick_);
    if (x >= 0 && x < viewport()->width()) {
      QColor guide = theme_.accent;
      guide.setAlpha(150);
      p.setPen(QPen(guide, 1.0));
      p.drawLine(x, 0, x, viewport()->height());
      const QFontMetrics fm(theme_.uiFont(-1));
      const QString label = QString::number(snapGuideTick_);
      const int w = fm.horizontalAdvance(label) + 6;
      QRect tag(x + 1, 0, w, fm.height());
      if (tag.right() > viewport()->width()) tag.moveLeft(x - w - 1);
      p.fillRect(tag, theme_.accent);
      p.setPen(theme_.windowBg);
      p.setFont(theme_.uiFont(-1));
      p.drawText(tag, Qt::AlignCenter, label);
    }
  }

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

}  // namespace akseq::ui
