// DriverChangeDialog — the Song Info pane's "Change" modal: which music system the SEQUENCER is in.
//
// WHY IT IS NOT THE NEW SONG DIALOG'S LIST. That dialog offers every driver in the registry, because a
// song can be WRITTEN for a music system this build cannot play yet — a roadmap entry is a legitimate
// answer to "what is this song for", and its status word is the warning. This dialog answers a different
// question: which driver the sequencer is RUNNING, and a driver that cannot play anything is not a
// possible answer to that. So only `DriverStatus::Current` rows are offered, and today the list holds
// exactly one entry — Final Fantasy VII. That is the user's own expectation ("currently we won't have any
// other options in that modal but it may change as more drivers are supported and unique features are
// introduced"), and it means this dialog needs no status column and no roadmap note: everything it can
// list is playable by construction.
//
// WHAT IS DELIBERATELY ABSENT. The old row in this pane was a dropdown that picked a TARGET driver and did
// nothing with it — its hover hint said "driver migration is not implemented yet: the Change button is a
// placeholder". A control that reports its own uselessness is worse than no control, so the pane now shows
// the driver in force as a readout and puts the choice behind this one button.
//
// THE LIST IS THE REGISTRY'S. Same reason the New Song dialog's is: `config::drivers()` is where "only FF7
// is Current" lives, and a dialog with its own copy would drift from it.

#pragma once

#include "theme.h"

#include <QDialog>

#include <string>

class QComboBox;
class QLabel;
class QPushButton;

namespace akseq::ui {

class DriverChangeDialog : public QDialog {
  Q_OBJECT

 public:
  explicit DriverChangeDialog(const Theme& theme, QWidget* parent = nullptr);

  // Seed the selection from the driver in force, so the dialog opens ON the current answer rather than on
  // whatever happens to be first in the registry.
  void setDriverId(const std::string& id);
  [[nodiscard]] std::string driverId() const;
  [[nodiscard]] bool isSelectedDriverUnlocked() const;
  // What the dialog will say it is doing, for a headless check — the same shape NewSongDialog uses.
  [[nodiscard]] QString summary() const;

 protected:
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_;
  QComboBox* driver_ = nullptr;
  QLabel* capabilityLabel_ = nullptr;
  QLabel* warningLabel_ = nullptr;
  QPushButton* okButton_ = nullptr;
};

}  // namespace akseq::ui
