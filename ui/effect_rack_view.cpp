#include "effect_rack_view.h"
#include "cakewalk_zoom_widget.h"

#include "akseq/edit/effect_nodes.h"
#include "akseq/edit/level_nodes.h"
#include "akseq/edit/node_shape.h"
#include "akseq/play/lfo_forms.h"
#include "akseq/play/player.h"  // lfoRateHzForCode: the Player's own LFO rate law, so the scope zooms with the timeline
#include "akseq/edit/modulation.h"
#include "akseq/edit/song_edit.h"  // bpmForPeriod — the tempo band reads the same conversion the player does
#include "akseq/loc/loc.h"
#include "akseq/view/song_layout.h"  // the bar grid the track list draws

#include <QElapsedTimer>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QStringList>
#include <QStyleOptionTab>
#include <QHBoxLayout>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace akseq::ui {

using akseq::edit::EffectKind;
using akseq::edit::EffectLane;
using akseq::edit::EffectPoint;
using akseq::edit::EffectRackEntry;

namespace {

// One lane's height on the Main page, and the gap between lanes. The Win32 shell used the same shape and
// its comment records why the gap matters: lanes are not a fixed grid, and a lane drawn over the one above
// it hides an effect entirely.
constexpr int kLaneHeight = 46;
constexpr int kLaneGap = 6;
// The per-effect page's band: one effect with a whole page to itself, so it can afford to be readable.
constexpr int kBigLaneHeight = 120;
// The value strip above a per-effect band.
constexpr int kHeaderHeight = 34;
// The values are 0..127 for the AKAO effects; the velocity extension is 1..127 and the reverb is 16-bit.
// A single scale keeps lanes comparable, and where a lane exceeds it the plot is clamped rather than
// rescaled per lane — a lane that quietly changes scale is a lane that lies.
constexpr double kValueMax = 127.0;
constexpr int kPlotPad = 6;
// THE TEMPO MAP, on the Main page. The user: "because it's also a timeline, maybe we can devote some
// vertical room for the tempo map." A band pinned to the BOTTOM of the page — always visible however
// many lanes the track has — carrying the song's own 0xE8 Tempo events as a step plot, which is what a
// tempo map is: the speed holds, then it changes.
constexpr int kTempoHeight = 30;

}  // namespace

// -------------------------------------------------------------------------------------------------
// LaneCanvas — one page's painting surface.
//
// It draws either every lane the track touches (Main) or one effect on a taller band (a per-effect tab),
// and both go through `paintLane`, so the two pages cannot draw the same curve differently. That is the
// whole reason there is one class rather than two: ui/effect_lanes_view.cpp draws the same curve again in
// the pane below, and three implementations of one line would be three opinions about it.
// -------------------------------------------------------------------------------------------------
class LaneCanvas : public QWidget {
 public:
  LaneCanvas(int page, QWidget* parent) : QWidget(parent), page_(page) {}

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }
  void setModel(const akseq::codec::akao::Sequence* seq, int track) {
    seq_ = seq;
    track_ = track;
    rebuild();
  }
  // The one effect this page shows. Ignored on the Main page.
  void setKind(EffectKind kind) {
    kind_ = kind;
    rebuild();
  }
  // THE TEMPO PAGE'S DRIVER RANGE (docs/92). Text only: the plot's y-scale stays the song's own tempo map so
  // the map remains readable; the RANGE is the fact the user asked to see beside it.
  void setDriverTempoRange(double minBpm, double maxBpm) {
    driverTempoMin_ = minBpm;
    driverTempoMax_ = maxBpm;
    update();
  }
  // Which hardware's vocabulary names the effect (Reverb on PS1, Echo on SNES). Text only: the lane's model
  // is the same field either way, which is exactly why the label has to be told which machine it is on.
  void setEffectNameFamily(akseq::edit::EffectNameFamily family) {
    family_ = family;
    update();
  }
  [[nodiscard]] QString effectName(EffectKind kind) const {
    return QString::fromLatin1(akseq::edit::effectKindName(kind, family_));
  }
  // THE VOLUME PAGE'S OUTPUT TARGET, for the left pane's "what this event becomes" sentence: the running
  // driver's AKAO version selects the export outcome (docs/91 §4), and its title is the word in the sentence.
  void setLevelTarget(akseq::edit::LevelTargetFamily family, const QString& driverLabel) {
    levelTargetFamily_ = family;
    levelTargetDriver_ = driverLabel;
    update();
  }
  // THE VOLUME PAGE'S TYPED NODES AS TEXT, for the headless check. Empty for every other page. The report is a
  // widget READBACK: the counts come from the same node list the glyphs are drawn from, so a page that lost
  // its nodes cannot pass by recomputing them somewhere else.
  [[nodiscard]] QString levelNodeReport() const;
  // THE MODULATION PAGES' TYPED NODES AS TEXT (docs/93), same readback rule: the counts come from
  // `effectNodes_`, the list the glyphs are painted from.
  [[nodiscard]] QString effectNodeReport() const;
  void setVerticalZoom(double factor) {
    verticalZoom_ = factor;
    update();
  }
  void setTimeline(int originX, double pixelsPerTick, int scrollX) {
    originX_ = originX;
    pixelsPerTick_ = pixelsPerTick;
    scrollX_ = scrollX;
    update();
  }

  [[nodiscard]] int laneCount() const {
    if (page_ == 1) return tempo_.empty() ? 0 : 1;
    if (page_ == 3) return (seq_ != nullptr && !seq_->markers.empty()) ? static_cast<int>(seq_->markers.size()) : 0;
    return static_cast<int>(lanes_.size());
  }
  [[nodiscard]] QString pageValues() const {
    if (page_ == 1) {
      // THE DRIVER'S OWN RANGE FIRST: the user asked the Tempo tab to show "the minimum tempo the driver can
      // support, to the maximum tempo". The song's events follow it on the same strip.
      const QString range = QString::fromStdString(akseq::loc::tr(
          "effect.rack.tempoRange", {{"min", QString::number(driverTempoMin_, 'f', 1).toStdString()},
                                     {"max", QString::number(driverTempoMax_, 'f', 1).toStdString()}}));
      if (tempo_.empty()) {
        return range + QStringLiteral("   ") +
               QString::fromStdString(akseq::loc::tr("effect.rack.noTempo"));
      }
      QStringList parts;
      for (const auto& pt : tempo_) {
        parts << QStringLiteral("%1:%2 BPM").arg(pt.first).arg(QString::number(pt.second, 'f', 1));
        if (parts.size() >= 12) {
          parts << QStringLiteral("...");
          break;
        }
      }
      return range + QStringLiteral("   ") + parts.join(QStringLiteral("   "));
    }
    if (page_ == 3) {
      if (seq_ == nullptr || seq_->markers.empty()) return QStringLiteral("No markers");
      QStringList parts;
      for (const auto& m : seq_->markers) {
        parts << QStringLiteral("%1 (t%2)").arg(QString::fromStdString(m.name)).arg(m.tick);
      }
      return parts.join(QStringLiteral("   "));
    }
    if (lanes_.empty()) {
      return QString::fromStdString(akseq::loc::tr(
          "effect.rack.noLane",
          {{"lane", effectName(kind_).toStdString()}}));
    }
    return valuesText(lanes_.front());
  }
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }
  [[nodiscard]] bool isEmptyPage() const {
    if (page_ == 1) return tempo_.empty();
    if (page_ == 3) return seq_ == nullptr || seq_->markers.empty();
    return lanes_.empty();
  }
  // THE HEIGHT THIS PAGE'S BAND ACTUALLY PAINTS AT, for the rack's self-test: the vertical zoom control has to
  // move the VIEW, not just the stored number (the user's "it's not zooming in and out" on the Pan tab). This
  // is the same `effectBandRect()` every paint path reads, so a page that ignored the zoom cannot report one.
  // MAIN, TEMPO AND MARKERS return 0: they do not paint a per-effect band at all (Main stacks short lane
  // bands; Tempo/Markers draw their own dedicated pages).
  [[nodiscard]] int levelBandHeightForCheck() const {
    return page_ == 2 ? effectBandRect().height() : 0;
  }

 protected:
  void paintEvent(QPaintEvent* event) override;
  // THE VOLUME PAGE'S ONE GESTURE: click a typed node, and the left pane explains it. A hit test rather than
  // a drag: this view has never offered editing, and the left-pane story is the user's ask ("information on
  // the left pane explaining what kind of node it is").
  void mousePressEvent(QMouseEvent* event) override;

 private:
  void rebuild();
  [[nodiscard]] QColor laneColour(EffectKind kind) const;
  [[nodiscard]] int xForTick(std::int32_t tick) const;
  [[nodiscard]] QString valuesText(const EffectLane& lane) const;
  void paintLane(QPainter& p, const EffectLane& lane, const QRect& band);
  // THE TYPED LEVEL NODES (docs/91). `levelNodes_` is rebuilt with this page's lane and pairs with its points
  // by index; the glyph layer draws on the SAME effective curve the lane already draws, and the left pane
  // explains the selected node from the core registry.
  [[nodiscard]] QRect effectBandRect() const;
  [[nodiscard]] double ticksPerSecondAt(std::int32_t tick) const;
  [[nodiscard]] int yForLevel(int effective, const QRect& band) const;
  void paintLevelNodes(QPainter& p, const QRect& band);
  void paintLevelPane(QPainter& p);
  void paintLevelGlyph(QPainter& p, const akseq::edit::LevelNode& node, int x, int y, bool selected);
  void selectLevelNodeAt(const QPoint& pos);
  [[nodiscard]] QString nodeSummaryText() const;
  [[nodiscard]] QString selectedLevelNodeText() const;
  // ---- THE MODULATION PAGES' TYPED NODES (docs/93, Pan first) ------------------------------------
  // The same layer docs/91 built for Volume, generalised: glyphs on the SAME curve the lane draws, a left
  // pane whose sentences are catalogue keys, and the pan LFO's REGION drawn as a mini-scope from the driver's
  // own form table instead of a flat band.
  [[nodiscard]] int yForEffectNode(int value, const QRect& band) const;
  [[nodiscard]] int laneValueAt(std::int32_t tick) const;
  [[nodiscard]] int lfoDepthAt(std::int32_t tick, akseq::edit::EffectNodeSink sink) const;
  void paintLfoScopes(QPainter& p, const QRect& band);
  void paintEffectNodes(QPainter& p, const QRect& band);
  void paintEffectGlyph(QPainter& p, const akseq::edit::EffectNode& node, int x, int y, bool selected);
  void paintEffectPane(QPainter& p);
  void selectEffectNodeAt(const QPoint& pos);
  [[nodiscard]] QString nodeSummaryText2() const;
  [[nodiscard]] QString selectedEffectNodeText() const;
  // The tempo map band at the bottom of the Main page, shared by every paint path that has a song.
  void paintTempoBand(QPainter& p);
  // Dedicated full-height tempo page for the Tempo tab.
  void paintFullTempoPage(QPainter& p, const QRect& band);
  // Dedicated markers page for the Markers tab.
  void paintMarkersPage(QPainter& p);

  int page_ = 0;
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  int track_ = -1;
  EffectKind kind_ = EffectKind::Volume;
  akseq::edit::EffectNameFamily family_ = akseq::edit::EffectNameFamily::PlayStation;
  std::vector<EffectLane> lanes_;
  // THE SONG'S TEMPO MAP, tick -> BPM, sorted by tick. Collected in `rebuild` from the 0xE8 events and
  // drawn as the Main page's bottom band; unused on the per-effect pages.
  using TempoPoint = std::pair<std::int32_t, double>;
  std::vector<TempoPoint> tempo_;
  double tempoMin_ = 0.0;
  double tempoMax_ = 0.0;
  // The RUNNING driver's supported BPM span, pushed by the shell (docs/92): shown on the Tempo page's strip.
  double driverTempoMin_ = 20.0;
  double driverTempoMax_ = 304.82;
  // The bar grid's ticks, one per measure — shared by every band the page draws.
  std::vector<std::int32_t> measureTicks_;
  Theme theme_ = Theme::dark();
  int originX_ = 0;
  double pixelsPerTick_ = 1.0;
  int scrollX_ = 0;
  double lastPaintMs_ = 0.0;
  double verticalZoom_ = 1.0;
  // The typed level nodes, one per point of this page's Volume lane (empty on every other page). Rebuilt in
  // `rebuild()`, so the glyphs and the curve can never describe different point lists.
  std::vector<akseq::edit::LevelNode> levelNodes_;
  int selectedLevelNode_ = -1;
  // The modulation pages' typed nodes, one per canonical event (+ one landing/cut per ramp). Empty on the
  // Volume page and on every tab whose typed model does not exist yet.
  std::vector<akseq::edit::EffectNode> effectNodes_;
  int selectedEffectNode_ = -1;
  akseq::edit::LevelTargetFamily levelTargetFamily_ = akseq::edit::LevelTargetFamily::PlayStation;
  QString levelTargetDriver_ = QStringLiteral("ff7");
};

QColor LaneCanvas::laneColour(EffectKind kind) const {
  return theme_.effectColour(kind, Theme::EffectSegmentType::Set);
}

int LaneCanvas::xForTick(std::int32_t tick) const {
  return originX_ + static_cast<int>(std::lround(static_cast<double>(tick) * pixelsPerTick_)) -
         scrollX_;
}

