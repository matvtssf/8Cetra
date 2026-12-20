// The Score (sheet-music) view — docs/149. The layout is core's; this file is the painter.

#include "score_view.h"

#include "cakewalk_zoom_widget.h"
#include "score_glyphs.h"

#include "akseq/loc/loc.h"
#include "akseq/view/score.h"
#include "akseq/view/score_effects.h"

#include <QAbstractScrollArea>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStandardPaths>
#include <QUrl>
#ifdef AKSEQ_HAS_PRINT_SUPPORT
#include <QPageLayout>
#include <QPrintDialog>
#include <QPrinter>
#endif
#include <QScrollBar>
#include <QSignalBlocker>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace akseq::ui {
namespace {

using akseq::codec::akao::Category;
using akseq::view::ScoreAnnotation;
using akseq::view::ScoreAnnotationPlacement;
using akseq::view::ScoreClef;
using akseq::view::ScoreClefPolicy;
using akseq::view::ScoreGrouping;
using akseq::view::ScoreLayout;
using akseq::view::ScoreMeasure;
using akseq::view::ScoreNote;
using akseq::view::ScoreOptions;
using akseq::view::ScoreRest;
using akseq::view::ScoreStaff;
using akseq::view::ScoreSymbol;
using akseq::view::ScoreSystem;

std::string word(const char* key) {
  if (key == nullptr || key[0] == '\0') return {};
  return akseq::loc::tr(key);
}

QString qword(const char* key) { return QString::fromStdString(word(key)); }

// The evidence badge, the same three words the effect rack's node law uses.
QString lawBadge(akseq::edit::NodeLaw law) {
  switch (law) {
    case akseq::edit::NodeLaw::Measured: return qword("score.law.measured");
    case akseq::edit::NodeLaw::Inferred: return qword("score.law.inferred");
    case akseq::edit::NodeLaw::Unmeasured: return qword("score.law.unmeasured");
  }
  return {};
}

QString clefName(ScoreClef clef) {
  switch (clef) {
    case ScoreClef::Treble: return qword("score.clef.treble");
    case ScoreClef::Bass: return qword("score.clef.bass");
    case ScoreClef::Grand: return qword("score.clef.grand");
    case ScoreClef::Percussion: return qword("score.clef.percussion");
  }
  return {};
}

// A NUMBER FOR A HUMAN: no trailing zeros, and a sensible number of decimals for tempo.
QString number(double value, int decimals = 2) {
  return QString::number(value, 'f', decimals);
}

// The page's short word for an annotation. The canonical name comes from the catalog; the direction word is
// the notation convention ("vib."), which the catalog also holds so it translates.
QString annotationWord(const ScoreAnnotation& a) {
  // A proper noun the catalog cannot own (an instrument name) arrives as text; otherwise the direction word or
  // the canonical effect name is a locale key.
  if (!a.text.empty()) return QString::fromStdString(a.text);
  if (a.textKey != nullptr && a.textKey[0] != '\0') {
    const std::string text = word(a.textKey);
    if (!text.empty()) return QString::fromStdString(text);
  }
  const std::string name = word(a.nameKey);
  if (!name.empty()) return QString::fromStdString(name);
  return qword("score.effect.other");
}

QString annotationValue(const ScoreAnnotation& a) {
  const std::string key = a.nameKey != nullptr ? std::string(a.nameKey) : std::string();
  if (key == "effect.kind.pan") {
    if (a.value < 43.0) return qword("score.pan.left") + " " + number(a.value, 0);
    if (a.value <= 85.0) return qword("score.pan.centre");
    return qword("score.pan.right") + " " + number(a.value, 0);
  }
  if (key == "effect.name.psx" || key == "effect.name.snes" || key == "effect.switch.sustain.name") {
    return a.value > 0.5 ? qword("score.switch.on") : qword("score.switch.off");
  }
  if (key == "effect.kind.adsr") return number(a.value, 0);
  if (a.unit != nullptr && std::string(a.unit) == "BPM") return number(a.value, 2) + " BPM";
  return {};
}

// The inspector's plain-text body: the same facts the effect rack prints for a typed node, in one place so a
// tooltip and the modal cannot word one annotation two ways.
QString annotationInspectorText(const ScoreAnnotation& a) {
  QString text = annotationWord(a);
  const QString value = annotationValue(a);
  if (!value.isEmpty()) text += QStringLiteral(" ") + value;
  if (!a.citation.empty()) text += QStringLiteral("\n") + QString::fromStdString(a.citation);
  if (a.opcode != 0) {
    text += QStringLiteral("\nbyte 0x%1  %2 %3 %4")
                .arg(a.opcode, 2, 16, QLatin1Char('0'))
                .arg(a.raw[0], 2, 16, QLatin1Char('0'))
                .arg(a.raw[1], 2, 16, QLatin1Char('0'))
                .arg(a.raw[2], 2, 16, QLatin1Char('0'));
  }
  return text;
}

int beamsForDenominator(int denominator) {
  if (denominator <= 8) return 0;
  return denominator == 16 ? 2 : denominator == 32 ? 3 : denominator == 64 ? 4 : 0;
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The effect inspector
// ---------------------------------------------------------------------------------------------
//
// THE PAGE'S HALF OF "EVERY ANNOTATION CARRIES ITS EVIDENCE". Clicking a chip shows the canonical effect, its
// value in the model's unit, the driver BYTE with operands, the docs citation and the NodeLaw badge - the same
// facts the effect rack's node list prints. It does not edit anything: the score is still read-only.
class ScoreEffectInspector : public QDialog {
 public:
  ScoreEffectInspector(const Theme& theme, const ScoreAnnotation& annotation, QWidget* parent)
      : QDialog(parent) {
    setWindowTitle(qword("score.inspector"));
    setModal(true);
    setStyleSheet(theme.dialogStyleSheet());
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(metrics::kPad, metrics::kPad, metrics::kPad, metrics::kPad);
    column->setSpacing(metrics::kPadSmall);

    auto* title = new QLabel(annotationWord(annotation), this);
    title->setObjectName(QStringLiteral("scoreInspectorTitle"));
    QFont titleFont = theme.uiFont(2, true);
    title->setFont(titleFont);
    column->addWidget(title);

    const auto addRow = [this, column, &theme](const char* key, const QString& value, QColor colour) {
      auto* row = new QWidget(this);
      auto* layout = new QHBoxLayout(row);
      layout->setContentsMargins(0, 0, 0, 0);
      layout->setSpacing(metrics::kPad);
      auto* name = new QLabel(qword(key), row);
      name->setMinimumWidth(96);
      name->setFont(theme.uiFont(-1));
      layout->addWidget(name);
      auto* text = new QLabel(value, row);
      text->setWordWrap(true);
      text->setTextInteractionFlags(Qt::TextSelectableByMouse);
      text->setFont(theme.uiFont(-1));
      text->setStyleSheet(QStringLiteral("color: %1;").arg(colour.name()));
      layout->addWidget(text, 1);
      column->addWidget(row);
    };

    if (!annotation.citation.empty()) {
      addRow("score.inspector.citation", QString::fromStdString(annotation.citation), theme.textDim);
    }
    if (annotation.opcode != 0) {
      addRow("score.inspector.byte",
             QStringLiteral("0x%1  %2 %3 %4")
                 .arg(annotation.opcode, 2, 16, QLatin1Char('0'))
                 .arg(annotation.raw[0], 2, 16, QLatin1Char('0'))
                 .arg(annotation.raw[1], 2, 16, QLatin1Char('0'))
                 .arg(annotation.raw[2], 2, 16, QLatin1Char('0')),
             theme.textPrimary);
    }
    const QString value = annotationValue(annotation);
    if (!value.isEmpty()) {
      addRow("score.inspector.value", value, theme.textPrimary);
    }
    addRow("score.inspector.tick", QString::number(annotation.tick), theme.textPrimary);
    addRow("score.inspector.law", lawBadge(annotation.law),
           annotation.law == akseq::edit::NodeLaw::Measured ? theme.textPrimary : theme.caution);
    const std::string detail = word(annotation.detailKey);
    if (!detail.empty()) {
      auto* explain = new QLabel(QString::fromStdString(detail), this);
      explain->setWordWrap(true);
      explain->setFont(theme.uiFont(-1));
      explain->setStyleSheet(QStringLiteral("color: %1;").arg(theme.textDim.name()));
      column->addWidget(explain);
    }

    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    auto* close = new QPushButton(qword("score.inspector.close"), this);
    auto* open = new QPushButton(qword("score.inspector.sequencer"), this);
    close->setObjectName(QStringLiteral("scoreInspectorClose"));
    open->setObjectName(QStringLiteral("scoreInspectorOpen"));
    buttons->addWidget(close);
    buttons->addWidget(open);
    column->addLayout(buttons);
    connect(close, &QPushButton::clicked, this, &QDialog::reject);
    connect(open, &QPushButton::clicked, this, [this]() {
      if (onOpenRack) onOpenRack();
      accept();
    });
  }

  std::function<void()> onOpenRack;
};

// ---------------------------------------------------------------------------------------------
// The canvas
// ---------------------------------------------------------------------------------------------
class ScoreCanvas : public QAbstractScrollArea {
 public:
  explicit ScoreCanvas(const Theme& theme, QWidget* parent = nullptr) : QAbstractScrollArea(parent), theme_(theme) {
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setObjectName(QStringLiteral("scoreCanvas"));
    viewport()->setAutoFillBackground(false);
    viewport()->setMouseTracking(true);

    // Cakewalk vertical zoom interface at the bottom of the vertical scrollbar:
    zoomWidget_ = new CakewalkZoomWidget(Qt::Vertical, this);
    zoomWidget_->setTheme(theme_);
    zoomWidget_->setZoomRange(3.5, 16.0);
    zoomWidget_->setZoomQuery([this]() { return zoom(); });
    zoomWidget_->setZoomStep([this](bool zoomIn) {
      zoomBy(zoomIn ? 1.15 : 1.0 / 1.15);
    });
    zoomWidget_->setZoomContinuous([this](double z) {
      setZoom(z);
    });
    addScrollBarWidget(zoomWidget_, Qt::AlignBottom);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    if (zoomWidget_ != nullptr) zoomWidget_->setTheme(theme);
    viewport()->update();
  }

  void setSequence(const akseq::codec::akao::Sequence* sequence, const QString& title) {
    seq_ = sequence;
    title_ = title;
    rebuildMaps();
    rebuildLayout();
  }
  [[nodiscard]] QString pageTitle() const { return title_; }

  void setTimeline(const akseq::play::ExpandedTimeline* timeline) {
    timeline_ = timeline;
    rebuildMaps();
    playheadModelTick_ = musicToModel(playheadMusicTick_);
    viewport()->update();
  }

  void setGrouping(ScoreGrouping grouping) {
    options_.grouping = grouping;
    rebuildLayout();
  }
  void setClefPolicy(ScoreClefPolicy policy) {
    options_.clefPolicy = policy;
    rebuildLayout();
  }
  void setShowEffects(bool show) {
    options_.showEffects = show;
    rebuildLayout();
  }
  void setShowInstrumentChanges(bool show) {
    showInstrumentChanges_ = show;
    options_.showInstrumentChanges = show;
    rebuildLayout();
  }
  void setAutoKey(bool autoKey) {
    autoKey_ = autoKey;
    options_.autoKey = autoKey;
    rebuildLayout();
  }
  void setProgramNames(std::vector<std::string> names) {
    programNames_ = std::move(names);
    options_.programNames = programNames_;
    rebuildLayout();
  }
  void setPartFilter(int filter) {
    partFilter_ = filter;
    options_.partFilter = filter;
    followedSystem_ = -1;
    rebuildLayout();
  }
  void setRhythmResolution(int res) {
    rhythmResolution_ = res > 0 ? res : 4;
    options_.rhythmResolution = rhythmResolution_;
    rebuildLayout();
  }
  [[nodiscard]] const std::vector<akseq::view::ScorePartEntry>& parts() const {
    return layout_.partList;
  }
  [[nodiscard]] int partFilter() const { return partFilter_; }
  // The first effect a chip represents, for the capture seam (`--shot-dialog score-inspector`) and for a check
  // that the inspector has something real to show.
  [[nodiscard]] std::optional<ScoreAnnotation> firstEffectAnnotation() const {
    for (const ScoreSystem& system : layout_.systems) {
      for (const ScoreStaff& staff : system.staves) {
        for (const ScoreAnnotation& a : staff.annotations) {
          if (a.placement == ScoreAnnotationPlacement::EffectStrip) return a;
        }
      }
    }
    return std::nullopt;
  }
  void setZoom(double space) {
    zoomRequest_ = std::clamp(space, 4.5, 16.0);
    rebuildLayout();
  }
  // THE STAFF SIZE ACTUALLY DRAWN: the request unless the sheet fit had to shrink it (fitLayoutToSheets), in
  // which case the zoom widget and the report say what is on screen rather than what was asked for.
  [[nodiscard]] double zoom() const {
    return layout_.pixelsPerSpace > 0.0 ? layout_.pixelsPerSpace : zoomRequest_;
  }
  void zoomBy(double factor) { setZoom(zoomRequest_ * factor); }

  void setPlayheadTick(std::int32_t musicTick) {
    const QRect oldDirty = playheadDirtyRect();
    const int oldScroll = verticalScrollBar()->value();
    playheadMusicTick_ = musicTick;
    playheadModelTick_ = musicToModel(musicTick);
    followPlayhead();
    if (verticalScrollBar()->value() != oldScroll) {
      // A system change scrolled the page; everything moved, so redrawing the whole viewport is the
      // honest update (this is rare: once per system).
      viewport()->update();
      return;
    }
    // THE SCORE ITSELF IS STATIC DURING PLAYBACK. Moving the playhead used to call update() on the whole
    // canvas, repainting every visible staff, note and annotation at tick rate. Repaint only the old and new
    // playhead bands (the line/head plus the tinted measure they sit in) instead.
    QRegion dirty(oldDirty);
    dirty += playheadDirtyRect();
    if (dirty.isEmpty()) {
      viewport()->update();
    } else {
      viewport()->update(dirty);
    }
  }

  // The part of the viewport a playhead update can touch: the line/head, and the measure tint under it.
  // Follows drawPlayhead's transforms exactly (contentScale about the page top, then page/view scale).
  [[nodiscard]] QRect playheadDirtyRect() const {
    if (layout_.systems.empty()) return {};
    const double x = layout_.xForTick(playheadModelTick_);
    if (x < 0.0) return {};
    double top = layout_.systems.front().topY - 8.0;
    double bottom = layout_.systems.back().bottomY;
    double pageTop = 0.0;
    const bool paginated = !layout_.pageTops.empty() && layout_.pageHeight > 0.0;
    const int systemIndex = layout_.systemIndexForTick(playheadModelTick_);
    if (systemIndex >= 0 && static_cast<std::size_t>(systemIndex) < layout_.systems.size()) {
      const ScoreSystem& system = layout_.systems[static_cast<std::size_t>(systemIndex)];
      top = system.topY - 8.0;
      bottom = system.bottomY;
      if (!system.staves.empty()) {
        top = system.staves.front().topY - 6.0;
        bottom = system.staves.back().topY + 4.0 * layout_.pixelsPerSpace + 6.0;
      }
      if (paginated && system.page >= 0 &&
          static_cast<std::size_t>(system.page) < layout_.pageTops.size()) {
        pageTop = layout_.pageTops[static_cast<std::size_t>(system.page)];
      }
    }
    QRectF band(x - 8.0, top, 16.0, bottom - top);
    if (const auto* measure = layout_.measureForTick(playheadModelTick_)) {
      band = band.united(QRectF(measure->x, top, measure->width, bottom - top));
    }
    const double centreX = layout_.width / 2.0;
    const double left = centreX + (band.left() - centreX) * contentScale_;
    const double right = centreX + (band.right() - centreX) * contentScale_;
    const double yTop = pageTop + (band.top() - pageTop) * contentScale_;
    const double yBottom = pageTop + (band.bottom() - pageTop) * contentScale_;
    const double scale = std::max(viewScale_, 1e-6);
    const int scroll = verticalScrollBar()->value();
    QRect viewRect(static_cast<int>(std::floor(kPageX + left * scale)) - 2,
                   static_cast<int>(std::floor(kPageY - scroll + yTop * scale)) - 2,
                   static_cast<int>(std::ceil((right - left) * scale)) + 4,
                   static_cast<int>(std::ceil((yBottom - yTop) * scale)) + 4);
    return viewRect.intersected(viewport()->rect());
  }

  void setAuditionHandler(std::function<void(int, int)> handler) { onAudition_ = std::move(handler); }
  void setSeekHandler(std::function<void(std::int32_t)> handler) { onSeek_ = std::move(handler); }
  void setInspectorHandler(std::function<void(const ScoreAnnotation&)> handler) {
    onInspector_ = std::move(handler);
  }

  [[nodiscard]] std::string report() const {
    std::string out = "score: systems=" + std::to_string(layout_.systems.size()) +
                      " staves=" + std::to_string(staffCount()) +
                      " notes=" + std::to_string(layout_.noteCount) +
                      " rests=" + std::to_string(layout_.restCount) +
                      " annotations=" + std::to_string(layout_.annotationCount) +
                      " bars=" + std::to_string(layout_.measures.size());
    out += layout_.meterAssumed ? " meter=assumed(4/4)" : " meter=declared";
    out += " grouping=";
    switch (options_.grouping) {
      case ScoreGrouping::Channel: out += "channel"; break;
      case ScoreGrouping::Instrument: out += "instrument"; break;
      case ScoreGrouping::Part: out += "part"; break;
    }
    out += " page=" + std::to_string(static_cast<int>(layout_.width)) + "x" +
           std::to_string(static_cast<int>(layout_.height));
    // THE SHEETS (the user's 8.5 x 11 pages, 2026-10-28). `paper` is ONE sheet's size in layout pixels and
    // `paperMm` is the same sheet in millimetres, so a check can prove it is real Letter paper (215.9 mm wide;
    // 279.4 mm tall when the song fits Letter, taller when a full-score system forces a bigger sheet) instead
    // of trusting a screenshot. `view` is the fit-width zoom of the paper on screen.
    //
    // `staff` IS THE FIT'S OWN NUMBER. The sheet fit shrinks the STAFF and rebuilds, so a full score keeps the
    // music as wide as the paper; `scale` is the last-resort post-scale that should stay 1.000 for every real
    // song. Printing both is what lets a check tell those two mechanisms apart - a fit that had fallen back to
    // post-scaling would show `scale` below 1 with `staff` unchanged.
    if (!layout_.pageTops.empty()) {
      const double paperHeightMm =
          layout_.width > 0.0 ? 215.9 * layout_.pageHeight / layout_.width : 0.0;
      char sheetBuf[224];
      std::snprintf(sheetBuf, sizeof(sheetBuf),
                    " sheets=%zu paper=%dx%d paperMm=215.9x%.1f view=%.3f scale=%.3f staff=%.2f",
                    layout_.pageTops.size(), static_cast<int>(layout_.width),
                    static_cast<int>(layout_.pageHeight), paperHeightMm, viewScale_, contentScale_,
                    layout_.pixelsPerSpace);
      out += sheetBuf;
    } else {
      out += " sheets=0";
    }
    out += " parts=" + std::to_string(layout_.partList.size()) +
           " filter=" + (partFilter_ < 0 ? std::string("all") : std::to_string(partFilter_));
    std::size_t triplets = 0;
    for (const ScoreSystem& system : layout_.systems) {
      for (const ScoreStaff& staff : system.staves) {
        for (const ScoreNote& note : staff.notes) {
          if (note.triplet) ++triplets;
        }
      }
    }
    out += " triplets=" + std::to_string(triplets);
    std::size_t firstSystemTriplets = 0;
    if (!layout_.systems.empty()) {
      for (const ScoreStaff& staff : layout_.systems.front().staves) {
        for (const ScoreNote& note : staff.notes) {
          if (note.triplet) ++firstSystemTriplets;
        }
      }
    }
    out += " firstSystemTriplets=" + std::to_string(firstSystemTriplets);
    if (!layout_.systems.empty() && !layout_.systems.front().staves.empty()) {
      const auto& staff = layout_.systems.front().staves.front();
      out += " staff0=notes:" + std::to_string(staff.notes.size()) +
             " rests:" + std::to_string(staff.rests.size()) +
             " topY:" + std::to_string(static_cast<int>(staff.topY)) +
             " key:" + std::to_string(staff.keySignature);
      if (!staff.notes.empty()) {
        out += " first=(x" + std::to_string(static_cast<int>(staff.notes.front().x)) + ",y" +
               std::to_string(static_cast<int>(staff.notes.front().y)) + ")";
      }
    }
    return out;
  }

  [[nodiscard]] std::size_t staffCount() const {
    std::size_t count = 0;
    for (const ScoreSystem& system : layout_.systems) count += system.staves.size();
    return count;
  }

 protected:
  void resizeEvent(QResizeEvent* event) override {
    QAbstractScrollArea::resizeEvent(event);
    rebuildLayout();
  }

  void wheelEvent(QWheelEvent* event) override {
    if ((event->modifiers() & Qt::ControlModifier) != 0) {
      zoomBy(event->angleDelta().y() > 0 ? 1.1 : 1.0 / 1.1);
      event->accept();
      return;
    }
    QAbstractScrollArea::wheelEvent(event);
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) {
      QAbstractScrollArea::mousePressEvent(event);
      return;
    }
    // Window -> page coordinates: undo the fit-width view scale, the scroll offset and the page-content
    // scale, so a click lands on the note drawn under it.
    const QPointF raw((event->position().x() - kPageX) / viewScale_,
                      (event->position().y() + verticalScrollBar()->value() - kPageY) / viewScale_);
    const QPointF pagePos = contentPos(raw);
    // AN EFFECT CHIP FIRST: it is the only clickable thing below the staff, and it opens the inspector rather
    // than seeking (a seek there would be a surprising consequence of asking what a mark means).
    for (auto it = chipHits_.rbegin(); it != chipHits_.rend(); ++it) {
      if (it->first.contains(pagePos)) {
        if (onInspector_) onInspector_(it->second);
        return;
      }
    }
    // A notehead: a click on one auditions that note, the same contract as the piano roll's keys.
    if (onAudition_ && hitNote(pagePos, &hitTrack_, &hitKey_)) {
      onAudition_(hitTrack_, hitKey_);
      return;
    }
    // A click on any system seeks the playhead directly to the clicked row and measure:
    const std::int32_t musicTick = tickForPagePos(pagePos);
    if (onSeek_ && musicTick >= 0) onSeek_(musicTick);
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    // Window -> page coordinates: undo the fit-width view scale, the scroll offset and the page-content
    // scale, so a click lands on the note drawn under it.
    const QPointF raw((event->position().x() - kPageX) / viewScale_,
                      (event->position().y() + verticalScrollBar()->value() - kPageY) / viewScale_);
    const QPointF pagePos = contentPos(raw);
    for (auto it = chipHits_.rbegin(); it != chipHits_.rend(); ++it) {
      if (it->first.contains(pagePos)) {
        QToolTip::showText(event->globalPosition().toPoint(), annotationInspectorText(it->second), this);
        return;
      }
    }
    QToolTip::hideText();
    QAbstractScrollArea::mouseMoveEvent(event);
  }

 private:
  static constexpr int kPageX = 8;
  static constexpr int kPageY = 8;
  // THE PAPER, MEASURED IN STAFF SPACES (2026-10-28: "it just scaled the entire song to one page wtf"). One
  // staff space is the standard engraving 1.75 mm (a 7 mm staff), so US Letter's 215.9 x 279.4 mm are 123.4 x
  // 159.7 spaces. The page is that many staff spaces at the current staff size — NOT the window's pixel width
  // declared to be paper. That distinction was the print bug: a 1842 px page at 7 px per space was called 263
  // spaces of music wide, so a whole song fitted one sheet and printing mapped all of it onto one page.
  static constexpr double kLetterSpacesWide = 215.9 / 1.75;  // 123.37
  static constexpr double kLetterSpacesTall = 279.4 / 1.75;  // 159.66
  static constexpr double kStaffSpaceMm = 1.75;
  // THE SCREEN'S ZOOM OF THE PAPER (fit width). Printing maps the same page onto the printer's paper, so the
  // screen and the PDF show the same geometry at different scales.
  double viewScale_ = 1.0;
  // HOW MUCH THE WHOLE SCORE IS SHRUNK TO STAY INSIDE ITS LETTER PAGE (1.0 when it fits). One transform for
  // staves, labels and effect chips, so a full-score page is a consistent miniature rather than a cropped one.
  double contentScale_ = 1.0;

  // ---- the two timelines ---------------------------------------------------------------------
  int modelTickForOffset(std::uint8_t track, std::uint32_t offset) const {
    if (seq_ == nullptr || track >= seq_->tracks.size()) return -1;
    for (const auto& e : seq_->tracks[track].events) {
      if (e.offset == offset) return e.tick;
    }
    return -1;
  }

  void rebuildMaps() {
    musicToModel_.clear();
    modelToMusic_.clear();
    if (seq_ == nullptr || timeline_ == nullptr) return;
    // ONE REFERENCE TRACK, NOT ALL OF THEM. Tracks carry DIFFERENT counted-loop lengths, so the same music tick
    // maps to a different model tick in each. Mixing them made the playhead land on whichever track's event
    // happened to sort first - measured on `102a Opening`: transport tick 292 drew at notated tick ~100 because a
    // looping track's second pass was chosen. The reference is the track that covers the song's notated span and
    // whose expansion is CLOSEST TO 1:1 (the smallest music-vs-model length difference): on a page that is
    // notated once, that is the part whose bars the playhead should follow.
    std::int32_t maxModelEnd = 0;
    for (const auto& trk : seq_->tracks) {
      for (const auto& e : trk.events) {
        maxModelEnd = std::max(maxModelEnd, e.tick + std::max(e.deltaTime, 0));
      }
    }
    std::size_t reference = 0;
    std::int64_t bestDrift = -1;
    bool bestCoversSong = false;
    for (std::size_t t = 0; t < timeline_->tracks.size(); ++t) {
      if (timeline_->tracks[t].events.empty()) continue;
      std::int32_t modelEnd = 0;
      const std::size_t srcIdx = timeline_->tracks[t].sourceTrack;
      if (srcIdx < seq_->tracks.size()) {
        for (const auto& e : seq_->tracks[srcIdx].events) {
          modelEnd = std::max(modelEnd, e.tick + std::max(e.deltaTime, 0));
        }
      }
      if (modelEnd <= 0) continue;
      const bool coversSong = (maxModelEnd <= 0 || modelEnd * 2 >= maxModelEnd);
      const std::int64_t drift = std::llabs(static_cast<std::int64_t>(timeline_->trackLastTick(t)) - modelEnd);
      if (bestDrift < 0 || (coversSong && !bestCoversSong) ||
          (coversSong == bestCoversSong && drift < bestDrift)) {
        bestDrift = drift;
        bestCoversSong = coversSong;
        reference = t;
      }
    }
    if (reference >= timeline_->tracks.size()) return;
    std::vector<std::pair<int, int>> pairs;  // (music tick, model tick)
    const auto& track = timeline_->tracks[reference];
    for (const auto& e : track.events) {
      const int model = modelTickForOffset(static_cast<std::uint8_t>(track.sourceTrack), e.offset);
      if (model >= 0) pairs.emplace_back(e.tick, model);
    }
    std::stable_sort(pairs.begin(), pairs.end());
    int lastMusic = -1;
    for (const auto& [music, model] : pairs) {
      if (music == lastMusic) continue;
      musicToModel_.emplace_back(music, model);
      lastMusic = music;
    }
    std::stable_sort(pairs.begin(), pairs.end(),
                     [](const auto& a, const auto& b) { return a.second < b.second; });
    int lastModel = -1;
    for (const auto& [music, model] : pairs) {
      if (model == lastModel) continue;
      modelToMusic_.emplace_back(model, music);
      lastModel = model;
    }
  }

  [[nodiscard]] int musicToModel(std::int32_t musicTick) const {
    const auto clampToNotatedSpan = [this](int modelTick) {
      if (layout_.measures.empty()) return std::max(modelTick, 0);
      const ScoreMeasure& last = layout_.measures.back();
      const double maxScaled = static_cast<double>(last.startTick + last.ticks);
      const int maxModel = layout_.timeScale > 0.0
                               ? static_cast<int>(std::round(maxScaled / layout_.timeScale))
                               : static_cast<int>(maxScaled);
      return std::clamp(modelTick, 0, std::max(maxModel, 0));
    };
    if (musicToModel_.empty()) return clampToNotatedSpan(musicTick);
    const auto it = std::upper_bound(musicToModel_.begin(), musicToModel_.end(), musicTick,
                                     [](int value, const auto& pair) { return value < pair.first; });
    if (it == musicToModel_.begin()) return clampToNotatedSpan(musicToModel_.front().second);
    const auto prev = std::prev(it);
    // WITHIN A SEGMENT THE TWO CLOCKS RUN 1:1. The expansion only ADDS passes at loop boundaries; between two
    // decoded events the music tick and the model tick advance by the same amount. Returning the last event's
    // model tick alone (the first version) held the playhead on tick 0 for the length of a long note.
    return clampToNotatedSpan(prev->second + (musicTick - prev->first));
  }

  [[nodiscard]] std::int32_t modelToMusic(std::int32_t modelTick) const {
    if (modelToMusic_.empty()) return modelTick;
    const auto it = std::lower_bound(modelToMusic_.begin(), modelToMusic_.end(), modelTick,
                                     [](const auto& pair, int value) { return pair.first < value; });
    if (it == modelToMusic_.end()) return modelToMusic_.back().second;
    if (it == modelToMusic_.begin()) return std::max(it->second, 0);
    const auto prev = std::prev(it);
    // The FIRST pass wins: seeking to a bar that a counted loop repeats should take the reader to the first
    // time it is played, not to the last repetition.
    return std::max(prev->second + (modelTick - prev->first), 0);
  }

  // ---- layout --------------------------------------------------------------------------------
  // EVERY PAGE IS US LETTER, AND A TALL SYSTEM IS DRAWN SMALLER TO STAY INSIDE IT (the owner's third report,
  // 2026-10-28: "your 8 1/2 x 11 page is more like 8 1/2 x 20"). The previous attempt let the SHEET grow to the
  // tallest system, so a 16-staff FF7 score printed on an 8.5 x 18.8 in sheet - the page was not Letter at all.
  //
  // A full-score system is a column of staves and can be taller than a Letter page (a 16-part FF7 system is
  // ~254 staff spaces against Letter's 160). The honest way to keep the sheet Letter is the one a miniature
  // score uses: SHRINK THE STAFF and rebuild, which keeps the music as wide as the sheet. Scaling the whole
  // drawing down afterwards (the technique this replaced) also shrank the WIDTH, so a 16-part score came out as
  // a narrow column of staves floating in the middle of a wide page - measured on 103 Mako Reactor, which is why
  // the staves now fill the sheet at every track count. `contentScale_` stays as the last-resort safety net for
  // a layout whose staff size is already at the floor and still does not fit.
  [[nodiscard]] double tallestSystemHeight() const {
    double tallest = 0.0;
    for (const ScoreSystem& system : layout_.systems) {
      tallest = std::max(tallest, system.bottomY - system.topY);
    }
    return tallest;
  }

  void fitContentToPage() {
    contentScale_ = 1.0;
    if (layout_.pageTops.empty() || layout_.pageContentHeight <= 0.0) return;
    // THE LOOP CONVERGES because the bands and the bars-per-system both follow the staff size, so one pass
    // usually lands and the second pass only polishes. A pass that would go below the layout's own 3px floor
    // stops and leaves the remainder to `contentScale_`.
    for (int attempt = 0; attempt < 6; ++attempt) {
      const double tallest = tallestSystemHeight();
      if (tallest <= layout_.pageContentHeight + 0.5) return;
      const double ratio = std::clamp(layout_.pageContentHeight / tallest, 0.5, 0.98);
      const double nextSpace = layout_.pixelsPerSpace * ratio;
      if (nextSpace <= 3.0) break;
      ScoreOptions fitted = options_;
      fitted.pixelsPerSpace = nextSpace;
      fitted.pageWidth = options_.pageWidth;    // the SHEET keeps its physical size
      fitted.pageHeight = options_.pageHeight;
      layout_ = akseq::view::buildScoreLayout(*seq_, fitted);
    }
    const double tallest = tallestSystemHeight();
    if (tallest > layout_.pageContentHeight + 0.5) {
      contentScale_ = std::clamp(layout_.pageContentHeight / tallest, 0.2, 1.0);
    }
  }

  void rebuildLayout() {
    if (seq_ == nullptr) {
      layout_ = ScoreLayout{};
      verticalScrollBar()->setRange(0, 0);
      viewport()->update();
      return;
    }
    const int available = std::max(viewport()->width() - 2 * kPageX, 320);
    options_.title = title_.toStdString();
    options_.autoKey = autoKey_;
    options_.quantise = 16;
    options_.triplets = true;
    // THE START-OF-SYSTEM FURNITURE (clef, key signature, metre) lives in the label gutter, not over the first
    // bar. 150 px is 1.5 in on paper (a normal part-label column); the old 220 was sized for a window-width
    // page and would take a quarter of a real sheet.
    options_.labelWidth = 150.0;
    options_.programNames = programNames_;
    options_.partFilter = partFilter_;
    options_.rhythmResolution = rhythmResolution_;
    options_.showInstrumentChanges = showInstrumentChanges_;
    // THE STAFF SIZE THE USER ASKED FOR, and the paper derived from it: a page is so many STAFF SPACES, so its
    // pixel size follows the staff size and the printed page always has real notation on it.
    options_.pixelsPerSpace = zoomRequest_;
    options_.pageWidth = kLetterSpacesWide * options_.pixelsPerSpace;
    options_.pageHeight = kLetterSpacesTall * options_.pixelsPerSpace;
    layout_ = akseq::view::buildScoreLayout(*seq_, options_);
    // The filter is an index into the list the LAST build produced; a grouping change can shrink that list.
    if (partFilter_ >= 0 && static_cast<std::size_t>(partFilter_) >= layout_.partList.size()) {
      partFilter_ = -1;
      options_.partFilter = -1;
      layout_ = akseq::view::buildScoreLayout(*seq_, options_);
    }
    fitContentToPage();
    // THE VIEW SCALES THE PAPER TO THE WINDOW (fit width). The page is always a physical US Letter sheet, so
    // its pixel size is not the viewport's; scaling it up is what makes a real Letter page readable on a
    // 1920-wide window, and the print path does the same mapping onto the printer's paper.
    viewScale_ = std::clamp(static_cast<double>(available) / std::max(layout_.width, 1.0), 0.25, 4.0);
    playheadModelTick_ = musicToModel(playheadMusicTick_);
    followedSystem_ = -1;
    const int contentHeight = static_cast<int>(layout_.height * viewScale_) + 2 * kPageY;
    verticalScrollBar()->setRange(0, std::max(contentHeight - viewport()->height(), 0));
    verticalScrollBar()->setPageStep(std::max(viewport()->height(), 20));
    verticalScrollBar()->setSingleStep(28);
    verticalScrollBar()->setVisible(contentHeight > viewport()->height());
    viewport()->update();
  }

  void followPlayhead() {
    if (layout_.systems.empty()) return;
    const int systemIndex = layout_.systemIndexForTick(playheadModelTick_);
    if (systemIndex < 0) return;
    // ONCE PER SYSTEM, NOT ONCE PER TICK. A page of full-score systems is taller than the viewport, so the old
    // "make the whole system fit" test was true on every tick and snapped the scroll back to the system's top
    // while the user was reading the lower staves - the playhead "fighting the page". The page now follows only
    // when playback ENTERS another system, and then only if that system's top is not already on screen.
    if (systemIndex == followedSystem_) return;
    followedSystem_ = systemIndex;
    const ScoreSystem& system = layout_.systems[static_cast<std::size_t>(systemIndex)];
    const int scroll = verticalScrollBar()->value();
    const int height = viewport()->height();
    // WHERE THE SYSTEM IS DRAWN: its page's top edge plus its layout offset through the page's content scale.
    const std::size_t page =
        (!layout_.pageTops.empty() && static_cast<std::size_t>(system.page) < layout_.pageTops.size())
            ? static_cast<std::size_t>(system.page)
            : 0;
    const double pageTop = layout_.pageTops.empty() ? 0.0 : layout_.pageTops[page];
    const double displayY = pageTop + (system.topY - pageTop) * contentScale_;
    const int topViewport = static_cast<int>(displayY * viewScale_) + kPageY - scroll;
    if (topViewport < 0 || topViewport > height - 40) {
      verticalScrollBar()->setValue(std::max(static_cast<int>(displayY * viewScale_) - 12, 0));
    }
  }

  // ---- hit testing ---------------------------------------------------------------------------
  // One page's content is drawn through `contentScale_` about its top edge; a click has to undo that before it
  // is tested against any note or chip, or a full-score page answers a different position than it draws.
  [[nodiscard]] QPointF contentPos(const QPointF& raw) const {
    if (contentScale_ >= 0.999 || layout_.pageTops.empty()) return raw;
    std::size_t page = 0;
    for (std::size_t i = 0; i < layout_.pageTops.size(); ++i) {
      if (raw.y() >= layout_.pageTops[i]) page = i;
    }
    const double top = layout_.pageTops[page];
    const double centreX = layout_.width / 2.0;
    return QPointF(centreX + (raw.x() - centreX) / contentScale_, top + (raw.y() - top) / contentScale_);
  }

  bool hitNote(const QPointF& pagePos, int* track, int* key) const {
    for (const ScoreSystem& system : layout_.systems) {
      for (const ScoreStaff& staff : system.staves) {
        const double top = staff.topY - 3.0 * layout_.pixelsPerSpace;
        const double bottom = staff.topY + 7.0 * layout_.pixelsPerSpace;
        if (pagePos.y() < top || pagePos.y() > bottom) continue;
        for (const ScoreNote& note : staff.notes) {
          if (std::abs(note.x - pagePos.x()) <= 7.0 &&
              std::abs(note.y - pagePos.y()) <= layout_.pixelsPerSpace) {
            if (track != nullptr) *track = note.track;
            if (key != nullptr) *key = note.key;
            return true;
          }
        }
      }
    }
    return false;
  }

  [[nodiscard]] std::int32_t tickForPagePos(const QPointF& pagePos) const {
    if (layout_.systems.empty() || layout_.measures.empty()) return -1;
    // 1. Identify which system (row) was clicked using the Y coordinate:
    int systemIndex = layout_.systemAtY(pagePos.y());
    if (systemIndex < 0) {
      double bestDist = 1e9;
      for (std::size_t i = 0; i < layout_.systems.size(); ++i) {
        const double midY = (layout_.systems[i].topY + layout_.systems[i].bottomY) / 2.0;
        const double dist = std::abs(midY - pagePos.y());
        if (dist < bestDist) {
          bestDist = dist;
          systemIndex = static_cast<int>(i);
        }
      }
    }
    if (systemIndex < 0 || static_cast<std::size_t>(systemIndex) >= layout_.systems.size()) {
      return -1;
    }

    // 2. Identify which measure in that system was clicked using the X coordinate:
    const ScoreSystem& sys = layout_.systems[static_cast<std::size_t>(systemIndex)];
    if (sys.measureCount <= 0 || sys.firstMeasure < 0 ||
        static_cast<std::size_t>(sys.firstMeasure) >= layout_.measures.size()) {
      return -1;
    }

    for (int i = 0; i < sys.measureCount; ++i) {
      const int bar = sys.firstMeasure + i;
      if (bar < 0 || static_cast<std::size_t>(bar) >= layout_.measures.size()) continue;
      const ScoreMeasure& m = layout_.measures[static_cast<std::size_t>(bar)];
      if (pagePos.x() >= m.x && pagePos.x() < m.x + m.width) {
        const double usable = std::max(m.width - 16.0, 10.0);
        const double within = std::clamp((pagePos.x() - m.x - 8.0) / usable, 0.0, 1.0);
        const double scaledTick = m.startTick + within * m.ticks;
        const double rawTick = layout_.timeScale > 0.0 ? (scaledTick / layout_.timeScale) : scaledTick;
        return static_cast<std::int32_t>(std::round(rawTick));
      }
    }

    // If clicked to the left of the measures in this system (e.g. on the clef or time signature):
    if (pagePos.x() < layout_.measures[static_cast<std::size_t>(sys.firstMeasure)].x) {
      const ScoreMeasure& m = layout_.measures[static_cast<std::size_t>(sys.firstMeasure)];
      const double rawTick = layout_.timeScale > 0.0 ? (m.startTick / layout_.timeScale) : m.startTick;
      return static_cast<std::int32_t>(std::round(rawTick));
    }

    // If clicked to the right of the measures in this system:
    const int lastBar = std::min(sys.firstMeasure + sys.measureCount - 1,
                                 static_cast<int>(layout_.measures.size()) - 1);
    const ScoreMeasure& m = layout_.measures[static_cast<std::size_t>(lastBar)];
    const double rawTick = layout_.timeScale > 0.0 ? ((m.startTick + m.ticks) / layout_.timeScale)
                                                   : (m.startTick + m.ticks);
    return static_cast<std::int32_t>(std::round(rawTick));
  }

  // ---- painting ------------------------------------------------------------------------------
  void paintEvent(QPaintEvent* event) override {
    // A playhead tick now paints only a narrow band; the chip hit map must keep the chips outside that band
    // from the last full paint, or clicking them would stop working after the first tick. Rebuild the map
    // only on a full repaint.
    const bool fullPaint = event->rect() == viewport()->rect();
    if (fullPaint) chipHits_.clear();
    recordChipHits_ = fullPaint;
    QPainter p(viewport());
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(viewport()->rect(), theme_.windowBg);
    if (seq_ == nullptr || layout_.systems.empty()) {
      p.setPen(theme_.textDim);
      p.setFont(theme_.uiFont(1));
      p.drawText(viewport()->rect(), Qt::AlignCenter,
                 QString::fromStdString(akseq::loc::tr("score.empty")));
      return;
    }
    const int scroll = verticalScrollBar()->value();
    p.translate(kPageX, kPageY - scroll);
    // THE PAPER IS FIT TO THE WINDOW'S WIDTH, and the print path applies the same page geometry to the
    // printer's paper. The scroll range is in scaled pixels for the same reason.
    p.scale(viewScale_, viewScale_);
    // Only the systems in the viewport are painted. The score can be many sheets tall, and tracking the
    // playhead redraws the canvas on every tick — painting every off-screen sheet's notes and annotations
    // was the Score tab's playback cost even though QPainter clipped the result away.
    const double scale = std::max(viewScale_, 1e-6);
    // CULL TO WHAT THIS PAINT ACTUALLY TOUCHES (event->rect()), not merely the viewport: a playhead
    // update asks for a narrow band, and the other systems on the page must not be walked for it.
    const QRect clip = event->rect();
    visiblePageRect_ = QRectF((static_cast<double>(clip.left()) - kPageX) / scale,
                              (static_cast<double>(clip.top()) - kPageY + scroll) / scale,
                              static_cast<double>(clip.width()) / scale,
                              static_cast<double>(clip.height()) / scale);
    paintSheets(p);
    drawPlayhead(p);
  }

  // THE SHEETS, IN LAYOUT COORDINATES — one routine for the screen and for the print button, so the paper
  // the printer produces is the geometry the user is looking at and not a second opinion about it.
  //
  // The layout decides where a break falls (core: `ScoreLayout::pageTops` / `ScoreSystem::page`); this
  // paints one rectangle per sheet, the title band on page 1, the systems of that sheet, the legend in the
  // LAST sheet's foot, and — between two sheets — the divider with the next page's number, which is what
  // the user asked for: pages "divided with a page indicator". `pageTops` is empty only for a layout that
  // could not paginate (no song or no parts), and then the one continuous page paints exactly as before.
  void paintSheets(QPainter& p) {
    const bool paginated = !layout_.pageTops.empty() && layout_.pageHeight > 0.0;
    if (!paginated) {
      paintOneSheet(p, 0);
      return;
    }
    const std::size_t lastPage = layout_.pageTops.size() - 1;
    for (std::size_t sheet = 0; sheet < layout_.pageTops.size(); ++sheet) {
      paintOneSheet(p, sheet);
      if (sheet < lastPage) drawPageDivider(p, sheet);
    }
  }

  // ONE SHEET. `sheet` is ignored on the continuous page, which is sheet 0 of itself.
  void paintOneSheet(QPainter& p, std::size_t sheet) {
    const bool paginated = !layout_.pageTops.empty() && layout_.pageHeight > 0.0;
    const std::size_t lastPage = paginated ? layout_.pageTops.size() - 1 : 0;
    const double top = paginated ? layout_.pageTops[sheet] : 0.0;
    const double sheetHeight = paginated ? layout_.pageHeight : layout_.height;
    if (top + sheetHeight < visiblePageRect_.top() || top > visiblePageRect_.bottom()) return;
    const QRectF page(0.0, top, layout_.width, sheetHeight);
    p.fillRect(page, theme_.paneBg);
    // NO BRUSH FOR THE BORDER: drawRect FILLS with the current brush, and a brush left over from the previous
    // sheet's last effect chip painted this page's rectangle in the chip's colour (a green sheet on page 2).
    p.setBrush(Qt::NoBrush);
    p.setPen(theme_.border);
    p.drawRect(page.adjusted(0.5, 0.5, -0.5, -0.5));
    // THE CONTENT IS SCALED ABOUT THE PAGE'S TOP-CENTRE (`layout_.width / 2.0, top`) so a full-score system fits
    // the page vertically while staying horizontally centred on the 8.5 x 11 sheet.
    const double centreX = layout_.width / 2.0;
    p.save();
    p.translate(centreX, top);
    p.scale(contentScale_, contentScale_);
    p.translate(-centreX, -top);
    // The title band and the song-level header live on the FIRST sheet only; page 1 starts at y=0.
    if (sheet == 0) drawHeader(p);
    for (const ScoreSystem& system : layout_.systems) {
      if (paginated && static_cast<std::size_t>(system.page) != sheet) continue;
      const double systemTopInPage = top + (system.topY - top) * contentScale_;
      const double systemBottomInPage = top + (system.bottomY - top) * contentScale_;
      if (systemBottomInPage < visiblePageRect_.top() ||
          systemTopInPage > visiblePageRect_.bottom()) {
        continue;
      }
      drawSystem(p, system);
    }
    if (sheet == lastPage) drawLegend(p);
    p.restore();
  }

  // A PAPER VERSION OF THE THEME, for the print button. The screen palette is dark; printing it as-is would
  // put light ink on a black page. The instrument colours are kept (they are the score's own grouping of the
  // parts); the furniture becomes ink on white. Quick throw-in: this is not a colour-managed print profile.
  Theme paperTheme() const {
    Theme paper = theme_;
    paper.windowBg = QColor(255, 255, 255);
    paper.paneBg = QColor(255, 255, 255);
    paper.panelBg = QColor(248, 248, 248);
    paper.headerBg = QColor(245, 245, 245);
    paper.textPrimary = QColor(20, 20, 20);
    paper.textDim = QColor(70, 70, 70);
    paper.textFaint = QColor(110, 110, 110);
    paper.border = QColor(140, 140, 140);
    paper.borderStrong = QColor(90, 90, 90);
    paper.gridLine = QColor(200, 200, 200);
    paper.gridLineStrong = QColor(160, 160, 160);
    paper.accent = QColor(30, 80, 160);
    paper.accentHover = QColor(20, 60, 130);
    paper.playhead = QColor(200, 30, 30);
    return paper;
  }

#ifdef AKSEQ_HAS_PRINT_SUPPORT
 public:
  // THE PAGE SIZE COMES FROM THE LAYOUT'S PAPER, not from the printer's default: the sheet is mapped 1:1, so a
  // Letter page is printed on Letter paper at real notation size, and a page that grew for a full-score
  // system is requested at its own size rather than squeezed onto Letter (which is what made the first
  // version print the whole song tiny on one page). A real printer may refuse a custom size; that is not
  // fatal — the page is then scaled to fit whatever page the printer does offer.
  void configurePaper(QPrinter& printer) const {
    // THE DEVICE RESOLUTION MATTERS TO THE TEXT, AND ONLY TO THE TEXT. Theme fonts are POINT sizes: at a
    // 1200-dpi printer a 9 pt label is 150 device pixels before the page scale is applied on top, so the title
    // and every mark printed enormous and the title band ran over the first staff (seen in the first preview
    // capture). 96 dpi makes a point resolve to the same ~1.33 px the screen uses, so the page scale maps the
    // layout's pixel sizes to paper 1:1; the staff lines and note shapes are vector and stay crisp at any
    // resolution.
    printer.setResolution(96);
    // EVERY SHEET IS US LETTER. The content can be drawn smaller inside a sheet (contentScale_) so that a
    // full-score system fits, but the PAPER never changes: 8.5 x 11 in, on paper and in the PDF alike.
    printer.setPageSize(QPageSize(QPageSize::Letter));
    // The page's own margins are part of the drawing (title band, foot), so the printer's hardware margins
    // would be a second, different margin. Zero them; a printer that cannot honour zero keeps its minimum.
    QPageLayout layout = printer.pageLayout();
    layout.setMargins(QMarginsF(0.0, 0.0, 0.0, 0.0));
    printer.setPageLayout(layout);
  }

  // PRINT THE SHEETS. One sheet per printer page: the layout's page rectangle is mapped onto the printer's
  // paper and painted with the paper theme above. The print preview dialog calls this for every preview page
  // it draws, and the print button calls it on the real printer, so the preview cannot disagree with the
  // paper.
  bool printSheets(QPrinter& printer) {
    if (layout_.systems.empty()) return false;
    configurePaper(printer);
    const Theme screen = theme_;
    theme_ = paperTheme();
    bool printed = false;
    QPainter painter;
    if (painter.begin(&printer)) {
      const bool paginated = !layout_.pageTops.empty() && layout_.pageHeight > 0.0;
      const int sheetCount = paginated ? static_cast<int>(layout_.pageTops.size()) : 1;
      for (int sheet = 0; sheet < sheetCount; ++sheet) {
        if (sheet > 0 && !printer.newPage()) break;
        const QRect paperRect = printer.pageLayout().paintRectPixels(printer.resolution());
        const double sheetHeight = paginated ? layout_.pageHeight : layout_.height;
        const double scale =
            std::min(static_cast<double>(paperRect.width()) / std::max(layout_.width, 1.0),
                     static_cast<double>(paperRect.height()) / std::max(sheetHeight, 1.0));
        painter.save();
        painter.setClipRect(paperRect);
        painter.translate(paperRect.left() + (paperRect.width() - layout_.width * scale) / 2.0,
                          paperRect.top() + (paperRect.height() - sheetHeight * scale) / 2.0);
        painter.scale(scale, scale);
        if (paginated) painter.translate(0.0, -layout_.pageTops[static_cast<std::size_t>(sheet)]);
        paintOneSheet(painter, static_cast<std::size_t>(sheet));
        painter.restore();
        printed = true;
      }
      painter.end();
    }
    theme_ = screen;
    return printed;
  }

  // RENDER THE SHEETS TO A PDF, headlessly: the print path without any dialog. This is the seam
  // `--score-print-pdf` uses so the page count in the PDF can be compared with the layout's `sheets` — the
  // one part of printing that a machine can check.
  std::string printPdfForCheck(const QString& path) {
    if (layout_.systems.empty()) return "score PDF: no page to print";
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(path);
    printer.setColorMode(QPrinter::Color);
    const bool printed = printSheets(printer);
    const std::size_t sheetCount = layout_.pageTops.empty() ? 1u : layout_.pageTops.size();
    if (!printed) return "score PDF: FAILED to render";
    return "score PDF: " + path.toStdString() + " written, sheets=" + std::to_string(sheetCount);
  }
 protected:
#endif

  // THE PAGE INDICATOR. Between two sheets: a dashed rule across the page with the number of the sheet
  // after the break sitting in it ("Page 2 of 3"). It lives in core's `pageGap`, so no system can ever be
  // mistaken for part of the divider and the divider can never clip a staff.
  void drawPageDivider(QPainter& p, std::size_t sheet) {
    const double gapTop = layout_.pageTops[sheet] + layout_.pageHeight;
    const double midY = gapTop + layout_.pageGap / 2.0;
    const QString label = QString::fromStdString(akseq::loc::tr(
        "score.page.indicator",
        {{"page", std::to_string(sheet + 2)}, {"pages", std::to_string(layout_.pageTops.size())}}));
    p.setFont(theme_.uiFont(-1));
    const QFontMetricsF metrics(p.font());
    const double textWidth = metrics.horizontalAdvance(label) + 16.0;
    const double centre = layout_.width / 2.0;
    p.setPen(QPen(theme_.border, 1.0, Qt::DashLine));
    p.drawLine(QPointF(0.0, midY), QPointF(centre - textWidth / 2.0, midY));
    p.drawLine(QPointF(centre + textWidth / 2.0, midY), QPointF(layout_.width, midY));
    p.setPen(theme_.textDim);
    p.drawText(QRectF(centre - textWidth / 2.0, gapTop, textWidth, layout_.pageGap), Qt::AlignCenter,
               label);
  }

  void drawHeader(QPainter& p) {
    p.setPen(theme_.textPrimary);
    QFont titleFont = theme_.uiFont(9, true);
    p.setFont(titleFont);
    const QString title = title_.isEmpty() ? qword("score.untitled") : title_;
    p.drawText(QRectF(24.0, 14.0, layout_.width - 48.0, 30.0), Qt::AlignHCenter | Qt::AlignVCenter, title);
    p.setPen(theme_.textDim);
    p.setFont(theme_.uiFont(0));
    p.drawText(QRectF(24.0, 42.0, layout_.width - 48.0, 20.0), Qt::AlignHCenter | Qt::AlignVCenter,
               qword("score.subtitle"));

    // THE SYSTEM-STATE BLOCK: song-level facts belong here, not repeated on every staff (docs/149 §5.6).
    double y = 16.0;
    const QFont small = theme_.uiFont(-1);
    p.setFont(small);
    for (const ScoreAnnotation& a : layout_.systemState) {
      QString text = annotationWord(a);
      const std::string key = a.nameKey != nullptr ? std::string(a.nameKey) : std::string();
      if (key == "score.state.tempo") {
        text = QString::fromStdString(akseq::loc::tr("score.state.tempo.value",
                                                     {{"bpm", number(a.value, 2).toStdString()}}));
      } else if (key == "score.state.meter") {
        text = QString::fromStdString(akseq::loc::tr(
            "score.state.meter.value",
            {{"beats", std::to_string(static_cast<int>(a.value))},
             {"denominator", std::to_string(layout_.denominator)}}));
      } else if (key == "score.state.meter.assumed") {
        text = QString::fromStdString(akseq::loc::tr(
            "score.state.meter.assumed.value",
            {{"beats", std::to_string(layout_.beatsPerMeasure)},
             {"denominator", std::to_string(layout_.denominator)}}));
      } else if (key == "effect.name.psx") {
        text = QString::fromStdString(akseq::loc::tr("score.state.reverb.value",
                                                     {{"preset", number(a.value, 0).toStdString()}}));
      }
      p.setPen(key == "score.state.meter.assumed" ? theme_.caution : theme_.textDim);
      p.drawText(QRectF(24.0, y, layout_.width - 48.0, 16.0), Qt::AlignRight | Qt::AlignVCenter, text);
      y += 16.0;
    }
  }

  // A staff's five lines and its furniture.
  // A staff's five lines and its furniture (clef, key sig, time sig, barlines).
  //
  // IN AUTHENTIC SHEET MUSIC:
  // The 5 staff lines run continuously from the left edge of the system across the clef, key signature,
  // time signature, and all the measures. An initial vertical barline binds the 5 lines at the left edge.
  // The system header (clef + key sig + time sig) is embedded DIRECTLY ON the staff lines, followed by the
  // barline for Measure 1.
  void drawStaffFurniture(QPainter& p, const ScoreStaff& staff, const ScoreSystem& system) {
    const double space = layout_.pixelsPerSpace;
    const double bottom = staff.topY + 4.0 * space;

    // 1. The 5 staff lines run continuously across the entire system:
    p.setPen(QPen(theme_.textDim, 1.0));
    for (int line = 0; line < 5; ++line) {
      const double y = staff.topY + line * space;
      p.drawLine(QPointF(staff.left, y), QPointF(staff.right, y));
    }

    // 2. Initial vertical system barline connecting the 5 lines at the left:
    p.setPen(QPen(theme_.textPrimary, 1.5));
    p.drawLine(QPointF(staff.left, staff.topY), QPointF(staff.left, bottom));

    // 3. The Clef, embedded directly on the 5 staff lines:
    const double clefX = staff.left + 4.0;
    const double clefW = 22.0 * (space / 7.0);
    if (staff.clef == ScoreClef::Bass) {
      const QRectF clefBox(clefX, staff.topY - 0.2 * space, 20.0 * (space / 7.0), 4.2 * space);
      if (!drawMusicGlyph(p, ScoreSymbol::BassClef, clefBox, theme_.textPrimary, theme_.uiFont(0))) {
        drawFallbackClef(p, staff, clefBox);
      }
    } else if (staff.clef == ScoreClef::Percussion) {
      const QRectF clefBox(clefX, staff.topY + 0.8 * space, 16.0 * (space / 7.0), 2.4 * space);
      if (!drawMusicGlyph(p, ScoreSymbol::PercussionClef, clefBox, theme_.textPrimary, theme_.uiFont(0))) {
        drawFallbackClef(p, staff, clefBox);
      }
    } else {
      const QRectF clefBox(clefX, staff.topY - 1.4 * space, 22.0 * (space / 7.0), 6.8 * space);
      if (!drawMusicGlyph(p, ScoreSymbol::TrebleClef, clefBox, theme_.textPrimary, theme_.uiFont(0))) {
        drawFallbackClef(p, staff, clefBox);
      }
    }

    // 4. The Key Signature, embedded on the staff lines right after the clef:
    double keySigEndX = clefX + clefW + 4.0;
    if (staff.keySignature != 0 && !staff.percussion) {
      keySigEndX = drawKeySignature(p, staff, keySigEndX);
    }

    // 5. The Time Signature, embedded on the staff lines:
    // In standard notation, the time signature is printed on the first system of the piece.
    if (system.firstMeasure == 0) {
      const double timeSigX = keySigEndX + 5.0;
      const double timeSigW = 18.0 * (space / 7.0);
      p.setPen(theme_.textPrimary);
      QFont meterFont = theme_.uiFont(0, true);
      meterFont.setPixelSize(static_cast<int>(std::round(2.0 * space * 0.95)));
      meterFont.setBold(true);
      p.setFont(meterFont);
      p.drawText(QRectF(timeSigX, staff.topY + 0.05 * space, timeSigW, 1.95 * space), Qt::AlignCenter,
                 QString::number(layout_.beatsPerMeasure));
      p.drawText(QRectF(timeSigX, staff.topY + 2.0 * space, timeSigW, 1.95 * space), Qt::AlignCenter,
                 QString::number(layout_.denominator));
    }

    // 6. Barline separating the system header from the first measure:
    const double headerRight = staff.left + system.headerWidth;
    p.setPen(QPen(theme_.textDim, 1.0));
    p.drawLine(QPointF(headerRight, staff.topY), QPointF(headerRight, bottom));

    // 7. Measure number at the start of each system:
    p.setFont(theme_.uiFont(-2, true));
    p.setPen(theme_.textDim);
    p.drawText(QRectF(headerRight - 2.0, staff.topY - 14.0, 32.0, 12.0), Qt::AlignLeft,
               QString::number(system.firstMeasure + 1));

    // 8. Measure barlines:
    for (int i = 0; i < system.measureCount; ++i) {
      const int bar = system.firstMeasure + i;
      if (bar < 0 || static_cast<std::size_t>(bar) >= layout_.measures.size()) continue;
      const auto& measure = layout_.measures[static_cast<std::size_t>(bar)];
      const double barRight = measure.x + measure.width;
      const bool isFinalBarOfSong = (bar + 1 == static_cast<int>(layout_.measures.size()));
      if (isFinalBarOfSong) {
        // Double barline on the final measure of the piece (thin bar + thick bar):
        p.setPen(QPen(theme_.textDim, 1.0));
        p.drawLine(QPointF(barRight - 4.0, staff.topY), QPointF(barRight - 4.0, bottom));
        p.setPen(QPen(theme_.textPrimary, 2.5));
        p.drawLine(QPointF(barRight, staff.topY), QPointF(barRight, bottom));
      } else {
        p.setPen(QPen(theme_.textDim, 1.0));
        p.drawLine(QPointF(barRight, staff.topY), QPointF(barRight, bottom));
      }
    }
  }

  void drawFallbackClef(QPainter& p, const ScoreStaff& staff, const QRectF& box) {
    p.setPen(QPen(theme_.textPrimary, 1.4));
    if (staff.clef == ScoreClef::Percussion) {
      p.drawLine(box.left() + box.width() * 0.35, box.top() + 4, box.left() + box.width() * 0.35,
                 box.bottom() - 4);
      p.drawLine(box.left() + box.width() * 0.65, box.top() + 4, box.left() + box.width() * 0.65,
                 box.bottom() - 4);
      return;
    }
    const QString letter = staff.clef == ScoreClef::Bass ? QStringLiteral("F") : QStringLiteral("G");
    p.setFont(theme_.uiFont(6, true));
    p.drawText(box, Qt::AlignCenter, letter);
  }

  // A KEY SIGNATURE, embedded directly on the staff lines right after the clef.
  double drawKeySignature(QPainter& p, const ScoreStaff& staff, double startX) {
    const int fifths = staff.keySignature;
    if (fifths == 0 || staff.percussion) return startX;
    const double space = layout_.pixelsPerSpace;
    const double bottomLine = staff.topY + 4.0 * space;
    const bool bass = staff.clef == ScoreClef::Bass;
    const int bottomStep = bass ? 18 : 30;
    static const int kTrebleSharp[7] = {38, 35, 39, 36, 33, 37, 34};
    static const int kTrebleFlat[7] = {34, 37, 33, 36, 32, 35, 31};
    static const int kBassSharp[7] = {24, 21, 25, 22, 19, 23, 20};
    static const int kBassFlat[7] = {27, 23, 26, 22, 18, 21, 17};
    const int* steps = fifths > 0 ? (bass ? kBassSharp : kTrebleSharp)
                                  : (bass ? kBassFlat : kTrebleFlat);
    const int count = std::min(std::abs(fifths), 7);
    const double stepW = 8.5 * (space / 7.0);
    for (int i = 0; i < count; ++i) {
      const double y = bottomLine - static_cast<double>(steps[i] - bottomStep) * (space / 2.0);
      const QRectF box(startX + i * stepW, y - 1.25 * space, 9.0 * (space / 7.0), 2.5 * space);
      if (!drawMusicGlyph(p, fifths > 0 ? ScoreSymbol::AccidentalSharp : ScoreSymbol::AccidentalFlat, box,
                          theme_.textPrimary, theme_.uiFont(0))) {
        p.setPen(theme_.textPrimary);
        p.setFont(theme_.uiFont(-1, true));
        p.drawText(box, Qt::AlignCenter, fifths > 0 ? QStringLiteral("#") : QStringLiteral("b"));
      }
    }
    return startX + count * stepW;
  }

  void drawSystem(QPainter& p, const ScoreSystem& system) {
    // The system's staves; one part label per part (a grand staff has two staves with the same partIndex).
    int lastPart = -1;
    for (std::size_t s = 0; s < system.staves.size(); ++s) {
      const ScoreStaff& staff = system.staves[s];
      if (staff.partIndex != lastPart) {
        drawPartLabel(p, staff, s);
        lastPart = staff.partIndex;
      }
      drawStaffFurniture(p, staff, system);
      drawNotes(p, staff);
      drawRests(p, staff);
      drawTriplets(p, staff);
      drawAnnotations(p, staff);
      drawGrandBracket(p, system, s);
    }
    drawLoops(p, system);
  }

  void drawPartLabel(QPainter& p, const ScoreStaff& staff, std::size_t staffIndexInSystem) {
    const double space = layout_.pixelsPerSpace;
    p.setPen(theme_.textPrimary);
    p.setFont(theme_.uiFont(0, true));
    p.drawText(QRectF(16.0, staff.topY - space, 106.0, 2.2 * space), Qt::AlignLeft | Qt::AlignVCenter,
               QString::fromStdString(staff.label));
    if (!staff.instrument.empty() && staff.instrument != staff.label) {
      p.setPen(theme_.textDim);
      p.setFont(theme_.uiFont(-1));
      p.drawText(QRectF(16.0, staff.topY + 1.2 * space, 112.0, 2.0 * space),
                 Qt::AlignLeft | Qt::AlignVCenter, QString::fromStdString(staff.instrument));
    }
    (void)staffIndexInSystem;
  }

  void drawGrandBracket(QPainter& p, const ScoreSystem& system, std::size_t index) {
    if (index == 0) return;
    const ScoreStaff& staff = system.staves[index];
    const ScoreStaff& above = system.staves[index - 1];
    if (above.partIndex != staff.partIndex) return;
    p.setPen(QPen(theme_.textDim, 1.2));
    p.drawLine(QPointF(staff.left - 6.0, above.topY), QPointF(staff.left - 6.0, staff.topY + 4.0 * layout_.pixelsPerSpace));
  }

  void drawNotes(QPainter& p, const ScoreStaff& staff) {
    const double space = layout_.pixelsPerSpace;
    const double bottom = staff.topY + 4.0 * space;
    // WHICH NOTES ARE SOUNDING AT THE PLAYHEAD. The page follows the model timeline, and a printed piece carries
    // its own tick span, so this is an exact test rather than a nearest-note guess. A highlighted note is the
    // same colour as the playhead, which is how the reader connects the bar line to the note being heard.
    const auto sounding = [this](const ScoreNote& note) {
      const double scaledPlayhead =
          static_cast<double>(playheadModelTick_) * layout_.timeScale;
      return scaledPlayhead >= note.tick &&
             scaledPlayhead < note.tick + std::max(note.ticks, 1);
    };
    // ledger lines
    p.setPen(QPen(theme_.textDim, 0.8));
    for (const ScoreNote& note : staff.notes) {
      double y = note.y;
      if (y > bottom + 0.5) {
        for (double ledger = bottom + space; ledger <= y + space; ledger += space) {
          p.drawLine(QPointF(note.x - 6.0, ledger), QPointF(note.x + 6.0, ledger));
        }
      } else if (y < staff.topY - 0.5) {
        for (double ledger = staff.topY - space; ledger >= y - space; ledger -= space) {
          p.drawLine(QPointF(note.x - 6.0, ledger), QPointF(note.x + 6.0, ledger));
        }
      }
    }

    // Precompute beam lines for all beamed groups so stems connect directly to the beam with no gaps
    struct BeamLine {
      double startY = 0.0;
      double slope = 0.0;
      double ax = 0.0;
      double bx = 0.0;
      int stem = 1;
    };
    std::map<int, BeamLine> beamLines;
    std::map<int, std::vector<const ScoreNote*>> groups;
    for (const ScoreNote& note : staff.notes) {
      if (note.beamGroup >= 0) groups[note.beamGroup].push_back(&note);
    }
    for (const auto& [group, bnotes] : groups) {
      std::vector<const ScoreNote*> positions;
      for (const ScoreNote* note : bnotes) {
        if (positions.empty() || positions.back()->tick != note->tick) positions.push_back(note);
      }
      if (positions.empty()) continue;
      const ScoreNote& first = *positions.front();
      const ScoreNote& last = *positions.back();
      const int groupStem = first.stem;
      const double ax = groupStem > 0 ? first.x + 0.58 * space : first.x - 0.58 * space;
      const double bx = groupStem > 0 ? last.x + 0.58 * space : last.x - 0.58 * space;
      const double spanX = std::max(bx - ax, 1.0);

      // In standard music engraving (Gould Behind Bars p. 20):
      // The beam slope should never exceed 1.0 staff space across the span.
      // If the contour leaps or is non-monotonic, beam is horizontal (slope = 0).
      double slope = 0.0;
      if (positions.size() == 2) {
        const double rawDy = (last.y - first.y);
        const double maxDy = 1.0 * space;
        slope = std::clamp(rawDy, -maxDy, maxDy) / spanX;
      }

      double startY = (groupStem > 0) ? 999999.0 : -999999.0;
      for (const ScoreNote* n : positions) {
        const double nx = groupStem > 0 ? n->x + 0.58 * space : n->x - 0.58 * space;
        const double targetY = n->y + (groupStem > 0 ? -3.2 * space : 3.2 * space);
        const double projStartY = targetY - slope * (nx - ax);
        if (groupStem > 0) {
          startY = std::min(startY, projStartY);
        } else {
          startY = std::max(startY, projStartY);
        }
      }
      BeamLine bl;
      bl.startY = startY;
      bl.slope = slope;
      bl.ax = ax;
      bl.bx = bx;
      bl.stem = groupStem;
      beamLines[group] = bl;
    }

    std::size_t i = 0;
    while (i < staff.notes.size()) {
      std::size_t j = i + 1;
      while (j < staff.notes.size() && staff.notes[j].tick == staff.notes[i].tick &&
             staff.notes[j].voice == staff.notes[i].voice) {
        ++j;
      }
      bool chordSounding = false;
      for (std::size_t k = i; k < j; ++k) chordSounding = chordSounding || sounding(staff.notes[k]);
      // the chord's accidentals
      for (std::size_t k = i; k < j; ++k) {
        const ScoreNote& note = staff.notes[k];
        if (note.accidental == 0) continue;
        const QColor ink = sounding(note) ? theme_.playhead : theme_.textPrimary;
        const ScoreSymbol symbol = note.accidental == 1   ? ScoreSymbol::AccidentalSharp
                                   : note.accidental == -1 ? ScoreSymbol::AccidentalFlat
                                   : note.accidental == 2   ? ScoreSymbol::AccidentalDoubleSharp
                                   : note.accidental == -2  ? ScoreSymbol::AccidentalDoubleFlat
                                                            : ScoreSymbol::AccidentalNatural;
        if (!drawMusicGlyph(p, symbol, QRectF(note.x - 16.0, note.y - 1.6 * space, 12.0, 3.2 * space),
                            ink, theme_.uiFont(0))) {
          p.setPen(ink);
          p.setFont(theme_.uiFont(1, true));
          const QString text = note.accidental == 1 ? QStringLiteral("#")
                               : note.accidental == -1 ? QStringLiteral("b")
                               : note.accidental == 3 ? QStringLiteral("n")
                                                        : QStringLiteral("?");
          p.drawText(QRectF(note.x - 18.0, note.y - space, 14.0, 2.0 * space), Qt::AlignCenter, text);
        }
      }
      // noteheads and stems
      const ScoreNote& first = staff.notes[i];
      const bool whole = first.denominator == 1;
      const bool half = first.denominator == 2;
      const QColor ink = chordSounding ? theme_.playhead : theme_.textPrimary;
      for (std::size_t k = i; k < j; ++k) {
        const ScoreNote& note = staff.notes[k];
        const QRectF head(note.x - 0.65 * space, note.y - 0.46 * space, 1.3 * space, 0.92 * space);
        if (sounding(note)) {
          // A RADIANT GLOWING PLAYHEAD HALO behind the notehead:
          p.setPen(Qt::NoPen);
          QColor halo = theme_.playhead;
          halo.setAlpha(120);
          p.setBrush(halo);
          p.drawEllipse(head.adjusted(-3.5, -3.5, 3.5, 3.5));
        }
        p.setPen(QPen(ink, sounding(note) ? 1.6 : 1.2));
        p.setBrush(ink);
        if (whole) {
          p.setBrush(Qt::NoBrush);
          p.drawEllipse(head.adjusted(0.6, 0.6, -0.6, -0.6));
        } else if (half) {
          p.setBrush(Qt::NoBrush);
          p.drawEllipse(head);
        } else {
          p.drawEllipse(head);
        }
        // dots
        if (note.dots > 0) {
          p.setBrush(ink);
          for (int d = 0; d < note.dots; ++d) {
            p.drawEllipse(QPointF(note.x + 1.1 * space + d * 0.55 * space, note.y - 0.3 * space),
                          0.16 * space, 0.16 * space);
          }
        }
        if (whole) continue;
        // stem
        const double stemX = note.stem > 0 ? note.x + 0.58 * space : note.x - 0.58 * space;
        double stemY = note.y + (note.stem > 0 ? -3.5 * space : 3.5 * space);
        if (note.beamGroup >= 0) {
          const auto blIt = beamLines.find(note.beamGroup);
          if (blIt != beamLines.end()) {
            stemY = blIt->second.startY + blIt->second.slope * (stemX - blIt->second.ax);
          }
        }
        p.setPen(QPen(ink, sounding(note) ? 1.8 : std::max(1.2, space * 0.16)));
        p.drawLine(QPointF(stemX, note.y), QPointF(stemX, stemY));
        // a flag when the note is not beamed
        if (note.beamGroup < 0) {
          const int beams = beamsForDenominator(note.denominator);
          for (int b = 0; b < beams; ++b) {
            QPainterPath flag;
            const double fy = stemY + (note.stem > 0 ? b * 0.6 * space : -b * 0.6 * space);
            flag.moveTo(stemX, fy);
            flag.cubicTo(stemX + 1.3 * space, fy + (note.stem > 0 ? 0.9 * space : -0.9 * space),
                         stemX + 1.1 * space, fy + (note.stem > 0 ? 1.8 * space : -1.8 * space),
                         stemX + 0.5 * space, fy + (note.stem > 0 ? 2.4 * space : -2.4 * space));
            p.setBrush(Qt::NoBrush);
            p.drawPath(flag);
          }
        }
      }
      // ties from this chord (curving on the notehead side, opposite the stem)
      for (std::size_t k = i; k < j; ++k) {
        const ScoreNote& note = staff.notes[k];
        if (!note.tieToNext) continue;
        const ScoreNote* target = nullptr;
        for (const ScoreNote& other : staff.notes) {
          if (other.tieFromPrev && other.key == note.key && other.tick == note.tick + note.ticks &&
              other.voice == note.voice) {
            target = &other;
            break;
          }
        }
        if (target == nullptr) continue;
        QPainterPath tie;
        const double y = note.y + (note.stem > 0 ? 0.65 * space : -0.65 * space);
        const double y2 = target->y + (target->stem > 0 ? 0.65 * space : -0.65 * space);
        const double midY = (y + y2) / 2.0 + (note.stem > 0 ? 0.85 * space : -0.85 * space);
        tie.moveTo(note.x + 0.6 * space, y);
        tie.quadTo((note.x + target->x) / 2.0, midY, target->x - 0.6 * space, y2);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(theme_.textPrimary, std::max(1.8, space * 0.22), Qt::SolidLine, Qt::RoundCap));
        p.drawPath(tie);
      }
      // slurs into this chord
      for (std::size_t k = i; k < j; ++k) {
        const ScoreNote& note = staff.notes[k];
        if (!note.slurredInto) continue;
        const ScoreNote* from = nullptr;
        for (const ScoreNote& other : staff.notes) {
          if (other.key == note.slurFromKey && other.tick == note.slurFromTick &&
              other.voice == note.voice) {
            from = &other;
            break;
          }
        }
        if (from == nullptr) continue;
        QPainterPath slur;
        const double y = note.y + (note.stem > 0 ? 0.85 * space : -0.85 * space);
        const double y2 = from->y + (from->stem > 0 ? 0.85 * space : -0.85 * space);
        const double midY = (y + y2) / 2.0 + (note.stem > 0 ? 1.4 * space : -1.4 * space);
        slur.moveTo(from->x + 0.6 * space, y2);
        slur.quadTo((from->x + note.x) / 2.0, midY, note.x - 0.6 * space, y);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(theme_.slurCurve, std::max(1.8, space * 0.22), Qt::SolidLine, Qt::RoundCap));
        p.drawPath(slur);
      }
      // a pitch slide
      for (std::size_t k = i; k < j; ++k) {
        const ScoreNote& note = staff.notes[k];
        if (!note.hasPitchSlide) continue;
        const double targetY = note.y - note.slideSemitones * (space / 4.0);
        const double targetX = note.x + std::clamp(static_cast<double>(note.slideLength) * 1.2, 8.0, 40.0);
        p.setPen(QPen(theme_.effectPitchWheel, 1.2));
        p.drawLine(QPointF(note.x + 0.7 * space, note.y), QPointF(targetX, targetY));
        p.drawLine(QPointF(targetX, targetY), QPointF(targetX - 3.0, targetY - 3.0));
        p.drawLine(QPointF(targetX, targetY), QPointF(targetX - 3.0, targetY + 3.0));
      }
      i = j;
    }
    // beams - SOLID MUSICAL BEAMS (thickness ~0.48 space, capped slope, stems accurately connecting)
    const double beamThickness = std::max(3.5, space * 0.48);
    const double beamStep = beamThickness * 1.55;
    for (const auto& [group, notes] : groups) {
      const auto blIt = beamLines.find(group);
      if (blIt == beamLines.end()) continue;
      const BeamLine& bl = blIt->second;
      std::vector<const ScoreNote*> positions;
      for (const ScoreNote* note : notes) {
        if (positions.empty() || positions.back()->tick != note->tick) positions.push_back(note);
      }
      for (std::size_t k = 0; k + 1 < positions.size(); ++k) {
        const ScoreNote& a = *positions[k];
        const ScoreNote& b = *positions[k + 1];
        const double ax = bl.stem > 0 ? a.x + 0.58 * space : a.x - 0.58 * space;
        const double bx = bl.stem > 0 ? b.x + 0.58 * space : b.x - 0.58 * space;
        const double ay = bl.startY + bl.slope * (ax - bl.ax);
        const double by = bl.startY + bl.slope * (bx - bl.ax);
        const int beams = std::max(1, std::min(a.beamCount, b.beamCount));
        const QColor beamInk =
            (sounding(a) || sounding(b)) ? theme_.playhead : theme_.textPrimary;
        p.setPen(QPen(beamInk, beamThickness, Qt::SolidLine, Qt::FlatCap));
        for (int level = 0; level < beams; ++level) {
          const double offset = level * beamStep * (bl.stem > 0 ? 1.0 : -1.0);
          p.drawLine(QPointF(ax, ay + offset), QPointF(bx, by + offset));
        }
        // Fractional secondary beam stubs for mixed 8th/16th note rhythms
        if (a.beamCount > beams) {
          const double stubLen = std::min(space * 1.2, (bx - ax) * 0.45);
          for (int level = beams; level < a.beamCount; ++level) {
            const double offset = level * beamStep * (bl.stem > 0 ? 1.0 : -1.0);
            p.drawLine(QPointF(ax, ay + offset), QPointF(ax + stubLen, ay + offset));
          }
        } else if (b.beamCount > beams) {
          const double stubLen = std::min(space * 1.2, (bx - ax) * 0.45);
          for (int level = beams; level < b.beamCount; ++level) {
            const double offset = level * beamStep * (bl.stem > 0 ? 1.0 : -1.0);
            p.drawLine(QPointF(bx - stubLen, by + offset), QPointF(bx, by + offset));
          }
        }
      }
    }
  }

  void drawRests(QPainter& p, const ScoreStaff& staff) {
    const double space = layout_.pixelsPerSpace;
    for (const ScoreRest& rest : staff.rests) {
      ScoreSymbol symbol = ScoreSymbol::RestQuarter;
      if (rest.measureRest || rest.denominator == 1) symbol = ScoreSymbol::RestWhole;
      else if (rest.denominator == 2) symbol = ScoreSymbol::RestHalf;
      else if (rest.denominator == 4) symbol = ScoreSymbol::RestQuarter;
      else if (rest.denominator == 8) symbol = ScoreSymbol::RestEighth;
      else if (rest.denominator == 16) symbol = ScoreSymbol::RestSixteenth;
      else if (rest.denominator >= 32) symbol = ScoreSymbol::RestThirtySecond;
      const QRectF box(rest.x - 0.5 * space, staff.topY + 1.4 * space, 1.2 * space, 2.2 * space);
      if (!drawMusicGlyph(p, symbol, box, theme_.textDim, theme_.uiFont(0))) {
        p.setPen(theme_.textPrimary);
        p.setFont(theme_.uiFont(0, true));
        p.drawText(box, Qt::AlignCenter, QStringLiteral("R"));
      }
    }
  }

  // A "3" BRACKET OVER A TRIPLET GROUP.
  // In standard music engraving:
  // When triplet notes are beamed together, the beam itself serves as the grouping bracket; the bold numeral "3"
  // is placed directly on the beam side. When unbeamed, mixed with rests, or spanning quarter/16th figures,
  // an authentic bracket with centered "3" is drawn across the entire triplet window.
  void drawTriplets(QPainter& p, const ScoreStaff& staff) {
    const double space = layout_.pixelsPerSpace;
    const double timeScale = layout_.timeScale > 0.0 ? layout_.timeScale : 1.0;
    const int effectiveTpb = std::max(1, static_cast<int>(std::round(layout_.ticksPerBeat * timeScale)));
    const int effectiveTpbBar = std::max(effectiveTpb * layout_.beatsPerMeasure, 1);

    // Collect all triplet items on this staff (notes and rests):
    struct Item {
      std::int32_t tick = 0;
      int ticks = 0;
      int denominator = 4;
      int voice = 0;
      double x = 0.0;
      double y = 0.0;
      int stem = 1;
      int beamGroup = -1;
      bool isRest = false;
    };
    std::vector<Item> items;

    // From notes (merge chords at same tick/voice into one item with min/max y):
    for (std::size_t i = 0; i < staff.notes.size();) {
      std::size_t j = i + 1;
      while (j < staff.notes.size() && staff.notes[j].tick == staff.notes[i].tick &&
             staff.notes[j].voice == staff.notes[i].voice) {
        ++j;
      }
      const ScoreNote& n = staff.notes[i];
      if (n.triplet && !n.unquantised) {
        Item item;
        item.tick = n.tick;
        item.ticks = n.ticks;
        item.denominator = n.denominator;
        item.voice = n.voice;
        item.x = n.x;
        item.y = n.y;
        item.stem = n.stem;
        item.beamGroup = n.beamGroup;
        item.isRest = false;
        items.push_back(item);
      }
      i = j;
    }

    // From rests:
    for (const ScoreRest& r : staff.rests) {
      if (r.triplet && !r.unquantised) {
        Item item;
        item.tick = r.tick;
        item.ticks = r.ticks;
        item.denominator = r.denominator;
        item.voice = r.voice;
        item.x = r.x;
        item.y = r.y;
        item.stem = 1;
        item.beamGroup = -1;
        item.isRest = true;
        items.push_back(item);
      }
    }

    if (items.empty()) return;

    // Sort items by voice, then by tick:
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
      if (a.voice != b.voice) return a.voice < b.voice;
      return a.tick < b.tick;
    });

    // Group items by their beat / multi-beat container window:
    struct GroupKey {
      int voice = 0;
      int windowSpan = 0;
      int windowIndex = 0;
      bool operator<(const GroupKey& o) const {
        if (voice != o.voice) return voice < o.voice;
        if (windowSpan != o.windowSpan) return windowSpan < o.windowSpan;
        return windowIndex < o.windowIndex;
      }
    };
    std::map<GroupKey, std::vector<Item>> groups;
    for (const Item& item : items) {
      int span = effectiveTpb;
      if (item.denominator >= 16) {
        span = std::max(effectiveTpb / 2, 1);
      } else if (item.denominator == 4) {
        span = effectiveTpb * 2;
      } else if (item.denominator <= 2) {
        span = std::max(effectiveTpbBar, 1);
      }
      const int wIdx = item.tick / span;
      groups[{item.voice, span, wIdx}].push_back(item);
    }

    for (const auto& [key, grp] : groups) {
      bool anyNote = false;
      for (const Item& itm : grp) {
        if (!itm.isRest) { anyNote = true; break; }
      }
      if (!anyNote) continue;  // Pure rests get no triplet numeral

      const Item& first = grp.front();
      const Item& last = grp.back();
      const double x1 = first.x;
      const double x2 = last.x;
      const double midX = (x1 + x2) / 2.0;

      // Check if all notes in group share the same beamGroup with no rests:
      bool allBeamed = (grp.size() >= 2);
      int commonBeamGroup = first.beamGroup;
      for (const Item& itm : grp) {
        if (itm.isRest || itm.beamGroup < 0 || itm.beamGroup != commonBeamGroup) {
          allBeamed = false;
          break;
        }
      }

      p.setFont(theme_.uiFont(-1, true));
      p.setPen(theme_.textPrimary);

      if (allBeamed) {
        // When beamed together, standard notation places numeral "3" on the beam side without bracket:
        if (first.stem > 0) {
          double minY = first.y;
          for (const Item& itm : grp) minY = std::min(minY, itm.y);
          const double beamY = minY - 3.5 * space;
          p.drawText(QRectF(midX - 8.0, beamY - 12.0, 16.0, 11.0), Qt::AlignCenter, QStringLiteral("3"));
        } else {
          double maxY = first.y;
          for (const Item& itm : grp) maxY = std::max(maxY, itm.y);
          const double beamY = maxY + 3.5 * space;
          p.drawText(QRectF(midX - 8.0, beamY + 3.0, 16.0, 11.0), Qt::AlignCenter, QStringLiteral("3"));
        }
      } else {
        // Unbeamed, mixed, or interrupted by rests -> draw an authentic bracket with numeral "3":
        int stemSum = 0;
        double minY = first.y;
        double maxY = first.y;
        for (const Item& itm : grp) {
          if (!itm.isRest) stemSum += itm.stem;
          minY = std::min(minY, itm.y);
          maxY = std::max(maxY, itm.y);
        }
        const bool stemsUp = stemSum >= 0;

        const double leftX = (grp.size() > 1) ? (x1 - 4.0) : (x1 - 8.0);
        const double rightX = (grp.size() > 1) ? (x2 + 4.0) : (x2 + 8.0);

        p.setPen(QPen(theme_.textDim, 1.0));
        if (stemsUp) {
          const double bracketY = minY - 3.8 * space;
          p.drawLine(QPointF(leftX, bracketY + 3.0), QPointF(leftX, bracketY));
          p.drawLine(QPointF(leftX, bracketY), QPointF(midX - 7.0, bracketY));
          p.drawLine(QPointF(midX + 7.0, bracketY), QPointF(rightX, bracketY));
          p.drawLine(QPointF(rightX, bracketY), QPointF(rightX, bracketY + 3.0));
          p.setPen(theme_.textPrimary);
          p.drawText(QRectF(midX - 7.0, bracketY - 6.0, 14.0, 12.0), Qt::AlignCenter, QStringLiteral("3"));
        } else {
          const double bracketY = maxY + 3.8 * space;
          p.drawLine(QPointF(leftX, bracketY - 3.0), QPointF(leftX, bracketY));
          p.drawLine(QPointF(leftX, bracketY), QPointF(midX - 7.0, bracketY));
          p.drawLine(QPointF(midX + 7.0, bracketY), QPointF(rightX, bracketY));
          p.drawLine(QPointF(rightX, bracketY), QPointF(rightX, bracketY - 3.0));
          p.setPen(theme_.textPrimary);
          p.drawText(QRectF(midX - 7.0, bracketY - 6.0, 14.0, 12.0), Qt::AlignCenter, QStringLiteral("3"));
        }
      }
    }
  }

  void drawAnnotations(QPainter& p, const ScoreStaff& staff) {
    const double space = layout_.pixelsPerSpace;
    const double bottom = staff.topY + 4.0 * space;
    int aboveRow = 0;
    int belowRow = 0;
    int stripRow = 0;
    for (const ScoreAnnotation& a : staff.annotations) {
      if (a.placement == ScoreAnnotationPlacement::SystemState ||
          a.placement == ScoreAnnotationPlacement::LegendOnly) {
        continue;
      }
      double x = layout_.xForTick(a.tick);
      if (x < staff.left || x > staff.right) continue;
      const QString text = annotationWord(a);
      const QString value = annotationValue(a);
      const bool measured = a.law == akseq::edit::NodeLaw::Measured;
      const QColor colour = !measured ? theme_.caution : theme_.textDim;
      if (a.placement == ScoreAnnotationPlacement::AboveStaff) {
        p.setPen(colour);
        p.setFont(theme_.uiFont(-1));
        const double y = staff.topY - 6.0 - aboveRow * 12.0;
        p.drawText(QPointF(x, y), text);
        if (a.endTick > a.tick) {
          const double endX = layout_.xForTick(a.endTick);
          if (endX > x) {
            QPainterPath wave;
            wave.moveTo(x, y - 3.0);
            for (double wx = x; wx <= endX; wx += 4.0) {
              wave.lineTo(wx, y - 3.0 + std::sin((wx - x) * 0.9) * 1.4);
            }
            p.setBrush(Qt::NoBrush);
            p.drawPath(wave);
          }
        }
        ++aboveRow;
        if (aboveRow > 2) aboveRow = 0;
      } else if (a.placement == ScoreAnnotationPlacement::BelowStaff) {
        if (a.glyph == ScoreSymbol::DynamicP || a.glyph == ScoreSymbol::DynamicMp ||
            a.glyph == ScoreSymbol::DynamicMf || a.glyph == ScoreSymbol::DynamicF) {
          QFont dynamic = theme_.uiFont(3, true);
          dynamic.setItalic(true);
          p.setFont(dynamic);
          p.setPen(theme_.textPrimary);
          const QString letter = a.glyph == ScoreSymbol::DynamicP    ? QStringLiteral("p")
                                 : a.glyph == ScoreSymbol::DynamicMp ? QStringLiteral("mp")
                                 : a.glyph == ScoreSymbol::DynamicMf ? QStringLiteral("mf")
                                                                      : QStringLiteral("f");
          p.drawText(QPointF(x, bottom + 24.0), letter);
        } else if (a.glyph == ScoreSymbol::HairpinCrescendo || a.glyph == ScoreSymbol::HairpinDiminuendo) {
          const int sysIndex = layout_.systemAtY(staff.topY);
          double maxRight = staff.right;
          if (sysIndex >= 0 && static_cast<std::size_t>(sysIndex) < layout_.systems.size()) {
            const ScoreSystem& sys = layout_.systems[static_cast<std::size_t>(sysIndex)];
            const int lastBar = std::min(sys.firstMeasure + sys.measureCount - 1,
                                         static_cast<int>(layout_.measures.size()) - 1);
            if (lastBar >= sys.firstMeasure && lastBar >= 0) {
              const ScoreMeasure& m = layout_.measures[static_cast<std::size_t>(lastBar)];
              maxRight = m.x + m.width - 2.0;
            }
          }
          double endX = x + 30.0;
          if (a.endTick > a.tick) {
            const int startSys = layout_.systemIndexForTick(a.tick);
            const int endSys = layout_.systemIndexForTick(a.endTick - 1);
            endX = (startSys == endSys) ? layout_.xForTick(a.endTick) : maxRight;
          }
          const double far = std::clamp(std::max(endX, x + 14.0), x + 8.0, maxRight);
          const bool crescendo = a.glyph == ScoreSymbol::HairpinCrescendo;
          // Crescendo (`<`): vertex at `(x, y)` opening to `(far, y +/- 6)`.
          // Diminuendo / fade-out (`>`): open at `(x, y +/- 6)` converging to vertex at `(far, y)`.
          QPainterPath hairpin;
          if (crescendo) {
            hairpin.moveTo(x, bottom + 21.0);
            hairpin.lineTo(far, bottom + 21.0 - 6.0);
            hairpin.moveTo(x, bottom + 21.0);
            hairpin.lineTo(far, bottom + 21.0 + 6.0);
          } else {
            hairpin.moveTo(x, bottom + 21.0 - 6.0);
            hairpin.lineTo(far, bottom + 21.0);
            hairpin.moveTo(x, bottom + 21.0 + 6.0);
            hairpin.lineTo(far, bottom + 21.0);
          }
          p.setBrush(Qt::NoBrush);
          p.setPen(QPen(theme_.textPrimary, 1.0));
          p.drawPath(hairpin);
        } else {
          p.setPen(colour);
          p.setFont(theme_.uiFont(-1));
          p.drawText(QPointF(x, bottom + 22.0 + belowRow * 12.0), text);
          ++belowRow;
        }
        if (belowRow > 1) belowRow = 0;
      } else if (a.placement == ScoreAnnotationPlacement::EffectStrip) {
        const QString chip = value.isEmpty() ? text : text + " " + value;
        QFont chipFont = theme_.uiFont(-2);
        p.setFont(chipFont);
        const QFontMetricsF metrics(chipFont);
        const double width = metrics.horizontalAdvance(chip) + 8.0;
        const double stripTop = bottom + 26.0;
        const double chipY = stripTop + stripRow * 13.0;
        QRectF box(x, chipY, width, 12.0);
        p.setPen(Qt::NoPen);
        p.setBrush(theme_.effectColour(a.laneKind, Theme::EffectSegmentType::FadeOut));
        p.drawRoundedRect(box, 4.0, 4.0);
        p.setPen(theme_.textPrimary);
        p.drawText(box.adjusted(4.0, 0.0, -2.0, 0.0), Qt::AlignLeft | Qt::AlignVCenter, chip);
        if (recordChipHits_) chipHits_.emplace_back(box, a);
        ++stripRow;
        if (stripRow > 1) stripRow = 0;
      } else if (a.placement == ScoreAnnotationPlacement::OnNote) {
        p.setPen(colour);
        p.setFont(theme_.uiFont(-1));
        p.drawText(QPointF(x, staff.topY - 6.0), text);
      }
    }
    // DO NOT LEAK THE LAST CHIP'S BRUSH into whatever draws next (the page rectangle, a rest, another staff):
    // drawRect/drawEllipse/drawPath all fill with the current brush, which is how a green effect chip turned
    // page 2's sheet green in the print-preview capture.
    p.setBrush(Qt::NoBrush);
  }

  void drawLoops(QPainter& p, const ScoreSystem& system) {
    const int firstBar = system.firstMeasure;
    const int lastBar = system.firstMeasure + system.measureCount - 1;
    for (const auto& loop : layout_.loops) {
      // A LOOP BELONGS TO A TRACK. On a page that shows one part (the user's new chooser), drawing every
      // track's repeat bars would put another channel's repeats on this part's staff.
      bool visibleTrack = false;
      for (const ScoreStaff& staff : system.staves) {
        if (loop.track < 64 && (staff.trackMask & (std::uint64_t{1} << loop.track)) != 0) {
          visibleTrack = true;
          break;
        }
      }
      if (!visibleTrack) continue;
      const int ticksPerBar = layout_.measures.empty() ? 1 : layout_.measures.front().ticks;
      const int startBar = loop.startTick / std::max(ticksPerBar, 1);
      const int endBar = loop.endTick / std::max(ticksPerBar, 1);
      if (startBar > lastBar || endBar < firstBar) continue;
      const double startX = layout_.xForTick(loop.startTick);
      const double endX = layout_.xForTick(loop.endTick);
      if (startX < 0.0 || endX < 0.0) continue;
      const auto& staff = system.staves.front();
      const double top = staff.topY;
      const double bottom = staff.topY + 4.0 * layout_.pixelsPerSpace;
      p.setPen(QPen(theme_.textPrimary, 2.0));
      p.drawLine(QPointF(startX, top), QPointF(startX, bottom));
      p.setBrush(theme_.textPrimary);
      p.drawEllipse(QPointF(startX + 5.0, staff.topY + 1.5 * layout_.pixelsPerSpace), 1.3, 1.3);
      p.drawEllipse(QPointF(startX + 5.0, staff.topY + 2.5 * layout_.pixelsPerSpace), 1.3, 1.3);
      // `:|` at the loop end, so a repeat reads as the pair it is.
      p.setPen(QPen(theme_.textPrimary, 2.0));
      p.drawLine(QPointF(endX, top), QPointF(endX, bottom));
      p.setPen(Qt::NoPen);
      p.drawEllipse(QPointF(endX - 5.0, staff.topY + 1.5 * layout_.pixelsPerSpace), 1.3, 1.3);
      p.drawEllipse(QPointF(endX - 5.0, staff.topY + 2.5 * layout_.pixelsPerSpace), 1.3, 1.3);
      p.setPen(QPen(theme_.textDim, 1.0));
      p.setFont(theme_.uiFont(-1));
      const QString count = loop.uncounted ? qword("score.loop.forever")
                                            : QStringLiteral("x%1").arg(loop.count);
      p.drawText(QPointF(std::max(startX, staff.left), top - 8.0), count);
      (void)endBar;
    }
  }

  void drawLegend(QPainter& p) {
    // The legend names every custom glyph the page uses, because a baroque-looking mark that the legend cannot
    // name is a mark the reader has to guess at.
    std::vector<std::string> names;
    for (const ScoreSystem& system : layout_.systems) {
      for (const ScoreStaff& staff : system.staves) {
        for (const ScoreAnnotation& a : staff.annotations) {
          if (a.placement != ScoreAnnotationPlacement::EffectStrip &&
              a.placement != ScoreAnnotationPlacement::AboveStaff) {
            continue;
          }
          const std::string name = word(a.nameKey);
          if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
          }
        }
      }
    }
    if (names.empty()) return;
    p.setPen(theme_.textFaint);
    p.setFont(theme_.uiFont(-1));
    QString line = qword("score.legend") + " ";
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (i > 0) line += QStringLiteral(" · ");
      line += QString::fromStdString(names[i]);
    }
    // THE FOOT OF THE LAST SHEET when the canvas is paginated (the canvas now ends below that sheet's
    // foot); the foot of the one continuous page otherwise. The foot margins are core's.
    const double legendY = (!layout_.pageTops.empty() && layout_.pageHeight > 0.0)
                               ? layout_.pageTops.back() + layout_.pageHeight - 40.0
                               : layout_.height - 26.0;
    p.drawText(QRectF(24.0, legendY, layout_.width - 48.0, 18.0),
               Qt::AlignLeft | Qt::AlignVCenter, line);
  }

  void drawPlayhead(QPainter& p) {
    const double x = layout_.xForTick(playheadModelTick_);
    if (x < 0.0) return;
    double top = 0.0;
    double bottom = layout_.height;
    double pageTop = 0.0;
    const bool paginated = !layout_.pageTops.empty() && layout_.pageHeight > 0.0;
    if (!layout_.systems.empty()) {
      top = layout_.systems.front().topY - 8.0;
      bottom = layout_.systems.back().bottomY;
      // THE SYSTEM BOUNDARY IS CORE'S. A previous version recomputed it here with `first + count`, which put
      // the next system's first bar inside this one; the highlight then appeared on the previous line's first
      // measure as playback crossed a line break.
      const int systemIndex = layout_.systemIndexForTick(playheadModelTick_);
      if (systemIndex >= 0 && static_cast<std::size_t>(systemIndex) < layout_.systems.size()) {
        const ScoreSystem& system = layout_.systems[static_cast<std::size_t>(systemIndex)];
        top = system.topY - 8.0;
        bottom = system.bottomY;
        if (!system.staves.empty()) {
          top = system.staves.front().topY - 6.0;
          bottom = system.staves.back().topY + 4.0 * layout_.pixelsPerSpace + 6.0;
        }
        if (paginated && system.page >= 0 &&
            static_cast<std::size_t>(system.page) < layout_.pageTops.size()) {
          pageTop = layout_.pageTops[static_cast<std::size_t>(system.page)];
        }
      }
    }
    // APPLY THE SHEET'S CONTENT SCALE (`contentScale_`) ABOUT `(layout_.width / 2.0, pageTop)`, matching
    // `paintOneSheet`: without this transform, whenever a tall multi-staff system is scaled down to fit its US
    // Letter sheet (`contentScale_ < 1.0`), the playhead drew in unscaled 1.0 coordinates — walking right past
    // the end of the staff and hanging below the bottom staff.
    const double centreX = layout_.width / 2.0;
    p.save();
    p.translate(centreX, pageTop);
    p.scale(contentScale_, contentScale_);
    p.translate(-centreX, -pageTop);
    p.setPen(QPen(theme_.playhead, 1.6));
    // THE BAR UNDER THE PLAYHEAD, tinted so the eye can find the line in a full-score system where one bar is
    // only a few pixels wide. The playhead is a position, not a selection: the tint is faint and the line stays
    // the strongest mark.
    if (const auto* measure = layout_.measureForTick(playheadModelTick_)) {
      QColor tint = theme_.accent;
      tint.setAlpha(30);
      p.fillRect(QRectF(measure->x, top, measure->width, bottom - top), tint);
    }
    p.drawLine(QPointF(x, top), QPointF(x, bottom));
    p.setBrush(theme_.playhead);
    p.setPen(Qt::NoPen);
    QPainterPath head;
    head.moveTo(x - 4.0, top);
    head.lineTo(x + 4.0, top);
    head.lineTo(x, top + 6.0);
    head.closeSubpath();
    p.drawPath(head);
    p.restore();
  }

  Theme theme_;
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  const akseq::play::ExpandedTimeline* timeline_ = nullptr;
  QString title_;
  ScoreOptions options_;
  ScoreLayout layout_;
  std::vector<std::string> programNames_;
  int partFilter_ = -1;
  // THE STAFF SIZE THE USER ASKED FOR. `options_.pixelsPerSpace` is the size actually built: the sheet fit
  // (fitLayoutToSheets) can reduce the request, and the two must not be confused or a zoom in would undo the
  // fit silently on the next layout pass.
  double zoomRequest_ = 7.0;
  bool autoKey_ = false;
  bool showInstrumentChanges_ = false;
  int rhythmResolution_ = 4;
  int followedSystem_ = -1;
  std::int32_t playheadMusicTick_ = 0;
  std::int32_t playheadModelTick_ = 0;
  // The part of the score page the viewport is showing, in page coordinates (set by paintEvent).
  QRectF visiblePageRect_{};
  bool recordChipHits_ = true;
  std::vector<std::pair<int, int>> musicToModel_;
  std::vector<std::pair<int, int>> modelToMusic_;
  std::function<void(int, int)> onAudition_;
  std::function<void(std::int32_t)> onSeek_;
  std::function<void(const ScoreAnnotation&)> onInspector_;
  // The effect-strip chips drawn last paint, with the annotation each one stands for: the hit test and the
  // picture are therefore one list, not two that could disagree about where a chip is.
  std::vector<std::pair<QRectF, ScoreAnnotation>> chipHits_;
  int hitTrack_ = -1;
  int hitKey_ = -1;
  CakewalkZoomWidget* zoomWidget_ = nullptr;
};

