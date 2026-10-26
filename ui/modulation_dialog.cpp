// ModulationDialog — implementation. See the header for what it is and for the one rule that matters:
// THE DIALOG NEVER WRITES TO THE SEQUENCE. It reports values; the caller applies them.

#include "modulation_dialog.h"

#include "akseq/loc/loc.h"        // akseq::loc::tr — the dialog's labels are catalog keys
#include "akseq/play/lfo_forms.h"  // LfoForm — the driver's own waveform table, not a sine of our own

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QShowEvent>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cstddef>

namespace akseq::ui {

namespace {

// ---------------------------------------------------------------------------------------------
// Geometry: the Win32 modal's own numbers (app/main.cpp:7325-7433), kept literal.
//
// The port is verified against docs/15 §1.13 element by element, and a layout that "merely looks
// right" cannot be checked against a list of coordinates. Qt's layouts own the geometry here — that
// is the point of the toolkit — so these are the numbers the layout is built from, and the
// static_asserts below fail the COMPILE if they stop adding up.
// ---------------------------------------------------------------------------------------------
constexpr int kPanelWidth = 440;
constexpr int kPanelHeight = 300;
constexpr int kMargin = 14;  // the heading's and the waveform's inset from the panel edge

constexpr int kHeadingTop = 10;
constexpr int kHeadingHeight = 22;  // {top+10, top+32}

constexpr int kShapeTop = 40;
constexpr int kShapeHeight = 110;  // {top+40, top+150}

constexpr int kRowTop = kShapeTop + kShapeHeight + 12;  // 162: shapeArea.bottom + 12
constexpr int kRowHeight = 26;

constexpr int kRowLeft = 20;      // the setting label's left edge
constexpr int kLabelWidth = 90;   // the label box runs 20..110
constexpr int kValueLeft = 112;   // the value readout runs 112..190, right-aligned
constexpr int kValueWidth = 78;
constexpr int kMinusLeft = 202;    // m.minus[i]
constexpr int kPlusLeft = 234;     // m.plus[i]
constexpr int kButtonWidth = 26;
constexpr int kButtonHeight = 20;  // y+3 inside a 26px row

constexpr int kLabelValueGap = kValueLeft - (kRowLeft + kLabelWidth);   // 2
constexpr int kValueButtonGap = kMinusLeft - (kValueLeft + kValueWidth);  // 12
constexpr int kButtonGap = kPlusLeft - (kMinusLeft + kButtonWidth);       // 6

constexpr int kCloseLeft = 356;  // panel width - 84
constexpr int kCloseWidth = 70;  // to panel width - 14
constexpr int kCloseTop = 266;   // panel height - 34
constexpr int kBottomHeight = 22;
constexpr int kHintLeft = 16;
constexpr int kHintWidth = 328;  // {16, 344}: 12px of air before the Close button
constexpr int kBottomMargin = kPanelHeight - (kCloseTop + kBottomHeight);        // 12

// The vertical stack: heading, its gap, the waveform, its gap, the four rows, the Close row. Nothing
// is derived at run time, so the whole panel is these constants.
constexpr int kHeadingShapeGap = kShapeTop - (kHeadingTop + kHeadingHeight);  // 8
constexpr int kShapeRowGap = kRowTop - (kShapeTop + kShapeHeight);            // 12
constexpr int kRowsHeight = ModulationDialog::kSettingCount * kRowHeight;      // 104

static_assert(kRowLeft + kLabelWidth + kLabelValueGap == kValueLeft,
              "the value readout must land at the Win32 modal's x = 112");
static_assert(kValueLeft + kValueWidth + kValueButtonGap == kMinusLeft,
              "the minus button must land at the Win32 modal's x = 202");
static_assert(kMinusLeft + kButtonWidth + kButtonGap == kPlusLeft,
              "the plus button must land at the Win32 modal's x = 234");
static_assert(kCloseLeft + kCloseWidth == kPanelWidth - kMargin,
              "Close must end where the Win32 modal's did: 14px from the right edge");
static_assert(kHintLeft + kHintWidth + 12 == kCloseLeft,
              "the hint box must end 12px before Close, as the Win32 modal's rects did");
static_assert(kRowTop + kRowsHeight == kCloseTop,
              "the four setting rows must end exactly where the Close row begins");
static_assert(kHeadingTop + kHeadingHeight + kHeadingShapeGap == kShapeTop,
              "the waveform must start at the Win32 modal's top+40");
static_assert(kShapeTop + kShapeHeight + kShapeRowGap == kRowTop,
              "the first setting row must start at the Win32 modal's top+162");
static_assert(kHeadingTop + kHeadingHeight + kHeadingShapeGap + kShapeHeight + kShapeRowGap +
                      kRowsHeight + kBottomHeight + kBottomMargin ==
                  kPanelHeight,
              "the panel's own height must be the sum of its parts: 440x300, no scroll and no slack");

// The two modulation colours used to be named here, with a comment explaining that the theme had no token
// for them and this file was not allowed to add one. That is no longer true: `Theme::effectVibrato` and
// `Theme::effectTremolo` exist, they carry exactly these values, and `curveColour()` reads them. The
// constants are gone rather than kept as a second copy — a second copy is how this dialog and the lane
// view could have drifted apart while both claimed to match the Win32 build.

// The four settings addressed by index, in one vocabulary: the widgets, the step table and the value
// struct all speak it, so there is one place that knows delay is slot 0.
int slotValue(const ModulationValues& values, int setting) {
  switch (setting) {
    case 0: return values.delay;
    case 1: return values.rate;
    case 2: return values.shape;
    case 3: return values.depth;
    default: return 0;
  }
}

void setSlot(ModulationValues& values, int setting, int value) {
  switch (setting) {
    case 0: values.delay = value; break;
    case 1: values.rate = value; break;
    case 2: values.shape = value; break;
    case 3: values.depth = value; break;
    default: break;
  }
}

// Each slot's raw range. Every one of the four is a byte the format stores (modulation.h:38-41), so
// 0..255 is the honest range and the spin box cannot propose a value the operand could not hold.
int slotRangeHigh(int setting) { return setting == 2 ? 15 : 255; }

}  // namespace

// ---------------------------------------------------------------------------------------------
// ModulationShapeView
// ---------------------------------------------------------------------------------------------

ModulationShapeView::ModulationShapeView(const Theme& theme, bool tremolo, QWidget* parent)
    : QWidget(parent), theme_(theme), tremolo_(tremolo) {}

void ModulationShapeView::setTheme(const Theme& theme) {
  theme_ = theme;
  update();
}

void ModulationShapeView::setShape(int shape) {
  // Masked the way the driver masks it (`lfoForm()` does `index & 0x0F`), so the picture cannot
  // disagree with the form the player would read for the same operand.
  const int masked = shape & 0x0F;
  if (masked == shape_) return;
  shape_ = masked;
  update();
}

bool ModulationShapeView::showsCurve() const {
  const akseq::play::LfoForm* form = akseq::play::lfoForm(static_cast<unsigned>(shape_));
  return form != nullptr && form->count > 3;
}

QColor ModulationShapeView::curveColour() const {
  // From the theme. These were file-scope constants with a comment saying the theme had no token and this
  // file could not add one — true when it was written, false now: `effectVibrato`/`effectTremolo` exist,
  // and they are the SAME values this dialog and EffectLanesView were both duplicating. One pair of
  // numbers, one home, so a curve here and its lane above can no longer drift apart.
  return tremolo_ ? theme_.effectTremolo : theme_.effectVibrato;
}

void ModulationShapeView::paintEvent(QPaintEvent*) {
  // The Win32 modal's shapeArea: a well, a centre axis, then one cycle of the driver's form.
  const QRect area = rect();
  if (area.width() < 2 || area.height() < 2) return;

  QPainter p(this);
  // THE WELL IS A CARD SURFACE, NOT THE WINDOW'S DARKEST. Win32 filled it with RGB(14,16,22) - which is
  // this theme's windowBg, i.e. the near-black the user asked to remove. The curve pane is a readout, so it
  // takes `panelAltBg` (the same surface a dialog card uses) and a hairline rim to keep it reading as a
  // distinct pane on the panel behind it. The curve colour itself is unchanged.
  p.fillRect(area, theme_.panelAltBg);
  p.setPen(QPen(theme_.border, 1));
  p.drawRect(area.adjusted(0, 0, -1, -1));

  const int midY = area.top() + area.height() / 2;
  p.setPen(QPen(theme_.gridLineStrong, 1));
  p.drawLine(area.left(), midY, area.right(), midY);

  const akseq::play::LfoForm* form = akseq::play::lfoForm(static_cast<unsigned>(shape_));
  if (form == nullptr || form->count <= 3) {
    // The Win32 fallback, kept even though `lfoForm()` masks its index and answers all sixteen of them
    // (so this branch is unreachable today). A picture that silently drew the wrong form for an index
    // this build does not carry would be worse than saying so.
    p.setPen(theme_.warning);
    p.drawText(QRect(area.left() + 6, midY - 10, area.width() - 12, 20),
               Qt::AlignLeft | Qt::AlignVCenter,
               QString::fromStdString(akseq::loc::tr("modulation.shape.unsupported")));
    return;
  }

  // ONE CYCLE, NOT A SINE. `samples` is the form's own loop length, and the values are its int16
  // amplitudes at 0x2000 == 1.0 (lfo_forms.h:30). The Win32 plotting arithmetic is kept as it was —
  // including the truncating casts — so the port draws the same pixels as the shell it replaces.
  const std::size_t loopLength = form->count - 3 - form->loopStart;
  const std::size_t samples = loopLength;
  const int width = area.width() - 1;
  const int half = area.height() / 2 - 4;

  p.setPen(QPen(curveColour(), 1));
  bool started = false;
  int previousX = 0;
  int previousY = 0;
  for (std::size_t i = 0; i < samples; ++i) {
    const std::size_t step = form->loopStart + i;
    const int value = form->values[step < form->count ? step : form->count - 1];
    const int x =
        area.left() +
        static_cast<int>(static_cast<double>(i) / (samples > 1 ? samples - 1 : 1) * width);
    const int y = midY - static_cast<int>(static_cast<double>(value) / 32768.0 * half);
    if (!started) {
      started = true;
    } else {
      p.drawLine(previousX, previousY, x, y);
    }
    previousX = x;
    previousY = y;
  }
}

// ---------------------------------------------------------------------------------------------
// ModulationDialog
// ---------------------------------------------------------------------------------------------

ModulationDialog::ModulationDialog(const Theme& theme, const akseq::edit::ModulationSpan& span,
                                   QWidget* parent)
    : QDialog(parent), theme_(theme), span_(span) {
  values_.delay = span.delay;
  values_.rate = span.rate;
  // The shape is an index into the driver's sixteen forms and the driver MASKS the operand, so a song
  // whose byte is above 15 names the form at its low nibble. The dialog shows that index rather than a
  // number no form answers to; stepping from the raw byte was `(shape + step + 16) % 16` in Win32
  // (app/main.cpp:8338), which is the same nibble, so the two still agree on the next shape.
  values_.shape = span.shape & 0x0F;
  values_.depth = span.depth;

  setWindowTitle(headingText());  // there is no title bar, but the accessibility tree has a name
  setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
  setModal(true);
  setFixedSize(kPanelWidth, kPanelHeight);
  setFont(theme_.uiFont(0));  // the Win32 modal's -14px uiFace(), at the theme's own scale

  buildLayout();
  applyStyle();
  pushToWidgets();
}

QString ModulationDialog::headingText() const {
  // The Win32 heading was `"%s  -  track %u  -  tick %d"` with "Tremolo"/"Vibrato" hardcoded
  // (app/main.cpp:7353-7355). The model's effectKindName() answers the same two words, but it is core data
  // with no catalog behind it — and a heading is user-visible text, so the two words come from the
  // catalog's own `modulation.kind.*` keys here rather than from the model's untranslated names.
  // (effectKindName() is still the right answer for `summary()`, which is a headless dump rather than UI.)
  const QString kind = QString::fromStdString(
      akseq::loc::tr(span_.isTremolo ? "modulation.kind.tremolo" : "modulation.kind.vibrato"));
  return QString::fromStdString(akseq::loc::tr(
      "modulation.title", {{"kind", kind.toStdString()},
                           {"track", std::to_string(static_cast<unsigned>(span_.track) + 1)},
                           {"tick", std::to_string(span_.startTick)}}));
}

void ModulationDialog::buildLayout() {
  auto* root = new QVBoxLayout(this);
  root->setContentsMargins(0, 0, 0, 0);
  root->setSpacing(0);

  // --- the heading (element 3) ---------------------------------------------------------------
  root->addSpacing(kHeadingTop);
  heading_ = new QLabel(headingText(), this);
  heading_->setObjectName(QStringLiteral("modHeading"));
  {
    auto* row = new QWidget(this);
    row->setFixedHeight(kHeadingHeight);
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(kMargin, 0, kMargin, 0);
    lay->setSpacing(0);
    lay->addWidget(heading_);
    root->addWidget(row);
  }

  // --- the waveform (elements 4-7) ------------------------------------------------------------
  root->addSpacing(kHeadingShapeGap);
  shape_ = new ModulationShapeView(theme_, span_.isTremolo, this);
  shape_->setShape(values_.shape);
  {
    auto* row = new QWidget(this);
    row->setFixedHeight(kShapeHeight);
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(kMargin, 0, kMargin, 0);
    lay->setSpacing(0);
    lay->addWidget(shape_);
    root->addWidget(row);
  }

  // --- the four settings rows (elements 8-11) -------------------------------------------------
  root->addSpacing(kShapeRowGap);
  for (int i = 0; i < kSettingCount; ++i) {
    auto* row = new QWidget(this);
    row->setFixedHeight(kRowHeight);
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(kRowLeft, 0, kMargin, 0);
    lay->setSpacing(0);

    auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(settingKey(i))), this);
    label->setObjectName(QStringLiteral("modSetting"));
    label->setFixedWidth(kLabelWidth);
    labels_[static_cast<std::size_t>(i)] = label;
    lay->addWidget(label);

