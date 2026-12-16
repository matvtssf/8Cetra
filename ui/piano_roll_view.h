// PianoRollView — the notation pane, ported from the Win32 shell's notation drawing.
//
// THE POINT OF THIS FILE, in the port's own terms: it proves that the geometry the Win32 shell
// computed inside its 2,300-line drawApp() is *portable*. Every rectangle here comes from
// akseq::view::buildPianoRollLayout() — the same function GDI calls and the same function the SVG
// serializer calls — and none of it is recomputed in Qt. The port is therefore a re-skin, not a
// rewrite of the layout.
//
// Contrast with the shell being replaced: the Win32 version had to store each control's rectangle
// in an AppState field so a later WM_LBUTTONDOWN could hit-test it. Here the view owns its scroll
// state and the widget tree owns hit-testing, so none of that bookkeeping exists.

#pragma once

#include "theme.h"
#include "snap_grid.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"
#include "akseq/view/piano_roll.h"
#include "akseq/view/song_layout.h"

#include "timeline_scale.h"

#include <QAbstractScrollArea>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>

#include <vector>
#include <set>

class QLabel;

namespace akseq::ui {

class CakewalkZoomWidget;

enum class PianoRollTool { Pencil, Select, Move, Delete, Line };

class ToolPopupWidget : public QWidget {
 public:
  using ToolCallback = std::function<void(PianoRollTool)>;

  ToolPopupWidget(const Theme& theme, ToolCallback onSelect,
                  PianoRollTool currentTool = PianoRollTool::Pencil, QWidget* parent = nullptr,
                  bool includeLineTool = false);
  ToolPopupWidget(class PianoRollView* roll, const Theme& theme, QWidget* parent = nullptr);

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  class PianoRollView* roll_ = nullptr;
  ToolCallback onSelect_;
  PianoRollTool currentTool_ = PianoRollTool::Pencil;
  Theme theme_;
  QLabel* descLabel_ = nullptr;
};

class PianoRollView : public QAbstractScrollArea {
  Q_OBJECT

 public:
  explicit PianoRollView(QWidget* parent = nullptr);

  void setTool(PianoRollTool tool);
  [[nodiscard]] PianoRollTool currentTool() const { return currentTool_; }
  void showToolPopup(const QPoint& globalPos);
  void setProgramLabels(const QStringList& labels);
  void setDriverCapabilities(bool supportsChords, bool supportsSlur, bool supportsLegato);
  void setAutoSlurEnabled(bool enabled);
  [[nodiscard]] bool autoSlurEnabled() const { return autoSlurEnabled_; }
  [[nodiscard]] bool driverSupportsChords() const { return polyphonicTrackMode_; }
  void setShowRuler(bool show);
  [[nodiscard]] int rulerHeight() const noexcept { return showRuler_ ? 24 : 0; }
  void setDetached(bool detached);
  [[nodiscard]] bool isDetached() const noexcept { return detached_; }
  void setShowNoteVolumeGradient(bool enabled);
  [[nodiscard]] bool showNoteVolumeGradient() const noexcept { return showNoteVolumeGradient_; }
  void setShowNotePitchBends(bool enabled);
  [[nodiscard]] bool showNotePitchBends() const noexcept { return showNotePitchBends_; }

