#pragma once

#include "snap_grid.h"
#include "theme.h"

#include <QFrame>
#include <QString>
#include <utility>

class QComboBox;
class QPushButton;

namespace akseq::ui {

class TransportButton;

// SnapPane — the header pane the user asked for on 2026-10-24, between the transport pane and the VU meter:
//
//   [ snap ] [ Smart ▾ ] [3] [.]
//
// The snap toggle is the same glyph the ribbon used to carry (`TransportIcon::Snap`); the dropdown holds the
// user's eleven levels in their own order; "3" is the triplet modifier and "." the dotted one.
//
// MEASURE / TICKS / SECONDS ARE EDITABLE QUANTITIES: "make the text highlight and editable after selecting it
// to enter measure quantity". When one of those three is chosen the two modifier buttons are hidden and the
// dropdown takes their width, becomes editable, and selects its text so the user types the number straight
// away. The three note-value levels above them never become editable — their value is their name.
class SnapPane : public QFrame {
  Q_OBJECT

 public:
  explicit SnapPane(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void retranslate();

  [[nodiscard]] const SnapGrid& grid() const noexcept { return grid_; }
  void setGrid(const SnapGrid& grid);  // applies without emitting, for load/restore

  // HEADLESS SEAMS. The dropdown, the two modifiers and the typed quantity are the whole surface of this pane,
  // so a check has to be able to drive each of them and read back what the pane then says.
  [[nodiscard]] int currentLevelIndex() const noexcept;  // the dropdown row, 0 = Smart
  [[nodiscard]] int levelCount() const noexcept;        // the eleven levels the user listed
  // Clicks the snap switch through the button and reports the grid's enabled state afterwards. The user's report was
  // a switch that "seems disabled", so a check must press the control rather than write the field.
  bool clickSnapToggleForCheck();
  // Press the To / By side the way a user does, so a check drives the control and not the field.
  void setWhenForCheck(SnapWhen when);
  // The two rendered heights in the right-hand stack: the To/By row and the "3" / "." row. They must be equal — half
  // each — and the self-test compares them, because "half" is a ratio that a screenshot can flatter and a number
  // cannot.
  [[nodiscard]] std::pair<int, int> switchRibbonHeightsForCheck() const;
  // HOW MANY TIMES THE LIST'S EDIT MODE WAS ACTUALLY INSTALLED OR REMOVED. `setEditable` tears the combo's line edit down
  // and rebuilds it, and doing that on every grid change is what made the dropdown flash on a click; the self-test holds
  // this number still while levels are re-selected.
  [[nodiscard]] int editModeChangesForCheck() const noexcept;
  void selectLevelForCheck(int index);
  void setTripletForCheck(bool on);
  void setDottedForCheck(bool on);
  [[nodiscard]] QString quantityTextForCheck() const;
  void setQuantityForCheck(int quantity);
  [[nodiscard]] bool quantityEditableForCheck() const;
  [[nodiscard]] int modifiersVisibleForCheck() const;  // 2 when both buttons are shown, 0 when the typed level hides them

 protected:
  void resizeEvent(QResizeEvent* event) override;

 signals:
  // ONE signal: every control here edits the same SnapGrid, and the shell only ever needs to re-read it. A
  // signal per control would invite a caller to listen to three of five and act on a stale grid.
  void gridChanged();

 private:
  void applyGridToWidgets();
  void emitChanged();
  void updateQuantityMode();
  // The snap glyph, coloured by the switch's own state (faint off, primary on) — see the VU meter's mode column.
  void updateSnapIcon();
  [[nodiscard]] QString levelText(SnapUnit unit) const;
  [[nodiscard]] SnapUnit levelAt(int index) const;

  Theme theme_;
  SnapGrid grid_;

  QPushButton* snapButton_ = nullptr;
  QComboBox* levelBox_ = nullptr;
  QPushButton* toButton_ = nullptr;
  QPushButton* byButton_ = nullptr;
  QPushButton* tripletButton_ = nullptr;
  QPushButton* dottedButton_ = nullptr;
  // The chevron that opens the level list (see the .cpp: Qt's stock arrow is invisible on a transparent combo here).
  QPushButton* arrowButton_ = nullptr;

  bool updating_ = false;
  int editModeChanges_ = 0;  // see editModeChangesForCheck
};

}  // namespace akseq::ui