    lay->addSpacing(kLabelValueGap);
    auto* spin = new QSpinBox(this);
    // NO SPIN ARROWS: the Win32 modal had none either — its two drawn buttons were the `-` and the `+`
    // on the right of this box, and they are still the two buttons that step the value. What the spin
    // box adds is the ability to TYPE the number, which is why it is a real control and not a painted
    // readout. It keeps the right alignment and the width the readout had.
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    spin->setFixedWidth(kValueWidth);
    spin->setRange(0, slotRangeHigh(i));
    spin->setSingleStep(i == 0 ? kDelayStep : 1);
    // Value changes are applied when the value is committed, not on every keystroke: digits typed into
    // a live-applying dialog would otherwise walk the sequence through 1, 12, 128 on the way to 1280.
    spin->setKeyboardTracking(false);
    // The tooltip names the two buttons drawn below, which are glyphs, so the sentence keeps its
    // placeholder-free form in the catalog.
    spin->setToolTip(QString::fromStdString(akseq::loc::tr("modulation.value.hint")));
    spins_[static_cast<std::size_t>(i)] = spin;
    lay->addWidget(spin);

    lay->addSpacing(kValueButtonGap);
    auto* minus = new QPushButton(QStringLiteral("-"), this);  // the Win32 literal, an ASCII hyphen
    minus->setFixedSize(kButtonWidth, kButtonHeight);
    minus->setAutoDefault(false);
    // Win32's buttons were mouse-only and never took focus; the keyboard path is typing into the value.
    minus->setFocusPolicy(Qt::NoFocus);
    minus_[static_cast<std::size_t>(i)] = minus;
    lay->addWidget(minus);

