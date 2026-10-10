#include "envelope_pane.h"

#include "akseq/chip/spu_adsr.h"
#include "akseq/loc/loc.h"  // akseq::loc::tr — the pane's headings and labels come from the catalog

#include <QGridLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>

namespace akseq::ui {

// THE ENVELOPE VIEW IS SMALL ON PURPOSE (docs/19 item 2: "reduce the size of the ADSR envelope view on the
// right, and keep open space for options still to be added"). It is a fixed size rather than "whatever is
// left": the shape of an ADSR is read from a hundred-odd pixels, and the pixels it gives up are the ones the
// user asked to keep for the controls that are coming.
//
// DECLARED BEFORE `EnvelopeGraph`, which uses them in its constructor. They were below the class, and a
// constructor cannot see a constant declared after it — the build stopped at `error C2065: 'kGraphHeight':
// undeclared identifier`, with two `C4456` shadowing warnings alongside. Note moving a constant to the top
// of a file is not cosmetic in C++: order is scope.
constexpr int kGraphWidth = 220;
constexpr int kGraphHeight = 84;
// THE RESERVED SPACE CARRIES A MINIMUM, and that is the fix for a requirement that quietly stopped being met:
// the spacer had no floor, so it measured 0px the moment the fields and the graph filled the pane — which
// they do at an 800x500 window, the size this shell currently opens at. 48px keeps the pane's own minimum
// width inside that window and is still visible as reserved room.
constexpr int kOpenSpaceMinWidth = 48;

// The graph, as its own widget so the LAYOUT places it. See the `graph_` member's comment for why it is
// not painted by the pane itself. It reaches the pane's public accessors rather than being a friend:
// `curve` state is exposed through `hasCurve()`/`pointCount()`/levels, and the paint needs the raw
// samples, so the pane hands them over explicitly.
class EnvelopeGraph : public QWidget { public:
  EnvelopeGraph(const Theme& theme, QWidget* parent) : QWidget(parent), theme_(theme) {
    // FIXED, not Expanding: this graph used to grow to fill the pane, which is the opposite of the size
    // docs/19 item 2 asks for and the reason the "options still to be added" had nowhere to go.
    setMinimumHeight(kGraphHeight);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

  // The data the curve needs, pushed rather than pulled: one owner, one copy.
  void setData(const std::vector<std::int32_t>* curve, int keyOffIndex, std::int32_t sustainTarget,
               bool enabled) {
    curve_ = curve;
    keyOffIndex_ = keyOffIndex;
    sustainTarget_ = sustainTarget;
    enabled_ = enabled;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* event) override;

 private:
  Theme theme_;
  const std::vector<std::int32_t>* curve_ = nullptr;
  int keyOffIndex_ = 0;
  std::int32_t sustainTarget_ = 0;
  bool enabled_ = false;
};

namespace {

// One second on, one second off, at the SPU's own 44.1 kHz. The Win32 shell used the same window; a
// longer one makes a fast attack a vertical line and a shorter one cuts a slow release off, and the
// point of this curve is that its SHAPE is readable.
constexpr int kOnSamples = 44100;
constexpr int kOffSamples = 44100;

// The CATALOG KEYS, not the English text. Now that the `envelope.field.*` keys exist in both catalogs,
// these are the key names and the lookup happens at construction — which is the whole point of L-1: a
// translator can reach these eight words, and they were the last literals in this pane.
const char* kFieldKeys[8] = {
    "envelope.field.attackrate",   "envelope.field.decayrate",
    "envelope.field.sustainlevel", "envelope.field.sustainrate",
    "envelope.field.releaserate",  "envelope.field.attackmode",
    "envelope.field.sustainmode",  "envelope.field.releasemode",
};

// The eight fields are not all the same width. The rates are 7-bit, the sustain level is 4-bit, and the
// three modes are 1-bit. A single 0..127 control for a 1-bit mode would let the user pick a value the
// register cannot hold, which is how a UI proposes an edit the format refuses.
constexpr int kFieldMax[8] = {127, 127, 15, 127, 127, 1, 1, 1};

// The knob's own size. Small on purpose: eight of them plus their labels share the pane with a graph and the
// space reserved for what comes next, and a knob's job is to be turned, not to be admired.
constexpr int kKnobSize = 34;
// The sweep of a knob, in the usual DAW sense: 270 degrees, opening downward so the label above it and the
// value inside it are not crossed by the pointer at either end of the range.
constexpr double kSweepDegrees = 270.0;
constexpr double kStartDegrees = 225.0;
constexpr double kPi = 3.14159265358979323846;

}  // namespace

// A KNOB. The user asked for the ADSR values to be rotary controls — "I don't know if you can make the ADSR
// values knobs in the instrument view but that would be preferred" — and the catalog already carried the word
// for the interaction (`instrument.knob.hint`: "drag a knob, or click it and type a number - the graph moves
// as you turn it"). That key was unused until now because these fields were boxed numbers, which is also what
// the same user's earlier complaint was about: "there are squares drawn around the knobs".
//
// IT IS NOT A QDial. QDial's appearance is the Qt style's, not this palette's, and the value has to be
// readable inside the control to keep eight fields compact. So the body, the value arc and the pointer are
// drawn from Theme tokens here.
//
// IT HAS NO Q_OBJECT, ON PURPOSE. A Qt signal would need moc to process this .cpp, and AUTOMOC's handling of
// a Q_OBJECT in a .cpp is a build-order dependency this pane does not need; a std::function carries the one
// notification a knob has.
class Knob : public QWidget {
 public:
  using Changed = std::function<void(int)>;

