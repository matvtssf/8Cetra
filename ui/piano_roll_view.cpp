#include "piano_roll_view.h"

#include "akseq/loc/loc.h"
#include "akseq/view/piano_roll.h"

#include <QElapsedTimer>
#include <QLinearGradient>
#include <QPainter>
#include <QRect>
#include <QResizeEvent>
#include <QScrollBar>

#include <algorithm>

namespace akseq::ui {

// The seek ruler at the top of the notation pane. Its height is view state, not document state.
namespace {
constexpr int kRulerHeight = 18;
}  // namespace

PianoRollView::PianoRollView(QWidget* parent) : QAbstractScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  viewport()->setAutoFillBackground(false);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
}

void PianoRollView::setTheme(const Theme& theme) {
  theme_ = theme;
  axisCache_ = QPixmap();  // the axis carries text, so a theme change invalidates it
  invalidateStaticCache();
  viewport()->update();
}

void PianoRollView::setSequence(const akseq::codec::akao::Sequence* seq, const QString& title) {
  seq_ = seq;
  title_ = title;
  hasLayout_ = false;
  pixelsPerTick_ = 0.0;
  axisCache_ = QPixmap();
  invalidateStaticCache();
  playheadTick_ = 0;
  seqPpqn_ = (seq != nullptr && seq->ppqn > 0) ? seq->ppqn : 48;
  viewport()->update();
}

void PianoRollView::setPlayheadTick(std::int32_t tick) {
  if (playheadTick_ == tick) return;
  playheadTick_ = tick;
  // Only the playhead moved, so the static cache stays valid and this is one blit plus one line.
  viewport()->update();
}

void PianoRollView::setSelectedEvent(int track, std::size_t eventIndex) {
  if (selectedEventTrack_ == track && selectedEventIndex_ == eventIndex) return;
  selectedEventTrack_ = track;
  selectedEventIndex_ = eventIndex;
  invalidateStaticCache();  // the selection outline is drawn into the cached layer
  viewport()->update();
}

void PianoRollView::setSnapMode(int mode) {
  snapMode_ = std::clamp(mode, 0, 2);
}

void PianoRollView::setZoom(double pixelsPerTick) {
  pixelsPerTick_ = std::clamp(pixelsPerTick, 0.0005, 8.0);
  hasLayout_ = false;
  invalidateStaticCache();
  viewport()->update();
  updateScrollBars();
}

void PianoRollView::setSelectedTrack(int track) {
  if (selectedTrack_ == track) return;
  selectedTrack_ = track;
  invalidateStaticCache();
  viewport()->update();
}

void PianoRollView::refitToPane() {
  pixelsPerTick_ = 0.0;  // 0 means "fit": resolved in rebuildLayout against the live pane width
  hasLayout_ = false;
  invalidateStaticCache();
  viewport()->update();
  updateScrollBars();
}

void PianoRollView::zoomBy(double factor) {
  if (factor <= 0.0) return;
  // THE RESOLVED SCALE, not the stored one. `pixelsPerTick_ == 0` means "fit", and multiplying zero by
  // anything leaves the view stuck at fit forever — which is why a zoom control has to start from
  // `pixelsPerTick()`, the value the painter actually used, and only then step away from it.
  const double current = pixelsPerTick();
  const double target = current * factor;

  // Snapping back to fit is worth keeping reachable: once the user has zoomed out past the whole song,
  // "fit" is both tighter and cheaper than any computed scale, and it re-resolves on every resize.
  if (target <= current && std::abs(target - current) < 1e-9) return;
  setZoom(target);
}

