#include "envelope_preview.h"

// The REAL level generator (chip/spu_adsr.h) and the field encoder (play/akao_bank.h) — the same two
// headers `EnvelopePane` uses, because the point is that this graph and the audio run the same code.
#include "akseq/chip/spu_adsr.h"
#include "akseq/play/akao_bank.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace akseq::ui {

namespace {

// ---- THE PANEL'S FIXED NUMBERS ----------------------------------------------------------------
//
// THE SIZE IS A CONTRACT, NOT A CONSEQUENCE OF THE CONTENT. This preview lives beside the key-map table:
// a panel that grew when a long-release row was highlighted would move the rows under the user's cursor
// (the same reason the pane's graph is a fixed-size child in `EnvelopePane`). 220 x 130 fits beside the
// instrument list at the shell's working window width and leaves the curve enough height to be read.
constexpr int kPreferredWidth = 220;
constexpr int kPreferredHeight = 130;
// The frame is 2px as specified; the plot is inset one frame plus `metrics::kPadSmall`, so the curve never
// touches the border it is drawn against.
constexpr int kFramePixels = 2;
constexpr qreal kFrameWidth = static_cast<qreal>(kFramePixels);
constexpr qreal kCurveWidth = 1.5;

// ---- THE DISPLAY WINDOW, IN 44.1 kHz SAMPLES ---------------------------------------------------
//
// WHAT THE X AXIS SHOWS. Unlike `EnvelopePane` (a fixed one-second-on / one-second-off window), this graph
// runs each stage to ITS OWN END and scales the result to the available width: attack and decay until the
// generator itself reaches Sustain, then a constant hold for the "key is down" stretch, then key-off and
// release until the generator reaches Off. A preview's job is to show the shape of this row's envelope, and
// a fixed window would clip a slow release while spending most of the width on a fast one.
//
// The hold is the one arbitrary number here: 22050 samples (0.5 s) is long enough that the sustain plateau
// reads as a stage rather than as a pause, and short enough that a fast envelope's shape is not dominated
// by a straight line. It is deliberately a constant so the plateau's proportions do not change when a
// different row is highlighted.
constexpr int kSustainHoldSamples = 22050;
// THE CAPS EXIST BECAUSE THE GENERATOR CAN LEGITIMATELY NEVER ADVANCE. A rate of all bits set is the
// documented "never ticks" case (uncertainty U-4 in chip/spu_adsr.h): a frozen attack leaves the envelope
// in Phase::Attack forever, so the attack/decay loop below needs a bound it can reach. The caps bound every
// stage, not only that one register, and two seconds is far longer than any real FF8/FF9 stage this
// preview has to distinguish.
constexpr int kStageCapSamples = 88200;    // 2 s of attack + decay
constexpr int kReleaseCapSamples = 88200;  // 2 s of release

// The level generator's own full scale, fixed rather than normalised to the curve's peak: a curve scaled
// to its own peak would make a quiet envelope and a loud one look identical, which is the comparison a
// preview exists to support. `kEnvelopeMax` is 0x7FFF, the SPU's saturation level.
constexpr double kFullScale = static_cast<double>(akseq::chip::spu::kEnvelopeMax);

}  // namespace

