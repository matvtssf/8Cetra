// Knob — the rotary value control, and the painting both knobs share.
//
// EXTRACTED FROM ui/envelope_pane.cpp so the arrangement's pan pot can be the SAME control. The user, on
// the sequencer round: "we have a knob style already in the sample/instrument tab, feel free to utilize
// it." Two drawings of one knob would drift — the arc's sweep and the indicator's colour are one visual
// language, so they are one function here, and `EnvelopePane`'s eight ADSR knobs and the track list's pan
// knobs all go through it.
//
// THE FLAT KNOB (the user, 2026-10-24): *"redesign the knobs to take their roundness out and keep the track.
// Remove the black backgrounds of them too and their indicator dots. We'll just keep the indicator colour."*
// So the old raised disc is gone (it painted a dark, near-black circular fill on the dark rows, which is
// what the user was objecting to), and the pointer — the short line from the centre to the rim — is gone
// too. What remains is the TRACK (the unfilled 270-degree arc) and the VALUE ARC in the caller's indicator
// colour; the number still sits inside the control because a knob without its value is a knob you have to
// drag to read. Nothing else is filled, so the surface behind the knob shows through and the control cannot
// disagree with the row it sits on.
//
// The sweep is the usual DAW convention: 270 degrees, opening downward, so a label above the knob and a
// value inside it are not crossed by the value arc at either end of the range. Fraction 0 points to the
// lower left, 0.5 straight up, 1.0 lower right.
//
// IT HAS NO Q_OBJECT, ON PURPOSE. A Qt signal would need moc to process the widget's translation unit,
// and AUTOMOC's handling of a Q_OBJECT outside a header is a build-order dependency this control does
// not need; a std::function carries the one notification a knob has.

#pragma once

#include "theme.h"

#include <QLineEdit>
#include <QString>
#include <QWidget>

#include <functional>

namespace akseq::ui {
// THE SHARED KNOB FACE. `rect` is the outer bounding box; `fraction` is 0..1 across the sweep;
// `valueColour` is the arc the value paints (the envelope's accent, the arrangement's override colour);
// `penWidth` is the arc stroke. Draws the unfilled track and the value arc — everything a knob is except
// any text. There is deliberately no body fill and no pointer: see the file header for the user's words.
void paintKnobFace(QPainter& p, const QRectF& rect, const Theme& theme, double fraction,
                   const QColor& valueColour, qreal penWidth);

// The interactive knob, exactly as the envelope pane has always used it: drag vertically, turn with the
// wheel, double-click to type a number.
class Knob : public QWidget {
 public:
  using Changed = std::function<void(int)>;

  // `diameter` is the control's OUTER size. The envelope pane's eight knobs are 34px; the instrument tab's
  // key-map strips are 40px, because the control there sits beside a sample chooser rather than in a dense
  // grid and its value has to be readable at a glance. The sweep scales with the rect.
  Knob(const Theme& theme, int maximum, Changed changed, QWidget* parent, int diameter = 34);

  [[nodiscard]] int value() const { return value_; }
  [[nodiscard]] int minimum() const { return min_; }
  [[nodiscard]] int maximum() const { return max_; }
  void setRange(int minimum, int maximum);

  // SILENT: used when the pane is POPULATING the controls from the model. The pane guards its own writes
  // with `loading_` as well — a knob that reported a change it was merely displaying would mark the bank
  // dirty.
  void setValue(int value);

  // HOW THE VALUE READS ON THE KNOB. Most knobs are their own number, but two cases are not: a sustain
  // MODE is stored as the driver's number (0/3/5/7) while the knob's positions are 0..3, and an "inherit
  // the track's state" detent (a region's pan/reverb) has no number at all. The formatter is display-only:
  // dragging still moves the raw value, and typing still takes the raw value, so nothing downstream has to
  // know a knob can look different from what it stores.
  using Formatter = std::function<QString(int)>;
  void setValueFormatter(Formatter formatter);
  // Centre the readout inside the arc even on compact knobs (< 38px) to match the Instrument Editor style.
  void setCenteredValue(bool centered);

  // THE BODY IS GONE, so there is no longer a per-instance fill to turn on or off. `setBodyVisible` used to
  // let the instrument tab's rows hide the knob's dark disc ("no background colours for the knobs please");
  // the 2026-10-24 redesign removed the disc for every knob instead, and the callers' setBodyVisible(false)
  // calls were removed with it. See the file header for the user's words.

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
  int min_ = 0;
  int max_ = 1;
  int value_ = 0;
  bool centeredValue_ = false;
  Changed changed_;
  Formatter formatter_;
  bool dragging_ = false;
  int dragFromY_ = 0;
  int dragFromValue_ = 0;
  double wheelAccum_ = 0.0;  // fractional wheel notches, kept between events for trackpads
  bool committing_ = false;
  QLineEdit* editor_ = nullptr;
};

}  // namespace akseq::ui
