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
#include "snap_grid.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/hub/hub_score.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/edit/level_nodes.h"
#include "akseq/play/n64_reverb.h"
#include "akseq/codec/n64/musyx_info.h"

#include <QPointer>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QPushButton;
class QStackedWidget;
class QTabBar;
class QComboBox;
class QCheckBox;
class QDialog;
class QLabel;
class QToolButton;
class QScrollBar;

namespace akseq::ui {

class CakewalkZoomWidget;
class PianoRollView;

// ONE EDIT THE EFFECT RACK IS ASKING THE SHELL TO MAKE (2026-10-20).
//
// The rack does not own the model: its pages are built from the shell's loop-EXPANDED sequence, and an index
// into that view is not an index into the model. So a request names the event(s) by SOURCE BYTE OFFSET and the
// shell resolves them against the model, applies the core's own edit primitive and commits undo. One request can
// carry TWO offsets: a combined Volume lane point owns a 0xA3 and an 0xA8 on the same tick, and deleting the point
// means deleting both events.
//
// `operand` is a raw operand index of the event at `offsets[0]`; the text field / drop-down that produced the
// value already applied the field's mask and range (the view owns the opcode layout, the shell owns the edit).
struct RackNodeEdit {
  enum class Action : std::uint8_t {
    Move,        // move the event to `targetTick` (the shell snaps to a legal note boundary)
    Delete,      // delete the event(s)
    SetOperand,  // write `value` into operand `operand` of the event at offsets[0]
    SetOperands, // write `operands` into the event at offsets[0]
    Insert,      // insert a new event at `targetTick`
    BatchInsert, // insert multiple events in one undo step (free-draw / line tool)
    Replace      // replace the event at `offsets[0]` with `opcode`/`operands`/`mnemonic`
  };
  struct BatchPoint {
    std::int32_t targetTick = 0;
    std::uint8_t opcode = 0;
    std::vector<std::uint8_t> operands;
    std::string mnemonic;
  };
  Action action = Action::Move;
  int track = -1;
  std::vector<std::uint32_t> offsets;
  int operand = 0;
  int value = 0;
  std::int32_t targetTick = 0;
  std::uint8_t opcode = 0;
  std::vector<std::uint8_t> operands;
  std::string mnemonic;
  std::vector<BatchPoint> batch;
  // THE PAGE'S EFFECT FAMILY, for an insert on a SOURCE-BYTE document. Those models have no AKAO opcodes to
  // splice, so the shell adds the DIALECT's own command through `addSourceEffect(kind, tick)`; the opcode above
  // is only meaningful for an AKAO document (2026-11-20 input-driver audit).
  akseq::edit::EffectKind kind = akseq::edit::EffectKind::Volume;
};

struct RackLoopRegion {
  std::size_t track = 0;
  std::int32_t modelStartTick = 0;
  std::int32_t modelEndTick = 0;
  std::int32_t displayStartTick = 0;
  std::int32_t displayEndTick = 0;
  int count = 0;
  bool uncounted = false;
  int depth = 0;
  std::vector<std::pair<std::int32_t, std::int32_t>> passes;
};

using RackNodeEditHandler = std::function<bool(const RackNodeEdit&)>;

// The painting surface, defined in the .cpp beside its painting. This header only holds pointers to it, the
// way ui/envelope_pane.h holds `Knob`, so the class stays out of the interface and can be changed with the
// drawing it exists for. One class serves both kinds of page, which is what keeps their curves identical.
class LaneCanvas;
enum class PianoRollTool;

class EffectRackView : public QWidget {
  Q_OBJECT