// ---------------------------------------------------------------------------------------------
// The tab
// ---------------------------------------------------------------------------------------------
ScoreView::ScoreView(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);

  auto* bar = new QWidget(this);
  bar->setObjectName(QStringLiteral("scoreBar"));
  auto* row = new QHBoxLayout(bar);
  row->setContentsMargins(metrics::kPad, 4, metrics::kPad, 4);
  row->setSpacing(metrics::kPadSmall);

  groupLabel_ = new QLabel(bar);
  groupLabel_->setObjectName(QStringLiteral("scoreGroupLabel"));
  group_ = new QComboBox(bar);
  group_->setObjectName(QStringLiteral("scoreGroup"));
  group_->addItem(QString(), 0);
  group_->addItem(QString(), 1);
  group_->addItem(QString(), 2);
  // THE PART CHOOSER: "All", or one channel/instrument from the current grouping. The user's request: choosing
  // Channel or Instrument should let them pick one, not force the whole score.
  partLabel_ = new QLabel(bar);
  partLabel_->setObjectName(QStringLiteral("scorePartLabel"));
  part_ = new QComboBox(bar);
  part_->setObjectName(QStringLiteral("scorePart"));
  part_->setMinimumContentsLength(16);
  clefLabel_ = new QLabel(bar);
  clef_ = new QComboBox(bar);
  clef_->setObjectName(QStringLiteral("scoreClef"));
  clef_->addItem(QString(), 0);
  clef_->addItem(QString(), 1);
  clef_->addItem(QString(), 2);
  clef_->addItem(QString(), 3);
  keyLabel_ = new QLabel(bar);
  key_ = new QComboBox(bar);
  key_->setObjectName(QStringLiteral("scoreKey"));
  key_->addItem(QString(), 0);
  key_->addItem(QString(), 1);
  densityLabel_ = new QLabel(bar);
  densityLabel_->setObjectName(QStringLiteral("scoreDensityLabel"));
  density_ = new QComboBox(bar);
  density_->setObjectName(QStringLiteral("scoreDensity"));
  density_->addItem(QString(), 5.0);   // Compact (shows more notes/measures)
  density_->addItem(QString(), 7.0);   // Normal (balanced)
  density_->addItem(QString(), 9.5);   // Spacious
  density_->setCurrentIndex(1);
  // THE RESOLUTION CONTROL (Cakewalk-style rhythm division / speed multiplier):
  // For songs (e.g. ActRaiser N-SPC) sequenced with slow tempo and double note values, 1/8 halves the durations
  // so the notes fit cleanly inside standard bars.
  resolutionLabel_ = new QLabel(bar);
  resolutionLabel_->setObjectName(QStringLiteral("scoreResolutionLabel"));
  resolution_ = new QComboBox(bar);
  resolution_->setObjectName(QStringLiteral("scoreResolution"));
  resolution_->addItem(QString(), 1);   // 1/1 (0.25x speed, 4x duration)
  resolution_->addItem(QString(), 2);   // 1/2 (0.5x speed, 2x duration)
  resolution_->addItem(QString(), 4);   // 1/4 default (1x)
  resolution_->addItem(QString(), 8);   // 1/8 (2x speed, 1/2 duration)
  resolution_->addItem(QString(), 16);  // 1/16 (4x speed, 1/4 duration)
  resolution_->addItem(QString(), 32);  // 1/32 (8x speed, 1/8 duration)
  resolution_->setCurrentIndex(2);      // Default: 1/4

  // TOGGLE BUTTONS styled identically to TrackerView (highlighted with accent when on, unhighlighted when off):
  const auto applyToggleButtonStyle = [](QToolButton* btn, const Theme& theme) {
    btn->setCheckable(true);
    btn->setFont(theme.uiFont(-2, true));
    btn->setStyleSheet(QStringLiteral(
        "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 2px 8px; font-weight: bold; }"
        "QToolButton:checked { background: %4; color: %5; border: 1px solid %4; }")
        .arg(theme.controlBg.name(), theme.textPrimary.name(), theme.border.name(), theme.accent.name(),
             theme.textOnAccent.name()));
  };
  // A NON-TOGGLE button in the same clothes, for the print button: it is an action, not a switch, so it has
  // no checked state and the hover fill is what says it is live.
  const auto applyPlainButtonStyle = [](QToolButton* btn, const Theme& theme) {
    btn->setFont(theme.uiFont(-2, true));
    btn->setStyleSheet(QStringLiteral(
        "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 2px 8px; font-weight: bold; }"
        "QToolButton:hover { background: %4; }")
        .arg(theme.controlBg.name(), theme.textPrimary.name(), theme.border.name(),
             theme.controlBgHover.name()));
  };

  effectsBtn_ = new QToolButton(bar);
  effectsBtn_->setObjectName(QStringLiteral("scoreEffects"));
  applyToggleButtonStyle(effectsBtn_, theme_);
  effectsBtn_->setChecked(true);

  instChangesBtn_ = new QToolButton(bar);
  instChangesBtn_->setObjectName(QStringLiteral("scoreInstChanges"));
  applyToggleButtonStyle(instChangesBtn_, theme_);
  instChangesBtn_->setChecked(false);  // Off by default to keep the staff unmuddied

  row->addWidget(groupLabel_);
  row->addWidget(group_);
  row->addSpacing(metrics::kPadSmall);
  row->addWidget(partLabel_);
  row->addWidget(part_);
  row->addSpacing(metrics::kPad);
  row->addWidget(clefLabel_);
  row->addWidget(clef_);
  row->addSpacing(metrics::kPadSmall);
  row->addWidget(keyLabel_);
  row->addWidget(key_);
  row->addSpacing(metrics::kPadSmall);
  row->addWidget(densityLabel_);
  row->addWidget(density_);
  row->addSpacing(metrics::kPadSmall);
  row->addWidget(resolutionLabel_);
  row->addWidget(resolution_);
  row->addSpacing(metrics::kPad);
  row->addWidget(effectsBtn_);
  row->addSpacing(metrics::kPadSmall);
  row->addWidget(instChangesBtn_);
  // THE PRINT BUTTON AT THE FAR RIGHT (the user, 2026-10-28: "add a print button at the far right for the
  // score view please"). The stretch before it pushes every control to the left and leaves the button on the
  // right edge of the bar.
  row->addStretch(1);
  printBtn_ = new QToolButton(bar);
  printBtn_->setObjectName(QStringLiteral("scorePrint"));
  applyPlainButtonStyle(printBtn_, theme_);
  connect(printBtn_, &QToolButton::clicked, this, [this]() { printPage(); });
  row->addWidget(printBtn_);
  column->addWidget(bar);

  canvas_ = new ScoreCanvas(theme_, this);
  column->addWidget(canvas_, 1);

  canvas_->setAuditionHandler([this](int track, int key) { emit noteAuditionRequested(track, key); });
  canvas_->setSeekHandler([this](std::int32_t tick) { emit seekRequested(tick); });
  canvas_->setInspectorHandler([this](const ScoreAnnotation& annotation) {
    ScoreEffectInspector dialog(theme_, annotation, this);
    const int track = annotation.track;
    dialog.onOpenRack = [this, track]() { emit effectRackRequested(track); };
    dialog.exec();
  });
  connect(group_, &QComboBox::currentIndexChanged, this, [this](int index) {
    canvas_->setGrouping(index == 1   ? ScoreGrouping::Instrument
                         : index == 2 ? ScoreGrouping::Part
                                      : ScoreGrouping::Channel);
    // A grouping change makes the old choice meaningless: reset to All, then offer the new list.
    part_->blockSignals(true);
    part_->setCurrentIndex(0);
    part_->blockSignals(false);
    canvas_->setPartFilter(-1);
    refreshPartChooser();
  });
  connect(part_, &QComboBox::currentIndexChanged, this, [this](int) {
    canvas_->setPartFilter(chosenPartFilter());
  });
  connect(clef_, &QComboBox::currentIndexChanged, this, [this](int index) {
    canvas_->setClefPolicy(index == 1   ? ScoreClefPolicy::Treble
                           : index == 2 ? ScoreClefPolicy::Bass
                           : index == 3 ? ScoreClefPolicy::Grand
                                        : ScoreClefPolicy::Auto);
  });
  connect(key_, &QComboBox::currentIndexChanged, this, [this](int index) {
    canvas_->setAutoKey(index == 1);
  });
  connect(density_, &QComboBox::currentIndexChanged, this, [this](int) {
    canvas_->setZoom(density_->currentData().toDouble());
  });
  connect(resolution_, &QComboBox::currentIndexChanged, this, [this](int) {
    canvas_->setRhythmResolution(resolution_->currentData().toInt());
  });
  connect(effectsBtn_, &QToolButton::toggled, this, [this](bool on) { canvas_->setShowEffects(on); });
  connect(instChangesBtn_, &QToolButton::toggled, this,
          [this](bool on) { canvas_->setShowInstrumentChanges(on); });
  retranslate();
}