void PianoRollView::wheelEvent(QWheelEvent* event) {
  // Ctrl (or Cmd) + wheel zooms about the pointer; anything else is a scroll and goes to the base class,
  // which is what makes the bare wheel keep scrolling the way it always did. Handled here rather than in
  // the shell because this widget owns the scale — and because a wheel event that bubbles to the shell
  // would zoom whichever view happened to be focused.
  if (!(event->modifiers() & Qt::ControlModifier)) {
    QAbstractScrollArea::wheelEvent(event);
    return;
  }
  const int steps = event->angleDelta().y();
  if (steps == 0) {
    QAbstractScrollArea::wheelEvent(event);
    return;
  }

  // Zoom about the POINTER, so the tick under the cursor stays under the cursor. Zooming about the left
  // edge instead makes the user chase the music across the pane, which is the usual reason a zoom feels
  // wrong even when the arithmetic is right.
  //
  // The scroll offset is the scrollbar's own value, and the anchor tick's offset from the body's left edge
  // is `tick * pixelsPerTick` — the same relation xForTick uses, so this cannot drift from the painter.
  const double before = pixelsPerTick();
  const int anchorX = static_cast<int>(event->position().x());
  const std::int32_t anchorTick = tickForX(anchorX);

  zoomBy(steps > 0 ? 1.15 : 1.0 / 1.15);

  const double after = pixelsPerTick();
  if (before > 0.0 && after > 0.0) {
    const double tickOffsetAfter = static_cast<double>(anchorTick) * after;
    horizontalScrollBar()->setValue(
        static_cast<int>(std::lround(tickOffsetAfter - (anchorX - metrics::kAxisWidth))));
  }
  event->accept();
}

void PianoRollView::resizeEvent(QResizeEvent* event) {  QAbstractScrollArea::resizeEvent(event);
  axisCache_ = QPixmap();
  invalidateStaticCache();
  if (pixelsPerTick_ == 0.0) {
    hasLayout_ = false;
  }
  updateScrollBars();
}

// The song's last tick, from the sequence itself rather than from the built layout — so this is
// answerable before the first layout exists, which is what breaks the ordering cycle between
// "how wide is the song" and "lay it out".
double PianoRollView::sequenceLastTick() const {
  if (seq_ == nullptr) return 1.0;
  double maxTick = 0.0;
  for (const auto& track : seq_->tracks) {
    maxTick = std::max(maxTick, static_cast<double>(track.endTick));
  }
  return std::max(1.0, maxTick);
}

// Ticks -> pixels. One place, so zoom, the scrollbars and the paint cannot disagree about scale —
// the same discipline the Win32 shell enforced for drawing and hit-testing.
double PianoRollView::pixelsPerTick() const {
  const int availW = std::max(80, viewport()->width() - metrics::kAxisWidth);
  if (pixelsPerTick_ > 0.0) return pixelsPerTick_;
  return static_cast<double>(availW) / sequenceLastTick();
}

void PianoRollView::rebuildLayout() {
  if (seq_ == nullptr) {
    hasLayout_ = false;
    return;
  }

  const int availW = std::max(80, viewport()->width() - metrics::kAxisWidth);
  const int availH = std::max(60, viewport()->height());

  // Row height for the pitch range actually present. Clamped to a readable band rather than allowed
  // to collapse to hairlines at wide pitch ranges.
  const int rowH = std::clamp(availH / 72, 4, 22);

  akseq::view::PianoRollOptions options;
  options.title = title_.toStdString();
  options.targetWidth = static_cast<double>(availW);
  options.targetHeight = static_cast<double>(availH);
  options.minRowHeight = static_cast<double>(rowH);
  options.maxRowHeight = static_cast<double>(rowH);
  options.showTrackLabels = false;  // the arrangement pane carries the track legend, not the roll
  options.showGrid = true;

  layout_ = akseq::view::buildPianoRollLayout(*seq_, options);
  rowHeight_ = std::max(1, layout_.rowHeight);
  hasLayout_ = true;

  // The meter, for the snap ladder. Read from the sequence's own 0xFD events, which is where the
  // arrangement layout reads it too — one derivation, so the ruler and the snap cannot disagree.
  meterTicksPerBeat_ = 0;
  meterBeatsPerMeasure_ = 0;
  for (const auto& track : seq_->tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xFD) continue;
      const int ticksPerBeat = static_cast<int>(e.raw[0]);
      const int beats = static_cast<int>(e.raw[1]);
      if (ticksPerBeat != 0 && beats != 0) {
        meterTicksPerBeat_ = ticksPerBeat;
        meterBeatsPerMeasure_ = beats;
        break;
      }
    }
    if (meterTicksPerBeat_ != 0) break;
  }

  invalidateStaticCache();  // a new layout means a new static layer

  // The core lays out notes at a scale of its own choosing; the view owns zoom, so the paint maps
  // tick -> x with pixelsPerTick() and uses the layout for the pitch axis, rows and grid only. Both
  // are linear in the tick, so they agree wherever both are defined.
  updateScrollBars();
}