  void setSequence(const akseq::codec::akao::Sequence* seq, const QString& title);
  void setTheme(const Theme& theme);
  // THE ONE SHARED AXIS. Not owned. Every x in this view comes from it, so this pane and the arrangement
  // are the same zoom and the same scroll by construction rather than by two numbers agreeing.
  void setScale(const TimelineScale* scale);
  // VERTICAL zoom for this pane: the height of one semitone row. The value is a MULTIPLIER on the row height
  // the pane would otherwise choose, so a fresh window looks exactly as it did before this existed.
  void setVerticalZoom(double factor);
  [[nodiscard]] double verticalZoom() const { return verticalZoom_; }
  [[nodiscard]] CakewalkZoomWidget* vZoomWidget() const { return vZoomWidget_; }
  [[nodiscard]] CakewalkZoomWidget* hZoomWidget() const { return hZoomWidget_; }
  // Re-read the shared axis and repaint. Called by the shell whenever any pane moves it.
  void applyScale();
  void setZoom(double pixelsPerTick);
  void setScalePixelsPerTick(double newPpt);
  void refitToPane();
  // Step the zoom, starting from the RESOLVED scale. `pixelsPerTick_ == 0` means "fit", and multiplying
  // that by anything leaves the view at fit forever — which is exactly how a zoom control ends up
  // present but inert. Added because `setZoom`/`refitToPane` had ZERO callers: the API existed, the
  // notation was stuck at fit, and there was no way for a user to zoom at all (app/main.cpp had two
  // buttons and Ctrl+wheel).
  void zoomBy(double factor);
  // docs/09 §9.4: the notation shows the SELECTED region. With no track selected the whole song is
  // drawn, which is what the Win32 shell did when nothing had been picked yet.
  void setSelectedTrack(int track);
  void setPlayheadTick(std::int32_t tick);
  // WHICH KEYS ARE SOUNDING RIGHT NOW on the selected track, so the axis can light them.
  //
  // The user's report was "fix the broken left side of the piano roll (it should look like a piano roll
  // so the user knows what note is playing)". One half of that is the axis looking like a keyboard; the
  // other half is that "what note is playing" has to be ANSWERABLE from it. The keys are pushed in from
  // the same tick the transport is at, read from the model, so a lit key cannot disagree with the notes
  // drawn beside it.
  void setSoundingKeys(std::vector<int> keys);
  // Drives one complete TIME drag and returns how many commits it produced: 1 is a working gesture, 0 is a
  // drag that silently did nothing, -2 is "every track was refused by the branch/loop guard", -3 is "no
  // movable note and no guard refusal, so the deltas simply do not pair up", and -4 is "the drag reached
  // release and committed nothing" - a FAILURE now, because the old version counted a never-emitted signal,
  // so its 0 commits read as a pass. This exists because `moveNoteStart` was tested with ZERO callers — every
  // test passed while the note could not be moved. It does not synthesise Qt mouse events; see the
  // definition for exactly what it does and does not prove.
  //
  // SUPERSEDED FOR THE SHELL'S CHECK by `commitTimeDragForCheck`: this function probes the VIEW's sequence,
  // which is the unrolled timeline, and its event indices are not model indices - so on a song with loops
  // it was asking the model primitive about the wrong events (it reported a refusal or "nowhere" without a
  // refusal message). The shell, which owns the model, chooses the note now; this remains for callers that
  // only have the view.
  [[nodiscard]] int noteDragCheck();
  // Replace the multi-selection with these (track, UNROLLED event index) pairs, for the shell's checks of
  // the group gesture. The shell resolves model indices to these; the view does not resolve them back.
  void setSelectionForCheck(const std::vector<std::pair<int, std::size_t>>& notes);