 public:
  explicit EffectRackView(QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  // Re-word the rack's PERSISTENT widgets (header bar, snap controls, tab strip) on a live language switch.
  // The pages' own strings are resolved in their paint code and follow the next repaint; the widgets built in
  // the constructor would otherwise keep the language the process started in — the docs/21 §10.2 defect class,
  // found again for this pane by the bilingual-audit round.
  void retranslate();
  void setSequence(const akseq::codec::akao::Sequence* seq);
  // A HUB-DRIVEN SONG (2026-11-19, docs/194 §194.21): the GameCube JAI import has no AKAO effect stream, so the
  // rack reads the hub lanes instead (Volume, Pan, Vibrato, Reverb send, Pitch Wheel). Pass nullptr for an
  // AKAO-shaped document, which is every other driver.
  void setHubTrack(const akseq::hub::HubTrack* track);
  void setTrack(int track);
  // EVERY NODE GESTURE GOES THROUGH HERE (drag, right-click delete, editor field). The shell resolves the
  // offsets against the model, applies the core edit primitive, commits undo and refreshes the views; the
  // view only reports what the user asked for. Unset means the gestures are disabled (the pages still draw).
  void setNodeEditHandler(RackNodeEditHandler handler);
  // =========================================================================
  // THE PER-NOTE VELOCITY EXTENSION (docs/138 §4.6; the user's requirement 7)
  // =========================================================================
  //
  // AKAO has no velocity byte, so per-note velocity is a SIDE TABLE (`edit::NoteVelocities`) keyed by
  // (track, the note event's byte offset). The shell owns the table and pushes it here; null means "this
  // session has no velocity state", and then `effectLanes`/`effectRack` report no Velocity lane or row at
  // all — the model's own rule, and the reason an empty Velocity tab is never invented.
  //
  // A non-null table is what makes a Velocity page draw one bar per note. `setTabs` decides whether the tab
  // exists (the shell adds `EffectKind::Velocity` when its table has an entry for the selected track).
  void setNoteVelocities(const akseq::edit::NoteVelocities* velocities);
  // A VELOCITY DRAG. This is NOT a `RackNodeEdit`: a velocity point is a NOTE named by its event offset, and
  // reporting it through the effect-event primitives (move/insert/delete an event) would edit the wrong
  // object. The shell writes the table entry, commits undo and reloads playback; returning false means the
  // gesture was refused (e.g. no note at that offset any more), and the page then re-reads the model.
  using VelocityEditHandler = std::function<bool(int track, std::uint32_t noteOffset, int velocity)>;
  void setVelocityEditHandler(VelocityEditHandler handler);
  // The Velocity page's own readback for the headless check: the number of bars the page draws and the
  // selected bar's value, from the page's own lane list (a widget readback, not a recomputation).
  [[nodiscard]] QString velocityPageReport(int index) const;
  // Select the page's first velocity bar, for the self-test.
  [[nodiscard]] bool selectFirstVelocityPointForCheck(int index);
  // The velocity drag seam: set the selected bar to `velocity` through the same handler a mouse release
  // calls. False when the page is not a Velocity page, has no selection, or the handler refused.
  [[nodiscard]] bool setSelectedVelocityForCheck(int index, int velocity);
  // Geometry the shell owns and pushes into every timed view. The view converts ticks with
  // `originX + (tick - scrollX) * pixelsPerTick` and nothing else.
  void setTimeline(int originX, double pixelsPerTick, int scrollX);
  // THE SNAP GUIDE (the user, 2026-10-24): "all panes (sequencer/piano roll/effects) will have a snapped vertical
  // line appear where the mouse is is closest to it". THIS is the effects pane the user sees — the rack's Main and
  // per-effect pages replace the bare lanes view in the editor — so the guide is drawn here, from the same grid the
  // other two panes use.
  void setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure, double bpm);
  [[nodiscard]] std::int32_t snapGuideTick() const { return snapGuideTick_; }
  void setSyncedSnapGuide(std::int32_t tick);
 protected:
  // The pages get the pointer events first; the rack listens to them to place the guide (see eventFilter in the
  // .cpp) and then passes the event on unchanged.
  bool eventFilter(QObject* watched, QEvent* event) override;

