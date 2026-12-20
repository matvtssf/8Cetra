#include "arrangement_view.h"
#include "cakewalk_zoom_widget.h"
#include "svg_icons.h"

#include "knob.h"  // paintKnobFace — the pan knob is the envelope pane's control

#include "akseq/loc/loc.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QResizeEvent>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <string>

namespace akseq::ui {

using akseq::codec::akao::Category;
using akseq::codec::akao::Event;
using akseq::play::ExpandedTimeline;

namespace {

// A row is 22px of block inside a 26px stride. The block height is derived from the row height
// (`rowHeight - 5`), so a 34px row made every region block a ~29px slab in which the blips — 1.5px tall
// chords — read as solid bars rather than as texture. The 9px gap between rows is what makes each block
// read as a separate CLIP, and a 2px gap merged 24 dense rows into one sheet of colour.
constexpr int kRowHeight = kBaseRowHeight;
// THE VERTICAL-ZOOM CLAMPS, in pixels per row. Below ~10px the region block's `#x` badge and the note blips
// stop being legible and the vertical scroll range explodes; above ~44px a channel row is taller than it can
// use. The bounds are about what a user can read, not about what the arithmetic allows.
constexpr int kMinRowPx = 10;
constexpr int kMaxRowPx = 44;
constexpr int kRowGap = 4;
constexpr int kRulerHeight = 22;

// The label column's own parts, measured from the column's LEFT edge. `labelWidth_` is 236, which is
// what these have to fit inside; the row reads `N  <instrument>  [level]  <pan knob>  [M][S][W]`.
constexpr int kNumberWidth = 18;
constexpr int kNameMin = 48;
// The level bar and the pan knob's grab area. The level is 44px rather than the 48 the two-pot row used
// and the pan 40 rather than 48, because the row now also carries the W button and everything still has
// to fit inside the 236px label column. A 40px knob grab is still 0.31px per AKAO pan step, which is
// finer than a mouse can aim; the knob DISK itself is drawn at `kKnobMax` and the rest of the rect is
// grab margin, the same deal the old 6px-tall pot offered.
constexpr int kLevelWidth = 44;
constexpr int kPanWidth = 40;
constexpr int kButtonWidth = 14;
constexpr int kPartGap = 4;
// The pan knob's disk: the row is 22px at zoom 1.0 and the M/S/W badges are 16px, so the knob sits
// between them — full size in a full row, smaller when the row is at its floor.
constexpr int kKnobMax = 16;

// A region rectangle is inset by this much per nesting level, so an inner region stays visible inside
// its parent rather than covering it. The Win32 shell used `2 + depth * 3`.
constexpr int kRegionInsetBase = 2;
constexpr int kRegionInsetStep = 3;

// THE REPEAT BADGE: a bold repeat glyph followed by the count. No pill or dark background (user request);
// the SVG lives in the workbench store with currentColor so the theme color still applies.
constexpr int kRepeatGlyphSize = 10;
constexpr int kRepeatGlyphGap = 2;

QRect regionBadgeRect(const QRect& box, const QString& countText, const QFontMetrics& metrics) {
  const int width = kRepeatGlyphSize + kRepeatGlyphGap + metrics.horizontalAdvance(countText) + 2;
  const int height = std::min(box.height() - 2, 12);
  return QRect(box.left() + 3, box.top() + 1, width, height);
}

// Draw the repeat symbol at `size`, tinted `colour`. The SVG is the shipped asset; the painted fallback
// keeps the badge meaningful on a Qt build without Qt6::Svg.
void drawRepeatGlyph(QPainter& p, const QPoint& topLeft, int size, const QColor& colour) {
  const qreal dpr = p.device() != nullptr ? p.device()->devicePixelRatioF() : 1.0;
  const QPixmap pixmap = svgIconPixmap(QStringLiteral("arrangement.repeat"), colour, size, dpr);
  if (!pixmap.isNull()) {
    p.drawPixmap(topLeft, pixmap);
    return;
  }
  const QRectF r(topLeft.x(), topLeft.y(), size, size);
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setPen(QPen(colour, std::max(1.2, size * 0.15), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.setBrush(Qt::NoBrush);
  const qreal y1 = r.top() + r.height() * 0.34;
  const qreal y2 = r.top() + r.height() * 0.66;
  const qreal xL = r.left() + r.width() * 0.12;
  const qreal xR = r.left() + r.width() * 0.88;
  const qreal arrow = r.width() * 0.22;
  QPainterPath path;
  path.moveTo(xL, y1);
  path.lineTo(xR, y1);
  path.moveTo(xR, y1);
  path.lineTo(xR - arrow, y1 - arrow);
  path.moveTo(xR, y1);
  path.lineTo(xR - arrow, y1 + arrow);
  path.moveTo(xR, y2);
  path.lineTo(xL, y2);
  path.moveTo(xL, y2);
  path.lineTo(xL + arrow, y2 - arrow);
  path.moveTo(xL, y2);
  path.lineTo(xL + arrow, y2 + arrow);
  p.drawPath(path);
  p.restore();
}

}  // namespace

ArrangementView::ArrangementView(QWidget* parent) : QAbstractScrollArea(parent) {
  setFrameShape(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
  viewport()->setAutoFillBackground(false);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
  setMouseTracking(true);

  // Ruler cap widget at the top of the vertical scrollbar track:
  rulerCornerCap_ = new QWidget(this);
  rulerCornerCap_->setFixedHeight(kRulerHeight);
  rulerCornerCap_->setFixedWidth(metrics::kScrollBarThickness);
  rulerCornerCap_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  rulerCornerCap_->setStyleSheet(QStringLiteral("background: %1; border-bottom: 1px solid %2;")
                                     .arg(theme_.headerBg.name(), theme_.border.name()));
  addScrollBarWidget(rulerCornerCap_, Qt::AlignTop);

  // Cakewalk vertical zoom interface at the bottom of the vertical scrollbar:
  vZoomWidget_ = new CakewalkZoomWidget(Qt::Vertical, this);
  vZoomWidget_->setTheme(theme_);
  vZoomWidget_->setZoomRange(0.4, 3.0);
  vZoomWidget_->setZoomQuery([this]() { return verticalZoom_; });
  vZoomWidget_->setZoomStep([this](bool zoomIn) {
    ++zoomClicks_;
    setVerticalZoom(zoomIn ? verticalZoom_ * 1.25 : verticalZoom_ / 1.25);
  });
  vZoomWidget_->setZoomContinuous([this](double z) {
    setVerticalZoom(z);
  });
  addScrollBarWidget(vZoomWidget_, Qt::AlignBottom);
}

void ArrangementView::setTheme(const Theme& theme) {
  theme_ = theme;
  if (vZoomWidget_ != nullptr) vZoomWidget_->setTheme(theme_);
  if (rulerCornerCap_ != nullptr) {
    rulerCornerCap_->setStyleSheet(QStringLiteral("background: %1; border-bottom: 1px solid %2;")
                                       .arg(theme_.headerBg.name(), theme_.border.name()));
  }
  viewport()->update();
}

void ArrangementView::setScale(const TimelineScale* scale) {
  scale_ = scale;
  if (scale_ != nullptr && horizontalScrollBar() != nullptr && !scaleScrollConnected_) {
    // Scrolling this pane moves the SHARED axis once; never stack duplicate connections across refreshes.
    scaleScrollConnected_ = true;
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
      auto* mutableScale = const_cast<TimelineScale*>(scale_);
      if (mutableScale == nullptr) return;
      const std::int32_t before = mutableScale->scrollX();
      mutableScale->setScrollX(value);
      const std::int32_t after = mutableScale->scrollX();
      if (after != value && horizontalScrollBar() != nullptr) {
        const QSignalBlocker block(horizontalScrollBar());
        horizontalScrollBar()->setValue(after);
      }
      if (after == before) return;
      emit scaleChanged();
    });
  }
  applyScale();
}

void ArrangementView::applyScale() {
  updateScrollBars();
  viewport()->update();
}

void ArrangementView::setSequence(const akseq::codec::akao::Sequence* seq) {
  ++setSequenceCalls_;
  const int prevTrack = selectedTrack_;
  seq_ = seq;
  hasLayout_ = false;
  selectedTrack_ = prevTrack;
  regions_.clear();
  viewport()->update();
  updateScrollBars();
}

void ArrangementView::setTimeline(const ExpandedTimeline* timeline) {
  timeline_ = timeline;
  hasLayout_ = false;
  viewport()->update();
}

void ArrangementView::setInstrumentNames(std::vector<std::string> names) {
  if (instrumentNames_ == names) return;
  instrumentNames_ = std::move(names);
  viewport()->update();
}

void ArrangementView::setLiveMix(std::vector<int> gains, std::vector<int> pans) {
  // COMPARED, NOT BLINDLY WRITTEN: the shell pushes this every poll tick while playing, and a write that
  // always invalidated would repaint the pane at 60 Hz even when nothing the user can see has changed.
  bool changed = false;
  const std::size_t count = std::min(liveGain_.size(), gains.size());
  for (std::size_t i = 0; i < count; ++i) {
    if (liveGain_[i] != gains[i]) {
      liveGain_[i] = gains[i];
      changed = true;
    }
  }
  const std::size_t panCount = std::min(livePan_.size(), pans.size());
  for (std::size_t i = 0; i < panCount; ++i) {
    if (livePan_[i] != pans[i]) {
      livePan_[i] = pans[i];
      changed = true;
    }
  }
  if (changed) viewport()->update();
}

void ArrangementView::setSelectedTrack(int track) {
  if (selectedTrack_ == track) return;
  selectedTrack_ = track;
  viewport()->update();
}

void ArrangementView::setMuteSolo(std::uint64_t mutedMask, std::uint64_t soloMask) {
  if (mutedMask_ == mutedMask && soloMask_ == soloMask) return;
  mutedMask_ = mutedMask;
  soloMask_ = soloMask;
  viewport()->update();
}

void ArrangementView::setPlayheadTick(std::int32_t tick) {
  if (playheadTick_ == tick) return;
  playheadTick_ = tick;
  // NO REPAINT. The old comment said "one line, so this is a repaint" — but this pane has drawn no
  // position line since PlayheadOverlay took the bar over: nothing in paintEvent reads the tick, so
  // the per-tick update repainted every row, pan pot and badge at 60 Hz for a value this surface
  // never shows. The bar itself lives in the overlay, which repaints only the strips it moved.
}

void ArrangementView::resizeEvent(QResizeEvent* event) {
  QAbstractScrollArea::resizeEvent(event);
  updateScrollBars();
}

std::string ArrangementView::measureReport() const {
  if (seq_ == nullptr) return "measures: no sequence";
  if (!hasLayout_) const_cast<ArrangementView*>(this)->rebuildLayout();
  std::string out = "measures: count=" + std::to_string(layout_.measures.size()) + " lastTick=" +
                    std::to_string(layout_.lastTick) + " | ";
  const std::size_t n = std::min<std::size_t>(layout_.measures.size(), 14);
  for (std::size_t i = 0; i < n; ++i) {
    out += "t" + std::to_string(layout_.measures[i].tick) + "=#" +
           std::to_string(layout_.measures[i].number) +
           (layout_.measures[i].labelled ? "D " : " ");
  }
  return out;
}

std::string ArrangementView::blipOrderReport() const {
  if (seq_ == nullptr) return "blipOrder: no sequence";
  if (!hasLayout_) const_cast<ArrangementView*>(this)->rebuildLayout();
  if (layout_.rows.empty()) return "blipOrder: no rows";
  // The SELECTED track's row, which is the one the user is reading. `--track N` picks it; the shell highlights it.
  const std::size_t want = selectedTrack_ >= 0 ? static_cast<std::size_t>(selectedTrack_) : 0;
  const akseq::view::TrackRow* row = nullptr;
  for (const auto& r : layout_.rows) {
    if (r.track == want) {
      row = &r;
      break;
    }
  }
  if (row == nullptr || row->block.blips.empty()) {
    return "blipOrder: track " + std::to_string(want) + " has no blips";
  }
  // `TrackBlip` carries the vertical band it occupies, and `song_layout` derives that from the pitch - so the
  // band is the arrangement's answer for where a note sits.
  std::string out = "blipOrder: track " + std::to_string(want) + " blips=" +
                    std::to_string(row->block.blips.size()) + " | first:";
  const std::size_t n = std::min<std::size_t>(row->block.blips.size(), 8);
  for (std::size_t i = 0; i < n; ++i) {
    const auto& b = row->block.blips[i];
    // RegionBlip is a rectangle in BLOCK pixels - there is no tick or key on it - so the vertical band IS the
    // pitch: a higher note is drawn higher, which is a SMALLER 	op.
    out += " (x" + std::to_string(static_cast<int>(b.left)) + "-top" +
           std::to_string(static_cast<int>(b.top)) + "-bot" +
           std::to_string(static_cast<int>(b.bottom)) + ")";
  }
  return out;
}

void ArrangementView::rebuildLayout() {
  if (seq_ == nullptr) {
    hasLayout_ = false;
    return;
  }

  akseq::view::SongLayoutOptions options;
  // THE LABEL COLUMN IS THE SHARED ORIGIN. Both panes have to start their timeline at the same pixel, or
  // "both panes match zoom" is only half true — the same tick would still be at two different x's.
  options.labelWidth = labelWidth_;
  options.rowHeight = static_cast<double>(rowHeightPx());
  options.rowGap = kRowGap;
  options.rulerHeight = kRulerHeight;
  options.blockInset = 0;
  // The block now spans the song on the SHARED scale rather than being squeezed into a fixed width, so
  // its width in layout units is the shared span. The painter still maps ticks through the scale; this
  // only matters for the layout's own `width` bookkeeping.
  options.blockWidth = 1;

  layout_ = akseq::view::buildSongLayout(*seq_, options);
  hasLayout_ = true;
  rebuildRegions();
  updateScrollBars();
}

void ArrangementView::rebuildRegions() {
  regions_.clear();
  if (seq_ == nullptr) return;

  const auto raw = akseq::edit::loopRegions(*seq_);
  const std::size_t trackCount = seq_->tracks.size();

  for (const auto& region : raw) {
    if (region.track >= trackCount) continue;
    const auto& track = seq_->tracks[region.track];

    // WHERE THIS REGION'S BODY SITS ON THE MUSIC TIMELINE.
    //
    // The model's ticks are the decoder's: the body appears ONCE, at its first pass. The Player unrolls
    // it, and the playhead lives on the unrolled axis, so the region has to be placed there or the
    // blocks and the playhead disagree as soon as a song passes its first repeat.
    //
    // `musicTickForOffset` is the bridge, and it needs a byte offset rather than a tick because two
    // events can share a tick. A track's loop point can BE the `0xC8 LoopStart`, which the unroller
    // CONSUMES rather than emits, so the probe is the FIRST event at or after it — the body that
    // LoopStart opens, which is exactly what the Player's own loop-point lookup does.
    std::uint32_t probe = 0;
    bool haveProbe = false;
    for (const Event& e : track.events) {
      if (e.offset >= track.loopPoint) {
        probe = e.offset;
        haveProbe = true;
        break;
      }
    }

    std::int32_t bodyStart = region.startTick;
    if (haveProbe && timeline_ != nullptr) {
      const std::int32_t music = akseq::play::musicTickForOffset(*timeline_, region.track, probe);
      if (music >= 0) bodyStart = music;
    }

    // The body's length in music time. For a body with no counted loop inside it this is exactly its
    // decoded span, which is what the Player's own `realSpan` returns at depth 0 — and for a body WITH
    // one nested, `realSpan` replaces the first pass with its repeats, so the raw span understates it.
    // The passes are therefore laid out contiguously from `bodyStart`, which is right in both cases
    // because the unroller also lays them contiguously.
    const std::int32_t bodyLength = std::max<std::int32_t>(region.endTick - region.startTick, 1);

    RegionBox box;
    box.track = region.track;
    box.modelStartTick = region.startTick;
    box.modelEndTick = region.endTick;
    box.startTick = bodyStart;
    // AN UNCOUNTED REGION DRAWS ONE PASS. `count` multiplies the drawn span and lays out one outline per pass,
    // and "for ever" has no number to multiply by -- drawing it 256 times would be a lie about the format's
    // ceiling, and drawing zero passes would draw nothing at all. One pass, badged `#loop`, is what the
    // cartridge's back-edge actually looks like on a finite timeline.
    box.uncounted = region.uncounted;
    box.count = region.uncounted ? 1 : std::max(region.count, 1);
    box.depth = region.depth;
    box.endTick = bodyStart + bodyLength * box.count;
    box.passes.reserve(static_cast<std::size_t>(box.count));
    for (int k = 0; k < box.count; ++k) {
      const std::int32_t from = bodyStart + static_cast<std::int32_t>(k) * bodyLength;
      box.passes.emplace_back(from, from + bodyLength);
    }
    regions_.push_back(std::move(box));
  }
}

void ArrangementView::updateScrollBars() {
  if (scale_ == nullptr) return;

  const int availW = std::max(60, scale_->fitSpan());
  const int maxScroll = scale_->maxScrollX();
  {
    const QSignalBlocker block(horizontalScrollBar());
    horizontalScrollBar()->setRange(0, maxScroll);
    horizontalScrollBar()->setPageStep(availW);
    horizontalScrollBar()->setSingleStep(std::max(1, availW / 12));
    horizontalScrollBar()->setEnabled(maxScroll > 0);
    if (horizontalScrollBar()->value() != scale_->scrollX()) {
      horizontalScrollBar()->setValue(scale_->scrollX());
    }
  }

  const int contentH = std::max(1, layout_.height);
  const int availH = std::max(1, viewport()->height());
  verticalScrollBar()->setRange(0, std::max(0, contentH - availH));
  verticalScrollBar()->setPageStep(availH);
  verticalScrollBar()->setSingleStep(std::max(1, layout_.rowHeight));
  verticalScrollBar()->setEnabled(true);
}

ArrangementView::RowParts ArrangementView::rowPartsFor(const akseq::view::TrackRow& row) const {
  RowParts parts;
  const int scrollY = verticalScrollBar()->value();
  const int cy = kRulerHeight + row.y - scrollY + row.height / 2;
  parts.row = QRect(0, kRulerHeight + row.y - scrollY, viewport()->width(), row.height);

  // ---- THE ONE LEFT COLUMN: N  <instrument>  <pan pot>  [M][S][W] --------------------------------
  //
  // The user: "the tracks are badly formed. We have numbers on the left, pan solo and mute on the right.
  // The pan, M and S buttons should be on the left column. It should read for track one for example:
  // 1 <currently playing instrument name> <pan pot> [M] [S] .. that whole column on the right shouldn't
  // be there."
  //
  // So every part is laid out from the column's left edge at x=0 and they all end before
  // `labelWidth_`, where the timeline begins. The panel is 18x16 rather than 22x16 because three
  // fixed-width parts plus a name have to fit in 236px, and the buttons are the least important thing to
  // spend width on.
  const int x = metrics::kPad;
  parts.number = QRect(x, cy - 8, kNumberWidth, 16);

  // THE FIXED PARTS ARE PLACED FROM THE RIGHT OF THE COLUMN, so the name gets whatever is left and the
  // controls never wander with the length of an instrument name. Reading left to right the row is
  //   N  <instrument>  [level]  <pan knob>  [M][S][W]
  // — the user's original "1 <currently playing instrument name> <pan pot> [M] [S]", in that order, with
  // W appended at the END of the row.
  //
  // THE W IS LAST, AND IT WAS NOT BEFORE. `c10af28` — the commit that added write mode — placed the W
  // immediately left of M, so the three badges read `[W][M][S]` and the W and the S sat at each other's
  // ends of the group. That is the user's report: "the W and S buttons got flipped around." The M/S pair
  // is the control the user's own spec names, in the order it names it, and it is the pair a hand goes to
  // while playing; the new control is appended after it rather than inserted into it. The three
  // rectangles keep the same x — only which letter sits in which one moves.
  const int rightEdge = labelWidth_ - metrics::kPad;
  parts.write = QRect(rightEdge - kButtonWidth, cy - 8, kButtonWidth, 16);
  parts.solo = QRect(parts.write.left() - 2 - kButtonWidth, cy - 8, kButtonWidth, 16);
  parts.mute = QRect(parts.solo.left() - 2 - kButtonWidth, cy - 8, kButtonWidth, 16);
  parts.panTrack = QRect(parts.mute.left() - kPartGap - kPanWidth, cy - 8, kPanWidth, 16);
  parts.levelTrack = QRect(parts.panTrack.left() - kPartGap - kLevelWidth, cy - 3, kLevelWidth, 6);

  // Level: 0..127 AKAO VOLUME, not a −100..+100 trim.
  //
  // THIS BAR WAS DELETED WITH THE RIGHT-HAND RAIL and is restored here, in the column the user asked the
  // controls to live in. Dropping it left per-track gain with NO CONTROL AT ALL anywhere in the app,
  // which is a worse regression than the layout defect it was meant to fix.
  //
  // THE MIXER'S OWN UNITS, and getting this wrong is not cosmetic. The Player stores this as the track's
  // volume and compares `>= 0` to decide whether the user has overridden the song, so -1 means untouched
  // and the song's own volume events stand. An earlier version sent −100..+100: every negative value was
  // silently ignored by the audio, every positive value became a raw volume (so +50 was near-silence),
  // and the self-test passed because it read its own copy back rather than the audio. 100 is AKAO's
  // neutral volume, so an untouched track is drawn at 100/127 of the bar.
  //
  // WHAT IS DISPLAYED IS WHAT THE SONG IS PLAYING. The user: "these volumes and pan positions should
  // match what the sequence is playing at the time." An override wins — it is what the user set; with no
  // override the row shows the Player's LIVE value, which follows the song's own 0xA3/0xAA events as the
  // playhead moves, and only falls back to the neutral default when neither is known.
  const int trackIndexForRow = static_cast<int>(row.track);
  const int gain = trackGain(trackIndexForRow);
  const int gainDisplay = gain >= 0 ? std::clamp(gain, 0, 127)
                                    : (liveGain_[static_cast<std::size_t>(trackIndexForRow)] >= 0
                                           ? std::clamp(liveGain_[static_cast<std::size_t>(trackIndexForRow)], 0, 127)
                                           : 100);
  parts.levelValue = gainDisplay;
  parts.levelFill = QRect(parts.levelTrack.left(), parts.levelTrack.top(),
                          std::clamp(gainDisplay * parts.levelTrack.width() / 127, 1,
                                     parts.levelTrack.width()),
                          parts.levelTrack.height());

  // Pan: 0..127 with 64 as centre — the same units the song's own 0xAA/0xAB events use, and the same
  // `>= 0` contract, so -1 means "the song's own pan stands". The knob's ARC fraction is this value over
  // 127; the disk itself is drawn by the painter, centred in the grab rectangle.
  const int pan = trackPan(trackIndexForRow);
  const int panDisplay = pan >= 0 ? std::clamp(pan, 0, 127)
                                  : (livePan_[static_cast<std::size_t>(trackIndexForRow)] >= 0
                                         ? std::clamp(livePan_[static_cast<std::size_t>(trackIndexForRow)], 0, 127)
                                         : 64);
  parts.panValue = panDisplay;

  const int nameLeft = parts.number.right() + kPartGap;
  const int nameRight = parts.levelTrack.left() - kPartGap;
  // THE NAME TAKES WHAT IS LEFT, AND NEVER MORE THAN THAT.
  //
  // This was `std::max(kNameMin, nameRight - nameLeft)`, and that FLOOR is what put the instrument name on top
  // of the level bar: the number, the level, the pan pot and the two buttons plus their gaps leave 47px for the
  // name in a 236px column, so a 56px minimum ran 3px into the level track. The painter elides to whatever rect
  // it is given (`Qt::ElideRight`, below), so a box narrower than kNameMin shortens the NAME instead of
  // covering the control beside it — which is what the user sees either way, except that one of them is a bug.
  //
  // `mixer row: noOverlap` in `--selftest-ui` is what found this; it asserts the row's parts are disjoint,
  // which no check of the row's ORDER could see.
  parts.name = QRect(nameLeft, cy - 8, std::max(0, nameRight - nameLeft), 16);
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

QRect ArrangementView::regionRectFor(const akseq::view::TrackRow& row, const RegionBox& region,
                                     std::size_t pass) const {
  if (scale_ == nullptr || pass >= region.passes.size()) return QRect();
  const auto [from, to] = region.passes[pass];
  const int x0 = scale_->xForTick(from);
  const int x1 = scale_->xForTick(to);
  const int inset = kRegionInsetBase + region.depth * kRegionInsetStep;
  const int y = kRulerHeight + row.y - verticalScrollBar()->value();
  // A region that rounds to nothing is still drawn a few pixels wide: a zero-width outline is a region
  // the user cannot see or click, and the repeat badge has to have somewhere to live.
  return QRect(x0, y + inset, std::max(x1 - x0, 4), std::max(row.height - inset * 2, 4));
}

int ArrangementView::nextRepeatCount(int current, bool backwards) {
  // THE WIN32 SHELL'S OWN LADDER, step for step (app/main.cpp:8622). It is deliberately coarse and
  // non-linear: a repeat count is a musical decision between "twice" and "a lot", and a count of 3 is
  // rarely wanted while 4 or 6 are. A value that is not ON the ladder steps to the nearest one above, so
  // a region the song itself wrote with count 5 still participates rather than snapping to nothing.
  static const int kSteps[] = {2, 3, 4, 6, 8, 16, 32, 64, 256};
  constexpr int kStepCount = static_cast<int>(sizeof(kSteps) / sizeof(kSteps[0]));
  int at = 0;
  for (int i = 0; i < kStepCount; ++i) {
    if (kSteps[i] == current) {
      at = i;
      break;
    }
    if (kSteps[i] > current) {
      at = i;
      break;
    }
    at = i;
  }
  const int step = backwards ? -1 : 1;
  return kSteps[(at + step + kStepCount) % kStepCount];
}

QString ArrangementView::firstRegionBadge() const {
  if (regions_.empty()) return QString();
  // The clip badge is now the repeat glyph + number; this seam reports the text half for checks. An
  // uncounted region has no clip badge (its loop marker lives in the header), so it reports the word used
  // by the Markers tab.
  if (regions_.front().uncounted) {
    return QString::fromStdString(akseq::loc::tr("arrangement.region.loopBadge"));
  }
  return QString::number(regions_.front().count);
}

// A POT'S VALUE FOR A POINTER X, on 0..127, from the rect's INCLUSIVE edges — one function for the drag
// and the self-test, so the check cannot pass while the control disagrees with it.
int ArrangementView::valueForX(const QRect& track, int x) {
  const int span = std::max(1, track.right() - track.left());
  const int clampedX = std::clamp(x, track.left(), track.right());
  return std::clamp((clampedX - track.left()) * 127 / span, 0, 127);
}

int ArrangementView::gainForXCheck(int track, int x) const {
  for (const auto& r : layout_.rows) {
    if (static_cast<int>(r.track) != track) continue;
    return valueForX(rowPartsFor(r).levelTrack, x);
  }
  return -1;
}

double ArrangementView::effectivePixelsPerTick() const {
  return scale_ != nullptr ? scale_->pixelsPerTick() : 0.0;
}

void ArrangementView::setVerticalZoom(double factor) {
  // THE FLOOR IS THE M/S/W BUTTONS, and that is the user's own measure: "a good indicator would be the
  // track's M/S/W buttons being the boundary of how tall a track can scale." The badges are 16px tall in a
  // 22px row, so below 18px per row (16 + 2px of breathing room) the controls stop being readable —
  // 18/22 is the smallest factor a row can take. Above, three rows of 44px already fill more pane than a
  // channel can use.
  constexpr double kMinZoomFactor = 18.0 / static_cast<double>(kBaseRowHeight);
  const double clamped = std::clamp(factor, kMinZoomFactor, 3.0);
  if (clamped == verticalZoom_) return;
  verticalZoom_ = clamped;
  // The layout is keyed on it, so it must be rebuilt rather than merely repainted — `hasLayout_` is what the
  // paint path checks, and a row height that changed without that would draw the old rows at the new height.
  hasLayout_ = false;
  updateScrollBars();
  if (vZoomWidget_ != nullptr) vZoomWidget_->update();
  viewport()->update();
  // (No signal here any more: the shell reads the zoom back when it persists its own state -- audit UI-06.)
}

// THE TICK UNDER AN X, on the shared axis - the same arithmetic the painter and the pointer readouts use, so a
// click lands where the user aimed rather than a pane-width off.
std::int32_t ArrangementView::tickForX(int x) const {
  if (scale_ == nullptr) return 0;
  // THE COORDINATE SPACES, which this had backwards.
  //
  // A mouse event's x is VIEWPORT-relative; the axis's `xForTick` is WIDGET-relative and its origin is
  // `labelWidth_`. So the body position is `x - origin + scroll`... except that `viewport()` starts at the
  // scroll area's own left edge, which is already `labelWidth_` across. Mixing the two gave a tick that
  // drifted further from the pointer the further right it was clicked - "it jumps all over the place" - while a
  // click near the ruler's left edge (small x, scrolled) happened to land close enough to look right.
  //
  // `PianoRollView::tickForX` has it right and this now matches it exactly:
  //   bodyX = originX() - scrollbarValue();  tick = (x - bodyX) / ppt
  const double ppt = scale_->pixelsPerTick();
  if (ppt <= 0.0) return 0;
  const int bodyX = labelWidth_ - scale_->scrollX();
  const double tick = static_cast<double>(x - bodyX) / ppt;
  const std::int32_t last = scale_->span();
  if (tick <= 0.0) return 0;
  const std::int32_t value = static_cast<std::int32_t>(tick + 0.5);
  return last > 0 && value > last ? last : value;
}

void ArrangementView::setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure,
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
  viewport()->update();
}

void ArrangementView::updateSnapGuide(int x) {
  if (!snapGrid_.enabled || scale_ == nullptr) {
    if (snapGuideTick_ != -1) {
      snapGuideTick_ = -1;
      viewport()->update();
    }
    return;
  }
  const std::int32_t raw = tickForX(x);
  const std::int32_t snapped = snapGrid_.snapTick(raw, snapTicksPerBeat_, snapBeatsPerMeasure_, snapBpm_,
                                                  scale_->pixelsPerTick());
  if (snapped == snapGuideTick_) return;
  snapGuideTick_ = snapped;
  viewport()->update();
}

std::int32_t ArrangementView::snapGuideForCheck(int x) {
  updateSnapGuide(x);
  return snapGuideTick_;
}

void ArrangementView::seekFromX(int x) {
  // THE RAW TICK, reported. Snapping is deliberately NOT done here: this pane does not hold the metre or the snap
  // mode, and a pane that guessed at them would disagree with the notation beside it. The shell owns both, so it
  // does the snapping - the same division of labour as the zoom buttons, where the pane asks and the shell acts.
  const std::int32_t tick = tickForX(x);
  if (tick == playheadTick_) return;
  playheadTick_ = tick;
  viewport()->update();
  emit playheadSeeked(tick);
}

std::int32_t ArrangementView::regionDragCheck() {
  if (seq_ == nullptr || scale_ == nullptr) return -1;
  if (!hasLayout_) rebuildLayout();
  if (regions_.empty()) return -2;

  // The first region on a visible row, and a press inside its FIRST pass but AWAY from the badge — the badge
  // cycles the repeat count, and a check that grabbed it would be testing the other gesture.
  for (const RegionBox& region : regions_) {
    const akseq::view::TrackRow* row = nullptr;
    for (const auto& candidate : layout_.rows) {
      if (candidate.track == region.track) {
        row = &candidate;
        break;
      }
    }
    if (row == nullptr) continue;
    const QRect box = regionRectFor(*row, region, 0);
    if (box.isEmpty() || box.width() < 24) continue;

    // A press 20px in from the left edge: past the 30px badge's start but chosen so the number below is
    // unambiguous, and far enough from the right edge that the drag has room.
    const int grabX = box.left() + 20;
    const int wantPixels = 40;
    const double ppt = scale_->pixelsPerTick();
    if (ppt <= 0.0) return -1;

    drag_ = Drag::Region;
    dragTrack_ = static_cast<int>(region.track);
    dragRegionStart_ = region.modelStartTick;
    dragRegionEnd_ = region.modelEndTick;
    dragRegionWantTick_ = region.modelStartTick;
    dragRegionGrabX_ = grabX;

    // The MOVE, exactly as mouseMoveEvent computes it.
    const double draggedTicks = static_cast<double>(wantPixels) / ppt;
    dragRegionWantTick_ = dragRegionStart_ + static_cast<std::int32_t>(std::lround(draggedTicks));

    // The RELEASE, exactly as mouseReleaseEvent commits it.
    const std::int32_t want = dragRegionWantTick_;
    const std::int32_t was = dragRegionStart_;
    const int track = dragTrack_;
    drag_ = Drag::None;
    dragTrack_ = -1;

    std::int32_t committed = -1;
    QMetaObject::Connection link = connect(
        this, &ArrangementView::regionMoveRequested, this,
        [&committed](std::size_t, std::int32_t, std::int32_t, std::int32_t newStart) {
          committed = newStart;
        });
    if (track >= 0 && want != was) {
      emit regionMoveRequested(static_cast<std::size_t>(track), was, dragRegionEnd_, want);
    }
    disconnect(link);
    return committed;
  }
  return -3;
}

std::string ArrangementView::regionGeometryReport() const {
  if (regions_.empty()) return "regions: none";
  const RegionBox& r = regions_.front();
  char buf[320];
  std::snprintf(buf, sizeof(buf),
                "region0 track=%zu startTick=%d endTick=%d count=%d depth=%d passes=%zu "
                "scrollY=%d viewH=%d originX=%d",
                r.track, r.startTick, r.endTick, r.count, r.depth, r.passes.size(),
                verticalScrollBar()->value(), viewport()->height(),
                scale_ == nullptr ? -1 : scale_->originX());
  std::string out = buf;
  // The first three passes as PIXELS, which is the number that decides whether anything lands on screen.
  for (std::size_t i = 0; i < layout_.rows.size() && i < 3; ++i) {
    const auto& row = layout_.rows[i];
    char rbuf[200];
    std::snprintf(rbuf, sizeof(rbuf), " | row%zu track=%zu y=%d rowH=%d", i, row.track, row.y,
                  row.height);
    out += rbuf;
    if (r.track != row.track) continue;
    for (std::size_t pass = 0; pass < r.passes.size() && pass < 3; ++pass) {
      const QRect box = regionRectFor(row, r, pass);
      char pbuf[220];
      std::snprintf(pbuf, sizeof(pbuf), " pass%zu x=%d..%d y=%d..%d empty=%d", pass, box.left(),
                    box.right(), box.top(), box.bottom(), box.isEmpty() ? 1 : 0);
      out += pbuf;
    }
  }
  return out;
}

std::vector<std::string> ArrangementView::instrumentNameReport() const {
  std::vector<std::string> out;
  if (seq_ == nullptr) return out;
  for (std::size_t t = 0; t < seq_->tracks.size(); ++t) {
    const bool have = t < instrumentNames_.size() && !instrumentNames_[t].empty();
    const std::string fallback = std::string("ch ") + std::to_string(t + 1);
    out.push_back("track " + std::to_string(t + 1) + " name=" +
                  (have ? instrumentNames_[t] : std::string("(none)")) + " shows=" +
                  (have ? instrumentNames_[t] : fallback));
  }
  return out;
}

void ArrangementView::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();
  lastPaintedBlips_ = 0;
  lastPaintedRegionPasses_ = 0;

