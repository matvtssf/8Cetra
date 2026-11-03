// EffectLanesView — what each effect is doing, over time, for the selected track (docs/17 Q4).
//
// Ported from the Win32 shell's lane drawing inside drawApp. The data comes from
// akseq::edit::effectLanes(), which already did the hard part: it reads the breakpoints out of the
// sequence and — where a pan LFO is in force — reports the pan lane as a BAND rather than a line, so
// the wobble's centre and its width are both visible at once.
//
// THE MODEL'S OWN WARNING IS RESPECTED HERE. A lane is honest only when the value it draws is a value
// the audio uses, and a track that never touches an effect gets NO lane for it rather than an empty
// one — an empty lane would be drawn flat and would read as "this effect is off", which is a different
// statement from "this effect never appears". So this view draws whatever it is given and invents no
// lanes of its own.

#pragma once

#include "theme.h"
#include "snap_grid.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"

#include "timeline_scale.h"

#include <QAbstractScrollArea>
#include <QPixmap>

#include <vector>

namespace akseq::ui {

class EffectLanesView : public QAbstractScrollArea {
  Q_OBJECT

 public:
  explicit EffectLanesView(QWidget* parent = nullptr);

  void setSequence(const akseq::codec::akao::Sequence* seq);
  void setTheme(const Theme& theme);
  // THE SONG-LEVEL EFFECT'S NAME FOLLOWS THE MACHINE THE SESSION PLAYS THROUGH (2026-11-03 audit). The rack
  // and the Song panel already take the family from the shell; this view hardcoded PlayStation, so on a SNES
  // target its lane said "Reverb" above a tab that said "Echo". Wired by MainWindow beside
  // `EffectRackView::setEffectNameFamily`.
  void setEffectNameFamily(akseq::edit::EffectNameFamily family);
  // THE PER-NOTE VELOCITY EXTENSION (docs/138 §4.6). Null means "this front end has no velocity state",
  // which is exactly what `edit::effectLanes` documents: no Velocity lane is reported at all, rather than
  // one drawn at a fictional 127. A non-null table adds the Velocity lane for this track when the table
  // has entries for it — the shell owns the table and must keep it alive for as long as this view reads
  // it (the pointer is not copied; a rebuilt lane asks the current table).
  void setNoteVelocities(const akseq::edit::NoteVelocities* velocities);
  // The lanes belong to the SELECTED track: a lane is per-track by construction.
  void setTrack(int track);
  // THE ONE SHARED AXIS, the same object the arrangement and the notation read. This view used to be
  // handed a COPY of the notation's scale once per poll (`setSharedScale`), which is a second opinion
  // about where a tick is the moment the two are updated a frame apart. It now reads the axis itself.
  void setScale(const TimelineScale* scale);
  void applyScale();
  // The notation's tick scale, shared so the lanes line up with the notes above them. A lane drawn at
  // its own scale would be a second opinion about where a tick is. Kept for the case where no shared
  // scale has been handed over yet.
  void setSharedScale(double pixelsPerTick, int scrollX);
  // The playhead, at the same tick and on the same axis as the two panes above, so the indicator bar
  // spans all three.
  void setPlayheadTick(std::int32_t tick);
  // THE SNAP GUIDE (the user, 2026-10-24): while snap is on, a vertical line at the grid line nearest the pointer,
  // so the user can see where an automation point will land before it is placed. Same grid as the two panes above.
  void setSnapGrid(const akseq::ui::SnapGrid& grid, int ticksPerBeat, int beatsPerMeasure, double bpm);
  [[nodiscard]] std::int32_t snapGuideTick() const { return snapGuideTick_; }
  [[nodiscard]] std::int32_t snapGuideForCheck(int x);

  [[nodiscard]] int laneCount() const { return static_cast<int>(lanes_.size()); }
  [[nodiscard]] int track() const { return track_; }
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  // The pane had no pointer handling at all before the snap guide; these two are what let a line follow the mouse.
  void mouseMoveEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  void rebuildLanes();
  [[nodiscard]] QColor laneColour(akseq::edit::EffectKind kind) const;
  [[nodiscard]] int xForTick(std::int32_t tick) const;  // -1 when there is no shared scale
  // The shared left gutter: the scale origin when there is one, this view's own label column otherwise.
  [[nodiscard]] int originX() const;
  // The pointer's x, turned into a tick on the same axis the lanes are drawn on.
  [[nodiscard]] std::int32_t tickForX(int x) const;
  void updateSnapGuide(int x);

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  // The shell's per-note velocity table, when it has one. Not owned; see setNoteVelocities.
  const akseq::edit::NoteVelocities* velocities_ = nullptr;
  std::vector<akseq::edit::EffectLane> lanes_;
  Theme theme_ = Theme::dark();
  int track_ = -1;
  // The effect-name vocabulary; PlayStation is the AKAO default until the shell states the running machine.
  akseq::edit::EffectNameFamily nameFamily_ = akseq::edit::EffectNameFamily::PlayStation;
  // The shared axis, when the shell has handed one over. Null means "use `sharedPpt_`".
  const TimelineScale* scale_ = nullptr;
  double sharedPpt_ = 0.0;
  int sharedScrollX_ = 0;
  std::int32_t playheadTick_ = 0;
  bool hasLanes_ = false;
  double lastPaintMs_ = 0.0;
  // THE SNAP GUIDE (the user, 2026-10-24): the shell's grid, the song's metre/tempo, and the tick the line is drawn
  // at (-1 = no pointer, or snap off).
  akseq::ui::SnapGrid snapGrid_;
  std::int32_t snapGuideTick_ = -1;
  int snapTicksPerBeat_ = 48;
  int snapBeatsPerMeasure_ = 4;
  double snapBpm_ = 120.0;
};

}  // namespace akseq::ui
