// Knob — the rotary value control, and the painting both knobs share.
//
// EXTRACTED FROM ui/envelope_pane.cpp so the arrangement's pan pot can be the SAME control. The user, on
// the sequencer round: "we have a knob style already in the sample/instrument tab, feel free to utilize
// it." Two drawings of one knob would drift — the arc's sweep, the body's disc and the pointer's length
// are one visual language, so they are one function here, and `EnvelopePane`'s eight ADSR knobs and the
// track list's pan knobs all go through it.
//
// The sweep is the usual DAW convention: 270 degrees, opening downward, so a label above the knob and a
// value inside it are not crossed by the pointer at either end of the range. Fraction 0 points to the
// lower left, 0.5 straight up, 1.0 lower right.
//
// IT HAS NO Q_OBJECT, ON PURPOSE. A Qt signal would need moc to process the widget's translation unit,
// and AUTOMOC's handling of a Q_OBJECT outside a header is a build-order dependency this control does
// not need; a std::function carries the one notification a knob has.

#pragma once

#include "theme.h"

#include <QLineEdit>
#include <QWidget>

#include <functional>

namespace akseq::ui {

// THE SHARED KNOB FACE. `rect` is the outer bounding box; `fraction` is 0..1 across the sweep;
// `valueColour` is the arc the value paints (the envelope's accent, the arrangement's override colour);
// `penWidth` is the arc stroke. Draws the unfilled track, the value arc, the body disc and the pointer —
// everything a knob is except any text.
void paintKnobFace(QPainter& p, const QRectF& rect, const Theme& theme, double fraction,
                   const QColor& valueColour, qreal penWidth);

// The interactive knob, exactly as the envelope pane has always used it: drag vertically, turn with the
// wheel, double-click to type a number.
class Knob : public QWidget {
 public:
  using Changed = std::function<void(int)>;

  Knob(const Theme& theme, int maximum, Changed changed, QWidget* parent);

  [[nodiscard]] int value() const { return value_; }
  [[nodiscard]] int maximum() const { return max_; }

  // SILENT: used when the pane is POPULATING the controls from the model. The pane guards its own writes
  // with `loading_` as well — a knob that reported a change it was merely displaying would mark the bank
  // dirty.
  void setValue(int value);

  void setTheme(const Theme& theme);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mouseReleaseEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void mouseDoubleClickEvent(QMouseEvent* event) override;

 private:
  void applyUserValue(int value);
  void beginTyping();
  void commitTyping();

  Theme theme_ = Theme::dark();
  int max_ = 1;
  int value_ = 0;
  Changed changed_;
  bool dragging_ = false;
  int dragFromY_ = 0;
  int dragFromValue_ = 0;
  bool committing_ = false;
  QLineEdit* editor_ = nullptr;
};

}  // namespace akseq::ui