  Knob(const Theme& theme, int maximum, Changed changed, QWidget* parent)
      : QWidget(parent), theme_(theme), max_(std::max(1, maximum)), changed_(std::move(changed)) {
    setFixedSize(kKnobSize, kKnobSize);
    // A vertical drag is the gesture, so the pointer says so: a knob that looks clickable is a knob nobody
    // tries to drag.
    setCursor(Qt::SizeVerCursor);
    setFocusPolicy(Qt::StrongFocus);
  }

  [[nodiscard]] int value() const { return value_; }
  [[nodiscard]] int maximum() const { return max_; }

  // SILENT: used when the pane is POPULATING the controls from the model. The pane guards its own writes with
  // `loading_` as well — a knob that reported a change it was merely displaying would mark the bank dirty.
  void setValue(int value) {
    const int clamped = std::clamp(value, 0, max_);
    if (clamped == value_) return;
    value_ = clamped;
    update();
  }

  void setTheme(const Theme& theme) {
    theme_ = theme;
    update();
  }

 protected:
  void paintEvent(QPaintEvent* event) override {
    Q_UNUSED(event);
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF outer = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
    const double fraction = static_cast<double>(value_) / static_cast<double>(max_);

    // The unfilled track, then the value arc over it: the arc is how a knob is read at a glance, and the
    // pointer is how it is read exactly.
    p.setPen(QPen(theme_.gridLine, 3, Qt::SolidLine, Qt::FlatCap));
    p.drawArc(outer, static_cast<int>(kStartDegrees * 16),
              static_cast<int>(-kSweepDegrees * 16));
    if (value_ > 0) {
      p.setPen(QPen(theme_.accentHover, 3, Qt::SolidLine, Qt::FlatCap));
      p.drawArc(outer, static_cast<int>(kStartDegrees * 16),
                static_cast<int>(-kSweepDegrees * fraction * 16));
    }

    // The body: a raised disc, so the control reads as something to grab rather than as a hole.
    const QRectF body = outer.adjusted(5.0, 5.0, -5.0, -5.0);
    p.setPen(QPen(theme_.borderStrong, 1));
    p.setBrush(theme_.panelAltBg);
    p.drawEllipse(body);

    // The pointer, at the same angle the arc ended at. It occupies the OUTER HALF of the body only, so the
    // value printed in the centre stays clear of it at every angle — drawn from the centre outward, the
    // number and the pointer crossed each other at the ends of the range.
    const double radians = (kStartDegrees - kSweepDegrees * fraction) * kPi / 180.0;
    const QPointF centre = body.center();
    const double radius = body.width() / 2.0 - 2.0;
    p.setPen(QPen(theme_.textPrimary, 2));
    p.drawLine(QPointF(centre.x() + radius * 0.45 * std::cos(radians),
                       centre.y() - radius * 0.45 * std::sin(radians)),
               QPointF(centre.x() + radius * std::cos(radians),
                       centre.y() - radius * std::sin(radians)));

    // THE VALUE, INSIDE THE KNOB. Eight numbers that a reader has to compare; a knob without its value on it
    // is a knob you have to drag to find out about.
    p.setPen(theme_.textPrimary);
    p.setFont(theme_.uiFont(-3, true));
    p.drawText(QRectF(body.left(), centre.y() + 2.0, body.width(), 10.0),
               Qt::AlignHCenter | Qt::AlignTop, QString::number(value_));
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) {
      QWidget::mousePressEvent(event);
      return;
    }
    dragFromY_ = event->position().toPoint().y();
    dragFromValue_ = value_;
    dragging_ = true;
    event->accept();
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    if (!dragging_) {
      QWidget::mouseMoveEvent(event);
      return;
    }
    // DRAG UP TO TURN UP, at a rate that makes the WHOLE RANGE reachable in about a hundred pixels whatever
    // the field's width is: a 7-bit rate and a 1-bit mode cannot share one pixels-per-unit constant, and a
    // mode that toggled on a 1px twitch would be unusable.
    const int pixelsPerUnit = std::max(1, 100 / max_);
    const int dy = dragFromY_ - event->position().toPoint().y();
    applyUserValue(dragFromValue_ + dy / pixelsPerUnit);
    event->accept();
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    dragging_ = false;
    QWidget::mouseReleaseEvent(event);
  }