ScoreView::~ScoreView() = default;

void ScoreView::setSequence(const akseq::codec::akao::Sequence* sequence, const QString& title) {
  canvas_->setSequence(sequence, title);
  // A PART CHOICE DOES NOT SURVIVE A SONG CHANGE: the index refers to the previous song's part list, and keeping
  // it would silently filter the new page to an unrelated part.
  part_->blockSignals(true);
  part_->setCurrentIndex(0);
  part_->blockSignals(false);
  canvas_->setPartFilter(-1);
  refreshPartChooser();
}

void ScoreView::setProgramNames(std::vector<std::string> names) {
  canvas_->setProgramNames(std::move(names));
  refreshPartChooser();
}

void ScoreView::setTimeline(const akseq::play::ExpandedTimeline* timeline) {
  canvas_->setTimeline(timeline);
}

void ScoreView::setPlayheadTick(std::int32_t musicTick) { canvas_->setPlayheadTick(musicTick); }

void ScoreView::setGroupingForCheck(int grouping) {
  group_->setCurrentIndex(std::clamp(grouping, 0, 2));
}

void ScoreView::setPartForCheck(int partIndex) {
  const int item = part_->findData(partIndex);
  if (item >= 0) part_->setCurrentIndex(item);
}

void ScoreView::setKeyForCheck(int keyMode) {
  key_->setCurrentIndex(std::clamp(keyMode, 0, 1));
}