  const QRect clip = event->rect();
  QPainter p(viewport());
  p.setRenderHint(QPainter::Antialiasing, false);  // block blips are axis-aligned; AA costs here
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.fillRect(clip, theme_.paneBg);

  if (seq_ == nullptr) {
    p.setPen(theme_.textDim);
    p.setFont(theme_.uiFont(0));
    // The empty state is the catalog's own "no song loaded" — the same sentence the Songs tab shows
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
  if (scale_ == nullptr) {
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  const int viewW = viewport()->width();
  const int viewH = viewport()->height();

  p.setFont(theme_.uiFont(-1));

  // The mute/solo letters come from the catalog's MML-gutter entries (`M` muted, `S` soloed) rather
  // than from two more literals of their own: a track state has to be spelled the same way in every
  // pane that shows it, and the arrangement rows and the MML gutter mean exactly the same thing.
  // Resolved once per paint, because the row loop below runs at frame rate.
  const QString mutedBadge = QString::fromStdString(akseq::loc::tr("mml.state.muted"));
  const QString soloBadge = QString::fromStdString(akseq::loc::tr("mml.state.solo"));
  // The W badge, from the catalog like its two siblings, so the row's three badges resolve one way.
  const QString writeBadge = QString::fromStdString(akseq::loc::tr("arrangement.write.badge"));
  // The face the region badge's rect is measured with, resolved once for the same reason the badges above
  // are: the row loop below runs at frame rate, and the badge is drawn with this face explicitly so the
  // measurement and the ink cannot disagree (a marker pass leaves its own bold face installed).
  const QFontMetrics regionBadgeMetrics(theme_.uiFont(-1, true));

  // ---- measure ruler, pinned: it does not scroll vertically ------------------------------------
  p.fillRect(QRect(0, 0, viewW, kRulerHeight), theme_.headerBg);
  p.setPen(theme_.border);
  p.drawLine(0, kRulerHeight - 1, viewW, kRulerHeight - 1);

  // HOW MANY MEASURES BETWEEN NUMBER LABELS. At a readable zoom that is one; zoomed out the labels are
  // thinned to the smallest power of two whose spacing fits the text, so the header never turns into a
  // smear (the user, 2026-10-24: "only show certain groups of numbers so when someone zooms out the
  // numbers don't all get mashed together"). Tick LINES are untouched — they are one pixel and carry the
  // grid; only the numerals are thinned.
  double pixelsPerMeasure = 0.0;
  for (std::size_t i = 1; i < layout_.measures.size(); ++i) {
    const std::int32_t gap = layout_.measures[i].tick - layout_.measures[i - 1].tick;
    if (gap > 0) {
      pixelsPerMeasure = static_cast<double>(gap) * scale_->pixelsPerTick();
      break;
    }
  }
  const int labelStride = measureLabelStride(pixelsPerMeasure);
  int lastLabelRight = -1000000;
  for (const auto& mark : layout_.measures) {
    const int x = scale_->xForTick(mark.tick);
    if (x < labelWidth_ - 1 || x > viewW) continue;
    const bool strong = mark.number > 0 && (mark.number % 4 == 1);
    p.setPen(strong ? theme_.gridLineStrong : theme_.gridLine);
    p.drawLine(x, strong ? 0 : kRulerHeight / 2, x, kRulerHeight - 1);
    if (mark.number > 0 && (mark.number - 1) % labelStride == 0) {
      const QString label = QString::number(mark.number);
      const int labelWidth = p.fontMetrics().horizontalAdvance(label);
      // The stride is chosen so this should hold; the guard is what makes the "no mash" rule true even
      // when a metre change squeezes one interval or the number grows a digit.
      if (x + 3 > lastLabelRight + 2) {
        p.setPen(strong ? theme_.textDim : theme_.textFaint);
        p.drawText(QRect(x + 3, 0, labelWidth + 2, kRulerHeight), Qt::AlignLeft | Qt::AlignVCenter,
                   label);
        lastLabelRight = x + 3 + labelWidth;
      }
    }
  }

  if (seq_ != nullptr && !seq_->markers.empty()) {
    QFont markerFont = p.font();
    markerFont.setPixelSize(10);
    markerFont.setBold(true);
    p.setFont(markerFont);
    // Ticks first, labels after: a label drawn before a later tick would have that tick's dashed line cut
    // through its text.
    for (const auto& marker : seq_->markers) {
      const int x = scale_->xForTick(marker.tick);
      if (x < labelWidth_ - 1 || x > viewW) continue;
      p.setPen(QPen(theme_.accent, 1.5, Qt::DashLine));
      p.drawLine(x, 0, x, kRulerHeight - 1);
    }
    std::vector<QRect> drawnMarkerLabels;
    for (const auto& marker : seq_->markers) {
      const int x = scale_->xForTick(marker.tick);
      if (x < labelWidth_ - 1 || x > viewW) continue;

      const QString name = QString::fromStdString(marker.name);
      const int textW = p.fontMetrics().horizontalAdvance(name);
      // No dark pill behind the marker: bold text directly on the ruler, next to its dashed tick.
      // Dense marker sets (a converted SNES stream can carry dozens) overlap; keep the first label at a
      // position and skip only the labels that would collide — the dashed ticks and the Markers tab still
      // carry every marker.
      const QRect labelRect(x + 3, 0, textW + 4, kRulerHeight);
      bool overlaps = false;
      for (const QRect& taken : drawnMarkerLabels) {
        if (taken.intersects(labelRect)) {
          overlaps = true;
          break;
        }
      }
      if (overlaps) continue;
      p.setPen(theme_.textPrimary);
      p.drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter, name);
      drawnMarkerLabels.push_back(labelRect);
    }
  }

  // UNCOUNTED LOOPS: ONE HEADER MARKER, NOT A `#loop` BADGE PER TRACK. The header draws a single bracket
  // from the earliest uncounted loop start to the latest end (the repeat glyph sits at the start); the
  // Markers tab lists every track's own loop range. Drivers that already publish Loop markers through
  // seq_->markers keep them untouched.
  if (seq_ != nullptr && !regions_.empty()) {
    std::int32_t loopStart = -1;
    std::int32_t loopEnd = -1;
    for (const RegionBox& region : regions_) {
      if (!region.uncounted) continue;
      if (loopStart < 0 || region.startTick < loopStart) loopStart = region.startTick;
      if (loopEnd < region.endTick) loopEnd = region.endTick;
    }
    bool alreadyMarked = false;
    if (loopStart >= 0) {
      for (const auto& marker : seq_->markers) {
        if (marker.tick == loopStart &&
            QString::fromStdString(marker.name).contains(QStringLiteral("Loop"), Qt::CaseInsensitive)) {
          alreadyMarked = true;
          break;
        }
      }
    }
    if (loopStart >= 0 && !alreadyMarked) {
      const int xs = scale_->xForTick(loopStart);
      const int xe = scale_->xForTick(loopEnd);
      if (xs >= labelWidth_ - 1 && xs <= viewW) {
        const QColor loopInk = theme_.accent;
        p.setPen(QPen(loopInk, 1.5, Qt::DashLine));
        p.drawLine(xs, 0, xs, kRulerHeight - 1);
        p.setPen(QPen(loopInk, 1.0));
        const int right = std::clamp(xe, labelWidth_ - 1, viewW);
        p.drawLine(xs, 1, right, 1);
        p.drawLine(xs, 1, xs, 6);
        if (xe >= labelWidth_ - 1 && xe <= viewW) p.drawLine(xe, 1, xe, 6);
        drawRepeatGlyph(p, QPoint(xs + 3, 3), 11, loopInk);
      }
    }
  }

  // ---- rows -------------------------------------------------------------------------------------
  p.save();
  p.setClipRect(0, kRulerHeight, viewW, viewH - kRulerHeight);

  for (const auto& row : layout_.rows) {
    const int y = kRulerHeight + row.y - verticalScrollBar()->value();
    if (y + row.height < kRulerHeight || y > viewH) continue;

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

    // ---- the bar grid, per row so it sits UNDER the row's notes ------------------------------------
    //
    // "The sequencer has vertical division lines per bar, these vertical lines need to show in both the
    // track list and the effects main." Drawn here — after the row's surface, before its blips — so a
    // line reads as part of the row's background, the way the notation's grid reads behind its notes.
    // Strong every fourth measure, matching the ruler's own accents above.
    for (const auto& mark : layout_.measures) {
      const int x = scale_->xForTick(mark.tick);
      if (x < labelWidth_ || x > viewW) continue;
      p.setPen(mark.number > 0 && mark.number % 4 == 1 ? theme_.gridLineStrong : theme_.gridLine);
      p.drawLine(x, y, x, y + row.height - 1);
    }

    // ---- the label column: N  <instrument>  <pan pot>  [M][S][W] ----
    const RowParts parts = rowPartsFor(row);

    if (labelWidth_ >= parts.number.right()) {
      p.setPen(muted ? theme_.textFaint : (selected ? theme_.textPrimary : theme_.textDim));
      p.drawText(parts.number, Qt::AlignLeft | Qt::AlignVCenter, QString::fromStdString(row.label));
    }

    const std::size_t trackIndex = row.track;
    const bool labelsFit = (parts.levelTrack.left() >= parts.number.right() + kPartGap);
    if (labelsFit) {
      // The INSTRUMENT NAME, which is what the user asked the row to carry. Falls back to the channel
      // number rather than to an empty field: a row whose name is blank reads as "no instrument", which is
      // a different and usually wrong statement. The fallback's WORD comes from the catalog
      // (`arrangement.row.channel`) — unlike the channel NUMBER beside it, "ch" is prose, and it was the one
      // English word this column could still show in a Japanese window. The lookup happens only on the
      // fallback branch, because this runs per row per paint.
      const QString name =
          (trackIndex < instrumentNames_.size() && !instrumentNames_[trackIndex].empty())
              ? QString::fromStdString(instrumentNames_[trackIndex])
              : QString::fromStdString(
                    akseq::loc::tr("arrangement.row.channel", {{"number", row.label}}));
      p.setPen(muted ? theme_.textFaint : (selected ? theme_.textPrimary : theme_.textDim));
      if (parts.name.width() > 0) {
        p.drawText(parts.name, Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(theme_.uiFont(-1)).elidedText(name, Qt::ElideRight, parts.name.width()));
      }

      // The per-track LEVEL, back in the row where the controls now live. NO COLOURS FOR VOLUME AMOUNTS —
      // the user: "no colours for volume amounts, the pan pot looks good, we will keep that colour, the
      // volume value should use that colour as well." So the fill uses the pan pot's own rule: the override
      // colour when the user has set one, the accent when the song's own value stands, dimmed when muted.
      p.fillRect(parts.levelTrack, theme_.panelBg);
      p.setPen(theme_.border);
      p.drawRect(parts.levelTrack.adjusted(0, 0, -1, -1));
      p.setPen(Qt::NoPen);
      const QColor mixerInk =
          muted ? theme_.textFaint
                : (trackGain(static_cast<int>(row.track)) >= 0 ? theme_.soloed : theme_.accent);
      p.fillRect(parts.levelFill, mixerInk);

      // The PAN KNOB — the same control the envelope pane's ADSR values use (`ui/knob.cpp`'s shared face),
      // per the user: "we have a knob style already in the sample/instrument tab, feel free to utilize it."
      // 0..127 with 64 as centre; the value it shows follows `parts.panValue`, which is the override when
      // one exists and the song's live pan otherwise.
      const int knobSize = std::clamp(rowHeightPx() - 6, 10, kKnobMax);
      const QRectF knobDisk(parts.panTrack.center().x() - knobSize / 2.0,
                            parts.panTrack.center().y() - knobSize / 2.0, knobSize, knobSize);
      p.setRenderHint(QPainter::Antialiasing, true);
      paintKnobFace(p, knobDisk, theme_,
                    static_cast<double>(parts.panValue) / 127.0, mixerInk,
                    knobSize >= 14 ? 2.0 : 1.0);
      p.setRenderHint(QPainter::Antialiasing, false);

      // The M and S panels, in the row where the channel is named — the user's `[M] [S]`, in that order,
      // first in the group and unchanged.
      p.setBrush(muted ? theme_.muted : theme_.controlBg);
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(parts.mute, 4, 4);
      p.setPen(muted ? theme_.windowBg : theme_.textDim);
      p.drawText(parts.mute, Qt::AlignCenter, mutedBadge);

      p.setBrush(soloed ? theme_.soloed : theme_.controlBg);
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(parts.solo, 4, 4);
      p.setPen(soloed ? theme_.windowBg : theme_.textDim);
      p.drawText(parts.solo, Qt::AlignCenter, soloBadge);

      // The W badge, LAST in the row: write mode. Lit in the solo colour when the track's bit is set,
      // because then a mixer drag WRITES the value into the sequence at the playhead — the one state in
      // which the row's controls reach the model. It is drawn last because that is where it now sits, so
      // the painter's order and the row's order are the same thing.
      const bool writing = (writeMask_ >> row.track) & 1ULL;
      p.setBrush(writing ? theme_.soloed : theme_.controlBg);
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(parts.write, 4, 4);
      p.setPen(writing ? theme_.windowBg : theme_.textFaint);
      p.drawText(parts.write, Qt::AlignCenter, writeBadge);
    }

    // A dark divider between track rows; the left track-list column gets a slightly lighter one so it
    // reads as its own pane.
    p.setPen(theme_.windowBg);
    p.drawLine(labelWidth_, y + row.height - 1, viewW, y + row.height - 1);
    p.setPen(theme_.rowLine);
    p.drawLine(0, y + row.height - 1, std::min(labelWidth_ - 1, viewW), y + row.height - 1);

    // ---- the music, over the music timeline ----
    //
    // CLIPPED TO THE BODY. Everything below is positioned from a tick, so at any scrollX it can land left of
    // the label column; without this clip it paints over the instrument names, the pan pots and the M/S
    // buttons, which is the overlap the user reported. The clip is opened here and closed after the regions,
    // so it covers the blips and the region frames and nothing else — the row's own background and its
    // separator still span the full width.
    //
    // INTERSECT, NOT REPLACE. setClipRect's default operation is ReplaceClip, which DISCARDS the outer
    // below-the-ruler clip this function saved at the top of the row loop — so a row scrolled up under the
    // measure ruler painted its blips straight over the ruler (the user: "the measure header in the track
    // list's z-index value is set low, if I scroll down the notes go over top of it"). IntersectClip keeps
    // both: the row's rectangle AND the band below the ruler.
    p.save();
    p.setClipRect(QRect(labelWidth_, y, std::max(0, viewW - labelWidth_), row.height),
                  Qt::IntersectClip);

    const QColor ink = theme_.trackColour(static_cast<int>(row.track));
    const QColor regionBase = muted ? ink.darker(180) : ink;
    // UNSELECTED CLIPS ARE DARKER; the selected track's clips keep their lighter brightness.
    const QColor clipInk = selected ? regionBase.lighter(108) : regionBase.darker(150);
    // ---- the loop regions' soft body wash, UNDER the notes -------------------------------------
    //
    // The blocks used to be a white-ish frame (`ink.lighter(140)` plus a `lighter(150)` leading edge), which
    // read as an outline fighting the coloured note texture — the user's "white outlines". A clip is now a
    // soft wash of the row's own colour under the notes, with its edge drawn in that same colour over them.
    for (const RegionBox& region : regions_) {
      if (region.track != trackIndex) continue;
      for (std::size_t pass = 0; pass < region.passes.size(); ++pass) {
        const QRect box = regionRectFor(row, region, pass);
        if (box.isEmpty() || box.right() < labelWidth_ || box.left() > viewW) continue;
        QColor fill = clipInk;
        fill.setAlpha(pass == 0 ? 44 : 22);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawRect(box);
      }
    }
    p.setPen(Qt::NoPen);
    p.setBrush(muted ? ink.darker(180) : ink);
    const auto* eventsSource =
        (timeline_ != nullptr && trackIndex < timeline_->tracks.size())
            ? &timeline_->tracks[trackIndex].events
            : (seq_ != nullptr && trackIndex < seq_->tracks.size()
                   ? &seq_->tracks[trackIndex].events
                   : nullptr);
    if (eventsSource != nullptr) {
      // The UNROLLED events (or model events when timeline is absent), so a repeated body occupies
      // the time it plays and the blips line up with the region blocks drawn over them.
      // Vertical position maps the track's pitch range (lowestKey..highestKey): higher pitch is drawn
      // higher up in the lane (smaller Y).
      const int lowKey = row.block.lowestKey;
      const int highKey = row.block.highestKey;
      const int span = std::max(highKey - lowKey, 1);
      // Fixed note blip height: notes do not stretch vertically when zooming in vertically.
      constexpr int kFixedBlipHeight = 3;
      const int h = (row.height < 16) ? 2 : kFixedBlipHeight;
      const int avail = std::max(row.height - h - 4, 1);

      int activeProgram = 0;
      for (const Event& ev : *eventsSource) {
        if (ev.opcode == 0xA1 || ev.opcode == 0xF2) {
          activeProgram = ev.operand;
          break;
        }
      }

      for (std::size_t ei = 0; ei < eventsSource->size(); ++ei) {
        const Event& e = (*eventsSource)[ei];
        if (e.opcode == 0xA1 || e.opcode == 0xF2) {
          activeProgram = e.operand;
          continue;
        }
        if (e.category != Category::Note || e.key < 0) continue;
        const int x0 = scale_->xForTick(e.tick);
        // THE SPAN THE FILE WRITES, TIES INCLUDED — not the driver's two-tick cut.
        //
        // This pane drew `e.tick + e.duration` itself, and `duration` has the driver's note-off cut applied, so
        // every blip stopped two ticks before the next note began. The user, after the same fix was made in the
        // piano roll: "it's fixed in the sequencer but not the timeline" — and this is the timeline. docs/10
        // §10.5: "the duration encodes the full span, and the two-tick cut is the driver's, not the file's".
        const int x1 = scale_->xForTick(
            e.tick + akseq::codec::akao::writtenTicksOfNote(*eventsSource, ei));
        if (x1 < labelWidth_ || x0 > viewW) continue;
        // A note is a short bar at a fixed height, which is what makes the texture readable: a two-tick
        // note must still be a visible mark.
        const double norm = (highKey == lowKey) ? 0.5 : static_cast<double>(e.key - lowKey) / span;
        const int ny = y + 2 + static_cast<int>(std::round((1.0 - norm) * avail));
        ++lastPaintedBlips_;
        const QColor blipInk = theme_.instrumentColour(activeProgram);
        p.setBrush(muted ? blipInk.darker(180) : blipInk);
        p.drawRect(QRect(x0, ny, std::max(1, x1 - x0), h));
      }
    }

    // ---- the loop regions: a coloured edge per pass, with the repeat count on the first ----
    //
    // Drawn per row rather than in one pass so a region cannot paint over a row it does not belong to.
    for (const RegionBox& region : regions_) {
      if (region.track != trackIndex) continue;
      for (std::size_t pass = 0; pass < region.passes.size(); ++pass) {
        const QRect box = regionRectFor(row, region, pass);
        if (box.isEmpty() || box.right() < labelWidth_ || box.left() > viewW) continue;
        ++lastPaintedRegionPasses_;

        // THE EDGE IS THE ROW'S OWN COLOUR, not a brightened near-white: solid on the first pass and a
        // dashed dimmer line on the repeats, the same language the rack's loop-region bands use.
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(pass == 0 ? clipInk : clipInk.darker(125), 1,
                      pass == 0 ? Qt::SolidLine : Qt::DashLine));
        p.drawRect(box.adjusted(0, 0, -1, -1));

        // A thicker leading edge in the same colour, so where a region starts is unambiguous when blocks abut.
        p.fillRect(QRect(box.left(), box.top(), std::min(3, box.width()), box.height()), clipInk);

        // THE REPEAT COUNT, in the TOP-LEFT corner of the FIRST pass: a bold repeat glyph followed by the
        // count, with no background pill. Uncounted regions show the header loop marker instead.
        const bool showBadge = pass == 0 && !region.uncounted && box.width() >= 18 &&
                               box.height() >= 10;
        if (showBadge) {
          const QString countText = QString::number(region.count);
          const QRect badgeRect = regionBadgeRect(box, countText, regionBadgeMetrics);
          const QColor badgeInk = selected ? theme_.textPrimary : theme_.textDim;
          drawRepeatGlyph(p, QPoint(badgeRect.left(), badgeRect.center().y() - kRepeatGlyphSize / 2),
                          kRepeatGlyphSize, badgeInk);
          p.save();
          p.setFont(theme_.uiFont(-1, true));
          p.setPen(badgeInk);
          p.drawText(QRect(badgeRect.left() + kRepeatGlyphSize + kRepeatGlyphGap, badgeRect.top(),
                           badgeRect.width() - kRepeatGlyphSize - kRepeatGlyphGap, badgeRect.height()),
                     Qt::AlignLeft | Qt::AlignVCenter, countText);
          p.restore();
        }
      }
    }
    p.setPen(Qt::NoPen);
    // The music's clip closes here: everything positioned from a tick has been drawn, and the row's own
    // furniture below spans the full width again.
    p.restore();
  }

