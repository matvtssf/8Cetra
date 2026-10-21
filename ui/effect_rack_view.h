// EffectRackView — the effect rack, with its tabs at the BOTTOM (docs/17, item 7 of the user's list).
//
// THE USER'S WORDS: "The effect rack should have tabs at the bottom. A 'Main' tab which allows the user to
// see all effects inserted. Each effect switch on and off will be indicated by a new effect lane in this
// view. Each effect that has been inserted will have a new tab beside the 'Main' tab at the bottom, and when
// the user goes into that tab, they will see the tab values as well as the lane envelope."
//
// So there are two kinds of page, and only two:
//   * page 0, "Main"  — one lane per effect the SELECTED TRACK actually touches, stacked, each lane a band
//                       with the effect's name in a left column. This is what ui/effect_lanes_view.cpp
//                       draws, and the drawing here follows that file's conventions deliberately: same
//                       band geometry, same centre guide, same straight segments between breakpoints, same
//                       0..127 scale, same banded panbrello fill. A lane that looked different in the two
//                       panes would be a second opinion about one curve.
//   * page N (N>=1)   — one INSERTED effect: a header strip carrying that effect's values, and the same
//                       lane drawing for that effect alone, on a band that fills the page.
//
// WHAT DECIDES WHICH TABS EXIST: `akseq::edit::effectRack()`'s `inUse`, the flag that means "this track
// touches the effect at all" (0xBC/0xBD/0xBE arm the pan LFO, 0xB4/0xB5/0xB6 arm and disarm vibrato, and
// so on). `on` is a different question — whether it is still switched on at the end of the track — and it
// does not create a tab. The list is pushed in by the shell as `setTabs`, so this view never guesses which
// effects are inserted.
//
// THE MODEL'S OWN WARNING IS RESPECTED HERE, as it is in the lanes view: a lane exists only for an effect
// the track touches, and an effect with no lane is drawn as an empty band with a "0 pts" count rather than
// as a flat line at some invented level. A track that arms vibrato with a 0xB4 and never writes a depth has
// no depth breakpoints, and saying so is the honest picture.
//
// NOT A QAbstractScrollArea, deliberately: the pane's scrolling is the shell's (see ui/shell.cpp), and a
// view that owned its own scrollbar could not be scrolled in step with the notation. The timeline geometry
// arrives through `setTimeline` and is used for every tick, so this view's ticks ARE the notation's ticks.

#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/level_nodes.h"

#include <QString>
#include <QWidget>

#include <vector>

class QPushButton;
class QStackedWidget;
class QTabBar;

namespace akseq::ui {

class CakewalkZoomWidget;

// The painting surface, defined in the .cpp beside its painting. This header only holds pointers to it, the
// way ui/envelope_pane.h holds `Knob`, so the class stays out of the interface and can be changed with the
// drawing it exists for. One class serves both kinds of page, which is what keeps their curves identical.
class LaneCanvas;

class EffectRackView : public QWidget {
  Q_OBJECT