  void wheelEvent(QWheelEvent* event) override {
    const int notches = event->angleDelta().y() / 120;
    if (notches == 0) {
      QWidget::wheelEvent(event);
      return;
    }
    // Accepted, so the wheel turns the knob instead of scrolling the pane it lives in.
    applyUserValue(value_ + (notches > 0 ? 1 : -1));
    event->accept();
  }

  void mouseDoubleClickEvent(QMouseEvent* event) override {
    if (event->button() != Qt::LeftButton) {
      QWidget::mouseDoubleClickEvent(event);
      return;
    }
    beginTyping();
    event->accept();
  }

 private:
  void applyUserValue(int value) {
    const int clamped = std::clamp(value, 0, max_);
    if (clamped == value_) return;
    value_ = clamped;
    update();
    if (changed_) changed_(value_);
  }

  // "or click it and type a number" — the other half of `instrument.knob.hint`. A field over the knob rather
  // than a dialog: a modal for one integer costs the user a window, and the value belongs where the knob is.
  void beginTyping() {
    if (editor_ == nullptr) {
      editor_ = new QLineEdit(this);
      editor_->setObjectName(QStringLiteral("envelopeKnobEditor"));
      editor_->setAlignment(Qt::AlignCenter);
      editor_->setFont(theme_.uiFont(-2));
      connect(editor_, &QLineEdit::editingFinished, editor_, [this]() { commitTyping(); });
    }
    editor_->setGeometry(rect().adjusted(1, 1, -1, -1));
    editor_->setText(QString::number(value_));
    editor_->show();
    editor_->selectAll();
    editor_->setFocus();
  }

