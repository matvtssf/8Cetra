// NewSongDialog — the New Song dialog (docs/17 Q5).
//
// The Win32 shell built this BY HAND: `CreateWindowExW` calls for a static label, two combos, an edit, an
// up/down spinner and two buttons, plus a nested `IsDialogMessageW` modal loop. That is a whole dialog
// manager in one function, which is the clearest single example of what the toolkit removes — this file
// is a fraction of the size and every control is a real control.
//
// THE DRIVER LIST IS THE REGISTRY'S, not a hardcoded pair. The user asked for "all drivers listed will be
// 'future' except for FF7", and `config::drivers()` is where that lives — so the dialog cannot offer a
// driver the registry does not have, or omit one it does.
//
// THE TRACK COUNT IS THE SONG'S PART COUNT, not the driver's voice count. They are different numbers —
// the driver's channel count is how many voices the hardware sounds at once, and a song may have more or
// fewer parts than that — and the Song tab shows both. Conflating them would make a dialog that looks like
// it is choosing hardware when it is choosing a part list.

#pragma once

#include "theme.h"

#include "akseq/codec/akao/akao_seq.h"

#include <QDialog>

#include <string>

class QComboBox;
class QLabel;
class QSpinBox;

namespace akseq::ui {

class NewSongDialog : public QDialog {
  Q_OBJECT

 public:
  explicit NewSongDialog(const Theme& theme, QWidget* parent = nullptr);

  [[nodiscard]] std::string driverId() const;
  [[nodiscard]] int trackCount() const;
  // What the dialog will say it is doing, for a headless check.
  [[nodiscard]] QString summary() const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  QComboBox* driver_ = nullptr;
  QSpinBox* tracks_ = nullptr;
  QLabel* driverNote_ = nullptr;
};

// Build a fresh sequence: a tempo event, reverb on, and a default piano program on track 0 (the Win32
// shell's own seeding, ported). Free function rather than a method because a Sequence is a core value and
// the dialog's job is to RETURN it, not to own it.
[[nodiscard]] akseq::codec::akao::Sequence buildNewSong(int trackCount, int defaultProgram = 52);

}  // namespace akseq::ui