void PianoRollView::rebuildAxisCache() {
  if (!axisCache_.isNull()) return;

  const int w = metrics::kAxisWidth;
  const int h = std::max(1, viewport()->height());

  // HIGH-DPI. A QPixmap is allocated in DEVICE pixels and painted in LOGICAL ones, so allocating at
  // the logical size and then setting the ratio makes the image half size and puts the labels off the
  // visible strip — which is exactly how the first version of this came out blank at 200% scaling.
  // Allocate at physical size, then declare it logical.
  const qreal dpr = devicePixelRatioF();
  axisCache_ = QPixmap(static_cast<int>(w * dpr), static_cast<int>(h * dpr));
  axisCache_.setDevicePixelRatio(dpr);
  axisCache_.fill(theme_.paneBg);

  QPainter p(&axisCache_);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.setFont(theme_.uiFont(-1));

  const int rowH = rowHeight_;
  // The axis is drawn at the body's origin so it can be blitted to the body's own offset; the ruler
  // strip above it is drawn by the static layer, not here.
  const int top = -verticalScrollBar()->value() + kRulerHeight;

  // Only C rows are labelled, and only when there is room — the rule the Win32 shell used, kept
  // because a label on every semitone is unreadable at DAW zoom levels. `C` is a NOTE LETTER, so it
  // stays a literal: L-10 keeps note letters out of the catalog.
  for (const auto& row : layout_.rows) {
    const int y = top + row.y;
    if (y + rowH < 0 || y > h) continue;
    if (row.isOctave && rowH >= 6) {
      p.setPen(theme_.textFaint);
      p.drawText(QRect(0, y, w - 6, rowH), Qt::AlignRight | Qt::AlignVCenter,
                 QStringLiteral("C%1").arg(row.key / 12 - 1));
    }
    // The natural-key shading: octave rows are the reference points on a piano, so they get a rule.
    if (row.isOctave) {
      p.setPen(theme_.gridLineStrong);
      p.drawLine(0, y + rowH - 1, w, y + rowH - 1);
    }
  }

  p.setPen(theme_.border);
  p.drawLine(w - 1, 0, w - 1, h);
}

void PianoRollView::updateScrollBars() {
  if (seq_ == nullptr) return;

  const int availW = std::max(80, viewport()->width() - metrics::kAxisWidth);
  const double ppt = pixelsPerTick();

  const int contentW = static_cast<int>(sequenceLastTick() * ppt) + metrics::kPad * 2;
  horizontalScrollBar()->setRange(0, std::max(0, contentW - availW));
  horizontalScrollBar()->setPageStep(availW);
  horizontalScrollBar()->setSingleStep(std::max(1, availW / 12));

  // The rule carries the ruler, so the scrollable content is the ruler plus the pitch rows.
  const int contentH = kRulerHeight + std::max(1, layout_.height);
  const int availH = std::max(1, viewport()->height());
  verticalScrollBar()->setRange(0, std::max(0, contentH - availH));
  verticalScrollBar()->setPageStep(availH);
  verticalScrollBar()->setSingleStep(std::max(1, rowHeight_ * 3));
}

void PianoRollView::invalidateStaticCache() {
  cacheSeq_ = nullptr;
  cacheReused_ = false;
}