 public:
  // Drive the guide the way a mouse move does and report the tick it resolved (a check that only read the member
  // could not tell a working guide from one that never updates).
  [[nodiscard]] std::int32_t snapGuideForCheck(int x);
  // The effects shown in the per-effect tabs, in tab order starting at page 1. Empty => only "Main".
  void setTabs(const std::vector<akseq::edit::EffectKind>& kinds);
  // WHICH HARDWARE'S VOCABULARY THE EFFECT NAMES ARE IN. The running driver decides: the PS1 SPU has a
  // REVERB, the S-DSP has an ECHO (the user, 2026-10-19). Pushed by the shell from `runningDriver()`, so the
  // tab strip and the lanes cannot name the effect differently from the machine that is playing it.
  void setEffectNameFamily(akseq::edit::EffectNameFamily family);
  [[nodiscard]] akseq::edit::EffectNameFamily effectNameFamily() const noexcept { return effectNameFamily_; }
  // WHICH OPCODE A PitchWheel LANE INSERTS ON A SNES SESSION: $D6 slides on the V3 drivers (FF5), but a
  // V4 driver (FF6/CT) decodes $D6 as an ABSOLUTE OCTAVE — its slide is $C8. Both take (length, signed
  // semitones). Pushed by the shell from `runningDriver()` beside the name family, which is deliberately
  // NOT enough on its own: both SNES generations share one vocabulary and one family value.
  void setSnesSlideIsV4(bool v4);
  void setSupportsSlur(bool supportsSlur);
  // THE VOLUME PAGE'S EXPORT TARGET (docs/91 section 4): the running driver's AKAO version picks the
  // per-generation outcome, and its title is the word in the left pane's "export: ..." sentence.
  // Pushed by the shell from `runningDriver()` on load and on a driver change, like the effect name.
  void setLevelTarget(akseq::edit::LevelTargetFamily family, const QString& driverLabel);
  void setTargetDriverId(const QString& driverId);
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
  // ITEM 6 OF THE 2026-10-20 ROUND: a blank header strip above the pages, for the options that will fill it
  // later. The check reports the widget and its height rather than the menu that does not exist yet.
  [[nodiscard]] QWidget* headerBar() const noexcept { return headerBar_; }
  // ITEM 5: the Main page is a SUMMARY of every in-use tab, with the tempo lane as its TOP row. `mainRowCount`
  // is tempo + one row per in-use tab (a tab whose lane has no points still gets its row); the tempo row is the
  // first row, not a band pinned to the bottom of the pane.
  [[nodiscard]] int mainRowCount() const;
  [[nodiscard]] QString mainRowsReport() const;
  // THE NODE-EDIT GESTURES, exposed as callables so `--selftest-ui` drives the SAME path a mouse does (a
  // handler that only works when a check calls it would pass while the drag is unconnected).
  [[nodiscard]] bool moveSelectedNodeForCheck(std::int32_t tick);
  // WHERE THE SHELL'S MOVE LANDED (old byte offset → new), pushed BEFORE the rebuild it triggers. A drag
  // reorders the event's bytes, so the page's remembered offset no longer names the dragged node and the
  // selection restore needs the landing address to keep the editor on the moved node.
  void noteMovedEvent(std::uint32_t fromOffset, std::uint32_t toOffset);
  [[nodiscard]] bool deleteSelectedNodeForCheck();
  [[nodiscard]] bool setSelectedFieldForCheck(const char* fieldId, int value);
  // The loaded bank's program names, pushed from the shell: the crossfade editor's program fields are COMBO
  // boxes over these, so the user picks the sample the overlay voice plays by NAME, not by number.
  void setProgramLabels(const QStringList& labels);
  // The selected node's editable fields as "id=value;id=value..." , read back from the editor widgets that
  // were built for it. The test uses it to prove the editor is populated and that a write lands on the model.
  [[nodiscard]] QString selectedNodeEditorReport(int index) const;
  // THE FORM PICKER (2026-10-20 follow-up): "formPicker=1 entries=16" when the page's editor built the rendered
  // shape button for the selected node's LFO form, empty when the node carries no form. And a PNG of the grid the
  // modal shows, written with the SAME paint code, so the round can look at it without driving a mouse.
  [[nodiscard]] QString formPickerReportForCheck(int index) const;
  [[nodiscard]] bool writeFormGridForCheck(const QString& path) const;
  // The MODAL itself, laid out and grabbed: the round's visual check of the picker, not of a look-alike.
  [[nodiscard]] bool writeFormPickerDialogShotForCheck(const QString& path, int currentForm) const;
  // Select the page's first node whose kind carries an LFO form (the modal's subject), for the self-test.
  [[nodiscard]] bool selectFirstFormNodeForCheck(int index);
  // Select the page's first RAMP start node (FROM/TO/LENGTH/DIRECTION editor), for the self-test.
  [[nodiscard]] bool selectFirstRampNodeForCheck(int index);
  // The ON/OFF pages' seams: their lane points are the commands, and their left pane is a diagram. Select the
  // first point, read the point count back, or reach the ADSR page's first command (its knob bank).
  [[nodiscard]] bool selectFirstSwitchPointForCheck(int index);
  [[nodiscard]] QString switchPointReportForCheck(int index) const;
  // The switch left pane's readback: for PMOD it names the carrier and modulator channels and their samples.
  [[nodiscard]] QString switchInfoReportForCheck(int index) const;
  [[nodiscard]] bool selectFirstAdsrNodeForCheck(int index);
  // Select the crossfade page's overlay-arm node: whose editor carries the two PROGRAM combos (the samples the
  // primary and overlay voices play) - the check that the Crossfade tab is editable.
  [[nodiscard]] bool selectFirstCrossfadeNodeForCheck(int index);
  // Select a tab, so the check can walk every page rather than only the one that happens to be showing.
  void selectTab(int index);

