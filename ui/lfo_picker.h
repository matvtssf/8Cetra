// LfoShapeButton / LfoPickerDialog — pick one of the driver's own LFO forms by looking at it.
//
// The 2026-10-20 user request: *"for the LFO dropdown, let's make it a button and a small modal of
// realtime-rendered modulators in a list can display with their index numbers in their corner"*.
//
// So the FORM field of a modulation node is no longer a drop-down of bare indices. It is a button that shows the
// current form's shape and index; pressing it opens a small dialog listing every form, each drawn from the
// DRIVER'S OWN TABLE (`akseq::play::lfoForm`, the same table the Player steps through), with its index number in
// the corner of its cell. "Realtime-rendered" is literal: the picture is produced by sampling the form rows on
// paint, so what the user picks is the shape the audio will play, not a hand-drawn icon.
//
// The form table belongs to the core (`lfo_forms.h`); this file only paints it. One drawing function is shared by
// the button, the dialog's cells and the self-test's render, so those three cannot disagree about a shape.

#ifndef AKSEQ_UI_LFO_PICKER_H
#define AKSEQ_UI_LFO_PICKER_H

#include "theme.h"

#include <QAbstractButton>
#include <QDialog>
#include <QImage>
#include <QSize>

class QPainter;
class QRectF;

namespace akseq::ui {

// How many forms the picker offers. The driver's table is a 4-bit index (lfoForm masks 0x0F).
inline constexpr int kLfoFormCount = 16;

// Draw `form`'s loop, sampled from the driver's table, normalised into `area`. Returns the y of the centre line
// (the zero the shape is measured from) so a caller can label it. A form this build does not carry is drawn as a
// faint dashed flat line - never as an invented sine.
void paintLfoForm(QPainter& painter, int form, const QRectF& area, const Theme& theme, bool hot);

// The BUTTON: the current form's miniature shape with its index in the corner. Clicking opens LfoPickerDialog;
// `formChosen` fires only when the user accepts a different form.
class LfoShapeButton : public QAbstractButton {
  Q_OBJECT

 public:
  explicit LfoShapeButton(QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void setForm(int form);
  [[nodiscard]] int form() const noexcept { return form_; }
  // The self-test seam: how many entries the modal would list, without showing anything. Building the dialog and
  // counting its cells is the same code the user's press runs, so a dialog that lost its list cannot pass.
  [[nodiscard]] int pickerEntryCountForCheck() const;

 signals:
  void formChosen(int form);

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;

 private:
  Theme theme_ = Theme::dark();
  int form_ = 0;
};

// A rendered grid of every form, for the self-test's screenshot (same paint code as the dialog cells). Written to
// a PNG only when a check asks for it, so a normal run never creates a file.
[[nodiscard]] QImage renderLfoFormGridForCheck(const Theme& theme, QSize cell, int columns = 4);

// The whole MODAL, laid out and shown long enough to grab itself, for the round's visual check. Same dialog class
// the button opens, so the picture cannot be of a look-alike. Only written when a check asks for it.
[[nodiscard]] bool writeLfoPickerDialogShotForCheck(const Theme& theme, int currentForm, const QString& path);

// THE MODAL, CONSTRUCTED BUT NOT SHOWN, for `--shot-dialog lfopicker`. The dialog's class lives in the .cpp, so
// the shell cannot name it; this factory hands back the same instance the Form button opens, which is what a
// photograph of the modal must be. See `dialogForCheck` in shell.cpp.
[[nodiscard]] QDialog* makeLfoPickerDialogForCheck(int currentForm, const Theme& theme, QWidget* parent);

}  // namespace akseq::ui

#endif  // AKSEQ_UI_LFO_PICKER_H
