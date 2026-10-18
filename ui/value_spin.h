// ValueSpin — a small integer field for the instrument tab's strips and header block.
//
// WHY NOT QSpinBox. The user reported the step buttons twice: first "not a fan of the left-up and right-down
// buttons, if possible could we stack them where up is on top and down is on bottom", then, after the
// stylesheet route positioned the sub-controls, "The up and down buttons don't look right either." A
// QSpinBox's arrows are drawn by whichever style the stylesheet leaves in charge, and inside this pane that
// produced buttons that did not belong to the strip's own visual language. This widget is a QLineEdit with
// the two buttons PAINTED HERE — stacked, in the Theme's control face / strong border / text colour — so
// they look like the rest of the strip. Typing, the up/down keys, the wheel and the range check are the
// widget's own, and the value is committed on Enter, on focus loss, and immediately on a button press.
//
// IT ALSO SPELLS "no value" THE WAY THIS PANE DOES. The GM program and the kit note both have a real
// "unassigned" state (-1 and 0), shown as the catalog's em dash rather than a zero that would read as a real
// value. `emptyValue` names that state; every other number is clamped into [minimum, maximum].

#pragma once

#include "theme.h"

#include <QLineEdit>
#include <QWidget>

#include <functional>

namespace akseq::ui {

class ValueSpin : public QLineEdit {
 public:
  using Changed = std::function<void(int)>;

  explicit ValueSpin(const Theme& theme, QWidget* parent = nullptr);

  // `emptyValue` must lie inside [minimum, maximum] (or outside it: -1 with 0..127 is the GM program case).
  void configure(int minimum, int maximum, int value, int emptyValue);
  void setTheme(const Theme& theme);
  void setChanged(Changed changed);

  [[nodiscard]] int value() const { return value_; }
  void setValue(int value);
  // What the field displays as its empty state ("—" from the catalog).
  [[nodiscard]] bool isEmptyValue() const { return value_ == emptyValue_; }

  [[nodiscard]] QSize sizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void focusOutEvent(QFocusEvent* event) override;

 private:
  // The two painted buttons live in this strip of the field's right edge.
  static constexpr int kButtonWidth = 15;
  [[nodiscard]] int buttonAt(const QPoint& position) const;  // 1 = up, 2 = down, 0 = not on one
  void step(int delta);
  void commitText();
  void refreshText();

  Theme theme_ = Theme::dark();
  int minimum_ = 0;
  int maximum_ = 127;
  int value_ = 0;
  int emptyValue_ = -1;
  bool hoverUp_ = false;
  bool hoverDown_ = false;
  // THE FIELD IS RE-TEXTED ONLY WHEN IT IS NOT BEING TYPED IN: a `refreshText` while the cursor is in the
  // field would fight the user's keystrokes.
  bool refreshing_ = false;
  Changed changed_;
};

}  // namespace akseq::ui
