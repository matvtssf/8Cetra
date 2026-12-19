// ArrangementView — the upper pane of the two-pane editor (docs/09 §9.3, docs/17 Q2).
//
// WHAT CHANGED, AND WHY. This pane used to squeeze the whole song into a fixed 1400px "region block"
// with a control rail pinned beside it, and it drew NOTHING of what a sequencer track actually is: no
// loop regions, no playhead, and a row that put the level bar, pan rail and M/S badges on the right,
// 150px away from the channel number they belong to. The user's list:
//
//   * "our note track regions should be moveable squares. They're not. Repeated notation sequences
//     should show a #x in the top left corner showing how many times the region repeats, and should
//     repeat that many times in the timeline";
//   * "the tracks are badly formed. We have numbers on the left, pan solo and mute on the right. The
//     pan, M and S buttons should be on the left column. It should read for track one for example:
//     1 <currently playing instrument name> <pan pot> [M] [S] .. that whole column on the right
//     shouldn't be there."
//
// So this view now has: ONE left column per row carrying `N <instrument> <pan pot> [M] [S]`, region
// blocks as their own outlined rectangles with an `#x` badge, those regions drawn once per repeat, and
// a playhead. The coloured level bar and pan dot that lived on the right are gone — the pan pot IS the
// pan control now, in the row where the track is named.
//
// THE TIMELINE IS THE MUSIC'S, NOT THE MODEL'S. AKAO's counted loops repeat a body `count` times, and
// `Player` unrolls them before it schedules anything: the transport, the playhead and `secondsAtTick`
// all live on that unrolled axis. This view therefore draws `Player::timeline()` — the unrolled events —
// so a repeat occupies the time it actually plays and the playhead cannot fall out of line with the
// notes under it. `buildExpandedTimeline` is the Player's own walk, called from both sides rather than
// reimplemented, so the picture and the audio cannot disagree.
//
// THE GEOMETRY IS SHARED, NOT REIMPLEMENTED. Every x comes from the shell's one `TimelineScale`, so the
// arrangement, the notation and the effect rack are the same zoom and the same scroll by construction —
// the property the user asked for as "both top and bottom panes should match zoom".

#pragma once

#include "theme.h"
#include "snap_grid.h"
#include "timeline_scale.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/loop_regions.h"
#include "akseq/play/timeline_expand.h"
#include "akseq/view/song_layout.h"

#include <QAbstractScrollArea>

#include <array>
#include <string>
#include <vector>

namespace akseq::ui {

class CakewalkZoomWidget;

// The row height at vertical zoom 1.0, and the unit the zoom multiplies. In the header because the inline
// accessor below needs it; the CLAMPS live in the .cpp beside the code that applies them, so the two halves
// of one rule are not in the same place without reason — the bounds are policy, the unit is geometry.
constexpr int kBaseRowHeight = 22;

class ArrangementView : public QAbstractScrollArea {
  Q_OBJECT

 public:
  explicit ArrangementView(QWidget* parent = nullptr);

  void setSequence(const akseq::codec::akao::Sequence* seq);
  void setTheme(const Theme& theme);
  // The unrolled timeline the audio plays on. Taken by pointer because the Player owns it and outlives
  // every frame this view draws; null while no song is open.
  void setTimeline(const akseq::play::ExpandedTimeline* timeline);
  // The one shared axis. Not owned. `applyScale()` re-reads it after anything else changes it.
  void setScale(const TimelineScale* scale);
  void applyScale();

  void setSelectedTrack(int track);
  void setMuteSolo(std::uint64_t mutedMask, std::uint64_t soloMask);
  // The playhead, at the same tick and the same scale the notation uses, so the two panes draw ONE line
  // across the splitter. `setPlayheadTick` is what the shell's 16ms poll pushes.
  void setPlayheadTick(std::int32_t tick);
  [[nodiscard]] std::int32_t playheadTick() const { return playheadTick_; }
  // The mixer. These live on the Player, not in the sequence: gain, pan, mute and solo are playback
  // state, not something a PSF can carry, so they are pushed and never rebuilt.
  void setMixer(int track, int gain, int pan);
  [[nodiscard]] int trackGain(int track) const;
  [[nodiscard]] int trackPan(int track) const;
  // The instrument names, one per track, from the shell's instrument model. Empty entries fall back to
  // the channel number so a row is never blank.
  void setInstrumentNames(std::vector<std::string> names);
  [[nodiscard]] const std::vector<std::string>& instrumentNames() const noexcept { return instrumentNames_; }
  // WHAT THE SONG IS PLAYING, per track: 0..127 volume and 0..127 pan, or -1 when not known. Pushed by
  // the shell from the Player's live values so a row displays the sequence's own level at the playhead
  // whenever the user has not overridden it.
  void setLiveMix(std::vector<int> gains, std::vector<int> pans);