  // THE REAL-GESTURE CHECK (2026-11-07). A box selection and a group drag driven by ACTUAL Qt mouse events on
  // the viewport, exactly as the user performs them: press on empty grid, drag the marquee around notes,
  // release, then press a selected note and drag it. The headless checks call the shell's edit functions
  // directly, which is why they kept passing while the shipped gesture did nothing for the owner.
  struct RealGroupDragReport {
    bool viewVisible = false;
    int selectedCount = -1;            // -1 = no two notes were visible to select
    bool groupDragSeen = false;        // dragIsGroup_ after the press on a selected note
    bool gestureEmitted = false;       // noteSelectionMoveRequested fired
    int emittedDeltaKey = 0;
    std::int32_t emittedDeltaTicks = 0;
    std::vector<std::pair<int, std::size_t>> selected;  // the view's own selection after the marquee
    std::string detail;  // why the check could not measure, if it could not
  };
  [[nodiscard]] RealGroupDragReport realGroupDragCheck(int track);
  // ONE COMPLETE TIME DRAG ON A NAMED NOTE through the view's own commit path - the shell calls this after
  // choosing a note the MODEL can move, because only it can resolve a model index to this pane's unrolled
  // index and tick. Returns the number of commit signals (1 when the gesture reached the shell).
  [[nodiscard]] int commitTimeDragForCheck(int track, std::size_t rollEventIndex,
                                           std::int32_t originalRollTick, std::int32_t targetRollTick);
  // ONE COMPLETE PITCH DRAG ON A NAMED NOTE through the same commit path - the owner's own gesture ("I tried
  // transposing a single note up from the piano roll"). Same contract as the time drag: the shell chooses a note
  // it can resolve and verify, and the return value is the number of commit signals (1 when it reached the
  // shell). The tick is held, so this exercises the key half of `noteMoved` alone.
  [[nodiscard]] int commitKeyDragForCheck(int track, std::size_t rollEventIndex,
                                          std::int32_t rollTick, int newKey);
  // The first few notes as drawn: tick, key and the y of the rectangle. Descending keys must have ASCENDING y
  // (higher pitch is drawn higher, i.e. a SMALLER y), so a reader can see at once whether the pane is inverted.
  [[nodiscard]] std::string noteOrderReport() const;
  // Built on first ask, so a caller outside the paint path — the shell's self-test runs before the first
  // paint — gets an answer rather than an empty layout that is indistinguishable from a pane with no notes.
  [[nodiscard]] std::size_t layoutNoteCount() const {
    if (layout_.notes.empty() && !hasLayout_) const_cast<PianoRollView*>(this)->rebuildLayout();
    return layout_.notes.size();
  }
  [[nodiscard]] int selectedTrackForCheck() const { return selectedTrack_; }
  // DRIVE A KEY CLICK WITHOUT A MOUSE EVENT, so `--selftest-ui` can prove the CLICK PATH is wired to
  // something: it finds where `key` is DRAWN, runs the same hit test a click runs, and auditions whatever
  // that returns. It goes through `auditionKey`, the one key-click implementation the press handler uses —
  // a check that emitted the signal itself would prove the signal exists, not that anything listens, and
  // AGENTS.md §5 records exactly that mistake (`noteStartMoved` was emitted and connected to nothing while
  // its check reported success). Because the key it returns comes back through the hit test, the caller can
  // tell "the click reached the shell" from "the click reached the shell with the wrong key".
  void auditionKeyAtForCheck(int key);
  // HOW MANY RECEIVERS THE KEY SIGNAL HAS. `QObject::receivers` is protected, which is why this lives in the
  // class; new-style connects are registered in the same connection lists, so this answers "is anything
  // listening" in the shipped path rather than in a check's own wiring. It works with no song loaded, which
  // is the case `tools/package_dist.ps1` runs `--selftest-ui` in.
  [[nodiscard]] int pianoKeyReceiverCount() const;
  // Why the last `noteDragCheck` found nothing to drag, in the core's own words. Empty when it found one.
  [[nodiscard]] const std::string& noteDragRefusal() const { return lastRefusal_; }
  [[nodiscard]] int noteDragRefusalCode() const { return lastRefusalCode_; }
  [[nodiscard]] const std::string& noteDragRefusalMessage() const { return lastRefusalMessage_; }
  [[nodiscard]] const std::vector<int>& soundingKeys() const { return soundingKeys_; }
  [[nodiscard]] int soundingKeyCount() const { return static_cast<int>(soundingKeys_.size()); }
  // How many semitone rows the axis is currently showing, and the row height in pixels. Exposed so the
  // headless self-test can assert the axis is READABLE rather than merely present: the first version of
  // this axis drew nothing at all because the row height collapsed to 4px and every label was suppressed
  // by a `rowH >= 6` guard, and no existing check could see that.
  [[nodiscard]] int axisRowHeight() const { return rowHeight_; }
  [[nodiscard]] int axisKeyCount() const { return static_cast<int>(layout_.rows.size()); }
  // The seek ruler at the top of the notation pane (docs/09 §9.7). A click or drag on it moves the
  // playhead; the view reports the tick it resolved so the shell can seek the player.
  void setSnapMode(int mode);  // 0 off, 1 beat, 2 measure
  // THE SNAP GRID (the user, 2026-10-24). `setSnapMode`'s three states are superseded by the snap pane's eleven
  // levels. This replaces it for the note edits AND for the snapped guide line — one grid, one arithmetic, so the
  // line the user aims at and the tick the edit lands on cannot disagree.
  void setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure, double bpm);
  // The tick the guide line is drawn at, or -1 when snap is off or the pointer is outside this pane. Exposed for
  // the headless check: whether a line was DRAWN is otherwise invisible to a test.
  [[nodiscard]] std::int32_t snapGuideTick() const { return snapGuideTick_; }
  // Drive the guide the way a mouse move does, and report the tick it resolved. A check that only read
  // `snapGuideTick()` could not tell a working guide from one that never updates.
  [[nodiscard]] std::int32_t snapGuideForCheck(int x);
  // Mirror a snap guide tick pushed from a sibling pane (e.g. EffectRackView) without re-emitting.
  void setSyncedSnapGuide(std::int32_t tick);
  // Note selection, by EVENT IDENTITY rather than screen position, so it survives scrolling, zooming
  // and editing — the property docs/09 §9.5 asks for.
  void setSelectedEvent(int track, std::size_t eventIndex);
  [[nodiscard]] int selectedEventTrack() const { return selectedEventTrack_; }
  [[nodiscard]] std::size_t selectedEventIndex() const { return selectedEventIndex_; }
  [[nodiscard]] bool isNoteSelected(int track, std::size_t eventIndex) const;
  [[nodiscard]] const std::set<std::pair<int, std::size_t>>& selectedNotes() const { return selectedNotes_; }
  struct SelectAllResult {
    bool selectedAllTracks = false;
    int track = -1;
    std::size_t count = 0;
  };
  // Selects all notes in the active track on first invocation, and all notes across every track
  // when invoked again with the track already fully selected (or when no single track is chosen).
  SelectAllResult selectAllNotes();
  void clearSelection();

  [[nodiscard]] std::int32_t playheadTick() const { return playheadTick_; }