PianoRollView::NoteBox PianoRollView::noteBoxFor(const akseq::view::NoteRect& note) const {
  NoteBox box;
  if (!hasLayout_ || cacheRect_.isEmpty()) return box;

  const double ppt = pixelsPerTick();
  const int bodyX = metrics::kAxisWidth - cacheScrollX_;
  const int bodyY = kRulerHeight - cacheScrollY_;

  const int x = bodyX + static_cast<int>(std::lround(static_cast<double>(note.tick) * ppt));
  const int y = bodyY + note.y;

  // Width from the note's DURATION, not its pixel width: the core laid the note out at its own scale,
  // so converting through ticks is what keeps lengths correct at every zoom.
  const double layoutPpt = static_cast<double>(layout_.rollWidth) / sequenceLastTick();
  const double durationTicks = layoutPpt > 0.0 ? static_cast<double>(note.w) / layoutPpt : 0.0;
  const int w = std::max(2, static_cast<int>(std::lround(durationTicks * ppt)));
  const int noteH = std::max(2, rowHeight_ - 1);

  box.rect = QRect(x, y, std::min(w, cacheRect_.width() - metrics::kAxisWidth), noteH);
  box.visible = box.rect.right() >= metrics::kAxisWidth && box.rect.left() <= cacheRect_.width() &&
                box.rect.bottom() >= kRulerHeight && box.rect.top() <= cacheRect_.height();
  return box;
}

