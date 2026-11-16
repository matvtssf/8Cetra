#include "tracker_view.h"
#include "dialog_chrome.h"

#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"

#include <QAbstractScrollArea>
#include <QApplication>  // the headless check posts a real mouse press at a channel header
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace akseq::ui {

namespace {

static const char* const kPitchNames[12] = {
    "C-", "C#", "D-", "D#", "E-", "F-", "F#", "G-", "G#", "A-", "A#", "B-"
};

QString formatTrackerNote(int key) {
  // THE NOTE-CUT SENTINEL IS -2, WHICH IS NEGATIVE TOO. The old order tested `key < 0` first, so the
  // `== -2` branch was unreachable and a cut rendered as "..." exactly like "no note here".
  if (key == -2) return QStringLiteral("===");  // note off / cut
  if (key < 0) return QStringLiteral("...");
  const int pitch = key % 12;
  const int octave = std::clamp(key / 12 - 1, 0, 9);
  return QStringLiteral("%1%2").arg(QString::fromLatin1(kPitchNames[pitch])).arg(octave);
}

QString formatHexByte(int val) {
  if (val < 0) return QStringLiteral("..");
  return QStringLiteral("%1").arg(val, 2, 16, QLatin1Char('0')).toUpper();
}

constexpr int kHeaderHeight = 26;
// THE ROW GUTTER, IN CHARACTER SLOTS. The user, 2026-10-24: "widen the column so people can read the
// MMM:BB:TTT better", and the shape the example rows set:
//
//     0000 001:01:000     <- a MEASURE row: row index, then measure:beat:tick
//     0001     01:012     <- any other row: the measure field is BLANK, beat:tick still prints
//
// so the gutter must hold "0000 " + "000:" + "01:000" = 15 slots. The width is computed from the font once
// (`rowHeaderWidth_`) and every column width is a count of slots, never a measured string, which is what the
// user asked for when they said the columns "should not shift if a font changes or text changes".
constexpr int kRowGutterSlots = 15;
// The data fields of one channel, in slots: NOTE, INST, VOL. The polyphonic NOTE sub-columns are 4 slots
// each; a one-slot gutter separates every field, so the column is `4*polyphony + 1 + 4 + 1 + 4` slots.
//
// INST AND VOL ARE FOUR SLOTS, NOT TWO, AND THAT IS A LOCALISATION DECISION: their data is two hex digits,
// but the Japanese captions (音色 / 音量) are two full-width glyphs — a full-width glyph is about two mono
// slots, so two of them need four. At three slots they elided to "音…", a channel header that says nothing.
// The count is FIXED, so the columns are identical in en and ja (the user's "columns static if text changes").
constexpr int kNoteSlots = 4;
constexpr int kInstSlots = 4;
constexpr int kVolSlots = 4;
constexpr int kFieldGapSlots = 1;

struct TrackColumn {
  int trackIndex = 0;
  QString name;
  int polyphony = 1;
};

struct CellEntry {
  int key = -1;
  int program = -1;
  int velocity = -1;
  bool isCut = false;
  bool hasMultiple = false;
};

}  // namespace

// -------------------------------------------------------------------------------------------------
// TrackerGrid — the scrollable pattern/stream grid
// -------------------------------------------------------------------------------------------------
class TrackerGrid : public QAbstractScrollArea {
 public:
  explicit TrackerGrid(QWidget* parent = nullptr) : QAbstractScrollArea(parent) {
    setObjectName(QStringLiteral("trackerGrid"));
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setFocusPolicy(Qt::StrongFocus);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
    viewport()->setMouseTracking(true);

    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) { viewport()->update(); });
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this](int) { viewport()->update(); });

    setTheme(Theme::dark());
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    font_ = Theme::monoFont();
    const QFontMetrics metrics(font_);
    charW_ = std::max(1, metrics.horizontalAdvance(QLatin1Char('0')));
    rowHeight_ = metrics.height() + 3;
    baseline_ = (rowHeight_ + metrics.ascent() - metrics.descent()) / 2;
    // THE GUTTER IS A SLOT COUNT (see kRowGutterSlots): widening it is one number, and the draw code and the
    // scroll range read the same value so a longer stamp can never be clipped by a stale constant.
    rowHeaderWidth_ = charW_ * kRowGutterSlots + 10;
    updateScrollBars();
    viewport()->update();
  }

  // MUTE / SOLO AS THE HEADERS SHOW THEM. The masks are the shell's own (the same pair the arrangement's M/S
  // buttons drive), so a header's state and a mixer button's state cannot disagree.
  void setMuteSoloState(std::uint64_t muted, std::uint64_t solo) {
    mutedMask_ = muted;
    soloMask_ = solo;
    viewport()->update();
  }

  void setSequence(const akseq::codec::akao::Sequence* seq) {
    seq_ = seq;
    rebuild();
  }

  void setProgramLabels(const QStringList& labels) {
    programLabels_ = labels;
    viewport()->update();
  }

  void setDriver(const akseq::config::MusicSystemDriver* driver) {
    driver_ = driver;
    rebuild();
  }

  // THE IT VELOCITY LANE (2026-11-03 audit). The rows read the table, so a new table means a rebuild; the
  // pointer is not owned.
  void setNoteVelocities(const akseq::edit::NoteVelocities* velocities) {
    if (velocities_ == velocities) return;
    velocities_ = velocities;
    rebuild();
  }

  void setPlayheadTick(std::int32_t tick) {
    const int newRow = ticksPerRow_ > 0 ? (tick / ticksPerRow_) : 0;
    if (newRow == currentPlayheadRow_) return;
    currentPlayheadRow_ = newRow;

    // Follow playhead if visible
    if (autoFollow_ && totalRows_ > 0) {
      const int targetY = newRow * rowHeight_;
      const int viewH = viewport()->height();
      const int curY = verticalScrollBar()->value();
      if (targetY < curY || targetY > curY + viewH - rowHeight_ * 2) {
        verticalScrollBar()->setValue(std::max(0, targetY - viewH / 2));
      }
    }
    viewport()->update();
  }

  [[nodiscard]] bool polyphonyExpanded() const noexcept { return expandPolyphony_; }
  void setPolyphonyExpanded(bool expanded) {
    if (expandPolyphony_ == expanded) return;
    expandPolyphony_ = expanded;
    rebuild();
  }

  void setAutoFollow(bool follow) { autoFollow_ = follow; }
  [[nodiscard]] bool autoFollow() const noexcept { return autoFollow_; }

  std::function<void(std::int32_t)> seekCallback;
  // THE CHANNEL HEADER'S THREE GESTURES (the user, 2026-10-24): "Left click = toggle mute. Middle Click =
  // Solo that channel. Right click = unmute all channels." The grid reports; the shell applies, through the
  // same handlers the arrangement's M/S buttons and the MML pane's `#track` headers call.
  std::function<void(int)> muteToggleCallback;
  std::function<void(int)> soloToggleCallback;
  std::function<void()> clearMutesCallback;

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QAbstractScrollArea::resizeEvent(event);
    updateScrollBars();
  }

  void mousePressEvent(QMouseEvent* event) override {
    const QPoint pos = event->position().toPoint();
    // A CLICK IN THE HEADER STRIP IS A CHANNEL GESTURE, not a seek. The gutter (row stamps) is not a channel,
    // so a click there falls through to the seek path below rather than muting channel 1.
    if (pos.y() < kHeaderHeight) {
      const int track = columnAtX(pos.x() + horizontalScrollBar()->value());
      if (track >= 0) {
        if (event->button() == Qt::LeftButton && muteToggleCallback) {
          muteToggleCallback(track);
        } else if (event->button() == Qt::MiddleButton && soloToggleCallback) {
          soloToggleCallback(track);
        } else if (event->button() == Qt::RightButton && clearMutesCallback) {
          clearMutesCallback();
        }
        event->accept();
        return;
      }
    }
    if (event->button() == Qt::LeftButton) {
      const int clickY = pos.y();
      if (clickY >= kHeaderHeight && rowHeight_ > 0) {
        const int row = (clickY - kHeaderHeight + verticalScrollBar()->value()) / rowHeight_;
        if (row >= 0 && row < totalRows_) {
          const std::int32_t targetTick = row * ticksPerRow_;
          if (seekCallback) seekCallback(targetTick);
          viewport()->update();
          return;
        }
      }
    }
    QAbstractScrollArea::mousePressEvent(event);
  }

  void wheelEvent(QWheelEvent* event) override {
    QAbstractScrollArea::wheelEvent(event);
  }

  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(viewport());
    p.fillRect(viewport()->rect(), theme_.paneBg);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setFont(font_);

    const int viewW = viewport()->width();
    const int viewH = viewport()->height();
    const int scrollX = horizontalScrollBar()->value();
    const int scrollY = verticalScrollBar()->value();

    if (seq_ == nullptr || columns_.empty() || totalRows_ <= 0) {
      p.setPen(theme_.textFaint);
      p.drawText(viewport()->rect(), Qt::AlignCenter,
                 QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
      return;
    }

    const int firstRow = std::max(0, scrollY / rowHeight_);
    const int lastRow = std::min(totalRows_ - 1, (scrollY + viewH) / rowHeight_ + 1);
    const int ticksPerMeasure = ticksPerBeat_ * beatsPerMeasure_;

    // 1. Draw Rows
    for (int r = firstRow; r <= lastRow; ++r) {
      const int rowY = r * rowHeight_ - scrollY + kHeaderHeight;
      if (rowY + rowHeight_ < kHeaderHeight || rowY > viewH) continue;

      const std::int32_t rowTick = r * ticksPerRow_;
      const bool isPlayhead = (r == currentPlayheadRow_);
      // MEASURE AND BEAT LINES COME FROM THE TICK, not from a row count: a song whose metre changes still
      // draws its bar lines where the metre puts them.
      const bool isMeasure = (rowTick % ticksPerMeasure) == 0;
      const bool isBeat = (rowTick % ticksPerBeat_) == 0;

      // Background row tint
      QRect rowRect(0, rowY, viewW, rowHeight_);
      if (isPlayhead) {
        QColor playBg = theme_.playhead;
        playBg.setAlpha(60);
        p.fillRect(rowRect, playBg);
      } else if (isMeasure) {
        QColor barBg = theme_.panelAltBg;
        barBg.setAlpha(80);
        p.fillRect(rowRect, barBg);
        p.setPen(theme_.gridLineStrong);
        p.drawLine(0, rowY, viewW, rowY);
      } else if (isBeat) {
        QColor beatBg = theme_.panelAltBg;
        beatBg.setAlpha(35);
        p.fillRect(rowRect, beatBg);
        p.setPen(theme_.gridLine);
        p.drawLine(0, rowY, viewW, rowY);
      }

      // THE ROW STAMP (the user, 2026-10-24). A measure row carries its measure as well:
      //     0000 001:01:000
      //     0001     01:012      <- the measure field is BLANK, beat:tick still print
      // The measure field is FOUR slots ("001:") on every row — filled on a bar line, spaces elsewhere — which
      // is what keeps the beats and ticks of every row in one column.
      const int measureNum = (rowTick / ticksPerMeasure) + 1;
      const int beatNum = ((rowTick % ticksPerMeasure) / ticksPerBeat_) + 1;
      const int tickInBeat = rowTick % ticksPerBeat_;

      p.setPen(isPlayhead ? theme_.textPrimary : (isMeasure ? theme_.textDim : theme_.textFaint));
      const QString rowLabel =
          isMeasure
              ? QStringLiteral("%1 %2:%3:%4")
                    .arg(r, 4, 10, QLatin1Char('0'))
                    .arg(measureNum, 3, 10, QLatin1Char('0'))
                    .arg(beatNum, 2, 10, QLatin1Char('0'))
                    .arg(tickInBeat, 3, 10, QLatin1Char('0'))
              : QStringLiteral("%1     %2:%3")
                    .arg(r, 4, 10, QLatin1Char('0'))
                    .arg(beatNum, 2, 10, QLatin1Char('0'))
                    .arg(tickInBeat, 3, 10, QLatin1Char('0'));
      p.drawText(QRect(6 - scrollX, rowY, rowHeaderWidth_ - 10, rowHeight_),
                 Qt::AlignLeft | Qt::AlignVCenter, rowLabel);

      // Data cells
      const auto rowIt = rowData_.find(r);
      const bool hasData = (rowIt != rowData_.end());

      int curX = rowHeaderWidth_ - scrollX;
      int subColIndex = 0;

      for (std::size_t c = 0; c < columns_.size(); ++c) {
        const auto& col = columns_[c];
        const int colW = columnWidth(col);
        const Fields f = fieldsFor(col, curX);

        // Draw vertical channel separator
        p.setPen(theme_.border);
        p.drawLine(curX, rowY, curX, rowY + rowHeight_);

        for (int pSub = 0; pSub < col.polyphony; ++pSub) {
          CellEntry cell;
          if (hasData && subColIndex < static_cast<int>(rowIt->second.size())) {
            cell = rowIt->second[static_cast<std::size_t>(subColIndex)];
          }
          ++subColIndex;

          const int noteX = f.noteX + pSub * (charW_ * kNoteSlots);
          // Note
          if (cell.key >= 0) {
            p.setPen(theme_.textPrimary);
            QString noteStr = formatTrackerNote(cell.key);
            if (cell.hasMultiple && !expandPolyphony_) noteStr += QLatin1Char('+');
            p.drawText(QRect(noteX, rowY, charW_ * kNoteSlots, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, noteStr);
          } else if (cell.key == -2) {
            p.setPen(theme_.textDim);
            p.drawText(QRect(noteX, rowY, charW_ * 4, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("==="));
          } else {
            p.setPen(theme_.textFaint);
            p.drawText(QRect(noteX, rowY, charW_ * 4, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("..."));
          }
        }

        // Instrument & Volume: their positions come from the SAME `Fields` the column width is made of, so a
        // caption, a polyphonic sub-column or a font cannot move them independently of the column.
        const int instX = f.instX;
        const int volX = f.volX;

        CellEntry firstCell;
        if (hasData && (subColIndex - col.polyphony) < static_cast<int>(rowIt->second.size())) {
          firstCell = rowIt->second[static_cast<std::size_t>(subColIndex - col.polyphony)];
        }

        // Inst
        if (firstCell.program >= 0) {
          p.setPen(theme_.accent);
          p.drawText(QRect(instX, rowY, charW_ * kInstSlots, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter,
                     formatHexByte(firstCell.program));
        } else {
          p.setPen(theme_.textFaint);
          p.drawText(QRect(instX, rowY, charW_ * kInstSlots, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral(".."));
        }

        // Vol
        if (firstCell.velocity >= 0) {
          p.setPen(theme_.accentHover);
          p.drawText(QRect(volX, rowY, charW_ * kVolSlots, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter,
                     formatHexByte(firstCell.velocity));
        } else {
          p.setPen(theme_.textFaint);
          p.drawText(QRect(volX, rowY, charW_ * kVolSlots, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter,
                     QStringLiteral(".."));
        }

        curX += colW;
      }
    }

    // 2. THE HEADER STRIP (pinned to the top). The user asked for the ROW / BAR.BT captions to GO, so the
    // gutter's header is left blank — the row stamps in the gutter say what they are.
    p.fillRect(QRect(0, 0, viewW, kHeaderHeight), theme_.panelBg);
    p.setPen(theme_.borderStrong);
    p.drawLine(0, kHeaderHeight - 1, viewW, kHeaderHeight - 1);
    p.setPen(theme_.border);
    p.drawLine(rowHeaderWidth_ - scrollX, 0, rowHeaderWidth_ - scrollX, kHeaderHeight);

    int headerX = rowHeaderWidth_ - scrollX;
    for (std::size_t c = 0; c < columns_.size(); ++c) {
      const auto& col = columns_[c];
      const int colW = columnWidth(col);
      const Fields f = fieldsFor(col, headerX);
      const std::uint64_t bit = (col.trackIndex >= 0 && col.trackIndex < 64)
                                    ? (std::uint64_t{1} << col.trackIndex)
                                    : 0;
      const bool muted = bit != 0 && (mutedMask_ & bit) != 0;
      const bool soloed = bit != 0 && (soloMask_ & bit) != 0;

      p.setPen(theme_.border);
      p.drawLine(headerX, 0, headerX, kHeaderHeight);

      // THE M / S BADGE, TOP RIGHT (the user, 2026-10-24): "Match the mute and solo colours from the
      // sequencer. Instead of striking out the text and using the orange border, just put a red 'M' or orange
      // 'S' badge in the top right corner of the channel header, utilizing the same colours as the sequencer
      // tab." The colours ARE the sequencer's — `theme_.muted` / `theme_.soloed`, the same two brushes the
      // arrangement's [M] and [S] panels use — and so are the letters (`mml.state.muted` / `mml.state.solo`),
      // so the badge says exactly what the mixer button says. A muted AND soloed channel shows both, in the
      // sequencer's own [M][S] order, right-aligned.
      const int badgeSize = 11;
      const int badgeTop = 1;
      const QString muteBadge = QString::fromStdString(akseq::loc::tr("mml.state.muted"));
      const QString soloBadge = QString::fromStdString(akseq::loc::tr("mml.state.solo"));
      int badgeRight = headerX + std::max(0, colW - 3);
      const auto drawBadge = [&](bool lit, const QColor& litColour, const QString& letter) {
        if (!lit) return;
        const QRect r(badgeRight - badgeSize, badgeTop, badgeSize, badgeSize);
        p.setPen(Qt::NoPen);
        p.setBrush(litColour);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.drawRoundedRect(r, 4, 4);
        p.setRenderHint(QPainter::Antialiasing, false);
        // The letter in the window's own background colour, the same contrast rule the arrangement uses
        // (`theme_.windowBg` over the lit panel).
        p.setPen(theme_.windowBg);
        QFont badgeFont = font_;
        badgeFont.setBold(true);
        p.setFont(badgeFont);
        p.drawText(r, Qt::AlignCenter, letter);
        p.setFont(font_);
        badgeRight -= badgeSize + 2;
      };
      drawBadge(muted, theme_.muted, muteBadge);
      drawBadge(soloed, theme_.soloed, soloBadge);

      // "CHANNEL n" — the user asked for the long form: "Write out CHANNEL 1, CHANNEL 2, etc no shortforms".
      // The title is CLIPPED short of the badges so the two can never overlap; the state is the badge's job now,
      // not the title's colour, so the text stays the accent colour whether or not the channel is muted.
      const int reservedRight = (muted ? badgeSize + 2 : 0) + (soloed ? badgeSize + 2 : 0);
      p.setPen(theme_.accent);
      p.save();
      p.setClipRect(QRect(headerX + 4, 1, std::max(0, colW - 8 - reservedRight), 12));
      p.drawText(QRect(headerX + 4, 1, std::max(0, colW - 8 - reservedRight), 12),
                 Qt::AlignLeft | Qt::AlignVCenter,
                 QString::fromStdString(akseq::loc::tr(
                     "tracker.col.channel", {{"number", std::to_string(col.trackIndex + 1)}})));
      p.restore();

      // THE FIELD CAPTIONS, in the running language: the user asked for "NOTE IN VL" to be the Japanese
      // equivalents under a JP locale. Each caption is CLIPPED to its own field's rect, so a translation
      // longer than its slot is cut rather than painted over the next field — and because the geometry above
      // is slot arithmetic that never reads the text, no translation can move a column.
      p.setPen(theme_.textFaint);
      const auto caption = [&](const QString& text, const QRect& rect) {
        p.save();
        p.setClipRect(rect);
        p.drawText(rect, Qt::AlignLeft | Qt::AlignVCenter, text);
        p.restore();
      };
      for (int pSub = 0; pSub < col.polyphony; ++pSub) {
        const QString noteCaption =
            col.polyphony > 1
                ? QStringLiteral("%1%2").arg(QString::fromStdString(akseq::loc::tr("tracker.col.note")))
                      .arg(pSub + 1)
                : QString::fromStdString(akseq::loc::tr("tracker.col.note"));
        caption(noteCaption,
                QRect(f.noteX + pSub * (charW_ * kNoteSlots), 13, charW_ * kNoteSlots, 12));
      }
      caption(QString::fromStdString(akseq::loc::tr("tracker.col.inst")),
              QRect(f.instX, 13, charW_ * kInstSlots, 12));
      caption(QString::fromStdString(akseq::loc::tr("tracker.col.vol")),
              QRect(f.volX, 13, charW_ * kVolSlots, 12));

      headerX += colW;
    }
  }

 private:
  // WHERE A CHANNEL'S THREE FIELDS START, in viewport pixels, for a column whose left edge is `curX`. One
  // statement of the layout, read by the row painter AND the header painter, so a field caption can never sit
  // over the wrong field — and every offset is a slot count, so no text can move it.
  struct Fields {
    int noteX = 0;
    int instX = 0;
    int volX = 0;
  };

  [[nodiscard]] Fields fieldsFor(const TrackColumn& col, int curX) const {
    Fields f;
    const int pad = 4;
    f.noteX = curX + pad;
    f.instX = f.noteX + charW_ * (kNoteSlots * col.polyphony + kFieldGapSlots);
    f.volX = f.instX + charW_ * (kInstSlots + kFieldGapSlots);
    return f;
  }

  [[nodiscard]] int columnWidth(const TrackColumn& col) const {
    // NOT `slots`: Qt defines `slots` as a macro, so a local of that name compiles to `const int = ...`.
    const int slotCount =
        kNoteSlots * col.polyphony + kFieldGapSlots + kInstSlots + kFieldGapSlots + kVolSlots;
    return charW_ * slotCount + 8;  // 4px of padding at each end of the channel
  }

  // The track whose header contains viewport x `x` (already in content coordinates), or -1 for the gutter and
  // for the empty space past the last channel.
  [[nodiscard]] int columnAtX(int x) const {
    if (x < rowHeaderWidth_) return -1;
    int curX = rowHeaderWidth_;
    for (const auto& col : columns_) {
      const int w = columnWidth(col);
      if (x >= curX && x < curX + w) return col.trackIndex;
      curX += w;
    }
    return -1;
  }

  // THE HEADER'S CENTRE FOR A TRACK, in viewport coordinates, and a REAL click posted there. Used by the
  // headless check: the point is derived from the SAME geometry the painter uses, so a hit test that agreed
  // with a hand-written coordinate but disagreed with the drawing would fail here.
  //
  // PUBLIC because TrackerView's seam forwards to it; the two are a test surface, not part of the paint.
 public:
  [[nodiscard]] QPoint headerCenterForTrack(int track) const {
    int curX = rowHeaderWidth_ - horizontalScrollBar()->value();
    for (const auto& col : columns_) {
      const int w = columnWidth(col);
      if (col.trackIndex == track) return QPoint(curX + w / 2, kHeaderHeight / 2);
      curX += w;
    }
    return QPoint(-1, -1);
  }

  bool postHeaderClick(int track, int button) {
    const QPoint centre = headerCenterForTrack(track);
    if (centre.x() < 0) return false;
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(centre), QPointF(centre),
                      static_cast<Qt::MouseButton>(button), Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(viewport(), &press);
    return true;
  }

 private:
  [[nodiscard]] int totalWidth() const {
    int w = rowHeaderWidth_;
    for (const auto& col : columns_) {
      w += columnWidth(col);
    }
    return w;
  }

  void updateScrollBars() {
    const int totalH = totalRows_ * rowHeight_;
    verticalScrollBar()->setRange(0, std::max(0, totalH - (viewport()->height() - kHeaderHeight)));
    verticalScrollBar()->setPageStep(std::max(1, viewport()->height() / rowHeight_) * rowHeight_);
    verticalScrollBar()->setSingleStep(rowHeight_);

    const int totalW = totalWidth();
    horizontalScrollBar()->setRange(0, std::max(0, totalW - viewport()->width()));
    horizontalScrollBar()->setPageStep(viewport()->width());
    horizontalScrollBar()->setSingleStep(charW_ * 4);
  }

  void rebuild() {
    columns_.clear();
    rowData_.clear();
    totalRows_ = 0;
    ticksPerRow_ = 12;
    beatsPerMeasure_ = 4;
    ticksPerBeat_ = 48;

    if (seq_ == nullptr) {
      updateScrollBars();
      viewport()->update();
      return;
    }

    int tpb = 48, num = 4, den = 4;
    (void)akseq::edit::findTimeSignature(*seq_, &tpb, &num, &den);
    ticksPerBeat_ = std::max(1, tpb);
    beatsPerMeasure_ = std::max(1, num);
    ticksPerRow_ = std::max(1, ticksPerBeat_ / 4);

    // 1. Identify active tracks
    for (std::size_t t = 0; t < seq_->tracks.size(); ++t) {
      const auto& trk = seq_->tracks[t];
      if (trk.events.empty()) continue;

      TrackColumn col;
      col.trackIndex = static_cast<int>(t);
      col.name = QStringLiteral("Track %1").arg(t + 1);
      int maxChord = 1;
      if (expandPolyphony_) {
        std::unordered_map<std::int32_t, int> notesPerTick;
        for (const auto& ev : trk.events) {
          if (ev.category == akseq::codec::akao::Category::Note) {
            int count = ++notesPerTick[ev.tick];
            if (count > maxChord) maxChord = count;
          }
        }
      }
      col.polyphony = std::min(4, std::max(1, maxChord));
      columns_.push_back(std::move(col));
    }

    if (columns_.empty()) {
      updateScrollBars();
      viewport()->update();
      return;
    }

    // 2. Determine maxTick and totalRows
    std::int32_t maxTick = 0;
    for (const auto& trk : seq_->tracks) {
      maxTick = std::max(maxTick, trk.endTick);
    }
    totalRows_ = (maxTick / ticksPerRow_) + 16;

    // 3. Populate rows from tracks
    const bool driverSupportsVelocity = (driver_ != nullptr &&
        (driver_->id == "it" || driver_->id == "ffx" || driver_->id == "n64"));

    for (std::size_t colIdx = 0; colIdx < columns_.size(); ++colIdx) {
      const int t = columns_[colIdx].trackIndex;
      const auto& trk = seq_->tracks[static_cast<std::size_t>(t)];
      const int poly = columns_[colIdx].polyphony;

      int currentProgram = -1;
      for (std::size_t e = 0; e < trk.events.size(); ++e) {
        const auto& ev = trk.events[e];
        // THE PROGRAM CHANGE IS A CONTROL EVENT, AND 0xF2 IS ONE TOO.
        //
        // This used to test `ev.opcode == 0x20`, which in AKAO is a NOTE byte (pitch class D, duration
        // index 10) - so the first D on a non-FFX track reset `currentProgram` to `ev.operand` (0) and the
        // INST column read 00 from then on. It also checked no category at all, and missed 0xF2
        // ProgramChangeNoAttack, which changes the program the same way. Both are fixed together because
        // the program picture is one statement: which control events set it.
        if (ev.category == akseq::codec::akao::Category::Control &&
            (ev.opcode == 0xA1 || ev.opcode == 0xF2)) {
          currentProgram = ev.operand;
        }
        if (ev.category == akseq::codec::akao::Category::Note) {
          const int row = ev.tick / ticksPerRow_;
          auto& rowVec = rowData_[row];
          int totalSubCols = 0;
          for (const auto& c : columns_) totalSubCols += c.polyphony;
          if (static_cast<int>(rowVec.size()) < totalSubCols) {
            rowVec.resize(static_cast<std::size_t>(totalSubCols));
          }

          int subColStart = 0;
          for (std::size_t c = 0; c < colIdx; ++c) subColStart += columns_[c].polyphony;

          int slot = subColStart;
          for (int p = 0; p < poly; ++p) {
            if (rowVec[static_cast<std::size_t>(subColStart + p)].key < 0) {
              slot = subColStart + p;
              break;
            }
          }

          CellEntry& cell = rowVec[static_cast<std::size_t>(slot)];
          if (cell.key >= 0 && !expandPolyphony_) {
            cell.hasMultiple = true;
          } else {
            cell.key = ev.key;
            cell.program = currentProgram;
            // THE VELOCITY COLUMN IS POPULATED ONLY WHERE THE OUTPUT DRIVER HAS A VELOCITY LANE. The user's
            // rule: "If the output driver supports velocity, then that is when we will populate the velocity
            // column." Every other driver merges velocity into the volume/expression levels, so a number
            // here would be a lane the driver does not read. A source that carries no velocity byte (a
            // PS1-family import) shows the AKAO default, 127, which is what is really played.
            //
            // THE TABLE IS THE IT DRIVER'S LANE (2026-11-03 audit). An IT model stores velocity in the
            // `NoteVelocities` side table, not in `ev.operand`; reading the operand drew 127 for every note
            // of every module. FFX, whose velocity IS in the operand, keeps the operand path.
            if (driverSupportsVelocity) {
              if (driver_->id == "it" && velocities_ != nullptr) {
                cell.velocity = velocities_->get(static_cast<std::uint8_t>(t), ev.offset);
              } else {
                cell.velocity = (ev.operandBytes >= 1 && ev.operand > 0) ? ev.operand : 127;
              }
            } else {
              cell.velocity = -1;
            }
          }

          // Note cut
          if (ev.duration > 0) {
            const int endRow = (ev.tick + ev.duration) / ticksPerRow_;
            if (endRow < totalRows_) {
              auto& endRowVec = rowData_[endRow];
              if (static_cast<int>(endRowVec.size()) < totalSubCols) {
                endRowVec.resize(static_cast<std::size_t>(totalSubCols));
              }
              CellEntry& endCell = endRowVec[static_cast<std::size_t>(slot)];
              if (endCell.key < 0) {
                endCell.isCut = true;
                endCell.key = -2;
              }
            }
          }
        }
      }
    }

    updateScrollBars();
    viewport()->update();
  }

  Theme theme_ = Theme::dark();
  QFont font_;
  int charW_ = 8;
  int rowHeight_ = 18;
  int baseline_ = 14;
  // The row gutter's width in pixels: `kRowGutterSlots` characters plus a little air. Measured once per font
  // and reused by the painter, the hit test and the scroll range.
  int rowHeaderWidth_ = 130;

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  const akseq::config::MusicSystemDriver* driver_ = nullptr;
  // The shell's per-note velocity table, when the running driver has one (see setNoteVelocities).
  const akseq::edit::NoteVelocities* velocities_ = nullptr;
  QStringList programLabels_;

  int ticksPerRow_ = 12;
  int ticksPerBeat_ = 48;
  int beatsPerMeasure_ = 4;
  int totalRows_ = 0;
  int currentPlayheadRow_ = 0;

  bool expandPolyphony_ = false;
  bool autoFollow_ = true;

  // The shell's mute/solo masks, as the headers show them (see setMuteSoloState).
  std::uint64_t mutedMask_ = 0;
  std::uint64_t soloMask_ = 0;

  std::vector<TrackColumn> columns_;
  std::unordered_map<int, std::vector<CellEntry>> rowData_;
};

// -------------------------------------------------------------------------------------------------
// TrackerView — implementation
// -------------------------------------------------------------------------------------------------
TrackerView::TrackerView(QWidget* parent) : QWidget(parent) {
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  headerBar_ = new QWidget(this);
  headerBar_->setFixedHeight(26);
  headerBar_->setObjectName(QStringLiteral("trackerHeader"));
  auto* headerLayout = new QHBoxLayout(headerBar_);
  headerLayout->setContentsMargins(8, 2, 8, 2);
  headerLayout->setSpacing(8);

  title_ = new QLabel(QString::fromStdString(akseq::loc::tr("tracker.header.title")), headerBar_);
  title_->setObjectName(QStringLiteral("trackerHeaderTitle"));
  title_->setFont(theme_.uiFont(-3, true));
  title_->setStyleSheet(QStringLiteral("color: %1;").arg(theme_.textDim.name()));
  headerLayout->addWidget(title_);
  headerLayout->addStretch(1);

  expandChordsBtn_ = new QToolButton(headerBar_);
  expandChordsBtn_->setCheckable(true);
  expandChordsBtn_->setChecked(false);
  expandChordsBtn_->setText(QString::fromStdString(akseq::loc::tr("tracker.header.expandChords")));
  expandChordsBtn_->setToolTip(QString::fromStdString(akseq::loc::tr("tracker.header.expandChords.hint")));
  expandChordsBtn_->setFont(theme_.uiFont(-3));
  expandChordsBtn_->setStyleSheet(QStringLiteral(
      "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 2px 8px; font-weight: bold; }"
      "QToolButton:checked { background: %4; color: %5; border: 1px solid %4; }")
      .arg(theme_.controlBg.name(), theme_.textPrimary.name(), theme_.border.name(), theme_.accent.name(),
           theme_.textOnAccent.name()));
  connect(expandChordsBtn_, &QToolButton::toggled, this, &TrackerView::setPolyphonyExpanded);
  headerLayout->addWidget(expandChordsBtn_);

  layout->addWidget(headerBar_, 0);

  grid_ = new TrackerGrid(this);
  grid_->seekCallback = [this](std::int32_t tick) {
    emit seekRequested(tick);
  };
  // THE CHANNEL HEADER'S GESTURES. The grid tells which TRACK was hit; the shell applies the mute/solo
  // through its own handlers, so a header click and the arrangement's M button cannot end up in two states.
  grid_->muteToggleCallback = [this](int track) { emit muteToggleRequested(track); };
  grid_->soloToggleCallback = [this](int track) { emit soloToggleRequested(track); };
  grid_->clearMutesCallback = [this]() { emit clearMutesRequested(); };
  layout->addWidget(grid_, 1);
}

void TrackerView::retranslate() {
  if (title_ != nullptr) title_->setText(QString::fromStdString(akseq::loc::tr("tracker.header.title")));
  if (expandChordsBtn_ != nullptr) {
    expandChordsBtn_->setText(QString::fromStdString(akseq::loc::tr("tracker.header.expandChords")));
    expandChordsBtn_->setToolTip(
        QString::fromStdString(akseq::loc::tr("tracker.header.expandChords.hint")));
  }
  if (grid_ != nullptr) grid_->viewport()->update();
}

TrackerView::~TrackerView() = default;

void TrackerView::setTheme(const Theme& theme) {
  theme_ = theme;
  if (headerBar_ != nullptr) {
    headerBar_->setStyleSheet(
        QStringLiteral("QWidget#trackerHeader { background: %1; border-bottom: 1px solid %2; }")
            .arg(theme_.windowBg.name(), theme_.border.name()));
  }
  if (expandChordsBtn_ != nullptr) {
    expandChordsBtn_->setStyleSheet(QStringLiteral(
        "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 2px 8px; font-weight: bold; }"
        "QToolButton:checked { background: %4; color: %5; border: 1px solid %4; }")
        .arg(theme_.controlBg.name(), theme_.textPrimary.name(), theme_.border.name(), theme_.accent.name(),
             theme_.textOnAccent.name()));
  }
  if (grid_ != nullptr) grid_->setTheme(theme);
}

void TrackerView::setSequence(const akseq::codec::akao::Sequence* seq) {
  seq_ = seq;
  if (grid_ != nullptr) grid_->setSequence(seq_);
}

void TrackerView::setProgramLabels(const QStringList& labels) {
  programLabels_ = labels;
  if (grid_ != nullptr) grid_->setProgramLabels(labels);
}

void TrackerView::setDriver(const akseq::config::MusicSystemDriver* driver) {
  driver_ = driver;
  if (grid_ != nullptr) grid_->setDriver(driver);
}

void TrackerView::setNoteVelocities(const akseq::edit::NoteVelocities* velocities) {
  if (grid_ != nullptr) grid_->setNoteVelocities(velocities);
}

void TrackerView::setPlayheadTick(std::int32_t tick) {
  if (grid_ != nullptr) grid_->setPlayheadTick(tick);
}

bool TrackerView::polyphonyExpanded() const noexcept {
  return grid_ != nullptr && grid_->polyphonyExpanded();
}

void TrackerView::setPolyphonyExpanded(bool expanded) {
  if (expandChordsBtn_ != nullptr && expandChordsBtn_->isChecked() != expanded) {
    expandChordsBtn_->setChecked(expanded);
  }
  if (grid_ != nullptr) grid_->setPolyphonyExpanded(expanded);
}

void TrackerView::setMuteSoloState(std::uint64_t mutedMask, std::uint64_t soloMask) {
  if (grid_ != nullptr) grid_->setMuteSoloState(mutedMask, soloMask);
}

bool TrackerView::clickHeaderForCheck(int track, int button) {
  return grid_ != nullptr && grid_->postHeaderClick(track, button);
}

}  // namespace akseq::ui