void LaneCanvas::rebuild() {
  lanes_.clear();
  levelNodes_.clear();
  selectedLevelNode_ = -1;
  tempo_.clear();
  measureTicks_.clear();
  if (seq_ == nullptr) return;

  // THE TEMPO MAP AND THE BAR GRID ARE SONG FACTS, not per-track ones, so they are collected before the
  // track check: the Main page draws them whether or not a track has been chosen yet.
  const int ppqn = seq_->ppqn > 0 ? seq_->ppqn : 48;
  for (const auto& track : seq_->tracks) {
    for (const auto& e : track.events) {
      if (e.opcode != 0xE8 || e.category != akseq::codec::akao::Category::Tempo) continue;
      const auto period = static_cast<std::uint16_t>(e.raw[0] | (e.raw[1] << 8));
      if (period == 0) continue;
      tempo_.push_back({e.tick, akseq::edit::bpmForPeriod(period, ppqn)});
    }
  }
  std::sort(tempo_.begin(), tempo_.end(),
            [](const TempoPoint& a, const TempoPoint& b) { return a.first < b.first; });
  tempoMin_ = 0.0;
  tempoMax_ = 0.0;
  for (const TempoPoint& point : tempo_) {
    if (tempoMin_ == 0.0 || point.second < tempoMin_) tempoMin_ = point.second;
    tempoMax_ = std::max(tempoMax_, point.second);
  }

  {
    akseq::view::SongLayoutOptions gridOptions;
    gridOptions.rowHeight = 1;
    gridOptions.rowGap = 0;
    gridOptions.rulerHeight = 0;
    gridOptions.blockWidth = 1;
    gridOptions.blockInset = 0;
    gridOptions.labelWidth = 0;
    const akseq::view::SongLayout gridLayout = akseq::view::buildSongLayout(*seq_, gridOptions);
    measureTicks_.reserve(gridLayout.measures.size());
    for (const auto& mark : gridLayout.measures) measureTicks_.push_back(mark.tick);
  }

  if (track_ < 0 || track_ >= static_cast<int>(seq_->tracks.size())) return;

  const auto all = akseq::edit::effectLanes(*seq_, static_cast<std::uint8_t>(track_), nullptr);
  if (page_ == 1 || page_ == 3) {
    // TEMPO / MARKERS TAB: uses tempo_ / markers and measureTicks_, already populated.
    return;
  }
  if (page_ == 0) {
    // MAIN: every lane the track touches, in the model's own stable order.
    lanes_ = all;
    return;
  }
  // A per-effect page (page_ >= 2). THE LANE IS LOOKED UP RATHER THAN ASSUMED: an effect the rack says is inserted may
  // have no breakpoints at all (0xB4 arms vibrato and no 0xB5 depth ever follows), and inventing a flat
  // lane for it would be the dishonesty the model's header warns about. So the page is empty and says so.
  for (const auto& lane : all) {
    if (lane.kind == kind_) {
      lanes_.push_back(lane);
      break;
    }
  }
  if (akseq::edit::tabHasEffectNodes(kind_)) {
    // THE TYPED BREAKDOWN for this modulation tab, from core, so a glyph is always a node the model knows.
    // The default selection is the first node a user can inspect (not a derived cut), so the pane is never
    // empty; a lane of only derived points falls back to 0. The same select gesture the Volume page has.
    effectNodes_ = akseq::edit::effectNodes(*seq_, static_cast<std::uint8_t>(track_), kind_);
    setToolTip(QString::fromStdString(akseq::loc::tr("effect.page.click")));
    for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
      if (!effectNodes_[i].readOnly) {
        selectedEffectNode_ = static_cast<int>(i);
        break;
      }
    }
    if (selectedEffectNode_ < 0 && !effectNodes_.empty()) selectedEffectNode_ = 0;
  }
  if (kind_ == EffectKind::Volume) {
    // THE VOLUME PAGE'S TYPED BREAKDOWN. One node per lane point, from the same model, so the glyph layer and
    // the curve are paired by index (tests/level_nodes.cpp asserts that pairing). The default selection is the
    // first node a user can edit, so the left pane is never empty; a read-only-only lane falls back to 0.
    levelNodes_ = akseq::edit::levelNodes(*seq_, static_cast<std::uint8_t>(track_));
    // The select gesture is discoverable here, because the pane is an explanation and a user must know the
    // lane answers a click. Other pages keep no tooltip.
    setToolTip(QString::fromStdString(akseq::loc::tr("level.page.click")));
    for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
      if (!levelNodes_[i].readOnly) {
        selectedLevelNode_ = static_cast<int>(i);
        break;
      }
    }
    if (selectedLevelNode_ < 0 && !levelNodes_.empty()) selectedLevelNode_ = 0;
  }
}

QString LaneCanvas::valuesText(const EffectLane& lane) const {
  // THE VOLUME PAGE'S STRIP SAYS WHAT IS ON THE LANE, not a bare tick:value list: the tab's whole point is
  // that the breakpoints are different KINDS, so the header counts them (the left pane explains one).
  if (lane.kind == EffectKind::Volume && !levelNodes_.empty()) return nodeSummaryText();
  // A modulation page with typed nodes counts the KINDS on the strip, like the Volume page: the tab's point is
  // that the breakpoints are different things, so a bare tick:value list would throw that away.
  if (akseq::edit::tabHasEffectNodes(lane.kind) && !effectNodes_.empty()) return nodeSummaryText2();
  // THE EFFECT'S VALUES, which is half of what the user asked a per-effect tab to show: "when the user goes
  // into that tab, they will see the tab values as well as the lane envelope".
  //
  // The values are the lane's own BREAKPOINTS, printed as `tick:value` in the model's units, plus the
  // count. For a modulator the numbers that matter are not per-breakpoint at all but the ones that
  // describe the wobble — delay, rate, shape, depth — so those are read from `modulationSpans` and printed
  // instead. Which of the two a page shows is decided by the KIND rather than by whether a span happens to
  // be present, so the layout of a page does not change under the user as a song plays.
  if (lane.kind == EffectKind::VibratoDepth || lane.kind == EffectKind::TremoloDepth) {
    const bool wantTremolo = lane.kind == EffectKind::TremoloDepth;
    for (const auto& span : akseq::edit::modulationSpans(*seq_)) {
      if (span.track != static_cast<std::uint8_t>(track_)) continue;
      if (span.isTremolo != wantTremolo) continue;
      return QStringLiteral("delay %1   rate %2   shape %3   depth %4")
          .arg(span.delay)
          .arg(span.rate)
          .arg(span.shape)
          .arg(span.depth);
    }
    return QStringLiteral("no %1 span on this track")
        .arg(effectName(lane.kind));
  }

  if (lane.kind == EffectKind::PitchWheel) {
    QStringList parts;
    for (const auto& pt : lane.points) {
      if (pt.fadeStart) continue;
      parts << QStringLiteral("%1:%2%3st").arg(pt.tick).arg(pt.value > 0 ? "+" : "").arg(pt.value);
      if (parts.size() >= 12) {
        parts << QStringLiteral("...");
        break;
      }
    }
    if (parts.isEmpty()) return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
    return parts.join(QStringLiteral("   "));
  }

  // Every effect that is a two-state switch shows its commands in the effect's own words (ON/OFF), which
  // is what the per-effect tab is for: the user asked to SEE the switch, not a pair of 1s and 0s. Keyed on
  // `isSwitchEffect` rather than a hand-written list, so a switch added to the model cannot silently fall
  // through to the numeric tick:value strip.
  if (akseq::edit::isSwitchEffect(lane.kind)) {
    QStringList parts;
    for (const auto& pt : lane.points) {
      parts << QStringLiteral("%1:%2")
                   .arg(pt.tick)
                   .arg(QString::fromStdString(akseq::loc::tr(
                       pt.value > 0 ? "effect.rack.on" : "effect.rack.off")));
      if (parts.size() >= 12) {
        parts << QStringLiteral("...");
        break;
      }
    }
    if (parts.isEmpty()) {
      // A switch the track touches but has never issued a command for (e.g. only 0xAC NoiseClock): the
      // lane draws the faded OFF line, and the strip says why there is nothing to list.
      return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
    }
    return parts.join(QStringLiteral("   "));
  }

  if (lane.kind == EffectKind::Crossfade) {
    QStringList parts;
    if (seq_ != nullptr && track_ >= 0 && track_ < static_cast<int>(seq_->tracks.size())) {
      int prog1 = -1, prog2 = -1;
      for (const auto& ev : seq_->tracks[track_].events) {
        if (ev.opcode == 0xF4 && ev.raw.size() >= 2) {
          prog1 = ev.raw[0];
          prog2 = ev.raw[1];
          break;
        }
      }
      if (prog1 >= 0) {
        parts << QStringLiteral("Voice A: %1   Voice B: %2").arg(prog1).arg(prog2);
      }
    }
    for (const auto& pt : lane.points) {
      if (pt.fadeStart) continue;
      parts << QStringLiteral("%1:bal %2").arg(pt.tick).arg(pt.value);
      if (parts.size() >= 12) {
        parts << QStringLiteral("...");
        break;
      }
    }
    if (parts.isEmpty()) return QStringLiteral("Dual-sample crossfade (Anxious Heart): 0xF4/0xF6/0xF7");
    return parts.join(QStringLiteral("   "));
  }

  QStringList parts;
  for (const auto& pt : lane.points) {
    parts << QStringLiteral("%1:%2").arg(pt.tick).arg(pt.value);
    if (parts.size() >= 12) {
      parts << QStringLiteral("...");
      break;
    }
  }
  if (parts.isEmpty()) return QStringLiteral("no values");
  return parts.join(QStringLiteral("   "));
}

