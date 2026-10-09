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

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/edit/effect_lanes.h"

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
  // The lanes belong to the SELECTED track: a lane is per-track by construction.
  void setTrack(int track);
  // The notation's tick scale, shared so the lanes line up with the notes above them. A lane drawn at
  // its own scale would be a second opinion about where a tick is.
  void setSharedScale(double pixelsPerTick, int scrollX);

  [[nodiscard]] int laneCount() const { return static_cast<int>(lanes_.size()); }
  [[nodiscard]] int track() const { return track_; }
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  void rebuildLanes();
  [[nodiscard]] QColor laneColour(akseq::edit::EffectKind kind) const;
  [[nodiscard]] int xForTick(std::int32_t tick) const;  // -1 when there is no shared scale

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  std::vector<akseq::edit::EffectLane> lanes_;
  Theme theme_ = Theme::dark();
  int track_ = -1;
  double sharedPpt_ = 0.0;
  int sharedScrollX_ = 0;
  bool hasLanes_ = false;
  double lastPaintMs_ = 0.0;
};

}  // namespace akseq::ui