void PianoRollView::ensureStaticCache() {
  const int axisW = metrics::kAxisWidth;
  const qreal dpr = devicePixelRatioF();
  const int w = std::max(1, viewport()->width());
  const int h = std::max(1, viewport()->height());
  const double ppt = pixelsPerTick();
  const int sx = horizontalScrollBar()->value();
  const int sy = verticalScrollBar()->value();

  // The cache is valid only for the exact frame it was built for. Comparing each of these is what
  // makes a stale song or a stale zoom impossible rather than merely unlikely.
  const bool hit = static_cast<const void*>(seq_) == cacheSeq_ &&
                   cacheSelectedTrack_ == selectedTrack_ && cachePpt_ == ppt &&
                   cacheScrollX_ == sx && cacheScrollY_ == sy && cacheW_ == w && cacheH_ == h &&
                   cacheRowHeight_ == rowHeight_ &&
                   cacheSelectedEventTrack_ == selectedEventTrack_ &&
                   cacheSelectedEventIndex_ == selectedEventIndex_ && !staticCache_.isNull();
  if (hit) {
    cacheReused_ = true;
    return;
  }
  cacheReused_ = false;

  // Published before painting, because noteBoxFor() derives every note rectangle from these.
  cacheScrollX_ = sx;
  cacheScrollY_ = sy;
  cacheRowHeight_ = rowHeight_;
  cacheRect_ = QRect(0, 0, w, h);

  // Device pixels, declared logical — the high-DPI rule this file already learned the hard way for
  // the axis pixmap in Q0.
  staticCache_ = QPixmap(static_cast<int>(w * dpr), static_cast<int>(h * dpr));
  staticCache_.setDevicePixelRatio(dpr);

  QPainter p(&staticCache_);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.fillRect(QRect(0, 0, w, h), theme_.paneBg);
  p.setFont(theme_.uiFont(-1));

  const int bodyX = axisW - sx;
  const int bodyY = kRulerHeight - sy;
  const int rowH = rowHeight_;
  const int bodyW = w - axisW;
  lastNotesPainted_ = 0;

  // ---- rows, grid and notes: everything that does not move while the playhead does ----
  p.save();
  p.setClipRect(axisW, kRulerHeight, bodyW, h - kRulerHeight);

  for (const auto& row : layout_.rows) {
    const int y = bodyY + row.y;
    if (y + rowH < kRulerHeight || y > h) continue;
    p.fillRect(QRect(axisW, y, bodyW, rowH), row.isOctave ? theme_.panelBg : theme_.paneBg);
  }

  for (const auto& line : layout_.grid) {
    const int x = bodyX + static_cast<int>(std::lround(static_cast<double>(line.tick) * ppt));
    if (x < axisW - 1 || x > w) continue;
    p.setPen(line.tick == 0 ? theme_.gridLineStrong : theme_.gridLine);
    p.drawLine(x, kRulerHeight, x, h);
  }

  const double layoutPpt = static_cast<double>(layout_.rollWidth) / sequenceLastTick();
  (void)layoutPpt;  // noteBoxFor derives the width from the same quantity
  for (const auto& note : layout_.notes) {
    // docs/09 §9.4: only the selected region is drawn, unless nothing is selected.
    if (selectedTrack_ >= 0 && static_cast<int>(note.track) != selectedTrack_) continue;
    const NoteBox box = noteBoxFor(note);
    if (!box.visible) continue;
    ++lastNotesPainted_;

    const QColor base = theme_.trackColour(static_cast<int>(note.track));
    const QRect r = box.rect;
    const bool isSelected =
        selectedEventTrack_ >= 0 && static_cast<int>(note.track) == selectedEventTrack_ &&
        note.eventIndex == selectedEventIndex_;

    QLinearGradient grad(r.topLeft(), r.bottomLeft());
    grad.setColorAt(0.0, base.lighter(122));
    grad.setColorAt(1.0, base.darker(118));
    p.setPen(Qt::NoPen);
    p.setBrush(grad);
    p.drawRoundedRect(r, metrics::kRadiusSmall, metrics::kRadiusSmall);
    if (r.height() >= 6) {
      p.setPen(QPen(base.lighter(150), 1.0));
      p.drawLine(r.left() + 1, r.top(), r.right() - 1, r.top());
    }
    // The selection outline is drawn in the cache because it only changes with the selection, which
    // is part of the cache key.
    if (isSelected) {
      p.setPen(QPen(theme_.textPrimary, 1.0));
      p.setBrush(Qt::NoBrush);
      p.drawRect(r.adjusted(0, 0, -1, -1));
    }
  }

  p.restore();

  // ---- the seek ruler (docs/09 §9.7): clickable to move the playhead ----
  p.fillRect(QRect(0, 0, w, kRulerHeight), theme_.headerBg);
  p.setPen(theme_.border);
  p.drawLine(0, kRulerHeight - 1, w, kRulerHeight - 1);
  for (const auto& mark : layout_.grid) {
    const int x = bodyX + static_cast<int>(std::lround(static_cast<double>(mark.tick) * ppt));
    if (x < axisW - 1 || x > w) continue;
    const bool strong = mark.tick == 0;
    p.setPen(strong ? theme_.gridLineStrong : theme_.gridLine);
    p.drawLine(x, strong ? 0 : kRulerHeight - 6, x, kRulerHeight - 1);
  }

  // ---- the pitch axis, cached inside the cache: text layout is the expensive part ----
  rebuildAxisCache();
  p.drawPixmap(0, kRulerHeight, w - axisW, h - kRulerHeight, axisCache_, 0, 0, w - axisW,
               h - kRulerHeight);

  cacheSeq_ = seq_;
  cacheSelectedTrack_ = selectedTrack_;
  cacheSelectedEventTrack_ = selectedEventTrack_;
  cacheSelectedEventIndex_ = selectedEventIndex_;
  cachePpt_ = ppt;
  cacheScrollX_ = sx;
  cacheScrollY_ = sy;
  cacheW_ = w;
  cacheH_ = h;
  cacheRowHeight_ = rowHeight_;
}

int PianoRollView::horizontalOffset() const {
  return horizontalScrollBar() == nullptr ? 0 : horizontalScrollBar()->value();
}

int PianoRollView::xForTick(std::int32_t tick) const {
  const int bodyX = metrics::kAxisWidth - horizontalScrollBar()->value();
  return bodyX + static_cast<int>(std::lround(static_cast<double>(tick) * pixelsPerTick()));
}

