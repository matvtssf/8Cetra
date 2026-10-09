// ArrangementView — the upper pane of the two-pane editor (docs/09 §9.3, docs/17 Q2).
//
// Ported from the Win32 shell's arrangement drawing inside drawApp: one row per channel, each with a
// label and a zoomed-out "region block" summarising that whole track, over a measure ruler.
//
// THE GEOMETRY IS NOT REIMPLEMENTED HERE. Every row rectangle, block rectangle, note blip and measure
// mark comes from akseq::view::buildSongLayout() and trackRowAt() — the same portable functions the
// Win32 shell called and the same ones that make a hit-test assertion possible without a window. This
// view only maps them to QPainter calls and to the theme's colours.
//
// What this replaces: the Win32 version wrote each control's rectangle into an AppState field so a
// later WM_LBUTTONDOWN could hit-test it, which is why the arrangement's own scroll had no upper
// bound and why a lane rectangle could outlive the lane it pointed at. Here the widget owns its
// scroll state and hit-testing goes through trackRowAt(), so neither failure is expressible.

#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/view/song_layout.h"

#include <QAbstractScrollArea>
#include <QPixmap>

#include <array>

namespace akseq::ui {

class ArrangementView : public QAbstractScrollArea {
  Q_OBJECT

 public:
  explicit ArrangementView(QWidget* parent = nullptr);

  void setSequence(const akseq::codec::akao::Sequence* seq);
  void setTheme(const Theme& theme);
  void setSelectedTrack(int track);
  void setMuteSolo(std::uint64_t mutedMask, std::uint64_t soloMask);
  // The mixer. These live on the Player, not in the sequence: gain, pan, mute and solo are playback
  // state, not something a PSF can carry, so they are pushed and never rebuilt.
  void setMixer(int track, int gain, int pan);
  [[nodiscard]] int trackGain(int track) const;
  [[nodiscard]] int trackPan(int track) const;

  [[nodiscard]] int selectedTrack() const { return selectedTrack_; }
  [[nodiscard]] double lastPaintMs() const { return lastPaintMs_; }
  [[nodiscard]] int lastPaintedBlips() const { return lastPaintedBlips_; }

  // The layout is exposed so the shell can assert against the same geometry that was drawn — the
  // property docs/09 §9.14 asks for.
  [[nodiscard]] const akseq::view::SongLayout& layout() const { return layout_; }

 signals:
  void trackSelected(int track);
  void muteToggled(int track);
  void soloToggled(int track);
  void gainChanged(int track, int gain);
  void panChanged(int track, int pan);
  // What the pointer is doing right now, for the status line. A mixer with no readout is a guess.
  void mixerHint(const QString& text);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;

 private:
  void rebuildLayout();
  void updateScrollBars();

  // ONE computation of where a row's parts are, used by the painter AND the hit test. The Win32 shell
  // recomputed these in the paint and again in WM_LBUTTONDOWN, which is why a click could land
  // somewhere the control was not — the failure docs/09 §9.14 calls the classic one for this pane.
  struct RowParts {
    QRect row;
    QRect levelTrack;
    QRect levelFill;
    QRect panTrack;
    QRect panDot;
    QRect mute;
    QRect solo;
    bool controlsVisible = false;
  };
  [[nodiscard]] RowParts rowPartsFor(const akseq::view::TrackRow& row) const;
  [[nodiscard]] int rowAtPoint(const QPoint& pos) const;
  void applyMixerDrag(const QPoint& pos);

  const akseq::codec::akao::Sequence* seq_ = nullptr;
  akseq::view::SongLayout layout_{};
  Theme theme_ = Theme::dark();
  bool hasLayout_ = false;
  int selectedTrack_ = -1;
  std::uint64_t mutedMask_ = 0;
  std::uint64_t soloMask_ = 0;
  int labelWidth_ = 240;
  double lastPaintMs_ = 0.0;
  int lastPaintedBlips_ = 0;
  // Per-track mixer values, kept here so they survive a Player rebuild (which an edit causes) — the
  // same reason the Win32 shell kept them in AppState and pushed them to whatever Player existed.
  // -1 = UNTOUCHED, which is not the same as 0. The Player only applies an override when it is `>= 0`,
  // so -1 means "the song's own volume and pan events stand". Zero-filling these would have set every
  // track's volume to 0 the first time the mixer was pushed — silence for the whole song.
  std::array<int, 64> gain_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  std::array<int, 64> pan_{[] { std::array<int, 64> a{}; a.fill(-1); return a; }()};
  // The drag in progress, if any.
  enum class Drag { None, Level, Pan };
  Drag drag_ = Drag::None;
  int dragTrack_ = -1;
  int hoverTrack_ = -1;
};

}  // namespace akseq::ui