void LaneCanvas::paintLane(QPainter& p, const EffectLane& lane, const QRect& band) {
  const QColor ink = laneColour(lane.kind);

  // The band's surface and its top edge. The edge is what separates one lane from the next when a lane is
  // scrolled half out of view.
  p.fillRect(band, theme_.windowBg);
  p.setPen(theme_.border);
  p.drawLine(band.left(), band.top(), band.right(), band.top());

  // THE BAR GRID, the same vertical lines per measure the track list's rows carry: "these vertical lines
  // need to show in both the track list and the effects main." Drawn after the band's surface and before
  // the curve, so a line reads as part of the band's background.
  for (std::int32_t measureTick : measureTicks_) {
    const int x = xForTick(measureTick);
    if (x < band.left() + 1 || x > band.right()) continue;
    p.setPen(theme_.gridLine);
    p.drawLine(x, band.top() + 1, x, band.bottom());
  }

  if (page_ == 0) {
    // The lane's label, in the left column, so it is never drawn over the data. The name comes from the
    // core's `effectKindName` (a name for an AKAO effect, the same class of term as an opcode or a
    // register name), so it is NOT translated here: L-10 keeps those identifiers as they are.
    p.setPen(ink);
    p.drawText(QRect(metrics::kPad, band.top(), originX_ - metrics::kPad * 2, band.height()),
               Qt::AlignLeft | Qt::AlignVCenter,
               effectName(lane.kind));
    p.setPen(theme_.textFaint);
    const auto pointCount = lane.points.size();
    const QString pointCountLabel = QString::fromStdString(
        akseq::loc::trPlural("lanes.points", static_cast<long long>(pointCount),
                             {{"count", std::to_string(pointCount)}}));
    p.drawText(QRect(metrics::kPad, band.top(), originX_ - metrics::kPad * 2, band.height()),
               Qt::AlignLeft | Qt::AlignBottom, pointCountLabel);
  }

  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const int midY = (plotTop + plotBottom) / 2;
  const bool isSwitch = akseq::edit::isSwitchEffect(lane.kind);
  const bool isPitchWheel = (lane.kind == akseq::edit::EffectKind::PitchWheel);
  constexpr double kPitchWheelMax = 12.0;
  const int yOn = plotTop + 4;
  const int yOff = plotBottom - 2;
  const auto yForValue = [&](int value) {
    if (isSwitch) return value > 0 ? yOn : yOff;
    if (isPitchWheel) {
      const double norm = std::clamp(static_cast<double>(value) / kPitchWheelMax, -1.0, 1.0);
      return midY - static_cast<int>(std::lround(norm * (plotH / 2.0)));
    }
    const double f = std::clamp(static_cast<double>(value) / kValueMax, 0.0, 1.0);
    return plotBottom - static_cast<int>(std::lround(f * plotH));
  };

  // Draw guide labels in the left column so they are NEVER obscured by the envelope pane or fill:
  p.setFont(theme_.uiFont(-3, true));
  p.setPen(theme_.textFaint);
  const int leftGutterW = originX_ - metrics::kPad * 2;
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
    p.drawText(QRect(metrics::kPad, midY - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("64"));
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

  // Determine end of track for holding static envelope values.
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
      QPolygonF poly;
      poly << QPointF(xA, midY) << QPointF(xA, yA) << QPointF(xB, yB) << QPointF(xB, midY);
      p.drawPolygon(poly);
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
  const auto segColour = [&](const EffectPoint& ptA, const EffectPoint& ptB) -> QColor {
    if (ptA.fadeStart) {
      if (ptB.value > ptA.value) {
        return theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn);
      } else if (ptB.value < ptA.value) {
        return theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
      }
    }
    return theme_.effectColour(lane.kind, Theme::EffectSegmentType::Set);
  };

  // By default, have a faint OFF line before any switch command (slur/legato) is used.
  if (isSwitch) {
    const int x0 = std::max(originX_, xForTick(0));
    QColor faintOff = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeOut);
    faintOff.setAlpha(110);
    p.setPen(QPen(faintOff, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (lane.points.empty()) {
      const int xEnd = xForTick(lastTick);
      if (xEnd > x0) p.drawLine(x0, yOff, xEnd, yOff);
    } else if (lane.points.front().tick > 0) {
      const int xFirst = xForTick(lane.points.front().tick);
      if (xFirst > x0) {
        p.drawLine(x0, yOff, xFirst, yOff);
        if (lane.points.front().value > 0) {
          const QColor stepCol = theme_.effectColour(lane.kind, Theme::EffectSegmentType::FadeIn);
          p.setPen(QPen(stepCol, 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
          p.drawLine(xFirst, yOff, xFirst, yOn);
        }
      }
    }
  }

  // THE ADSR RAIL HAS NO CONNECTING CURVE (isDiscreteEffect): its points are the eight independent envelope
  // registers, and a line from an attack rate to a sustain level would draw an interpolation between two
  // different parameters. The band, grid, axis labels and typed glyphs carry the page; the rail's points
  // are the glyphs themselves.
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
  //
  // ON THE VOLUME PAGE THE TYPED GLYPH LAYER REPLACES THESE DOTS (docs/91): the lane paints the same points,
  // and two marks for one breakpoint would read as two nodes - the typed square/circle/triangle is the one that
  // carries the KIND. Main keeps its dots because no glyph layer is drawn there.
  const bool typedLevelNodes = page_ != 0 && (lane.kind == EffectKind::Volume ||
                                              akseq::edit::tabHasEffectNodes(lane.kind));
  for (std::size_t i = 0; i < lane.points.size() && !typedLevelNodes; ++i) {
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
}

QRect LaneCanvas::effectBandRect() const {
  // The SAME rectangle paintEvent gives a per-effect band (page != 0): every glyph must sit on the curve's
  // own geometry, so the geometry is stated once here and read by the glyphs, the pane, the LFO scope and
  // the hit test.
  //
  // VERTICAL ZOOM APPLIES TO THESE PAGES TOO (2026-10-20). The user's report on the Pan tab - "it's not
  // zooming in and out" - was exact: every per-effect page was pinned to the full pane height and ignored
  // the rack's zoom control, so the control did nothing on any effect tab. The band is FULL HEIGHT AT
  // ZOOM 1 (the earlier "span envelopes to full pane height" request keeps its default look) and scales
  // about the pane centre for other zooms: zooming in enlarges the value axis and the top/bottom clip at
  // the widget edge (a real zoom, like a photograph), zooming out shrinks the band into the middle. The
  // widget clips whatever leaves its bounds, so no geometry can paint outside the pane.
  const int available = std::max(60, height() - kHeaderHeight - kPlotPad);
  const int bandH = std::clamp(static_cast<int>(std::lround(static_cast<double>(available) * verticalZoom_)),
                               kBigLaneHeight / 2, available * 4);
  const int top = kHeaderHeight + (available - bandH) / 2;
  return QRect(originX_, top, std::max(1, width() - originX_), bandH);
}

double LaneCanvas::ticksPerSecondAt(std::int32_t tick) const {
  // The song's own tempo in force at `tick`, in notation ticks per second: the LFO scope needs it to turn
  // the driver's rate law (Hz) into an x-distance, so the wobble zooms with the shared timeline instead of
  // being drawn at a fixed number of pixels per form step (which is what made zoom do nothing on the Pan
  // tab). `tempo_` holds the song's 0xE8 map and is populated for every page in rebuild(); a song with no
  // tempo event runs at the driver default the Player uses.
  const int ppqn = (seq_ != nullptr && seq_->ppqn > 0) ? seq_->ppqn : 48;
  double bpm = 120.0;
  for (const TempoPoint& point : tempo_) {
    if (point.first > tick) break;
    bpm = point.second;
  }
  return bpm / 60.0 * static_cast<double>(ppqn);
}

int LaneCanvas::yForLevel(int effective, const QRect& band) const {
  // The scalar lane's y, identical to paintLane's non-switch mapping: the bottom of the plot is 0, the top is
  // 127. Antialiasing and rounding are the same lround, so a glyph's y and the line through it cannot differ.
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const double f = std::clamp(static_cast<double>(effective) / kValueMax, 0.0, 1.0);
  return plotBottom - static_cast<int>(std::lround(f * plotH));
}

void LaneCanvas::paintLevelGlyph(QPainter& p, const akseq::edit::LevelNode& node, int x, int y,
                                 bool selected) {
  using akseq::edit::LevelNodeKind;
  using akseq::edit::LevelNodeShape;
  const bool isVolumeSink = node.kind == LevelNodeKind::VolumeSet;
  const bool isExpressionSink = node.kind == LevelNodeKind::ExpressionSet ||
                                node.kind == LevelNodeKind::ExpressionRamp;
  QColor colour = isVolumeSink ? theme_.levelVolume
                 : isExpressionSink ? theme_.levelExpression
                                    : theme_.levelDerived;
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  // THE SHAPE STATES THE KIND. Square = channel volume set; circle = expression set; triangle = a ramp's
  // start (pointing up/down/flat by its derived direction); diamond = a ramp's landing; hollow ring = the
  // driver's start state; X = an interrupted fade's cut. A selected node gets the theme's brightest ring, so
  // "the left pane is describing THIS one" is a mark on the lane, not only a label beside it.
  switch (node.shape) {
    case LevelNodeShape::Set:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      if (isVolumeSink) {
        p.drawRect(QRectF(x - 3.0, y - 3.0, 6.0, 6.0));
      } else {
        p.drawEllipse(QPointF(x, y), 3.4, 3.4);
      }
      break;
    case LevelNodeShape::RampUp:
    case LevelNodeShape::RampDown: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      if (node.rampEnd) {
        // THE LANDING IS A DIAMOND: the same ramp as the triangle, but the handle that edits the TARGET.
        QPolygonF diamond;
        diamond << QPointF(x, y - 4.1) << QPointF(x + 4.1, y) << QPointF(x, y + 4.1)
                << QPointF(x - 4.1, y);
        p.drawPolygon(diamond);
      } else {
        // THE START IS A TRIANGLE; its orientation is the DIRECTION derived from start vs target.
        const double dy = node.shape == LevelNodeShape::RampUp ? -1.0 : 1.0;
        QPolygonF triangle;
        triangle << QPointF(x, y + dy * 4.8) << QPointF(x - 4.1, y - dy * 3.0)
                 << QPointF(x + 4.1, y - dy * 3.0);
        p.drawPolygon(triangle);
      }
      break;
    }
    case LevelNodeShape::RampFlat: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawRect(QRectF(x - 3.4, y - 1.4, 6.8, 2.8));
      break;
    }
    case LevelNodeShape::Default: {
      p.setPen(QPen(colour, 1.3));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 3.0, 3.0);
      break;
    }
    case LevelNodeShape::Cut: {
      p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::RoundCap));
      p.drawLine(QPointF(x - 3.0, y - 3.0), QPointF(x + 3.0, y + 3.0));
      p.drawLine(QPointF(x - 3.0, y + 3.0), QPointF(x + 3.0, y - 3.0));
      break;
    }
    default:
      // THE MODULATION-ONLY SHAPES (Arm, OneShot, Off, Step) are never produced for a level node; the shared
      // enum makes the compiler ask. Draw the derived ring rather than inventing a mark for a case that
      // cannot occur.
      p.setPen(QPen(colour, 1.2));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 3.0, 3.0);
      break;
  }
  if (selected) {
    p.setPen(QPen(theme_.textPrimary, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(x, y), 7.0, 7.0);
  }
  p.restore();
}


// -------------------------------------------------------------------------------------------------
// THE MODULATION PAGES' TYPED NODES (docs/93). Pan first: the same layer docs/91 built for Volume, driven by
// core's EffectNode list, so the glyph, the pane story and the model cannot disagree about what a node is.
// -------------------------------------------------------------------------------------------------

int LaneCanvas::yForEffectNode(int value, const QRect& band) const {
  // Same mapping as paintLane for this tab: 0..127 bottom-to-top for the pan/depth lanes, and the bipolar
  // +/-12 semitone layout for the Pitch page (the existing PitchWheel lane's own scale), stated once so a
  // glyph always sits ON the line it describes.
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  if (kind_ == EffectKind::PitchWheel) {
    constexpr double kPitchWheelMax = 12.0;
    const int midY = (plotTop + plotBottom) / 2;
    const double norm = std::clamp(static_cast<double>(value) / kPitchWheelMax, -1.0, 1.0);
    return midY - static_cast<int>(std::lround(norm * (plotH / 2.0)));
  }
  const double f = std::clamp(static_cast<double>(value) / kValueMax, 0.0, 1.0);
  return plotBottom - static_cast<int>(std::lround(f * plotH));
}

int LaneCanvas::laneValueAt(std::int32_t tick) const {
  // The page lane's value in force at a tick: the centre a panbrello wobbles about, or the depth level a
  // tremolo/vibrato scope sits on. A fade interpolates; a set holds. This is the same reading the lane's own
  // drawing uses, so the scope cannot drift off the line.
  if (lanes_.empty() || lanes_.front().points.empty()) return 64;
  const EffectLane& lane = lanes_.front();
  int value = lane.points.front().value;
  for (std::size_t i = 0; i < lane.points.size(); ++i) {
    const EffectPoint& pt = lane.points[i];
    if (pt.tick > tick) break;
    if (pt.fadeStart && i + 1 < lane.points.size() && pt.tick < tick) {
      const EffectPoint& next = lane.points[i + 1];
      if (tick < next.tick) {
        const double fraction = static_cast<double>(tick - pt.tick) /
                                static_cast<double>(std::max<std::int32_t>(1, next.tick - pt.tick));
        return pt.value + static_cast<int>(std::lround((next.value - pt.value) * fraction));
      }
    }
    value = pt.value;
  }
  return value;
}

int LaneCanvas::lfoDepthAt(std::int32_t tick, akseq::edit::EffectNodeSink sink) const {
  using akseq::edit::EffectNodeKind;
  using akseq::edit::EffectNodeSink;
  int depth = 0;
  for (const auto& node : effectNodes_) {
    if (node.tick > tick) break;
    if (sink == EffectNodeSink::PanLfo && node.kind == EffectNodeKind::PanLfoDepth) depth = node.value;
    if (sink == EffectNodeSink::Tremolo && node.kind == EffectNodeKind::TremoloDepth) depth = node.value;
    if (sink == EffectNodeSink::Vibrato && node.kind == EffectNodeKind::VibratoDepth) depth = node.value;
    if (node.shape == akseq::edit::NodeShape::Arm && node.sink == sink && node.settings.depth > depth) {
      depth = node.settings.depth;
    }
  }
  return depth;
}