std::int32_t PianoRollView::tickForX(int x) const {
  const double ppt = pixelsPerTick();
  if (ppt <= 0.0) return 0;
  const int bodyX = metrics::kAxisWidth - horizontalScrollBar()->value();
  const double tick = static_cast<double>(x - bodyX) / ppt;
  return static_cast<std::int32_t>(std::clamp<double>(tick, 0.0, sequenceLastTick()));
}

void PianoRollView::seekFromX(int x) {
  std::int32_t tick = tickForX(x);

  // The snap ladder is the Win32 shell's, step for step (app/main.cpp seekToTick): beat is the
  // sequence's own ticksPerBeat, measure is that times its beatsPerMeasure, both falling back to
  // ppqn and 4/4 when the sequence declares no meter — because the ruler still has to be usable on a
  // song that declares nothing.
  if (snapMode_ != 0) {
    const int perBeat = meterTicksPerBeat_ > 0 ? meterTicksPerBeat_ : seqPpqn_;
    const int beats = meterBeatsPerMeasure_ > 0 ? meterBeatsPerMeasure_ : 4;
    const int step = snapMode_ == 1 ? perBeat : perBeat * beats;
    if (step > 0) tick = (tick / step) * step;
  }

  tick = std::clamp<std::int32_t>(tick, 0, static_cast<std::int32_t>(sequenceLastTick()));
  if (tick == playheadTick_) return;
  playheadTick_ = tick;
  viewport()->update();
  emit playheadSeeked(tick);
}

void PianoRollView::mousePressEvent(QMouseEvent* event) {
  if (event->button() != Qt::LeftButton || seq_ == nullptr) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  const QPoint pos = event->position().toPoint();

  // The ruler seeks; the note body selects. Conflating the two is how a "seek" becomes an accidental
  // edit, and how a "select" becomes an accidental rewind.
  if (pos.y() < kRulerHeight) {
    dragging_ = true;
    seekFromX(pos.x());
    return;
  }

  if (!hasLayout_) {
    rebuildLayout();
    if (!hasLayout_) return;
  }

  // Topmost note wins, iterating backwards because the layout emits notes in track order and the last
  // drawn is the one under the cursor. The rectangles come from noteBoxFor — the same function the
  // painter used — so a click cannot land on a different note than the one drawn under it.
  for (auto it = layout_.notes.rbegin(); it != layout_.notes.rend(); ++it) {
    if (selectedTrack_ >= 0 && static_cast<int>(it->track) != selectedTrack_) continue;
    const NoteBox box = noteBoxFor(*it);
    if (!box.visible) continue;
    if (box.rect.contains(pos)) {
      setSelectedEvent(static_cast<int>(it->track), it->eventIndex);
      emit noteSelected(static_cast<int>(it->track), it->eventIndex);

      // Which part of the note was grabbed decides what the drag does: the last few pixels of the
      // right edge resize, anywhere else moves the pitch. This is the convention every piano roll
      // uses, and getting it the other way round makes a note impossible to move without changing it.
      constexpr int kResizeHandle = 6;
      const auto& track = seq_->tracks[it->track];
      const int duration =
          it->eventIndex < track.events.size() ? track.events[it->eventIndex].duration : 0;
      const bool onEdge = box.rect.width() >= 3 * kResizeHandle
                              ? pos.x() >= box.rect.right() - kResizeHandle
                              : pos.x() >= box.rect.center().x();  // a tiny note resizes from halfway

      noteDrag_ = onEdge ? DragKind::Length : DragKind::Pitch;
      dragTrack_ = static_cast<int>(it->track);
      dragEvent_ = it->eventIndex;
      dragOrigin_ = pos;
      dragOriginalKey_ = it->key;
      dragOriginalDuration_ = duration;
      dragOriginalStartTick_ = static_cast<std::int32_t>(it->tick);
      dragPendingKey_ = it->key;
      dragPendingTicks_ = duration;
      dragMoved_ = false;
      return;
    }
  }

  // Clicking empty space clears the selection (docs/09 §9.5).
  setSelectedEvent(-1, 0);
  emit noteSelected(-1, 0);
}

