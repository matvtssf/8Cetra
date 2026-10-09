#include "arrangement_view.h"

#include "akseq/loc/loc.h"

#include <QElapsedTimer>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>

#include <algorithm>
#include <string>

namespace akseq::ui {

namespace {
constexpr int kRulerHeight = 22;
// The label column. The core's default is 92 (the channel number alone); the Win32 shell widened it
// to 240 to carry an instrument name too. 132 keeps the number, the mute/solo badges and a truncated
// name, and gives the region blocks the space instead — at 875 logical pixels of window the blocks
// are the point of this pane, and a 240px label column was taking a quarter of it.
constexpr int kLabelWidth = 132;
// The whole song is squeezed into this many pixels for the region blocks. A fixed width is what makes
// the blocks a "zoomed-out summary" rather than a second scrollable view.
constexpr int kBlockWidth = 1400;
// The per-track control rail: level bar, then the M and S badges. Kept against the block rather than
// pinned to the window's right edge, so a wide window grows the blocks instead of the empty gap.
constexpr int kControlRail = 150;
}  // namespace

ArrangementView::ArrangementView(QWidget* parent) : QAbstractScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  viewport()->setAutoFillBackground(false);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
  setMouseTracking(false);
}

void ArrangementView::setTheme(const Theme& theme) {
  theme_ = theme;
  viewport()->update();
}

void ArrangementView::setSequence(const akseq::codec::akao::Sequence* seq) {
  seq_ = seq;
  hasLayout_ = false;
  selectedTrack_ = -1;
  viewport()->update();
  updateScrollBars();
}

void ArrangementView::setSelectedTrack(int track) {
  if (selectedTrack_ == track) return;
  selectedTrack_ = track;
  viewport()->update();
}

void ArrangementView::setMuteSolo(std::uint64_t mutedMask, std::uint64_t soloMask) {
  mutedMask_ = mutedMask;
  soloMask_ = soloMask;
  viewport()->update();
}

void ArrangementView::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  updateScrollBars();
}

void ArrangementView::rebuildLayout() {
  if (seq_ == nullptr) {
    hasLayout_ = false;
    return;
  }

  akseq::view::SongLayoutOptions options;
  options.labelWidth = kLabelWidth;
  // 17px of block inside a 26px row. The block height is derived from the row height (rowHeight - 5),
  // so a 34px row made every region block a ~29px slab in which the blips — 1.5px tall chords — read
  // as solid bars rather than as texture. The 9px gap between rows is what makes each block read as a
  // separate CLIP, which is the whole idiom this pane is imitating; with a 2px gap the 24 rows of a
  // dense song merged into one continuous sheet of colour.
  options.rowHeight = 22;
  options.rowGap = 4;
  options.rulerHeight = kRulerHeight;
  options.blockWidth = kBlockWidth;
  options.blockInset = 6;

  layout_ = akseq::view::buildSongLayout(*seq_, options);
  hasLayout_ = true;
  updateScrollBars();
}

void ArrangementView::updateScrollBars() {
  const int contentW =
      layout_.labelWidth + layout_.blockWidth + kControlRail + metrics::kPad * 2;
  const int availW = std::max(60, viewport()->width());
  horizontalScrollBar()->setRange(0, std::max(0, contentW - availW));
  horizontalScrollBar()->setPageStep(availW);
  horizontalScrollBar()->setSingleStep(std::max(1, availW / 12));

  const int contentH = std::max(1, layout_.height);
  const int availH = std::max(1, viewport()->height());
  verticalScrollBar()->setRange(0, std::max(0, contentH - availH));
  verticalScrollBar()->setPageStep(availH);
  verticalScrollBar()->setSingleStep(std::max(1, layout_.rowHeight));
}