void ScoreView::setDensityForCheck(int density) {
  if (density_ != nullptr) density_->setCurrentIndex(std::clamp(density, 0, 2));
}

void ScoreView::setResolutionForCheck(int resolution) {
  if (resolution_ != nullptr) {
    const int idx = resolution_->findData(resolution);
    if (idx >= 0) resolution_->setCurrentIndex(idx);
  }
}

void ScoreView::setTheme(const Theme& theme) {
  theme_ = theme;
  const auto applyToggleButtonStyle = [](QToolButton* btn, const Theme& th) {
    if (btn == nullptr) return;
    btn->setFont(th.uiFont(-2, true));
    btn->setStyleSheet(QStringLiteral(
        "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 2px 8px; font-weight: bold; }"
        "QToolButton:checked { background: %4; color: %5; border: 1px solid %4; }")
        .arg(th.controlBg.name(), th.textPrimary.name(), th.border.name(), th.accent.name(),
             th.textOnAccent.name()));
  };
  applyToggleButtonStyle(effectsBtn_, theme_);
  applyToggleButtonStyle(instChangesBtn_, theme_);
  canvas_->setTheme(theme);
}

void ScoreView::retranslate() {
  groupLabel_->setText(qword("score.group"));
  group_->setItemText(0, qword("score.group.channel"));
  group_->setItemText(1, qword("score.group.instrument"));
  group_->setItemText(2, qword("score.group.part"));
  partLabel_->setText(qword("score.show"));
  part_->setToolTip(qword("score.show.hint"));
  refreshPartChooser();
  clefLabel_->setText(qword("score.clef"));
  clef_->setItemText(0, qword("score.clef.auto"));
  clef_->setItemText(1, qword("score.clef.treble"));
  clef_->setItemText(2, qword("score.clef.bass"));
  clef_->setItemText(3, qword("score.clef.grand"));
  keyLabel_->setText(qword("score.key"));
  key_->setItemText(0, qword("score.key.none"));
  key_->setItemText(1, qword("score.key.auto"));
  densityLabel_->setText(qword("score.density"));
  density_->setItemText(0, qword("score.density.compact"));
  density_->setItemText(1, qword("score.density.normal"));
  density_->setItemText(2, qword("score.density.spacious"));
  resolutionLabel_->setText(qword("score.resolution"));
  resolution_->setItemText(0, qword("score.resolution.1_1"));
  resolution_->setItemText(1, qword("score.resolution.1_2"));
  resolution_->setItemText(2, qword("score.resolution.1_4"));
  resolution_->setItemText(3, qword("score.resolution.1_8"));
  resolution_->setItemText(4, qword("score.resolution.1_16"));
  resolution_->setItemText(5, qword("score.resolution.1_32"));
  effectsBtn_->setText(qword("score.effects"));
  effectsBtn_->setToolTip(qword("score.effects.hint"));
  instChangesBtn_->setText(qword("score.inst_changes"));
  instChangesBtn_->setToolTip(qword("score.inst_changes.hint"));
  printBtn_->setText(qword("score.print"));
  printBtn_->setToolTip(qword("score.print.hint"));
}

