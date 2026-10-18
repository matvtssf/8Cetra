// EnvelopePreview — the ADSR curve of ONE key-map row, drawn compactly beside the row it belongs to.
//
// WHAT THIS IS FOR. The instrument tab's KEY MAP section lists an FF8/FF9 instrument's regions (or drum
// records), and every row carries FOUR envelope bytes that the driver composes over the selected
// articulation's own ADSR words (config/instrument_standard.h `composeInstrumentEnvelope`). A table of
// numbers cannot show whether that row attacks slowly or releases for a second; this widget draws the
// shape instead. It is the key-map's own graph, not a second copy of `EnvelopePane`: that pane is the
// whole envelope editor for one articulation, this is a compact preview of the row under the cursor.
//
// THE CURVE IS THE REAL LEVEL GENERATOR, NOT AN ILLUSTRATION. The same reason `EnvelopePane` gives:
// `chip::spu::Envelope::configure(adsrFromFields(fields))`, `keyOn()`, `tick()` is the code the audio
// steps, so the picture cannot say something the sound does not. A hand-drawn ADSR sketch (straight
// ramps, an invented sustain line) would look plausible and be a second opinion about the hardware's
// exponential curves — exactly the class of defect this project has paid for before.
//
// THE CALLER COMPOSES THE EIGHT FIELDS. A key-map row stores four bytes; the other four (decay rate,
// sustain level, release mode) belong to the articulation. `composeInstrumentEnvelope` states that
// composition once, so this widget receives the already-composed `std::array<std::uint8_t, 8>` the
// driver would send — in the SAME layout `AkaoArticulation::adsrFields` and `adsrFromFields` use. The
// `setArticulation` overload is only the convenience path for an articulation with no row override.
//
// IT HAS NO Q_OBJECT, ON PURPOSE: no signals, no slots, no moc step. The pane pushes fields in through a
// plain method, which is also what keeps it testable in a headless check.
//
// ONE THEME, NO COLOUR LITERALS: every colour comes from `Theme` (border, panelAltBg, gridLine,
// accentHover). Nothing here invents a shade the rest of the shell does not know.

#pragma once

#include "theme.h"

#include <QSize>
#include <QWidget>

#include <array>
#include <cstdint>
#include <vector>

namespace akseq::play {
// Only a pointer is taken, so the definition is not needed here — the .cpp includes the real header.
struct AkaoArticulation;
}  // namespace akseq::play

namespace akseq::ui {

class EnvelopePreview : public QWidget {
 public:
  explicit EnvelopePreview(const Theme& theme, QWidget* parent = nullptr);

  // Re-paint with a new palette. The shell may hand a theme in after construction (the panes are built
  // before the settings file has been read), so this must be safe to call at any time.
  void setTheme(const Theme& theme);

  // The eight AKAO ADSR fields, in the layout `AkaoArticulation::adsrFields` carries and
  // `akseq::play::adsrFromFields` reads: attack rate, decay rate, sustain level, sustain rate, release
  // rate, attack mode, sustain mode, release mode. Rebuilds the curve from the REAL generator.
  void setFields(const std::array<std::uint8_t, 8>& fields);

  // Convenience for "no per-row override": draw the articulation's own stored fields. Null clears, the
  // same honest empty state `clear()` produces — a curve drawn for nothing is a lie about the selection.
  void setArticulation(const akseq::play::AkaoArticulation* articulation);

  // No selection: the frame and a dim baseline only. Deliberately no invented curve and no placeholder
  // text — the key-map section owns its own "no map" sentence, and a second one inside the graph would
  // be a different answer to the same question.
  void clear();

  [[nodiscard]] bool hasCurve() const { return !curve_.empty(); }
  // How many level samples the generator produced for the current fields. This is GENERATOR SAMPLES, not
  // painted points (the paint subsamples to one point per output pixel column). It is exposed because a
  // curve that "looked right" with zero points behind it is indistinguishable from a real one, so a
  // headless check can assert on the number instead of on a picture.
  [[nodiscard]] int pointCount() const { return static_cast<int>(curve_.size()); }

  // About 220 x 130. Constant through every state (empty, short release, long release) because the graph
  // sits beside a table: a panel whose height changed with the selected row would move the row the user
  // is reading. The curve is scaled to the widget's ACTUAL rect, so a cell wider than the hint still
  // uses all of it.
  [[nodiscard]] QSize sizeHint() const override;

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  // One pass of the level generator over a display window: attack and decay until the generator itself
  // says Sustain, a fixed sustain hold (the "key is down" part of the shape), then key-off and release
  // until the generator reports Off — with a cap on each stage so a register whose rate never updates
  // (the all-bits-set case, uncertainty U-4 in chip/spu_adsr.h) cannot make the widget spin.
  void rebuildCurve();

  Theme theme_ = Theme::dark();
  std::array<std::uint8_t, 8> fields_{};
  std::vector<std::int32_t> curve_;
  // Index into `curve_` of the first release sample: where the key-off marker is drawn. 0 when there is
  // no curve (there is no meaningful key-off without one).
  int keyOffIndex_ = 0;
};

}  // namespace akseq::ui