    lay->addSpacing(kButtonGap);
    auto* plus = new QPushButton(QStringLiteral("+"), this);
    plus->setFixedSize(kButtonWidth, kButtonHeight);
    plus->setAutoDefault(false);
    plus->setFocusPolicy(Qt::NoFocus);
    plus_[static_cast<std::size_t>(i)] = plus;
    lay->addWidget(plus);

    lay->addStretch(1);  // nothing else in the row; the row's right edge is the panel margin
    root->addWidget(row);

    connect(spin, &QSpinBox::valueChanged, this,
            [this, i](int value) { onSettingEdited(i, value); });
    connect(minus, &QPushButton::clicked, this, [this, i]() { step(i, -1); });
    connect(plus, &QPushButton::clicked, this, [this, i]() { step(i, +1); });

    // The two step buttons' tooltips (and, from them, the accessible names). "Decrease delay" is a whole
    // sentence with the setting's own word substituted, so a translator can put the verb where its
    // language wants it. `settingKey()` answers the catalog KEY and the lookup happens here, at the
    // display site — the same split envelope_pane.cpp uses for `envelope.field.*`.
    const QString setting = QString::fromStdString(akseq::loc::tr(settingKey(i)));
    minus->setToolTip(QString::fromStdString(
        akseq::loc::tr("modulation.tooltip.decrease", {{"setting", setting.toStdString()}})));
    plus->setToolTip(QString::fromStdString(
        akseq::loc::tr("modulation.tooltip.increase", {{"setting", setting.toStdString()}})));
    minus->setAccessibleName(minus->toolTip());
    plus->setAccessibleName(plus->toolTip());
  }

  // --- the hint and Close (elements 12-13) ----------------------------------------------------
  // No spacing is added here: the static_asserts above prove the rows already end at kCloseTop.
  hint_ = new QLabel(QString::fromStdString(akseq::loc::tr("modulation.hint")), this);
  hint_->setObjectName(QStringLiteral("modHint"));
  hint_->setFixedWidth(kHintWidth);
  // "Close" is the catalog's own word for a dialog's close button (`driver.dialog.close`), reused rather
  // than proposed a second time: the Win32 modal hardcoded the same word (app/main.cpp:7439).
  close_ = new QPushButton(QString::fromStdString(akseq::loc::tr("driver.dialog.close")), this);
  close_->setFixedSize(kCloseWidth, kBottomHeight);
  close_->setAutoDefault(false);
  close_->setDefault(false);
  {
    auto* row = new QWidget(this);
    row->setFixedHeight(kBottomHeight);
    auto* lay = new QHBoxLayout(row);
    lay->setContentsMargins(kHintLeft, 0, kMargin, 0);
    lay->setSpacing(0);
    lay->addWidget(hint_);
    lay->addStretch(1);
    lay->addWidget(close_);
    root->addWidget(row);
  }
  root->addSpacing(kBottomMargin);

  // ACCEPT, NOT REJECT: the shell applies the values only when exec() returns Accepted (it reads
  // `modulationValues()` right after), so a Close that rejected silently discarded every edit the
  // user had dialled — the dialog's own hint promised the opposite. Escape still rejects, the way
  // every modal here treats cancelling. The live path — `modulationChanged` applying as a knob
  // turns — needs its connect on the shell side and is not wired yet.
  connect(close_, &QPushButton::clicked, this, &QDialog::accept);
}