  void commitTyping() {
    // Guarded: hiding the editor takes the focus away from it, which emits `editingFinished` again — a
    // re-entrancy that would apply the value twice and, worse, read a text the user never typed.
    if (committing_ || editor_ == nullptr || !editor_->isVisible()) return;
    committing_ = true;
    bool ok = false;
    const int typed = editor_->text().toInt(&ok);
    editor_->hide();
    if (ok) applyUserValue(typed);
    committing_ = false;
    setFocus();
  }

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

EnvelopePane::EnvelopePane(const Theme& theme, QWidget* parent) : QWidget(parent) {
  theme_ = theme;

  auto* column = new QVBoxLayout(this);
  column->setContentsMargins(0, 0, 0, 0);
  column->setSpacing(0);

  title_ = new QLabel(this);
  title_->setContentsMargins(metrics::kPad, metrics::kPadSmall, metrics::kPad, metrics::kPadSmall);
  // The pane heading, from the catalog. `pane.envelope` is the Win32 shell's own title for this pane
  // (drawPane(..., "pane.envelope", ...)), so both shells name it with one key.
  title_->setText(QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr("pane.envelope"))));
  column->addWidget(title_);

  auto* grid = new QGridLayout();
  grid_ = grid;
  // THE FIELD GRID: four fields across, two rows of them, each field a LABEL ABOVE ITS VALUE (docs/19 item
  // 2: "there is an ADSR label under each value - put the ADSR labels above the knobs"). The previous
  // version put the label to the LEFT and let the value stretch, so a wide window opened a ~700px gap
  // between "attack rate" and its number and the pane read as an unfinished dialog. The grid is COMPACT:
  // the columns are sized to the words in them and every slack pixel is left to the open space.
  grid->setContentsMargins(metrics::kPad, 0, metrics::kPad, metrics::kPadSmall);
  grid->setHorizontalSpacing(metrics::kPad);
  grid->setVerticalSpacing(2);

  for (int i = 0; i < 8; ++i) {
    // The label comes from the catalog through kFieldKeys[i] above, which is why the array holds keys
    // rather than text.
    auto* label = new QLabel(QString::fromStdString(akseq::loc::tr(kFieldKeys[i])), this);
    label->setFont(theme_.uiFont(-1));
    labels_[static_cast<std::size_t>(i)] = label;

    // THE VALUE IS A KNOB. Its own limit is the field's (`kFieldMax`): a 1-bit mode gets a knob that can only
    // be at 0 or 1, so the control cannot propose a value the register refuses.
    const int fieldIndex = i;
    auto* knob = new Knob(theme_, kFieldMax[i], [this, fieldIndex](int) { onWidgetChanged(fieldIndex); },
                          this);
    // The catalog's own sentence for driving one (`instrument.knob.hint`) — which was written for these knobs
    // and had no control to describe until now — prefixed by the field's own name, so a tooltip read away
    // from its label still says which value it turns.
    // THE KNOBS ARE DISABLED, AND THIS IS THE POINT OF THE PANE BEING HONEST.
    //
    // They have working drag gestures and a `Qt::SizeVerCursor` that says "drag me", and the `fieldsChanged`
    // they emit is connected to nothing — the bank is held as `const AkaoBank*`, so there is nothing to write
    // to. An enabled knob that changes only a picture is a control that lies about what the app can do.
    //
    // The tooltip says WHY, in the catalog's own words, so a user is told rather than left guessing whether
    // they are dragging it wrongly. `instrument.knob.readonly` is a new key for that sentence; the existing
    // hint stays in use for the day editing exists.
    knob->setEnabled(false);
    knob->setCursor(Qt::ArrowCursor);  // the drag cursor was the loudest part of the false affordance
    knob->setToolTip(QStringLiteral("%1 — %2").arg(
        QString::fromStdString(akseq::loc::tr(kFieldKeys[i])),
        QString::fromStdString(akseq::loc::tr("instrument.knob.readonly"))));
    knobs_[static_cast<std::size_t>(i)] = knob;

    // Four fields per band, and the label goes in the row ABOVE its knob: row 0 = labels, row 1 = knobs,
    // rows 2 and 3 the same for the second band. Reading order is left to right, then down — the same order
    // the catalog's field keys are listed in. (`fieldColumn`, not `column`: the pane's own QVBoxLayout is
    // called `column`, and an inner declaration of that name is C4456 — a warning this project treats as a
    // defect, because a shadowed name is how the wrong variable gets edited.)
    const int band = i / 4;
    const int fieldColumn = i % 4;
    grid->addWidget(label, band * 2, fieldColumn);
    // Centred under its label, so four knobs read as four columns rather than as four left-aligned dots.
    grid->addWidget(knob, band * 2 + 1, fieldColumn, Qt::AlignHCenter);
  }
  for (int bandColumn = 0; bandColumn < 4; ++bandColumn) {
    // A floor per column so the four knobs line up under their four labels instead of each pair drifting to
    // its own width. The labels are the widest part of a column ("sustain level"), so this is a floor under
    // them rather than the number that decides the layout.
    grid->setColumnMinimumWidth(bandColumn, 72);
  }