void LaneCanvas::paintLfoScopes(QPainter& p, const QRect& band) {
  // THE LFO SHAPE, FROM THE DRIVER'S OWN TABLE (the user: "The envelopes also need to show the pan LFO shape in
  // the envelope"). For every armed region the page draws the form's own amplitudes as a scope.
  //
  // THE HORIZONTAL SCALE COMES FROM THE TIMELINE (2026-10-20). This used to draw one form step every 9 pixels,
  // deliberately independent of the song's scale, and that is exactly the defect the user reported on the Pan
  // tab: "it's not zooming in and out". A scope drawn in fixed pixels does not respond to the shared timeline
  // zoom at all, so zooming in left the wobble the same size while the lane and grid around it grew. The
  // phase is now computed in TICKS from the driver's own rate law (`lfoRateHzForCode`, the same function the
  // Player uses), so a cycle occupies `ticksPerSecond / rateHz` ticks and stretches/compresses with the
  // timeline exactly like the lane under it. The pane still prints the rate operand and its law badge: a
  // pixel width is never presented as a frequency, it is DERIVED from the frequency the Player uses.
  using akseq::edit::EffectNodeSink;
  using akseq::edit::NodeShape;
  if (seq_ == nullptr || lanes_.empty()) return;
  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);
  const auto tickAtX = [&](int x) {
    return static_cast<double>(x + scrollX_ - originX_) / std::max(1e-9, pixelsPerTick_);
  };
  for (const auto& node : effectNodes_) {
    if (node.shape != NodeShape::Arm) continue;
    if (node.regionEndTick <= node.tick) continue;
    const int xStart = std::max(band.left() + 1, xForTick(node.tick));
    const int xEnd = std::min(band.right() - 1, xForTick(node.regionEndTick));
    if (xEnd - xStart < 4) continue;

    const bool isPan = node.sink == EffectNodeSink::PanLfo;
    const EffectKind colourKind =
        isPan ? EffectKind::Pan
              : (node.sink == EffectNodeSink::Tremolo ? EffectKind::TremoloDepth
                                                      : EffectKind::VibratoDepth);
    const QColor colour = theme_.effectColour(colourKind, Theme::EffectSegmentType::Set);
    const akseq::play::LfoForm* form =
        akseq::play::lfoForm(static_cast<unsigned>(node.settings.form));
    const bool usable = form != nullptr && form->count > 3 && form->values != nullptr;
    const std::size_t loopLength = usable ? (form->count - 3 - form->loopStart) : 0;

    if (!usable) {
      // A SHAPE THIS BUILD DOES NOT CARRY IS DRAWN AS A NEUTRAL BAND AND SAID SO IN THE PANE, never as a sine.
      QColor neutral = theme_.textFaint;
      neutral.setAlpha(140);
      p.setPen(QPen(neutral, 1.0, Qt::DashLine));
      const int mid = (band.top() + band.bottom()) / 2;
      p.drawLine(xStart, mid - 6, xEnd, mid - 6);
      p.drawLine(xStart, mid + 6, xEnd, mid + 6);
      continue;
    }
    if (loopLength == 0) continue;

    // The driver's rate law: the form advances `rateHz * loopLength` entries per second, so one entry per
    // `ticksPerSecond / (rateHz * loopLength)` ticks. `lfoRateHzForCode` is the Player's own function.
    const int rateCode = std::max(1, node.settings.rate);
    const double rateHz = akseq::play::lfoRateHzForCode(rateCode, node.settings.form);
    if (!(rateHz > 0.0)) continue;

    // The amplitude mapping from a normalised form value to a screen y, identical for min and max sampling.
    const auto yForNorm = [&](double norm, int base, int depth) {
      if (isPan) {
        // PAN: the excursion is in PAN UNITS, so the band is the pan position the audio visits. This is the
        // same unit the pan lane draws and the same one 0xBD's depth operand states.
        const int offset = static_cast<int>(std::lround(norm * depth));
        return yForEffectNode(std::clamp(base + offset, 0, 127), band);
      }
      // TREMOLO / VIBRATO: the lane draws the DEPTH PARAMETER, not the modulated level, so a value-unit band
      // would be a category error. Draw the shape at a readable amplitude scaled by depth and keep the
      // numbers (delay/rate/form/depth and the law badge) in the pane. The square root keeps small depths
      // visible; the drawing never claims a unit it does not have.
      const double normalised = std::sqrt(std::clamp(depth / 127.0, 0.0, 1.0));
      const int amplitudePx = static_cast<int>(std::lround(normalised * (plotH * 0.30)));
      const int centreY = yForEffectNode(base, band);
      const int waveY = centreY - static_cast<int>(std::lround(norm * amplitudePx));
      return std::clamp(waveY, band.top() + 2, band.bottom() - 2);
    };
    const auto normAt = [&](double step) {
      const double bounded = std::clamp(step, 0.0, 4.0e9);
      return std::clamp(
          static_cast<double>(form->value(static_cast<std::uint32_t>(bounded))) / 32767.0, -1.0, 1.0);
    };

    QVector<QPointF> upper;
    QVector<QPointF> lower;
    for (int x = xStart; x <= xEnd; ++x) {
      const double tick0 = tickAtX(x);
      const double tick1 = tickAtX(x + 1);
      const double tps = std::max(1.0, ticksPerSecondAt(static_cast<std::int32_t>(tick0)));
      const double stepsPerTick = rateHz * static_cast<double>(loopLength) / tps;
      const double step0 = std::max(0.0, (tick0 - static_cast<double>(node.tick)) * stepsPerTick);
      const double step1 = std::max(0.0, (tick1 - static_cast<double>(node.tick)) * stepsPerTick);
      // ONE PIXEL MAY COVER MANY FORM ENTRIES when the timeline is zoomed out (a fast LFO in a short
      // window). Sampling only the pixel's first entry would alias into a slower-looking wobble, which is
      // how a scope lies about a rate; instead the pixel carries the band the entries inside it span.
      const double from = std::min(step0, step1);
      const double to = std::max(step0, step1);
      double normMin = 1.0;
      double normMax = -1.0;
      const int samples = std::clamp(static_cast<int>(std::ceil(to - from)), 2, 24);
      for (int i = 0; i <= samples; ++i) {
        const double norm = normAt(from + (to - from) * static_cast<double>(i) / samples);
        normMin = std::min(normMin, norm);
        normMax = std::max(normMax, norm);
      }
      const int base = laneValueAt(static_cast<std::int32_t>(tick0));
      const int depth = lfoDepthAt(static_cast<std::int32_t>(tick0), node.sink);
      upper.push_back(QPointF(x, yForNorm(normMax, base, depth)));
      lower.push_back(QPointF(x, yForNorm(normMin, base, depth)));
    }
    if (upper.size() < 2) continue;
    QPolygonF area;
    for (const QPointF& point : upper) area << point;
    for (auto it = lower.crbegin(); it != lower.crend(); ++it) area << *it;
    QColor fill = colour;
    fill.setAlpha(34);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawPolygon(area);
    // The excursion's edge(s). At a readable zoom the two edges coincide into one drawn line - the shape
    // itself; zoomed out they open into the band of positions the audio visits.
    p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPolyline(QPolygonF(upper));
    p.drawPolyline(QPolygonF(lower));
  }
  p.restore();
}

void LaneCanvas::paintEffectGlyph(QPainter& p, const akseq::edit::EffectNode& node, int x, int y,
                                  bool selected) {
  using akseq::edit::EffectNodeSink;
  using akseq::edit::NodeShape;
  const EffectKind colourKind =
      node.sink == EffectNodeSink::PanLfo     ? EffectKind::Pan  // pan LFO nodes live on the Pan tab
      : node.sink == EffectNodeSink::Tremolo  ? EffectKind::TremoloDepth
      : node.sink == EffectNodeSink::Vibrato  ? EffectKind::VibratoDepth
      : node.sink == EffectNodeSink::Pitch    ? EffectKind::PitchWheel
      : node.sink == EffectNodeSink::Adsr     ? EffectKind::Adsr
                                              : EffectKind::Pan;
  Theme::EffectSegmentType segment = Theme::EffectSegmentType::Set;
  if (node.shape == NodeShape::RampUp) segment = Theme::EffectSegmentType::FadeIn;
  if (node.shape == NodeShape::RampDown) segment = Theme::EffectSegmentType::FadeOut;
  QColor colour = theme_.effectColour(colourKind, segment);
  if (node.readOnly) colour = theme_.levelDerived;
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  // ONE SHAPE VOCABULARY (docs/93 §2): square = set, triangle = ramp start (direction derived), diamond = a
  // ramp's landing/step, circle = an arm, hollow square+slash = off, X = a cut, triangle-right = one-shot.
  switch (node.shape) {
    case NodeShape::Set:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawRect(QRectF(x - 3.0, y - 3.0, 6.0, 6.0));
      break;
    case NodeShape::RampUp:
    case NodeShape::RampDown: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      if (node.rampEnd) {
        QPolygonF diamond;
        diamond << QPointF(x, y - 4.1) << QPointF(x + 4.1, y) << QPointF(x, y + 4.1)
                << QPointF(x - 4.1, y);
        p.drawPolygon(diamond);
      } else {
        const double dy = node.shape == NodeShape::RampUp ? -1.0 : 1.0;
        QPolygonF triangle;
        triangle << QPointF(x, y + dy * 4.8) << QPointF(x - 4.1, y - dy * 3.0)
                 << QPointF(x + 4.1, y - dy * 3.0);
        p.drawPolygon(triangle);
      }
      break;
    }
    case NodeShape::RampFlat:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawRect(QRectF(x - 3.4, y - 1.4, 6.8, 2.8));
      break;
    case NodeShape::Arm:
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      p.drawEllipse(QPointF(x, y), 3.4, 3.4);
      break;
    case NodeShape::Step: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      QPolygonF diamond;
      diamond << QPointF(x, y - 3.4) << QPointF(x + 3.4, y) << QPointF(x, y + 3.4)
              << QPointF(x - 3.4, y);
      p.drawPolygon(diamond);
      break;
    }
    case NodeShape::OneShot: {
      p.setPen(QPen(theme_.windowBg, 1.0));
      p.setBrush(colour);
      QPolygonF triangle;
      triangle << QPointF(x + 4.6, y) << QPointF(x - 3.4, y - 3.8) << QPointF(x - 3.4, y + 3.8);
      p.drawPolygon(triangle);
      break;
    }
    case NodeShape::Off:
      p.setPen(QPen(colour, 1.3));
      p.setBrush(Qt::NoBrush);
      p.drawRect(QRectF(x - 2.8, y - 2.8, 5.6, 5.6));
      p.drawLine(QPointF(x - 3.6, y + 3.6), QPointF(x + 3.6, y - 3.6));
      break;
    case NodeShape::Default:
      p.setPen(QPen(colour, 1.3));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(QPointF(x, y), 3.0, 3.0);
      break;
    case NodeShape::Cut:
      p.setPen(QPen(colour, 1.4, Qt::SolidLine, Qt::RoundCap));
      p.drawLine(QPointF(x - 3.0, y - 3.0), QPointF(x + 3.0, y + 3.0));
      p.drawLine(QPointF(x - 3.0, y + 3.0), QPointF(x + 3.0, y - 3.0));
      break;
  }
  if (selected) {
    p.setPen(QPen(theme_.textPrimary, 1.4));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(x, y), 7.0, 7.0);
  }
  p.restore();
}

void LaneCanvas::paintEffectNodes(QPainter& p, const QRect& band) {
  if (effectNodes_.empty()) return;
  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));
  // Minimum glyph spacing so a dense pan ramp does not turn into a solid bar; the selected node and the ramp
  // handles always draw, because those are the ones the pane can describe.
  int lastDrawnX = std::numeric_limits<int>::min();
  std::int32_t lastTick = std::numeric_limits<std::int32_t>::min();
  int sameTickShift = 0;
  for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
    const auto& node = effectNodes_[i];
    if (node.tick == lastTick) {
      // Two nodes on the SAME tick (a 0xAA set and the 0xBC arm that starts at tick 0, say) must not hide each
      // other; a small horizontal stagger makes both visible. The hit test still uses the true tick position,
      // so a click within a few pixels selects the nearest one.
      sameTickShift = std::min(sameTickShift + 8, 24);
    } else {
      sameTickShift = 0;
      lastTick = node.tick;
    }
    const int x = xForTick(node.tick) + sameTickShift;
    if (x < band.left() || x > band.right()) continue;
    const bool selected = static_cast<int>(i) == selectedEffectNode_;
    if (!selected && !node.rampEnd && x - lastDrawnX < 3) continue;
    const int y = yForEffectNode(node.value, band);
    paintEffectGlyph(p, node, x, y, selected);
    if (x > lastDrawnX) lastDrawnX = x;
  }
  p.restore();
}

QString LaneCanvas::nodeSummaryText2() const {
  // The strip counts KINDS: "9 nodes: Pan set x3, Pan fade x2, ..." - the tab's whole point is that the
  // breakpoints are different things, so a bare tick:value list would throw the typing away.
  QStringList parts;
  for (const auto& info : akseq::edit::effectNodeInfos()) {
    int count = 0;
    for (const auto& node : effectNodes_) count += node.kind == info.kind ? 1 : 0;
    if (count == 0) continue;
    parts << QStringLiteral("%1 x%2")
                 .arg(QString::fromStdString(akseq::loc::tr(info.nameKey)))
                 .arg(count);
  }
  if (parts.isEmpty()) return QString::fromStdString(akseq::loc::tr("effect.rack.noValues"));
  return QString::fromStdString(akseq::loc::tr(
      "effect.page.nodeCount",
      {{"count", std::to_string(effectNodes_.size())}, {"kinds", parts.join(QStringLiteral(", ")).toStdString()}}));
}