  // ONE computation of where a row's parts are, used by the painter AND the hit test. The Win32 shell
  // recomputed these in the paint and again in WM_LBUTTONDOWN, which is why a click could land
  // somewhere the control was not — the failure docs/09 §9.14 calls the classic one for this pane.
  //
  // EVERY part is now inside the LABEL column, which is the user's item 4: the channel number, the
  // instrument name, the pan pot and the two buttons, in that order, reading left to right.
  struct RowParts {
    QRect row;
    QRect number;    // the channel number
    QRect name;      // the instrument name
    QRect levelTrack;  // the per-track level, 0..127
    QRect levelFill;
    QRect panTrack;  // the PAN KNOB's bounding (grab) rectangle
    QRect write;     // the W (write) button
    QRect mute;
    QRect solo;
    // The DISPLAY values the painter draws: override if the user set one, else the song's live value,
    // else the neutral default. Kept here so the hit test, the painter and the checks read one answer.
    int levelValue = 100;
    int panValue = 64;
  };

  [[nodiscard]] int selectedTrack() const { return selectedTrack_; }
  // Drives one complete region drag and returns the tick it asked for, or -1 when there is no region to drag
  // or the drag produced no commit. The gesture's ARITHMETIC is what this exists to check: the core write is
  // covered by the loop_regions test, but a sign error or a wrong scale in the pixel-to-tick step would make
  // the whole feature silently do nothing.
  //
  // DECLARED HERE, NOT BELOW `signals:` — anything after that label is a signal to moc, which then emits a
  // body for it and the link fails with a duplicate symbol in a file the source does not mention.
  [[nodiscard]] std::int32_t regionDragCheck();
  // VERTICAL zoom for THIS pane. Not shared and not shareable: the arrangement's rows are channels, the
  // notation's are semitones and the rack's are effect lanes, so one number cannot describe all three.
  void setVerticalZoom(double factor);
  [[nodiscard]] double verticalZoom() const { return verticalZoom_; }
  [[nodiscard]] CakewalkZoomWidget* vZoomWidget() const { return vZoomWidget_; }
  [[nodiscard]] int rowHeightPx() const { return static_cast<int>(std::lround(kBaseRowHeight * verticalZoom_)); }
  [[nodiscard]] int zoomButtonClicks() const { return zoomClicks_; }
  // The tick under an x on the shared axis, and the seek a click on the ruler asks for.
  // True while the ruler or a lane is being dragged to scrub the position.
  bool draggingSeek_ = false;
  [[nodiscard]] std::int32_t tickForX(int x) const;
  void seekFromX(int x);
  // THE SNAP GUIDE (the user, 2026-10-24): while snap is on, a vertical line at the grid line nearest the
  // pointer, so the user can see where a note edge will land. The grid is the shell's (the snap pane's), handed
  // down so this pane's line and the piano roll's line are the same arithmetic.
  void setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure, double bpm);
  // The tick the guide is drawn at, or -1. Exposed for the headless check.
  [[nodiscard]] std::int32_t snapGuideTick() const { return snapGuideTick_; }
  [[nodiscard]] std::int32_t snapGuideForCheck(int x);
  // The row's control rectangles, and the value a press at `x` would set. Exposed so the shell's
  // self-test can assert the row's LAYOUT and the bar's RANGE from the same numbers the painter uses,
  // rather than from a second copy of the arithmetic that could agree while the pane was wrong.
  [[nodiscard]] RowParts rowPartsForCheck(const akseq::view::TrackRow& row) const {
    return rowPartsFor(row);
  }
  [[nodiscard]] int gainForXCheck(int track, int x) const;
  // 0..127 from a pointer x, on a pot's own track rectangle. Static and shared, so the drag, the drawn
  // dot and the self-test are one arithmetic rather than three that agree by luck.
  [[nodiscard]] static int valueForX(const QRect& track, int x);
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }
  [[nodiscard]] int lastPaintedBlips() const { return lastPaintedBlips_; }
  [[nodiscard]] int regionCount() const { return static_cast<int>(regions_.size()); }
  // How many region rectangles were actually painted, counting each REPEAT separately. The user asked
  // for a repeated region to "repeat that many times in the timeline", so the count of drawn passes is
  // the number that proves it, not the count of regions.
  [[nodiscard]] int lastPaintedRegionPasses() const { return lastPaintedRegionPasses_; }
  // The text of the first region's repeat badge — `#4` — for the headless self-test.
  [[nodiscard]] QString firstRegionBadge() const;
  // The next repeat count in the cycle the Win32 shell used, so the pane and the model agree about what a
  // click means. Exposed so the shell can apply it without carrying a second copy of the ladder.
  [[nodiscard]] static int nextRepeatCount(int current, bool backwards);
  // The instrument name each row is currently showing, one line per track, for the headless check. The
  // user's report was that the track column is "missing the names of the instruments currently playing",
  // and a blank cell and a failed lookup are the same picture — so the names are reported as data.
  [[nodiscard]] std::vector<std::string> instrumentNameReport() const;
  // The first region's ticks AND its first passes in pixels, for the headless check. "The regions are not
  // drawn" has several causes — no regions, a region off the scroll, a zero-width rectangle — and a count
  // of painted passes cannot tell them apart.
  [[nodiscard]] std::string regionGeometryReport() const;
  // How many times the shell has pushed a sequence into this view, and how many times the region list has
  // been rebuilt. Counted rather than printed because these are read from the headless report, where the
  // answer is unambiguous — a print can be buffered away and look like "never called".
  [[nodiscard]] int setSequenceCalls() const { return setSequenceCalls_; }
  // The first notes this pane draws, in tick order, as (tick, key). The arrangement's own answer to "which way do
  // the notes go", so it can be compared with the notation's instead of inferred from pixels.
  [[nodiscard]] std::string blipOrderReport() const;
  // The measure marks this pane actually draws: tick and number, in order. The ruler is the thing the user reads
  // to know where they are, so it has to be reported rather than inferred.
  [[nodiscard]] std::string measureReport() const;
  // The x where the timeline body starts in this pane. Reported so the shell can assert that the
  // arrangement and the notation put tick 0 at the SAME pixel, which is what "in sync" means.
  [[nodiscard]] int timelineOriginX() const { return labelWidth_; }
  // THE LABEL COLUMN'S WIDTH, WHICH THE USER DRAGS. The user: *"this divider between the timeline and the track
  // list is still locked down, it needs to thicken up like the others are and allow me to move it (and when it
  // moves the track name needs to expand). It also needs to be persistent."* The column's width IS the origin,
  // so this is the one number the divider moves, the shell pushes into the shared `TimelineScale`, and the
  // settings file remembers.
  [[nodiscard]] int labelWidth() const noexcept { return labelWidth_; }
  void setLabelWidth(int width);
  // The pixels-per-tick this pane actually draws with, so "the panes are in sync" can be checked as a
  // number instead of as an eyesight test. Comparing ORIGINS alone passed while the notation drew at 17x
  // the arrangement's scale.
  [[nodiscard]] double effectivePixelsPerTick() const;

  // The layout is exposed so the shell can assert against the same geometry that was drawn — the
  // property docs/09 §9.14 asks for.
  // The layout, BUILT ON FIRST ASK. Callers outside the paint path — the shell's self-test is one — run
  // before the first paint, and an unbuilt layout reports no rows, which is indistinguishable from a
  // pane that failed to lay out. Building it here makes the accessor answerable rather than empty.
  [[nodiscard]] const akseq::view::SongLayout& layout() const {
    if (!hasLayout_) const_cast<ArrangementView*>(this)->rebuildLayout();
    return layout_;
  }

 signals:
  // THE DIVIDER WAS MOVED: the shell takes this, updates the shared axis origin and remembers it. One signal
  // rather than the pane writing settings, so the pane stays a widget and the persistence stays in one place.
  void labelWidthChanged(int width);
  void trackSelected(int track);
  void muteToggled(int track);
  void soloToggled(int track);
  void gainChanged(int track, int gain);
  void panChanged(int track, int pan);
  // A WRITE-MODE MIXER DRAG COMMITTED, asking the shell to insert the value into the sequence at the
  // playhead. Emitted ONCE on release — not per move — so a drag is one undo step, the same rule the
  // region gestures follow. Only fires for a track whose W button is on; a drag on a track without it
  // rides the live mix and never reaches the model.
  void volumeWriteRequested(int track, int value);
  void panWriteRequested(int track, int value);
  // What the pointer is doing right now, for the status line. A mixer with no readout is a guess.
  void mixerHint(const QString& text);
  // A click on a region block, asking for its repeat count to change. The shell owns the model write, so
  // the edit joins the undo stack like every other one — the same rule the notation's drags follow.
  void regionRepeatRequested(std::size_t track, std::int32_t modelStartTick,
                             std::int32_t modelEndTick, int nextCount);
  // A region dragged to a new start. The MODEL ticks are passed, not the drawn ones, for the same reason the
  // repeat request passes them: `moveLoopRegion` addresses the region by the ticks the decoder produced.
  //
  // ONE SIGNAL PER GESTURE, on release — not one per mouse move. Every model write lands in the undo stack,
  // so a signal per move would put two hundred entries behind one drag and make undo useless.
  void regionMoveRequested(std::size_t track, std::int32_t modelStartTick,
                           std::int32_t modelEndTick, std::int32_t newStartTick);
  // The shared axis changed here (a scroll or a zoom) and the sibling panes must re-read it.
  void scaleChanged();
  // A request to zoom the SHARED horizontal axis. The view cannot zoom it itself — the scale is handed in as
  // a const pointer by design, so that no pane can move the axis out from under the others — so the buttons
  // ask the shell, which owns it.
  void horizontalZoomRequested(double factor);
  // A click or drag on the ruler or the body asks to move the position indicator. The pane does not own the
  // transport, so the tick is reported and the shell seeks.
  void playheadSeeked(std::int32_t tick);
  // (The old `verticalZoomChanged(double)` signal was emitted from setVerticalZoom and connected nowhere;
  // the zoom is persisted through the shell's own state push. Removed for the signal audit -- UI-06.)

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  void rebuildLayout();
  void updateScrollBars();

  [[nodiscard]] RowParts rowPartsFor(const akseq::view::TrackRow& row) const;
  [[nodiscard]] int rowAtPoint(const QPoint& pos) const;
  void applyMixerDrag(const QPoint& pos);

  // One region, resolved onto the MUSIC timeline: where each pass of its body sits, and how many there
  // are. `passes` is the list of x-independent tick spans, already unrolled.
  struct RegionBox {
    std::size_t track = 0;
    // The ticks on the MUSIC timeline, for drawing.
    std::int32_t startTick = 0;
    std::int32_t endTick = 0;
    // The ticks on the MODEL timeline, which is what `akseq::edit::setLoopCount` matches a region by.
    // Both are needed and they are not the same number: the drawn span is shifted by every earlier repeat
    // on the track, while the edit addresses the bytes the decoder produced.
    std::int32_t modelStartTick = 0;
    std::int32_t modelEndTick = 0;
    int count = 0;   // how many times the body plays
    // AN UNCOUNTED REGION -- FF6's `0xCA LoopAgain`, drawn as ONE pass and marked on the measure header (the
    // sequence's Loop Start / Loop End markers, the way every driver with a loop does). The block only falls
    // back to a `#loop` badge when the sequence carries no header marker for it. See `LoopRegion::uncounted`.
    bool uncounted = false;
    int depth = 0;   // nesting, drawn inset so an inner region stays visible inside its parent
    // Each pass's tick span on the music timeline. `count` of them, in order.
    std::vector<std::pair<std::int32_t, std::int32_t>> passes;
  };
  void rebuildRegions();
  [[nodiscard]] QRect regionRectFor(const akseq::view::TrackRow& row, const RegionBox& region,
                                    std::size_t pass) const;
  // True when the measure header already carries a Loop marker at this uncounted region's start, so the
  // region block does not repeat `#loop` in every row. Counted regions keep their `#N` badge regardless.
  [[nodiscard]] bool uncountedRegionIsMarked(const RegionBox& region) const;

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  const akseq::play::ExpandedTimeline* timeline_ = nullptr;
  const TimelineScale* scale_ = nullptr;
  // THE SNAP GUIDE's state: the shell's grid, the song's metre and tempo (a Measure or Seconds step needs them),
  // and the tick the line is drawn at (-1 = no pointer / snap off).
  akseq::ui::SnapGrid snapGrid_;
  std::int32_t snapGuideTick_ = -1;
  int snapTicksPerBeat_ = 48;
  int snapBeatsPerMeasure_ = 4;
  double snapBpm_ = 120.0;
  void updateSnapGuide(int x);
  akseq::view::SongLayout layout_{};
  std::vector<RegionBox> regions_;
  // The region being dragged, and where the pointer has asked for it to start. Held across the gesture and
  // applied once, for the undo-stack reason above.
  std::int32_t dragRegionStart_ = 0;
  std::int32_t dragRegionEnd_ = 0;
  std::int32_t dragRegionWantTick_ = 0;
  int dragRegionGrabX_ = 0;
  // How many zoom requests the buttons have produced, for the headless check.
  int zoomClicks_ = 0;
  CakewalkZoomWidget* vZoomWidget_ = nullptr;
  QWidget* rulerCornerCap_ = nullptr;
  // 1.0 is the row height the pane has always used, so a fresh window looks exactly as it did before.
  double verticalZoom_ = 1.0;
  std::vector<std::string> instrumentNames_;
  Theme theme_ = Theme::dark();
  bool hasLayout_ = false;
  int selectedTrack_ = -1;
  std::uint64_t mutedMask_ = 0;
  std::uint64_t soloMask_ = 0;
  // THE LABEL COLUMN'S WIDTH, AND THE STATE OF A DRAG ON ITS DIVIDER. Defaulted to the shared origin so an
  // untouched profile is pixel-identical to before this existed.
  int labelWidth_ = kTimelineOrigin;
  bool labelDragActive_ = false;
  int labelDragStartX_ = 0;
  int labelDragStartWidth_ = kTimelineOrigin;
  bool labelHover_ = false;
  // The divider band, in the pane's coordinates: the handle is `kDividerThickness` wide, centred on the
  // column's edge, and a press inside it starts a drag rather than selecting a row.
  [[nodiscard]] QRect labelDividerRect() const;
  [[nodiscard]] bool overLabelDivider(const QPoint& pos) const;
  double lastPaintMs_ = 0.0;
  int lastPaintedBlips_ = 0;
  int lastPaintedRegionPasses_ = 0;
  int setSequenceCalls_ = 0;

  // Per-track mixer values, kept here so they survive a Player rebuild (which an edit causes) — the
  // same reason the Win32 shell kept them in AppState and pushed them to whatever Player existed.
  // -1 = UNTOUCHED, which is not the same as 0. The Player only applies an override when it is `>= 0`,
  // so -1 means "the song's own volume and pan events stand". Zero-filling these would have set every
  // track's volume to 0 the first time the mixer was pushed — silence for the whole song.
  std::array<int, 64> gain_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  std::array<int, 64> pan_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  // WHAT THE SONG ITSELF IS PLAYING, pushed by the shell from the Player's live per-track values. The
  // user: "these volumes and pan positions should match what the sequence is playing at the time." The
  // override above is what the USER has set; when there is no override, the row displays these instead
  // of a default, so the display follows the song's own 0xA3/0xAA events as the playhead moves.
  // -1 = not known (no Player, or the track does not exist).
  std::array<int, 64> liveGain_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  std::array<int, 64> livePan_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  // THE W (WRITE) BUTTONS, one per row. With a track's bit set, a mixer drag on that row ALSO asks the
  // shell to write the value into the sequence at the playhead (`volumeWriteRequested` /
  // `panWriteRequested`); with it clear, a drag only rides the live mix and the song's file is untouched.
  // The user: "Changing them should not update the sequence (except when a 'W' button is enabled)."
  std::uint64_t writeMask_ = 0;
  // The drag in progress, if any.
  enum class Drag { None, Level, Pan, Region };
  Drag drag_ = Drag::None;
  int dragTrack_ = -1;
  int hoverTrack_ = -1;
  // The playhead, in MUSIC ticks — the same axis the Player schedules on and the notation draws.
  std::int32_t playheadTick_ = 0;
  bool scaleScrollConnected_ = false;
};

}  // namespace akseq::ui