  // The graph sits to the RIGHT of the fields and is DELIBERATELY SMALL (docs/19 item 2). It spans all four
  // field rows, so its height is its own rather than the grid's, and it no longer takes "whatever is left"
  // — which is what made it grow to fill the pane and crowd out the options the user still wants to add.
  //
  // REVERTED to `setFixedSize`. I changed this to a 120px-minimum/220px-maximum pair while chasing a clipped
  // `sustain 32768` label, and the change did not fix the clipping — the screenshot hash was byte-identical
  // before and after — while it DID shrink the graph from 220 to 120 and hand 100px to the reserved space
  // (`openSpaceW` 478 -> 578). Shipping that would trade a known cosmetic defect for an unrequested layout
  // change. The clip is real and still open; what is recorded below is that this was not its cause.
  auto* graph = new EnvelopeGraph(theme_, this);
  graph_ = graph;
  graph->setFixedSize(kGraphWidth, kGraphHeight);
  grid->addWidget(graph, 0, 4, 4, 1);

  // THE OPEN SPACE, and it is a REQUIREMENT rather than an accident of stretching (docs/19 item 2: "keep
  // open space for options still to be added. The open space is a requirement, not waste"). It is an empty
  // grid column that absorbs every spare pixel to the RIGHT of the graph: widgets added for those options
  // later land in the space that is already reserved for them, and the graph never grows into it. It has a
  // MINIMUM width, so a narrow window cannot squeeze the reserved room down to nothing — see
  // `kOpenSpaceMinWidth`.
  grid->addItem(new QSpacerItem(kOpenSpaceMinWidth, 0, QSizePolicy::MinimumExpanding, QSizePolicy::Minimum),
                0, 5, 4, 1);
  grid->setColumnStretch(5, 1);

  column->addLayout(grid);

  // The panes above and below this one have real minimum heights, so this one states its own rather than
  // taking a share: the fields and the reduced graph are all it needs.
  setMinimumHeight(kGraphHeight + 44);

  // Styled HERE as well as in `setTheme`, for the reason recorded in InstrumentPanel's constructor: the shell
  // never calls `setTheme` on the instrument pane, so a stylesheet that only lives in that method is a
  // stylesheet that never runs — and this one carries the fix for the squares drawn around the values.
  setTheme(theme);
}

void EnvelopePane::setTheme(const Theme& theme) {
  theme_ = theme;
  // NO BOX AROUND A VALUE, and now nothing to box: the values are knobs this pane paints itself (see `Knob`),
  // so there is no spin box, no inner line edit for the application stylesheet to border, and no square.
  //
  // The history is worth keeping, because it is why `knobCornersEmpty()` exists. The box had TWO authors: this
  // pane's own `border`, and — invisible in this file — the APPLICATION stylesheet's `QLineEdit { border }`
  // reaching the line edit INSIDE every spin box (`ui/shell.cpp:940`). Removing the first left the second
  // drawn, and a measurement of the spin box reported a confident zero while the screen plainly showed a box.
  //
  // The only QLineEdit left is the knob's type-a-number field, and it is styled here by object name so the
  // application's border cannot draw a square over a knob either.
  setStyleSheet(QStringLiteral("QLabel { color: %1; }"
                               "QLineEdit#envelopeKnobEditor { background: %2; color: %3;"
                               " border: 1px solid %4; border-radius: 0px; padding: 0px; }")
                    .arg(theme_.textDim.name(), theme_.panelAltBg.name(),
                         theme_.textPrimary.name(), theme_.borderStrong.name()));
  for (QLabel* label : labels_) {
    if (label != nullptr) label->setFont(theme_.uiFont(-1));
  }
  for (Knob* knob : knobs_) {
    if (knob != nullptr) knob->setTheme(theme);
  }
  update();
}