QString LaneCanvas::selectedEffectNodeText() const {
  using akseq::edit::EffectNodeKind;
  using akseq::edit::NodeShape;
  if (selectedEffectNode_ < 0 || selectedEffectNode_ >= static_cast<int>(effectNodes_.size())) {
    return QString::fromStdString(akseq::loc::tr("effect.page.click"));
  }
  const auto& node = effectNodes_[static_cast<std::size_t>(selectedEffectNode_)];
  const auto& info = akseq::edit::effectNodeInfo(node.kind);
  const auto tr = [](const char* key, std::initializer_list<akseq::loc::Substitution> values = {}) {
    return QString::fromStdString(akseq::loc::tr(key, values));
  };
  QStringList lines;
  QString name = tr(info.nameKey);
  if (node.shape == NodeShape::RampUp) name += QStringLiteral(" (") + tr("level.page.direction.up") + QStringLiteral(")");
  if (node.shape == NodeShape::RampDown) name += QStringLiteral(" (") + tr("level.page.direction.down") + QStringLiteral(")");
  lines << name;
  // An ARM node's "value" is only the depth in force when it was switched on; the settings line below already
  // shows the depth, so repeating it costs a line the short ribbon pane does not have.
  if (node.shape != NodeShape::Arm) {
    if (info.sink == akseq::edit::EffectNodeSink::Adsr &&
        node.kind == EffectNodeKind::AdsrDecayAndSustain) {
      // 0xB0 PACKS TWO FIELDS IN ONE EVENT: both numbers are shown, because printing only the decay rate
      // would hide the sustain level the same command also writes.
      lines << tr("effect.page.adsrDecaySustain",
                  {{"tick", std::to_string(node.tick)},
                   {"decay", std::to_string(node.value)},
                   {"sustain", std::to_string(node.secondValue)}});
    } else if (info.sink == akseq::edit::EffectNodeSink::Adsr && info.valueMax > 0) {
      // THE FIELD'S OWN RANGE, from the registry: a decay rate of 3 and an attack rate of 3 sit at very
      // different heights and mean different amounts.
      lines << tr("effect.page.valuesRange",
                  {{"tick", std::to_string(node.tick)},
                   {"value", std::to_string(node.value)},
                   {"max", std::to_string(info.valueMax)}});
    } else {
      lines << tr("effect.page.values", {{"tick", std::to_string(node.tick)},
                                         {"value", std::to_string(node.value)}});
    }
  }
  if (node.kind == EffectNodeKind::PanRamp) {
    lines << tr("effect.page.ramp", {{"target", std::to_string(node.target)},
                                     {"length", std::to_string(node.lengthTicks)}});
    if (node.shape == NodeShape::Cut) {
      // WHEN a cancelled ramp stopped, measured from the start it belongs to (found backwards in the node
      // list, which is tick-ordered). The aim above stays visible - that is the point of a cut node.
      std::int32_t startTick = node.tick;
      for (int i = selectedEffectNode_ - 1; i >= 0; --i) {
        const auto& other = effectNodes_[static_cast<std::size_t>(i)];
        if (other.kind == EffectNodeKind::PanRamp && !other.rampEnd && other.target == node.target) {
          startTick = other.tick;
          break;
        }
      }
      lines << tr("effect.page.cutRun", {{"elapsed", std::to_string(std::max(0, node.tick - startTick))},
                                         {"length", std::to_string(node.lengthTicks)}});
    }
  }
  if (node.shape == NodeShape::Arm && node.kind == akseq::edit::EffectNodeKind::PortamentoArm) {
    lines << tr("effect.page.portamentoSpeed", {{"speed", std::to_string(node.settings.rate)}});
  } else if (node.shape == NodeShape::Arm) {
    const auto field = [](int value) {
      return value < 0 ? QStringLiteral("-") : QString::number(value);
    };
    QString settings = tr("effect.page.settings",
                          {{"delay", field(node.settings.delay).toStdString()},
                           {"rate", field(node.settings.rate).toStdString()},
                           {"form", field(node.settings.form).toStdString()},
                           {"depth", field(node.settings.depth).toStdString()}});
    if (node.settings.depthRange >= 0) {
      // 0xB5's bit 7 is a real setting; it shares the settings line because the short ribbon pane cannot afford
      // a line of its own for it.
      settings += QStringLiteral("  ") +
                  tr("effect.page.depthRange",
                     {{"range", tr(node.settings.depthRange != 0 ? "effect.page.depthRangeWide"
                                                                : "effect.page.depthRangeNarrow")
                                   .toStdString()}});
    }
    lines << settings;
    if (node.regionEndTick >= 0) {
      lines << tr(node.regionStillOn ? "effect.page.armOpen" : "effect.page.arm",
                  {{"start", std::to_string(node.tick)},
                   {"end", std::to_string(node.regionEndTick)}});
    }
  }
  if (node.offset != 0xFFFFFFFFu && info.opcode != 0) {
    lines << tr("effect.page.source",
                {{"opcode", QStringLiteral("%1").arg(info.opcode, 2, 16, QLatin1Char('0')).toUpper().toStdString()},
                 {"name", std::string(info.opcodeName)},
                 {"offset", QStringLiteral("%1").arg(node.offset, 0, 16).toUpper().toStdString()}});
  } else {
    lines << tr("effect.page.derivedSource");
  }
  lines << tr(info.explainKey);
  // THE LAW BADGE: measured / inferred / unmeasured with its docs citation, so a drawn shape cannot present a
  // guess as a measurement (docs/93 §3).
  lines << tr("effect.page.law", {{"law", akseq::loc::tr(akseq::edit::nodeLawKey(info.law))},
                                  {"citation", std::string(info.citation)}});
  // WHAT THIS BECOMES FOR THE RUNNING WRITER: the same sentence the Volume page uses, because it is the same
  // question (docs/91 §4). A dropped kind says so instead of drawing a destination that would not export.
  const akseq::edit::LevelExportOutcome outcome =
      akseq::edit::effectNodeExportOutcome(node.kind, levelTargetFamily_);
  const bool adsrSink = info.sink == akseq::edit::EffectNodeSink::Adsr;
  const char* exportKey = "level.page.export.native";
  switch (outcome) {
    case akseq::edit::LevelExportOutcome::Baked:
      // AN ENVELOPE FIELD IS NOT A "LEVEL COMMAND": the shared sentence from docs/91 would tell an ADSR
      // pane that ff5 converts the field to a level command, which is the wrong machine. The ADSR sink has
      // its own three sentences so the pane describes what the writer actually does.
      exportKey = adsrSink ? "effect.page.export.adsrBaked" : "level.page.export.baked";
      break;
    case akseq::edit::LevelExportOutcome::BakedOrDropped:
      exportKey = adsrSink ? "effect.page.export.adsrBakedOrDropped"
                           : "level.page.export.bakedOrDropped";
      break;
    case akseq::edit::LevelExportOutcome::Dropped:
      // The writers drop some ADSR kinds by name (ff5/ff6: release rate and the three mode selectors), so
      // the pane must say the field is dropped rather than describing a conversion that does not happen.
      exportKey = adsrSink ? "effect.page.export.adsrDropped" : "level.page.export.dropped";
      break;
    case akseq::edit::LevelExportOutcome::DerivedOnly:
      exportKey = "level.page.export.derived";
      break;
    case akseq::edit::LevelExportOutcome::Native:
      exportKey = adsrSink ? "effect.page.export.adsrNative" : "level.page.export.native";
      break;
  }
  lines << tr(exportKey, {{"driver", levelTargetDriver_.toStdString()}});
  if (seq_ != nullptr && akseq::edit::sequenceCameFromSnesDriver(*seq_)) {
    lines << tr("level.page.provenance.snes");
  }
  return lines.join(QStringLiteral("\n"));
}

void LaneCanvas::paintEffectPane(QPainter& p) {
  if (effectNodes_.empty()) return;
  const int paneW = originX_ - metrics::kPad * 2 - 30;
  if (paneW <= 40) return;
  const int top = kHeaderHeight + 2;
  const int bottom = height() - metrics::kPad;
  if (bottom <= top) return;
  p.save();
  p.setClipRect(QRect(0, top, originX_, bottom - top));
  int y = top;
  p.setFont(theme_.uiFont(-3, true));
  p.setPen(theme_.textDim);
  p.drawText(QRect(metrics::kPad, y, paneW, 12), Qt::AlignLeft | Qt::AlignVCenter,
             QString::fromStdString(akseq::loc::tr("effect.page.title")));
  y += 13;
  p.setFont(theme_.uiFont(-3));
  p.setPen(theme_.textFaint);
  if (kind_ == EffectKind::Adsr) {
    // The rail's own sentence, before the selected node's story: what the tab IS. It matters here because the
    // ADSR page deliberately draws no curve, and a reader must not think the line is missing.
    p.drawText(QRect(metrics::kPad, y, paneW, 34), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
               QString::fromStdString(akseq::loc::tr("effect.page.adsrRail")));
    y += 34;
  }
  if (seq_ != nullptr && akseq::edit::sequenceCameFromSnesDriver(*seq_)) {
    p.drawText(QRect(metrics::kPad, y, paneW, 22), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
               QString::fromStdString(akseq::loc::tr("level.page.provenance.snes")));
    y += 22;
  }
  p.setPen(theme_.border);
  p.drawLine(metrics::kPad, y, metrics::kPad + paneW, y);
  y += 4;
  p.setPen(theme_.textPrimary);
  p.drawText(QRect(metrics::kPad, y, paneW, bottom - y), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
             selectedEffectNodeText());
  p.restore();
}

void LaneCanvas::selectEffectNodeAt(const QPoint& pos) {
  if (effectNodes_.empty()) return;
  const QRect band = effectBandRect();
  if (!band.contains(pos)) return;
  int best = -1;
  int bestDistance = std::numeric_limits<int>::max();
  for (std::size_t i = 0; i < effectNodes_.size(); ++i) {
    const auto& node = effectNodes_[i];
    const int x = xForTick(node.tick);
    const int y = yForEffectNode(node.value, band);
    const int distance = std::abs(pos.x() - x) + std::abs(pos.y() - y) / 2;
    if (distance < bestDistance && std::abs(pos.x() - x) <= 8 && std::abs(pos.y() - y) <= 14) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  if (best >= 0) {
    selectedEffectNode_ = best;
    update();
  }
}

QString LaneCanvas::effectNodeReport() const {
  if (!akseq::edit::tabHasEffectNodes(kind_)) return QString();
  int sets = 0, ramps = 0, arms = 0, steps = 0, offs = 0, cuts = 0;
  for (const auto& node : effectNodes_) {
    if (node.shape == akseq::edit::NodeShape::Set) ++sets;
    else if (node.shape == akseq::edit::NodeShape::Cut) ++cuts;
    else if (node.kind == akseq::edit::EffectNodeKind::PanRamp) ++ramps;
    else if (node.shape == akseq::edit::NodeShape::Arm) ++arms;
    else if (node.shape == akseq::edit::NodeShape::Step) ++steps;
    else if (node.shape == akseq::edit::NodeShape::Off) ++offs;
  }
  // Built in pieces rather than with `%10`: Qt parses a two-digit placeholder, but a reader counting %1..%10
  // should not have to trust that; the string is a TEST READBACK and must be unambiguous.
  QString report = QStringLiteral("nodes=%1 sets=%2 ramps=%3 arms=%4 steps=%5 offs=%6 cuts=%7 selected=%8 "
                                  "paneChars=%9")
                       .arg(effectNodes_.size())
                       .arg(sets)
                       .arg(ramps)
                       .arg(arms)
                       .arg(steps)
                       .arg(offs)
                       .arg(cuts)
                       .arg(selectedEffectNode_)
                       .arg(selectedEffectNodeText().size());
  report += QStringLiteral(" modelNodes=%1").arg(effectNodes_.size());
  return report;
}

void LaneCanvas::paintLevelNodes(QPainter& p, const QRect& band) {
  if (levelNodes_.empty()) return;
  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));
  // THE GLYPH LAYER SITS ON THE EFFECTIVE CURVE. `levelNodes_[i]` describes `lanes_.front().points[i]`, and
  // the y comes from the same mapping, so a node is always ON its own line (a node floating off the curve is
  // the "model passed, pixels failed" defect this project has paid for).
  int previousProgram = 0;
  int lastDrawnX = std::numeric_limits<int>::min();
  for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
    const akseq::edit::LevelNode& node = levelNodes_[i];
    const bool inProgram = node.program != 0;
    const bool programStart = inProgram && node.program != previousProgram;
    previousProgram = node.program;
    // A LEVEL PROGRAM COLLAPSES TO ONE GLYPH. FF4's $DC envelope is dozens of back-to-back 0xA9s; the curve
    // still shows every step, but one glyph per event would bury it. The count badge says how many.
    if (inProgram && !programStart && static_cast<int>(i) != selectedLevelNode_) continue;
    const int x = xForTick(node.tick);
    if (x < band.left() - 8 || x > band.right() + 8) continue;
    // DENSE LANES KEEP A MINIMUM GLYPH SPACING, except the selected node: two glyphs painted on the same pixel
    // would read as one event. Three px apart is still one node per 10 ticks at the usual zoom.
    if (std::abs(x - lastDrawnX) < 3 && static_cast<int>(i) != selectedLevelNode_) continue;
    lastDrawnX = x;
    const int y = yForLevel(node.effective, band);
    paintLevelGlyph(p, node, x, y, static_cast<int>(i) == selectedLevelNode_);
    if (programStart) {
      p.setPen(theme_.levelExpression);
      p.setFont(theme_.uiFont(-3));
      p.drawText(QPointF(x + 5.0, y - 5.0), QStringLiteral("x%1").arg(node.programLength));
    }
  }
  p.restore();
}

QString LaneCanvas::nodeSummaryText() const {
  using akseq::edit::LevelNodeKind;
  int volumeSets = 0;
  int expressionSets = 0;
  int ramps = 0;
  int derived = 0;
  int programs = 0;
  for (const akseq::edit::LevelNode& node : levelNodes_) {
    switch (node.kind) {
      case LevelNodeKind::VolumeSet:
        ++volumeSets;
        break;
      case LevelNodeKind::ExpressionSet:
        ++expressionSets;
        break;
      case LevelNodeKind::ExpressionRamp:
        if (!node.rampEnd) ++ramps;
        break;
      case LevelNodeKind::DefaultLevel:
      case LevelNodeKind::FadeCut:
        ++derived;
        break;
      case LevelNodeKind::Count:
        break;
    }
    programs = std::max(programs, node.program);
  }
  QString text = QString::fromStdString(akseq::loc::tr(
      "level.page.header", {{"nodes", std::to_string(levelNodes_.size())},
                            {"volume", std::to_string(volumeSets)},
                            {"expression", std::to_string(expressionSets)},
                            {"ramps", std::to_string(ramps)},
                            {"derived", std::to_string(derived)}}));
  if (programs > 0) {
    text += QStringLiteral("; ") + QString::fromStdString(akseq::loc::tr(
        "level.page.program", {{"count", std::to_string(programs)}}));
  }
  return text;
}