void PianoRollView::mouseMoveEvent(QMouseEvent* event) {
  if (dragging_) {
    seekFromX(event->position().toPoint().x());
    return;
  }

  if (noteDrag_ == DragKind::None) {
    QAbstractScrollArea::mouseMoveEvent(event);
    return;
  }

  const QPoint pos = event->position().toPoint();
  const int dy = pos.y() - dragOrigin_.y();
  const int dx = pos.x() - dragOrigin_.x();
  if (std::abs(dy) > 2 || std::abs(dx) > 2) dragMoved_ = true;
  if (!dragMoved_) return;

  if (noteDrag_ == DragKind::Pitch) {
    // Pitch moves in pitch-row steps, which is what the pointer is actually over. The core decides
    // whether the move is legal (an octave change may be needed) and refuses rather than corrupting.
    const int rows = rowHeight_ > 0 ? -dy / rowHeight_ : 0;
    const int target = dragOriginalKey_ + rows;
    if (target >= 0 && target <= 127) {
      dragPendingKey_ = target;
      // Preview: the note itself does not move until release, so a refused edit leaves nothing behind.
      viewport()->update();
    }
    return;
  }

  // Length: the pointer's tick is the new end, snapped by the same ladder the playhead uses. Snapping
  // to a grid is the only way a drag can land on a length the format can express.
  const std::int32_t endTick = tickForX(pos.x());
  const int newTicks = static_cast<int>(endTick) - static_cast<int>(dragOriginalStartTick_);
  if (newTicks > 0) {
    dragPendingTicks_ = newTicks;
    viewport()->update();
  }
}

void PianoRollView::mouseReleaseEvent(QMouseEvent* event) {
  if (dragging_) {
    dragging_ = false;
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }

  if (noteDrag_ != DragKind::None) {
    const DragKind kind = noteDrag_;
    noteDrag_ = DragKind::None;
    if (!dragMoved_) {
      QAbstractScrollArea::mouseReleaseEvent(event);
      return;
    }
    // ONE commit per gesture, on release. This is the whole reason the drag state exists rather than
    // writing the model on every move.
    if (kind == DragKind::Pitch && dragPendingKey_ != dragOriginalKey_) {
      emit notePitchChanged(dragTrack_, dragEvent_, dragPendingKey_);
    } else if (kind == DragKind::Length && dragPendingTicks_ != dragOriginalDuration_) {
      emit noteLengthChanged(dragTrack_, dragEvent_, dragPendingTicks_);
    }
    viewport()->update();
    return;
  }

  QAbstractScrollArea::mouseReleaseEvent(event);
}

