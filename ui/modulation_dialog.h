// ModulationDialog — the vibrato/tremolo editor (docs/17 Q5), ported element for element from the
// Win32 shell's `drawModulationModal` (app/main.cpp:7314-7448; inventory docs/15 §1.13).
//
// WHAT IT SHOWS, AND WHY THE PICTURE IS NOT DECORATION. The plot is the driver's OWN form out of
// `play::lfoForm`, read through `edit::spanShape` — the same table the player plays — so what is drawn
// is what will be heard. Shape 6, which almost every FF7 vibrato event selects, is an amplitude RAMP
// (docs/10 §10.4): a plain sine, which this project used before the table arrived, would hide the one
// thing the operand chooses.
//
// THE DIALOG DOES NOT WRITE TO THE SEQUENCE. Nothing in this file calls `edit::setModulation`, and no
// Sequence is in scope at all. The dialog REPORTS the values the user chose — `modulationValues()` for
// a caller that reads them after `exec()`, and the `modulationChanged` signal for a caller that applies
// as the user steps, which is what the modal's own hint ("Changes apply immediately.") promises. The
// caller applies them:
//
//     ModulationDialog dialog(theme, span, this);
//     // `span` is the caller's copy: the dialog is handed one span and never looks one up.
//     connect(&dialog, &ModulationDialog::modulationChanged, this,
//             [this, &dialog, span](const ModulationValues& v) {
//               if (akseq::edit::setModulation(seq_, span, v.delay, v.rate, v.shape, v.depth)) {
//                 applyModelChange("modulation");
//                 // The edit recomputes the spans, so the modal must re-find ITS span by IDENTITY —
//                 // track, start tick and kind — exactly as the Win32 handler does
//                 // (app/main.cpp:8349-8358), rather than keep an index that may now mean a
//                 // different span. That is what track(), startTick() and isTremolo() are for.
//               } else {
//                 // setModulation REFUSES rather than guessing (modulation.h:155-181). When it does,
//                 // put the dialog back on what the song actually holds:
//                 dialog.setModulationValues(span.delay, span.rate, span.shape, span.depth);
//               }
//             });
//     dialog.exec();
//
// THREE THINGS THE Win32 MODAL DOES THAT THIS ONE DOES DIFFERENTLY, AND WHY:
//  * "a click anywhere outside the panel dismisses it" (app/main.cpp:8319). The Win32 modal was an
//    overlay painted inside the main window, so it could see that click. A modal QDialog BLOCKS its
//    parent instead, so no such click ever arrives; Qt's own answer to the same intent is Escape —
//    which the hint already names — plus the Close button.
//  * Win32's ten buttons had NO hover or pressed state (docs/15 §1.13). Real QPushButtons have both,
//    taken from the theme, so the port keeps the states Win32 lacked rather than dropping them.
//  * The value readout is a QSpinBox, not a text draw: the same right-aligned number in the same box,
//    but the user can also type it. Stepping is still the modal's own `-`/`+` buttons, so the two
//    buttons that were drawn are the two buttons that are there.
//
// Q_OBJECT IS USED (for `modulationChanged`). ui/CMakeLists.txt sets CMAKE_AUTOMOC, so the Lead's build
// runs moc on this header; the manual verification ran moc explicitly for the same reason.

#pragma once

#include "theme.h"

#include "akseq/edit/effect_lanes.h"  // EffectKind + effectKindName() — `summary()`'s own words. The
                                      // heading's words are CATALOG KEYS (modulation.kind.*), because a
                                      // heading is user-visible text and effectKindName() is not in a
                                      // catalog.
#include "akseq/edit/modulation.h"    // ModulationSpan, ModulationSpan::kNoEvent

#include <QDialog>
#include <QWidget>

#include <array>
#include <cstdint>

class QLabel;
class QPushButton;
class QSpinBox;
class QPaintEvent;
class QShowEvent;

namespace akseq::ui {

// The four settings, in the Win32 modal's own order (delay, rate, shape, depth). A plain value type:
// it is what crosses the dialog boundary, and the dialog owns no part of the model.
struct ModulationValues {
  int delay = 0;  // ticks
  int rate = 0;
  int shape = 6;  // an index into the driver's sixteen forms; 6 is the FF7 songs' own favourite
  int depth = 0;  // bit 7 selects the range, the low bits scale it

