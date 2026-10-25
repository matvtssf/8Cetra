#include "tracker_view.h"
#include "dialog_chrome.h"

#include "akseq/edit/song_edit.h"
#include "akseq/loc/loc.h"

#include <QAbstractScrollArea>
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
  if (key < 0) return QStringLiteral("...");
  if (key == -2) return QStringLiteral("==="); // note off / cut
  const int pitch = key % 12;
  const int octave = std::clamp(key / 12 - 1, 0, 9);
  return QStringLiteral("%1%2").arg(QString::fromLatin1(kPitchNames[pitch])).arg(octave);
}

QString formatHexByte(int val) {
  if (val < 0) return QStringLiteral("..");
  return QStringLiteral("%1").arg(val, 2, 16, QLatin1Char('0')).toUpper();
}

constexpr int kHeaderHeight = 26;
constexpr int kRowNumberWidth = 84;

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
    updateScrollBars();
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

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QAbstractScrollArea::resizeEvent(event);
    updateScrollBars();
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton) {
      const int clickY = event->position().toPoint().y();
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
      const bool isMeasure = (r % (beatsPerMeasure_ * 4) == 0);
      const bool isBeat = (r % 4 == 0);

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

      // Row number and Bar.Beat column (leftmost, fixed to scrollX)
      const int measureNum = (rowTick / ticksPerMeasure) + 1;
      const int beatNum = ((rowTick % ticksPerMeasure) / ticksPerBeat_) + 1;
      const int subBeat = (rowTick % ticksPerBeat_) / ticksPerRow_;

      p.setPen(isPlayhead ? theme_.textPrimary : (isMeasure ? theme_.textDim : theme_.textFaint));
      const QString rowLabel = QStringLiteral("%1 %2.%3.%4")
                                   .arg(r, 4, 10, QLatin1Char('0'))
                                   .arg(measureNum, 2, 10, QLatin1Char('0'))
                                   .arg(beatNum)
                                   .arg(subBeat);
      p.drawText(QRect(6 - scrollX, rowY, kRowNumberWidth - 10, rowHeight_),
                 Qt::AlignLeft | Qt::AlignVCenter, rowLabel);

      // Data cells
      const auto rowIt = rowData_.find(r);
      const bool hasData = (rowIt != rowData_.end());

      int curX = kRowNumberWidth - scrollX;
      int subColIndex = 0;

      for (std::size_t c = 0; c < columns_.size(); ++c) {
        const auto& col = columns_[c];
        const int colW = columnWidth(col);

        // Draw vertical channel separator
        p.setPen(theme_.border);
        p.drawLine(curX, rowY, curX, rowY + rowHeight_);

        for (int pSub = 0; pSub < col.polyphony; ++pSub) {
          CellEntry cell;
          if (hasData && subColIndex < static_cast<int>(rowIt->second.size())) {
            cell = rowIt->second[static_cast<std::size_t>(subColIndex)];
          }
          ++subColIndex;

          const int noteX = curX + 6 + pSub * (charW_ * 4);
          // Note
          if (cell.key >= 0) {
            p.setPen(theme_.textPrimary);
            QString noteStr = formatTrackerNote(cell.key);
            if (cell.hasMultiple && !expandPolyphony_) noteStr += QLatin1Char('+');
            p.drawText(QRect(noteX, rowY, charW_ * 4, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, noteStr);
          } else if (cell.key == -2) {
            p.setPen(theme_.textDim);
            p.drawText(QRect(noteX, rowY, charW_ * 4, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("==="));
          } else {
            p.setPen(theme_.textFaint);
            p.drawText(QRect(noteX, rowY, charW_ * 4, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("..."));
          }
        }

        // Instrument & Volume columns at the right of the channel
        const int instX = curX + 6 + col.polyphony * (charW_ * 4) + charW_;
        const int volX = instX + charW_ * 3;

        CellEntry firstCell;
        if (hasData && (subColIndex - col.polyphony) < static_cast<int>(rowIt->second.size())) {
          firstCell = rowIt->second[static_cast<std::size_t>(subColIndex - col.polyphony)];
        }

        // Inst
        if (firstCell.program >= 0) {
          p.setPen(theme_.accent);
          p.drawText(QRect(instX, rowY, charW_ * 2, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter,
                     formatHexByte(firstCell.program));
        } else {
          p.setPen(theme_.textFaint);
          p.drawText(QRect(instX, rowY, charW_ * 2, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral(".."));
        }

        // Vol
        if (firstCell.velocity >= 0) {
          p.setPen(theme_.accentHover);
          p.drawText(QRect(volX, rowY, charW_ * 2, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter,
                     formatHexByte(firstCell.velocity));
        } else {
          p.setPen(theme_.textFaint);
          p.drawText(QRect(volX, rowY, charW_ * 2, rowHeight_), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral(".."));
        }

        curX += colW;
      }
    }

    // 2. Draw Column Headers (pinned to top)
    p.fillRect(QRect(0, 0, viewW, kHeaderHeight), theme_.panelBg);
    p.setPen(theme_.borderStrong);
    p.drawLine(0, kHeaderHeight - 1, viewW, kHeaderHeight - 1);

    // Leftmost header: ROW
    p.setPen(theme_.textDim);
    p.drawText(QRect(6, 0, kRowNumberWidth - 10, kHeaderHeight), Qt::AlignLeft | Qt::AlignVCenter,
               QStringLiteral("ROW  BAR.BT"));

    int headerX = kRowNumberWidth - scrollX;
    for (std::size_t c = 0; c < columns_.size(); ++c) {
      const auto& col = columns_[c];
      const int colW = columnWidth(col);

      p.setPen(theme_.border);
      p.drawLine(headerX, 0, headerX, kHeaderHeight);

      // Title line: CH N
      p.setPen(theme_.accent);
      p.drawText(QRect(headerX + 4, 1, colW - 8, 12), Qt::AlignLeft | Qt::AlignVCenter,
                 QStringLiteral("CH %1").arg(col.trackIndex + 1));

      // Subheader: NOTE INST VOL
      p.setPen(theme_.textFaint);
      QString subHeader;
      for (int pSub = 0; pSub < col.polyphony; ++pSub) {
        if (col.polyphony > 1) {
          subHeader += QStringLiteral("N%1 ").arg(pSub + 1);
        } else {
          subHeader += QStringLiteral("NOTE ");
        }
      }
      subHeader += QStringLiteral("IN VL");
      p.drawText(QRect(headerX + 4, 13, colW - 8, 11), Qt::AlignLeft | Qt::AlignVCenter, subHeader);

      headerX += colW;
    }
  }

 private:
  [[nodiscard]] int columnWidth(const TrackColumn& col) const {
    const int chars = col.polyphony * 4 + 3 + 2;
    return chars * charW_ + 14;
  }

  [[nodiscard]] int totalWidth() const {
    int w = kRowNumberWidth;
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
        (driver_->id == "it" || driver_->id == "ffx"));

    for (std::size_t colIdx = 0; colIdx < columns_.size(); ++colIdx) {
      const int t = columns_[colIdx].trackIndex;
      const auto& trk = seq_->tracks[static_cast<std::size_t>(t)];
      const int poly = columns_[colIdx].polyphony;

      int currentProgram = -1;
      for (std::size_t e = 0; e < trk.events.size(); ++e) {
        const auto& ev = trk.events[e];
        if (ev.opcode == 0xA1 || ev.opcode == 0x20) {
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
            if (driverSupportsVelocity) {
              cell.velocity = (ev.operandBytes >= 1 && ev.operand > 0) ? ev.operand : 127;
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

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  const akseq::config::MusicSystemDriver* driver_ = nullptr;
  QStringList programLabels_;

  int ticksPerRow_ = 12;
  int ticksPerBeat_ = 48;
  int beatsPerMeasure_ = 4;
  int totalRows_ = 0;
  int currentPlayheadRow_ = 0;

  bool expandPolyphony_ = false;
  bool autoFollow_ = true;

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
      "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 2px; padding: 2px 8px; font-weight: bold; }"
      "QToolButton:checked { background: %4; color: #ffffff; border: 1px solid %4; }")
      .arg(theme_.controlBg.name(), theme_.textPrimary.name(), theme_.border.name(), theme_.accent.name()));
  connect(expandChordsBtn_, &QToolButton::toggled, this, &TrackerView::setPolyphonyExpanded);
  headerLayout->addWidget(expandChordsBtn_);

  layout->addWidget(headerBar_, 0);

  grid_ = new TrackerGrid(this);
  grid_->seekCallback = [this](std::int32_t tick) {
    emit seekRequested(tick);
  };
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
        "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 2px; padding: 2px 8px; font-weight: bold; }"
        "QToolButton:checked { background: %4; color: #ffffff; border: 1px solid %4; }")
        .arg(theme_.controlBg.name(), theme_.textPrimary.name(), theme_.border.name(), theme_.accent.name()));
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

}  // namespace akseq::ui