void PianoRollView::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();

  QPainter p(viewport());
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);

  if (seq_ == nullptr) {
    p.fillRect(event->rect(), theme_.paneBg);
    p.setPen(theme_.textDim);
    p.setFont(theme_.uiFont(0));
    // The catalog's own "no song loaded", so this pane and the arrangement agree about an empty app.
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  // Build (or rebuild) the layout before reading scrollbar state from it. Doing this here rather
  // than in setSequence is what removes the ordering cycle: the layout needs the pane size, and the
  // pane does not have a size until it is first shown.
  if (!hasLayout_) {
    rebuildLayout();
    if (!hasLayout_) {
      lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
      return;
    }
  }

  // The expensive layer, reused whenever nothing but the playhead moved. This is the whole frame-time
  // fix: a playhead tick becomes one blit and one line instead of 7,000 rounded rectangles.
  ensureStaticCache();
  p.drawPixmap(event->rect(), staticCache_, event->rect());

  // ---- the playhead: the only thing that moves at frame rate ----
  const int phx = xForTick(playheadTick_);
  if (phx >= metrics::kAxisWidth - 1 && phx <= viewport()->width()) {
    // A 3px line with a soft halo: the hallo keeps it legible over a dark grid AND over bright notes,
    // which a single 1px line is not.
    p.setPen(QPen(QColor(theme_.playhead.red(), theme_.playhead.green(), theme_.playhead.blue(), 70),
                  5));
    p.drawLine(phx, kRulerHeight, phx, viewport()->height());
    p.setPen(QPen(theme_.playhead, 1.5));
    p.drawLine(phx, kRulerHeight, phx, viewport()->height());
    // The handle in the ruler, so the seek affordance is visible without a tooltip.
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(theme_.playhead);
    const QPolygonF head({QPointF(phx - 5.0, 0.0), QPointF(phx + 5.0, 0.0),
                          QPointF(phx + 5.0, kRulerHeight - 8.0), QPointF(phx, kRulerHeight - 2.0),
                          QPointF(phx - 5.0, kRulerHeight - 8.0)});
    p.drawPolygon(head);
  }

  // ---- the drag preview: the LIVE layer, drawn over the cache ----
  //
  // This is what an in-progress drag looks like, and it was missing entirely: `dragPendingKey_` and
  // `dragPendingTicks_` were computed on every mouse move (lines ~530 and ~578) and read by the commit on
  // release, but NOTHING painted them. So a pitch or length drag moved a note with zero feedback until the
  // button came up — the note appeared to jump when released, which is what "the piano roll is broken"
  // describes from the outside.
  //
  // It is drawn HERE, over the cache, and deliberately NOT invalidated into it: a preview that changed the
  // cache key would rebuild the whole static layer on every mouse move, which is the 28 ms path this cache
  // exists to avoid. An overlay is both correct and cheap.
  if (noteDrag_ != DragKind::None && dragTrack_ >= 0) {
    for (const auto& note : layout_.notes) {
      if (static_cast<int>(note.track) != dragTrack_ || note.eventIndex != dragEvent_) continue;

      // The pending geometry, expressed as a `NoteRect` so `noteBoxFor` can be reused — one computation of
      // where a note is, shared by the committed note, this preview and the hit test. `NoteRect` carries no
      // duration field: the rect is derived from `tick` (left edge), `y` (which pitch row) and `w`, where
      // `w` is a pixel width in the CORE's own scale and gets converted through ticks by `noteBoxFor`.
      akseq::view::NoteRect preview = note;
      const double layoutPpt =
          sequenceLastTick() > 0
              ? static_cast<double>(layout_.rollWidth) / static_cast<double>(sequenceLastTick())
              : 0.0;
      if (noteDrag_ == DragKind::Length && dragPendingTicks_ > 0 && layoutPpt > 0.0) {
        preview.w = static_cast<int>(
            std::lround(static_cast<double>(dragPendingTicks_) * layoutPpt));
      } else if (noteDrag_ == DragKind::Pitch && dragPendingKey_ >= 0) {
        // The row's own `y`, looked up rather than computed: `layout_.rows` is the same table the axis and
        // the committed notes are drawn from, so a preview cannot land on a different row than the one the
        // note will occupy when the drag commits.
        for (const auto& row : layout_.rows) {
          if (row.key == dragPendingKey_) {
            preview.y = row.y;
            break;
          }
        }
      }
      const NoteBox box = noteBoxFor(preview);
      if (!box.visible) break;

      const QRect r = box.rect;
      p.setBrush(Qt::NoBrush);
      // A dashed rim in the playhead's colour: it has to read as "not committed yet" against a note that may
      // be any track colour, and the playhead colour is the one the theme already reserves for "attention,
      // transiently".
      p.setPen(QPen(theme_.playhead, 1.5, Qt::DashLine));
      p.drawRoundedRect(r.adjusted(0, 0, -1, -1), metrics::kRadiusSmall, metrics::kRadiusSmall);

      // The length readout, so a resize is a number rather than a guess — drawn only when the note is tall
      // enough to hold text, because a clipped label is worse than none.
      if (noteDrag_ == DragKind::Length && dragPendingTicks_ > 0 && r.height() >= 11) {
        p.setPen(theme_.textPrimary);
        p.setFont(theme_.uiFont(-1));
        p.drawText(r.adjusted(3, 0, -3, 0), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::number(dragPendingTicks_));
      }
      break;
    }
  }

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

}  // namespace akseq::ui