ArrangementView::RowParts ArrangementView::rowPartsFor(const akseq::view::TrackRow& row) const {
  RowParts parts;
  const int scrollX = horizontalScrollBar()->value();
  const int scrollY = verticalScrollBar()->value();

  parts.row = QRect(0, kRulerHeight + row.y - scrollY, viewport()->width(), row.height);

  const auto& block = row.block;
  const int bx = block.x - scrollX;
  const QRect blockRect(bx, kRulerHeight + block.y - scrollY, block.width, block.height);

  // The control rail sits against the block, so a wide window grows the blocks rather than leaving a
  // gap. Its x therefore depends on the horizontal scroll, and `controlsVisible` records whether it is
  // actually on screen — a control that is scrolled off must not be clickable.
  const int railX = blockRect.right() + metrics::kPad;
  const int cy = parts.row.center().y();

  // Level: 0..127 AKAO VOLUME, not a −100..+100 trim.
  //
  // THE MIXER'S OWN UNITS, and getting this wrong is not cosmetic. The Player stores this as the track's
  // volume and compares `>= 0` to decide whether the user has overridden the song, so -1 means untouched
  // and the song's own volume events stand. The earlier version sent −100..+100: every negative value was
  // silently ignored by the audio, every positive value became a raw volume (so +50 was near-silence),
  // and the self-test passed because it read its own copy back rather than the audio. The rail controlled
  // something the user could not hear.
  parts.levelTrack = QRect(railX, cy - 3, 84, 6);
  const int gain = trackGain(static_cast<int>(row.track));
  const int gainDisplay = gain >= 0 ? std::clamp(gain, 0, 127) : 100;  // 100 is AKAO's neutral volume
  parts.levelFill = QRect(parts.levelTrack.left(), parts.levelTrack.top(),
                          std::clamp(gainDisplay * parts.levelTrack.width() / 127, 1,
                                     parts.levelTrack.width()),
                          parts.levelTrack.height());

  // Pan: 0..127 with 64 as centre — the same units the song's own 0xAA/0xAB events use, and the same
  // `>= 0` contract, so -1 means "the song's own pan stands".
  parts.panTrack = QRect(railX + 92, cy - 2, 56, 4);
  const int pan = trackPan(static_cast<int>(row.track));
  const int panDisplay = pan >= 0 ? std::clamp(pan, 0, 127) : 64;
  const int dotX = parts.panTrack.left() + panDisplay * parts.panTrack.width() / 127;
  parts.panDot = QRect(std::clamp(dotX, parts.panTrack.left(), parts.panTrack.right()) - 3, cy - 6, 7,
                       12);

  parts.mute = QRect(railX + 156, cy - 8, 22, 16);
  parts.solo = QRect(railX + 182, cy - 8, 22, 16);

  parts.controlsVisible = parts.levelTrack.left() >= layout_.labelWidth &&
                          parts.solo.right() < viewport()->width();
  return parts;
}

int ArrangementView::rowAtPoint(const QPoint& pos) const {
  if (!hasLayout_) return -1;
  const int layoutY = pos.y() - kRulerHeight + verticalScrollBar()->value();
  return akseq::view::trackRowAt(layout_, layoutY);
}

int ArrangementView::trackGain(int track) const {
  if (track < 0 || track >= 64) return 0;
  return gain_[static_cast<std::size_t>(track)];
}

int ArrangementView::trackPan(int track) const {
  if (track < 0 || track >= 64) return 0;
  return pan_[static_cast<std::size_t>(track)];
}

void ArrangementView::setMixer(int track, int gain, int pan) {
  if (track < 0 || track >= 64) return;
  // Same units the Player takes, and the same -1 convention: -1 is "the song's own value stands".
  gain_[static_cast<std::size_t>(track)] = gain < 0 ? -1 : std::clamp(gain, 0, 127);
  pan_[static_cast<std::size_t>(track)] = pan < 0 ? -1 : std::clamp(pan, 0, 127);
  viewport()->update();
}