  p.restore();

  // ---- NO POSITION INDICATOR IS DRAWN HERE, DELIBERATELY ----------------------------------------
  //
  // This pane used to draw its own halo, line and polygon head, from a tick the shell set to 0 at load and
  // never updated — so this indicator sat at the left edge for the entire session while the notation's
  // moved. The user's instruction is "the position indicator should be one long bar across the entire
  // screen and not unique", and three separate drawings cannot become one bar by agreeing about zoom.
  //
  // `PlayheadOverlay` draws it once, over the whole editor. Nothing here draws it.

  // ---- the label column's right edge, drawn last so rows cannot paint over it --------------------
  //
  // AND DRAWN AS A HANDLE, NOT AS A HAIRLINE. It was `p.drawLine(labelWidth_, ...)` — one pixel of a colour
  // that also draws rows, so the boundary the user is expected to drag was invisible as a control. The same
  // `kDividerThickness` the splitter handles use, in the same border colour, brightening under the pointer:
  // "it needs to thicken up like the others are".
  {
    const QRect band = labelDividerRect();
    p.fillRect(band, labelHover_ ? theme_.borderStrong : theme_.border);
  }

  // ---- THE SNAP GUIDE (the user, 2026-10-24) ----
  //
  // A vertical line at the grid line nearest the pointer, drawn over everything so the user can see where a note's
  // edge will land before committing the gesture. It is drawn from the SAME `SnapGrid` the piano roll's edits use,
  // so the sequencer's line and the notation's line cannot promise different positions.
  if (snapGrid_.enabled && snapGuideTick_ >= 0 && scale_ != nullptr) {
    const int x = scale_->xForTick(snapGuideTick_);
    if (x >= labelWidth_ && x < viewport()->width()) {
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

// ---- the label column's divider: the width the user drags -----------------------------------------
//
// The user: *"this divider between the timeline and the track list is still locked down, it needs to thicken up
// like the others are and allow me to move it (and when it moves the track name needs to expand)."* The column
// edge used to be a one-pixel `drawLine` — not a handle: nothing showed it could be grabbed and nothing could
// grab it. It is now `kDividerThickness` wide, centred on the column's edge, in the same width and hover
// colour the splitter handles use, and a press inside it drags the width. The row's own controls are laid out
// from this width, so widening the column widens the NAME box and nothing else moves.
QRect ArrangementView::labelDividerRect() const {
  const int half = metrics::kDividerThickness / 2;
  return QRect(labelWidth_ - half, 0, metrics::kDividerThickness, viewport()->height());
}

bool ArrangementView::overLabelDivider(const QPoint& pos) const {
  return labelDividerRect().contains(pos);
}

void ArrangementView::setLabelWidth(int width) {
  const int clamped = std::clamp(width, akseq::config::kMinTimelineOrigin, akseq::config::kMaxTimelineOrigin);
  if (clamped == labelWidth_) return;
  labelWidth_ = clamped;
  // THE LAYOUT MOVES WITH THE COLUMN, not just the paint: `rowPartsFor` derives every row rect from this
  // width, so the name box takes the space the controls leave and the hit tests stay on the drawn controls.
  rebuildLayout();
  viewport()->update();
  emit labelWidthChanged(labelWidth_);
}

void ArrangementView::mousePressEvent(QMouseEvent* event) {
  // THE TRACK-LIST DIVIDER IS CHROME, NOT SONG CONTENT, so it is hit-tested BEFORE the "is there a sequence" guard
  // below. It used to sit after it, which made the divider inert on an empty app — and `--selftest-dividers`, which
  // deliberately loads nothing ("needs nothing" in tools/selftests_all.ps1), is exactly that state: the check
  // reported a 263 -> 263 px no-op even though the drag works perfectly once a song is open. The pane is hidden
  // with no song, so nothing else here can run anyway; moving one hit test above the guard costs nothing and makes
  // the gesture's availability independent of the load state.
  if (event->button() == Qt::LeftButton) {
    const QPoint pos = event->position().toPoint();
    if (overLabelDivider(pos)) {
      labelDragActive_ = true;
      labelDragStartX_ = pos.x();
      labelDragStartWidth_ = labelWidth_;
      setCursor(Qt::SplitHCursor);
      return;
    }
  }
  if (seq_ == nullptr || event->button() != Qt::LeftButton || scale_ == nullptr) {
    QAbstractScrollArea::mousePressEvent(event);
    return;
  }
  if (!hasLayout_) rebuildLayout();

  const QPoint pos = event->position().toPoint();

  // THE RULER SEEKS, and this must come BEFORE the row lookup: the ruler has no row, so `rowAtPoint` returns -1
  // and the old code returned there, leaving a press on the ruler strip with no effect.
  if (pos.y() < kRulerHeight && pos.x() >= labelWidth_) {
    draggingSeek_ = true;
    seekFromX(pos.x());
    return;
  }

  const int index = rowAtPoint(pos);
  if (index < 0) return;

  const auto& trackRow = layout_.rows[static_cast<std::size_t>(index)];
  const int track = static_cast<int>(trackRow.track);
  const RowParts parts = rowPartsFor(trackRow);

  // Controls live in the left label column (`x < labelWidth_`).
  if (pos.x() < labelWidth_) {
    // The controls are tested with the SAME rectangles the painter used, so a click cannot land on a
    // control that is not where it was drawn.
    if (parts.mute.contains(pos)) {
      emit muteToggled(track);
      return;
    }
    if (parts.solo.contains(pos)) {
      emit soloToggled(track);
      return;
    }
    // The W badge toggles write mode for this track: with it on, a mixer drag on this row ALSO writes the
    // value into the sequence at the playhead (the shell does the model write, on release, as one undo
    // step). With it off — the default — a drag only rides the live mix and the song's file is untouched.
    if (parts.write.contains(pos)) {
      writeMask_ ^= (1ULL << trackRow.track);
      emit mixerHint(QString::fromStdString(akseq::loc::tr(
          ((writeMask_ >> trackRow.track) & 1ULL) != 0 ? "arrangement.write.on"
                                                       : "arrangement.write.off",
          {{"track", std::to_string(track + 1)}})));
      viewport()->update();
      return;
    }

    // The level bar is tested first: the two pots are adjacent, so their grab rectangles overlap
    // vertically, and a press between them must go to the one whose x it is in.
    if (parts.levelTrack.adjusted(-3, -6, 3, 6).contains(pos)) {
      drag_ = Drag::Level;
      dragTrack_ = track;
      applyMixerDrag(pos);
      return;
    }
    if (parts.panTrack.adjusted(-3, -6, 3, 6).contains(pos)) {
      drag_ = Drag::Pan;
      dragTrack_ = track;
      applyMixerDrag(pos);
      return;
    }
  }

  // THE REGION BLOCK IS THE CLICK TARGET, and a press on it both selects the track and asks for its
  // repeat count to change.
  //
  // The user: "our note track regions should be moveable squares .. Repeated notation sequences should
  // show a #x in the top left corner showing how many times the region repeats". The Win32 shell made the
  // badge itself the control — a press cycled the count through {2,3,4,6,8,16,32,64,256} with Shift
  // reversing, and the status line said "repeat x4 (was x2)" (app/main.cpp:8615-8639). That is what the
  // `#x` is FOR: a block that shows a number is a block someone will want to change, and the number is
  // the thing to grab.
  //
  // The click is tested against the BADGE first and the block second, because a region can be a few pixels
  // wide at a low zoom and the badge is the part the user aimed at. The badge rect is the PAINTED one —
  // `regionBadgeRect` with the same measuring face — so a click cannot land on the pill and miss it.
  for (const RegionBox& region : regions_) {
    if (region.track != trackRow.track) continue;
    bool onBadge = false;
    bool onBlock = false;
    for (std::size_t pass = 0; pass < region.passes.size(); ++pass) {
      const QRect box = regionRectFor(trackRow, region, pass);
      if (box.isEmpty()) continue;
      if (box.contains(pos)) onBlock = true;
      const bool showBadge = pass == 0 && !region.uncounted && box.width() >= 18 &&
                             box.height() >= 10;
      if (showBadge) {
        const QString countText = QString::number(region.count);
        if (regionBadgeRect(box, countText, QFontMetrics(theme_.uiFont(-1, true))).contains(pos)) {
          onBadge = true;
        }
      }
    }
    if (!onBadge && !onBlock) continue;

    setSelectedTrack(track);
    emit trackSelected(track);
    if (onBadge) {
      const bool backwards = (QApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
      emit regionRepeatRequested(region.track, region.modelStartTick, region.modelEndTick,
                                 nextRepeatCount(region.count, backwards));
      return;
    }
    // Clicking a region block both selects the track for the Piano Roll and moves the playhead there, while
    // keeping horizontal drag reserved for repositioning the region.
    seekFromX(pos.x());
    drag_ = Drag::Region;
    dragTrack_ = track;
    dragRegionStart_ = region.modelStartTick;
    dragRegionEnd_ = region.modelEndTick;
    dragRegionWantTick_ = region.modelStartTick;
    dragRegionGrabX_ = pos.x();
    return;
  }
  // A press on the note texture or lane to the right of the controls BOTH selects the track for the Piano Roll
  // and jumps/scrubs the playhead to the clicked tick.
  if (pos.x() >= labelWidth_) {
    setSelectedTrack(track);
    emit trackSelected(track);
    draggingSeek_ = true;
    seekFromX(pos.x());
  }
}

void ArrangementView::applyMixerDrag(const QPoint& pos) {
  if (dragTrack_ < 0) return;
  for (const auto& r : layout_.rows) {
    if (static_cast<int>(r.track) != dragTrack_) continue;
    const RowParts parts = rowPartsFor(r);
    if (drag_ == Drag::Level) {
      // 0..127 — the value handed straight to the Player, which is the whole point: what the bar shows
      // and what the audio uses are the same number in the same unit.
      const int gain = valueForX(parts.levelTrack, pos.x());
      gain_[static_cast<std::size_t>(dragTrack_)] = gain;
      emit gainChanged(dragTrack_, gain_[static_cast<std::size_t>(dragTrack_)]);
      emit mixerHint(QString::fromStdString(akseq::loc::tr(
          "arrangement.level.hint",
          {{"track", std::to_string(dragTrack_ + 1)},
           {"value", std::to_string(gain_[static_cast<std::size_t>(dragTrack_)])}})));
    } else if (drag_ == Drag::Pan) {
      // 0..127 with 64 as centre — the Player's own units and the same ones the song's 0xAA/0xAB events
      // use, so a pan of 64 means "centre" to the pot, the model and the audio alike.
      const int pan = valueForX(parts.panTrack, pos.x());
      pan_[static_cast<std::size_t>(dragTrack_)] = pan;
      emit panChanged(dragTrack_, pan_[static_cast<std::size_t>(dragTrack_)]);
      const int v = pan_[static_cast<std::size_t>(dragTrack_)];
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
  // THE SNAP GUIDE FIRST: it follows the pointer on every move, drag or hover, which is exactly when the user is
  // deciding where an edge will land.
  updateSnapGuide(event->position().toPoint().x());
  // THE DIVIDER DRAG OWNS THE GESTURE while it is active, and a bare hover near the edge offers the resize
  // cursor - a handle nobody can see is a handle nobody uses.
  if (labelDragActive_) {
    const int x = event->position().toPoint().x();
    setLabelWidth(labelDragStartWidth_ + (x - labelDragStartX_));
    return;
  }
  {
    const bool over = overLabelDivider(event->position().toPoint());
    if (over != labelHover_) {
      labelHover_ = over;
      viewport()->update();
    }
    setCursor(over ? Qt::SplitHCursor : Qt::ArrowCursor);
  }
  // DRAGGING THE RULER SCRUBS, which is what a ruler is for. Only while the button is held, so a bare hover
  // cannot move the position.
  if (draggingSeek_) {
    seekFromX(event->position().toPoint().x());
    return;
  }
  if (drag_ == Drag::Region) {
    // ACCUMULATED, NOT APPLIED. The distance the pointer has travelled is turned into a tick offset here and
    // the model is left alone until release — see the signal's declaration for why one write per gesture
    // rather than per move.
    if (scale_ != nullptr) {
      const double ppt = scale_->pixelsPerTick();
      if (ppt > 0.0) {
        const double draggedTicks = static_cast<double>(event->position().toPoint().x() - dragRegionGrabX_) / ppt;
        const std::int32_t want =
            dragRegionStart_ + static_cast<std::int32_t>(std::lround(draggedTicks));
        if (want != dragRegionWantTick_) {
          dragRegionWantTick_ = want;
          viewport()->update();
        }
      }
    }
    return;
  }
  if (drag_ != Drag::None) {
    applyMixerDrag(event->position().toPoint());
    return;
  }
  QAbstractScrollArea::mouseMoveEvent(event);
}

void ArrangementView::mouseReleaseEvent(QMouseEvent* event) {
  // The divider's gesture ends here: the width was applied on every move, so there is nothing left to do but
  // drop the drag state and let the pointer decide its own cursor again.
  if (labelDragActive_) {
    labelDragActive_ = false;
    const bool over = overLabelDivider(event->position().toPoint());
    labelHover_ = over;
    setCursor(over ? Qt::SplitHCursor : Qt::ArrowCursor);
    viewport()->update();
    return;
  }
  draggingSeek_ = false;
  if (drag_ == Drag::Region) {
    const int track = dragTrack_;
    const std::int32_t want = dragRegionWantTick_;
    const std::int32_t was = dragRegionStart_;
    const std::int32_t end = dragRegionEnd_;
    drag_ = Drag::None;
    dragTrack_ = -1;
    // ONE COMMIT PER GESTURE, and only if the pointer actually moved the region.
    if (track >= 0 && want != was) {
      emit regionMoveRequested(static_cast<std::size_t>(track), was, end, want);
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }
  if (drag_ == Drag::Level || drag_ == Drag::Pan) {
    const int track = dragTrack_;
    const Drag kind = drag_;
    drag_ = Drag::None;
    dragTrack_ = -1;
    // WRITE MODE COMMITS ONCE, ON RELEASE. The drag itself already rode the live mix (that is what
    // `gainChanged`/`panChanged` did per move); with the track's W bit set, the final value is ALSO
    // written into the sequence at the playhead — one signal, one undo step, the same rule the region
    // gestures follow. Without the bit, nothing reaches the model: the user's "changing them should not
    // update the sequence, except when a W button is enabled".
    if (track >= 0 && ((writeMask_ >> track) & 1ULL) != 0) {
      if (kind == Drag::Level) {
        emit volumeWriteRequested(track, trackGain(track));
      } else {
        emit panWriteRequested(track, trackPan(track));
      }
    }
    QAbstractScrollArea::mouseReleaseEvent(event);
    return;
  }
  drag_ = Drag::None;
  dragTrack_ = -1;
  QAbstractScrollArea::mouseReleaseEvent(event);
}

void ArrangementView::wheelEvent(QWheelEvent* event) {
  // Ctrl+wheel ZOOMS, about the pointer, on the shared axis — so the notation follows. A bare wheel is a
  // scroll and goes to the base class, which is the idiom the notation already uses; two panes that
  // zoomed on different gestures would be two panes with different scales.
  if (!(event->modifiers() & Qt::ControlModifier) || scale_ == nullptr) {
    QAbstractScrollArea::wheelEvent(event);
    return;
  }
  const double delta = event->angleDelta().y();
  if (delta == 0) {
    QAbstractScrollArea::wheelEvent(event);
    return;
  }
  // SIZED BY THE DELTA and ANIMATED: the wheel sets a target on the shared axis and the shell's zoom
  // pump glides to it, anchored here — see `zoomFactorForWheelDelta` and `TimelineScale::zoomToward`.
  auto* mutableScale = const_cast<TimelineScale*>(scale_);
  mutableScale->zoomToward(zoomFactorForWheelDelta(delta), event->position().x());
  emit scaleChanged();
  event->accept();
}

void ArrangementView::leaveEvent(QEvent* event) {
  if (labelHover_) {
    labelHover_ = false;
    viewport()->update();
  }
  setCursor(Qt::ArrowCursor);
  if (hoverTrack_ != -1) {
    hoverTrack_ = -1;
    viewport()->update();
  }
  // THE SNAP GUIDE BELONGS TO THE POINTER (the user, 2026-10-24), so it leaves with it: a line left behind would
  // be advertising a snap position the user is no longer pointing at.
  if (snapGuideTick_ != -1) {
    snapGuideTick_ = -1;
    viewport()->update();
  }
  QAbstractScrollArea::leaveEvent(event);
}

}  // namespace akseq::ui