  void setTool(PianoRollTool tool);
  [[nodiscard]] PianoRollTool currentTool() const noexcept;
  [[nodiscard]] bool hasSelectedNodes() const;
  [[nodiscard]] bool deleteSelectedNodes();
  [[nodiscard]] std::size_t selectedNodeCount() const;
  [[nodiscard]] bool hasFocusOrChildFocus() const;
  [[nodiscard]] bool selectMarqueeForCheck(int tabIndex, const QRect& box);
  [[nodiscard]] bool selectMarqueeForCheck(const QRect& box);

 signals:
  void toolChanged(akseq::ui::PianoRollTool tool);

 public:
  [[nodiscard]] double lastPaintMs() const;

  [[nodiscard]] QStackedWidget* stackWidget() const noexcept { return stack_; }
  [[nodiscard]] QTabBar* tabBar() const noexcept { return tabs_; }
  [[nodiscard]] QScrollBar* verticalScrollBar() const noexcept { return vScrollBar_; }

  void setSnapToNote(bool on);
  void setGridSnapTicks(int ticks);
  [[nodiscard]] bool snapToNote() const noexcept { return snapToNote_; }
  [[nodiscard]] int gridSnapTicks() const noexcept { return gridSnapTicks_; }
  // THE MARKERS-TAB POLICY (docs/175 WP-H): "follow the imported song's own loop jumps", a real QCheckBox in
  // the header strip that is shown only while the Markers page is selected. The shell owns the Player value:
  // `setFollowSongLoops` mirrors it (silently, no signal) and `followSongLoopsChanged` reports the user's
  // own toggle. The import default is OFF -- the song plays straight through, every loop point is shown.
  void setFollowSongLoops(bool on);
  [[nodiscard]] bool followSongLoops() const noexcept { return followSongLoops_; }
  // The checkbox itself, for the shipped-path check (`--selftest-ui`): a control that exists but is never
  // laid out is not offered, so the check reports visibility as well.
  [[nodiscard]] QCheckBox* followSongLoopsCheck() const noexcept { return followLoopsCheck_; }

  void openAddEffectDialog();
  void confirmDeleteEffectTab(int tabIndex);
  // THE CONFIRMED-DELETE SEAM, for the shipped-path check: the context menu and its confirmation dialog only
  // decide WHICH tab; the model edit is the signal these both emit. This emits `effectDeleteRequested` for the
  // same tab index the menu passes, so a missing/misrouted signal→shell connection cannot pass the check.
  [[nodiscard]] bool requestDeleteEffectTabForCheck(int tabIndex);
  void openEffectDirect(akseq::edit::EffectKind kind);
  void setReverbTypeRequested(int type);
  void setN64ReverbPreset(int preset);
  void setN64ReverbState(akseq::play::N64ReverbSystem system, int preset,
                         const akseq::play::N64ReverbParameters& params);
  void setN64AuxBusState(std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> bus);
  void setMusyxFx(std::shared_ptr<const akseq::codec::n64::MusyxEffects> fx);
  void setN64ReverbPresetRequested(int preset);
  void setN64ReverbParametersRequested(const akseq::play::N64ReverbParameters& params);
  void setSnesEchoRequested(const akseq::codec::akao::SnesEchoState& echo);
  void setLoopRegions(std::vector<RackLoopRegion> regions);
  void requestRegionRepeat(std::size_t track, std::int32_t modelStartTick,
                           std::int32_t modelEndTick, int nextCount);
  void requestRegionMove(std::size_t track, std::int32_t modelStartTick,
                         std::int32_t modelEndTick, std::int32_t newStartTick);
  [[nodiscard]] int n64ReverbPreset() const noexcept { return n64ReverbPreset_; }
  [[nodiscard]] const akseq::ui::SnapGrid& snapGrid() const noexcept { return snapGrid_; }
  [[nodiscard]] int snapTicksPerBeat() const noexcept { return snapTicksPerBeat_; }
  [[nodiscard]] int snapBeatsPerMeasure() const noexcept { return snapBeatsPerMeasure_; }
  [[nodiscard]] double snapBpm() const noexcept { return snapBpm_; }
  [[nodiscard]] double pixelsPerTick() const noexcept { return pixelsPerTick_; }