QString LaneCanvas::selectedLevelNodeText() const {
  using akseq::edit::LevelNodeKind;
  using akseq::edit::LevelNodeShape;
  if (selectedLevelNode_ < 0 || selectedLevelNode_ >= static_cast<int>(levelNodes_.size())) {
    return QString::fromStdString(akseq::loc::tr("level.page.click"));
  }
  const akseq::edit::LevelNode& node = levelNodes_[static_cast<std::size_t>(selectedLevelNode_)];
  const akseq::edit::LevelNodeInfo& info = akseq::edit::levelNodeInfo(node.kind);
  const auto tr = [](const char* key, std::initializer_list<akseq::loc::Substitution> values = {}) {
    return QString::fromStdString(akseq::loc::tr(key, values));
  };
  QStringList lines;
  // THE KIND, WITH THE DERIVED DIRECTION for a fade: "Expression fade (fade down)" is the user's own example
  // ("fade up volume ramp or fade up expression ramp"), and the direction is derived from the node's two values
  // rather than being written into the kind.
  QString name = tr(info.nameKey);
  if (node.kind == LevelNodeKind::ExpressionRamp && !node.rampEnd) {
    const char* directionKey = node.shape == LevelNodeShape::RampUp      ? "level.page.direction.up"
                               : node.shape == LevelNodeShape::RampDown ? "level.page.direction.down"
                                                                        : "level.page.direction.flat";
    name += QStringLiteral(" (") + tr(directionKey) + QStringLiteral(")");
  }
  lines << name;
  lines << tr("level.page.values", {{"tick", std::to_string(node.tick)},
                                    {"level", std::to_string(node.effective)},
                                    {"volume", std::to_string(node.volume)},
                                    {"expression", std::to_string(node.expression)}});
  if (node.kind == LevelNodeKind::ExpressionRamp || node.kind == LevelNodeKind::FadeCut) {
    lines << tr("level.page.ramp", {{"target", std::to_string(node.targetExpression)},
                                    {"length", std::to_string(node.lengthTicks)}});
    if (node.kind == LevelNodeKind::FadeCut) {
      // How far the fragment got, from the ramp start it belongs to; the length above is what it was GIVEN.
      int startTick = node.tick;
      for (int i = selectedLevelNode_ - 1; i >= 0; --i) {
        if (levelNodes_[static_cast<std::size_t>(i)].kind == LevelNodeKind::ExpressionRamp &&
            !levelNodes_[static_cast<std::size_t>(i)].rampEnd) {
          startTick = levelNodes_[static_cast<std::size_t>(i)].tick;
          break;
        }
      }
      lines << tr("level.page.cutRun", {{"elapsed", std::to_string(std::max(0, node.tick - startTick))},
                                        {"length", std::to_string(node.lengthTicks)}});
    }
  }
  if (node.program != 0) {
    lines << tr("level.page.program", {{"count", std::to_string(node.programLength)}});
  }
  // WHERE IT CAME FROM: the canonical opcode and byte, or the honest "derived".
  if (node.offset != 0xFFFFFFFFu && info.opcode != 0) {
    lines << tr("level.page.source", {{"opcode", QStringLiteral("%1").arg(info.opcode, 2, 16, QLatin1Char('0')).toUpper().toStdString()},
                                      {"name", std::string(info.opcodeName)},
                                      {"offset", QStringLiteral("%1").arg(node.offset, 0, 16).toUpper().toStdString()}});
  } else {
    lines << tr("level.page.derivedSource");
  }
  lines << tr(info.explainKey);
  // WHAT IT BECOMES FOR THE RUNNING WRITER (docs/91 §4): a native PS1 event, a converted SNES command, ff4's
  // write-or-drop fade rule, or "no event of its own" for a derived knot.
  const akseq::edit::LevelExportOutcome outcome =
      akseq::edit::levelExportOutcome(node.kind, levelTargetFamily_);
  const char* exportKey = "level.page.export.native";
  switch (outcome) {
    case akseq::edit::LevelExportOutcome::Native:
      exportKey = "level.page.export.native";
      break;
    case akseq::edit::LevelExportOutcome::Baked:
      exportKey = "level.page.export.baked";
      break;
    case akseq::edit::LevelExportOutcome::BakedOrDropped:
      exportKey = "level.page.export.bakedOrDropped";
      break;
    case akseq::edit::LevelExportOutcome::Dropped:
      exportKey = "level.page.export.dropped";
      break;
    case akseq::edit::LevelExportOutcome::DerivedOnly:
      exportKey = "level.page.export.derived";
      break;
  }
  lines << tr(exportKey, {{"driver", levelTargetDriver_.toStdString()}});
  return lines.join(QStringLiteral("\n"));
}

void LaneCanvas::paintLevelPane(QPainter& p) {
  if (levelNodes_.empty()) return;
  // LEAVE THE RIGHT-HAND GUIDE NUMBERS THEIR COLUMN: paintLane writes 127/64/0 right-aligned in this same
  // gutter, so the pane's text stops short of them instead of running underneath.
  const int paneW = originX_ - metrics::kPad * 2 - 30;
  if (paneW <= 40) return;
  const int top = kHeaderHeight + 2;
  const int bottom = height() - metrics::kPad;
  if (bottom <= top) return;
  p.save();
  p.setClipRect(QRect(0, top, originX_, bottom - top));
  int y = top;
  p.setFont(theme_.uiFont(-3, true));
  p.setPen(theme_.textDim);
  p.drawText(QRect(metrics::kPad, y, paneW, 12), Qt::AlignLeft | Qt::AlignVCenter,
             QString::fromStdString(akseq::loc::tr("level.page.title")));
  y += 13;
  // THE PROVENANCE THIS MODEL ACTUALLY KEEPS (docs/91 §3): a Super Famicom/NES origin, never a per-event source
  // command. Lane-level, so it belongs above the selected node's story; absent for an AKAO song.
  p.setFont(theme_.uiFont(-3));
  p.setPen(theme_.textFaint);
  if (seq_ != nullptr && akseq::edit::sequenceCameFromSnesDriver(*seq_)) {
    p.drawText(QRect(metrics::kPad, y, paneW, 22), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
               QString::fromStdString(akseq::loc::tr("level.page.provenance.snes")));
    y += 22;
  } else if (seq_ != nullptr && seq_->driver == akseq::codec::akao::SourceDriver::Nes) {
    p.drawText(QRect(metrics::kPad, y, paneW, 18), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
               QString::fromStdString(akseq::loc::tr("level.page.provenance.nes")));
    y += 18;
  }
  p.setPen(theme_.border);
  p.drawLine(metrics::kPad, y, metrics::kPad + paneW, y);
  y += 4;
  // THE STORY. Small font because the ribbon's rack pane is short; every sentence is a catalogue key, so en and
  // ja say the same thing. The page header carries the counts, so the pane starts with the selected node.
  p.setPen(theme_.textPrimary);
  p.setFont(theme_.uiFont(-3));
  p.drawText(QRect(metrics::kPad, y, paneW, bottom - y), Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
             selectedLevelNodeText());
  p.restore();
}

QString LaneCanvas::levelNodeReport() const {
  if (kind_ != EffectKind::Volume || levelNodes_.empty()) return QString();
  using akseq::edit::LevelNodeKind;
  int volumeSets = 0;
  int expressionSets = 0;
  int ramps = 0;
  int derived = 0;
  int programs = 0;
  for (const akseq::edit::LevelNode& node : levelNodes_) {
    switch (node.kind) {
      case LevelNodeKind::VolumeSet:
        ++volumeSets;
        break;
      case LevelNodeKind::ExpressionSet:
        ++expressionSets;
        break;
      case LevelNodeKind::ExpressionRamp:
        if (!node.rampEnd) ++ramps;
        break;
      case LevelNodeKind::DefaultLevel:
      case LevelNodeKind::FadeCut:
        ++derived;
        break;
      case LevelNodeKind::Count:
        break;
    }
    programs = std::max(programs, node.program);
  }
  return QStringLiteral(
             "nodes=%1 volumeSets=%2 expressionSets=%3 ramps=%4 derived=%5 programs=%6 selected=%7 "
             "paneChars=%8")
      .arg(static_cast<int>(levelNodes_.size()))
      .arg(volumeSets)
      .arg(expressionSets)
      .arg(ramps)
      .arg(derived)
      .arg(programs)
      .arg(selectedLevelNode_)
      // The left pane's RENDERED text length: a page that draws glyphs but no explanation would pass every
      // count above, so the readback includes the pane's own story (it resolves the selected node each call).
      .arg(selectedLevelNodeText().size());
}