void ModulationDialog::applyStyle() {
  // THE SHARED DIALOG SHEET, THEN THIS MODAL'S OWN TWO DIFFERENCES. This dialog used to carry a
  // buttons-only stylesheet and no dialog rule at all, so the shell's global
  // `QMainWindow, QWidget { background: @window; }` filled the whole 440x300 panel and every layout row
  // with windowBg #0e1015 - the "huge black body/curve pane" in the before screenshots. Applying the
  // shared sheet brings the dialog surface, the transparent child containers and the text colours; the
  // rules appended below keep the two things this modal deliberately does differently from other dialogs
  // (a borderless value readout and a compact square stepper).
  //
  // Every token goes in ONE multi-argument arg() chain on purpose, in the SAME order the shared sheet
  // documents: a chained single-argument arg() replaces the LOWEST-numbered placeholder, so inserting a
  // token silently renumbers every later one - the failure docs/17 §17.9.1 records from applyTheme().
  setStyleSheet(theme_.dialogStyleSheet() +
                QStringLiteral("QPushButton { background: %1; color: %2; border: none;"
                               " border-radius: %3px; padding: 0px; }"
                               "QPushButton:hover { background: %4; }"
                               "QPushButton:pressed { background: %5; }"
                               // The value readout was TEXT on the panel in Win32, with no box: it had
                               // no frame, so this spin box has none either - and no near-black fill.
                               "QSpinBox { background: transparent; color: %2; border: none;"
                               " padding: 0px; }"
                               "QSpinBox:focus { border: none; }"
                               "QLabel#modHeading { color: %2; }"
                               "QLabel#modSetting { color: %6; }"
                               "QLabel#modHint { color: %6; }")
                    .arg(theme_.controlBg.name(), theme_.textPrimary.name())
                    .arg(metrics::kRadiusSmall)
                    .arg(theme_.controlBgHover.name(), theme_.controlBgPressed.name(),
                         theme_.textDim.name()));
}