  [[nodiscard]] bool operator==(const ModulationValues&) const = default;
};

// The waveform plot: one cycle of the driver's form, with a centre axis — the Win32 modal's
// `m.shapeArea` and the two pens drawn into it. It owns no state but the theme, the kind and the shape
// index, so a shape change is a repaint and nothing else.
//
// NO Q_OBJECT: this widget has no signals and no slots of its own, so it needs no metaobject. It is a
// QWidget subclass overriding paintEvent, which metaclass generation has nothing to do with.
class ModulationShapeView : public QWidget {
 public:
  ModulationShapeView(const Theme& theme, bool tremolo, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  void setShape(int shape);
  [[nodiscard]] int shape() const noexcept { return shape_; }
  // False when this build carries no form for the shape, which is when the Win32 modal drew
  // "shape not carried by this build" instead of a curve. Kept as a predicate so a headless check can
  // ask the question without reading pixels.
  [[nodiscard]] bool showsCurve() const;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  [[nodiscard]] QColor curveColour() const;

  Theme theme_;
  bool tremolo_ = false;
  int shape_ = 6;
};

// The dialog. Fixed at the Win32 modal's own 440x300 and framed with a 1px edge, because it is the
// same panel: the inventory's coordinates are the acceptance checklist, so the layout below is built
// from those numbers with static_asserts that they still add up (see the .cpp).
class ModulationDialog : public QDialog {
  Q_OBJECT

 public:
  ModulationDialog(const Theme& theme, const akseq::edit::ModulationSpan& span,
                   QWidget* parent = nullptr);

  // --- what the user chose: the dialog's whole output -------------------------------------------
  [[nodiscard]] ModulationValues modulationValues() const noexcept { return values_; }

  // The span's IDENTITY, so a caller whose edit recomputed the span list can find the same span again
  // (track, start tick and kind are what the Win32 handler matched on).
  [[nodiscard]] std::uint8_t track() const noexcept { return span_.track; }
  [[nodiscard]] std::int32_t startTick() const noexcept { return span_.startTick; }
  [[nodiscard]] bool isTremolo() const noexcept { return span_.isTremolo; }
  // Whether the song carries a separate depth event (0xB5/0xB9) for this span. `edit::setModulation`
  // REFUSES a depth change when it does not (modulation.h:176-181), so a caller that reports "changed"
  // needs to know before it says so.
  [[nodiscard]] bool spanHasDepthEvent() const noexcept {
    return span_.depthEvent != akseq::edit::ModulationSpan::kNoEvent;
  }

  // Show values the caller actually applied. For the refusal case above: the widgets must go back to
  // what the song holds rather than keep a step the model would not take. Does NOT emit.
  void setModulationValues(const ModulationValues& values);

  // The Win32 step table, as a pure function so a headless check can assert it (app/main.cpp:8336-8339):
  // delay steps by 8 and clamps to a byte, rate and depth step by 1 and clamp, and the SHAPE WRAPS over
  // the driver's sixteen forms instead of clamping.
  static ModulationValues stepped(const ModulationValues& values, int setting, int direction);
  static constexpr int kDelayStep = 8;
  static constexpr int kSettingCount = 4;  // delay, rate, shape, depth
  // The setting's own catalog KEY, in the Win32 modal's own order (app/main.cpp:7402). It answers the
  // key (`modulation.setting.delay` …) rather than the English text, so the display sites — the row label
  // and the two step tooltips — each look up the catalog themselves. See the definition in the .cpp.
  [[nodiscard]] static const char* settingKey(int setting);

  // A one-line dump for a headless check: kind, identity, the four values and whether a curve is drawn.
  [[nodiscard]] QString summary() const;

 signals:
  // Every step or typed value, as the user makes it. The Win32 modal applied each click immediately and
  // re-pointed at its span; a caller connects this to `edit::setModulation` + `applyModelChange` to get
  // exactly that behaviour, and a caller that only wants the end result can ignore it and read
  // `modulationValues()` instead. Either way the sequence is the CALLER's to write.
  void modulationChanged(const ModulationValues& values);

 protected:
  void paintEvent(QPaintEvent* event) override;
  // Centre on the parent window, which is where the Win32 modal was placed: (client - panel) / 2.
  void showEvent(QShowEvent* event) override;

 private:
  void applyStyle();
  void buildLayout();
  [[nodiscard]] QString headingText() const;
  void onSettingEdited(int setting, int value);
  void step(int setting, int direction);
  void pushToWidgets();
  void notifyChanged();

  Theme theme_;
  akseq::edit::ModulationSpan span_;
  ModulationValues values_;
  // True while the widgets are being set FROM `values_`, so a display is not mistaken for an edit —
  // the same guard EnvelopePane uses for the same reason.
  bool loading_ = false;

  QLabel* heading_ = nullptr;
  ModulationShapeView* shape_ = nullptr;
  QLabel* hint_ = nullptr;
  QPushButton* close_ = nullptr;
  std::array<QLabel*, kSettingCount> labels_{};
  std::array<QSpinBox*, kSettingCount> spins_{};
  std::array<QPushButton*, kSettingCount> minus_{};
  std::array<QPushButton*, kSettingCount> plus_{};
};

}  // namespace akseq::ui
