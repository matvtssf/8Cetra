// EnvelopePane — the SPU envelope of one articulation: its ADSR graph and its eight raw fields.
//
// The graph is not a sketch of an ADSR shape. It is the ACTUAL LEVEL GENERATOR, stepped sample by
// sample: `chip::spu::Envelope::configure(adsrFromFields(fields))`, `keyOn()`, `tick()` — the same code
// the audio uses. So what is on screen cannot disagree with what is heard, which is the whole reason
// this pane is worth having rather than an illustration of what an envelope is supposed to look like.
//
// The eight bytes are shown because the SEQUENCE can override them one field at a time (0xAD..0xB2,
// 0xB7, 0xBB, 0xBF), and a composed register cannot be edited field-wise without decomposing it. The
// model kept them for exactly this.

#pragma once

#include "theme.h"

#include "akseq/play/akao_bank.h"

#include <QWidget>

#include <array>
#include <vector>

class QLabel;
class QSlider;
class QGridLayout;

namespace akseq::ui {

// The ADSR value controls are KNOBS. The class is defined in the .cpp with the painting; the pane only holds
// pointers to it, so a forward declaration is all this header needs.
class Knob;

class EnvelopePane : public QWidget {
  Q_OBJECT

 public:
  explicit EnvelopePane(const Theme& theme, QWidget* parent = nullptr);

  void setTheme(const Theme& theme);
  // RE-READ EVERY WORD FROM THE CATALOG, in whatever language is current NOW. F2 changes the locale at run time;
  // a pane whose text was resolved at construction would keep the old language until the app restarted, which is
  // exactly the half-fix the user complained about ("F2 doesn't change language"). Every word is re-resolved
  // from the SAME key it was built with, so there is never a second copy of a string to keep in step.
  void retranslate();
  // Show one articulation's envelope. Null clears the pane rather than showing a fake curve — an
  // envelope drawn for nothing is a lie about what is selected.
  void setArticulation(const akseq::play::AkaoArticulation* art, int id);
  void clear();

  [[nodiscard]] const std::array<std::uint8_t, 8>& fields() const { return fields_; }
  [[nodiscard]] int pointCount() const { return static_cast<int>(curve_.size()); }
  [[nodiscard]] bool hasCurve() const { return !curve_.empty(); }
  // The level at key-on plus one second, and the level at key-off. Two numbers that make a curve's
  // shape checkable without a picture: a curve that "looks right" and has the wrong sustain level is
  // the failure this pane exists to catch.
  [[nodiscard]] std::int32_t attackLevel() const;
  [[nodiscard]] std::int32_t sustainLevel() const;

  // ---- the LAYOUT, measured rather than asserted (docs/19 item 2) -------------------------------------
  //
  // "Move the labels above the knobs", "reduce the size of the envelope view", "remove the squares" and
  // "keep open space beside it" are four claims about ARRANGEMENT, and a build cannot show any of them. So
  // each is read back off the laid-out widgets:
  //   * `labelsAboveCount` — for how many of the eight fields the label's bottom edge is above its value's
  //     top edge. Geometry, not intent.
  //   * `graphWidth`/`graphHeight` — the reduced graph's own size.
  //   * `openSpaceWidth` — the EMPTY grid cell kept beside the graph for the options still to be added.
  //   * `knobCornersEmpty` — of the four corners of a value control's bounding box, how many are EMPTY (a
  //     different colour from the control's own centre). A round knob has all four empty; a boxed control
  //     has its fill in them. This is the measured form of docs/19 item 2's "squares drawn around the
  //     knobs — let's lose those", reported as the WORST of the eight knobs so one boxed value shows up.
  //     -1 when there is no laid-out control to measure.
  [[nodiscard]] int labelsAboveCount() const;
  [[nodiscard]] int graphWidth() const;
  [[nodiscard]] int graphHeight() const;
  [[nodiscard]] int openSpaceWidth() const;
  [[nodiscard]] int knobCornersEmpty() const;

 signals:
  // THE FIELDS CHANGED — DECLARED, AND DELIBERATELY NOT CONNECTED.
  //
  // This said "the shell owns that", and the shell never owned it: the pane is built by `InstrumentPanel`,
  // which holds the bank as `const AkaoBank*` — there is nothing to write to. So the signal fired and nothing
  // listened, which made eight knobs with drag gestures and a "drag me" cursor into controls that changed a
  // picture and nothing else.
  //
  // THE PANE IS A VIEW, AND NOW SAYS SO. Its own header calls it a faithful render of the level generator
  // (`chip::spu::Envelope::configure(adsrFromFields(fields))`, the same code the audio steps), and that is what
  // it is good at. Making the knobs editable means deciding where a bank edit lives and paying a Player
  // rebuild per coalesced write — a design task, not a wire.
  //
  // The knobs are therefore DISABLED (`setEnabled(false)` on the container), so the affordance matches the
  // behaviour. The signal is kept rather than deleted: whoever builds editing needs it, and an explained
  // signal is a better hint than a missing one.
  void fieldsChanged(const std::array<std::uint8_t, 8>& fields);

 protected:
  // No paintEvent: the graph is a child widget the layout places (`graph_`). Painting it from here is
  // what the earlier version did, with arithmetic that could put the curve over the controls.

 private:
  void rebuildCurve();
  void syncFieldsToWidgets();
  void onWidgetChanged(int fieldIndex);

  Theme theme_ = Theme::dark();
  std::array<std::uint8_t, 8> fields_{};
  std::vector<std::int32_t> curve_;
  int keyOffIndex_ = 0;
  std::int32_t peak_ = 0x7FFF;
  int articulationId_ = -1;
  bool loading_ = false;
  bool hasArticulation_ = false;

  std::array<Knob*, 8> knobs_{};
  std::array<QLabel*, 8> labels_{};
  QLabel* title_ = nullptr;
  // The field grid is kept because the OPEN SPACE is one of its columns: `cellRect` on an empty column is
  // the honest way to report "space was kept" — a widget would be something placed there, and the point is
  // that nothing is.
  QGridLayout* grid_ = nullptr;
  // The graph is a CHILD WIDGET, not a region of this widget's paint. The previous version painted it at
  // `title height + 8 * label height + 24` — arithmetic that is wrong the moment a font changes or a
  // label wraps, and whose failure mode is drawing the curve OVER the controls. A layout cannot do that.
  QWidget* graph_ = nullptr;
};

}  // namespace akseq::ui
