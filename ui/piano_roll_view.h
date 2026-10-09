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

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/view/piano_roll.h"

#include <QAbstractScrollArea>
#include <QPixmap>

namespace akseq::ui {

class PianoRollView : public QAbstractScrollArea {
  Q_OBJECT

 public:
  explicit PianoRollView(QWidget* parent = nullptr);

  void setSequence(const akseq::codec::akao::Sequence* seq, const QString& title);
  void setTheme(const Theme& theme);
  void setZoom(double pixelsPerTick);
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
  // The seek ruler at the top of the notation pane (docs/09 §9.7). A click or drag on it moves the
  // playhead; the view reports the tick it resolved so the shell can seek the player.
  void setSnapMode(int mode);  // 0 off, 1 beat, 2 measure
  // Note selection, by EVENT IDENTITY rather than screen position, so it survives scrolling, zooming
  // and editing — the property docs/09 §9.5 asks for.
  void setSelectedEvent(int track, std::size_t eventIndex);
  [[nodiscard]] int selectedEventTrack() const { return selectedEventTrack_; }
  [[nodiscard]] std::size_t selectedEventIndex() const { return selectedEventIndex_; }

  [[nodiscard]] std::int32_t playheadTick() const { return playheadTick_; }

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
  void playheadSeeked(std::int32_t tick);
  void noteSelected(int track, std::size_t eventIndex);
  // A committed pitch change or length change. Emitted on RELEASE, not on every mouse move: a drag is
  // one edit, and committing per pixel would fill the undo history with hundreds of entries.
  void notePitchChanged(int track, std::size_t eventIndex, int newKey);
  void noteLengthChanged(int track, std::size_t eventIndex, int ticks);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  // Ctrl+wheel zooms, bare wheel scrolls. The Win32 shell bound Ctrl+wheel to zoom on the waveform pane
  // and had zoom BUTTONS for the notation; this is one idiom covering the same intent, and it is what
  // every other zoomable view does, so it needs no explanation to a user.
  void wheelEvent(QWheelEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;

 private:
  void rebuildLayout();
  void rebuildAxisCache();
  void updateScrollBars();
  [[nodiscard]] double sequenceLastTick() const;
  [[nodiscard]] double pixelsPerTick() const;
  // The static layer: rows, grid, notes, axis. Rebuilt only when the song, zoom, scroll or size
  // changes, so a playhead tick costs one line rather than 7,000 rounded rectangles.
  void ensureStaticCache();
  void invalidateStaticCache();
  [[nodiscard]] int xForTick(std::int32_t tick) const;
  [[nodiscard]] std::int32_t tickForX(int x) const;
  void seekFromX(int x);
  // ONE note rectangle calculation, used by both the painter and the hit test. A click that lands on
  // a different note than the one drawn under it is the classic failure of this view, and it is
  // prevented structurally rather than by care: there is no second copy of this arithmetic.
  struct NoteBox {
    QRect rect;
    bool visible = false;
  };
  [[nodiscard]] NoteBox noteBoxFor(const akseq::view::NoteRect& note) const;

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  akseq::view::PianoRollLayout layout_{};
  QString title_;
  Theme theme_ = Theme::dark();

  double pixelsPerTick_ = 0.0;  // 0 = fit to pane
  int rowHeight_ = 10;
  bool hasLayout_ = false;

  QPixmap axisCache_;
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
  bool dragging_ = false;  // the ruler scrub
  // --- note drag / resize ---
  enum class DragKind { None, Pitch, Length };
  DragKind noteDrag_ = DragKind::None;
  int dragTrack_ = -1;
  std::size_t dragEvent_ = 0;
  QPoint dragOrigin_;
  int dragOriginalKey_ = -1;
  int dragOriginalDuration_ = 0;
  std::int32_t dragOriginalStartTick_ = 0;
  int dragPendingKey_ = -1;
  int dragPendingTicks_ = 0;
  bool dragMoved_ = false;
  int selectedEventTrack_ = -1;
  std::size_t selectedEventIndex_ = 0;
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