void ScoreView::setEffectsForCheck(bool on) {
  if (effectsBtn_ != nullptr) effectsBtn_->setChecked(on);
}

void ScoreView::setInstChangesForCheck(bool on) {
  if (instChangesBtn_ != nullptr) instChangesBtn_->setChecked(on);
}

// PRINT THE SCORE (the user, 2026-10-28; follow-up: "add a print button at the far right for the score view
// please", then "I guess because we're using Qt and QtPaint we have to bake to PDF before we print").
//
// THE BUTTON BAKES THE SCORE TO A PDF AND OPENS IT IN THE SYSTEM'S PDF VIEWER. That is the owner's own
// conclusion, and it is the only route to a real print preview from a Qt paint-based app:
//
//   * Windows 11's unified print dialog can only draw its built-in preview when the application supplies pages
//     through the Windows App SDK / WinRT printing stack (Paginate + GetPreviewPage). Qt's QPrintDialog is the
//     Win32 common dialog; the unified dialog sends it the message "This app doesn't support print preview",
//     and that happens to every Qt/Win32 application (MuseScore and Inkscape report the same; Microsoft's
//     answer is that the app has to supply the preview). There is no setting this code can flip.
//   * A PDF handed to the system opens in the user's PDF viewer (Edge, Acrobat, ...), which has a real page
//     preview and prints through the Windows 11 dialog itself.
//
// The PDF is produced by the same `printSheets` path `--score-print-pdf` verifies: every page exactly US
// Letter (612 x 792 pt), each sheet one page, the content fitted inside the paper. A machine with no PDF
// handler still falls back to the native Qt dialog, whose paper is the same.
void ScoreView::printPage() {
#ifdef AKSEQ_HAS_PRINT_SUPPORT
  if (canvas_ == nullptr) return;
  QString base = canvas_->pageTitle().isEmpty() ? QStringLiteral("8Cetra score") : canvas_->pageTitle();
  for (QChar& c : base) {
    if (c == QLatin1Char('/') || c == QLatin1Char('\\') || c == QLatin1Char(':') || c == QLatin1Char('*') ||
        c == QLatin1Char('?') || c == QLatin1Char('"') || c == QLatin1Char('<') || c == QLatin1Char('>') ||
        c == QLatin1Char('|')) {
      c = QLatin1Char('_');
    }
  }
  const QString path = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                           .filePath(base + QStringLiteral(" - score.pdf"));
  const std::string rendered = canvas_->printPdfForCheck(path);
  if (rendered.find("FAILED") == std::string::npos) {
    if (QDesktopServices::openUrl(QUrl::fromLocalFile(path))) return;
  }
  // No PDF viewer answered: the native dialog still prints correct US Letter pages (its preview pane is the
  // platform limitation above, not this code).
  QPrinter printer(QPrinter::HighResolution);
  canvas_->configurePaper(printer);
  QPrintDialog dialog(&printer, this);
  dialog.setWindowTitle(qword("score.print"));
  if (dialog.exec() != QDialog::Accepted) return;
  canvas_->printSheets(printer);
#else
  QMessageBox::information(this, qword("score.print"), qword("score.print.unavailable"));
#endif
}