void LaneCanvas::selectLevelNodeAt(const QPoint& pos) {
  if (kind_ != EffectKind::Volume || levelNodes_.empty()) return;
  const QRect band = effectBandRect();
  if (pos.x() < band.left() - 8 || pos.x() > band.right() + 8) return;
  int best = -1;
  long long bestDistance = 18LL * 18LL;  // a node is a small mark; 18 px is "on it" on both axes
  for (std::size_t i = 0; i < levelNodes_.size(); ++i) {
    const int x = xForTick(levelNodes_[i].tick);
    const int y = yForLevel(levelNodes_[i].effective, band);
    const long long dx = x - pos.x();
    const long long dy = y - pos.y();
    const long long distance = dx * dx + dy * dy;
    if (distance <= bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  if (best >= 0 && best != selectedLevelNode_) {
    selectedLevelNode_ = best;
    update();
  }
}

void LaneCanvas::mousePressEvent(QMouseEvent* event) {
  if (page_ != 0 && kind_ == EffectKind::Volume) {
    selectLevelNodeAt(event->position().toPoint());
    return;
  }
  // THE MODULATION PAGES' SAME GESTURE: click a typed node and the left pane explains it (docs/93).
  if (page_ != 0 && akseq::edit::tabHasEffectNodes(kind_)) {
    selectEffectNodeAt(event->position().toPoint());
    update();
    return;
  }
  QWidget::mousePressEvent(event);
}

void LaneCanvas::paintEvent(QPaintEvent* event) {
  QElapsedTimer timer;
  timer.start();

  QPainter p(this);
  p.fillRect(event->rect(), theme_.paneBg);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::TextAntialiasing, true);
  p.setFont(theme_.uiFont(-1));

  // The "nothing here" states are distinguished, because they mean different things: no track chosen is a
  // UI state, and a track that uses no effects is a fact about the song.
  if (seq_ == nullptr) {
    p.setPen(theme_.textFaint);
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.nothing.loaded")));
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  // PAGE 1: DEDICATED FULL-HEIGHT TEMPO TAB
  if (page_ == 1) {
    const int viewW = width();
    const int bandW = std::max(1, viewW - originX_);

    // Value header strip at the top:
    p.setPen(theme_.textDim);
    p.drawText(QRect(metrics::kPad, 0, std::max(40, originX_ - metrics::kPad * 2), kHeaderHeight),
               Qt::AlignLeft | Qt::AlignVCenter,
               QString::fromStdString(akseq::loc::tr("rack.tempo")));
    p.setPen(theme_.textPrimary);
    p.drawText(QRect(originX_, 0, bandW - metrics::kPad, kHeaderHeight),
               Qt::AlignLeft | Qt::AlignVCenter, pageValues());

    // Full-height band spanning the vertical pane:
    const int bandTop = kHeaderHeight;
    const int bandH = std::max(60, height() - bandTop - kPlotPad);
    const QRect band(originX_, bandTop, bandW, bandH);

    paintFullTempoPage(p, band);

    p.setPen(theme_.border);
    p.drawLine(originX_ - 1, 0, originX_ - 1, height());

    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  // PAGE 3: DEDICATED FULL-HEIGHT MARKERS TAB
  if (page_ == 3) {
    paintMarkersPage(p);
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  if (track_ < 0) {
    p.setPen(theme_.textFaint);
    p.drawText(rect(), Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("status.track.none")));
    // A SONG IS LOADED EVEN IF NO TRACK IS CHOSEN, and the tempo map is the song's, so the band still
    // draws under the "select a track" sentence.
    if (!tempo_.empty()) paintTempoBand(p);
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }
  if (lanes_.empty()) {
    p.setPen(theme_.textFaint);
    // Two different statements, and they must not be collapsed into one blank band: a track that touches no
    // effects at all, versus an effect that is inserted but has written no breakpoints yet.
    const QString none =
        page_ == 0
            ? QString::fromStdString(
                  akseq::loc::tr("lanes.none", {{"track", std::to_string(track_ + 1)}}))
            : QString::fromStdString(akseq::loc::tr("rack.no.values",
                                                    {{"effect", effectName(kind_).toStdString()}}));
    // THE MESSAGE DOES NOT OWN THE WHOLE PAGE on Main: the tempo map below still draws, because a track
    // that touches no effects is still a track in a song that has a tempo. The message is centred in the
    // room above the band rather than across the whole widget.
    if (page_ == 0 && !tempo_.empty()) {
      const QRect above(0, 0, width(), height() - kTempoHeight);
      p.drawText(above, Qt::AlignCenter, none);
      paintTempoBand(p);
    } else {
      p.drawText(rect(), Qt::AlignCenter, none);
    }
    lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
    return;
  }

  const int viewW = width();
  // THE TEMPO MAP'S ROOM IS RESERVED FIRST, on the Main page: the lanes stop above it, so the band is
  // visible however many effects the track has. "Devote some vertical room for the tempo map" — the user's
  // own ask — is exactly this: the lanes' space ends where the band begins.
  const int tempoTop = page_ == 0 && !tempo_.empty() ? height() - kTempoHeight : height();
  int y = (page_ == 0) ? 0 : kHeaderHeight;
  for (const auto& lane : lanes_) {
    // MAIN stacks lanes at kLaneHeight x the rack's vertical zoom. A PER-EFFECT TAB has ONE band, and
    // `effectBandRect` is the single statement of its zoom-aware geometry (full pane at zoom 1).
    const int bandH = std::clamp(static_cast<int>(std::lround(kLaneHeight * verticalZoom_)), 18, 220);
    const int bandW = std::max(1, viewW - originX_);
    const QRect band = page_ == 0 ? QRect(originX_, y, bandW, bandH) : effectBandRect();
    if (page_ == 0 && y + bandH > tempoTop) break;  // the tempo band owns the bottom of the page
    if (band.top() > height()) break;

    paintLane(p, lane, band);
    if (page_ != 0 && lane.kind == EffectKind::Volume) {
      paintLevelNodes(p, band);
    } else if (page_ != 0 && lane.kind == EffectKind::Adsr) {
      // THE ADSR COMMAND RAIL: no curve (the fields are independent registers), one typed glyph per
      // command. paintLane has already drawn the band, grid and axis labels.
      paintEffectNodes(p, band);
    } else if (page_ != 0 && akseq::edit::tabHasEffectNodes(lane.kind)) {
      // The LFO REGION first (it is a band behind the curve), then the typed glyphs on top of the curve.
      paintLfoScopes(p, band);
      paintEffectNodes(p, band);
    }
    // THE VALUE STRIP IS DRAWN LAST, on its own opaque background, on a per-effect page. At a vertical zoom
    // above 1 the band is taller than the pane and its top slides under the header row; drawn first, the
    // band painted over the counts, so the strip vanished exactly while the user was adjusting the view.
    if (page_ != 0) {
      p.fillRect(QRect(0, 0, width(), kHeaderHeight), theme_.paneBg);
      p.setPen(theme_.textDim);
      p.drawText(QRect(metrics::kPad, 0, std::max(40, originX_ - metrics::kPad * 2), kHeaderHeight),
                 Qt::AlignLeft | Qt::AlignVCenter, effectName(lane.kind));
      p.setPen(theme_.textPrimary);
      p.drawText(QRect(originX_, 0, bandW - metrics::kPad, kHeaderHeight),
                 Qt::AlignLeft | Qt::AlignVCenter, valuesText(lane));
      p.setPen(theme_.border);
      p.drawLine(0, kHeaderHeight - 1, width(), kHeaderHeight - 1);
    }
    y += bandH + kLaneGap;
  }

  // THE PER-EFFECT PAGE'S LEFT PANE: the kinds on this lane and the selected node's story, in the label
  // column a per-effect page leaves free. Drawn before the column's own edge so the border sits on top of it.
  if (page_ != 0 && kind_ == EffectKind::Volume) {
    paintLevelPane(p);
  } else if (page_ != 0 && akseq::edit::tabHasEffectNodes(kind_)) {
    paintEffectPane(p);
  }

  // The label column's right edge, drawn last so no lane paints over it.
  p.setPen(theme_.border);
  p.drawLine(originX_ - 1, 0, originX_ - 1, height());

  // ---- THE TEMPO MAP, pinned to the Main page's bottom ------------------------------------------
  //
  // A STEP PLOT, because that is what a tempo map is: the speed holds at one value, then it changes. The
  // y scale spans the song's own BPM range — a song at a single tempo draws one centred line at that
  // tempo rather than a flat line at an arbitrary edge.
  if (page_ == 0 && !tempo_.empty()) {
    paintTempoBand(p);
  }

  lastPaintMs_ = static_cast<double>(timer.nsecsElapsed()) / 1.0e6;
}

// The band itself, shared by the normal paint and the no-lanes paint: one drawing of the tempo map,
// whichever message shares the page with it.
void LaneCanvas::paintTempoBand(QPainter& p) {
  const int tempoTop = height() - kTempoHeight;
  const int viewW = width();
  {
    const int bandW = std::max(1, viewW - originX_);
    const QRect band(originX_, tempoTop, bandW, kTempoHeight);
    p.fillRect(band, theme_.windowBg);
    p.setPen(theme_.border);
    p.drawLine(band.left(), band.top(), band.right(), band.top());

    // The label column: the band's name at the top and the range it is drawn at at the bottom, so the
    // plot is readable without hovering and the two texts do not overlap. "Tempo" from the catalog, like
    // every band label.
    p.setPen(theme_.textDim);
    p.drawText(QRect(metrics::kPad, tempoTop + 2, std::max(40, originX_ - metrics::kPad * 2),
                     kTempoHeight - 4),
               Qt::AlignLeft | Qt::AlignTop,
               QString::fromStdString(akseq::loc::tr("rack.tempo")));
    p.setPen(theme_.textFaint);
    p.drawText(QRect(metrics::kPad, tempoTop + 2, std::max(40, originX_ - metrics::kPad * 2),
                     kTempoHeight - 4),
               Qt::AlignLeft | Qt::AlignBottom,
               QStringLiteral("%1-%2").arg(static_cast<int>(tempoMin_ + 0.5))
                   .arg(static_cast<int>(tempoMax_ + 0.5)));

    // The steps. The y scale pads by a tenth of the range so the first and last steps do not sit ON the
    // band's edges; a flat map (min == max) is drawn as one CENTRED line, not a line glued to the bottom
    // by a zero fraction.
    const bool flat = tempoMax_ - tempoMin_ < 0.05;
    const double span = flat ? 1.0 : (tempoMax_ - tempoMin_);
    const int plotTop = band.top() + 4;
    const int plotBottom = band.bottom() - 3;
    const int plotH = std::max(1, plotBottom - plotTop);
    const auto yForBpm = [&](double bpm) {
      if (flat) return (plotTop + plotBottom) / 2;
      const double f = std::clamp((bpm - tempoMin_) / span, 0.0, 1.0);
      return plotBottom - static_cast<int>(std::lround(f * plotH));
    };
    p.setClipRect(band.adjusted(0, 1, 0, 0));
    p.setPen(QPen(theme_.accentHover, 1.6));
    p.setBrush(Qt::NoBrush);
    std::int32_t lastTick = 0;  // the song's own end, so the final tempo holds to the right edge
    for (const auto& track : seq_->tracks) lastTick = std::max(lastTick, track.endTick);

    // Draw tempo map as pure HOLD / JUMP node interpolation (never diagonal lines):
    // The BPM holds horizontally, then jumps vertically at each tempo change.
    QPainterPath steps;
    int prevX = -1;
    int prevPy = -1;

    for (const TempoPoint& point : tempo_) {
      const int x = xForTick(point.first);
      const int py = yForBpm(point.second);
      if (prevX < 0) {
        steps.moveTo(x, py);
      } else {
        // HOLD at the previous BPM horizontally until this tick:
        steps.lineTo(x, prevPy);
        // JUMP vertically to the new BPM:
        if (py != prevPy) {
          steps.lineTo(x, py);
        }
      }
      prevX = x;
      prevPy = py;
    }
    if (prevX >= 0) {
      // Hold at final BPM horizontally to end of song:
      steps.lineTo(xForTick(lastTick), prevPy);
    }
    p.setPen(QPen(theme_.accentHover, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(steps);
    p.setPen(Qt::NoPen);
    p.setBrush(theme_.accent);
    for (const TempoPoint& point : tempo_) {
      p.drawEllipse(QPointF(xForTick(point.first), yForBpm(point.second)), 2.5, 2.5);
    }
    p.setClipRect(QRect(), Qt::NoClip);
  }
}

void LaneCanvas::paintFullTempoPage(QPainter& p, const QRect& band) {
  p.fillRect(band, theme_.windowBg);
  p.setPen(theme_.border);
  p.drawLine(band.left(), band.top(), band.right(), band.top());

  // Vertical measure grid lines:
  for (std::int32_t measureTick : measureTicks_) {
    const int x = xForTick(measureTick);
    if (x < band.left() + 1 || x > band.right()) continue;
    p.setPen(theme_.gridLine);
    p.drawLine(x, band.top() + 1, x, band.bottom());
  }

  const bool flat = tempoMax_ - tempoMin_ < 0.05;
  const double span = flat ? 1.0 : (tempoMax_ - tempoMin_);
  const int plotTop = band.top() + kPlotPad;
  const int plotBottom = band.bottom() - kPlotPad;
  const int plotH = std::max(1, plotBottom - plotTop);

  // BPM guide labels in the left column (outside the envelope pane):
  p.setFont(theme_.uiFont(-3, true));
  p.setPen(theme_.textFaint);
  const int leftGutterW = originX_ - metrics::kPad * 2;
  p.drawText(QRect(metrics::kPad, plotTop - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
             QStringLiteral("%1 BPM").arg(static_cast<int>(tempoMax_ + 0.5)));
  if (!flat) {
    p.drawText(QRect(metrics::kPad, (plotTop + plotBottom) / 2 - 7, leftGutterW, 14),
               Qt::AlignRight | Qt::AlignVCenter,
               QStringLiteral("%1 BPM").arg(static_cast<int>((tempoMin_ + tempoMax_) / 2.0 + 0.5)));
  }
  p.drawText(QRect(metrics::kPad, plotBottom - 7, leftGutterW, 14), Qt::AlignRight | Qt::AlignVCenter,
             QStringLiteral("%1 BPM").arg(static_cast<int>(tempoMin_ + 0.5)));
  p.setFont(theme_.uiFont(-1));

  const auto yForBpm = [&](double bpm) {
    if (flat) return (plotTop + plotBottom) / 2;
    const double f = std::clamp((bpm - tempoMin_) / span, 0.0, 1.0);
    return plotBottom - static_cast<int>(std::lround(f * plotH));
  };

  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));

  // Centre reference guide:
  p.setPen(theme_.rowLine);
  p.drawLine(band.left() + 1, (plotTop + plotBottom) / 2, band.right() - 1, (plotTop + plotBottom) / 2);

  std::int32_t lastTick = 0;
  if (seq_ != nullptr) {
    for (const auto& trk : seq_->tracks) lastTick = std::max(lastTick, trk.endTick);
  }

  // Draw tempo step plot with bottom fill:
  QPainterPath steps;
  QPainterPath fillPath;
  int prevX = -1;
  int prevPy = -1;

  for (const TempoPoint& point : tempo_) {
    const int x = xForTick(point.first);
    const int py = yForBpm(point.second);
    if (prevX < 0) {
      steps.moveTo(x, py);
      fillPath.moveTo(x, plotBottom);
      fillPath.lineTo(x, py);
    } else {
      steps.lineTo(x, prevPy);
      fillPath.lineTo(x, prevPy);
      if (py != prevPy) {
        steps.lineTo(x, py);
        fillPath.lineTo(x, py);
      }
    }
    prevX = x;
    prevPy = py;
  }

  const int endX = xForTick(lastTick);
  if (prevX >= 0 && endX > prevX) {
    steps.lineTo(endX, prevPy);
    fillPath.lineTo(endX, prevPy);
    fillPath.lineTo(endX, plotBottom);
    fillPath.closeSubpath();
  } else if (prevX >= 0) {
    fillPath.lineTo(prevX, plotBottom);
    fillPath.closeSubpath();
  }

  QColor fill = theme_.accent;
  fill.setAlpha(46);
  p.setPen(Qt::NoPen);
  p.setBrush(fill);
  p.drawPath(fillPath);

  p.setPen(QPen(theme_.accentHover, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.setBrush(Qt::NoBrush);
  p.drawPath(steps);

  p.setPen(QPen(theme_.windowBg, 1.0));
  p.setBrush(theme_.accent);
  for (const TempoPoint& point : tempo_) {
    p.drawEllipse(QPointF(xForTick(point.first), yForBpm(point.second)), 3.0, 3.0);
  }

  p.restore();
}

void LaneCanvas::paintMarkersPage(QPainter& p) {
  const int viewW = width();
  const int bandW = std::max(1, viewW - originX_);

  // Header strip
  p.setPen(theme_.textDim);
  p.drawText(QRect(metrics::kPad, 0, std::max(40, originX_ - metrics::kPad * 2), kHeaderHeight),
             Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("Markers"));

  const int markerCount = (seq_ != nullptr) ? static_cast<int>(seq_->markers.size()) : 0;
  p.setPen(theme_.textPrimary);
  p.drawText(QRect(originX_, 0, bandW - metrics::kPad, kHeaderHeight),
             Qt::AlignLeft | Qt::AlignVCenter,
             markerCount > 0 ? QStringLiteral("%1 timeline marker(s)").arg(markerCount)
                             : QStringLiteral("No timeline markers in this sequence"));

  p.setPen(theme_.border);
  p.drawLine(originX_ - 1, 0, originX_ - 1, height());

  const QRect band(originX_, kHeaderHeight, bandW, std::max(60, height() - kHeaderHeight - kPlotPad));
  p.fillRect(band, theme_.windowBg);
  p.setPen(theme_.border);
  p.drawLine(band.left(), band.top(), band.right(), band.top());

  // Vertical measure grid lines:
  for (std::int32_t measureTick : measureTicks_) {
    const int x = xForTick(measureTick);
    if (x < band.left() + 1 || x > band.right()) continue;
    p.setPen(theme_.gridLine);
    p.drawLine(x, band.top() + 1, x, band.bottom());
  }

  if (seq_ == nullptr || seq_->markers.empty()) {
    p.setPen(theme_.textFaint);
    p.drawText(band, Qt::AlignCenter, QStringLiteral("No timeline markers in this sequence"));
    return;
  }

  p.save();
  p.setClipRect(band.adjusted(1, 1, -1, -1));

  int rowY = band.top() + 16;
  const int badgeH = 22;
  QFont markerFont = p.font();
  markerFont.setPixelSize(10);
  p.setFont(markerFont);

  for (const auto& marker : seq_->markers) {
    const int x = xForTick(marker.tick);
    if (x >= band.left() && x <= band.right()) {
      p.setPen(QPen(theme_.accent, 1.5, Qt::DashLine));
      p.drawLine(x, band.top(), x, band.bottom());
    }

    const QString name = QString::fromStdString(marker.name);
    const QString desc = QString::fromStdString(marker.description);
    const QString label = desc.isEmpty()
                              ? QStringLiteral("%1 (tick %2)").arg(name).arg(marker.tick)
                              : QStringLiteral("%1: %2 (tick %3)").arg(name).arg(desc).arg(marker.tick);

    const int textW = p.fontMetrics().horizontalAdvance(label);
    const int badgeX = std::max(band.left() + 4, x);
    const QRect badgeRect(badgeX, rowY, textW + 12, badgeH);

    p.fillRect(badgeRect, theme_.accent.darker(160));
    p.setPen(theme_.accent);
    p.drawRect(badgeRect);
    p.setPen(theme_.textPrimary);
    p.drawText(badgeRect, Qt::AlignCenter, label);

    rowY += badgeH + 8;
    if (rowY + badgeH > band.bottom() - 8) {
      rowY = band.top() + 16;
    }
  }

  p.restore();
}

// -------------------------------------------------------------------------------------------------
// RackTabBar — tabs with each effect's distinctive colour (Main + per-effect tabs).
// -------------------------------------------------------------------------------------------------
class RackTabBar : public QTabBar {
 public:
  explicit RackTabBar(QWidget* parent = nullptr) : QTabBar(parent) {
    setMouseTracking(true);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  void setKinds(const std::vector<EffectKind>& kinds) {
    kinds_ = kinds;
    update();
  }

  [[nodiscard]] QSize tabSizeHint(int index) const override {
    QFont tabFont = font();
    tabFont.setPixelSize(8);
    tabFont.setBold(true);
    QFontMetrics fm(tabFont);
    const int textW = fm.horizontalAdvance(tabText(index));
    return QSize(textW + 18, 20);
  }

  [[nodiscard]] QSize minimumTabSizeHint(int index) const override {
    return tabSizeHint(index);
  }

 protected:
  void paintEvent(QPaintEvent* /*event*/) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    QFont tabFont = font();
    tabFont.setPixelSize(8);
    tabFont.setBold(true);
    p.setFont(tabFont);

    const int cur = currentIndex();
    const QPoint mousePos = mapFromGlobal(QCursor::pos());

    for (int i = 0; i < count(); ++i) {
      const QRect r = tabRect(i);
      if (!r.isValid() || r.isEmpty()) continue;

      const bool selected = (i == cur);
      const bool hovered = r.contains(mousePos) && !selected;

      QColor col;
      if (i == 0) {
        col = theme_.accent;
      } else if (i == 1) {
        col = theme_.accentHover;
      } else if (i == 2) {
        col = theme_.effectVibrato;
      } else if (i - 3 < static_cast<int>(kinds_.size())) {
        col = theme_.effectColour(kinds_[i - 3], Theme::EffectSegmentType::Set);
      } else {
        col = theme_.effectUnknown;
      }

      const QRect fillRect = r.adjusted(1, 2, -1, -2);
      if (selected) {
        p.setPen(QPen(col, 1.2));
        QColor bg = col;
        bg.setAlpha(55);
        p.setBrush(bg);
        p.drawRoundedRect(fillRect, 2.5, 2.5);

        // Top accent indicator bar in the effect color
        p.fillRect(QRect(fillRect.left() + 2, fillRect.top(), fillRect.width() - 4, 2), col);

        p.setPen(theme_.textPrimary);
        p.drawText(fillRect, Qt::AlignCenter, tabText(i));
      } else {
        p.setPen(hovered ? theme_.borderStrong : theme_.border);
        p.setBrush(hovered ? theme_.controlBgHover : theme_.windowBg);
        p.drawRoundedRect(fillRect, 2.0, 2.0);

        // Top accent indicator bar in the effect color
        p.fillRect(QRect(fillRect.left() + 3, fillRect.top(), fillRect.width() - 6, 2), col);

        // Label in the effect color
        p.setPen(hovered ? theme_.textPrimary : col);
        p.drawText(fillRect.adjusted(0, 1, 0, 0), Qt::AlignCenter, tabText(i));
      }
    }
  }

 private:
  Theme theme_ = Theme::dark();
  std::vector<EffectKind> kinds_;
};

// -------------------------------------------------------------------------------------------------
// EffectRackView
// -------------------------------------------------------------------------------------------------

EffectRackView::EffectRackView(QWidget* parent) : QWidget(parent) {
  // CONTENT ABOVE, TAB BAR LAST — so "tabs at the bottom" is a LAYOUT fact rather than a paint offset that
  // can drift away from the bottom.
  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  stack_ = new QStackedWidget(this);
  layout->addWidget(stack_, 1);

  tabs_ = new RackTabBar(this);
  tabs_->setExpanding(false);
  tabs_->setDrawBase(false);
  tabs_->setUsesScrollButtons(true);

  // Bottom row contains the tab strip and the Cakewalk zoom widget.
  auto* bottomRow = new QWidget(this);
  auto* bottomLayout = new QHBoxLayout(bottomRow);
  bottomLayout->setContentsMargins(4, 1, 4, 1);
  bottomLayout->setSpacing(4);
  bottomLayout->addWidget(tabs_, 1);

  vZoomWidget_ = new CakewalkZoomWidget(Qt::Horizontal, bottomRow);
  vZoomWidget_->setTheme(theme_);
  vZoomWidget_->setZoomRange(0.5, 3.0);
  vZoomWidget_->setZoomQuery([this]() { return verticalZoom_; });
  vZoomWidget_->setZoomStep([this](bool zoomIn) {
    setVerticalZoom(zoomIn ? verticalZoom_ * 1.25 : verticalZoom_ / 1.25);
  });
  vZoomWidget_->setZoomContinuous([this](double z) {
    setVerticalZoom(z);
  });
  bottomLayout->addWidget(vZoomWidget_);

  layout->addWidget(bottomRow, 0);

  connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
    if (stack_ != nullptr) stack_->setCurrentIndex(index);
    emit tabChanged(index);
  });

  rebuildTabs();
}

void EffectRackView::setTheme(const Theme& theme) {
  theme_ = theme;
  auto* rackTabs = static_cast<RackTabBar*>(tabs_);
  if (rackTabs != nullptr) {
    rackTabs->setTheme(theme_);
  }
  if (vZoomWidget_ != nullptr) {
    vZoomWidget_->setTheme(theme_);
  }
  applyTheme();
}

void EffectRackView::applyTheme() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setTheme(theme_);
  }
}

void EffectRackView::setSequence(const akseq::codec::akao::Sequence* seq) {
  seq_ = seq;
  applySequence();
}

void EffectRackView::applySequence() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setModel(seq_, track_);
  }
  update();
}

