#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"
#include "akseq/config/driver.h"

#include <QWidget>
#include <QString>
#include <QStringList>
#include <vector>
#include <cstdint>

class QLabel;
class QScrollBar;
class QToolButton;

namespace akseq::edit {
class NoteVelocities;
}  // namespace akseq::edit

namespace akseq::ui {

class TrackerGrid;

// TrackerView — Amiga-style pattern/stream grid view for sequence tracks.
class TrackerView : public QWidget {
  Q_OBJECT

 public:
  explicit TrackerView(QWidget* parent = nullptr);
  ~TrackerView() override;

  void setTheme(const Theme& theme);
  void setSequence(const akseq::codec::akao::Sequence* seq);
  void setProgramLabels(const QStringList& labels);
  void setDriver(const akseq::config::MusicSystemDriver* driver);
  // THE PER-NOTE VELOCITY TABLE (2026-11-03 audit). The Impulse Tracker driver keeps a note's velocity in
  // the `NoteVelocities` side table, not in the event's operand: reading `ev.operand` therefore drew 127 for
  // every IT note. Wired by MainWindow beside the effect-lane and rack views. The table is the shell's and
  // must outlive this view — the pointer is not copied.
  void setNoteVelocities(const akseq::edit::NoteVelocities* velocities);
  void setPlayheadTick(std::int32_t tick);
  // Re-resolve the header's two catalog strings after a runtime language switch (the shell's
  // `retranslateUi` walks every pane that owns words of its own).
  void retranslate();

  [[nodiscard]] bool polyphonyExpanded() const noexcept;
  void setPolyphonyExpanded(bool expanded);

  // THE CHANNEL HEADERS' STATE (the user, 2026-10-24): a muted channel's title is struck through and dimmed,
  // a soloed one carries the solo colour. The masks are the SHELL's own — the same pair the arrangement's M/S
  // buttons and the mixer drive — so this pane cannot show a mute the Player is not applying.
  void setMuteSoloState(std::uint64_t mutedMask, std::uint64_t soloMask);

  // HEADLESS SEAMS FOR THE CHANNEL HEADERS (the user, 2026-10-24, gave them three mouse gestures). A check
  // that only called the shell's mute handler would prove the HANDLER works, not that a click on a header
  // reaches it — so these post a REAL QMouseEvent to the grid's viewport at the header's centre and let the
  // normal event path run. `track` is the 0-based model track; the button is Qt::LeftButton /
  // Qt::MiddleButton / Qt::RightButton. False when that track has no column in this view.
  [[nodiscard]] bool clickHeaderForCheck(int track, int button);

 signals:
  void seekRequested(std::int32_t tick);
  void trackSelected(int track);
  // A channel-header gesture: "Left click = toggle mute. Middle Click = Solo that channel. Right click =
  // unmute all channels." The shell applies them through its existing M/S handlers.
  void muteToggleRequested(int track);
  void soloToggleRequested(int track);
  void clearMutesRequested();

 private:
  Theme theme_ = Theme::dark();
  const akseq::codec::akao::Sequence* seq_ = nullptr;
  const akseq::config::MusicSystemDriver* driver_ = nullptr;
  QStringList programLabels_;

  QLabel* title_ = nullptr;
  QWidget* headerBar_ = nullptr;
  QToolButton* expandChordsBtn_ = nullptr;
  TrackerGrid* grid_ = nullptr;
};

}  // namespace akseq::ui