 protected:
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;
  void changeEvent(QEvent* event) override;

 signals:
  void tabChanged(int index);
  void snapGuideChanged(std::int32_t tick);
  void followSongLoopsChanged(bool on);
  void effectAddRequested(akseq::edit::EffectKind kind);
  void effectDeleteRequested(akseq::edit::EffectKind kind);
  void reverbTypeChanged(int type);
  void n64ReverbPresetChanged(int preset);
  void n64ReverbParametersChanged(const akseq::play::N64ReverbParameters& params);
  void snesEchoChanged(const akseq::codec::akao::SnesEchoState& echo);
  void regionRepeatRequested(std::size_t track, std::int32_t modelStartTick,
                             std::int32_t modelEndTick, int nextCount);
  void regionMoveRequested(std::size_t track, std::int32_t modelStartTick,
                           std::int32_t modelEndTick, std::int32_t newStartTick);

 private:
  void ensureLinkedRoll();
  void syncHorizontalScrollFromRoll();
  void updateScrollBars();
  QScrollBar* vScrollBar_ = nullptr;
  QPointer<PianoRollView> linkedRoll_;
  QWidget* hScrollRow_ = nullptr;
  QScrollBar* hScrollBar_ = nullptr;
  CakewalkZoomWidget* hZoomWidget_ = nullptr;
  // Rebuild the tab bar and the stack from `kinds_`. Called only from the constructor and `setTabs`, so the
  // tab list and the pages can never disagree about which effects are inserted.
  void rebuildTabs();
  // The page at a tab index, or null. Pages are stored as a list; Qt child search would need Q_OBJECT.
  [[nodiscard]] LaneCanvas* pageAt(int index) const;
  // Push one model change into every page. A page that missed one would draw a different track, or the same
  // track at a different zoom, from the page beside it.
  void applySequence();
  void applyTrack();
  void applyTimeline();
  void applyTheme();
  // THE MARKERS TAB IS HIDDEN WHEN THERE IS NOTHING IN IT (the user's audit, 2026-10-25: "markers is
  // showing but no markers in"). The tab is kept in the strip as index 2 - so every later tab index stays what
  // the shell and the checks know - but for an N-SPC document with an empty `Sequence::markers` it is not
  // offered. Called from rebuildTabs and from setSequence, because a load does not always rebuild the tabs.
  void applyMarkersTabVisibility();
  // Push the velocity table into every page (and the edit handler), like the four above: a page created by a
  // later `setTabs` must be told the CURRENT table rather than a default.
  void applyNoteVelocities();