// The headless half of printing: render the same sheets to a PDF without opening anything. Used by
// `--score-print-pdf`; the PDF's page count and page size are then numbers a check can compare with the
// report's `sheets` and `paperMm`.
std::string ScoreView::printPdfForCheck(const QString& path) {
#ifdef AKSEQ_HAS_PRINT_SUPPORT
  if (canvas_ == nullptr) return "score PDF: no canvas";
  return canvas_->printPdfForCheck(path);
#else
  Q_UNUSED(path);
  return "score PDF: no print support in this build";
#endif
}
int ScoreView::chosenPartFilter() const {
  if (part_ == nullptr || part_->currentIndex() < 0) return -1;
  return part_->currentData().toInt();
}

void ScoreView::refreshPartChooser() {
  if (part_ == nullptr || canvas_ == nullptr) return;
  const int chosen = chosenPartFilter();
  const QSignalBlocker blocker(part_);
  part_->clear();
  part_->addItem(qword("score.show.all"), -1);
  const auto& parts = canvas_->parts();
  // Two programs can share one articulation name; when they do, the program number is what tells them apart.
  std::map<std::string, int> labelCounts;
  for (const auto& part : parts) ++labelCounts[part.label];
  for (std::size_t i = 0; i < parts.size(); ++i) {
    QString text = QString::fromStdString(parts[i].label);
    if (!parts[i].instrument.empty() && parts[i].instrument != parts[i].label) {
      text += QStringLiteral(" — ") + QString::fromStdString(parts[i].instrument);
    }
    if (labelCounts[parts[i].label] > 1 && parts[i].program >= 0) {
      text += QStringLiteral(" (%1)").arg(parts[i].program);
    }
    part_->addItem(text, static_cast<int>(i));
  }
  const int index = part_->findData(chosen);
  part_->setCurrentIndex(index >= 0 ? index : 0);
  // The list may have shrunk under the stored choice (a grouping change), and the combo is now the truth.
  const int nowChosen = index >= 0 ? chosen : -1;
  if (nowChosen != canvas_->partFilter()) canvas_->setPartFilter(nowChosen);
}

std::string ScoreView::report() const { return canvas_->report(); }

QWidget* ScoreView::makeInspectorForCheck(QWidget* parent) const {
  const std::optional<ScoreAnnotation> annotation = canvas_->firstEffectAnnotation();
  if (!annotation.has_value()) return nullptr;
  return new ScoreEffectInspector(theme_, *annotation, parent);
}

}  // namespace akseq::ui