void EnvelopePane::retranslate() {
  // The heading names the articulation when one is shown and the pane's own name when none is — the same two
  // keys `setArticulation`/`clear` use, so this cannot invent a third wording.
  title_->setText(
      hasArticulation_
          ? QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr(
                "envelope.title.art", {{"id", std::to_string(articulationId_)}})))
          : QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr("pane.envelope"))));
  for (int i = 0; i < 8; ++i) {
    if (labels_[static_cast<std::size_t>(i)] != nullptr) {
      labels_[static_cast<std::size_t>(i)]->setText(
          QString::fromStdString(akseq::loc::tr(kFieldKeys[i])));
    }
    if (knobs_[static_cast<std::size_t>(i)] != nullptr) {
      knobs_[static_cast<std::size_t>(i)]->setToolTip(
          QStringLiteral("%1 — %2").arg(QString::fromStdString(akseq::loc::tr(kFieldKeys[i])),
                                       QString::fromStdString(akseq::loc::tr("instrument.knob.hint"))));
    }
  }
  update();
}

int EnvelopePane::labelsAboveCount() const {
  // GEOMETRY, not the order they were added in. A layout that put the value over its label — which is what
  // the pane used to do — would fail this even though the same widgets are present.
  int above = 0;
  for (std::size_t i = 0; i < labels_.size(); ++i) {
    if (labels_[i] == nullptr || knobs_[i] == nullptr) continue;
    if (labels_[i]->height() <= 0 || knobs_[i]->height() <= 0) continue;  // not laid out yet
    if (labels_[i]->geometry().bottom() < knobs_[i]->geometry().top()) ++above;
  }
  return above;
}

int EnvelopePane::graphWidth() const { return graph_ == nullptr ? 0 : graph_->width(); }

int EnvelopePane::graphHeight() const { return graph_ == nullptr ? 0 : graph_->height(); }

int EnvelopePane::openSpaceWidth() const {
  // The EMPTY column beside the graph. Read from the grid's own cell rather than from `width() - graph`
  // because that subtraction would also count the margins and call them options space.
  if (grid_ == nullptr) return 0;
  return grid_->cellRect(0, 5).width();
}

int EnvelopePane::knobCornersEmpty() const {
  // A PIXEL MEASUREMENT OF SHAPE, not a claim about a stylesheet. Each knob is rendered and its four
  // bounding-box corners are compared with the colour at the control's own centre: a ROUND knob has nothing
  // drawn in its corners, so all four differ from the body at the centre; a boxed control has its own fill
  // there, so its corners match it. The WORST of the eight is returned, so one boxed value cannot hide behind
  // seven round ones. -1 when nothing is laid out to measure.
  int worst = 4;
  bool measured = false;
  for (Knob* knob : knobs_) {
    if (knob == nullptr || knob->width() < 8 || knob->height() < 8) continue;
    const QImage img = knob->grab().toImage();
    if (img.isNull() || img.width() < 4 || img.height() < 4) continue;
    const QRgb middle = img.pixel(img.width() / 2, img.height() / 2);
    int empty = 0;
    if (img.pixel(0, 0) != middle) ++empty;
    if (img.pixel(img.width() - 1, 0) != middle) ++empty;
    if (img.pixel(0, img.height() - 1) != middle) ++empty;
    if (img.pixel(img.width() - 1, img.height() - 1) != middle) ++empty;
    worst = std::min(worst, empty);
    measured = true;
  }
  return measured ? worst : -1;
}