void ArrangementView::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();
  lastPaintedBlips_ = 0;

  const QRect clip = event->rect();
  QPainter p(viewport());
  p.setRenderHint(QPainter::Antialiasing, false);  // block blips are axis-aligned; AA costs here
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.fillRect(clip, theme_.paneBg);

  if (seq_ == nullptr) {
    p.setPen(theme_.textDim);
    p.setFont(theme_.uiFont(0));
    // The empty state is the catalog's own "no song loaded" - the same sentence the Songs tab shows
    // when nothing is open, so the two surfaces cannot describe an unopened app differently.
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }
  if (!hasLayout_) {
    rebuildLayout();
    if (!hasLayout_) {
      lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
      return;
    }
  }

  const int scrollX = horizontalScrollBar()->value();
  const int scrollY = verticalScrollBar()->value();
  const int bodyTop = kRulerHeight;
  const int viewH = viewport()->height();
  const int viewW = viewport()->width();

  p.setFont(theme_.uiFont(-1));

  // The mute/solo letters come from the catalog's MML-gutter entries (`M` muted, `S` soloed) rather
  // than from two more literals of their own: a track state has to be spelled the same way in every
  // pane that shows it, and the arrangement rows and the MML gutter mean exactly the same thing.
  // Resolved once per paint, because the row loop below runs at frame rate.
  const QString mutedBadge = QString::fromStdString(akseq::loc::tr("mml.state.muted"));
  const QString soloBadge = QString::fromStdString(akseq::loc::tr("mml.state.solo"));

  // ---- measure ruler, pinned: it does not scroll vertically ------------------------------------
  p.fillRect(QRect(0, 0, viewW, kRulerHeight), theme_.headerBg);
  p.setPen(theme_.border);
  p.drawLine(0, kRulerHeight - 1, viewW, kRulerHeight - 1);

  for (const auto& mark : layout_.measures) {
    int x = layout_.labelWidth + mark.x - scrollX;
    if (x < layout_.labelWidth - 1 || x > viewW) continue;
    const bool strong = mark.number > 0 && (mark.number % 4 == 1);
    p.setPen(strong ? theme_.gridLineStrong : theme_.gridLine);
    p.drawLine(x, strong ? 0 : kRulerHeight / 2, x, kRulerHeight - 1);
    if (mark.labelled && mark.number > 0) {
      p.setPen(strong ? theme_.textDim : theme_.textFaint);
      p.drawText(QRect(x + 3, 0, 46, kRulerHeight), Qt::AlignLeft | Qt::AlignVCenter,
                 QString::number(mark.number));
    }
  }

  // ---- rows -------------------------------------------------------------------------------------
  p.save();
  p.setClipRect(0, bodyTop, viewW, viewH - bodyTop);

  for (const auto& row : layout_.rows) {
    const int y = bodyTop + row.y - scrollY;
    if (y + row.height < bodyTop || y > viewH) continue;

    const bool selected = static_cast<int>(row.track) == selectedTrack_;
    const bool muted = (mutedMask_ >> row.track) & 1ULL;
    const bool soloed = (soloMask_ >> row.track) & 1ULL;

    // Row surface: alternating stripe, selection on top of it.
    QColor rowBg = (row.track % 2 == 0) ? theme_.paneBg : theme_.panelBg;
    if (selected) rowBg = theme_.panelAltBg;
    p.fillRect(QRect(0, y, viewW, row.height), rowBg);
    if (selected) {
      p.setPen(QPen(theme_.accent, 1));
      p.drawRect(QRect(0, y, viewW - 1, row.height - 1));
    }

    // Label column: the channel number, as docs/09 §9.3 specifies. The instrument name lives in the
    // notation/transport readouts; the label stays the channel number it was specified to be.
    p.setPen(muted ? theme_.textFaint : (selected ? theme_.textPrimary : theme_.textDim));
    p.drawText(QRect(metrics::kPad, y, layout_.labelWidth - metrics::kPad * 2, row.height),
               Qt::AlignLeft | Qt::AlignVCenter, QString::fromStdString(row.label));

    if (muted) {
      p.setPen(theme_.muted);
      p.drawText(QRect(layout_.labelWidth - 40, y, 34, row.height),
                 Qt::AlignRight | Qt::AlignVCenter, mutedBadge);
    }
    if (soloed) {
      p.setPen(theme_.soloed);
      p.drawText(QRect(layout_.labelWidth - 72, y, 30, row.height),
                 Qt::AlignRight | Qt::AlignVCenter, soloBadge);
    }

    // A separator under the row, so the eye can follow a channel across the block.
    p.setPen(theme_.rowLine);
    p.drawLine(0, y + row.height - 1, viewW, y + row.height - 1);

    // ---- the region block: the whole track, squeezed ----
    const auto& block = row.block;
    // The core lays every rectangle out in its own absolute coordinate space, so drawing is one
    // translation by the scroll offset — no re-derivation of the label/inset arithmetic here.
    const int bx = block.x - scrollX;
    const int by = bodyTop + block.y - scrollY;
    const QRect blockRect(bx, by, block.width, block.height);
    if (blockRect.right() < layout_.labelWidth || blockRect.left() > viewW) continue;

    p.fillRect(blockRect, theme_.windowBg);
    // A faint horizontal rule through the block's middle, so the pitch texture has a reference and
    // the pane does not read as a stack of solid colour bars.
    p.setPen(theme_.rowLine);
    p.drawLine(blockRect.left() + 1, blockRect.center().y(), blockRect.right() - 1,
               blockRect.center().y());
    p.setPen(theme_.border);
    p.drawRect(blockRect.adjusted(0, 0, -1, -1));

    // The blips are the miniature of the notation: one rectangle per note, already scaled into the
    // block's own pixel space by core. Culled against the viewport, which is what keeps a 2,700-note
    // song from submitting every blip on every paint.
    const QColor ink = theme_.trackColour(static_cast<int>(row.track));
    p.setPen(Qt::NoPen);
    p.setBrush(muted ? ink.darker(180) : ink);
    for (const auto& blip : block.blips) {
      const int x0 = bx + static_cast<int>(blip.left);
      const int x1 = bx + static_cast<int>(blip.right);
      if (x1 < layout_.labelWidth || x0 > viewW) continue;
      const int y0 = by + static_cast<int>(blip.top);
      const int y1 = by + static_cast<int>(blip.bottom);
      ++lastPaintedBlips_;
      p.drawRect(QRect(x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0)));
    }

    // ---- per-track controls: level, pan, mute and solo on their own rail ----
    const RowParts parts = rowPartsFor(row);
    if (parts.controlsVisible) {
      // Named apart from the region blocks' own `ink` above: the two are the same track colour but a
      // different surface, and an inner declaration that hid the outer one made the rail's colour read as
      // if it came from the block pass (C4456).
      const QColor railInk = theme_.trackColour(static_cast<int>(row.track));

      p.fillRect(parts.levelTrack, theme_.panelBg);
      p.fillRect(parts.levelFill, muted ? theme_.textFaint : railInk);
      p.setPen(theme_.border);
      p.drawRect(parts.levelTrack.adjusted(0, 0, -1, -1));

      p.fillRect(parts.panTrack, theme_.panelBg);
      // The centre tick: pan's zero is meaningful, so it is drawn rather than implied.
      const int centreX = parts.panTrack.center().x();
      p.setPen(theme_.textFaint);
      p.drawLine(centreX, parts.panTrack.top() - 2, centreX, parts.panTrack.bottom() + 2);
      p.setPen(Qt::NoPen);
      p.setBrush(trackPan(static_cast<int>(row.track)) >= 0 ? theme_.soloed : theme_.accent);
      p.drawEllipse(parts.panDot);

      p.setPen(Qt::NoPen);
      p.setBrush(muted ? theme_.muted : theme_.controlBg);
      p.drawRoundedRect(parts.mute, 2, 2);
      p.setPen(muted ? theme_.windowBg : theme_.textDim);
      p.drawText(parts.mute, Qt::AlignCenter, mutedBadge);

      p.setBrush(soloed ? theme_.soloed : theme_.controlBg);
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(parts.solo, 2, 2);
      p.setPen(soloed ? theme_.windowBg : theme_.textDim);
      p.drawText(parts.solo, Qt::AlignCenter, soloBadge);
    }
    p.setPen(Qt::NoPen);
  }

  p.restore();

  // ---- the label column's right edge, drawn last so rows cannot paint over it --------------------
  p.setPen(theme_.border);
  p.drawLine(layout_.labelWidth - scrollX, 0, layout_.labelWidth - scrollX, viewH);

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