 public:
  explicit EffectRackView(QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void setSequence(const akseq::codec::akao::Sequence* seq);
  void setTrack(int track);
  // Geometry the shell owns and pushes into every timed view. The view converts ticks with
  // `originX + (tick - scrollX) * pixelsPerTick` and nothing else.
  void setTimeline(int originX, double pixelsPerTick, int scrollX);
  // The effects shown in the per-effect tabs, in tab order starting at page 1. Empty => only "Main".
  void setTabs(const std::vector<akseq::edit::EffectKind>& kinds);
  // WHICH HARDWARE'S VOCABULARY THE EFFECT NAMES ARE IN. The running driver decides: the PS1 SPU has a
  // REVERB, the S-DSP has an ECHO (the user, 2026-10-19). Pushed by the shell from `runningDriver()`, so the
  // tab strip and the lanes cannot name the effect differently from the machine that is playing it.
  void setEffectNameFamily(akseq::edit::EffectNameFamily family);
  [[nodiscard]] akseq::edit::EffectNameFamily effectNameFamily() const noexcept { return effectNameFamily_; }
  // THE VOLUME PAGE'S EXPORT TARGET (docs/91 section 4): the running driver's AKAO version picks the
  // per-generation outcome, and its title is the word in the left pane's "export: ..." sentence.
  // Pushed by the shell from `runningDriver()` on load and on a driver change, like the effect name.
  void setLevelTarget(akseq::edit::LevelTargetFamily family, const QString& driverLabel);
  // THE VOLUME PAGE'S TYPED NODES, as a machine-readable readback for the UI self-test (empty on other
  // pages): a widget readback, so a page that lost its nodes cannot pass by recomputing them elsewhere.
  [[nodiscard]] QString pageLevelNodeReport(int index) const;
  // THE MODULATION PAGES' TYPED NODES as text (docs/93), for the headless check: node counts, selected index
  // and the rendered pane length, read back from the page's own list.
  [[nodiscard]] QString pageEffectNodeReport(int index) const;
  // THE TEMPO PAGE'S DRIVER RANGE (docs/92): the BPM span the RUNNING driver's tempo field can encode,
  // minimum to maximum. The user asked the Tempo tab to show it; the shell resolves it from
  // `runningDriver()` and pushes it here, so the tab describes the machine a session would export to.
  void setDriverTempoRange(double minBpm, double maxBpm);
  // VERTICAL zoom for THIS pane: the height of an effect lane band. Not shared, and not shareable — the three
  // panes' vertical axes are channels, semitones and effect lanes respectively.
  void setVerticalZoom(double factor);
  [[nodiscard]] double verticalZoom() const { return verticalZoom_; }
  // Whether the pair exists, is enabled, and is NOT inside a tab. Reported because a control that lives in a
  // tab disappears when another tab is selected — which is why these are in a header row — and because a
  // button with no geometry is a button nobody can press.
  [[nodiscard]] bool verticalButtonsReady() const;
  // PRESS the two buttons and report the zoom after each, so "the control is connected" is measured rather
  // than assumed. Returns the zoom after a zoom-in then a zoom-out, which must equal the starting value —
  // a pair of buttons that are wired to the same lambda, or to nothing, cannot survive that round trip.
  [[nodiscard]] double verticalZoomRoundTrip();

  [[nodiscard]] int tabCount() const;              // 3 + setTabs().size() (Main, Tempo, Markers, then effects)
  [[nodiscard]] int currentTab() const;            // 0 == Main
  [[nodiscard]] QString tabText(int index) const;  // for the headless self-test
  [[nodiscard]] int laneCount() const;             // lanes drawn on the Main page
  // The page at tab `index` (0 Main, 1 Tempo, 2 Markers, 3.. the inserted effects in `setTabs` order; the
  // indexes are tab indexes, not a "1-based effect number"): what its value strip says, and how many lanes
  // it drew. A tab that opens onto a blank page is the failure this exists to catch — "when the user goes
  // into that tab, they will see the tab values as well as the lane envelope" is a claim about CONTENT, and
  // a tab strip with the right labels proves nothing about it.
  [[nodiscard]] QString pageValues(int index) const;
  [[nodiscard]] int pageLaneCount(int index) const;
  // THE BAND HEIGHT a per-effect page actually paints at, read back from the page itself. The rack's vertical
  // zoom control must change the view - the user's "it's not zooming in and out" on the Pan tab - and a check
  // that only compares the stored zoom number would pass with a page that ignores it. 0 for Main/Tempo/Markers
  // (they do not paint a per-effect band) and for any index outside `pages_`.
  [[nodiscard]] int pageBandHeight(int index) const;
  // Select a tab, so the check can walk every page rather than only the one that happens to be showing.
  void selectTab(int index);
  [[nodiscard]] double lastPaintMs() const;

  [[nodiscard]] QStackedWidget* stackWidget() const noexcept { return stack_; }
  [[nodiscard]] QTabBar* tabBar() const noexcept { return tabs_; }

 signals:
  void tabChanged(int index);

 private:
  // Rebuild the tab bar and the stack from `kinds_`. Called only from the constructor and `setTabs`, so the
  // tab list and the pages can never disagree about which effects are inserted.
  void rebuildTabs();
  // Push one model change into every page. A page that missed one would draw a different track, or the same
  // track at a different zoom, from the page beside it.
  void applySequence();
  void applyTrack();
  void applyTimeline();
  void applyTheme();

  Theme theme_ = Theme::dark();
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  int track_ = -1;
  // The shell's timeline geometry, kept here as well as in the pages because a page created later (a new
  // effect inserted while the song is open) must be told the CURRENT geometry rather than a default.
  int originX_ = 0;
  double pixelsPerTick_ = 0.0;
  int scrollX_ = 0;
  std::vector<akseq::edit::EffectKind> kinds_;
  // The hardware family the effect NAMES follow (Reverb on PS1, Echo on SNES). Default is the model's home
  // format, so a rack that was never told still names the format's own effect rather than guessing SNES.
  akseq::edit::EffectNameFamily effectNameFamily_ = akseq::edit::EffectNameFamily::PlayStation;
  // The output target the Volume page explains its nodes against; default is the model's home format.
  akseq::edit::LevelTargetFamily levelTargetFamily_ = akseq::edit::LevelTargetFamily::PlayStation;
  QString levelTargetDriver_ = QStringLiteral("ff7");
  // The Tempo page's driver range (docs/92); ff7's range until the shell pushes the running driver's.
  double driverTempoMin_ = 20.0;
  double driverTempoMax_ = 304.82;
  QTabBar* tabs_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  // Page 0 is Main; page i+1 is kinds_[i]. Kept as a list because reaching the pages through Qt's child
  // search would need a Q_OBJECT on a class that has no signals of its own.
  std::vector<LaneCanvas*> pages_;
  // 1.0 is the lane height this pane has always used, so a window nobody has zoomed looks the same as before.
  double verticalZoom_ = 1.0;
  // The Cakewalk zoom widget on the bottom row for vertical zoom.
  CakewalkZoomWidget* vZoomWidget_ = nullptr;
  // The last paint any page did, in milliseconds. Written by the page, read by the self-test: a widget
  // that paints in 40 ms is a widget that will feel broken long before anyone can measure it by eye.
  double lastPaintMs_ = 0.0;
};

}  // namespace akseq::ui