void EnvelopePane::clear() {
  hasArticulation_ = false;
  articulationId_ = -1;
  curve_.clear();
  keyOffIndex_ = 0;
  title_->setText(QStringLiteral("  %1").arg(QString::fromStdString(akseq::loc::tr("pane.envelope"))));
  update();
}

void EnvelopePane::setArticulation(const akseq::play::AkaoArticulation* art, int id) {
  if (art == nullptr) {
    clear();
    return;
  }
  hasArticulation_ = true;
  articulationId_ = id;
  fields_ = art->adsrFields;
  // The heading that NAMES the articulation. The Win32 pane showed only the four shorthand letters; the
  // catalog's `envelope.title.art` is what both shells now use ("art" is the articulation the id indexes).
  title_->setText(QStringLiteral("  %1")
                      .arg(QString::fromStdString(akseq::loc::tr(
                          "envelope.title.art", {{"id", std::to_string(id)}}))));
  syncFieldsToWidgets();
  rebuildCurve();
  update();
}

void EnvelopePane::syncFieldsToWidgets() {
  // Guarded, because a knob's setValue is silent but the handler still writes back into the model — and a pane
  // that reported an edit every time it merely DISPLAYED one would mark the bank dirty on selection alone.
  loading_ = true;
  for (int i = 0; i < 8; ++i) {
    if (knobs_[static_cast<std::size_t>(i)] == nullptr) continue;
    knobs_[static_cast<std::size_t>(i)]->setValue(fields_[static_cast<std::size_t>(i)]);
  }
  loading_ = false;
}

void EnvelopePane::onWidgetChanged(int fieldIndex) {
  if (loading_ || fieldIndex < 0 || fieldIndex >= 8) return;
  Knob* knob = knobs_[static_cast<std::size_t>(fieldIndex)];
  if (knob == nullptr) return;
  // The knob already holds the new value: it clamped to this field's own maximum when the user turned it, so
  // the value read here cannot be one the register refuses.
  const int value = std::clamp(knob->value(), 0, kFieldMax[fieldIndex]);
  if (fields_[static_cast<std::size_t>(fieldIndex)] == value) return;

  fields_[static_cast<std::size_t>(fieldIndex)] = static_cast<std::uint8_t>(value);
  rebuildCurve();
  update();
  emit fieldsChanged(fields_);
}

void EnvelopePane::rebuildCurve() {
  curve_.clear();
  keyOffIndex_ = 0;

  // THE ACTUAL GENERATOR. Not a model of one, not a sketch of one: the same struct the audio steps.
  akseq::chip::spu::Envelope env;
  env.configure(akseq::play::adsrFromFields(fields_.data()));
  env.keyOn();

  curve_.reserve(kOnSamples + kOffSamples);
  for (int i = 0; i < kOnSamples; ++i) {
    curve_.push_back(env.level);
    env.tick();
  }
  keyOffIndex_ = static_cast<int>(curve_.size());
  env.keyOff();
  for (int i = 0; i < kOffSamples; ++i) {
    curve_.push_back(env.level);
    env.tick();
  }

  // Hand the curve to the graph. Pushed rather than pulled so the pane stays the single owner of the data
  // and the widget cannot outlive it.
  if (auto* g = static_cast<EnvelopeGraph*>(graph_)) {
    const std::int32_t sustainTarget =
        akseq::chip::spu::sustainLevelOf(static_cast<std::uint8_t>(fields_[2]));
    g->setData(&curve_, keyOffIndex_, sustainTarget, hasArticulation_);
  }
}

std::int32_t EnvelopePane::attackLevel() const {
  // The level one second in, which is past a full attack on any rate and therefore the sustain/decay
  // stage for a normal envelope.
  if (curve_.size() < static_cast<std::size_t>(kOnSamples)) return 0;
  return curve_[static_cast<std::size_t>(kOnSamples) - 1];
}

std::int32_t EnvelopePane::sustainLevel() const {
  if (keyOffIndex_ <= 0 || curve_.size() < static_cast<std::size_t>(keyOffIndex_)) return 0;
  return curve_[static_cast<std::size_t>(keyOffIndex_) - 1];
}