void EffectRackView::setTrack(int track) {
  if (track_ == track) return;
  track_ = track;
  // THE TABS FOLLOW THE TRACK. Which effects are inserted is a fact about the selected channel, so a tab
  // list that did not follow the selection would offer a tab for an effect this track does not use.
  rebuildTabs();
}

void EffectRackView::applyTrack() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setModel(seq_, track_);
  }
}

void EffectRackView::setVerticalZoom(double factor) {
  const double clamped = std::clamp(factor, 0.4, 4.0);
  if (clamped == verticalZoom_) return;
  verticalZoom_ = clamped;
  // EVERY page, including ones created later: `rebuildTabs` reads `verticalZoom_`, so a tab added after a
  // zoom opens at the zoom rather than at the default.
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setVerticalZoom(verticalZoom_);
  }
  if (vZoomWidget_ != nullptr) vZoomWidget_->update();
  update();
}

void EffectRackView::setTimeline(int originX, double pixelsPerTick, int scrollX) {
  originX_ = originX;
  pixelsPerTick_ = pixelsPerTick;
  scrollX_ = scrollX;
  applyTimeline();
}

void EffectRackView::applyTimeline() {
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setTimeline(originX_, pixelsPerTick_, scrollX_);
  }
}

void EffectRackView::setTabs(const std::vector<EffectKind>& kinds) {
  kinds_ = kinds;
  rebuildTabs();
}

void EffectRackView::setLevelTarget(akseq::edit::LevelTargetFamily family,
                                    const QString& driverLabel) {
  if (levelTargetFamily_ == family && levelTargetDriver_ == driverLabel) return;
  levelTargetFamily_ = family;
  levelTargetDriver_ = driverLabel;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setLevelTarget(family, driverLabel);
  }
  update();
}

void EffectRackView::setDriverTempoRange(double minBpm, double maxBpm) {
  if (driverTempoMin_ == minBpm && driverTempoMax_ == maxBpm) return;
  driverTempoMin_ = minBpm;
  driverTempoMax_ = maxBpm;
  for (LaneCanvas* page : pages_) {
    if (page != nullptr) page->setDriverTempoRange(minBpm, maxBpm);
  }
  update();
}

QString EffectRackView::pageLevelNodeReport(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[index] == nullptr) return QString();
  return pages_[index]->levelNodeReport();
}

QString EffectRackView::pageEffectNodeReport(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size()) || pages_[index] == nullptr) return QString();
  return pages_[index]->effectNodeReport();
}

void EffectRackView::setEffectNameFamily(akseq::edit::EffectNameFamily family) {
  if (effectNameFamily_ == family) return;
  effectNameFamily_ = family;
  // The tab strip AND the pages carry the name, so they change together: a tab reading "Reverb" over a page
  // headed "Echo" is exactly the split this function exists to prevent. `rebuildTabs` recreates both from
  // the stored family and keeps the current page.
  rebuildTabs();
}

void EffectRackView::rebuildTabs() {
  const int keep = currentTab();

  // Tear the pages and the tabs down together, so the two lists cannot disagree about which effect a page
  // belongs to even for one frame.
  const QSignalBlocker block(tabs_);
  while (tabs_->count() > 0) tabs_->removeTab(0);
  for (LaneCanvas* page : pages_) {
    stack_->removeWidget(page);
    page->deleteLater();
  }
  pages_.clear();

  // PAGE 0 IS "Main": every effect the selected track touches, each on its own lane.
  tabs_->addTab(QString::fromStdString(akseq::loc::tr("fx.tab.main")));
  auto* main = new LaneCanvas(0, stack_);
  main->setTheme(theme_);
  main->setEffectNameFamily(effectNameFamily_);
  main->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
  main->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
  main->setModel(seq_, track_);
  main->setVerticalZoom(verticalZoom_);
  main->setTimeline(originX_, pixelsPerTick_, scrollX_);
  stack_->addWidget(main);
  pages_.push_back(main);

  // PAGE 1 IS "Tempo": dedicated full-height tempo envelope tab.
  tabs_->addTab(QString::fromStdString(akseq::loc::tr("rack.tempo")));
  auto* tempoPage = new LaneCanvas(1, stack_);
  tempoPage->setTheme(theme_);
  tempoPage->setEffectNameFamily(effectNameFamily_);
  tempoPage->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
  tempoPage->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
  tempoPage->setModel(seq_, track_);
  tempoPage->setVerticalZoom(verticalZoom_);
  tempoPage->setTimeline(originX_, pixelsPerTick_, scrollX_);
  stack_->addWidget(tempoPage);
  pages_.push_back(tempoPage);

  // PAGE 2 IS "Markers": dedicated timeline markers tab.
  tabs_->addTab(QStringLiteral("Markers"));
  auto* markerPage = new LaneCanvas(3, stack_);
  markerPage->setTheme(theme_);
  markerPage->setEffectNameFamily(effectNameFamily_);
  markerPage->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
  markerPage->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
  markerPage->setModel(seq_, track_);
  markerPage->setVerticalZoom(verticalZoom_);
  markerPage->setTimeline(originX_, pixelsPerTick_, scrollX_);
  stack_->addWidget(markerPage);
  pages_.push_back(markerPage);

  // AND ONE TAB PER INSERTED EFFECT, beside Main, Tempo and Markers, in the order the shell gave.
  for (const EffectKind kind : kinds_) {
    tabs_->addTab(QString::fromLatin1(akseq::edit::effectKindName(kind, effectNameFamily_)));
    auto* page = new LaneCanvas(2, stack_);
    page->setTheme(theme_);
    page->setEffectNameFamily(effectNameFamily_);
    page->setLevelTarget(levelTargetFamily_, levelTargetDriver_);
    page->setDriverTempoRange(driverTempoMin_, driverTempoMax_);
    page->setKind(kind);
    page->setModel(seq_, track_);
    page->setVerticalZoom(verticalZoom_);
    page->setTimeline(originX_, pixelsPerTick_, scrollX_);
    stack_->addWidget(page);
    pages_.push_back(page);
  }

  const int index = std::clamp(keep, 0, std::max(0, tabs_->count() - 1));
  tabs_->setCurrentIndex(index);
  stack_->setCurrentIndex(index);
  auto* rackTabs = static_cast<RackTabBar*>(tabs_);
  if (rackTabs != nullptr) {
    rackTabs->setKinds(kinds_);
    rackTabs->setTheme(theme_);
  }
  lastPaintMs_ = 0.0;
}

bool EffectRackView::verticalButtonsReady() const {
  if (vZoomWidget_ == nullptr) return false;
  if (!vZoomWidget_->isEnabled()) return false;
  return vZoomWidget_->parentWidget() != nullptr && vZoomWidget_->parentWidget() != tabs_;
}

double EffectRackView::verticalZoomRoundTrip() {
  if (vZoomWidget_ == nullptr) return -1.0;
  const double before = verticalZoom_;
  vZoomWidget_->triggerZoomIn();
  const double zoomedIn = verticalZoom_;
  vZoomWidget_->triggerZoomOut();
  const double back = verticalZoom_;
  vZoomWidget_->triggerZoomIn();
  vZoomWidget_->triggerZoomOut();
  (void)zoomedIn;
  return back == before ? before : -back;
}

int EffectRackView::tabCount() const { return tabs_ == nullptr ? 0 : tabs_->count(); }

int EffectRackView::currentTab() const { return tabs_ == nullptr ? 0 : tabs_->currentIndex(); }

QString EffectRackView::tabText(int index) const {
  if (tabs_ == nullptr || index < 0 || index >= tabs_->count()) return QString();
  return tabs_->tabText(index);
}

int EffectRackView::laneCount() const {
  return pages_.empty() ? 0 : pages_.front()->laneCount();
}

QString EffectRackView::pageValues(int index) const {
  if (index < 0 || index >= static_cast<int>(pages_.size())) return QString();
  return pages_[static_cast<std::size_t>(index)]->pageValues();
}

int EffectRackView::pageLaneCount(int index) const {
  if (index < 0 || index >= static_cast<std::size_t>(pages_.size())) return 0;
  return pages_[static_cast<std::size_t>(index)]->laneCount();
}

int EffectRackView::pageBandHeight(int index) const {
  if (index < 0 || index >= static_cast<std::size_t>(pages_.size()) ||
      pages_[static_cast<std::size_t>(index)] == nullptr) {
    return 0;
  }
  return pages_[static_cast<std::size_t>(index)]->levelBandHeightForCheck();
}

void EffectRackView::selectTab(int index) {
  if (tabs_ == nullptr || index < 0 || index >= tabs_->count()) return;
  tabs_->setCurrentIndex(index);
}

double EffectRackView::lastPaintMs() const {
  double worst = 0.0;
  for (const LaneCanvas* page : pages_) {
    if (page != nullptr) worst = std::max(worst, page->lastPaintMs());
  }
  return worst;
}

}  // namespace akseq::ui