  // WHERE TICK 0 SITS IN THIS PANE. Public because "the sequencer timeline and the piano roll are in
  // sync, with the left columns aligned" is a claim about this number and the arrangement's, and a
  // headless check has to compare the two rather than trust a screenshot.
  [[nodiscard]] int originX() const;
  // The tick span the LAYOUT was built over (the core's `lastTick`), and the span the shared axis claims.
  // These must be the same number: the roll's scale is `rollWidth / layoutTickSpan`, so a span that differs
  // from the axis's gives a scale that differs from the axis's, which is exactly the 0.050000 vs 0.050948
  // the panes showed.
  [[nodiscard]] std::uint32_t layoutTickSpan() const { return layout_.lastTick; }
  [[nodiscard]] double axisTickSpan() const;
  // The scale this pane was TOLD by the shell, which is the scale it draws at. Distinct from
  // ffectivePixelsPerTick, which is derived from the layout and therefore carries the layout's own tick
  // span rather than the axis's.
  [[nodiscard]] double axisPixelsPerTick() const;
  // The scale the LAYOUT was BUILT at, measured from the layout itself. Distinct from xisPixelsPerTick,
  // which reports what this pane was TOLD: a layout that was not rebuilt after a zoom reports the new scale
  // while still holding rows and notes computed at the old one, and only this number shows that.
  [[nodiscard]] double layoutPixelsPerTick() const;
  // Where tick 0 is actually drawn, in viewport coordinates. The panes must agree on this as well as on the
  // scale: the same zoom with tick 0 at different xs still draws one timeline in two places.
  [[nodiscard]] int xForTickZero() const;
  // THE X FOR AN ARBITRARY TICK, in this pane's own viewport coordinates — the general form of
  // `xForTickZero` above. PUBLIC because the one position indicator (`playhead_overlay.cpp`) draws a single
  // bar across every pane and asks each pane where ITS version of that tick is: the notation's bar has to
  // sit at the edge of the piano keys rather than at the shared origin, and only this pane knows that map.
  // It was private, and that is why `ui/playhead_overlay.cpp` did not compile.
  [[nodiscard]] int xForTick(std::int32_t tick) const;
  // The pixels-per-tick the LAYOUT was built with, which is not the same as `pixelsPerTick()`: that reads
  // the shared axis, while the layout derives its own scale from `targetWidth / lastTick`. The two differed
  // by ~17x and the notation drew at its own scale while reporting the shared one.
  [[nodiscard]] double effectivePixelsPerTick() const;
  // How wide the KEYS themselves are drawn inside the shared gutter. The gutter is wider than a
  // keyboard so it can line up with the track-control column; the keys keep a keyboard's proportions.
  [[nodiscard]] int keyWidth() const { return kPitchKeyWidth; }
  // WHERE THE DIVIDER IS DRAWN, in this pane's own coordinates: the keyboard's right edge.
  //
  // A DIFFERENT NUMBER FROM `originX()`, deliberately. The user: "I do not want the sequencer divider to be
  // aligned with the timeline divider. I want it to be on the left right at the edge of the piano roll. We
  // just can't have the notation shift over just because we moved the divider though." So the divider is
  // here (56) and the notation starts at the origin (236) — two numbers, and `geometryReport` prints both so
  // the claim is checkable rather than something a reader has to judge from a screenshot.
  [[nodiscard]] int dividerX() const { return kPitchKeyWidth; }
  // THE STRIP BETWEEN THE DIVIDER AND BAR 1 IS GRID, NOT KEYBOARD: a click there must not play a note. Proved
  // at three points across the strip, each over a key row, plus one point inside the keyboard that MUST
  // resolve to a key — so an answer of "no key" cannot come from a probe that simply missed every row.
  [[nodiscard]] bool gridStripIsNotKeyboardForCheck() const;
  // HOW MANY NOTES ARE DRAWN WITH THEIR LEFT EDGE LEFT OF BAR 1, after scrolling the pane so the earliest note
  // sits inside the grid strip beside the keyboard. Zero means the notes are masked at bar 1 as the timeline
  // scrolls — the user's "when notes scroll left they don't continue to display". -1 means the check could not
  // be set up (no song, no layout, or this zoom cannot scroll that far), which must not be read as a pass.
  [[nodiscard]] int notesVisibleLeftOfOriginForCheck();
  // HOW MANY SEMITONE ROWS FALL BELOW THE PANE AFTER THE SPLITTER SHRINKS IT, driven as a real widget resize.
  // Zero is a pass; the user's "whenever the piano roll / effects rack divider moves up or down the notes, and
  // part of the keyboard disappear" is a non-zero answer. -1 means it could not be set up (no song, no layout,
  // or a pane too small for the 2px row floor, where the scrollbar is what serves the extra rows).
  [[nodiscard]] int paneResizeCheck(int deltaPixels);
  // HOW MANY NOTES ARE DRAWN LONGER THAN THEIR OWN EVENT — which can only happen when the Tie that follows a
  // note has been folded into its drawn length. Zero in a song full of tied notes is the user's "note lengths
  // don't seem to match what note length is actually playing"; -1 means it could not be measured.
  [[nodiscard]] int notesDrawnThroughTiesForCheck() const;
  // HOW MANY NOTES ARE DRAWN SHORTER THAN THE SPAN THE FILE ENCODES (`deltaTime`, ties included) — the notch the
  // user reported as "notes stopping short before the next note starts". 0 passes; -1 means it could not be
  // measured.
  [[nodiscard]] int notesDrawnShortOfTheirFileSpanForCheck() const;