void ModulationDialog::paintEvent(QPaintEvent*) {
  // The panel and its 1px edge, which the Win32 modal drew as four one-pixel FillRect strips
  // (app/main.cpp:7335-7343) — the same frame, drawn as one rectangle the toolkit clips correctly.
  QPainter p(this);
  const QRect area = rect();
  p.fillRect(area, theme_.panelBg);
  p.setPen(theme_.borderStrong);
  p.drawRect(area.adjusted(0, 0, -1, -1));
}

void ModulationDialog::showEvent(QShowEvent* event) {
  QDialog::showEvent(event);
  // The Win32 modal was centred on the client area: (client - 440) / 2 across, (client - 300) / 2 down
  // (app/main.cpp:7327-7328). A frameless dialog is placed by the window manager, so it says so here.
  if (QWidget* host = parentWidget()) {
    const QRect hostArea = host->window()->geometry();
    move(hostArea.center() - QPoint(width() / 2, height() / 2));
  }
}

void ModulationDialog::setModulationValues(const ModulationValues& values) {
  values_ = values;
  values_.shape &= 0x0F;  // the same nibble the driver reads, so the widget can never show more
  pushToWidgets();
  if (shape_ != nullptr) shape_->setShape(values_.shape);
}

// The four setting labels, in the Win32 modal's own order (app/main.cpp:7402). This answers the catalog
// KEY, not the English word: the header documents that contract, the headless `summary()` is unaffected
// (it prints the values, not the names), and every display site looks the key up. Keeping the key here
// rather than the text is what lets one word serve both the row label and the tooltip sentence.
const char* ModulationDialog::settingKey(int setting) {
  switch (setting) {
    case 0: return "modulation.setting.delay";
    case 1: return "modulation.setting.rate";
    case 2: return "modulation.setting.shape";
    case 3: return "modulation.setting.depth";
    default: return "";
  }
}