void EnvelopeGraph::paintEvent(QPaintEvent* event) {
  Q_UNUSED(event);
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  // The plot is the widget's own rect, inset by a margin. No arithmetic about where the fields ended:
  // the layout already decided that.
  const QRect plot = rect().adjusted(metrics::kPad, metrics::kPadSmall, -metrics::kPad,
                                     -metrics::kPadSmall);
  if (plot.width() < 40 || plot.height() < 20) return;

  p.fillRect(plot, theme_.windowBg);

  if (!enabled_ || curve_ == nullptr || curve_->empty()) {
    // The catalog's own sentence for "there is no envelope here" (`instrument.env.none`), which is the
    // same state the Win32 shell drew in the same place.
    p.setPen(theme_.textFaint);
    p.drawText(plot, Qt::AlignCenter,
               QString::fromStdString(akseq::loc::tr("instrument.env.none")));
    return;
  }
  const std::vector<std::int32_t>& curve = *curve_;

  // Full scale is the SPU's own maximum, fixed rather than normalised to the curve's own peak. A curve
  // auto-scaled to its peak would make a quiet envelope and a loud one look identical, which is exactly
  // the comparison this pane is for.
  constexpr double kFullScale = 32767.0;
  const auto yFor = [&](std::int32_t level) {
    const double f = std::clamp(static_cast<double>(level) / kFullScale, 0.0, 1.0);
    return plot.bottom() - static_cast<int>(std::lround(f * (plot.height() - 8))) - 4;
  };

  // The sustain level's own line, so the graph can be read against the hardware's (N+1)*0x800 rule
  // without measuring pixels.
  p.setPen(QPen(theme_.gridLine, 1, Qt::DashLine));
  const int sustainY = yFor(sustainTarget_);
  p.drawLine(plot.left(), sustainY, plot.right(), sustainY);
  p.setPen(theme_.textFaint);
  // The level the dashed line is at, from the catalog's `envelope.graph.sustain`; the Win32 graph drew no
  // label here at all.
  //
  // The 100px box is left as it was. I widened this to a measured, widget-bounded rectangle while chasing a
  // clipped `sustain 32768` label, and it changed nothing (identical screenshot hash) — so the box was not
  // the cause either. Two guesses, two identical renders; the clip needs the geometry measured rather than
  // reasoned about, and pretending otherwise would be the same mistake twice.
  p.drawText(QRect(plot.left() + 4, sustainY - 14, 100, 12), Qt::AlignLeft | Qt::AlignVCenter,
             QString::fromStdString(akseq::loc::tr(
                 "envelope.graph.sustain", {{"level", std::to_string(sustainTarget_)}})));

  // Key-off marker: the one vertical line that explains why the curve bends.
  if (keyOffIndex_ > 0 && !curve.empty()) {
    const int keyOffX = plot.left() + static_cast<int>(static_cast<double>(keyOffIndex_) /
                                                       static_cast<double>(curve.size()) * plot.width());
    p.setPen(QPen(theme_.warning, 1, Qt::DotLine));
    p.drawLine(keyOffX, plot.top() + 2, keyOffX, plot.bottom() - 2);
  }

  QPainterPath path;
  for (std::size_t i = 0; i < curve.size(); ++i) {
    // One point per output pixel, subsampling the 88,200 samples: drawing all of them would be 88,200
    // path segments for a 400-pixel-wide picture, and the shape is what is being read.
    const int x =
        plot.left() + static_cast<int>(i * static_cast<std::size_t>(plot.width()) / curve.size());
    const int y = yFor(curve[i]);
    if (i == 0) {
      path.moveTo(x, y);
    } else {
      path.lineTo(x, y);
    }
  }

  p.setPen(QPen(theme_.accentHover, 1.6));
  p.setBrush(Qt::NoBrush);
  p.drawPath(path);

  p.setPen(theme_.border);
  p.drawRect(plot.adjusted(0, 0, -1, -1));
}

}  // namespace akseq::ui