  [[nodiscard]] QRect noteDrawnBoundsForCheck(const QRect& r, const akseq::view::NoteRect& note) const {
    return noteDrawnBounds(r, note);
  }

  // Measured, not guessed: the view records its own last paint duration so the frame-time target in
  // docs/17 §17.5 is checkable from the running app rather than argued about.
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }
  [[nodiscard]] int lastNotesPainted() const { return lastNotesPainted_; }
  [[nodiscard]] bool cacheWasReused() const { return cacheReused_; }
  // The tick scale and horizontal scroll, so a sibling view (the effect lanes) can share them. Two
  // views at two scales would be two opinions about where a tick is.
  [[nodiscard]] double pixelScale() const { return pixelsPerTick(); }
  [[nodiscard]] int horizontalOffset() const;

 signals:
  void toolChanged(akseq::ui::PianoRollTool tool);
  void pianoKeyClicked(int key);
  // THE KEY IS UP. Emitted on mouse release after a keyboard press, so the shell can stop the audition —
  // key-on on press, key-off on release, the user's own wording — rather than the old fixed-length blip.
  void pianoKeyReleased();
  void playheadSeeked(std::int32_t tick);
  void noteSelected(int track, std::size_t eventIndex);
  // A committed pitch change or length change. Emitted on RELEASE, not on every mouse move: a drag is
  // one edit, and committing per pixel would fill the undo history with hundreds of entries.
  void notePitchChanged(int track, std::size_t eventIndex, int newKey);
  void noteLengthChanged(int track, std::size_t eventIndex, int ticks);
  // A committed move in TIME, through `moveNoteStart`. (The old `noteStartMoved` signal is GONE: it was
  // declared and connected and emitted NOWHERE - the live commit has always been `noteMoved` - so the
  // shell's handler for it was dead code that wrote a tick without its delta. Removed in the 2026-11-06
  // note-tools audit so signal_audit cannot count a dead connection as a wired feature.)
  // 
  // A committed move anywhere (pitch, start tick, or both)
  void noteMoved(int track, std::size_t eventIndex, int newKey, std::int32_t newTick);
  // A committed drag of a MULTI-SELECTION: every note in `selectedNotes()` moves by the same distance.
  // The selections are the view's own (track, expanded event index) pairs, read by the shell through
  // `selectedNotes()`; the payload deliberately carries only the DELTAS, because a group drag has no
  // single target tick and because the view's axis is the unrolled timeline while the model's is not.
  // The user's report, 2026-11-05: selecting several notes with the Select tool and dragging one moved
  // only the grabbed note (the press cleared the selection), so the gesture they expected did nothing.
  void noteSelectionMoveRequested(int deltaKey, std::int32_t deltaTicks);
  // A committed length resize of a MULTI-SELECTION: every note in `selectedNotes()` changes duration by `deltaTicks`.
  void noteSelectionLengthChanged(int deltaTicks);
  // A committed start resize of a MULTI-SELECTION: every note in `selectedNotes()` shifts start by `deltaStartTicks`.
  void noteSelectionStartResized(std::int32_t deltaStartTicks);
  // A committed instrument change on middle-click over selected/highlighted note(s).
  void noteInstrumentChangeRequested(int program);
  // A committed resize of the START of the note
  void noteStartResized(int track, std::size_t eventIndex, std::int32_t newStartTick, int newDuration);
  // Note duplication (Ctrl-drag)
  void noteDuplicateRequested(int track, std::size_t eventIndex, int newKey, std::int32_t newTick,
                              int duration);
  // Note scissor split (Alt-click)
  void noteSplitRequested(int track, std::size_t eventIndex, std::int32_t splitTick);
  // Note deletion (Right-click release)
  void noteDeleteRequested(int track, std::size_t eventIndex);
  // Note creation on empty grid click
  void noteCreateRequested(int track, int key, std::int32_t tick, int duration = 0);
  // Note extended over next note (slurring and tie)
  void noteLengthExtendedOverNext(int track, std::size_t eventIndex, int newDuration,
                                  std::size_t nextEventIndex);
  void autoSlurChanged(bool enabled);
  void popOutRequested();
  void horizontalScrollMetricsChanged();
  // The shared axis moved here (a zoom or a scroll); the shell re-reads it into every pane.
  void scaleChanged();
  // Hover snap guide tick changed (or -1 when hidden), synced across PianoRollView and EffectRackView.
  void snapGuideChanged(std::int32_t tick);
  // (The old `bodyWidthChanged(int)` signal was emitted from resizeEvent and connected nowhere; the
  // caller that needs the width asks the pane. Removed so signal_audit can stay at zero -- audit UI-06.)

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  // Ctrl+wheel zooms, bare wheel scrolls. The Win32 shell bound Ctrl+wheel to zoom on the waveform pane
  // and had zoom BUTTONS for the notation; this is one idiom covering the same intent, and it is what
  // every other zoomable view does, so it needs no explanation to a user.
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  // The snap guide belongs to the pointer: when the pointer leaves the pane the line goes with it, or the pane
  // would keep advertising a snap position the user is no longer pointing at.
  void leaveEvent(QEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void keyReleaseEvent(QKeyEvent* event) override;

 private:
  void rebuildLayout();
  void updateScrollBars();
  [[nodiscard]] double sequenceLastTick() const;
  [[nodiscard]] double pixelsPerTick() const;
  // The static layer: rows, grid, notes, axis. Rebuilt only when the song, zoom, scroll or size
  // changes, so a playhead tick costs one line rather than 7,000 rounded rectangles.
  void ensureStaticCache();
  void invalidateStaticCache();
  // The piano key column, painted INLINE from the same body offset the rows use. Not a cache: every
  // misalignment this column has had came from a cached pixmap with its own idea of where the rows are.
  // The horizontal scroll is deliberately NOT a parameter: the column is fixed at `originX()` and the body
  // is clipped to start there, so scrolling must not move it.
  void paintKeyColumn(QPainter& p, int bodyY, int rowH);
  // The shared gutter width: the scale's origin when there is one, the old constant otherwise. Every
  // body offset and clip goes through this, so tick 0 is at the same x here as in the arrangement.
  [[nodiscard]] int axisWidth() const;
  [[nodiscard]] std::int32_t tickForX(int x) const;
  void seekFromX(int x);
  // THE ONE KEY-CLICK IMPLEMENTATION, shared by the mouse press and `auditionKeyAtForCheck`. It lights the key
  // and emits; there is no second copy that a check could drive instead of the real path.
  void auditionKey(int key);
  // WHICH KEY IS DRAWN AT THIS POSITION. One function for the press handler and the check, sharing the
  // painter's own `kRulerHeight - scrollY + row.y` offset, so a click cannot land on a different key than the
  // one under the cursor. -1 when the position is not over a key row.
  [[nodiscard]] int keyAt(const QPoint& pos) const;
  [[nodiscard]] int pitchKeyAtY(int y) const;
  // ONE note rectangle calculation, used by both the painter and the hit test. A click that lands on
  // a different note than the one drawn under it is the classic failure of this view, and it is
  // prevented structurally rather than by care: there is no second copy of this arithmetic.
  struct NoteBox {
    QRect rect;
    // EVERYTHING THE NOTE CAN PAINT: `rect` united with the pitch-slide band's own excursion. It equals
    // `rect` for a straight note. VISIBILITY IS DECIDED FROM THIS, not from `rect`: a note bent past the
    // edge of the pane is still being drawn while its bent part is on screen, and a cull that looked only
    // at the un-bent row made the whole note vanish exactly when the user scrolled to follow the bend
    // (their report, 2026-11-11: "they don't stay on screen if they bend so far that the user has to
    // scroll, they disappear").
    QRect bounds;
    bool visible = false;
  };
  [[nodiscard]] NoteBox noteBoxFor(const akseq::view::NoteRect& note) const;
  // THE TOP EDGE OF A NOTE'S DRAWN BODY, in one place: the straight line for a note with no slides, or
  // hold/glide/hold through its pitch slides. `noteShapePath` closes it into the body, `noteDrawnBounds`
  // takes its extent for the cull, and the hit test asks the same closed body — so a note cannot be drawn
  // as one shape and respond as another.
  [[nodiscard]] QPolygonF noteTopEdge(const QRect& r, const akseq::view::NoteRect& note) const;
  // THE PITCH-SLIDE BEND'S OWN EXTENT, as a rectangle. `noteBoxFor` hands it out as `NoteBox::bounds` so
  // the cull and the checks agree about what "on screen" means for a bent note.
  [[nodiscard]] QRect noteDrawnBounds(const QRect& r, const akseq::view::NoteRect& note) const;
  // IS THE POINTER ON THE NOTE AS DRAWN? The drawn body is the hit area. A click on a bend used to miss
  // the note — only the rectangle along its original row was a target — so it fell through to empty grid
  // and Pencil created a NEW note on top of the bend the user was pointing at. Their report, 2026-11-11:
  // "There's an invisible straight note during its note length instead of the bent note object."
  [[nodiscard]] bool noteShapeContains(const QRect& r, const akseq::view::NoteRect& note,
                                       const QPoint& pos) const;
  [[nodiscard]] bool noteShapeIntersectsRect(const QRect& r, const akseq::view::NoteRect& note,
                                             const QRect& test) const;
  // A point the drawn body certainly covers. A straight note's rectangle centre is on it; a bent note's
  // can be off it, which a check that presses on the note cannot tolerate.
  [[nodiscard]] QPoint noteInteriorPoint(const QRect& r, const akseq::view::NoteRect& note) const;
  // THE SHAPE A NOTE IS DRAWN AS, in one place: its rectangle, or the bent band its pitch slides
  // describe. Everything that outlines or fills a note goes through this — the cached body, its rim, its
  // selection outline, and the live drag preview. It exists because those last two were written from the
  // note's RECTANGLE and therefore drew straight through a bend; a single definition is what makes a
  // second one impossible rather than merely unlikely.
  [[nodiscard]] QPainterPath noteShapePath(const QRect& r,
                                           const akseq::view::NoteRect& note) const;
  // THE BEND FIGURE AS NUMBERS: (1) a bent note stays DRAWN when only its bend is inside the pane, and
  // (2) a press on the bend selects that note instead of falling through to empty grid. Both bugs are
  // visible-only, so `tools/render_pane.ps1` carries the measurement (it prints noteOrderReport());
  // a song with no bent note reports "not measured" and must never read as a pass.
  [[nodiscard]] std::string bendFigureReport() const;
  // Commit the drag in progress. Named so the gesture can be checked without Qt mouse events.
  void commitNoteDrag();

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  akseq::view::PianoRollLayout layout_{};
  // THE MEASURE MARKS COME FROM THE SAME FUNCTION THE ARRANGEMENT USES, not from a second scan of the
  // 0xFE events. The notation's ruler previously had no numbers at all — only unlabelled tick marks —
  // so "which bar is this?" was answerable from the arrangement pane and not from the pane a user
  // actually edits in. Building them with `buildSongLayout` on a tiny row height is the cheap way to get
  // the sequence's OWN declared bar numbers (0xFE carries them absolutely, so they are read rather than
  // counted) plus the same synthesis path when a song declares none.
  std::vector<akseq::view::MeasureMark> measures_;
  QString title_;
  Theme theme_ = Theme::dark();

  double pixelsPerTick_ = 0.0;  // 0 = fit to pane
  int rowHeight_ = 10;
  // THE PIANO'S VERTICAL SCALE, in pixels per semitone row, chosen ONCE from the first real pane size and then
  // held: `verticalZoom_` multiplies it, and MOVING THE SPLITTER DOES NOT. The user: "moving that divider
  // should not vertically scale, I think at one point I noticed it was." 0 means "not chosen yet".
  int baseRowHeight_ = 0;
  double verticalZoom_ = 1.0;
  CakewalkZoomWidget* vZoomWidget_ = nullptr;
  CakewalkZoomWidget* hZoomWidget_ = nullptr;
  QWidget* rulerCornerCap_ = nullptr;
  bool hasLayout_ = false;
  double layoutBuiltPpt_ = 0.0;
  bool scaleScrollConnected_ = false;
  // The body width last announced to the shell, so a resize that changes nothing stays silent.
  int reportedBodyWidth_ = -1;

  QPixmap staticCache_;
  // What the static cache was built for. Any mismatch invalidates it — this is the whole mechanism,
  // and keeping it explicit is why the cache cannot silently show a stale song.
  const void* cacheSeq_ = nullptr;
  int cacheSelectedTrack_ = -2;
  int cacheSelectedEventTrack_ = -2;
  std::size_t cacheSelectedEventIndex_ = 0;
  double cachePpt_ = -1.0;
  int cacheScrollX_ = -1;
  int cacheScrollY_ = -1;
  int cacheW_ = -1;
  int cacheH_ = -1;
  int cacheRowHeight_ = -1;
  // The logical rect the static cache was built for, so a note rectangle can be derived identically
  // for painting and for hit-testing without duplicating the arithmetic.
  QRect cacheRect_;
  bool cacheReused_ = false;

  std::int32_t playheadTick_ = 0;
  int snapMode_ = 0;
  // THE SNAP GUIDE (the user, 2026-10-24): the tick the pointer is nearest on the grid, drawn as a vertical line
  // while snap is on. -1 means no line: snap off, or the pointer has left the pane.
  akseq::ui::SnapGrid snapGrid_;
  std::int32_t snapGuideTick_ = -1;
  int snapTicksPerBeat_ = 48;
  int snapBeatsPerMeasure_ = 4;
  double snapBpm_ = 120.0;
  void updateSnapGuide(int x, int y = -1);
  // Snap To rounds `raw` onto the grid; Snap By rounds the distance from `anchor`. One helper, so a move, a resize and
  // the arrow-key nudge cannot apply the two modes differently.
  [[nodiscard]] std::int32_t applySnapToDrag(std::int32_t raw, std::int32_t anchor) const;
  std::string lastRefusal_;
  std::string lastRefusalMessage_;
  int lastRefusalCode_ = 0;
  // The one shared axis. Not owned; null until the shell hands it over.
  const TimelineScale* scale_ = nullptr;
  // The keys sounding at the playhead on the selected track, for the axis highlight. Kept sorted and
  // deduplicated by `setSoundingKeys`, so the paint can binary-search it per row instead of scanning.
  std::vector<int> soundingKeys_;
  bool dragging_ = false;  // the ruler scrub
  // --- note drag / resize ---
  // MOVE is the third kind: a horizontal drag changes WHEN the note sounds, which the format expresses
  // by handing time between the note and the event in front of it. Committed on release through
  // `akseq::edit::moveNoteStart`, one edit per gesture.
  enum class DragKind { None, Pitch, Length, Move, ResizeStart, Create };
  DragKind noteDrag_ = DragKind::None;
  int dragTrack_ = -1;
  std::size_t dragEvent_ = 0;
  QPoint dragOrigin_;
  int dragOriginalKey_ = -1;
  int dragOriginalDuration_ = 0;
  std::int32_t dragOriginalStartTick_ = 0;
  std::int32_t dragOriginalEndTick_ = 0;
  int dragPendingKey_ = -1;
  int dragPendingTicks_ = 0;
  // Where a MOVE would land, in ticks. Set on every mouse move and committed once on release.
  std::int32_t dragPendingTick_ = 0;
  std::int32_t dragPendingStartTick_ = 0;
  bool isDuplicateDrag_ = false;
  // TRUE WHEN THE DRAG IN PROGRESS MOVES THE WHOLE `selectedNotes()` SET. Set at press only when the
  // pressed note is already part of a selection of two or more; the selection is then NOT cleared.
  bool dragIsGroup_ = false;
  int rightClickTrack_ = -1;
  std::size_t rightClickEvent_ = 0;
  bool dragMoved_ = false;
  int selectedEventTrack_ = -1;
  std::size_t selectedEventIndex_ = 0;
  std::set<std::pair<int, std::size_t>> selectedNotes_;
  bool selectingMarquee_ = false;
  QPoint marqueeStart_;
  QRect marqueeRect_;
  PianoRollTool currentTool_ = PianoRollTool::Pencil;

  void updateHoverCursor(const QPoint& pos, Qt::KeyboardModifiers modifiers);
  [[nodiscard]] bool isSlurActiveAt(int track, std::int32_t tick) const;
  [[nodiscard]] bool isSlurActiveInSpan(int track, std::int32_t startTick, std::int32_t endTick) const;
  [[nodiscard]] bool isLegatoActiveAt(int track, std::int32_t tick) const;
  [[nodiscard]] bool allowSlurOverlapInSpan(int track, std::int32_t startTick, std::int32_t endTick) const;
  [[nodiscard]] int maxTinySlurOverlapFor(const akseq::view::NoteRect& other) const;
  [[nodiscard]] int clampMonoLength(int track, std::int32_t startTick, int requestedTicks,
                                    std::size_t excludeEvent, bool ignoreSelected,
                                    bool slurAllowed) const;
  void showInstrumentPopup(const QPoint& globalPos, int currentProgram);
  QStringList programLabels_;
  [[nodiscard]] bool noteIsBent(const akseq::view::NoteRect& note) const noexcept {
    return showNotePitchBends_ && !note.pitchSlides.empty();
  }
  [[nodiscard]] const std::vector<akseq::edit::EffectPoint>& volumePointsForTrack(int track) const;

  bool polyphonicTrackMode_ = false;
  bool driverSupportsSlur_ = true;
  bool driverSupportsLegato_ = false;
  bool autoSlurEnabled_ = false;
  bool showRuler_ = false;
  bool detached_ = false;
  bool showNoteVolumeGradient_ = false;
  bool showNotePitchBends_ = true;
  mutable std::vector<std::vector<akseq::edit::EffectPoint>> trackVolumePoints_;
  mutable std::vector<bool> trackVolumeLoaded_;
  mutable QRect freeBadgeRect_;
  mutable QRect slurBadgeRect_;
  mutable QRect autoSlurBadgeRect_;
  mutable QRect legatoBadgeRect_;
  mutable QRect popOutBadgeRect_;
  // The sequence's own meter and ppqn, so a snap step falls back to something real when the sequence
  // declares no meter at all.
  int meterTicksPerBeat_ = 0;
  int meterBeatsPerMeasure_ = 0;
  int seqPpqn_ = 48;
  double lastPaintMs_ = 0.0;
  int lastNotesPainted_ = 0;
  int selectedTrack_ = -1;
};

}  // namespace akseq::ui