  Theme theme_ = Theme::dark();
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  std::shared_ptr<const akseq::hub::HubTrack> hubTrack_;
  int track_ = -1;
  // THE SESSION'S PER-NOTE VELOCITY TABLE, when it has one (docs/138 §4.6). Not owned; see
  // `setNoteVelocities`. Pushed into every page by `applyNoteVelocities`.
  const akseq::edit::NoteVelocities* velocities_ = nullptr;
  VelocityEditHandler velocityEditHandler_;
  // The shell's timeline geometry, kept here as well as in the pages because a page created later (a new
  // effect inserted while the song is open) must be told the CURRENT geometry rather than a default.
  int originX_ = 0;
  // The snap guide: the shell's grid (with the song's metre/tempo), the tick the line is drawn at, and the pointer
  // state. Same three numbers as the panes above, so the lines agree.
  akseq::ui::SnapGrid snapGrid_;
  std::int32_t snapGuideTick_ = -1;
  int snapTicksPerBeat_ = 48;
  int snapBeatsPerMeasure_ = 4;
  double snapBpm_ = 120.0;
  void updateSnapGuide(int x);
  [[nodiscard]] std::int32_t tickForX(int x) const;
  double pixelsPerTick_ = 0.0;
  int scrollX_ = 0;
  std::vector<akseq::edit::EffectKind> kinds_;
  // The hardware family the effect NAMES follow (Reverb on PS1, Echo on SNES). Default is the model's home
  // format, so a rack that was never told still names the format's own effect rather than guessing SNES.
  akseq::edit::EffectNameFamily effectNameFamily_ = akseq::edit::EffectNameFamily::PlayStation;
  // The SNES slide opcode selector: false = V3's $D6 (the historical default), true = V4's $C8.
  bool snesSlideIsV4_ = false;
  bool supportsSlur_ = true;
  // The output target the Volume page explains its nodes against; default is the model's home format.
  akseq::edit::LevelTargetFamily levelTargetFamily_ = akseq::edit::LevelTargetFamily::PlayStation;
  QString levelTargetDriver_ = QStringLiteral("ff7");
  QString targetDriverId_ = QStringLiteral("ff7");
  // The Tempo page's driver range (docs/92); ff7's range until the shell pushes the running driver's.
  double driverTempoMin_ = 20.0;
  double driverTempoMax_ = 304.82;
  QTabBar* tabs_ = nullptr;
  QStackedWidget* stack_ = nullptr;
  // ITEM 6 (2026-10-20): the blank header strip above the pages. Empty on purpose - the user asked for the bar
  // to exist now and for its options to be filled in later.
  QWidget* headerBar_ = nullptr;
  // The header's AUTOMATION caption: kept so `retranslate()` can re-word it (a local in the constructor could
  // not follow a language switch).
  QLabel* automationLabel_ = nullptr;
  // Every node gesture on every page is routed through this one handler (see setNodeEditHandler).
  RackNodeEditHandler editHandler_;
  QStringList programLabels_;  // the loaded bank's program names, for the crossfade editor
  // Page 0 is Main; page i+1 is kinds_[i]. Kept as a list because reaching the pages through Qt's child
  // search would need a Q_OBJECT on a class that has no signals of its own.
  std::vector<LaneCanvas*> pages_;
  // 1.0 is the lane height this pane has always used, so a window nobody has zoomed looks the same as before.
  double verticalZoom_ = 1.0;
  // The Cakewalk zoom widget on the bottom row for vertical zoom.
  CakewalkZoomWidget* vZoomWidget_ = nullptr;
  QToolButton* snapToNoteBtn_ = nullptr;
  QComboBox* snapGridCombo_ = nullptr;
  // docs/175 WP-H: the Markers page's "follow the imported song's own loop jumps" box (header strip).
  QCheckBox* followLoopsCheck_ = nullptr;
  bool followSongLoops_ = false;
  QToolButton* addTabBtn_ = nullptr;
  bool snapToNote_ = false;
  int gridSnapTicks_ = 0;
  int n64ReverbPreset_ = -1;
  akseq::play::N64ReverbSystem n64ReverbSystem_ = akseq::play::N64ReverbSystem::Zelda64;
  akseq::play::N64ReverbParameters n64ReverbParams_{};
  bool hasN64ReverbParams_ = false;
  std::shared_ptr<const akseq::codec::n64::ConkerFxParameters> n64AuxBus_;
  std::shared_ptr<const akseq::codec::n64::MusyxEffects> musyxFx_;
  std::vector<RackLoopRegion> loopRegions_;
  // The last paint any page did, in milliseconds. Written by the page, read by the self-test: a widget
  // that paints in 40 ms is a widget that will feel broken long before anyone can measure it by eye.
  double lastPaintMs_ = 0.0;
  PianoRollTool currentTool_{};
};

// THE RACK'S TWO MODALS, CONSTRUCTED BUT NOT SHOWN, for `--shot-dialog addeffect|deleteconfirm`. Their classes
// are defined in the .cpp, so the shell cannot name them; these factories hand back the same dialogs the + and
// trash buttons open, which is the only honest subject for a photograph of those modals. See `dialogForCheck`
// in shell.cpp.
[[nodiscard]] QDialog* makeAddEffectDialogForCheck(
    const Theme& theme, QWidget* parent, const QString& driverId = QStringLiteral("ff7"),
    akseq::edit::EffectNameFamily family = akseq::edit::EffectNameFamily::PlayStation);
[[nodiscard]] QDialog* makeConfirmDeleteEffectDialogForCheck(const Theme& theme, QWidget* parent);

}  // namespace akseq::ui