ModulationValues ModulationDialog::stepped(const ModulationValues& values, int setting, int direction) {
  // The Win32 handler's per-setting step (app/main.cpp:8336-8339), kept exactly:
  //   delay +- 8, clamped to a byte;  rate +- 1, clamped;  shape +- 1, WRAPPING over sixteen forms;
  //   depth +- 1, clamped (the depth is a byte whose top bit selects the range).
  ModulationValues next = values;
  switch (setting) {
    case 0: next.delay = std::clamp(values.delay + direction * kDelayStep, 0, 255); break;
    case 1: next.rate = std::clamp(values.rate + direction, 0, 255); break;
    case 2: next.shape = (values.shape + direction + 16) % 16; break;
    case 3: next.depth = std::clamp(values.depth + direction, 0, 255); break;
    default: break;
  }
  return next;
}

void ModulationDialog::onSettingEdited(int setting, int value) {
  if (loading_) return;  // a display, not an edit
  setSlot(values_, setting, value);
  notifyChanged();
}

void ModulationDialog::step(int setting, int direction) {
  const ModulationValues next = stepped(values_, setting, direction);
  if (next == values_) return;  // an increment at a clamped edge is not a change
  values_ = next;
  pushToWidgets();
  notifyChanged();
}

void ModulationDialog::pushToWidgets() {
  loading_ = true;
  for (int i = 0; i < kSettingCount; ++i) {
    auto* spin = spins_[static_cast<std::size_t>(i)];
    if (spin != nullptr) spin->setValue(slotValue(values_, i));
  }
  loading_ = false;
}

void ModulationDialog::notifyChanged() {
  if (shape_ != nullptr) shape_->setShape(values_.shape);
  emit modulationChanged(values_);
}

QString ModulationDialog::summary() const {
  // A headless check can read this instead of a screenshot: the identity, the four values, and whether
  // the picture is a curve (i.e. whether this build carries the form the shape names).
  return QStringLiteral("%1 track=%2 tick=%3 delay=%4 rate=%5 shape=%6 depth=%7 curve=%8 depthEvent=%9")
      .arg(QString::fromLatin1(
          akseq::edit::effectKindName(span_.isTremolo ? akseq::edit::EffectKind::TremoloDepth
                                                      : akseq::edit::EffectKind::VibratoDepth)))
      .arg(static_cast<unsigned>(span_.track) + 1)
      .arg(span_.startTick)
      .arg(values_.delay)
      .arg(values_.rate)
      .arg(values_.shape)
      .arg(values_.depth)
      .arg(shape_ != nullptr && shape_->showsCurve() ? QStringLiteral("yes") : QStringLiteral("no"))
      .arg(spanHasDepthEvent() ? QStringLiteral("yes") : QStringLiteral("no"));
}

}  // namespace akseq::ui