EnvelopePreview::EnvelopePreview(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
  // Fixed VERTICAL policy: the hint's height is the height, whatever the selected row's release is. The
  // width is Preferred so a layout cell wider than 220 uses the extra pixels for the curve (the paint
  // scales to the actual rect) instead of leaving a strip of empty panel.
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

QSize EnvelopePreview::sizeHint() const { return QSize(kPreferredWidth, kPreferredHeight); }

void EnvelopePreview::setTheme(const Theme& theme) {
  theme_ = theme;
  update();
}

void EnvelopePreview::setFields(const std::array<std::uint8_t, 8>& fields) {
  fields_ = fields;
  rebuildCurve();
  update();
}

void EnvelopePreview::setArticulation(const akseq::play::AkaoArticulation* articulation) {
  // Null is the honest empty state, not an all-zero field set: all-zero fields still decode to a real
  // generator curve (fast attack, instant decay, sustain ramp), so drawing them would claim the selection
  // has an envelope when it has none.
  if (articulation == nullptr) {
    clear();
    return;
  }
  setFields(articulation->adsrFields);
}

void EnvelopePreview::clear() {
  fields_ = {};
  curve_.clear();
  keyOffIndex_ = 0;
  update();
}

void EnvelopePreview::rebuildCurve() {
  curve_.clear();
  keyOffIndex_ = 0;

  // THE ACTUAL GENERATOR, exactly as `EnvelopePane::rebuildCurve` builds it: the same struct the audio
  // steps, configured from the same field encoder. This is what makes the picture trustworthy.
  akseq::chip::spu::Envelope env;
  env.configure(akseq::play::adsrFromFields(fields_.data()));
  env.keyOn();

  curve_.reserve(static_cast<std::size_t>(kStageCapSamples + kSustainHoldSamples +
                                           kReleaseCapSamples));

  // ATTACK + DECAY: run until the generator itself says the sustain level has been reached. Pushing the
  // level before ticking (rather than after) is `EnvelopePane`'s order, so the first sample is level 0 —
  // the curve starts on the baseline, as an envelope does.
  for (int i = 0; i < kStageCapSamples && env.phase != akseq::chip::spu::Phase::Sustain; ++i) {
    curve_.push_back(env.level);
    env.tick();
  }

  // THE KEY-HELD PART. The generator has no notion of "the note is still down"; that is what the fixed
  // hold represents, and it is real samples stepped through the same generator (so a sustain stage that
  // is still moving — decreasing or exponential — moves here too).
  for (int i = 0; i < kSustainHoldSamples; ++i) {
    curve_.push_back(env.level);
    env.tick();
  }

  // KEY OFF. `keyOffIndex_` is the index of the first release sample, which is where the vertical marker
  // in the paint goes. Recorded before the release loop because the marker must not drift if the release
  // is capped or ends immediately.
  keyOffIndex_ = static_cast<int>(curve_.size());
  env.keyOff();
  const int releaseStart = static_cast<int>(curve_.size());
  while (env.isOn() && static_cast<int>(curve_.size()) - releaseStart < kReleaseCapSamples) {
    curve_.push_back(env.level);
    env.tick();
  }
  // The release's last step lands on level 0 during a `tick()`, so without this the stroke would stop one
  // sample short of the baseline and read as a release that never finishes. Pushed only when the release
  // really did finish: a capped release must not be drawn as if it reached silence.
  if (env.level == 0 && !curve_.empty() && curve_.back() != 0) {
    curve_.push_back(0);
  }
}

void EnvelopePreview::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  const QRect outer = rect();
  // A cell this small cannot carry a frame, and there is nothing honest to draw instead.
  if (outer.width() < 4 || outer.height() < 4) return;

  // THE PANEL. Fill first, then the 2px frame drawn one pixel inside its own rect so the pen's full width
  // lands on the widget's edge rather than straddling it (which would render as a 1px line on integer
  // widget coordinates).
  p.fillRect(outer, theme_.panelAltBg);
  p.setPen(QPen(theme_.border, kFrameWidth));
  p.setBrush(Qt::NoBrush);
  p.drawRect(QRectF(outer).adjusted(1.0, 1.0, -1.0, -1.0));

  // THE PLOT: the frame's own inner edge plus the project's small pad. Everything after this is drawn in
  // these coordinates, so a resized widget scales the curve to whatever rect it actually got.
  const qreal inset = kFrameWidth + static_cast<qreal>(metrics::kPadSmall);
  const QRectF plot = QRectF(outer).adjusted(inset, inset, -inset, -inset);
  // Tiny cells are a real state during the first layout pass; dividing the curve across a zero-width
  // plot is the divide-by-zero this guard exists for.
  if (plot.width() < 8.0 || plot.height() < 8.0) return;

  // Levels map to the SPU's full scale, 0 at the plot's bottom edge and 0x7FFF at its top: the baseline
  // below IS the zero level, so the empty state and a finished release both sit on the same line.
  const auto yFor = [&plot](std::int32_t level) {
    const double fraction = std::clamp(static_cast<double>(level) / kFullScale, 0.0, 1.0);
    return plot.bottom() - fraction * plot.height();
  };

  // THE BASELINE, always drawn: in the empty state it is the whole graph, and with a curve it is the zero
  // the curve is read against. `gridLine` is the palette's faint line, not a text or border colour.
  const qreal baselineY = yFor(0);
  p.setPen(QPen(theme_.gridLine, 1.0));
  p.drawLine(QPointF(plot.left(), baselineY), QPointF(plot.right(), baselineY));

  // THE EMPTY STATE STOPS HERE. No placeholder curve, no text: the frame and the zero line say "there is
  // nothing selected", and the section that owns this graph supplies the sentence that says why.
  if (curve_.empty()) return;

  // One curve sample cannot fill a line, but the guard keeps the arithmetic below total; a real rebuild
  // always produces thousands of samples.
  if (curve_.size() < 2) return;

  const int columns = std::max(1, static_cast<int>(plot.width()));
  const double plotWidth = plot.width();

  // THE KEY-OFF MARKER: the one vertical line that explains why the curve bends. Faint and dashed, in the
  // same gridLine colour as the baseline — it is a reading aid, not a second data series.
  if (keyOffIndex_ > 0) {
    const double fraction = static_cast<double>(keyOffIndex_) / static_cast<double>(curve_.size());
    const qreal keyOffX = plot.left() + plotWidth * fraction;
    p.setPen(QPen(theme_.gridLine, 1.0, Qt::DashLine));
    p.drawLine(QPointF(keyOffX, plot.top()), QPointF(keyOffX, plot.bottom()));
  }

  // THE CURVE, as the level generator's own staircase. One point per output pixel column (the generator
  // produces tens of thousands of samples; drawing one segment per sample would be thousands of points on
  // top of each other and the shape is what is read). A change between columns is drawn as the step it is
  // in the generator — hold the previous level to the column's x, then a vertical edge — rather than as a
  // slope that the hardware never produces.
  QPainterPath path;
  const std::size_t lastSample = curve_.size() - 1;
  qreal previousY = 0.0;
  for (int column = 0; column <= columns; ++column) {
    // `column == columns` maps to the LAST sample, so the stroke reaches the end of the release; the
    // divisor is `columns` (not `columns - 1`) so the first sample is also column 0's sample.
    const std::size_t sample =
        static_cast<std::size_t>(column) * lastSample / static_cast<std::size_t>(columns);
    const qreal x = plot.left() + plotWidth * (static_cast<double>(column) / static_cast<double>(columns));
    const qreal y = yFor(curve_[sample]);
    if (column == 0) {
      path.moveTo(x, y);
    } else {
      path.lineTo(x, previousY);
      if (y != previousY) path.lineTo(x, y);
    }
    previousY = y;
  }

  p.setPen(QPen(theme_.accentHover, kCurveWidth));
  p.setBrush(Qt::NoBrush);
  p.drawPath(path);
}

}  // namespace akseq::ui