void ArrangementView::mousePressEvent(QMouseEvent* event) {
  if (seq_ == nullptr || event->button() != Qt::LeftButton) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  if (!hasLayout_) rebuildLayout();

  const QPoint pos = event->position().toPoint();
  const int row = rowAtPoint(pos);
  if (row < 0) return;

  const auto& trackRow = layout_.rows[static_cast<std::size_t>(row)];
  const int track = static_cast<int>(trackRow.track);
  const RowParts parts = rowPartsFor(trackRow);

  // The controls are tested with the SAME rectangles the painter used, so a click cannot land on a
  // control that is not where it was drawn.
  if (parts.controlsVisible) {
    if (parts.mute.contains(pos)) {
      emit muteToggled(track);
      return;
    }
    if (parts.solo.contains(pos)) {
      emit soloToggled(track);
      return;
    }
    if (parts.levelTrack.adjusted(-3, -5, 3, 5).contains(pos)) {
      drag_ = Drag::Level;
      dragTrack_ = track;
      applyMixerDrag(pos);
      return;
    }
    if (parts.panTrack.adjusted(-3, -8, 3, 8).contains(pos)) {
      drag_ = Drag::Pan;
      dragTrack_ = track;
      applyMixerDrag(pos);
      return;
    }
  }

  // Anywhere else on the row selects the track, which is what switches the notation to it.
  setSelectedTrack(track);
  emit trackSelected(track);
}

void ArrangementView::applyMixerDrag(const QPoint& pos) {
  if (dragTrack_ < 0) return;
  const auto& trackRow = layout_.rows[static_cast<std::size_t>(dragTrack_)];
  (void)trackRow;
  // Find the row whose track matches, so the rectangles come from the same place the painter uses.
  for (const auto& r : layout_.rows) {
    if (static_cast<int>(r.track) != dragTrack_) continue;
    const RowParts parts = rowPartsFor(r);
    if (drag_ == Drag::Level) {
      const int w = std::max(1, parts.levelTrack.width());
      const int clampedX = std::clamp(pos.x(), parts.levelTrack.left(), parts.levelTrack.right());
      // 0..127 — the value handed straight to the Player, which is the whole point: what the rail shows
      // and what the audio uses are the same number in the same unit.
      const int gain = (clampedX - parts.levelTrack.left()) * 127 / w;
      gain_[static_cast<std::size_t>(dragTrack_)] = std::clamp(gain, 0, 127);
      emit gainChanged(dragTrack_, gain_[static_cast<std::size_t>(dragTrack_)]);
      emit mixerHint(QString::fromStdString(akseq::loc::tr(
          "arrangement.level.hint",
          {{"track", std::to_string(dragTrack_ + 1)},
           {"value", std::to_string(gain_[static_cast<std::size_t>(dragTrack_)])}})));
    } else if (drag_ == Drag::Pan) {
      const int w = std::max(1, parts.panTrack.width());
      const int clampedX = std::clamp(pos.x(), parts.panTrack.left(), parts.panTrack.right());
      // 0..127 with 64 as centre — the Player's own units and the same ones the song's 0xAA/0xAB events
      // use, so a pan of 64 means "centre" to the rail, the model and the audio alike.
      const int pan = (clampedX - parts.panTrack.left()) * 127 / w;
      pan_[static_cast<std::size_t>(dragTrack_)] = std::clamp(pan, 0, 127);
      emit panChanged(dragTrack_, pan_[static_cast<std::size_t>(dragTrack_)]);
      const int v = pan_[static_cast<std::size_t>(dragTrack_)];
      // NOW `status.mix.pan` COULD be reused, because the range agrees — but it is still not, because
      // this hint is emitted per drag step and the key's text is a sentence about the MIXER, while this
      // is a live readout. Two keys, two jobs.
      // `L`/`R` stay inline: single-letter balance sides, the same class as a note letter (L-10). Only
      // the word for the centre is in the catalog.
      const QString panValue =
          v == 64 ? QString::fromStdString(akseq::loc::tr("arrangement.pan.centre"))
                  : QStringLiteral("%1%2").arg(v < 64 ? "L" : "R").arg(std::abs(v - 64));
      emit mixerHint(QString::fromStdString(akseq::loc::tr(
          "arrangement.pan.hint",
          {{"track", std::to_string(dragTrack_ + 1)}, {"value", panValue.toStdString()}})));
    }
    viewport()->update();
    return;
  }
}

void ArrangementView::mouseMoveEvent(QMouseEvent* event) {
  if (drag_ != Drag::None) {
    applyMixerDrag(event->position().toPoint());
    return;
  }
  QAbstractScrollArea::mouseMoveEvent(event);
}

void ArrangementView::mouseReleaseEvent(QMouseEvent* event) {
  drag_ = Drag::None;
  dragTrack_ = -1;
  QAbstractScrollArea::mouseReleaseEvent(event);
}

void ArrangementView::leaveEvent(QEvent* event) {
  if (hoverTrack_ != -1) {
    hoverTrack_ = -1;
    viewport()->update();
  }
  QAbstractScrollArea::leaveEvent(event);
}

}  // namespace akseq::ui
